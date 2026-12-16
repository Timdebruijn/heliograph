// SPDX-License-Identifier: MIT

#include "configuration_store.h"

#include "config_sections.h"
#include "json_limits.h"

#include <ArduinoJson.h>

#include <cstring>
#include <utility>

namespace heliograph {
namespace {

/// The driver id rename in config version 2, kept next to the migration that applies it: the
/// OLD id exists nowhere else in the firmware any more.
///
/// The legacy value contains a vendor name, which tools/check_layering.sh forbids outside
/// src/drivers/ -- hence the marker below, which that check looks for (exactly one is allowed).
/// This is not brand knowledge, only a dead identifier that stored configs may still carry, so
/// it is spelled out rather than obfuscated, where the check can see it.
constexpr const char* kLegacyProfileDriverId = "growatt_modbus";  // LEGACY-CONFIG-ID
constexpr const char* kProfileDriverId       = "modbus_profile";

/// Rewrites one driver id in place when it is the renamed one. Returns whether it changed, so
/// the caller can log that something was migrated rather than guessing.
bool renameDriverId(JsonVariant slot) {
    if (!slot.is<const char*>()) {
        return false;
    }
    if (std::strcmp(slot.as<const char*>(), kLegacyProfileDriverId) != 0) {
        return false;
    }
    slot.set(kProfileDriverId);
    return true;
}

/// Applies migrations in sequence. Each step upgrades exactly one version, so the chain works
/// for a device that skipped several firmware releases.
bool migrate(JsonDocument& doc, uint16_t from) {
    uint16_t version = from;

    if (version == 1) {
        // The table-driven driver's id stopped naming a single vendor. Both places a driver id
        // is stored have to move: the primary driver and every additional device row. Missing
        // the second would leave the first unit migrated and the rest silently dropped at
        // startup.
        renameDriverId(doc["driver"]["id"]);
        if (JsonArray extra = doc["additional_devices"].as<JsonArray>(); !extra.isNull()) {
            for (JsonVariant device : extra) {
                renameDriverId(device["driver_id"]);
            }
        }
        version = 2;
    }

    if (version != kConfigVersion) {
        return false;
    }
    doc["version"] = kConfigVersion;
    return true;
}

}  // namespace

const char* loadResultName(LoadResult result) {
    switch (result) {
        case LoadResult::Ok:            return "ok";
        case LoadResult::NotFound:      return "not_found";
        case LoadResult::Corrupt:       return "corrupt";
        case LoadResult::FutureVersion: return "future_version";
        case LoadResult::Migrated:      return "migrated";
    }
    return "unknown";
}

bool MemoryBackend::read(const std::string& key, std::string& value) const {
    const auto it = values_.find(key);
    if (it == values_.end()) {
        return false;
    }
    value = it->second;
    return true;
}

bool MemoryBackend::write(const std::string& key, const std::string& value) {
    if (writeFails) {
        return false;
    }
    values_[key] = value;
    return true;
}

bool MemoryBackend::erase() {
    values_.clear();
    return true;
}

bool MemoryBackend::contains(const std::string& key) const {
    return values_.find(key) != values_.end();
}

std::string MemoryBackend::raw(const std::string& key) const {
    const auto it = values_.find(key);
    return it == values_.end() ? std::string{} : it->second;
}

namespace {

void buildStorageDocument(JsonDocument& doc, const Configuration& config) {
    // The version the blob is WRITTEN in, which is what the migration chain reads back on the
    // next boot.
    doc["version"] = kConfigVersion;
    config_sections::writeCommon(doc, config);

    // The credentials: all this document has that the API view does not. Never a response
    // body.
    doc["wifi"]["password"] = config.wifi.password;
    doc["mqtt"]["username"] = config.mqtt.username;
    doc["mqtt"]["password"] = config.mqtt.password;

    JsonObject security        = doc["security"].to<JsonObject>();
    security["admin_username"] = config.security.adminUsername;
    security["admin_password"] = config.security.adminPassword;
    security["read_only_mode"] = config.security.readOnlyMode;
}

}  // namespace

bool serializeConfigForStorage(const Configuration& config, std::string& out) {
    JsonDocument doc;
    buildStorageDocument(doc, config);
    // Refuse rather than write a truncated blob -- see kMaxStoredConfigBytes.
    return json_limits::finish(doc, out, kMaxStoredConfigBytes);
}

size_t storedConfigSize(const Configuration& config) {
    JsonDocument doc;
    buildStorageDocument(doc, config);
    return doc.overflowed() ? 0 : measureJson(doc);
}

namespace {

/// Copies the network identity -- WiFi credentials, hostname, static address and the admin
/// account -- out of a config document this firmware otherwise refuses (FutureVersion, failed
/// validation). Each field is length-checked here; whether the result as a whole is usable is
/// ConfigurationStore::load's call (see there). Everything else in the refused document stays
/// untouched, so the caller keeps defaults for all feature settings.
void salvageIdentity(const JsonDocument& doc, Configuration& out) {
    const auto take = [](JsonVariantConst v, std::string& into, size_t maxLen) {
        if (v.is<const char*>()) {
            const char* s = v.as<const char*>();
            if (s != nullptr && s[0] != '\0' && std::strlen(s) <= maxLen) {
                into = s;
            }
        }
    };
    JsonObjectConst wifi = doc["wifi"];
    if (!wifi.isNull()) {
        take(wifi["ssid"], out.wifi.ssid, 32);       // 802.11 SSID limit
        take(wifi["password"], out.wifi.password, 64);
        take(wifi["hostname"], out.wifi.hostname, 63);  // DNS label limit
        // The static address, because a bridge that comes back on a DHCP lease after a rollback
        // is at an address that bookmarks, proxies, integrations and firewall rules do not
        // point at. 15 = "255.255.255.255".
        take(wifi["ip"], out.wifi.ip, 15);
        take(wifi["gateway"], out.wifi.gateway, 15);
        take(wifi["subnet"], out.wifi.subnet, 15);
        take(wifi["dns1"], out.wifi.dns1, 15);
        take(wifi["dns2"], out.wifi.dns2, 15);
    }
    JsonObjectConst security = doc["security"];
    if (!security.isNull()) {
        take(security["admin_username"], out.security.adminUsername, 64);
        take(security["admin_password"], out.security.adminPassword, 64);
    }
}

}  // namespace

LoadResult deserializeConfigFromStorage(const std::string& json, Configuration& out) {
    JsonDocument doc;
    if (deserializeJson(doc, json) != DeserializationError::Ok || !doc.is<JsonObject>()) {
        return LoadResult::Corrupt;
    }

    const uint16_t stored = doc["version"].is<uint16_t>() ? doc["version"].as<uint16_t>() : 0;
    if (stored == 0) {
        return LoadResult::Corrupt;  // no version: not something we wrote
    }
    if (stored > kConfigVersion) {
        // Written by newer firmware -- the OTA-rollback direction. Reinterpreting feature
        // fields we do not understand is worse than defaults, because the result looks
        // plausible. But the network identity (WiFi credentials, hostname, static address and
        // the admin account) is salvaged into the caller's config: without it, an OTA rollback
        // would drop the device into the setup AP, unreachable exactly when the rollback fired.
        salvageIdentity(doc, out);
        return LoadResult::FutureVersion;
    }

    const bool needsMigration = stored < kConfigVersion;
    if (needsMigration && !migrate(doc, stored)) {
        return LoadResult::Corrupt;
    }

    Configuration parsed;
    if (doc["bridge_name"].is<const char*>()) parsed.bridgeName = doc["bridge_name"].as<const char*>();

    if (JsonObjectConst wifi = doc["wifi"]; !wifi.isNull()) {
        if (wifi["ssid"].is<const char*>())     parsed.wifi.ssid     = wifi["ssid"].as<const char*>();
        if (wifi["password"].is<const char*>()) parsed.wifi.password = wifi["password"].as<const char*>();
        if (wifi["hostname"].is<const char*>()) parsed.wifi.hostname = wifi["hostname"].as<const char*>();
        if (wifi["ip"].is<const char*>())       parsed.wifi.ip       = wifi["ip"].as<const char*>();
        if (wifi["gateway"].is<const char*>())  parsed.wifi.gateway  = wifi["gateway"].as<const char*>();
        if (wifi["subnet"].is<const char*>())   parsed.wifi.subnet   = wifi["subnet"].as<const char*>();
        if (wifi["dns1"].is<const char*>())     parsed.wifi.dns1     = wifi["dns1"].as<const char*>();
        if (wifi["dns2"].is<const char*>())     parsed.wifi.dns2     = wifi["dns2"].as<const char*>();
    }
    if (JsonObjectConst mqtt = doc["mqtt"]; !mqtt.isNull()) {
        if (mqtt["enabled"].is<bool>())            parsed.mqtt.enabled = mqtt["enabled"].as<bool>();
        if (mqtt["host"].is<const char*>())        parsed.mqtt.host = mqtt["host"].as<const char*>();
        if (mqtt["port"].is<uint16_t>())           parsed.mqtt.port = mqtt["port"].as<uint16_t>();
        if (mqtt["username"].is<const char*>())    parsed.mqtt.username = mqtt["username"].as<const char*>();
        if (mqtt["password"].is<const char*>())    parsed.mqtt.password = mqtt["password"].as<const char*>();
        if (mqtt["base_topic"].is<const char*>())  parsed.mqtt.baseTopic = mqtt["base_topic"].as<const char*>();
        if (mqtt["discovery_prefix"].is<const char*>()) parsed.mqtt.discoveryPrefix = mqtt["discovery_prefix"].as<const char*>();
        if (mqtt["discovery_enabled"].is<bool>())  parsed.mqtt.discoveryEnabled = mqtt["discovery_enabled"].as<bool>();
        if (mqtt["qos"].is<uint8_t>())             parsed.mqtt.qos = mqtt["qos"].as<uint8_t>();
    }
    if (JsonObjectConst modbus = doc["modbus"]; !modbus.isNull()) {
        if (modbus["enabled"].is<bool>())   parsed.modbus.enabled = modbus["enabled"].as<bool>();
        if (modbus["port"].is<uint16_t>())  parsed.modbus.port = modbus["port"].as<uint16_t>();
        if (modbus["unit_id"].is<uint8_t>()) parsed.modbus.unitId = modbus["unit_id"].as<uint8_t>();
        if (modbus["diagnostics_unit_id"].is<uint8_t>()) parsed.modbus.diagnosticsUnitId = modbus["diagnostics_unit_id"].as<uint8_t>();
        if (modbus["max_clients"].is<uint8_t>()) parsed.modbus.maxClients = modbus["max_clients"].as<uint8_t>();
        if (modbus["idle_timeout_seconds"].is<uint32_t>()) parsed.modbus.idleTimeoutSeconds = modbus["idle_timeout_seconds"].as<uint32_t>();
        if (modbus["write_enabled"].is<bool>()) parsed.modbus.writeEnabled = modbus["write_enabled"].as<bool>();
    }
    if (JsonObjectConst polling = doc["polling"]; !polling.isNull()) {
        if (polling["interval_seconds"].is<uint32_t>()) parsed.polling.intervalSeconds = polling["interval_seconds"].as<uint32_t>();
    }
    if (JsonObjectConst control = doc["control"]; !control.isNull()) {
        if (control["inverter_writes_enabled"].is<bool>())
            parsed.control.inverterWritesEnabled = control["inverter_writes_enabled"].as<bool>();
    }
    if (JsonObjectConst relays = doc["relays"]; !relays.isNull()) {
        if (relays["enabled"].is<bool>()) parsed.relays.enabled = relays["enabled"].as<bool>();
        if (JsonArrayConst roles = relays["roles"]; !roles.isNull()) {
            for (JsonVariantConst v : roles) {
                if (v.is<const char*>()) parsed.relays.roles.emplace_back(v.as<const char*>());
            }
        }
    }
    if (JsonObjectConst driver = doc["driver"]; !driver.isNull()) {
        if (driver["id"].is<const char*>())    parsed.driver.id = driver["id"].as<const char*>();
        if (driver["label"].is<const char*>()) parsed.driver.label = driver["label"].as<const char*>();
        if (JsonObjectConst options = driver["options"]; !options.isNull()) {
            for (JsonPairConst kv : options) {
                if (kv.value().is<const char*>()) {
                    parsed.driver.options[kv.key().c_str()] = kv.value().as<const char*>();
                }
            }
        }
    }
    if (JsonObjectConst ntp = doc["ntp"]; !ntp.isNull()) {
        if (ntp["enabled"].is<bool>())         parsed.ntp.enabled  = ntp["enabled"].as<bool>();
        if (ntp["use_dhcp"].is<bool>())        parsed.ntp.useDhcp  = ntp["use_dhcp"].as<bool>();
        if (ntp["server"].is<const char*>())   parsed.ntp.server   = ntp["server"].as<const char*>();
        if (ntp["timezone"].is<const char*>()) parsed.ntp.timezone = ntp["timezone"].as<const char*>();
        if (ntp["timezone_name"].is<const char*>()) parsed.ntp.timezoneName = ntp["timezone_name"].as<const char*>();
    }
    if (JsonArrayConst extra = doc["additional_devices"]; !extra.isNull()) {
        for (JsonObjectConst e : extra) {
            DriverSettings d;
            if (e["driver_id"].is<const char*>()) d.id = e["driver_id"].as<const char*>();
            if (e["label"].is<const char*>()) d.label = e["label"].as<const char*>();
            if (JsonObjectConst o = e["options"]; !o.isNull()) {
                for (JsonPairConst kv : o) {
                    if (kv.value().is<const char*>()) {
                        d.options[kv.key().c_str()] = kv.value().as<const char*>();
                    }
                }
            }
            // A nameless entry is dropped rather than loaded: validate() would refuse the whole
            // configuration for it, and refusing to boot over a corrupted list entry is worse
            // than polling one inverter fewer.
            if (!d.id.empty()) parsed.additionalDevices.push_back(std::move(d));
        }
    }
    if (JsonObjectConst serial = doc["serial"]; !serial.isNull()) {
        if (serial["override"].is<bool>()) parsed.serial.enabled = serial["override"].as<bool>();
        if (serial["baud_rate"].is<uint32_t>()) parsed.serial.profile.baudRate = serial["baud_rate"].as<uint32_t>();
        if (serial["data_bits"].is<uint8_t>()) parsed.serial.profile.dataBits = serial["data_bits"].as<uint8_t>();
        if (serial["stop_bits"].is<uint8_t>()) parsed.serial.profile.stopBits = serial["stop_bits"].as<uint8_t>();
        // An unparseable parity leaves the default rather than guessing: it only fires on a
        // corrupted or hand-edited blob, and silently becoming "none" would configure a line
        // nobody chose.
        if (serial["parity"].is<const char*>()) {
            SerialParity p{};
            if (parseParity(serial["parity"].as<const char*>(), p)) parsed.serial.profile.parity = p;
        }
    }
    if (JsonObjectConst security = doc["security"]; !security.isNull()) {
        if (security["admin_username"].is<const char*>()) parsed.security.adminUsername = security["admin_username"].as<const char*>();
        if (security["admin_password"].is<const char*>()) parsed.security.adminPassword = security["admin_password"].as<const char*>();
        if (security["read_only_mode"].is<bool>()) parsed.security.readOnlyMode = security["read_only_mode"].as<bool>();
    }
    if (JsonObjectConst updates = doc["updates"]; !updates.isNull()) {
        if (updates["check_enabled"].is<bool>())
            parsed.updates.checkEnabled = updates["check_enabled"].as<bool>();
    }
    if (JsonObjectConst logging = doc["logging"]; !logging.isNull()) {
        if (logging["level"].is<const char*>()) {
            parseLogLevel(logging["level"].as<const char*>(), parsed.logLevel);
        }
    }

    // A stored config that no longer validates (a range tightened in a newer firmware) is
    // treated as corrupt rather than loaded: running on values we have declared invalid is
    // exactly how a device ends up in a state nobody can reason about. The network identity
    // is still salvaged -- same reasoning as the FutureVersion path above.
    ConfigError error;
    if (!validate(parsed, error)) {
        salvageIdentity(doc, out);
        return LoadResult::Corrupt;
    }

    out = parsed;
    return needsMigration ? LoadResult::Migrated : LoadResult::Ok;
}

ConfigurationStore::ConfigurationStore(KeyValueBackend& backend) : backend_(backend) {}

LoadResult ConfigurationStore::load(Configuration& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string                 blob;
    salvageNotes_.clear();
    // Only the current namespace is read. Before 0.5.0 the configuration lived under the
    // project's previous name, but adopting it from there is gone: factoryReset() erases only
    // this namespace, so a board that had ever run 0.4.x would adopt the old WiFi and admin
    // password again after a factory reset.
    if (!backend_.read(kStorageKeyConfig, blob) || blob.empty()) {
        return LoadResult::NotFound;
    }
    Configuration parsed;
    auto          result = deserializeConfigFromStorage(blob, parsed);
    if (result == LoadResult::Ok || result == LoadResult::Migrated) {
        out = parsed;
    } else if (result == LoadResult::FutureVersion || result == LoadResult::Corrupt) {
        // Carry over the network identity salvaged from the refused document (see
        // salvageIdentity) so an OTA rollback keeps the device reachable; everything else
        // stays at defaults.
        const Configuration defaults = out;
        out.wifi.ssid                = parsed.wifi.ssid;
        out.wifi.password            = parsed.wifi.password;
        out.wifi.hostname            = parsed.wifi.hostname.empty() ? out.wifi.hostname
                                                                    : parsed.wifi.hostname;
        out.security.adminUsername   = parsed.security.adminUsername.empty()
                                           ? out.security.adminUsername
                                           : parsed.security.adminUsername;
        out.security.adminPassword   = parsed.security.adminPassword;

        // Only as much as passes validate(): save() refuses anything that does not, so a bad
        // salvaged field would make every later save fail.
        //
        // First the fields whose rules can differ between firmware versions (hostname, admin
        // username), one at a time and only the one validate() names. Before the address, so a
        // bad hostname cannot sink a good address. The SSID and both passwords carry no rule
        // here beyond the length salvageIdentity already applied.
        ConfigError error;
        for (int pass = 0; pass < 2 && !validate(out, error); ++pass) {
            std::string*       field    = nullptr;
            const std::string* fallback = nullptr;
            if (error.field == "wifi.hostname") {
                field    = &out.wifi.hostname;
                fallback = &defaults.wifi.hostname;
            } else if (error.field == "security.admin_username") {
                field    = &out.security.adminUsername;
                fallback = &defaults.security.adminUsername;
            }
            if (field == nullptr || *field == *fallback) {
                break;  // not one of ours: nothing a salvage fallback can fix
            }
            salvageNotes_.push_back(error.field + " not kept (" + error.message + "); using " +
                                    *fallback);
            *field = *fallback;
        }
        // Then the static address, whole or not at all (a gateway without its address is not an
        // address), validated beside the defaults, not the refused document's own settings,
        // which are not reinterpreted: with no DNS configured, the default NTP server (a name)
        // makes validate() refuse a static address, so such a bridge comes up on DHCP.
        if (parsed.wifi.staticIp()) {
            Configuration withAddress = out;
            withAddress.wifi.ip       = parsed.wifi.ip;
            withAddress.wifi.gateway  = parsed.wifi.gateway;
            withAddress.wifi.subnet   = parsed.wifi.subnet;
            withAddress.wifi.dns1     = parsed.wifi.dns1;
            withAddress.wifi.dns2     = parsed.wifi.dns2;
            if (validate(withAddress, error)) {
                out = withAddress;
            } else {
                salvageNotes_.push_back("static address " + parsed.wifi.ip + " not kept (" +
                                        error.field + ": " + error.message +
                                        "); coming up on DHCP");
            }
        }
    }
    return result;
}

bool ConfigurationStore::save(const Configuration& config) {
    ConfigError error;
    if (!validate(config, error)) {
        return false;  // never persist something we would refuse to load
    }
    std::string blob;
    if (!serializeConfigForStorage(config, blob)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_.write(kStorageKeyConfig, blob);
}

namespace {

/// Reads the device list out of whichever shape this key is in. Two legacy shapes are still
/// readable: a bare string (predates the primary flag, read as non-primary) and an object with
/// `id`/`primary`. Neither carries the topic tree it was announced under; the enclosing object
/// adds that.
void readDeviceArray(JsonArrayConst arr, std::vector<mqtt::AnnouncedDevice>& out) {
    for (JsonVariantConst v : arr) {
        if (v.is<const char*>()) {
            out.push_back({v.as<const char*>(), false});
        } else if (v.is<JsonObjectConst>() && v["id"].is<const char*>()) {
            out.push_back({v["id"].as<const char*>(), v["primary"].as<bool>()});
        }
    }
}

}  // namespace

mqtt::AnnouncementRecord ConfigurationStore::announcement() {
    std::lock_guard<std::mutex> lock(mutex_);
    mqtt::AnnouncementRecord    out;
    std::string                 raw;
    if (!backend_.read(kStorageKeyAnnounced, raw) || raw.empty()) {
        return out;
    }
    JsonDocument doc;
    if (deserializeJson(doc, raw) != DeserializationError::Ok) {
        return out;  // unreadable bookkeeping is simply forgotten, never fatal
    }
    // A bare array is the pre-0.16 shape: the ids were recorded, the tree they went to was not.
    // Left with empty prefixes, which mean UNKNOWN rather than "the default".
    if (doc.is<JsonArray>()) {
        readDeviceArray(doc.as<JsonArrayConst>(), out.devices);
        return out;
    }
    if (!doc.is<JsonObject>()) {
        return out;
    }
    if (doc["base"].is<const char*>())   out.baseTopic       = doc["base"].as<const char*>();
    if (doc["prefix"].is<const char*>()) out.discoveryPrefix = doc["prefix"].as<const char*>();
    if (doc["devices"].is<JsonArrayConst>()) {
        readDeviceArray(doc["devices"].as<JsonArrayConst>(), out.devices);
    }
    return out;
}


bool ConfigurationStore::setAnnouncement(const mqtt::AnnouncementRecord& record) {
    std::lock_guard<std::mutex> lock(mutex_);
    JsonDocument doc;
    JsonObject   root = doc.to<JsonObject>();
    // The tree these ids were announced under. Every topic MqttOutput builds comes from the
    // CURRENT configuration, so once base_topic or discovery_prefix changes nothing else knows
    // where the previous tree was and its retained payloads are stranded.
    root["base"]      = record.baseTopic;
    root["prefix"]    = record.discoveryPrefix;
    JsonArray devices = root["devices"].to<JsonArray>();
    for (const auto& d : record.devices) {
        JsonObject o = devices.add<JsonObject>();
        o["id"]      = d.id;
        o["primary"] = d.primary;
    }
    std::string raw;
    serializeJson(doc, raw);
    return backend_.write(kStorageKeyAnnounced, raw);
}

bool ConfigurationStore::saveKeepingUndo(const Configuration& config, bool& undoStored) {
    undoStored = false;
    // Everything that can refuse without the flash being involved, before anything is written.
    ConfigError error;
    std::string blob;
    if (!validate(config, error) || !serializeConfigForStorage(config, blob)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::string                 current;
    std::string                 earlierUndo;
    backend_.read(kStorageKeyRollback, earlierUndo);
    // Nothing stored yet means nothing to undo to: a factory-fresh board.
    undoStored = backend_.read(kStorageKeyConfig, current) && !current.empty() &&
                 backend_.write(kStorageKeyRollback, current);
    if (backend_.write(kStorageKeyConfig, blob)) {
        // The restore happened without its undo copy. One left over from an earlier restore
        // is now two configurations back, so it is emptied rather than left: an empty value
        // should fit where a copy did not, and if that is refused too the old copy stays.
        if (!undoStored && !earlierUndo.empty()) {
            backend_.write(kStorageKeyRollback, "");
        }
        return true;
    }
    // The restore did not happen, so the undo copy must not say it did. Best effort: the
    // flash has just refused a write.
    if (undoStored) {
        backend_.write(kStorageKeyRollback, earlierUndo);
        undoStored = false;
    }
    return false;
}

bool ConfigurationStore::hasRollback() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string                 blob;
    return backend_.read(kStorageKeyRollback, blob) && !blob.empty();
}

LoadResult ConfigurationStore::peekRollback(Configuration& out, bool& sameAsLive) {
    sameAsLive = false;
    std::lock_guard<std::mutex> lock(mutex_);
    std::string                 previous;
    if (!backend_.read(kStorageKeyRollback, previous) || previous.empty()) {
        return LoadResult::NotFound;
    }
    // The same parse rollback() does before it swaps, so the preview refuses what the swap
    // would refuse.
    Configuration parsed;
    const auto    result = deserializeConfigFromStorage(previous, parsed);
    if (result != LoadResult::Ok && result != LoadResult::Migrated) {
        return result;
    }
    std::string current;
    backend_.read(kStorageKeyConfig, current);
    sameAsLive = previous == current;
    out        = std::move(parsed);
    return result;
}

LoadResult ConfigurationStore::rollback(Configuration& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string                 previous;
    if (!backend_.read(kStorageKeyRollback, previous) || previous.empty()) {
        return LoadResult::NotFound;
    }
    // Parsed BEFORE anything is written. The blob passed validate() when it was saved, but a
    // firmware update since can tighten a range, and swapping first would leave the bridge on
    // the very configuration this call exists to escape.
    Configuration parsed;
    const auto    result = deserializeConfigFromStorage(previous, parsed);
    if (result != LoadResult::Ok && result != LoadResult::Migrated) {
        return result;
    }
    // The swap. The current blob is read rather than re-serialised: it is the exact bytes that
    // are live, which is what a redo has to put back.
    std::string current;
    backend_.read(kStorageKeyConfig, current);
    if (!backend_.write(kStorageKeyConfig, previous)) {
        return LoadResult::Corrupt;  // nothing has moved; the live config is untouched
    }
    // A failed second half leaves the rollback slot holding what is now ALSO live, so the next
    // rollback is a no-op (peekRollback reports it as sameAsLive).
    if (!current.empty()) {
        backend_.write(kStorageKeyRollback, current);
    }
    out = std::move(parsed);
    return result;
}

bool ConfigurationStore::factoryReset() {
    std::lock_guard<std::mutex> lock(mutex_);
    return backend_.erase();
}

}  // namespace heliograph
