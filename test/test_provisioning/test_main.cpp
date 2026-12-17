// SPDX-License-Identifier: MIT
// Configuration persistence, migration, provisioning state machine and OTA validation.

#include <unity.h>

#include <cstring>
#include <iterator>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

#include <ArduinoJson.h>

#include "config/configuration_store.h"
#include "network/provisioning_policy.h"
#include "ota/ota_manager.h"
#include "ota/sha256.h"
#include "support/configured_device.h"

using namespace heliograph;
using heliograph::ota::looksLikeFirmware;

void setUp() {}
void tearDown() {}

static Configuration provisionedConfig() {
    Configuration c;
    c.bridgeName             = "Zolder";
    c.wifi.ssid              = "thuisnetwerk";
    c.wifi.password          = "GeheimWifiWachtwoord";
    c.mqtt.enabled           = true;
    c.mqtt.host              = "10.0.0.5";
    c.mqtt.password          = "GeheimMqttWachtwoord";
    c.security.adminPassword = "GeheimAdminWachtwoord";
    c.polling.intervalSeconds = 30;
    c.driver.id              = "eversolar_legacy";
    c.driver.options["layout"] = "dual";
    return c;
}

/// A full-section PATCH as an older settings form sent it when only the Modbus checkbox was
/// cleared. Kept verbatim because old clients must still be accepted: the current form sends
/// admin_username only when it is typed, and always sends read_only_mode.
static void test_turning_modbus_off_leaves_mqtt_running_after_a_restart() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    TEST_ASSERT_TRUE(store.save(c));

    const char* body = R"({"bridge_name":"Zolder",
        "wifi":{"ssid":"thuisnetwerk","hostname":"heliograph"},
        "mqtt":{"enabled":true,"host":"10.0.0.5","port":1883,"username":"tim",
                "base_topic":"heliograph","discovery_enabled":true},
        "modbus":{"enabled":false,"port":502,"unit_id":1},
        "polling":{"interval_seconds":30},
        "driver":{"id":"eversolar_legacy","options":{}},
        "rs485":{"baud_rate":9600,"parity":"none"},)"  // section no longer exists; an old
        // client still sending it must not break the PATCH
        R"(
        "security":{"admin_username":"admin"},
        "logging":{"level":"info"}})";
    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(body, c, e));
    TEST_ASSERT_TRUE(store.save(c));

    // Reboot: a fresh store reading the same backend is exactly what setup() does.
    ConfigurationStore reloaded(backend);
    Configuration      after;
    TEST_ASSERT_EQUAL(LoadResult::Ok, reloaded.load(after));

    TEST_ASSERT_FALSE(after.modbus.enabled);
    // The two outputs are independent. Nothing about switching one off may touch the other.
    TEST_ASSERT_TRUE(after.mqtt.enabled);
    TEST_ASSERT_EQUAL_STRING("10.0.0.5", after.mqtt.host.c_str());
    TEST_ASSERT_EQUAL_STRING("GeheimMqttWachtwoord", after.mqtt.password.c_str());
    TEST_ASSERT_TRUE(after.mqtt.discoveryEnabled);
}

// --- round trip ---------------------------------------------------------------------------

static void test_first_boot_finds_nothing_and_keeps_defaults() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    Configuration      c;
    c.bridgeName = "untouched";

    TEST_ASSERT_EQUAL(LoadResult::NotFound, store.load(c));
    TEST_ASSERT_EQUAL_STRING("untouched", c.bridgeName.c_str());
    TEST_ASSERT_FALSE(c.provisioned());
}

static void test_save_then_load_round_trips_everything() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    const auto         original = provisionedConfig();
    TEST_ASSERT_TRUE(store.save(original));

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(loaded));

    TEST_ASSERT_EQUAL_STRING("Zolder", loaded.bridgeName.c_str());
    TEST_ASSERT_EQUAL_STRING("thuisnetwerk", loaded.wifi.ssid.c_str());
    TEST_ASSERT_EQUAL_UINT32(30, loaded.polling.intervalSeconds);
    TEST_ASSERT_EQUAL_STRING("eversolar_legacy", loaded.driver.id.c_str());
    TEST_ASSERT_EQUAL_STRING("dual", loaded.driver.options.at("layout").c_str());
    TEST_ASSERT_TRUE(loaded.provisioned());
}

static void test_relays_enabled_defaults_off_and_round_trips() {
    // A relay board with factory settings must be inert: the flag defaults to false, and
    // only an explicit patch turns it on. It must survive storage like everything else.
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    TEST_ASSERT_FALSE(c.relays.enabled);

    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"relays":{"enabled":true}})", c, e));
    TEST_ASSERT_TRUE(c.relays.enabled);
    TEST_ASSERT_TRUE(store.save(c));

    ConfigurationStore reloaded(backend);
    Configuration      after;
    TEST_ASSERT_EQUAL(LoadResult::Ok, reloaded.load(after));
    TEST_ASSERT_TRUE(after.relays.enabled);
}

static void test_relay_roles_validate_and_round_trip() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    ConfigError        e;

    // A bad role never lands: the patch is refused as a whole.
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"relays":{"roles":["drm9"]}})", c, e));
    TEST_ASSERT_EQUAL_STRING("relays.roles", e.field.c_str());
    TEST_ASSERT_TRUE(c.relays.roles.empty());

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"relays":{"roles":["drm0","none"]}})", c, e));
    TEST_ASSERT_TRUE(store.save(c));

    ConfigurationStore reloaded(backend);
    Configuration      after;
    TEST_ASSERT_EQUAL(LoadResult::Ok, reloaded.load(after));
    TEST_ASSERT_EQUAL_UINT32(2, after.relays.roles.size());
    TEST_ASSERT_EQUAL_STRING("drm0", after.relays.roles[0].c_str());
    TEST_ASSERT_EQUAL_STRING("none", after.relays.roles[1].c_str());
}

// --- ntp ----------------------------------------------------------------------------------

static void test_ntp_settings_round_trip_through_storage() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    c.ntp.enabled      = true;
    c.ntp.useDhcp      = false;
    c.ntp.server       = "192.168.1.1";
    c.ntp.timezone     = "UTC0";
    c.ntp.timezoneName = "UTC";
    TEST_ASSERT_TRUE(store.save(c));

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(loaded));
    TEST_ASSERT_FALSE(loaded.ntp.useDhcp);
    TEST_ASSERT_EQUAL_STRING("192.168.1.1", loaded.ntp.server.c_str());
    TEST_ASSERT_EQUAL_STRING("UTC0", loaded.ntp.timezone.c_str());
    // The IANA label survives too: the dropdown must re-select the city the user picked, not
    // whichever city happens to share the same POSIX rules.
    TEST_ASSERT_EQUAL_STRING("UTC", loaded.ntp.timezoneName.c_str());
}

static void test_ntp_has_defaults_that_work_out_of_the_box() {
    Configuration c;  // fresh: no network configured yet
    TEST_ASSERT_TRUE(c.ntp.enabled);
    TEST_ASSERT_TRUE(c.ntp.useDhcp);
    TEST_ASSERT_FALSE(c.ntp.server.empty());    // a public default so the clock works anywhere
    TEST_ASSERT_FALSE(c.ntp.timezone.empty());  // logs need a zone from the very first line
    ConfigError e;
    TEST_ASSERT_TRUE(validate(c, e));
}

static void test_ntp_patch_applies_from_the_settings_form() {
    Configuration c;
    const char*   body = R"({"ntp":{"enabled":true,"use_dhcp":true,"server":"nl.pool.ntp.org",
                             "timezone":"GMT0BST,M3.5.0/1,M10.5.0","timezone_name":"Europe/London"}})";
    ConfigError   e;
    TEST_ASSERT_TRUE(applyConfigPatch(body, c, e));
    TEST_ASSERT_TRUE(c.ntp.useDhcp);
    TEST_ASSERT_EQUAL_STRING("nl.pool.ntp.org", c.ntp.server.c_str());
    TEST_ASSERT_EQUAL_STRING("GMT0BST,M3.5.0/1,M10.5.0", c.ntp.timezone.c_str());
    TEST_ASSERT_EQUAL_STRING("Europe/London", c.ntp.timezoneName.c_str());
}

static void test_ntp_without_dhcp_needs_a_server() {
    Configuration c;
    c.ntp.enabled = true;
    c.ntp.useDhcp = false;
    c.ntp.server.clear();
    ConfigError e;
    TEST_ASSERT_FALSE(validate(c, e));  // no DHCP and no server means no clock source at all
    // With DHCP on, an empty server is fine: the network supplies one, and a wrong network just
    // leaves the clock unsynced rather than refusing to boot.
    c.ntp.useDhcp = true;
    TEST_ASSERT_TRUE(validate(c, e));
}

static void test_ntp_timezone_must_not_be_empty() {
    Configuration c;
    c.ntp.timezone.clear();
    ConfigError e;
    TEST_ASSERT_FALSE(validate(c, e));
}

static void test_secrets_survive_the_round_trip() {
    // Storage is the one place passwords must persist. If they did not, every reboot would
    // silently drop the device off WiFi.
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    store.save(provisionedConfig());

    Configuration loaded;
    store.load(loaded);
    TEST_ASSERT_EQUAL_STRING("GeheimWifiWachtwoord", loaded.wifi.password.c_str());
    TEST_ASSERT_EQUAL_STRING("GeheimMqttWachtwoord", loaded.mqtt.password.c_str());
    TEST_ASSERT_EQUAL_STRING("GeheimAdminWachtwoord", loaded.security.adminPassword.c_str());
}

static void test_the_storage_serialiser_is_the_only_one_that_writes_secrets() {
    // Two functions, deliberately different names. serializeConfig() is what REST uses and
    // must never emit a password; serializeConfigForStorage() must.
    const auto  c = provisionedConfig();
    std::string forApi;
    std::string forStorage;
    TEST_ASSERT_TRUE(serializeConfig(c, forApi));
    TEST_ASSERT_TRUE(serializeConfigForStorage(c, forStorage));

    TEST_ASSERT_TRUE(forApi.find("GeheimWifiWachtwoord") == std::string::npos);
    TEST_ASSERT_TRUE(forStorage.find("GeheimWifiWachtwoord") != std::string::npos);
}

/// Collects every key PATH in a document ("mqtt.qos", "relays.roles"), so two documents can be
/// compared on shape rather than on the order or the values they happen to carry.
static void collectKeyPaths(JsonVariantConst v, const std::string& prefix,
                            std::set<std::string>& out) {
    if (!v.is<JsonObjectConst>()) {
        return;
    }
    for (JsonPairConst kv : v.as<JsonObjectConst>()) {
        const std::string path = prefix.empty() ? std::string(kv.key().c_str())
                                                : prefix + "." + kv.key().c_str();
        out.insert(path);
        collectKeyPaths(kv.value(), path, out);  // arrays stop here, which is what we want
    }
}

/// THE invariant behind config_sections::writeCommon.
///
/// The API document and the stored document are written by one shared function plus a short
/// per-caller tail. This asserts that the tail is the ONLY thing that differs: every key in one
/// must appear in the other, except the credential keys listed here by name.
///
/// The failure it guards is silent: a setting added to the API document but not the stored one
/// shows on the settings page, accepts a change, reports success, and is lost on the next
/// reboot -- nothing throws and nothing logs. This catches a field added to one tail instead of
/// to writeCommon().
static void test_the_two_config_documents_differ_only_in_their_credentials() {
    const auto  c = provisionedConfig();
    std::string forApi;
    std::string forStorage;
    TEST_ASSERT_TRUE(serializeConfig(c, forApi));
    TEST_ASSERT_TRUE(serializeConfigForStorage(c, forStorage));

    JsonDocument api;
    JsonDocument stored;
    TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(api, forApi).code());
    TEST_ASSERT_EQUAL(DeserializationError::Ok, deserializeJson(stored, forStorage).code());

    std::set<std::string> apiKeys;
    std::set<std::string> storedKeys;
    collectKeyPaths(api.as<JsonVariantConst>(), "", apiKeys);
    collectKeyPaths(stored.as<JsonVariantConst>(), "", storedKeys);

    // The redaction, stated as data. Anything outside these two lists that appears in only one
    // document is drift, not design.
    const std::set<std::string> apiOnly{"wifi.password_set", "mqtt.username_set",
                                        "mqtt.password_set", "security.password_set"};
    const std::set<std::string> storedOnly{"wifi.password",          "mqtt.username",
                                           "mqtt.password",         "security.admin_username",
                                           "security.admin_password"};

    for (const auto& key : apiKeys) {
        if (apiOnly.count(key) != 0) continue;
        TEST_ASSERT_TRUE_MESSAGE(storedKeys.count(key) != 0,
                                 ("in the API document but not stored: " + key).c_str());
    }
    for (const auto& key : storedKeys) {
        if (storedOnly.count(key) != 0) continue;
        TEST_ASSERT_TRUE_MESSAGE(apiKeys.count(key) != 0,
                                 ("stored but not in the API document: " + key).c_str());
    }
    // And the redactions themselves are really present, so the lists above cannot silently rot
    // into a pair of unused constants that make the loops above vacuous.
    for (const auto& key : apiOnly) {
        TEST_ASSERT_TRUE_MESSAGE(apiKeys.count(key) != 0, key.c_str());
    }
    for (const auto& key : storedOnly) {
        TEST_ASSERT_TRUE_MESSAGE(storedKeys.count(key) != 0, key.c_str());
    }
}

static void test_factory_reset_wipes_credentials() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    store.save(provisionedConfig());
    TEST_ASSERT_TRUE(backend.contains(kStorageKeyConfig));

    TEST_ASSERT_TRUE(store.factoryReset());
    TEST_ASSERT_FALSE(backend.contains(kStorageKeyConfig));
    // Nothing recoverable is left behind in the blob.
    TEST_ASSERT_TRUE(backend.raw(kStorageKeyConfig).empty());

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::NotFound, store.load(loaded));
}

static void test_a_failed_write_is_reported_not_swallowed() {
    // The REST handler turns this into a 500. A save that silently does nothing is how a user
    // discovers at reboot that their settings never existed.
    MemoryBackend backend;
    backend.writeFails = true;
    ConfigurationStore store(backend);
    TEST_ASSERT_FALSE(store.save(provisionedConfig()));
}

static void test_an_invalid_config_is_never_persisted() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    c.polling.intervalSeconds = 0;  // out of range
    TEST_ASSERT_FALSE(store.save(c));
    TEST_ASSERT_FALSE(backend.contains(kStorageKeyConfig));
}

/// On by default, and it has to survive a reboot like anything else -- an operator who turned
/// the check off did so for a reason, and a bridge that quietly starts asking github.io again
/// after a power cut has ignored them.
static void test_the_update_check_defaults_on_and_round_trips() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    TEST_ASSERT_TRUE(c.updates.checkEnabled);

    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"updates":{"check_enabled":false}})", c, e));
    TEST_ASSERT_FALSE(c.updates.checkEnabled);
    TEST_ASSERT_TRUE(store.save(c));

    ConfigurationStore reloaded(backend);
    Configuration      after;
    TEST_ASSERT_EQUAL(LoadResult::Ok, reloaded.load(after));
    TEST_ASSERT_FALSE(after.updates.checkEnabled);
}

/// A config stored before this setting existed has no `updates` key at all. It must come back
/// as the default rather than as false, or every existing bridge silently opts out.
static void test_a_config_without_the_setting_keeps_the_default() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    store.save(provisionedConfig());
    // Strip the key, exactly as an older firmware's blob would look.
    std::string blob = backend.raw(kStorageKeyConfig);
    const size_t at  = blob.find(",\"updates\":{\"check_enabled\":true}");
    TEST_ASSERT_TRUE(at != std::string::npos);
    blob.erase(at, std::string(",\"updates\":{\"check_enabled\":true}").size());
    backend.write(kStorageKeyConfig, blob);

    Configuration after;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(after));
    TEST_ASSERT_TRUE(after.updates.checkEnabled);
}

// --- the rollback slot ------------------------------------------------------------------------

/// A flash with no room left for one key, while it takes the rest: the undo copy that does
/// not fit while the configuration does, or the other way round. MemoryBackend::writeFails
/// refuses everything, which cannot tell those two apart. An empty value is still taken under
/// the refused key, because emptying an entry is what fits when a copy does not.
struct OneKeyRefused : MemoryBackend {
    std::string refused;
    bool write(const std::string& key, const std::string& value) override {
        return (key != refused || value.empty()) && MemoryBackend::write(key, value);
    }
};

static void test_nothing_to_roll_back_to_on_a_fresh_board() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    TEST_ASSERT_FALSE(store.hasRollback());
    Configuration out;
    TEST_ASSERT_EQUAL(LoadResult::NotFound, store.rollback(out));

    // A restore onto it is saved, and there is still nothing to undo to.
    bool undoStored = true;
    TEST_ASSERT_TRUE(store.saveKeepingUndo(provisionedConfig(), undoStored));
    TEST_ASSERT_FALSE(undoStored);
    TEST_ASSERT_FALSE(store.hasRollback());
}

static void test_stash_then_rollback_returns_the_earlier_configuration() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               before = provisionedConfig();
    before.bridgeName         = "before restore";
    TEST_ASSERT_TRUE(store.save(before));

    auto after       = provisionedConfig();
    after.bridgeName = "after restore";
    bool undoStored  = false;
    TEST_ASSERT_TRUE(store.saveKeepingUndo(after, undoStored));
    TEST_ASSERT_TRUE(undoStored);
    TEST_ASSERT_TRUE(store.hasRollback());

    Configuration recovered;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.rollback(recovered));
    TEST_ASSERT_EQUAL_STRING("before restore", recovered.bridgeName.c_str());

    // ...and it is live, not merely returned: the next boot must find it too.
    Configuration reloaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(reloaded));
    TEST_ASSERT_EQUAL_STRING("before restore", reloaded.bridgeName.c_str());
}

/// The swap. Pressing undo twice returns to where you were, rather than doing nothing the
/// second time with no way to explain why.
static void test_rolling_back_twice_returns_to_the_restored_configuration() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               before = provisionedConfig();
    before.bridgeName         = "before restore";
    store.save(before);
    auto after       = provisionedConfig();
    after.bridgeName = "after restore";
    bool undoStored  = false;
    store.saveKeepingUndo(after, undoStored);

    Configuration first;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.rollback(first));
    TEST_ASSERT_EQUAL_STRING("before restore", first.bridgeName.c_str());

    Configuration second;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.rollback(second));
    TEST_ASSERT_EQUAL_STRING("after restore", second.bridgeName.c_str());
}

/// The undo preview reads the undo point. It has to show what rollback() would then make live,
/// and it must not move anything while doing so.
static void test_peeking_at_the_undo_point_shows_it_and_moves_nothing() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    Configuration      seen;
    bool               same = true;
    TEST_ASSERT_EQUAL(LoadResult::NotFound, store.peekRollback(seen, same));
    TEST_ASSERT_FALSE(same);

    auto before       = provisionedConfig();
    before.bridgeName = "before restore";
    store.save(before);
    auto after       = provisionedConfig();
    after.bridgeName = "after restore";
    bool undoStored  = false;
    store.saveKeepingUndo(after, undoStored);
    const std::string live = backend.raw(kStorageKeyConfig);
    const std::string undo = backend.raw(kStorageKeyRollback);

    same = true;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.peekRollback(seen, same));
    TEST_ASSERT_EQUAL_STRING("before restore", seen.bridgeName.c_str());
    TEST_ASSERT_FALSE(same);
    TEST_ASSERT_EQUAL_STRING(live.c_str(), backend.raw(kStorageKeyConfig).c_str());
    TEST_ASSERT_EQUAL_STRING(undo.c_str(), backend.raw(kStorageKeyRollback).c_str());

    // It is what the swap then delivers, and after the swap it shows the way forward again.
    Configuration swapped;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.rollback(swapped));
    TEST_ASSERT_EQUAL_STRING("before restore", swapped.bridgeName.c_str());
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.peekRollback(seen, same));
    TEST_ASSERT_EQUAL_STRING("after restore", seen.bridgeName.c_str());
    TEST_ASSERT_FALSE(same);

    // What a swap leaves when its second write is refused: the undo point holds what is live.
    // A list of differences is empty for that and for one configuration stored two ways alike;
    // this is not.
    backend.write(kStorageKeyRollback, backend.raw(kStorageKeyConfig));
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.peekRollback(seen, same));
    TEST_ASSERT_TRUE(same);

    // And it refuses what rollback() refuses.
    backend.write(kStorageKeyRollback, "{not json");
    TEST_ASSERT_EQUAL(LoadResult::Corrupt, store.peekRollback(seen, same));
    TEST_ASSERT_FALSE(same);
}

/// The safety net is allowed to fail. NVS here is 20 KB shared with the WiFi stack, so a
/// second copy of the configuration is the first thing that will not fit -- and the restore
/// must still be possible, with the caller told there is no undo.
static void test_a_rollback_slot_that_does_not_fit_is_reported_not_fatal() {
    OneKeyRefused      backend;
    ConfigurationStore store(backend);
    store.save(provisionedConfig());
    backend.refused  = kStorageKeyRollback;
    auto restored    = provisionedConfig();
    restored.bridgeName = "restored anyway";
    bool undoStored  = true;
    TEST_ASSERT_TRUE(store.saveKeepingUndo(restored, undoStored));
    TEST_ASSERT_FALSE(undoStored);
    TEST_ASSERT_FALSE(store.hasRollback());

    Configuration live;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(live));
    TEST_ASSERT_EQUAL_STRING("restored anyway", live.bridgeName.c_str());
}

/// A restore that is saved without its undo copy must not leave an older one behind: the answer
/// says no undo was stored, so a leftover slot would make undo go back two restores.
static void test_a_restore_saved_without_its_undo_copy_drops_the_older_one() {
    OneKeyRefused      backend;
    ConfigurationStore store(backend);
    auto               one = provisionedConfig();
    one.bridgeName         = "one";
    store.save(one);
    auto two        = provisionedConfig();
    two.bridgeName  = "two";
    bool undoStored = false;
    TEST_ASSERT_TRUE(store.saveKeepingUndo(two, undoStored));
    TEST_ASSERT_TRUE(store.hasRollback());  // undo goes to "one"

    auto three       = provisionedConfig();
    three.bridgeName = "three";
    backend.refused  = kStorageKeyRollback;
    undoStored       = true;
    TEST_ASSERT_TRUE(store.saveKeepingUndo(three, undoStored));
    TEST_ASSERT_FALSE(undoStored);
    TEST_ASSERT_FALSE_MESSAGE(store.hasRollback(),
                              "undo still offers the configuration from two restores ago");
    Configuration out;
    TEST_ASSERT_EQUAL(LoadResult::NotFound, store.rollback(out));

    Configuration live;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(live));
    TEST_ASSERT_EQUAL_STRING("three", live.bridgeName.c_str());
}

/// A restore that is refused must leave the undo copy of the restore before it alone. Replacing
/// the undo point before the save is known to succeed would leave a copy of what is running, so
/// undo would do nothing and the configuration it should go back to would be gone.
static void test_a_refused_restore_leaves_the_earlier_undo_copy_alone() {
    OneKeyRefused      backend;
    ConfigurationStore store(backend);
    auto               one = provisionedConfig();
    one.bridgeName         = "one";
    store.save(one);
    auto two       = provisionedConfig();
    two.bridgeName = "two";
    bool undoStored = false;
    TEST_ASSERT_TRUE(store.saveKeepingUndo(two, undoStored));
    const std::string undoToOne = backend.raw(kStorageKeyRollback);
    const std::string liveTwo   = backend.raw(kStorageKeyConfig);
    TEST_ASSERT_FALSE(undoToOne.empty());

    // Refused before the flash is involved: validate() accepts it, storage does not.
    auto tooLarge = provisionedConfig();
    for (int i = 0; i < 30; ++i) {
        tooLarge.driver.options["option_" + std::to_string(i)] = std::string(128, 'x');
    }
    ConfigError error;
    TEST_ASSERT_TRUE(validate(tooLarge, error));
    undoStored = true;
    TEST_ASSERT_FALSE(store.saveKeepingUndo(tooLarge, undoStored));
    TEST_ASSERT_FALSE(undoStored);
    TEST_ASSERT_EQUAL_STRING(undoToOne.c_str(), backend.raw(kStorageKeyRollback).c_str());
    TEST_ASSERT_EQUAL_STRING(liveTwo.c_str(), backend.raw(kStorageKeyConfig).c_str());

    // Refused by the flash, after the stash went in: the earlier undo copy is put back.
    auto three       = provisionedConfig();
    three.bridgeName = "three";
    backend.refused  = kStorageKeyConfig;
    undoStored       = true;
    TEST_ASSERT_FALSE(store.saveKeepingUndo(three, undoStored));
    TEST_ASSERT_FALSE(undoStored);
    TEST_ASSERT_EQUAL_STRING(undoToOne.c_str(), backend.raw(kStorageKeyRollback).c_str());
    TEST_ASSERT_EQUAL_STRING(liveTwo.c_str(), backend.raw(kStorageKeyConfig).c_str());

    // And undo still goes where it went before either refusal.
    backend.refused.clear();
    Configuration recovered;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.rollback(recovered));
    TEST_ASSERT_EQUAL_STRING("one", recovered.bridgeName.c_str());
}

/// The same refusal with no earlier restore behind it: there was no undo point, and a restore
/// that did not happen must not leave one.
static void test_a_refused_first_restore_leaves_no_undo_copy() {
    OneKeyRefused      backend;
    ConfigurationStore store(backend);
    store.save(provisionedConfig());
    backend.refused = kStorageKeyConfig;
    bool undoStored = true;
    TEST_ASSERT_FALSE(store.saveKeepingUndo(provisionedConfig(), undoStored));
    TEST_ASSERT_FALSE(undoStored);
    TEST_ASSERT_FALSE(store.hasRollback());
}

/// A rollback copy this firmware can no longer read must leave the live configuration alone.
/// Whoever reaches for undo is already recovering from something; half-applying is worse than
/// refusing.
static void test_an_unreadable_rollback_leaves_the_live_config_untouched() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               live = provisionedConfig();
    live.bridgeName         = "still running";
    store.save(live);
    backend.write(kStorageKeyRollback, "{not json");

    Configuration out;
    TEST_ASSERT_EQUAL(LoadResult::Corrupt, store.rollback(out));

    Configuration reloaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(reloaded));
    TEST_ASSERT_EQUAL_STRING("still running", reloaded.bridgeName.c_str());
}

static void test_factory_reset_takes_the_rollback_slot_with_it() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    store.save(provisionedConfig());
    bool undoStored = false;
    TEST_ASSERT_TRUE(store.saveKeepingUndo(provisionedConfig(), undoStored));
    TEST_ASSERT_TRUE(undoStored);

    TEST_ASSERT_TRUE(store.factoryReset());
    TEST_ASSERT_FALSE(store.hasRollback());
    // Explicitly: the stashed copy holds the WiFi and admin passwords too, so leaving it
    // behind would make "erases everything, including passwords" untrue.
    TEST_ASSERT_TRUE(backend.raw(kStorageKeyRollback).empty());
}

// --- corruption and versions ----------------------------------------------------------------

static void test_corrupt_blob_falls_back_to_defaults() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig, "{this is not json");

    Configuration c;
    c.bridgeName = "untouched";
    TEST_ASSERT_EQUAL(LoadResult::Corrupt, store.load(c));
    // Never half-populated: a partially parsed config is worse than defaults.
    TEST_ASSERT_EQUAL_STRING("untouched", c.bridgeName.c_str());
}

static void test_blob_without_a_version_is_corrupt() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig, R"({"bridge_name":"x"})");

    Configuration c;
    TEST_ASSERT_EQUAL(LoadResult::Corrupt, store.load(c));
}

static void test_a_newer_version_is_refused_not_guessed_at() {
    // After a downgrade the flash holds a config from newer firmware. Reinterpreting fields
    // we do not understand produces a plausible-looking wrong configuration, which is worse
    // than starting fresh.
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig, R"({"version":99,"bridge_name":"from the future"})");

    Configuration c;
    c.bridgeName = "untouched";
    TEST_ASSERT_EQUAL(LoadResult::FutureVersion, store.load(c));
    TEST_ASSERT_EQUAL_STRING("untouched", c.bridgeName.c_str());
}

// A FutureVersion config must not cost the device its network identity. After a rollback the
// OLDER binary reads a NEWER config; refusing the whole document would put the device in the
// setup AP at exactly the moment the rollback safety net fired. Credentials (WiFi + admin)
// have been stable since version 1 and are salvaged (with the hostname and static address, see
// the tests below); feature settings stay at defaults.
static void test_a_newer_version_still_keeps_the_network_identity() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":99,"bridge_name":"from the future",)"
                  R"("wifi":{"ssid":"thuis","password":"geheim","hostname":"heliograph"},)"
                  R"("security":{"admin_username":"admin","admin_password":"sterk"},)"
                  R"("mqtt":{"host":"broker.future"}})");

    Configuration c;
    TEST_ASSERT_EQUAL(LoadResult::FutureVersion, store.load(c));
    // Identity survives: the device reconnects and stays remotely reachable.
    TEST_ASSERT_EQUAL_STRING("thuis", c.wifi.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("geheim", c.wifi.password.c_str());
    TEST_ASSERT_EQUAL_STRING("heliograph", c.wifi.hostname.c_str());
    TEST_ASSERT_EQUAL_STRING("admin", c.security.adminUsername.c_str());
    TEST_ASSERT_EQUAL_STRING("sterk", c.security.adminPassword.c_str());
    TEST_ASSERT_TRUE(c.provisioned());
    // Feature settings are NOT reinterpreted: they fall back to defaults.
    TEST_ASSERT_EQUAL_STRING("", c.mqtt.host.c_str());
}

static void test_a_stored_config_that_no_longer_validates_is_corrupt() {
    // A range tightened in newer firmware. Running on values we would refuse to accept is how
    // a device ends up in a state nobody can reason about.
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":1,"polling":{"interval_seconds":99999}})");

    Configuration c;
    TEST_ASSERT_EQUAL(LoadResult::Corrupt, store.load(c));
}

static void test_missing_fields_fall_back_to_defaults() {
    // Forward compatibility: an older blob simply lacks keys a newer firmware knows.
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig, R"({"version":1,"wifi":{"ssid":"minimaal"}})");

    Configuration c;
    TEST_ASSERT_EQUAL(LoadResult::Migrated, store.load(c));
    TEST_ASSERT_EQUAL_STRING("minimaal", c.wifi.ssid.c_str());
    TEST_ASSERT_EQUAL_UINT32(10, c.polling.intervalSeconds);  // default
    TEST_ASSERT_TRUE(c.security.readOnlyMode);                // default, and it matters
}

static void test_the_stored_blob_fits_nvs_comfortably() {
    // NVS caps a string entry at 4000 bytes. With every field at its maximum length the blob
    // must still fit, or a legal configuration would be unsaveable.
    Configuration c;
    c.bridgeName             = std::string(64, 'x');
    c.wifi.ssid              = std::string(32, 'x');
    c.wifi.password          = std::string(64, 'x');
    c.wifi.hostname          = std::string(32, 'x');
    c.mqtt.host              = std::string(128, 'x');
    c.mqtt.username          = std::string(64, 'x');
    c.mqtt.password          = std::string(128, 'x');
    c.mqtt.baseTopic         = std::string(64, 'x');
    c.mqtt.discoveryPrefix   = std::string(64, 'x');
    c.driver.id              = std::string(64, 'x');
    c.security.adminUsername = std::string(32, 'x');
    c.security.adminPassword = std::string(64, 'x');
    c.driver.options["layout"] = std::string(128, 'x');

    c.wifi.ip      = "192.168.100.200";
    c.wifi.gateway = "192.168.100.254";
    c.wifi.subnet  = "255.255.255.0";
    c.wifi.dns1    = "192.168.100.253";
    c.wifi.dns2    = "192.168.100.252";

    ConfigError e;
    TEST_ASSERT_TRUE_MESSAGE(validate(c, e), "a maximal config must still be valid");
    std::string blob;
    TEST_ASSERT_TRUE(serializeConfigForStorage(c, blob));
    TEST_ASSERT_TRUE(blob.size() < kMaxStoredConfigBytes);

    // The property that actually matters: even everything-at-maximum leaves a good part of the
    // entry free, so the next field to be added is not a cliff. 2100 of 3900 leaves 46%, so
    // the next trip is the moment to look at the blob's shape rather than raise it again.
    TEST_ASSERT_TRUE_MESSAGE(blob.size() < 2100, std::to_string(blob.size()).c_str());

    std::string typical;
    TEST_ASSERT_TRUE(serializeConfigForStorage(provisionedConfig(), typical));
    // A canary, not a limit. Raise it deliberately, with the numbers written down: a threshold
    // quietly nudged whenever it trips stops being evidence of anything.
    TEST_ASSERT_TRUE_MESSAGE(typical.size() < 1200, std::to_string(typical.size()).c_str());
}

/// Whatever storage accepts, the API must be able to show.
///
/// Every save goes through serializeConfigForStorage first, so a configuration that reaches
/// GET /api/v1/config or the answer to a PATCH measured at most kMaxStoredConfigBytes there.
/// The two documents share config_sections::writeCommon and differ only in credentials against
/// *_set flags. Measured: the API view is 1 byte larger than the blob, 25 with
/// reboot_required, when every credential is at its shortest. That is the case built here: a
/// longer credential grows the blob and not the API view.
///
/// If this fails, serializeConfig gained something the blob does not carry, or one of the two
/// bounds moved. A bridge with a large configuration would then save it and answer every later
/// GET /api/v1/config with 500.
static void test_whatever_storage_accepts_the_api_can_show() {
    Configuration c;
    c.wifi.password.clear();
    c.mqtt.username.clear();
    c.mqtt.password.clear();
    c.security.adminUsername = "a";  // validate() refuses an empty one
    c.security.adminPassword.clear();

    // Pad a field both documents carry until the blob sits exactly on its bound. No name is
    // this long; only the size matters, and neither serialiser validates.
    std::string blob;
    TEST_ASSERT_TRUE(serializeConfigForStorage(c, blob));
    c.bridgeName.append(kMaxStoredConfigBytes - blob.size(), 'x');
    TEST_ASSERT_TRUE(serializeConfigForStorage(c, blob));
    TEST_ASSERT_EQUAL_UINT32(kMaxStoredConfigBytes, blob.size());

    std::string body;
    const bool  reboot = false;  // the longer of its two values
    TEST_ASSERT_TRUE_MESSAGE(
        serializeConfig(c, body, kMaxConfigResponseBytes, &reboot),
        "a configuration storage accepts no longer fits kMaxConfigResponseBytes: the bridge "
        "would save it and then answer GET /api/v1/config with 500");
}

static Configuration staticConfig() {
    auto c         = provisionedConfig();
    c.wifi.ip      = "192.168.1.50";
    c.wifi.gateway = "192.168.1.1";
    c.wifi.subnet  = "255.255.255.0";
    c.wifi.dns1    = "192.168.1.1";
    return c;
}

/// Whatever the writer emits, the reader must take back — all of it.
///
/// Serialise, parse, serialise again: if the reader ignores a field the writer produced, the
/// second blob differs and this fails, naming nothing in particular but failing reliably. That
/// is the point — it needs no per-field maintenance, so it keeps working for fields nobody has
/// thought of yet.
///
/// A key added to writeCommon and forgotten in deserializeConfigFromStorage would, for example,
/// save a static address and come back on DHCP after a reboot. The writer-vs-writer drift check
/// cannot see that: it compares the two documents to each other, and both are correct.
static void test_everything_the_writer_emits_the_reader_takes_back() {
    auto c = staticConfig();
    c.additionalDevices.push_back([] {
        DriverSettings d;
        d.id                = "sunspec";
        d.options["unit_id"] = "2";
        return d;
    }());
    c.relays.roles          = {"drm0", "drm5"};
    c.relays.enabled        = true;
    c.serial.enabled        = true;
    c.serial.profile.parity = SerialParity::Even;
    c.updates.checkEnabled  = false;
    c.logLevel              = LogLevel::Debug;

    std::string first;
    TEST_ASSERT_TRUE(serializeConfigForStorage(c, first));

    Configuration back;
    TEST_ASSERT_EQUAL(LoadResult::Ok, deserializeConfigFromStorage(first, back));

    std::string second;
    TEST_ASSERT_TRUE(serializeConfigForStorage(back, second));
    TEST_ASSERT_EQUAL_STRING_MESSAGE(first.c_str(), second.c_str(),
                                     "a field the writer emits is not read back");
}

// --- static addressing ------------------------------------------------------------------------
//
// Each of these refuses a configuration that would otherwise be stored, applied at the next
// boot, and leave a bridge unreachable at whatever height it is mounted. The PATCH handler is
// the last moment anyone is looking at it, so that is where they live.

static void test_a_sound_static_configuration_is_accepted() {
    ConfigError e;
    TEST_ASSERT_TRUE_MESSAGE(validate(staticConfig(), e), e.field.c_str());
}

static void test_an_empty_ip_means_dhcp_and_needs_nothing_else() {
    auto        c = provisionedConfig();
    ConfigError e;
    TEST_ASSERT_TRUE(validate(c, e));
    TEST_ASSERT_FALSE(c.wifi.staticIp());
}

/// A gateway left behind after clearing the address is a half-configuration that reads as if it
/// were in effect. Refused so the form cannot lie about what the bridge will do.
static void test_leftover_fields_without_an_ip_are_refused() {
    auto        c = provisionedConfig();
    ConfigError e;
    c.wifi.gateway = "192.168.1.1";
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("wifi.gateway", e.field.c_str());
}

static void test_the_address_fields_must_parse() {
    ConfigError e;
    struct { const char* value; const char* field; } cases[] = {
        {"192.168.1", "wifi.ip"},
        {"010.0.0.5", "wifi.ip"},
        {"not-an-ip", "wifi.ip"},
    };
    for (const auto& tc : cases) {
        auto c    = staticConfig();
        c.wifi.ip = tc.value;
        TEST_ASSERT_FALSE_MESSAGE(validate(c, e), tc.value);
        TEST_ASSERT_EQUAL_STRING(tc.field, e.field.c_str());
    }
}

/// The mask rule is not style. WiFiSTAClass::config() reinterprets its arguments as the ESP8266
/// ordering when the mask's first octet is not 255 -- so an odd mask does not fail, it silently
/// configures a different gateway.
static void test_a_mask_the_arduino_core_would_reinterpret_is_refused() {
    ConfigError e;
    for (const char* mask : {"0.0.0.0", "255.0.255.0", "128.0.0.0", "255.255.255.255"}) {
        auto c        = staticConfig();
        c.wifi.subnet = mask;
        TEST_ASSERT_FALSE_MESSAGE(validate(c, e), mask);
        TEST_ASSERT_EQUAL_STRING("wifi.subnet", e.field.c_str());
    }
}

static void test_an_unreachable_gateway_is_refused() {
    auto        c  = staticConfig();
    ConfigError e;
    c.wifi.gateway = "10.0.0.1";  // not inside 192.168.1.0/24
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("wifi.gateway", e.field.c_str());
}

static void test_the_network_and_broadcast_addresses_are_refused() {
    ConfigError e;
    auto        c = staticConfig();
    c.wifi.ip     = "192.168.1.0";
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("wifi.ip", e.field.c_str());

    c         = staticConfig();
    c.wifi.ip = "192.168.1.255";
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("wifi.ip", e.field.c_str());
}

static void test_taking_the_gateways_own_address_is_refused() {
    auto        c = staticConfig();
    ConfigError e;
    c.wifi.ip     = c.wifi.gateway;
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("wifi.ip", e.field.c_str());
}

/// A gateway on the subnet is not enough: the network and broadcast addresses are not hosts, and
/// a default route to either is accepted, stored and dead.
static void test_a_gateway_on_the_network_or_broadcast_address_is_refused() {
    ConfigError e;
    for (const char* gw : {"192.168.1.255", "192.168.1.0"}) {
        auto c         = staticConfig();
        c.wifi.ip      = "192.168.1.50";
        c.wifi.subnet  = "255.255.255.0";
        c.wifi.gateway = gw;
        TEST_ASSERT_FALSE(validate(c, e));
        TEST_ASSERT_EQUAL_STRING("wifi.gateway", e.field.c_str());
    }
}

/// With no DNS the stack resolves nothing: the bridge boots, answers on its address, looks
/// healthy -- and never syncs its clock, because pool.ntp.org is a name. Nothing throws, so the
/// PATCH is the only moment anyone is looking.
static void test_a_static_address_with_no_dns_is_refused_while_a_name_is_configured() {
    ConfigError e;

    auto c      = staticConfig();
    c.wifi.dns1 = "";
    c.wifi.dns2 = "";
    c.ntp.enabled = true;
    c.ntp.server  = "pool.ntp.org";
    TEST_ASSERT_FALSE_MESSAGE(validate(c, e), "a named NTP server needs a resolver");
    TEST_ASSERT_EQUAL_STRING("wifi.dns1", e.field.c_str());

    // An MQTT broker named rather than numbered is the same problem.
    c            = staticConfig();
    c.wifi.dns1  = "";
    c.wifi.dns2  = "";
    c.ntp.server = "192.168.1.1";  // numbered, so NTP is fine
    c.mqtt.enabled = true;
    c.mqtt.host    = "homeassistant.local";
    TEST_ASSERT_FALSE_MESSAGE(validate(c, e), "a named broker needs a resolver");
    TEST_ASSERT_EQUAL_STRING("wifi.dns1", e.field.c_str());
}

/// ...and the complement: everything numbered needs no resolver, so demanding one would be a
/// rule that refuses a perfectly workable network.
static void test_no_dns_is_fine_when_nothing_is_configured_by_name() {
    auto c         = staticConfig();
    c.wifi.dns1    = "";
    c.wifi.dns2    = "";
    c.ntp.enabled  = true;
    c.ntp.server   = "192.168.1.1";
    c.mqtt.enabled = true;
    c.mqtt.host    = "192.168.1.10";
    ConfigError e;
    TEST_ASSERT_TRUE_MESSAGE(validate(c, e), e.field.c_str());

    // A disabled output does not count either -- its host is never resolved.
    c.mqtt.enabled = false;
    c.mqtt.host    = "homeassistant.local";
    TEST_ASSERT_TRUE_MESSAGE(validate(c, e), e.field.c_str());
}

/// ntp.use_dhcp means "take the server from the DHCP lease" -- and a static address has no
/// lease. Index 0 is never filled, and with an empty ntp.server index 1 is never set either, so
/// NTP runs with no server at all: the clock never syncs and every log line stays stamped from
/// uptime. The DHCP path may leave the server empty
/// because the lease covers it; that reasoning does not survive a static address.
static void test_a_static_address_needs_an_ntp_server_even_with_use_dhcp_on() {
    auto c        = staticConfig();
    c.ntp.enabled = true;
    c.ntp.useDhcp = true;
    c.ntp.server.clear();
    ConfigError e;
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("ntp.server", e.field.c_str());

    // Naming one is enough -- use_dhcp then merely means "prefer the lease if there ever is one".
    c.ntp.server = "192.168.1.1";
    TEST_ASSERT_TRUE_MESSAGE(validate(c, e), e.field.c_str());

    // And on DHCP the empty server stays legal, because the lease really does supply it.
    auto d        = provisionedConfig();
    d.ntp.enabled = true;
    d.ntp.useDhcp = true;
    d.ntp.server.clear();
    TEST_ASSERT_TRUE_MESSAGE(validate(d, e), e.field.c_str());
}

static void test_static_addressing_round_trips_through_storage_and_patch() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    TEST_ASSERT_TRUE(store.save(staticConfig()));

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(loaded));
    TEST_ASSERT_EQUAL_STRING("192.168.1.50", loaded.wifi.ip.c_str());
    TEST_ASSERT_EQUAL_STRING("255.255.255.0", loaded.wifi.subnet.c_str());
    TEST_ASSERT_TRUE(loaded.wifi.staticIp());

    // Back to DHCP: clearing every field is a legal patch, and must leave nothing behind.
    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(
        R"({"wifi":{"ip":"","gateway":"","subnet":"","dns1":"","dns2":""}})", loaded, e));
    TEST_ASSERT_FALSE(loaded.wifi.staticIp());
    TEST_ASSERT_TRUE(validate(loaded, e));
    TEST_ASSERT_TRUE(loaded.wifi.gateway.empty());
}

/// The network is read once, between WiFi.mode() and WiFi.begin(). Changing it live would tear
/// down every listening socket underneath the request that asked for the change.
static void test_changing_the_address_requires_a_restart() {
    const auto before = staticConfig();
    auto       after  = before;
    after.wifi.ip     = "192.168.1.51";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(before, after));

    after         = before;
    after.wifi.dns2 = "9.9.9.9";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(before, after));

    after            = before;
    after.bridgeName = "Something else";
    TEST_ASSERT_FALSE(configChangeRequiresReboot(before, after));
}

static void test_overlong_strings_are_refused_at_the_boundary() {
    // A 400 naming the field, not an opaque 500 at save time.
    Configuration c;
    ConfigError   e;
    c.bridgeName = std::string(65, 'x');
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("bridge_name", e.field.c_str());

    c = Configuration{};
    c.wifi.ssid = std::string(33, 'x');  // 802.11 caps an SSID at 32
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("wifi.ssid", e.field.c_str());

    c = Configuration{};
    c.wifi.password = std::string(65, 'x');  // WPA2 PSK max
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("wifi.password", e.field.c_str());

    c = Configuration{};
    c.driver.options["layout"] = std::string(129, 'x');
    TEST_ASSERT_FALSE(validate(c, e));
}

// --- provisioning state machine ---------------------------------------------------------------

static void test_no_credentials_means_portal() {
    const ProvisioningPolicy p;
    TEST_ASSERT_EQUAL(ProvisioningState::NeedsProvisioning,
                      decideState(p, /*hasCredentials=*/false, /*connected=*/false, 0));
}

static void test_a_few_failures_keep_trying_rather_than_open_a_portal() {
    // A router rebooting, or the bridge waking before the AP does, must not drop the device
    // off the network into a portal nobody is watching.
    const ProvisioningPolicy p;
    for (uint32_t i = 0; i < p.failuresBeforePortal; ++i) {
        TEST_ASSERT_EQUAL(ProvisioningState::Connecting, decideState(p, true, false, i));
    }
}

static void test_enough_failures_open_the_portal() {
    // The only way out of a wrong password that keeps the rest of the settings: the BOOT-hold
    // factory reset wipes everything, and a plain reset button only reboots.
    const ProvisioningPolicy p;
    TEST_ASSERT_EQUAL(ProvisioningState::PortalAfterFailures,
                      decideState(p, true, false, p.failuresBeforePortal));
    TEST_ASSERT_EQUAL(ProvisioningState::PortalAfterFailures,
                      decideState(p, true, false, 1000));
}

static void test_connecting_always_beats_the_failure_history() {
    // A router that comes back must pull the device out of the portal by itself.
    const ProvisioningPolicy p;
    TEST_ASSERT_EQUAL(ProvisioningState::Connected, decideState(p, true, true, 9999));
}

static void test_the_portal_threshold_is_configurable() {
    ProvisioningPolicy p;
    p.failuresBeforePortal = 2;
    TEST_ASSERT_EQUAL(ProvisioningState::Connecting, decideState(p, true, false, 1));
    TEST_ASSERT_EQUAL(ProvisioningState::PortalAfterFailures, decideState(p, true, false, 2));
}

static void test_retry_backoff_is_bounded() {
    const ProvisioningPolicy p;
    TEST_ASSERT_EQUAL_UINT32(p.initialRetryMs, retryDelayMs(p, 1));
    TEST_ASSERT_EQUAL_UINT32(4000, retryDelayMs(p, 2));
    TEST_ASSERT_EQUAL_UINT32(8000, retryDelayMs(p, 3));
    // Capped: the AP may return at any moment and must be noticed within a minute.
    TEST_ASSERT_EQUAL_UINT32(p.maxRetryMs, retryDelayMs(p, 50));
    TEST_ASSERT_EQUAL_UINT32(p.maxRetryMs, retryDelayMs(p, 100000));
}

static void test_setup_ssid_is_stable_and_distinguishable() {
    const MacAddress a{0x24, 0x6F, 0x28, 0x11, 0xA1, 0xB2};
    const MacAddress b{0x24, 0x6F, 0x28, 0x11, 0xC3, 0xD4};
    TEST_ASSERT_EQUAL_STRING("Heliograph-Setup-A1B2", setupApSsid(a).c_str());
    // Two bridges being provisioned in one room must not present the same SSID.
    TEST_ASSERT_EQUAL_STRING("Heliograph-Setup-C3D4", setupApSsid(b).c_str());
}

// --- OTA ------------------------------------------------------------------------------------

static void test_firmware_magic_is_recognised() {
    const uint8_t good[] = {0xE9, 0x06, 0x02, 0x20};
    TEST_ASSERT_TRUE(looksLikeFirmware(good, sizeof(good)));
}

static void test_non_firmware_is_rejected() {
    // The realistic mistakes: a filesystem image, a zip, or an HTML error page a proxy
    // substituted for the download.
    const uint8_t html[] = {'<', '!', 'D', 'O'};
    const uint8_t zip[]  = {'P', 'K', 0x03, 0x04};
    TEST_ASSERT_FALSE(looksLikeFirmware(html, sizeof(html)));
    TEST_ASSERT_FALSE(looksLikeFirmware(zip, sizeof(zip)));
    TEST_ASSERT_FALSE(looksLikeFirmware(nullptr, 0));
    TEST_ASSERT_FALSE(looksLikeFirmware(html, 0));
}

// The override has to survive the restart. Discovery reports the profile the device answered
// at and the wizard saves it; if NVS does not carry it, setup() configures the driver's own
// first profile and the inverter that was just positively identified goes quiet.
static void test_a_serial_override_survives_a_restart() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    c.serial.enabled                  = true;
    c.serial.profile.baudRate         = 4800;
    c.serial.profile.parity           = SerialParity::Even;
    c.serial.profile.stopBits         = 2;
    TEST_ASSERT_TRUE(store.save(c));

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(loaded));
    TEST_ASSERT_TRUE(loaded.serial.enabled);
    TEST_ASSERT_EQUAL_UINT32(4800, loaded.serial.profile.baudRate);
    TEST_ASSERT_EQUAL(SerialParity::Even, loaded.serial.profile.parity);
    TEST_ASSERT_EQUAL_UINT8(2, loaded.serial.profile.stopBits);
}

// A blob written by a firmware from before this field existed -- written raw, because saving
// through the current code would emit the section and prove nothing. It must load as "the
// driver decides", which is exactly what those bridges are already doing; anything else would
// change the line under a working install on a firmware update.
static void test_a_config_without_a_serial_section_keeps_the_driver_in_charge() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":1,"bridge_name":"Zolder","wifi":{"ssid":"thuisnetwerk"},)"
                  R"("driver":{"id":"eversolar_legacy"}})");

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Migrated, store.load(loaded));
    TEST_ASSERT_FALSE(loaded.serial.enabled);
    // ...and the defaults underneath are the driver-neutral ones, not zeroes that would
    // configure an impossible line if the flag were ever flipped by hand.
    TEST_ASSERT_EQUAL_UINT32(9600, loaded.serial.profile.baudRate);
    TEST_ASSERT_EQUAL_UINT8(8, loaded.serial.profile.dataBits);
}

// Three inverters on one bus is a configuration, so it has to survive the reboot that makes it
// take effect at all.
static void test_extra_devices_survive_a_restart() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    c.additionalDevices.push_back(test::configuredDevice("modbus_profile", {{"unit_id", "2"}}));
    c.additionalDevices.push_back(test::configuredDevice("modbus_profile", {{"unit_id", "3"}}));
    TEST_ASSERT_TRUE(store.save(c));

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(loaded));
    TEST_ASSERT_EQUAL_UINT32(2, loaded.additionalDevices.size());
    TEST_ASSERT_EQUAL_STRING("modbus_profile", loaded.additionalDevices[0].id.c_str());
    TEST_ASSERT_EQUAL_STRING("2", loaded.additionalDevices[0].options["unit_id"].c_str());
    TEST_ASSERT_EQUAL_STRING("3", loaded.additionalDevices[1].options["unit_id"].c_str());
}

// A blob written before this field existed -- raw, because saving through the current code
// would emit the section and prove nothing. Must load as one device, which is what those
// bridges are already doing.
static void test_a_config_without_the_device_list_stays_single_device() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":1,"bridge_name":"Zolder","wifi":{"ssid":"thuisnetwerk"},)"
                  R"("driver":{"id":"eversolar_legacy"}})");

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Migrated, store.load(loaded));
    TEST_ASSERT_TRUE(loaded.additionalDevices.empty());
    TEST_ASSERT_EQUAL_STRING("eversolar_legacy", loaded.driver.id.c_str());
}

// A stored entry with no driver id is dropped rather than loaded: validate() would refuse the
// whole configuration for it, and refusing to boot over one corrupted list entry is worse than
// polling one inverter fewer.
static void test_a_nameless_stored_device_is_dropped_not_fatal() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":1,"wifi":{"ssid":"thuisnetwerk"},)"
                  R"("driver":{"id":"eversolar_legacy"},)"
                  R"("additional_devices":[{"options":{"unit_id":"2"}},{"driver_id":"sunspec"}]})");

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Migrated, store.load(loaded));
    TEST_ASSERT_EQUAL_UINT32(1, loaded.additionalDevices.size());
    TEST_ASSERT_EQUAL_STRING("sunspec", loaded.additionalDevices[0].id.c_str());
    ConfigError e;
    TEST_ASSERT_TRUE(validate(loaded, e));  // and what survived is saveable
}

// Config version 2: the table-driven Modbus driver's id stopped naming one vendor.
//
// Without this migration a stored driver id would match no compiled-in driver: no inverter at
// all, and nothing on the dashboard to say why. Both places an id is stored have to move:
// migrating only the primary driver leaves a three-inverter bus reporting one inverter, and a
// dashboard that still shows data looks like a working bridge.
static void test_the_renamed_profile_driver_id_is_migrated_everywhere() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":1,"wifi":{"ssid":"thuisnetwerk"},)"
                  R"("driver":{"id":"growatt_modbus","options":{"profile":"mic_tl_x"}},)"
                  R"("additional_devices":[{"driver_id":"growatt_modbus","options":{"unit_id":"2"}},)"
                  R"({"driver_id":"eversolar_legacy","options":{}}]})");

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Migrated, store.load(loaded));
    TEST_ASSERT_EQUAL_STRING("modbus_profile", loaded.driver.id.c_str());
    TEST_ASSERT_EQUAL_UINT32(2, loaded.additionalDevices.size());
    TEST_ASSERT_EQUAL_STRING("modbus_profile", loaded.additionalDevices[0].id.c_str());
    // Untouched: the rename applies to exactly one id, and a migration that rewrote every
    // driver id would be a far worse bug than the one it fixes.
    TEST_ASSERT_EQUAL_STRING("eversolar_legacy", loaded.additionalDevices[1].id.c_str());
    // The profile selection rides along. It is the register map, so losing it would silently
    // fall back to the default profile -- another vendor's map, reporting plausible wrong values.
    TEST_ASSERT_EQUAL_STRING("mic_tl_x", loaded.driver.options.at("profile").c_str());
}

/// Which device ids were announced to the broker is the one fact nothing else survives a reboot
/// knowing -- without it a removed device's retained Home Assistant entities can never be
/// cleared. Kept out of Configuration on purpose: it is not a user setting, must not appear in
/// GET /config, and must not take part in the reboot-required diff.
///
/// The prefixes are recorded WITH the ids, because every topic MqttOutput builds comes from the
/// current configuration: once base_topic or discovery_prefix changes there is nothing left that
/// knows where the previous tree was.
static void test_the_announcement_records_the_tree_it_went_to() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);

    mqtt::AnnouncementRecord record;
    record.baseTopic       = "solarbridge";
    record.discoveryPrefix = "homeassistant";
    record.devices         = {{"eversolar_legacy-16", true}, {"modbus_profile-2", false}};
    TEST_ASSERT_TRUE(store.setAnnouncement(record));

    ConfigurationStore reloaded(backend);
    const auto         back = reloaded.announcement();
    TEST_ASSERT_TRUE(back.prefixesKnown());
    TEST_ASSERT_EQUAL_STRING("solarbridge", back.baseTopic.c_str());
    TEST_ASSERT_EQUAL_STRING("homeassistant", back.discoveryPrefix.c_str());
    TEST_ASSERT_EQUAL_UINT32(2, back.devices.size());
    TEST_ASSERT_TRUE(back.devices[0].primary);
    TEST_ASSERT_FALSE(back.devices[1].primary);
    TEST_ASSERT_EQUAL_STRING("modbus_profile-2", back.devices[1].id.c_str());
}

/// Both older shapes still read. Their ids survive; their prefixes are UNKNOWN rather than
/// assumed to be the defaults -- a record that never said where its topics went must not be
/// read as saying they were somewhere in particular, or a later cleanup would aim at the tree
/// that is live right now.
static void test_older_announcement_records_still_read_with_unknown_prefixes() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);

    // Oldest: bare strings, before the primary flag existed.
    backend.write(kStorageKeyAnnounced, R"(["eversolar_legacy-16","modbus_profile-2"])");
    auto bare = store.announcement();
    TEST_ASSERT_FALSE(bare.prefixesKnown());
    TEST_ASSERT_EQUAL_UINT32(2, bare.devices.size());
    TEST_ASSERT_FALSE_MESSAGE(bare.devices[0].primary, "a bare string always meant non-primary");

    // Second: objects with the flag, still no tree.
    backend.write(kStorageKeyAnnounced,
                  R"([{"id":"eversolar_legacy-16","primary":true}])");
    auto flagged = store.announcement();
    TEST_ASSERT_FALSE(flagged.prefixesKnown());
    TEST_ASSERT_EQUAL_UINT32(1, flagged.devices.size());
    TEST_ASSERT_TRUE(flagged.devices[0].primary);

    // Unreadable bookkeeping is forgotten, never fatal.
    backend.write(kStorageKeyAnnounced, "{not json");
    TEST_ASSERT_EQUAL_UINT32(0, store.announcement().devices.size());
}

static void test_announced_devices_round_trip_and_start_empty() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    TEST_ASSERT_TRUE(store.announcement().devices.empty());

    mqtt::AnnouncementRecord announced;
    announced.baseTopic       = "heliograph";
    announced.discoveryPrefix = "homeassistant";
    announced.devices         = {{"modbus_profile-1", true}, {"modbus_profile-2", false}};
    TEST_ASSERT_TRUE(store.setAnnouncement(announced));
    const auto back = store.announcement().devices;
    TEST_ASSERT_EQUAL_UINT32(2, back.size());
    TEST_ASSERT_EQUAL_STRING("modbus_profile-2", back[1].id.c_str());
    // Which tree a device was announced on is half the fact: without it, a device promoted into
    // the `driver` slot keeps its id, is never seen as removed, and leaves its whole per-device
    // entity set behind forever.
    TEST_ASSERT_TRUE(back[0].primary);
    TEST_ASSERT_FALSE(back[1].primary);

    // Removing the last device must be storable as such, not indistinguishable from "never set".
    TEST_ASSERT_TRUE(store.setAnnouncement({}));
    TEST_ASSERT_TRUE(store.announcement().devices.empty());
}

// The key used to hold a plain array of ids. Reading one back as non-primary is not a
// courtesy: it is what those entries meant, so a bridge upgraded across the change still clears
// its per-device topics instead of starting from nothing.
static void test_announced_bookkeeping_reads_the_flat_id_list() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyAnnounced, R"(["eversolar-1","modbus_profile-2"])");

    const auto back = store.announcement().devices;
    TEST_ASSERT_EQUAL_UINT32(2, back.size());
    TEST_ASSERT_EQUAL_STRING("eversolar-1", back[0].id.c_str());
    TEST_ASSERT_FALSE(back[0].primary);
    TEST_ASSERT_FALSE(back[1].primary);
}

// Unreadable bookkeeping is forgotten, never fatal: it lives in its own key precisely so it
// cannot take a working configuration down with it.
static void test_corrupt_announced_bookkeeping_is_not_fatal() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyAnnounced, "{not json");
    TEST_ASSERT_TRUE(store.announcement().devices.empty());

    auto c = provisionedConfig();
    TEST_ASSERT_TRUE(store.save(c));
    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(loaded));
}

// A factory reset erases the whole namespace, so the bookkeeping goes with it -- a bridge that
// has been wiped must not then try to clear topics for devices from a previous life.
static void test_a_factory_reset_forgets_what_was_announced() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    store.setAnnouncement({"heliograph", "homeassistant", {{"modbus_profile-1", true}}});
    TEST_ASSERT_TRUE(store.factoryReset());
    TEST_ASSERT_TRUE(store.announcement().devices.empty());
}

static void test_ota_rejects_a_non_firmware_upload_before_writing() {
    ota::OtaManager ota;
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(1024));

    const uint8_t html[] = {'<', '!', 'D', 'O', 'C'};
    TEST_ASSERT_EQUAL(ota::OtaResult::NotFirmware, ota.write(html, sizeof(html)));
    // Aborted, and nothing counted as written.
    TEST_ASSERT_FALSE(ota.running());
    TEST_ASSERT_EQUAL_size_t(0, ota.written());
    TEST_ASSERT_TRUE(ota.lastError().find("0xE9") != std::string::npos);
}

static void test_ota_accepts_a_firmware_upload() {
    ota::OtaManager ota;
    const uint8_t   image[] = {0xE9, 0x01, 0x02, 0x03, 0x04, 0x05};
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(sizeof(image)));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(image, sizeof(image)));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.end());
    TEST_ASSERT_EQUAL_size_t(sizeof(image), ota.written());
    TEST_ASSERT_FALSE(ota.running());
}

static void test_a_matching_hash_is_accepted() {
    ota::OtaManager ota;
    const uint8_t   image[] = {0xE9, 0x01, 0x02, 0x03, 0x04, 0x05};
    // Computed here rather than pasted, then fed back as the expectation: what this asserts is
    // that the accept path works end to end, with the wrong-hash case below carrying the real
    // weight.
    ota::Sha256 h;
    h.update(image, sizeof(image));
    const std::string digest = h.finishHex();

    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(sizeof(image), digest));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(image, sizeof(image)));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.end());
    TEST_ASSERT_EQUAL_STRING(digest.c_str(), ota.writtenSha256().c_str());
}

/// The case the whole feature turns on: every byte arrived, the flash was happy, and the image
/// is not the one that was promised. It must not reach end().
static void test_a_wrong_hash_is_refused() {
    ota::OtaManager ota;
    const uint8_t   image[] = {0xE9, 0x01, 0x02, 0x03, 0x04, 0x05};
    const std::string wrong(64, 'a');

    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(sizeof(image), wrong));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(image, sizeof(image)));
    TEST_ASSERT_EQUAL(ota::OtaResult::HashMismatch, ota.end());
    TEST_ASSERT_FALSE(ota.running());
    // Both digests named, so a corrupted download can be told from the wrong file entirely.
    TEST_ASSERT_NOT_NULL(std::strstr(ota.lastError().c_str(), ota.writtenSha256().c_str()));
    TEST_ASSERT_NOT_NULL(std::strstr(ota.lastError().c_str(), wrong.c_str()));
}

/// One flipped bit in the middle of a multi-chunk upload -- what a mangled LAN transfer looks
/// like, as opposed to a wholesale substitution.
static void test_a_single_corrupted_chunk_is_caught() {
    const uint8_t good[] = {0xE9, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    ota::Sha256   h;
    h.update(good, sizeof(good));
    const std::string expected = h.finishHex();

    uint8_t corrupted[sizeof(good)];
    std::memcpy(corrupted, good, sizeof(good));
    corrupted[4] ^= 0x01;

    ota::OtaManager ota;
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(sizeof(corrupted), expected));
    // Chunked, because that is how a body arrives and a hash that only worked on one big
    // buffer would pass every test and fail on a real upload.
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(corrupted, 3));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(corrupted + 3, 5));
    TEST_ASSERT_EQUAL(ota::OtaResult::HashMismatch, ota.end());
}

/// A hand-picked file from the settings page has nothing to compare against, and must keep
/// working exactly as before.
static void test_no_expected_hash_means_no_check() {
    ota::OtaManager ota;
    const uint8_t   image[] = {0xE9, 0x01, 0x02, 0x03};
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(sizeof(image)));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(image, sizeof(image)));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.end());
    // Still reported, so the settings page can show what it just flashed.
    TEST_ASSERT_EQUAL_size_t(64, ota.writtenSha256().size());
}

/// A malformed expectation is a refusal, not a comparison that happens to fail. An empty-ish
/// or truncated hash field must never mean "close enough".
static void test_a_malformed_expected_hash_refuses_the_image() {
    ota::OtaManager ota;
    const uint8_t   image[] = {0xE9, 0x01, 0x02, 0x03};
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(sizeof(image), "not-a-digest"));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(image, sizeof(image)));
    TEST_ASSERT_EQUAL(ota::OtaResult::HashMismatch, ota.end());
}

/// begin() has to clear the previous run's state. Without the reset a second upload would hash
/// the first one's bytes as well and fail for a reason nothing could explain.
static void test_a_second_upload_starts_from_a_clean_hash() {
    ota::OtaManager ota;
    const uint8_t   first[]  = {0xE9, 0xAA, 0xBB};
    const uint8_t   second[] = {0xE9, 0x01, 0x02, 0x03};

    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(sizeof(first)));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(first, sizeof(first)));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.end());

    ota::Sha256 h;
    h.update(second, sizeof(second));
    const std::string expected = h.finishHex();
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(sizeof(second), expected));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.write(second, sizeof(second)));
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.end());
}

static void test_ota_refuses_a_second_concurrent_upload() {
    ota::OtaManager ota;
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(1024));
    TEST_ASSERT_EQUAL(ota::OtaResult::AlreadyRunning, ota.begin(1024));
}

static void test_ota_refuses_more_data_than_announced() {
    ota::OtaManager ota;
    const uint8_t   image[] = {0xE9, 0x01, 0x02, 0x03};
    TEST_ASSERT_EQUAL(ota::OtaResult::Ok, ota.begin(2));
    TEST_ASSERT_EQUAL(ota::OtaResult::TooLarge, ota.write(image, sizeof(image)));
    TEST_ASSERT_FALSE(ota.running());
}

static void test_ota_write_without_begin_is_refused() {
    ota::OtaManager ota;
    const uint8_t   image[] = {0xE9, 0x01};
    TEST_ASSERT_EQUAL(ota::OtaResult::NotFinished, ota.write(image, sizeof(image)));
    TEST_ASSERT_EQUAL(ota::OtaResult::NotFinished, ota.end());
}

static void test_ota_end_without_any_data_is_refused() {
    // An empty POST must not mark an empty partition bootable.
    ota::OtaManager ota;
    ota.begin(1024);
    TEST_ASSERT_EQUAL(ota::OtaResult::NotFirmware, ota.end());
}

static void test_boot_is_confirmed_only_when_networked_and_settled() {
    using ota::kHealthyBootThresholdMs;
    using ota::shouldConfirmHealthyBoot;
    // Healthy: networked and past the threshold, not yet confirmed.
    TEST_ASSERT_TRUE(shouldConfirmHealthyBoot(true, kHealthyBootThresholdMs, false, false));
    TEST_ASSERT_TRUE(shouldConfirmHealthyBoot(true, kHealthyBootThresholdMs + 5000, false, false));
    // Already confirmed -> never again (latched by the caller).
    TEST_ASSERT_FALSE(shouldConfirmHealthyBoot(true, kHealthyBootThresholdMs + 5000, true, true));
    // No network -> unrecoverable image, allow rollback (do not confirm).
    TEST_ASSERT_FALSE(shouldConfirmHealthyBoot(false, kHealthyBootThresholdMs + 5000, false, false));
    // Too soon after boot -> not settled yet.
    TEST_ASSERT_FALSE(shouldConfirmHealthyBoot(true, kHealthyBootThresholdMs - 1, false, false));
    // Late WiFi (slow router) is fine: confirmation just waits until it connects.
    TEST_ASSERT_FALSE(shouldConfirmHealthyBoot(false, kHealthyBootThresholdMs + 120000, false, false));
    TEST_ASSERT_TRUE(shouldConfirmHealthyBoot(true, kHealthyBootThresholdMs + 120000, false, false));
}

// The bounded offline fallback: a healthy image behind a long router outage must not be
// silently rolled back by the next power blip. It confirms without WiFi once it has BOTH been
// up for the long threshold AND proven it does its actual job (a successful inverter poll).
// Either alone is not enough.
static void test_a_working_bridge_confirms_eventually_even_without_wifi() {
    using ota::kHealthyBootThresholdMs;
    using ota::kOfflineConfirmThresholdMs;
    using ota::shouldConfirmHealthyBoot;
    // Long-up AND polling successfully, no WiFi -> confirm (the fallback).
    TEST_ASSERT_TRUE(shouldConfirmHealthyBoot(false, kOfflineConfirmThresholdMs, false, true));
    // Long-up but never polled anything: superficially alive is not healthy -> roll back.
    TEST_ASSERT_FALSE(shouldConfirmHealthyBoot(false, kOfflineConfirmThresholdMs, false, false));
    // Polling fine but not up long enough: the fast path stays WiFi-gated.
    TEST_ASSERT_FALSE(
        shouldConfirmHealthyBoot(false, kOfflineConfirmThresholdMs - 1, false, true));
    // The fallback threshold is deliberately much longer than the fast path.
    TEST_ASSERT_TRUE(kOfflineConfirmThresholdMs >= 10 * kHealthyBootThresholdMs);
}

// The admin password is the only gate in front of every mutating route, so a new one has a
// floor. Checked when it is SET, not in validate(): see the next test for why.
static void test_a_new_admin_password_must_be_long_enough_and_cannot_be_cleared() {
    auto        c = provisionedConfig();
    const auto  before = c.security.adminPassword;
    ConfigError e;

    TEST_ASSERT_FALSE(applyConfigPatch(R"({"security":{"admin_password":"1234567"}})", c, e));
    TEST_ASSERT_EQUAL_STRING("security.admin_password", e.field.c_str());
    TEST_ASSERT_EQUAL_STRING(before.c_str(), c.security.adminPassword.c_str());  // untouched

    // Cleared, either way: every write would then answer not_configured, recoverable only on site.
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"security":{"admin_password":""}})", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"security":{"admin_password":null}})", c, e));
    TEST_ASSERT_EQUAL_STRING(before.c_str(), c.security.adminPassword.c_str());

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"security":{"admin_password":"12345678"}})", c, e));
    TEST_ASSERT_EQUAL_STRING("12345678", c.security.adminPassword.c_str());

    // A patch that does not touch the password is not affected by the rule, whatever is stored.
    c.security.adminPassword = "kort";
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"bridge_name":"dak"})", c, e));
    // Nor is re-sending the stored value: nothing is being set.
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"security":{"admin_password":"kort"}})", c, e));
}

// The rule must not reach validate(). validate() also judges the stored document at every boot,
// and one it refuses is reduced to WiFi and admin credentials: every bridge with a shorter
// password from before the rule would lose its settings on the first boot of the new firmware.
static void test_a_stored_short_admin_password_still_loads() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    auto               c = provisionedConfig();
    c.security.adminPassword = "kort";
    c.mqtt.host              = "broker.lan";
    TEST_ASSERT_TRUE(store.save(c));

    Configuration loaded;
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(loaded));
    TEST_ASSERT_EQUAL_STRING("kort", loaded.security.adminPassword.c_str());
    TEST_ASSERT_EQUAL_STRING("broker.lan", loaded.mqtt.host.c_str());
}

// A rollback must not bring a static-IP bridge back on a DHCP lease: bookmarks, the reverse
// proxy and the Home Assistant integration all point at the old address. The static address is
// identity too, and salvaged like the rest of it.
static void test_a_rollback_keeps_a_static_address() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":99,"wifi":{"ssid":"thuis","password":"geheim",)"
                  R"("hostname":"dak","ip":"192.168.20.254","gateway":"192.168.20.1",)"
                  R"("subnet":"255.255.255.0","dns1":"192.168.20.1"},)"
                  R"("security":{"admin_username":"admin","admin_password":"GeheimGenoeg"}})");
    Configuration c;
    TEST_ASSERT_EQUAL(LoadResult::FutureVersion, store.load(c));
    TEST_ASSERT_EQUAL_STRING("192.168.20.254", c.wifi.ip.c_str());
    TEST_ASSERT_EQUAL_STRING("192.168.20.1", c.wifi.gateway.c_str());
    TEST_ASSERT_EQUAL_STRING("255.255.255.0", c.wifi.subnet.c_str());
    TEST_ASSERT_EQUAL_STRING("192.168.20.1", c.wifi.dns1.c_str());
    // And the result is savable: the first settings change after the rollback must not fail.
    TEST_ASSERT_TRUE(store.save(c));
}

// Whatever is salvaged must pass validate(), or save() refuses every later change: the operator
// could not alter one setting until they found a field they never touched. A static address
// that is invalid next to the defaults it now sits beside (no DNS, and the default NTP server is
// a name), and a hostname this firmware does not accept, each fall back to what it would use.
static void test_a_salvage_that_would_block_every_save_falls_back() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":99,"wifi":{"ssid":"thuis","password":"geheim",)"
                  R"("hostname":"dak_noord","ip":"192.168.20.254","gateway":"192.168.20.1",)"
                  R"("subnet":"255.255.255.0"},)"
                  R"("security":{"admin_username":"admin","admin_password":"GeheimGenoeg"}})");
    Configuration c;
    TEST_ASSERT_EQUAL(LoadResult::FutureVersion, store.load(c));
    TEST_ASSERT_EQUAL_STRING("thuis", c.wifi.ssid.c_str());  // identity still kept
    TEST_ASSERT_TRUE(c.wifi.ip.empty());                     // DHCP, whole
    TEST_ASSERT_TRUE(c.wifi.gateway.empty());
    TEST_ASSERT_EQUAL_STRING(Configuration{}.wifi.hostname.c_str(), c.wifi.hostname.c_str());
    TEST_ASSERT_TRUE(store.save(c));
}

// Only the field validate() names is reset, so a good hostname survives a bad username. And the
// Corrupt path (a stored document that no longer validates) takes the same fallbacks, with an
// address that lacks its gateway dropped whole.
static void test_a_refused_document_resets_only_the_salvaged_field_that_fails() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    const std::string  longUser(40, 'u');  // salvage takes up to 64, validate() allows 32
    backend.write(kStorageKeyConfig,
                  std::string(R"({"version":2,"bridge_name":")") + std::string(80, 'x') +
                      R"(","wifi":{"ssid":"thuis","password":"geheim","hostname":"dak",)"
                      R"("ip":"192.168.20.254"},"security":{"admin_username":")" + longUser +
                      R"(","admin_password":"GeheimGenoeg"}})");
    Configuration c;
    TEST_ASSERT_EQUAL(LoadResult::Corrupt, store.load(c));  // bridge_name too long
    TEST_ASSERT_EQUAL_STRING("dak", c.wifi.hostname.c_str());
    TEST_ASSERT_EQUAL_STRING(Configuration{}.security.adminUsername.c_str(),
                             c.security.adminUsername.c_str());
    TEST_ASSERT_TRUE(c.wifi.ip.empty());  // no gateway: not an address
    TEST_ASSERT_TRUE(store.save(c));
    // Both left-outs are reported for the boot log (logged by main after tzset, not here).
    TEST_ASSERT_EQUAL(2, static_cast<int>(store.salvageNotes().size()));
}

// A bad hostname must not sink a good address: the identity fields are repaired first, the
// address is judged on its own.
static void test_a_bad_hostname_does_not_cost_a_good_static_address() {
    MemoryBackend      backend;
    ConfigurationStore store(backend);
    backend.write(kStorageKeyConfig,
                  R"({"version":99,"wifi":{"ssid":"thuis","password":"geheim",)"
                  R"("hostname":"dak_noord","ip":"192.168.20.254","gateway":"192.168.20.1",)"
                  R"("subnet":"255.255.255.0","dns1":"192.168.20.1"},)"
                  R"("security":{"admin_username":"admin","admin_password":"GeheimGenoeg"}})");
    Configuration c;
    TEST_ASSERT_EQUAL(LoadResult::FutureVersion, store.load(c));
    TEST_ASSERT_EQUAL_STRING("192.168.20.254", c.wifi.ip.c_str());
    TEST_ASSERT_EQUAL_STRING(Configuration{}.wifi.hostname.c_str(), c.wifi.hostname.c_str());
    TEST_ASSERT_EQUAL(1, static_cast<int>(store.salvageNotes().size()));
    TEST_ASSERT_TRUE(store.save(c));

    // A clean load leaves nothing to report.
    TEST_ASSERT_EQUAL(LoadResult::Ok, store.load(c));
    TEST_ASSERT_EQUAL(0, static_cast<int>(store.salvageNotes().size()));
}

// --- every field, every path ----------------------------------------------------------------
//
// A configuration field is spelled out separately in the storage writer, the storage loader, the
// PATCH merge and the reboot classification. One forgotten there fails quietly: a setting that
// is accepted and shown, then lost on the next reboot, or saved without the restart it needs.
//
// leaves() flattens a configuration into one tuple of references, one per field. MEMBERS()
// binds and ties the same list of names, so the two cannot drift apart: a member added to a
// struct breaks the binding, and naming it there is what makes it a leaf. A new nested settings
// type falls through to the field case, where it has no operator== and the comparisons below
// stop compiling until it gets a branch of its own.

#define MEMBERS(object, ...)           \
    [&]() {                           \
        auto& [__VA_ARGS__] = object; \
        return std::tie(__VA_ARGS__); \
    }()

template <class Tuple>
auto leavesOfAll(Tuple members);

template <class T>
auto leaves(T& v) {
    using U = std::remove_const_t<T>;
    if constexpr (std::is_same_v<U, Configuration>) {
        return leavesOfAll(MEMBERS(v, bridgeName, wifi, mqtt, modbus, polling, driver,
                                   additionalDevices, relays, control, ntp, updates, serial,
                                   security, logLevel));
    } else if constexpr (std::is_same_v<U, WifiConfig>) {
        return MEMBERS(v, ssid, password, hostname, ip, gateway, subnet, dns1, dns2);
    } else if constexpr (std::is_same_v<U, MqttSettings>) {
        return MEMBERS(v, enabled, host, port, username, password, baseTopic, discoveryPrefix,
                       discoveryEnabled, qos);
    } else if constexpr (std::is_same_v<U, ModbusSettings>) {
        return MEMBERS(v, enabled, port, unitId, diagnosticsUnitId, maxClients,
                       idleTimeoutSeconds, writeEnabled);
    } else if constexpr (std::is_same_v<U, PollingSettings>) {
        return MEMBERS(v, intervalSeconds);
    } else if constexpr (std::is_same_v<U, DriverSettings>) {
        return MEMBERS(v, id, options, label);
    } else if constexpr (std::is_same_v<U, RelaySettings>) {
        return MEMBERS(v, enabled, roles);
    } else if constexpr (std::is_same_v<U, ControlSettings>) {
        return MEMBERS(v, inverterWritesEnabled);
    } else if constexpr (std::is_same_v<U, NtpSettings>) {
        return MEMBERS(v, enabled, useDhcp, server, timezone, timezoneName);
    } else if constexpr (std::is_same_v<U, UpdateSettings>) {
        return MEMBERS(v, checkEnabled);
    } else if constexpr (std::is_same_v<U, SerialOverride>) {
        return leavesOfAll(MEMBERS(v, enabled, profile));
    } else if constexpr (std::is_same_v<U, SerialProfile>) {
        return MEMBERS(v, baudRate, parity, dataBits, stopBits, responseTimeoutMs);
    } else if constexpr (std::is_same_v<U, SecuritySettings>) {
        return MEMBERS(v, adminUsername, adminPassword, readOnlyMode);
    } else {
        return std::tie(v);  // a field
    }
}

template <class Tuple>
auto leavesOfAll(Tuple members) {
    return std::apply([](auto&... m) { return std::tuple_cat(leaves(m)...); }, members);
}

#undef MEMBERS

struct LeafSpec {
    const char* name;
    /// What configChangeRequiresReboot must answer when only this field changes.
    bool reboot;
    /// Left at its default in every fixture, so not covered by the round trips. Either
    /// validate() refuses every other value, so no configuration that loads carries one, or no
    /// path stores it at all. Named here, one by one, so nothing else can be left out.
    bool pinned = false;
};

// Same order as leaves(Configuration).
constexpr LeafSpec kLeafSpecs[] = {
    {"bridge_name", false},
    {"wifi.ssid", true},
    {"wifi.password", true},
    {"wifi.hostname", true},
    {"wifi.ip", true},
    {"wifi.gateway", true},
    {"wifi.subnet", true},
    {"wifi.dns1", true},
    {"wifi.dns2", true},
    {"mqtt.enabled", true},
    {"mqtt.host", true},
    {"mqtt.port", true},
    {"mqtt.username", true},
    {"mqtt.password", true},
    {"mqtt.base_topic", true},
    {"mqtt.discovery_prefix", true},
    {"mqtt.discovery_enabled", true},
    {"mqtt.qos", true},
    {"modbus.enabled", true},
    {"modbus.port", true},
    {"modbus.unit_id", true},
    {"modbus.diagnostics_unit_id", true},
    {"modbus.max_clients", true},
    {"modbus.idle_timeout_seconds", true},
    {"modbus.write_enabled", false, true},  // the TCP server takes no writes yet
    {"polling.interval_seconds", true},
    {"driver.id", true},
    {"driver.options", true},
    {"driver.label", true},
    {"additional_devices", true},
    {"relays.enabled", false},
    {"relays.roles", false},
    {"control.inverter_writes_enabled", false},
    {"ntp.enabled", true},
    {"ntp.use_dhcp", true},
    {"ntp.server", true},
    {"ntp.timezone", true},
    {"ntp.timezone_name", false},
    {"updates.check_enabled", false},
    {"serial.override", true},
    {"serial.baud_rate", true},
    {"serial.parity", true},
    {"serial.data_bits", true},
    {"serial.stop_bits", true},
    // Carried but governs nothing (see SerialOverride in configuration.h); never stored. No
    // restart either: SerialProfile::operator== leaves it out.
    {"serial.response_timeout_ms", false, true},
    {"security.admin_username", false},
    {"security.admin_password", false},
    {"security.read_only_mode", false},
    {"logging.level", false},
};

constexpr size_t kLeafCount =
    std::tuple_size_v<decltype(leaves(std::declval<const Configuration&>()))>;
static_assert(std::size(kLeafSpecs) == kLeafCount,
              "kLeafSpecs must list every leaf of leaves(Configuration), in the same order");

// Same order as leaves(DriverSettings), for an additional device's own fields.
constexpr const char* kDeviceLeafNames[] = {"driver_id", "options", "label"};
static_assert(std::size(kDeviceLeafNames) ==
                  std::tuple_size_v<decltype(leaves(std::declval<const DriverSettings&>()))>,
              "kDeviceLeafNames must list every leaf of leaves(DriverSettings), in the same order");

/// Calls f(std::integral_constant<size_t, I>) for every I below N.
template <size_t N, class F, size_t... I>
void forEachIndex(F&& f, std::index_sequence<I...>) {
    (f(std::integral_constant<size_t, I>{}), ...);
}
template <size_t N, class F>
void forEachIndex(F&& f) {
    forEachIndex<N>(std::forward<F>(f), std::make_index_sequence<N>{});
}
template <class F>
void forEachLeaf(F&& f) {
    forEachIndex<kLeafCount>(std::forward<F>(f));
}

/// Every field away from its default, and valid as a whole.
static Configuration everyFieldSet() {
    Configuration c;
    c.bridgeName                     = "Zolder";
    c.wifi.ssid                      = "thuisnetwerk";
    c.wifi.password                  = "GeheimWifiWachtwoord";
    c.wifi.hostname                  = "zolder-bridge";
    c.wifi.ip                        = "192.168.20.50";
    c.wifi.gateway                   = "192.168.20.1";
    c.wifi.subnet                    = "255.255.255.0";
    c.wifi.dns1                      = "192.168.20.1";
    c.wifi.dns2                      = "1.1.1.1";
    c.mqtt.enabled                   = true;
    c.mqtt.host                      = "192.168.20.5";
    c.mqtt.port                      = 1884;
    c.mqtt.username                  = "tim";
    c.mqtt.password                  = "GeheimMqttWachtwoord";
    c.mqtt.baseTopic                 = "zolder";
    c.mqtt.discoveryPrefix           = "ha";
    c.mqtt.discoveryEnabled          = false;
    c.mqtt.qos                       = 1;
    c.modbus.enabled                 = false;
    c.modbus.port                    = 1502;
    c.modbus.unitId                  = 7;
    c.modbus.diagnosticsUnitId       = 240;
    c.modbus.maxClients              = 8;
    c.modbus.idleTimeoutSeconds      = 0;
    c.polling.intervalSeconds        = 30;
    c.driver.id                      = "eversolar_legacy";
    c.driver.options["layout"]       = "dual";
    c.driver.label                   = "Schuur";
    c.additionalDevices              = {{"modbus_profile", {{"unit_id", "4"}}, "Balkon"}};
    c.relays.enabled                 = true;
    c.relays.roles                   = {"drm0", "none"};
    c.control.inverterWritesEnabled  = true;
    c.ntp.enabled                    = false;
    c.ntp.useDhcp                    = false;
    c.ntp.server                     = "192.168.20.1";
    c.ntp.timezone                   = "UTC0";
    c.ntp.timezoneName               = "UTC";
    c.updates.checkEnabled           = false;
    c.serial.enabled                 = true;
    c.serial.profile.baudRate        = 19200;
    c.serial.profile.parity          = SerialParity::Even;
    c.serial.profile.stopBits        = 2;
    c.security.adminUsername         = "operator";
    c.security.adminPassword         = "GeheimAdminWachtwoord";
    c.security.readOnlyMode          = false;
    c.logLevel                       = LogLevel::Debug;
    return c;
}

/// The same with the override off: validate() checks the line settings only while it is on, so
/// this is the one valid configuration that can carry 7 data bits.
static Configuration everyFieldSetOverrideOff() {
    Configuration c           = everyFieldSet();
    c.serial.enabled          = false;
    c.serial.profile.dataBits = 7;
    return c;
}

static const Configuration kFixtures[] = {everyFieldSet(), everyFieldSetOverrideOff()};

/// Field by field, and each additional device field by field too: the list itself is one leaf,
/// compared through DriverSettings::operator==, which names its members by hand.
static void expectSameFields(const Configuration& want, const Configuration& got,
                             const char* path) {
    forEachLeaf([&](auto i) {
        constexpr size_t I = decltype(i)::value;
        TEST_ASSERT_TRUE_MESSAGE(std::get<I>(leaves(want)) == std::get<I>(leaves(got)),
                                 (std::string(path) + ": " + kLeafSpecs[I].name).c_str());
    });
    TEST_ASSERT_EQUAL_size_t(want.additionalDevices.size(), got.additionalDevices.size());
    for (size_t k = 0; k < want.additionalDevices.size(); ++k) {
        TEST_ASSERT_TRUE_MESSAGE(
            leaves(want.additionalDevices[k]) == leaves(got.additionalDevices[k]),
            (std::string(path) + ": additional_devices[" + std::to_string(k) + "]").c_str());
    }
}

/// Without this the round trips prove nothing for a field left at its default: a path that
/// drops it would hand back the default, which is what was put in.
static void test_the_fixtures_set_every_field_away_from_its_default() {
    const Configuration defaults;
    for (const Configuration& fixture : kFixtures) {
        ConfigError error;
        TEST_ASSERT_TRUE_MESSAGE(validate(fixture, error),
                                 (error.field + ": " + error.message).c_str());
    }
    forEachLeaf([&](auto i) {
        constexpr size_t I = decltype(i)::value;
        if (kLeafSpecs[I].pinned) {
            return;
        }
        bool moved = false;
        for (const Configuration& fixture : kFixtures) {
            moved = moved || !(std::get<I>(leaves(fixture)) == std::get<I>(leaves(defaults)));
        }
        TEST_ASSERT_TRUE_MESSAGE(moved, kLeafSpecs[I].name);
    });
}

static void test_every_field_survives_storage() {
    for (const Configuration& original : kFixtures) {
        std::string blob;
        TEST_ASSERT_TRUE(serializeConfigForStorage(original, blob));
        Configuration loaded;
        TEST_ASSERT_EQUAL(LoadResult::Ok, deserializeConfigFromStorage(blob, loaded));
        expectSameFields(original, loaded, "storage");
    }
}

/// The storage document is also a complete PATCH body: same keys, secrets included.
static void test_every_field_survives_a_patch() {
    for (const Configuration& original : kFixtures) {
        std::string body;
        TEST_ASSERT_TRUE(serializeConfigForStorage(original, body));
        Configuration patched;
        ConfigError   error;
        TEST_ASSERT_TRUE_MESSAGE(applyConfigPatch(body, patched, error),
                                 (error.field + ": " + error.message).c_str());
        expectSameFields(original, patched, "patch");
    }
}

/// Each field changed on its own, against kLeafSpecs. The base has the serial override on,
/// because the line settings only matter, and only need a restart, while it is. The other side
/// is the defaults plus a value for each pinned field: the classification does not validate, so
/// a pinned field can be changed here even though no stored configuration could carry it.
static void test_every_field_is_classified_for_reboot() {
    const Configuration base = everyFieldSet();
    Configuration       other;
    other.modbus.writeEnabled    = true;
    other.serial.profile.dataBits = 7;
    forEachLeaf([&](auto i) {
        constexpr size_t I = decltype(i)::value;
        Configuration changed             = base;
        std::get<I>(leaves(changed))      = std::get<I>(leaves(other));
        TEST_ASSERT_EQUAL_MESSAGE(kLeafSpecs[I].reboot,
                                  configChangeRequiresReboot(base, changed), kLeafSpecs[I].name);
    });
    // The list leaf above empties the list, which a size check alone notices. Each field of a
    // device on its own, length kept, is what reaches DriverSettings::operator==.
    const DriverSettings blank;
    forEachIndex<std::size(kDeviceLeafNames)>([&](auto i) {
        constexpr size_t I = decltype(i)::value;
        Configuration changed                                = base;
        std::get<I>(leaves(changed.additionalDevices.front())) = std::get<I>(leaves(blank));
        TEST_ASSERT_TRUE_MESSAGE(
            configChangeRequiresReboot(base, changed),
            (std::string("additional_devices[0].") + kDeviceLeafNames[I]).c_str());
    });
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_boot_is_confirmed_only_when_networked_and_settled);
    RUN_TEST(test_a_working_bridge_confirms_eventually_even_without_wifi);
    RUN_TEST(test_first_boot_finds_nothing_and_keeps_defaults);
    RUN_TEST(test_save_then_load_round_trips_everything);
    RUN_TEST(test_relays_enabled_defaults_off_and_round_trips);
    RUN_TEST(test_relay_roles_validate_and_round_trip);
    RUN_TEST(test_ntp_settings_round_trip_through_storage);
    RUN_TEST(test_ntp_has_defaults_that_work_out_of_the_box);
    RUN_TEST(test_ntp_patch_applies_from_the_settings_form);
    RUN_TEST(test_ntp_without_dhcp_needs_a_server);
    RUN_TEST(test_ntp_timezone_must_not_be_empty);
    RUN_TEST(test_secrets_survive_the_round_trip);
    RUN_TEST(test_the_two_config_documents_differ_only_in_their_credentials);
    RUN_TEST(test_the_storage_serialiser_is_the_only_one_that_writes_secrets);
    RUN_TEST(test_factory_reset_wipes_credentials);
    RUN_TEST(test_a_failed_write_is_reported_not_swallowed);
    RUN_TEST(test_an_invalid_config_is_never_persisted);
    RUN_TEST(test_corrupt_blob_falls_back_to_defaults);
    RUN_TEST(test_blob_without_a_version_is_corrupt);
    RUN_TEST(test_a_newer_version_is_refused_not_guessed_at);
    RUN_TEST(test_a_newer_version_still_keeps_the_network_identity);
    RUN_TEST(test_a_stored_config_that_no_longer_validates_is_corrupt);
    RUN_TEST(test_missing_fields_fall_back_to_defaults);
    RUN_TEST(test_the_stored_blob_fits_nvs_comfortably);
    RUN_TEST(test_whatever_storage_accepts_the_api_can_show);
    RUN_TEST(test_everything_the_writer_emits_the_reader_takes_back);
    RUN_TEST(test_a_sound_static_configuration_is_accepted);
    RUN_TEST(test_an_empty_ip_means_dhcp_and_needs_nothing_else);
    RUN_TEST(test_leftover_fields_without_an_ip_are_refused);
    RUN_TEST(test_the_address_fields_must_parse);
    RUN_TEST(test_a_mask_the_arduino_core_would_reinterpret_is_refused);
    RUN_TEST(test_an_unreachable_gateway_is_refused);
    RUN_TEST(test_the_network_and_broadcast_addresses_are_refused);
    RUN_TEST(test_taking_the_gateways_own_address_is_refused);
    RUN_TEST(test_a_gateway_on_the_network_or_broadcast_address_is_refused);
    RUN_TEST(test_a_static_address_with_no_dns_is_refused_while_a_name_is_configured);
    RUN_TEST(test_no_dns_is_fine_when_nothing_is_configured_by_name);
    RUN_TEST(test_a_static_address_needs_an_ntp_server_even_with_use_dhcp_on);
    RUN_TEST(test_static_addressing_round_trips_through_storage_and_patch);
    RUN_TEST(test_changing_the_address_requires_a_restart);
    RUN_TEST(test_overlong_strings_are_refused_at_the_boundary);
    RUN_TEST(test_no_credentials_means_portal);
    RUN_TEST(test_a_few_failures_keep_trying_rather_than_open_a_portal);
    RUN_TEST(test_enough_failures_open_the_portal);
    RUN_TEST(test_connecting_always_beats_the_failure_history);
    RUN_TEST(test_the_portal_threshold_is_configurable);
    RUN_TEST(test_retry_backoff_is_bounded);
    RUN_TEST(test_setup_ssid_is_stable_and_distinguishable);
    RUN_TEST(test_firmware_magic_is_recognised);
    RUN_TEST(test_non_firmware_is_rejected);
    RUN_TEST(test_a_serial_override_survives_a_restart);
    RUN_TEST(test_a_config_without_a_serial_section_keeps_the_driver_in_charge);
    RUN_TEST(test_extra_devices_survive_a_restart);
    RUN_TEST(test_a_config_without_the_device_list_stays_single_device);
    RUN_TEST(test_a_nameless_stored_device_is_dropped_not_fatal);
    RUN_TEST(test_the_renamed_profile_driver_id_is_migrated_everywhere);
    RUN_TEST(test_the_announcement_records_the_tree_it_went_to);
    RUN_TEST(test_older_announcement_records_still_read_with_unknown_prefixes);
    RUN_TEST(test_announced_devices_round_trip_and_start_empty);
    RUN_TEST(test_announced_bookkeeping_reads_the_flat_id_list);
    RUN_TEST(test_corrupt_announced_bookkeeping_is_not_fatal);
    RUN_TEST(test_a_factory_reset_forgets_what_was_announced);
    RUN_TEST(test_ota_rejects_a_non_firmware_upload_before_writing);
    RUN_TEST(test_ota_accepts_a_firmware_upload);
    RUN_TEST(test_ota_refuses_a_second_concurrent_upload);
    RUN_TEST(test_a_matching_hash_is_accepted);
    RUN_TEST(test_a_wrong_hash_is_refused);
    RUN_TEST(test_a_single_corrupted_chunk_is_caught);
    RUN_TEST(test_no_expected_hash_means_no_check);
    RUN_TEST(test_a_malformed_expected_hash_refuses_the_image);
    RUN_TEST(test_a_second_upload_starts_from_a_clean_hash);
    RUN_TEST(test_turning_modbus_off_leaves_mqtt_running_after_a_restart);
    RUN_TEST(test_ota_refuses_more_data_than_announced);
    RUN_TEST(test_ota_write_without_begin_is_refused);
    RUN_TEST(test_ota_end_without_any_data_is_refused);
    RUN_TEST(test_the_update_check_defaults_on_and_round_trips);
    RUN_TEST(test_a_config_without_the_setting_keeps_the_default);
    RUN_TEST(test_nothing_to_roll_back_to_on_a_fresh_board);
    RUN_TEST(test_stash_then_rollback_returns_the_earlier_configuration);
    RUN_TEST(test_rolling_back_twice_returns_to_the_restored_configuration);
    RUN_TEST(test_peeking_at_the_undo_point_shows_it_and_moves_nothing);
    RUN_TEST(test_a_rollback_slot_that_does_not_fit_is_reported_not_fatal);
    RUN_TEST(test_a_restore_saved_without_its_undo_copy_drops_the_older_one);
    RUN_TEST(test_a_refused_restore_leaves_the_earlier_undo_copy_alone);
    RUN_TEST(test_a_refused_first_restore_leaves_no_undo_copy);
    RUN_TEST(test_an_unreadable_rollback_leaves_the_live_config_untouched);
    RUN_TEST(test_factory_reset_takes_the_rollback_slot_with_it);
    RUN_TEST(test_a_new_admin_password_must_be_long_enough_and_cannot_be_cleared);
    RUN_TEST(test_a_stored_short_admin_password_still_loads);
    RUN_TEST(test_a_rollback_keeps_a_static_address);
    RUN_TEST(test_a_salvage_that_would_block_every_save_falls_back);
    RUN_TEST(test_a_refused_document_resets_only_the_salvaged_field_that_fails);
    RUN_TEST(test_a_bad_hostname_does_not_cost_a_good_static_address);
    RUN_TEST(test_the_fixtures_set_every_field_away_from_its_default);
    RUN_TEST(test_every_field_survives_storage);
    RUN_TEST(test_every_field_survives_a_patch);
    RUN_TEST(test_every_field_is_classified_for_reboot);
    return UNITY_END();
}
