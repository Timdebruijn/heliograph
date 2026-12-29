// SPDX-License-Identifier: MIT
//
// Configuration model: structure, defaults, validation and (redacted) serialisation.
//
// Deliberately free of NVS: persistence is ConfigurationStore's job. Keeping the
// model pure means the redaction rules -- the part that leaks credentials if it is wrong --
// are testable on the host.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "device/device_state.h"
#include "drivers/driver_descriptor.h"
#include "transport/serial_profile.h"

namespace heliograph {

/// Bumped when the stored layout changes. ConfigurationStore migrates on load.
///
/// 2: the table-driven Modbus driver's id became `modbus_profile`; it used to name a single
///    vendor. The rename lives in configuration_store.cpp's migration chain.
inline constexpr uint16_t kConfigVersion = 2;

/// The shortest admin password a patch may SET. Not a validate() rule: see applyConfigPatch for
/// why a stored, shorter password from before this rule must keep loading.
inline constexpr size_t kMinAdminPasswordLength = 8;

enum class LogLevel : uint8_t { Error, Warn, Info, Debug, Trace };
const char* logLevelName(LogLevel level);
bool        parseLogLevel(const std::string& name, LogLevel& out);

struct WifiConfig {
    std::string ssid;
    std::string password;  ///< never serialised, never logged
    std::string hostname = "heliograph";

    /// Static addressing. An empty `ip` means DHCP, and that is the whole switch: a separate
    /// enable flag could disagree with the address.
    ///
    /// Kept as text rather than packed integers so a backup file stays readable and "what did I
    /// type" can be answered when a bridge does not come back. validate() refuses anything that
    /// does not parse.
    std::string ip;
    std::string gateway;
    std::string subnet;
    std::string dns1;
    std::string dns2;

    bool staticIp() const { return !ip.empty(); }
};

struct MqttSettings {
    bool        enabled = false;
    std::string host;
    uint16_t    port = 1883;
    std::string username;
    std::string password;  ///< never serialised, never logged
    std::string baseTopic       = "heliograph";
    std::string discoveryPrefix = "homeassistant";
    bool        discoveryEnabled = true;
    uint8_t     qos              = 0;
};

struct ModbusSettings {
    bool     enabled           = true;
    uint16_t port              = 502;
    uint8_t  unitId            = 1;
    uint8_t  diagnosticsUnitId = 250;
    /// How many TCP clients may be connected at once. Past this, eModbus accepts the socket
    /// and closes it again without answering -- invisible from the outside (observed on the
    /// hardware: six clients came back as four). Every slot costs a socket and a
    /// per-connection buffer, so this is bounded; see validate() for the ceiling.
    uint8_t  maxClients = 4;
    /// Seconds a connected client may stay silent before the server drops it. 0 disables the
    /// timeout (eModbus treats 0 as "never"). Coupled to maxClients: a client that connects
    /// and goes quiet holds a slot for this long.
    uint32_t idleTimeoutSeconds = 20;
    /// The Modbus TCP SERVER accepting writes from its clients. Always false: validate()
    /// refuses true. Not the inverter write path, which is control.inverterWritesEnabled.
    bool writeEnabled = false;
};

struct PollingSettings {
    uint32_t intervalSeconds = 10;
};

struct DriverSettings {
    /// Empty means "let the application pick": the highest-priority driver compiled in. Not a
    /// hardcoded id, which would put brand knowledge in the config model.
    std::string id;
    /// Driver-specific settings, opaque here. The driver declares which keys exist and what
    /// they accept (DriverDescriptor::options); validateDriverOptions checks them against it.
    DriverOptions options;
    /// What the operator calls this inverter: "Schuur", "Balkon". Optional; empty means every
    /// surface falls back to the registered id.
    ///
    /// DISPLAY ONLY. It must never reach an identifier (registered device id, REST path, MQTT
    /// topic, Home Assistant unique_id): a rename would strand every entity's history behind a
    /// new key. That is also why it lives here and not on DeviceIdentity, which owns deviceId().
    /// Home Assistant discovery announces it as the device NAME, which HA may change on an
    /// existing device; the unique_id stays derived from the id.
    std::string label;

    friend bool operator==(const DriverSettings& a, const DriverSettings& b) {
        // label is included: it is applied when the device is created in setup() and announced
        // to Home Assistant at connect, so a changed label needs a restart.
        return a.id == b.id && a.label == b.label && a.options == b.options;
    }
    friend bool operator!=(const DriverSettings& a, const DriverSettings& b) { return !(a == b); }
};

// Line settings are a property of the protocol: every driver configures the UART itself (from
// its descriptor or device profile). The only user-set exception is SerialOverride below. A
// stored `rs485` key from older firmware is ignored on load (unknown keys are ignored).

struct NtpSettings {
    bool enabled = true;
    /// Prefer an NTP server handed out by DHCP (option 42) when the network provides one. It
    /// lands at SNTP index 0 and so wins over `server`, which becomes the fallback. Turn off to
    /// use `server` exclusively.
    bool useDhcp = true;
    /// Fallback / default server, used when DHCP offers none (or useDhcp is off). A public pool
    /// so the clock works out of the box on any network; point it at a local server (a router,
    /// OPNsense) to avoid any outbound dependency.
    std::string server = "pool.ntp.org";
    /// POSIX TZ string, not an IANA name: this is what the C runtime needs for local time and
    /// DST. Default is Europe/Amsterdam (CET/CEST). Logs are stamped in this zone.
    std::string timezone = "CET-1CEST,M3.5.0,M10.5.0/3";
    /// IANA label ("Europe/Amsterdam") for the UI only -- many cities share one POSIX string,
    /// and the dropdown must re-select the city the user actually picked, not the first city
    /// that happens to share its rules. The firmware itself runs on `timezone` alone.
    std::string timezoneName = "Europe/Amsterdam";
};

struct RelaySettings {
    /// Switch for the DRM relay path. Off by default: a relay board with factory settings must
    /// be inert. Boards without relays ignore it. Not sufficient alone: security.readOnlyMode
    /// (the master switch) must ALSO be off before a relay moves.
    bool enabled = false;
    /// Per-relay DRM role ("none", or "drm0".."drm8"), index-aligned with the board's
    /// relays. Entries beyond the board's relay count are ignored; missing entries mean
    /// "none". Roles drive the Home Assistant switch names and the DRM mode select --
    /// see src/relays/drm.h.
    std::vector<std::string> roles;
};

/// The inverter-write path's own switch, beside relays.enabled for the DRM path.
///
/// security.readOnlyMode is the master switch and refuses everything. Under it, each control
/// path has its own enable, so opening one does not open the other: an installation that
/// curtails over DRM relays must not also start accepting setpoints because the master switch
/// went off. Off by default. A setpoint is further gated per driver and profile row; see
/// AGENTS.md.
struct ControlSettings {
    bool inverterWritesEnabled = false;
};

/// Whether the dashboard looks for a newer firmware release.
///
/// The check runs in the BROWSER, not on the bridge: the page fetches a small JSON from the
/// project's GitHub Pages site and compares it with the version this bridge reports. The device
/// itself never opens an outbound connection.
///
/// On by default. Off means the dashboard shows nothing and asks nobody; the manual "check
/// now" button still works, because that is a deliberate act.
struct UpdateSettings {
    bool checkEnabled = true;
};

struct SecuritySettings {
    std::string adminUsername = "admin";
    std::string adminPassword;  ///< never serialised, never logged; empty = mutations refused
    /// Master switch, on by default (the UI shows it inverted as "Allow control"): while true,
    /// every control path is refused: DRM relays, inverter writes and bus address changes. The
    /// first two then have their own switch, relays.enabled and control.inverterWritesEnabled;
    /// an address change has none, because it is one deliberate admin request at a time.
    bool readOnlyMode = true;
};

/// A line-settings override that survives a reboot.
///
/// Normally the driver picks the line: every driver advertises the profiles plausible for its
/// protocol and configures the first one in begin(). That is wrong when EXTENDED discovery
/// finds the device at one of the other profiles it tried -- a Modbus inverter answering at
/// 115200 when its driver leads with 9600, say. (Quick discovery only tries the first profile.)
/// Without a saved override the bridge would reboot onto the driver's default and lose the
/// device it had just identified.
///
/// Off unless something set it, so a healthy install keeps following its driver and a device
/// profile that declares its own [serial] block still wins by default. Applied after every
/// begin(), so at boot AND after a discovery run.
///
/// responseTimeoutMs within `profile` is carried but does not govern anything: it reaches
/// uart_.setTimeout() in Rs485Transport::configure(), and that setting only bounds readBytes(),
/// which read() calls exclusively when the bytes are already available. Read deadlines are
/// per-driver compile-time constants and read() takes its timeout from the caller.
struct SerialOverride {
    bool          enabled = false;
    SerialProfile profile{};
};

struct Configuration {
    std::string      bridgeName = "Heliograph";
    WifiConfig       wifi;
    MqttSettings     mqtt;
    ModbusSettings   modbus;
    PollingSettings  polling;
    /// Device 1. Kept as its own field rather than folded into a list: stored configs, REST
    /// clients and the settings page all address it by this name.
    DriverSettings   driver;
    /// Devices 2..N on the same bus, in poll order. Empty on a single-inverter install.
    ///
    /// Deliberately NOT called `devices`: next to `driver` that name reads as "all of them", and
    /// a client that iterated it would silently skip the first inverter.
    std::vector<DriverSettings> additionalDevices;
    RelaySettings    relays;
    ControlSettings  control;
    NtpSettings      ntp;
    UpdateSettings   updates;
    SerialOverride   serial;
    SecuritySettings security;
    LogLevel         logLevel = LogLevel::Info;

    /// True once WiFi is usable. Until then the device has no business joining a network.
    bool provisioned() const { return !wifi.ssid.empty(); }
};

struct ConfigError {
    std::string field;
    std::string message;
};

/// Checks ranges and enum values. Returns false and fills `error` on the first problem.
bool validate(const Configuration& config, ConfigError& error);

/// Ceiling on the configuration as the API shows it: GET /api/v1/config and the answer to a
/// PATCH. It has to stay above what storage accepts (kMaxStoredConfigBytes in
/// configuration_store.h), or a bridge could save a configuration and then be unable to show
/// it. The two documents differ by a few bytes, not by a ratio, and
/// test_whatever_storage_accepts_the_api_can_show holds the margin.
inline constexpr size_t kMaxConfigResponseBytes = 4096;

/// Serialises for `GET /api/v1/config` and the `PATCH` response.
///
/// Credential material is NOT included -- not masked, omitted. Masking with "***" still tells
/// an attacker the length class and invites a client to round-trip the mask back in as a
/// literal secret. Passwords get a `*_set` boolean saying whether one exists, and so does the
/// MQTT username: a username is half of a credential pair, so it is treated like the password
/// it accompanies.
///
/// `security.admin_username` is omitted on the same grounds but has NO `*_set` companion --
/// validate() refuses an empty one, so the flag could only ever be true. This endpoint is
/// unauthenticated, so serving the name would leave an attacker only the password to guess.
/// Nothing else in the firmware can read it back either; docs/security.md tells the owner to
/// write it down.
///
/// Non-credential config (SSID, broker host, topics) stays readable because the UI needs it
/// and it is not a secret.
///
/// When `rebootRequired` is non-null its value is emitted as a top-level `reboot_required`
/// boolean -- the PATCH handler passes the result of configChangeRequiresReboot(); GET passes
/// nullptr and the field is absent.
///
/// [[nodiscard]] because a refusal leaves `out` untouched, so a caller that ignores the result
/// sends whatever the string held before, which for a fresh one is an empty body.
[[nodiscard]]
bool serializeConfig(const Configuration& config, std::string& out,
                     size_t maxBytes = kMaxConfigResponseBytes,
                     const bool* rebootRequired = nullptr);

/// True when moving from `before` to `after` changes any setting the firmware reads only at
/// boot (WiFi, MQTT, Modbus, polling interval, drivers, serial override, NTP), so the change is
/// stored but does not take effect until a restart. The complement -- bridge_name, relays,
/// control, security, updates, logging level -- is applied live and returns false. The web UI
/// uses only this answer; its RESTART_NEEDED map (index_html.h) holds labels for the subset its
/// own forms send, so a setting only reachable through the API needs no entry there.
bool configChangeRequiresReboot(const Configuration& before, const Configuration& after);

/// Resolves a driver id to its descriptor, or nullptr when the id names no compiled-in driver.
/// The config layer has no registry of its own, so it asks; the returned pointer is only read
/// for the option keys the driver declares.
using DriverLookupFn = std::function<const DriverDescriptor*(const std::string& driverId)>;

/// Applies a `PATCH /api/v1/config` body.
///
/// Absent fields are left alone. A password field set to a string sets it; set to null clears
/// it. Validation runs on the merged result, so a patch can never leave a half-applied
/// configuration behind.
///
/// `lookupDriver` is optional. When supplied, a stored driver option that the *resulting* driver
/// does not declare and that this patch did not itself supply is dropped, because it can only be
/// an orphan left behind by a previous driver. The merge has no other way to remove a key, and an
/// orphan would fail every later PATCH once the REST layer validates options against the
/// descriptor.
///
/// Deliberately narrow: a key this patch DID supply is never dropped, so a typo'd option is
/// still reported rather than silently swallowed, and nothing is dropped when lookupDriver
/// returns nullptr, so a typo'd *driver* id destroys nothing and stays recoverable by correcting
/// it.
bool applyConfigPatch(const std::string& json, Configuration& config, ConfigError& error,
                      const DriverLookupFn& lookupDriver = {});

}  // namespace heliograph
