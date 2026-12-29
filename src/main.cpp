// SPDX-License-Identifier: MIT
//
// Heliograph — firmware entry point.
//
// Boot order matters and is deliberate:
//   1. serial;
//   2. configuration from NVS (nothing else can be decided without it);
//   3. WiFi, or the setup portal when unprovisioned;
//   4. driver + poll task -- started even without a network, because RS485 does not need one;
//   5. outputs, only once there is a network to serve them on.
//
// There are no credentials in this file and none in the image. An unprovisioned device puts
// up Heliograph-Setup-XXXX and waits.

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_task_wdt.h>

#include "diagnostics/breadcrumbs.h"
#include "diagnostics/fault_frame_log.h"
#include <esp_timer.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <vector>

#include "app/bus_address_runner.h"
#include "app/capture_runner.h"
#include "app/driver_capture_runner.h"
#include "app/device_plan.h"
#include "app/discovery_runner.h"
#include "app/driver_query_runner.h"
#include "app/register_reader.h"
#include "boards/board.h"
#include "commands/command_dispatcher.h"
#include "commands/command_queue.h"
#include "config/configuration.h"
#include "config/configuration_store.h"
#include "config/nvs_backend.h"
#include "device/device_context.h"
#include "diagnostics/coredump.h"
#include "diagnostics/diagnostics.h"
#include "diagnostics/log_timestamp.h"
#include "diagnostics/logger.h"
#include "ota/ota_manager.h"
#include "drivers/driver_registry.h"
#if ENABLE_DRIVER_MODBUS_PROFILE
#include "drivers/modbus_profile/profile_tables.h"
#endif
#include "network/rtc_pcf85063.h"
#include "network/time_manager.h"
#include "network/wifi_manager.h"
#include "outputs/modbus_tcp/modbus_tcp_server.h"
#include "outputs/mqtt/mqtt_output.h"
#include "outputs/rest/rest_api.h"
#include "outputs/rest/rest_payloads.h"
#include "relays/drm.h"
#include "relays/relay_controller.h"
#include "status/boot_button.h"
#include "status/status_led.h"
#include "state/state_store.h"
#include "transport/rs485_transport.h"

using namespace heliograph;

namespace {

// Single source of truth for the firmware version. The three numbers feed the Modbus
// diagnostic registers (820-822); the string -- built from the same numbers plus a
// compile-time build stamp -- feeds the REST/MQTT API and the boot banner, so the two cannot
// drift.
//
// Keep in lockstep with the git tag (tools/check_version.sh): the release workflow builds from
// the tag, so a stale value ships a firmware that misreports its own version.
#define HELIOGRAPH_VERSION_MAJOR 0
#define HELIOGRAPH_VERSION_MINOR 42
#define HELIOGRAPH_VERSION_PATCH 0
#define HELIOGRAPH_STRINGIFY_(x) #x
#define HELIOGRAPH_STRINGIFY(x) HELIOGRAPH_STRINGIFY_(x)
constexpr uint16_t kFirmwareMajor = HELIOGRAPH_VERSION_MAJOR;
constexpr uint16_t kFirmwareMinor = HELIOGRAPH_VERSION_MINOR;
constexpr uint16_t kFirmwarePatch = HELIOGRAPH_VERSION_PATCH;
constexpr const char* kFirmwareVersion =
    HELIOGRAPH_STRINGIFY(HELIOGRAPH_VERSION_MAJOR) "." HELIOGRAPH_STRINGIFY(HELIOGRAPH_VERSION_MINOR)
    "." HELIOGRAPH_STRINGIFY(HELIOGRAPH_VERSION_PATCH) " (" __DATE__ " " __TIME__ ")";

Rs485Transport     g_transport;
DriverRegistry     g_registry;
DeviceManager      g_devices;
Diagnostics        g_diagnostics;
NvsBackend         g_nvs;
ConfigurationStore g_store{g_nvs};
Configuration      g_config;
WifiManager        g_wifi;
TimeManager        g_time;
modbus::ModbusTcpServer           g_modbus;
std::unique_ptr<mqtt::MqttOutput> g_mqtt;
std::unique_ptr<rest::RestApi>    g_rest;

/// One entry per configured device, in poll order. Element 0 is the `driver` section; the rest
/// come from `additional_devices`. Parallel owning vectors rather than one struct, so g_driver
/// and g_context below can stay plain pointers to the FIRST device.
std::vector<std::unique_ptr<InverterDriver>> g_drivers;
std::vector<std::unique_ptr<DeviceContext>>  g_contexts;

/// The first device, or nullptr. Used where the code speaks about "the" inverter: the line
/// profile (effectiveSerialProfile, applySerialOverride) and the poll-request guard
/// (ctx.requestPoll). The outputs carry every device and do not use these.
InverterDriver* g_driver  = nullptr;
DeviceContext*  g_context = nullptr;

/// Round-robin cursor for the poll loop, so a device whose backoff has expired does not always
/// lose to the one before it in the list.
size_t g_pollCursor = 0;

/// Device ids, index-aligned with g_contexts, so a log line can name the inverter it means.
std::vector<DeviceId> g_deviceIds;

/// The id of the CONFIGURED first device, if it started. Empty otherwise -- and empty is the
/// point: it is what stops a boot where device 1 failed from handing its MQTT topics, its Home
/// Assistant entities and its recorder history to whichever device did start.
DeviceId g_primaryDeviceId;

/// Whether the announced-device reconciliation is done for this boot. Once per session, and
/// only once the broker is actually connected: publishing the clears into a disconnected client
/// would drop them silently and then record the new list as if they had gone out. A refused
/// publish leaves this false so the next pass retries, bounded by the counter below.
bool     g_announcedReconciled = false;
unsigned g_announcedAttempts   = 0;

/// How many devices the configuration asked for, whether or not they started. Drives the status
/// LED: a configured device that failed to start is a fault to show, not an absence to ignore.
size_t g_devicesConfigured = 0;

/// One line per configured device that is not being polled, in configuration order. Filled at
/// boot alongside the log lines, so the same facts reach a screen instead of only a ring buffer.
std::vector<std::string> g_deviceProblems;

/// The started device at each CONFIGURED position, empty where one did not start.
///
/// The Modbus unit ids are keyed on this, not on g_deviceIds: that one is compacted, so keying
/// on it would move every later inverter down one unit id when an earlier device fails to
/// start, and a unit id is a wire contract. Keyed on the configuration, an unstarted device's
/// unit answers "offline, no data" instead.
std::vector<DeviceId> g_configSlotIds;

bool g_outputsStarted = false;

/// Guards g_config against the one cross-task hazard it has: the AsyncTCP task replacing
/// the whole object (config PATCH / provision, via ctx.applyConfig) while loop()/rs485Task
/// read its std::string members. Readers on the AsyncTCP task itself need no lock -- they
/// are serialized with the writer by the library's single event task.
std::mutex g_configMutex;

/// When to reboot (nowMs() time), or 0. See ctx.requestReboot. Atomic, not just volatile: the
/// AsyncTCP task writes it, the loop task reads it, and a 64-bit access is not a single
/// instruction on this 32-bit MCU, so volatile alone allows a torn read.
std::atomic<uint64_t> g_rebootAtMs{0};
/// Set by the REST poll action, consumed by rs485Task: the task owns the bus, the web thread
/// only ever asks. See the note at ctx.requestPoll.
std::atomic<bool> g_manualPollRequested{false};

/// esp_timer, NOT millis(): millis() is uint32 and wraps every 49.7 days, and widening the
/// wrapped value does not un-wrap it, so every `now < deadline` comparison downstream (MQTT
/// reconnect back-off, WiFi retry schedule, poll due-time, relay rate limiter) would see time
/// jump backwards once per wrap. esp_timer_get_time() is a monotonic 64-bit microsecond
/// counter. Rs485Transport::nowMs() and the log timestamps use the same source.
uint64_t nowMs() { return static_cast<uint64_t>(esp_timer_get_time() / 1000); }

/// The crash dump the previous boot left behind, read ONCE in setup(): reading it verifies a
/// checksum over the whole stored image, and a new dump is only written by a panic, which does
/// not come back here.
///
/// The erase action clears it in place, on the AsyncTCP task, while bridgeInfo() copies
/// taskName (a std::string) and the backtrace from loop(), rs485Task and AsyncTCP. Assigning
/// over a std::string while another core copies it is a use-after-free, so both sides hold
/// g_coredumpMutex.
std::mutex            g_coredumpMutex;  // guards g_coredump
diag::CoredumpSummary g_coredump;

/// The bridge's DRM relays (empty on boards without them). Commands arrive on two tasks
/// (REST via AsyncTCP, MQTT via the client's task); g_relayMutex serialises them and the
/// state reads in bridgeInfo(). The controller itself stays lock-free and host-testable.
RelayController g_relays{nowMs};
std::mutex      g_relayMutex;

/// The write path's gate and its request slot. Which drivers accept writes is in
/// docs/security.md. Its setReadOnlyMode() is fed from g_config.security.readOnlyMode at
/// exactly the same two sites as g_relays', so the one kill switch covers both, and its
/// setWritesEnabled() from control.inverter_writes_enabled beside it. REST and MQTT both submit
/// here (submitCommand below); rs485Task drains it alongside discovery and capture, the same
/// "request only, the bus owner runs it" shape as everywhere else on this bus.
CommandDispatcher     g_commandDispatcher{nowMs};
CommandQueue          g_commandQueue;
std::atomic<uint32_t> g_commandRequestCounter{0};

/// Assigns a request id when the caller supplied none, then enqueues. The ONE function both
/// ctx.submitCommand (REST, AsyncTCP task) and MqttOutput::setCommandHandler (MQTT task) are
/// wired to, so both transports share one counter and one queue instead of two independent
/// paths that could each think they alone hold "the" pending slot.
std::optional<std::string> submitCommand(const std::string& deviceId, InverterCommand command) {
    if (command.requestId.empty()) {
        // kAutoRequestIdPrefix is reserved: parseCommandRequest refuses any caller-supplied id
        // starting with it, so this can never collide with one a REST/MQTT caller picked.
        command.requestId =
            kAutoRequestIdPrefix + std::to_string(g_commandRequestCounter.fetch_add(1) + 1);
    }
    const std::string requestId = command.requestId;
    if (!g_commandQueue.submit({deviceId, std::move(command), nowMs()})) {
        return std::nullopt;
    }
    return requestId;
}

/// BOOT-hold factory reset and the status LED, on boards that carry them (board::kHasBootButton
/// / kHasStatusLed). Both are sampled from loop() only, so no locking: g_bootPressed and
/// g_statusLedColor are atomics purely so bridgeInfo() can read them from other tasks for the
/// REST payload. 5 s hold, long enough that a factory reset is never one accidental brush.
status::HoldDetector        g_bootHold{5000};
std::atomic<bool>           g_bootPressed{false};
std::atomic<status::LedColor> g_statusLedColor{status::LedColor::Off};

/// Owns discovery runs. The web handler requests; rs485Task runs, because it owns the bus.
DiscoveryRunner g_discovery{g_registry, nowMs};

/// Owns passive bus captures, on the same terms and for the same reason.
CaptureRunner g_capture{nowMs};

/// Owns driver captures. Same request-from-the-web, act-on-the-bus-task split, opposite
/// mechanics: this one never takes an iteration away from polling, because the polling is what
/// it records.
DriverCaptureRunner g_driverCapture{nowMs};

/// Owns the register reader's one-at-a-time reads, on the same request/run split.
RegisterReader g_registerReader;
/// The Modbus addresses the running drivers poll, fixed at boot. Written in setup() before any
/// output starts, read-only afterwards. The configuration cannot answer this: a saved address
/// change leaves the old address polled until the restart, and an inverter placed there would be
/// read, and sent setpoints, as if it were the old one.
std::vector<long> g_polledAddresses;

/// Owns bus address changes, on the same request/run split. The only one of these that writes.
BusAddressRunner g_busAddress;
/// Owns the driver diagnostic query, on the same request/run split.
DriverQueryRunner g_driverQuery;

/// Whether any of the tools above holds or is about to hold the bus (busy() covers pending, and
/// for the longer runs also running). Each request asks this first, so they refuse one another.
/// They must all do it, because rs485Task takes discovery FIRST: a discovery accepted while a
/// capture was merely pending would jump the queue, and the capture would then record the tail of
/// the probe run.
bool busToolBusy() {
    return g_discovery.busy() || g_capture.busy() || g_driverCapture.busy() ||
           g_registerReader.busy() || g_busAddress.busy() || g_driverQuery.busy();
}

/// The configured driver, or the highest-priority one compiled in. No manufacturer name here.
std::string selectedDriverId() {
    if (!g_config.driver.id.empty() && g_registry.contains(g_config.driver.id)) {
        return g_config.driver.id;
    }
    const auto available = g_registry.availableDrivers();
    return available.empty() ? std::string{} : available.front().id;
}

/// The line settings this boot applied, frozen at setup() by applySerialOverride(true).
///
/// Frozen rather than read from the live g_config: `serial` is a restart-required setting
/// (configChangeRequiresReboot), and restoreDriverLine() reapplies the override after a
/// discovery or capture. Reading the live config would put a saved but not yet applied profile
/// on the UART at some unrelated later moment, and let a driver capture report a line the UART
/// is not running.
SerialProfile g_bootSerialProfile;
bool          g_bootSerialOverride = false;

/// The line the bus is actually running at: the override this boot applied, otherwise the
/// first of the driver's recommended profiles, which is what its begin() puts on the UART. A
/// driver capture reports it because the idle gap derives from it and the framing cannot be
/// checked against a protocol document later without knowing what the line was.
///
/// Caller holds g_configMutex.
SerialProfile effectiveSerialProfile() {
    if (g_bootSerialOverride) {
        return g_bootSerialProfile;
    }
    if (g_driver != nullptr && !g_driver->descriptor().recommendedSerialProfiles.empty()) {
        return g_driver->descriptor().recommendedSerialProfiles.front();
    }
    // No driver, or one that declares no profile. Falls back to SerialProfile's own default
    // rather than guessing; with no driver there is no conversation to record anyway, so this
    // is a value for the report to carry, not one anybody acts on.
    return SerialProfile{};
}

/// Puts the boot-time line-settings override back on the UART, and logs what the line is either
/// way. Called after EVERY begin(): at boot, and again from restoreDriverLine(), because
/// begin() configures the driver's own first profile unconditionally.
///
/// `captureBoot` is true only for the call in setup(): it reads the stored config and
/// remembers what it applied. Every later call replays that remembered line instead of
/// whatever has since been saved.
void applySerialOverride(bool captureBoot = false) {
    if (captureBoot) {
        std::lock_guard<std::mutex> lock(g_configMutex);
        g_bootSerialOverride = g_config.serial.enabled;
        g_bootSerialProfile  = g_config.serial.profile;
    }
    if (!g_bootSerialOverride) {
        // Logged even with no override: otherwise an owner cannot learn what the bus runs at,
        // which matters the day a firmware update changes a driver's recommendation.
        if (g_driver) {
            Serial.println("[serial] line follows the driver's own profile");
        }
        return;
    }
    const auto& p = g_bootSerialProfile;
    if (g_transport.configure(p)) {
        Serial.printf("[serial] override: %u baud, %u data bits, %s parity, %u stop\n",
                      static_cast<unsigned>(p.baudRate), static_cast<unsigned>(p.dataBits),
                      parityName(p.parity), static_cast<unsigned>(p.stopBits));
    } else {
        // configure() opens the UART before the direction-pin setup, the only part that can
        // fail, so on this path the line IS at the override's speed and framing; what is missing
        // is half-duplex direction control.
        Serial.printf("[serial] override applied at %u baud, but RS485 direction control "
                      "failed to configure; transmissions may collide\n",
                      static_cast<unsigned>(p.baudRate));
    }
}

// RTC-domain SRAM for the fault-frame ring and the reset breadcrumbs: both survive a reset,
// neither a power loss. The types must stay trivially default constructible or the object
// gets zeroed on every boot -- breadcrumbs.h explains why, and each header asserts it for its
// own block. Measured: a `{}` on the variable is harmless (constant initialisation, no startup
// write);
// an initialiser on a MEMBER generates the .init_array entry that defeats the whole point.
//
// ONE OBJECT, because the order of two RTC_NOINIT variables is the linker's choice. As two
// variables the ring, added in 0.34.0, was placed in front of the breadcrumbs and moved them
// 0x4b0 bytes, so the image booting after that update looked for its boot history at an
// address nothing had written, failed the CRC and started counting from one.
//
// The member order below is the layout 0.34.0 shipped (measured on the rs485-can image: the
// object starts where the ring did). Add new blocks at the END, never as a second RTC_NOINIT
// variable. Resizing the ring moves the breadcrumbs behind it and costs one boot history; the
// assert makes that a decision instead of a surprise.
//
// What the struct does NOT fix is where the object itself starts: the start of .rtc_noinit.
// That holds only while this is the one object in that section and the RTC memory the SDK
// reserves in front of it (CONFIG_ULP_COPROC_RESERVE_MEM) keeps its size. A toolchain or
// sdkconfig change can move both blocks at once, and nothing here detects it.
struct RtcStore {
    faultlog::Storage    faults;
    breadcrumbs::Storage crumbs;
};
static_assert(std::is_trivially_default_constructible_v<RtcStore>,
              "No default member initialisers in RTC_NOINIT memory. See breadcrumbs.h.");
static_assert(offsetof(RtcStore, faults) == 0 && offsetof(RtcStore, crumbs) == 0x4b0 &&
                  sizeof(RtcStore) == 0x4c0,
              "The RTC layout changed: the block that moved reads as empty after the next "
              "update. Append new blocks, and change these numbers only on purpose.");
RTC_NOINIT_ATTR RtcStore       g_rtcStore;
static breadcrumbs::BootRecord g_bootRecord;
faultlog::FaultFrameLog        g_faultLog{g_rtcStore.faults};

BridgeInfo bridgeInfo() {
    BridgeInfo info;
    info.bootCount        = g_bootRecord.bootCount;
    info.breadcrumbsCold  = g_bootRecord.coldStart;
    info.previousUptimeMs = g_bootRecord.previousUptimeMs;
    info.previousFirmware = g_bootRecord.previousFirmware;
    info.boardName        = board::kName;
    info.boardId          = board::kId;
    info.bridgeId         = g_wifi.bridgeId();
    {
        // bridgeInfo() runs on loop() and rs485Task (and on AsyncTCP for REST); the AsyncTCP
        // task can be replacing g_config concurrently (see g_configMutex).
        std::lock_guard<std::mutex> lock(g_configMutex);
        info.name     = g_config.bridgeName;
        info.staticIp = g_config.wifi.staticIp();  // reads the string: same hazard
    }
    info.bridgeOnline     = true;
    info.uptimeSeconds    = static_cast<uint32_t>(nowMs() / 1000);  // good for 136 years
    info.freeHeapBytes    = ESP.getFreeHeap();
    info.minFreeHeapBytes = ESP.getMinFreeHeap();
    info.maxAllocHeapBytes = ESP.getMaxAllocHeap();
    // Separate from the three above, which are MALLOC_CAP_INTERNAL. Both accessors are guarded
    // by psramFound() inside the core, so a board without PSRAM reports 0 rather than failing.
    info.psramSizeBytes    = ESP.getPsramSize();
    info.psramFreeBytes    = ESP.getFreePsram();
    info.resetReason      = static_cast<uint16_t>(esp_reset_reason());
    info.wifiConnected    = g_wifi.connected();
    info.wifiRssiDbm      = g_wifi.rssi();
    if (wifi_ps_type_t ps; esp_wifi_get_ps(&ps) == ESP_OK) {
        if (ps == WIFI_PS_NONE) {
            info.wifiPowerSave = "none";
        } else if (ps == WIFI_PS_MIN_MODEM) {
            info.wifiPowerSave = "min_modem";
        } else if (ps == WIFI_PS_MAX_MODEM) {
            info.wifiPowerSave = "max_modem";
        }  // anything else stays absent: a mode this build does not know is not a guess
    }
    info.ipAddress        = g_wifi.ipAddress();
    info.mqttConnected    = g_mqtt && g_mqtt->connected();
    info.modbusListening  = g_modbus.running();
    info.modbusClients    = g_modbus.activeClients();
    info.firmwareVersion  = kFirmwareVersion;
    info.firmwareMajor    = kFirmwareMajor;
    info.firmwareMinor    = kFirmwareMinor;
    info.firmwarePatch    = kFirmwarePatch;
    info.timeSynced       = g_time.synced();
    info.currentEpoch     = static_cast<int64_t>(time(nullptr));
    info.lastNtpSyncEpoch = static_cast<int64_t>(g_time.lastSyncEpoch());
    const auto ntpSource  = g_time.syncSource();
    info.ntpServer        = ntpSource.server;
    info.ntpFromDhcp      = ntpSource.fromDhcp;
    info.otaImageState    = ota::imageStateName();
    {
        // Same reason as g_config above: the AsyncTCP task can clear this while we copy it.
        std::lock_guard<std::mutex> lock(g_coredumpMutex);
        info.coredumpPresent  = g_coredump.present;
        info.coredumpTask     = g_coredump.taskName;
        info.coredumpPc       = g_coredump.programCounter;
        info.coredumpCause        = g_coredump.exceptionCause;
        info.coredumpFaultAddress = g_coredump.faultAddress;
        info.coredumpCauseKnown        = g_coredump.causeKnown;
        info.coredumpFaultAddressKnown = g_coredump.faultAddressKnown;
        info.coredumpBacktrace.assign(g_coredump.backtrace,
                                      g_coredump.backtrace + g_coredump.backtraceDepth);
        info.coredumpBacktraceCorrupted = g_coredump.backtraceCorrupted;
    }
    {
        std::lock_guard<std::mutex> lock(g_configMutex);
        info.readOnlyMode          = g_config.security.readOnlyMode;
        info.inverterWritesEnabled = g_config.control.inverterWritesEnabled;
    }
    if (g_relays.count() > 0) {
        {
            std::lock_guard<std::mutex> lock(g_relayMutex);
            info.relayCount    = g_relays.count();
            info.relaysEnabled = g_relays.enabled();
            for (uint8_t i = 0; i < g_relays.count(); ++i) {
                if (g_relays.energised(i)) {
                    info.relayMask |= static_cast<uint8_t>(1u << i);
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(g_configMutex);
            info.relayRoles = g_config.relays.roles;
        }
    }
    {
        // From the LIVE configuration, not the boot-time count: a device added on the settings
        // page only starts at the next restart, so until then this makes the page say "polling
        // 1 of 2" instead of reporting everything as accounted for.
        std::lock_guard<std::mutex> lock(g_configMutex);
        info.devicesConfigured =
            (g_config.driver.id.empty() ? 0 : 1) + g_config.additionalDevices.size();
    }
    // No lock: written once in setup(), before any task that reads them exists.
    info.devicesStarted = g_deviceIds.size();
    info.deviceProblems = g_deviceProblems;
    info.hasBootButton     = board::kHasBootButton;
    info.bootButtonPressed = g_bootPressed.load();
    info.hasStatusLed      = board::kHasStatusLed;
    if (board::kHasStatusLed) {
        info.statusLedColor = status::colorName(g_statusLedColor.load());
    }
    return info;
}

/// Applies a named DRM mode: the role's relays energised, everything else released. The
/// controller applies the pattern atomically behind its gates and charges ONE rate-limit token
/// for the whole mode switch, so a role spanning more relays than the burst can still be
/// asserted.
CommandResult applyDrmMode(const std::string& mode) {
    std::vector<std::string> roles;
    {
        std::lock_guard<std::mutex> lock(g_configMutex);
        roles = g_config.relays.roles;
    }
    roles.resize(g_relays.count(), "none");
    std::vector<bool> pattern;
    if (!drm::patternFor(roles, mode, pattern)) {
        return CommandResult::OutOfRange;
    }
    std::lock_guard<std::mutex> lock(g_relayMutex);
    return g_relays.applyPattern(pattern);
}

std::string scanNetworksJson() {
    const int n = WiFi.scanNetworks();

    // One entry per SSID, strongest BSSID wins. A multi-AP network returns every access point
    // separately, which would list the same name several times; joining is by SSID and the
    // firmware picks the strongest BSSID itself at connect time (WIFI_CONNECT_AP_BY_SIGNAL).
    // Hidden networks (empty SSID) are skipped: an unnameable entry cannot be chosen from a
    // list.
    struct Network {
        String  ssid;
        int32_t rssi;
        bool    open;
    };
    std::vector<Network> unique;
    for (int i = 0; i < n; ++i) {
        const String ssid = WiFi.SSID(i);
        if (ssid.length() == 0) {
            continue;
        }
        const auto seen = std::find_if(unique.begin(), unique.end(),
                                       [&ssid](const Network& u) { return u.ssid == ssid; });
        if (seen == unique.end()) {
            unique.push_back({ssid, WiFi.RSSI(i), WiFi.encryptionType(i) == WIFI_AUTH_OPEN});
        } else if (WiFi.RSSI(i) > seen->rssi) {
            // Same SSID on a second AP: keep the stronger one, so the list shows the radio the
            // bridge would actually associate with.
            seen->rssi = WiFi.RSSI(i);
            seen->open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
        }
    }

    std::string out   = "{\"networks\":[";
    size_t      count = 0;
    for (const auto& net : unique) {
        if (count >= 20) {
            break;
        }
        if (count++ > 0) {
            out += ',';
        }
        // The SSID lands in JSON. Escape it rather than trust an access point's name -- it is
        // attacker-controlled data by definition.
        std::string escaped;
        for (size_t j = 0; j < net.ssid.length(); ++j) {
            const char c = net.ssid[j];
            if (c == '"' || c == '\\') {
                escaped.push_back('\\');
            }
            if (static_cast<unsigned char>(c) >= 0x20) {
                escaped.push_back(c);
            }
        }
        out += "{\"ssid\":\"" + escaped + "\",\"rssi\":" + std::to_string(net.rssi) +
               ",\"open\":" + (net.open ? "true" : "false") + "}";
    }
    out += "]}";
    WiFi.scanDelete();
    return out;
}

// --- Onboard indicators (BOOT-hold factory reset, status LED, buzzer) ----------------------
// Guarded by the board flags: on a board without one of them its code is dead and the compiler
// drops it, and no pin is touched. Sampled from loop() only.

void initOnboardIndicators() {
    if (board::kHasBootButton) {
        pinMode(board::kBootPin, INPUT_PULLUP);  // pressed reads LOW
    }
    if (board::kHasBuzzer) {
        pinMode(board::kBuzzerPin, OUTPUT);
        digitalWrite(board::kBuzzerPin, LOW);
    }
    if (board::kHasStatusLed) {
        rgbLedWrite(board::kStatusLedPin, 0, 0, 0);  // dark until the first health reading
    }
}

void beep(uint32_t ms) {
    if (!board::kHasBuzzer) {
        return;
    }
    // Active-high, transistor-driven. Blocking is fine: the only caller is the factory-reset
    // path, which reboots immediately afterwards.
    digitalWrite(board::kBuzzerPin, HIGH);
    delay(ms);
    digitalWrite(board::kBuzzerPin, LOW);
}

void driveStatusLed(const status::LedIndication& ind) {
    // Report the logical colour (steady, not the blink phase) so the REST payload reads
    // "red" throughout a factory-reset hold rather than flickering to "off".
    g_statusLedColor = ind.color;

    status::LedColor shown = ind.color;
    if (ind.blink && ((millis() / 300) % 2 == 0)) {
        shown = status::LedColor::Off;
    }
    // Only touch the RMT peripheral when the shown colour actually changes.
    static status::LedColor lastShown = status::LedColor::Off;
    static bool             everWrote = false;
    if (everWrote && shown == lastShown) {
        return;
    }
    everWrote = true;
    lastShown = shown;

    uint8_t r = 0, g = 0, b = 0;
    switch (shown) {
        case status::LedColor::Green: g = 40; break;
        case status::LedColor::Amber: r = 40; g = 18; break;  // warm amber, not yellow-green
        case status::LedColor::Red:   r = 40; break;
        case status::LedColor::Blue:  b = 40; break;
        case status::LedColor::Off:   break;
    }
    // Channel order: this WS2812 lights the RED element from rgbLedWrite's SECOND argument,
    // not the first -- a plain "green" (0,40,0) came out red on the first 6CH hardware run.
    // So swap red and green here; blue is unaffected. rgbLedWrite's own GRB timing conversion
    // is fine, it is the element mapping on this board that is transposed.
    //
    // rgbLedWrite, not neopixelWrite: the latter is [[deprecated]] in Arduino core 3.x and is
    // a thin forwarder to this one.
    rgbLedWrite(board::kStatusLedPin, g, r, b);
}

/// One call per loop pass: sample BOOT, act on a completed hold, and refresh the LED.
void serviceOnboard() {
    bool holding = false;
    if (board::kHasBootButton) {
        const bool pressed = digitalRead(board::kBootPin) == LOW;
        g_bootPressed      = pressed;
        switch (g_bootHold.update(pressed, nowMs())) {
            case status::HoldDetector::Event::Holding:
                holding = true;
                break;
            case status::HoldDetector::Event::Triggered:
                log::warn("boot: BOOT held; factory reset requested");
                beep(400);  // audible confirmation before the wipe
                g_store.factoryReset();
                Serial.flush();
                ESP.restart();
                return;  // unreachable
            case status::HoldDetector::Event::Idle:
                break;
        }
    }
    if (board::kHasStatusLed) {
        status::LedInputs in;
        {
            std::lock_guard<std::mutex> lock(g_configMutex);
            in.provisioned   = g_config.provisioned();
            in.mqttEnabled   = g_config.mqtt.enabled;
            in.modbusEnabled = g_config.modbus.enabled;
        }
        in.factoryResetHolding = holding;
        in.wifiConnected       = g_wifi.connected();
        // "A device was configured", not "a device started": a bridge whose only configured
        // driver refused to start must show RED, not GREEN while polling nothing.
        in.inverterExpected    = g_devicesConfigured > 0;
        in.mqttConnected       = g_mqtt && g_mqtt->connected();
        in.modbusListening      = g_modbus.running();
        // Worst-of across every polled device, not the first one: the LED is on the bridge, so
        // it reports the bridge. Red when any device is offline, amber when any is stale or
        // invalid.
        in.inverterOnline = !g_deviceIds.empty();
        in.dataValid      = true;
        in.dataStale      = false;
        for (const auto& id : g_deviceIds) {
            if (StateHandle h = g_devices.state(id)) {
                in.inverterOnline = in.inverterOnline && h->inverterOnline;
                in.dataValid      = in.dataValid && h->dataValid;
                in.dataStale      = in.dataStale || h->dataStale;
            }
        }
        driveStatusLed(status::decide(in));
    }
}

void startOutputs() {
    if (g_outputsStarted || !g_wifi.connected()) {
        return;
    }
    g_outputsStarted = true;

    // Snapshot under the lock, then configure everything from the copy: this runs on the
    // loop task and reads many string members, any of which the AsyncTCP task could be
    // replacing (see g_configMutex). One copy at startup beats fine-grained locking below.
    Configuration configSnapshot;
    {
        std::lock_guard<std::mutex> lock(g_configMutex);
        configSnapshot = g_config;
    }

    // Time first: SNTP needs the network (and the DHCP lease that may carry the NTP server), and
    // starting it here means every log line below already gets a wall-clock stamp once it syncs.
    g_time.begin(configSnapshot);

    if (configSnapshot.modbus.enabled) {
        const modbus::ModbusServerConfig cfg = modbus::serverConfigFrom(
            configSnapshot.modbus, static_cast<uint8_t>(g_devicesConfigured));
        g_modbus.setConfig(cfg);
        const bool listening = g_modbus.begin();
        if (g_modbus.servedDevices() <= 1) {
            log::info("modbus: %s on :%u (unit %u)", listening ? "listening" : "failed to start",
                      cfg.port, cfg.inverterUnitId);
        } else {
            log::info("modbus: %s on :%u (units %u-%u, one per inverter)",
                      listening ? "listening" : "failed to start", cfg.port, cfg.inverterUnitId,
                      g_modbus.unitIdFor(g_modbus.servedDevices() - 1));
        }
        // Which unit is which inverter, once, at boot: on a bus of identical inverters the
        // per-device lines above cannot be told apart.
        for (size_t i = 0; i < g_configSlotIds.size() && i < g_modbus.servedDevices(); ++i) {
            log::info("modbus: unit %u -> %s", static_cast<unsigned>(g_modbus.unitIdFor(i)),
                      g_configSlotIds[i].empty() ? "(configured device did not start)"
                                                 : g_configSlotIds[i].c_str());
        }
        if (g_modbus.servedDevices() < g_devicesConfigured) {
            // Which of the two limits was hit, because the fix differs: lowering the base is no
            // help at all when the diagnostics unit is sitting inside the run (validate() only
            // stops it equalling unit_id, not landing a few above it).
            const int firstUnserved = cfg.inverterUnitId + g_modbus.servedDevices();
            log::warn("modbus: only %u of %u configured devices are reachable over Modbus TCP -- "
                      "unit %d is %s. %s",
                      static_cast<unsigned>(g_modbus.servedDevices()),
                      static_cast<unsigned>(g_devicesConfigured), firstUnserved,
                      firstUnserved == cfg.diagnosticsUnitId ? "the diagnostics unit"
                                                             : "past 247, the last valid address",
                      firstUnserved == cfg.diagnosticsUnitId
                          ? "Move modbus.diagnostics_unit_id out of the range."
                          : "Lower modbus.unit_id.");
        }
    }

    if (configSnapshot.mqtt.enabled && !configSnapshot.mqtt.host.empty()) {
        mqtt::MqttConfig cfg;
        cfg.enabled          = true;
        cfg.host             = configSnapshot.mqtt.host;
        cfg.port             = configSnapshot.mqtt.port;
        cfg.username         = configSnapshot.mqtt.username;
        cfg.password         = configSnapshot.mqtt.password;
        cfg.baseTopic        = configSnapshot.mqtt.baseTopic;
        cfg.discoveryPrefix  = configSnapshot.mqtt.discoveryPrefix;
        cfg.discoveryEnabled = configSnapshot.mqtt.discoveryEnabled;
        cfg.qos              = configSnapshot.mqtt.qos;
        g_mqtt               = std::make_unique<mqtt::MqttOutput>(cfg);
        g_mqtt->setDiagnostics(&g_diagnostics);
        // Same function REST submits through -- one counter, one queue, regardless of which
        // transport a command arrived on.
        g_mqtt->setCommandHandler(submitCommand);
        g_mqtt->setCommandOutcomeProvider(
            [](const std::string& deviceId, const std::string& requestId) {
                return g_commandQueue.outcomeFor(deviceId, requestId);
            });
        if (g_relays.count() > 0) {
            g_mqtt->setRelayCommandHandler([](uint8_t index, bool on) {
                std::lock_guard<std::mutex> lock(g_relayMutex);
                return g_relays.set(index, on);
            });
            g_mqtt->setDrmCommandHandler(
                [](const std::string& mode) { return applyDrmMode(mode) == CommandResult::Ok; });
        }
        g_mqtt->begin(bridgeInfo());
        // The host is not a secret; the password must never reach a log.
        log::info("mqtt: broker %s:%u", cfg.host.c_str(), cfg.port);
    }

    log::info("web: http://%s/", g_wifi.ipAddress().c_str());
}

void startRestApi() {
    rest::RestContext ctx;
    ctx.devices     = &g_devices;
    ctx.diagnostics = &g_diagnostics;
    ctx.registry    = &g_registry;
    ctx.config      = &g_config;
    // The one sanctioned write path to g_config after boot. The AsyncTCP task publishes a
    // whole new Configuration here while loop()/rs485Task read string members via
    // bridgeInfo(); without the lock a settings save landing mid-poll is a use-after-free.
    ctx.applyConfig = [](const Configuration& c) {
        {
            std::lock_guard<std::mutex> lock(g_configMutex);
            g_config = c;
        }
        // Log level is live, not boot-only, which is why configChangeRequiresReboot() omits it:
        // the logger's level is a plain setter on a global.
        log::setLevel(c.logLevel);
        // The relay gates follow the config immediately -- no restart. Closing either one
        // releases every relay; RelayController does that itself.
        {
            std::lock_guard<std::mutex> lock(g_relayMutex);
            g_relays.setReadOnlyMode(c.security.readOnlyMode);
            g_relays.setEnabled(c.relays.enabled);
        }
        g_commandDispatcher.setReadOnlyMode(c.security.readOnlyMode);
        g_commandDispatcher.setWritesEnabled(c.control.inverterWritesEnabled);
    };
    ctx.bridgeInfo  = bridgeInfo;
    ctx.clock       = nowMs;
    // Configuration slot -> unit id, which is the mapping only this file knows.
    ctx.modbusUnitIdFor = [](const DeviceId& id) -> uint8_t {
        for (size_t i = 0; i < g_configSlotIds.size(); ++i) {
            if (g_configSlotIds[i] == id) {
                return g_modbus.running() ? g_modbus.unitIdFor(i) : 0;
            }
        }
        return 0;
    };
    // The same table, answering the other question the outside world cannot work out for
    // itself: which configured row a running device came from.
    ctx.configSlotFor = [](const DeviceId& id) -> int {
        for (size_t i = 0; i < g_configSlotIds.size(); ++i) {
            if (g_configSlotIds[i] == id) {
                return static_cast<int>(i);
            }
        }
        return -1;
    };
    ctx.saveConfig  = [](const Configuration& c) { return g_store.save(c); };
    // Request only -- the poll itself runs on rs485Task, exactly like discovery. A pollOnce()
    // here would run a seconds-long bus transaction inside an AsyncTCP callback and race the
    // periodic poll for the bus lock: the mock has no bus and always won, but against a real
    // inverter the wizard's test poll lost and got 409 "bus_busy".
    ctx.requestPoll = [] {
        if (!g_context) {
            return false;
        }
        g_manualPollRequested = true;
        return true;
    };
    ctx.requestReboot = [] {
        // Do NOT restart here. This runs inside an AsyncTCP callback and the response has only
        // been *queued*, not sent -- restarting drops the connection before it goes out, and
        // the browser reports a network error for a request that actually succeeded. Worse, a
        // blocking delay() in this callback stalls the whole web server.
        //
        // Hand it to loop() instead, with enough time for the socket to flush.
        g_rebootAtMs = nowMs() + 1500;
    };
    ctx.requestDiscovery = [](bool extended) {
        // A driver capture is refused for a different reason than the rest: it does not want
        // the bus and would happily record through a probe sweep, but a sweep re-registers
        // every inverter, which no driver does in normal operation, so the report would not
        // show the driver's own conversation.
        if (busToolBusy()) {
            return false;
        }
        return g_discovery.request(extended);
    };
    ctx.discoveryReport     = [] { return g_discovery.report(); };
    // Both discovery and a driver capture exclude it: it takes the bus away from the driver,
    // which is exactly the traffic a driver capture records.
    ctx.requestCapture = [](const diag::CaptureConfig& config, const SerialProfile& profile) {
        if (busToolBusy()) {
            return false;
        }
        return g_capture.request(config, profile);
    };
    ctx.captureReport = [] { return g_capture.report(); };
    // Nothing else may hold or be about to hold the bus: a recording of a probe sweep or of a
    // passive window (in which the bridge says nothing at all) is not what this report claims
    // to contain.
    ctx.requestDriverCapture = [](const diag::TapConfig& config) {
        // A waiting register read too: it would land inside the window and be filed as the
        // driver's own traffic.
        if (busToolBusy()) {
            return false;
        }
        // The line is not the operator's to choose here: there is a working driver already
        // talking. Read from the bridge rather than taken from the request, so the report
        // cannot describe a line the capture did not run at.
        std::lock_guard<std::mutex> lock(g_configMutex);
        return g_driverCapture.request(config, effectiveSerialProfile());
    };
    ctx.driverCaptureReport = [] { return g_driverCapture.report(); };
    // Refused while anything else holds or is about to hold the bus: a read inside a probe
    // sweep, a passive window or a driver capture either goes out on a line it was not meant
    // for or lands in a recording that claims to be something else.
    ctx.requestRegisterRead = [](const RegisterReadRequest& request) {
        if (busToolBusy()) {
            return false;
        }
        return g_registerReader.request(request);
    };
    ctx.registerReadReport = [] { return g_registerReader.report(); };
    ctx.registerReadFitsBus = [] {
        std::vector<const DriverDescriptor*> drivers;
        for (const auto& d : g_drivers) {
            drivers.push_back(&d->descriptor());
        }
        return registerReadFitsBus(drivers);
    };
    ctx.busAddressProfiles = [] {
        std::vector<BusAddressProfile> out;
#if ENABLE_DRIVER_MODBUS_PROFILE
        for (size_t i = 0; i < profile::profileCount(); ++i) {
            const profile::DeviceProfile& p = profile::profileAt(i);
            if (p.busAddress != nullptr) {
                out.push_back({p.id, p.displayName, p.busAddress->address,
                               p.busAddress->serialStart, p.busAddress->serialCount,
                               p.busAddress->verified,
                               p.hasSerial ? p.serial : SerialProfile{}});
            }
        }
#endif
        return out;
    };
    // The CONFIGURED drivers, not the running ones. A new bridge has no driver configured and
    // polls with the first one compiled in, which may not be Modbus; and halfway through setting
    // up a chain the configuration is already Modbus while the running driver still is not.
    ctx.busAddressFitsBus = [] {
        std::lock_guard<std::mutex> lock(g_configMutex);
        return registerReadFitsBus(app::configuredDrivers(g_config, g_registry));
    };
    ctx.busAddressOwner = [](uint8_t address) {
        {
            std::lock_guard<std::mutex> lock(g_configMutex);
            const std::string owner = app::addressOwner(g_config, g_registry, address);
            if (!owner.empty()) {
                return owner + " in the configuration";
            }
        }
        const bool polled = std::find(g_polledAddresses.begin(), g_polledAddresses.end(),
                                      static_cast<long>(address)) != g_polledAddresses.end();
        return std::string(polled ? "an inverter the bridge still polls there; restart it first"
                                  : "");
    };
    ctx.requestBusAddress = [](const BusAddressRequest& request) {
        if (busToolBusy()) {
            return false;
        }
        BusAddressRequest placed = request;
        std::vector<const DriverDescriptor*> running;
        for (const auto& d : g_drivers) {
            running.push_back(&d->descriptor());
        }
        // Running Modbus drivers already hold the line at the bus's settings, which may differ
        // from the profile's. Anything else, or nothing, leaves it elsewhere: then the runner
        // sets it for this one request, a stored override first.
        if (!running.empty() && registerReadFitsBus(running)) {
            placed.line.reset();
        } else {
            std::lock_guard<std::mutex> lock(g_configMutex);
            if (g_config.serial.enabled) {
                placed.line = g_config.serial.profile;
            }
        }
        return g_busAddress.request(placed);
    };
    ctx.busAddressReport = [] { return g_busAddress.report(); };
    // A driver query goes out on the bus like a register read, so it excludes and is excluded
    // by the others.
    ctx.requestDriverQuery = [](const std::string& deviceId, const std::string& query) {
        if (busToolBusy()) {
            return false;
        }
        return g_driverQuery.request(deviceId, query);
    };
    ctx.driverQueryReport  = [] { return g_driverQuery.report(); };
    ctx.driverQueryCatalog = [] {
        std::vector<DriverQueryCatalogEntry> catalog;
        for (size_t i = 0; i < g_deviceIds.size() && i < g_contexts.size(); ++i) {
            auto queries = g_contexts[i]->driver().diagnosticQueries();
            if (!queries.empty()) {
                catalog.push_back({g_deviceIds[i], std::move(queries)});
            }
        }
        return catalog;
    };
    ctx.faultFrames = [] { return g_faultLog.snapshot(); };
    // From the web task, while the bus task polls. Safe because g_contexts is complete before
    // any output starts and decodeFaultFrame() is a const function of its arguments.
    ctx.decodeFaultFrame = [](const std::string& deviceId, const std::vector<uint8_t>& frame) {
        for (size_t i = 0; i < g_deviceIds.size() && i < g_contexts.size(); ++i) {
            if (faultlog::storedId(g_deviceIds[i]) == deviceId) {
                return g_contexts[i]->driver().decodeFaultFrame(frame.data(), frame.size());
            }
        }
        return std::vector<FaultFrameField>{};
    };
    ctx.requestFactoryReset = [] { return g_store.factoryReset(); };
    // The undo behind a configuration restore. Straight through to the store, which owns the
    // stash, the save it belongs to and the swap; the REST layer only decides when.
    ctx.saveKeepingUndo = [](const Configuration& c, bool& undoStored) {
        return g_store.saveKeepingUndo(c, undoStored);
    };
    ctx.hasRollback    = [] { return g_store.hasRollback(); };
    ctx.rollbackConfig = [](Configuration& out) {
        const auto result = g_store.rollback(out);
        return result == LoadResult::Ok || result == LoadResult::Migrated;
    };
    ctx.peekRollback = [](Configuration& out, bool& sameAsRunning) {
        const auto result = g_store.peekRollback(out, sameAsRunning);
        return result == LoadResult::Ok || result == LoadResult::Migrated;
    };
    // Clears a dump the operator has dealt with. Without it every later diagnostics read keeps
    // reporting the same old crash, and "is this new?" becomes unanswerable. The cached copy is
    // updated in the same breath so the next payload agrees with the flash.
    ctx.clearCoredump = [] {
        if (!diag::eraseCoredump()) {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(g_coredumpMutex);
            g_coredump = {};
        }
        return true;
    };
    ctx.portalActive        = [] { return g_wifi.portalActive(); };
    ctx.scanNetworks        = scanNetworksJson;
    // Unconditional, unlike the relay handlers below: commands target inverters, not relays,
    // so they exist regardless of board. The same function MQTT's command topic is wired to.
    ctx.submitCommand  = submitCommand;
    ctx.commandOutcome = [](const std::string& deviceId, const std::string& requestId) {
        return g_commandQueue.outcomeFor(deviceId, requestId);
    };
    if (g_relays.count() > 0) {
        // Behind the same mutex as the MQTT path: REST commands arrive on the AsyncTCP
        // task, MQTT commands on the MQTT task.
        ctx.setRelay = [](uint8_t index, bool on) {
            std::lock_guard<std::mutex> lock(g_relayMutex);
            return g_relays.set(index, on);
        };
        ctx.setDrmMode = applyDrmMode;
    }

    g_rest = std::make_unique<rest::RestApi>(ctx);
    g_rest->begin();
}

/// Clears the retained topics of devices that are no longer where we announced them.
///
/// Retained discovery configs outlive the device that published them, and because availability
/// is bridge-scoped an orphaned entity does not go unavailable -- it reports ONLINE forever with
/// its last value, and anything summing the inverters keeps counting it. What we announced last
/// time is the one fact nothing else survives a reboot knowing.
void reconcileAnnouncedDevices(const BridgeInfo& bridge) {
    // Only when every configured device actually started. g_deviceIds holds the devices that
    // STARTED; one skipped for a duplicate id, a driver that is not compiled in or a full slot
    // table is still configured, and tearing down its Home Assistant entities over a typo that
    // gets corrected in a minute is worse than leaving them one boot longer. Nothing here can
    // know the id of a device that never got a driver (the id comes from the driver), so the
    // whole reconciliation is deferred and the bookkeeping left untouched. A bridge with
    // devices configured and none started stops here too. One with NO devices configured passes
    // (0 of 0): whatever non-primary device trees an earlier configuration announced are now
    // genuinely removed, and the bridge-scoped tree is never cleared by devicesToForget.
    if (g_deviceIds.size() != g_devicesConfigured) {
        log::warn("MQTT: not clearing retained device topics this boot -- %u of %u configured "
                  "devices started; fix them and reboot",
                  static_cast<unsigned>(g_deviceIds.size()),
                  static_cast<unsigned>(g_devicesConfigured));
        g_announcedReconciled = true;
        return;
    }

    // What the running MQTT output actually announced under, not the live configuration: a
    // base topic saved since boot has not been announced yet, so recording it would make the
    // next boot believe the move already happened, and reading the live strings here, on
    // rs485Task, would race a PATCH replacing the whole object on the AsyncTCP task (see
    // g_configMutex). The output's own copy is fixed for its lifetime, so it needs no lock.
    const std::string& baseTopic       = g_mqtt->baseTopic();
    const std::string& discoveryPrefix = g_mqtt->discoveryPrefix();

    const auto previous = g_store.announcement();
    // Say it, once, if the tree moved. Nothing is cleared automatically: the retained payloads
    // under an old base topic are litter, but if only the base topic changed the discovery
    // configs under the old prefix are the live Home Assistant entities (deviceUniqueBase()
    // does not include it, so they are OVERWRITTEN in place, not orphaned). An automatic sweep
    // that gets that distinction wrong deletes a working device from a dashboard unattended;
    // the bridge names the old topics instead. See docs/mqtt.md.
    if (previous.prefixesKnown()) {
        if (previous.baseTopic != baseTopic) {
            log::warn("MQTT: base topic changed %s -> %s; retained payloads under "
                      "%s/%s/... are no longer updated (docs/mqtt.md explains how to clear them)",
                      previous.baseTopic.c_str(), baseTopic.c_str(),
                      previous.baseTopic.c_str(), bridge.bridgeId.c_str());
        }
        if (previous.discoveryPrefix != discoveryPrefix) {
            log::warn("MQTT: discovery prefix changed %s -> %s; Home Assistant will keep the old "
                      "entities until the retained configs under %s/ are cleared",
                      previous.discoveryPrefix.c_str(), discoveryPrefix.c_str(),
                      previous.discoveryPrefix.c_str());
        }
    }

    mqtt::AnnouncementRecord record;
    record.baseTopic       = baseTopic;
    record.discoveryPrefix = discoveryPrefix;
    record.devices.reserve(g_deviceIds.size());
    for (const auto& id : g_deviceIds) {
        record.devices.push_back({id, id == g_primaryDeviceId});
    }

    bool allCleared = true;
    for (const auto& id :
         mqtt::devicesToForget(previous.devices, g_deviceIds, g_primaryDeviceId)) {
        if (!g_mqtt->forgetDevice(id, bridge)) {
            allCleared = false;
            // Kept in the record even though it is gone from the configuration: dropping it
            // here would be the last time anything knew it existed, and its entities would then
            // be orphaned for good.
            record.devices.push_back({id, false});
        }
    }
    if (!allCleared && ++g_announcedAttempts < 5) {
        return;  // link hiccup or a full outbox; try again next pass
    }
    if (!allCleared) {
        log::warn("MQTT: could not clear every removed device's topics; will retry next boot");
    }
    if (!g_store.setAnnouncement(record)) {
        log::warn("MQTT: could not record which devices were announced; removing one later will "
                  "leave its Home Assistant entities behind");
    }
    g_announcedReconciled = true;
}

/// Puts every driver back on the bus and the line back where it belongs.
///
/// Needed after anything that took the bus away from the poll loop and left it changed.
/// Discovery re-registers every inverter and resets the line to the driver's own first
/// profile; a capture leaves the line on whatever the operator asked to listen at. Both end
/// with a bus the driver no longer agrees with, so both end here.
void restoreDriverLine() {
    for (auto& d : g_drivers) {
        d->begin(g_transport);
    }
    if (!g_drivers.empty()) {
        // begin() has just put the line back on the driver's own first profile, as at boot.
        // Without this the stored override is undone and the inverter goes quiet until the next
        // power cycle.
        applySerialOverride();
    }
}

/// Moves what a device's driver kept after a poll into the log, and says so per record.
///
/// Two lines, because the logger clips a message at 219 characters and one line with both the
/// header and the bytes would lose the end of the frame. With a timestamp, up to 69 bytes fit;
/// a longer frame is clipped here and kept whole (up to faultlog::kFrameBytes) in g_faultLog.
void recordFaultFrames(size_t index) {
    for (const FaultRecord& rec : g_contexts[index]->driver().takeFaultRecords()) {
        std::string hex;
        char        byte[4];
        for (const uint8_t b : rec.frame) {
            std::snprintf(byte, sizeof(byte), hex.empty() ? "%02X" : " %02X", b);
            hex += byte;
        }
        log::warn("fault frame %s on %s: status %u, %u byte(s)", faultRecordReasonName(rec.reason),
                  g_deviceIds[index].c_str(), static_cast<unsigned>(rec.statusCode),
                  static_cast<unsigned>(rec.frame.size()));
        log::warn("fault frame: %s", hex.c_str());
        g_faultLog.push(g_deviceIds[index], rec,
                        g_time.synced() ? static_cast<uint32_t>(time(nullptr)) : 0,
                        static_cast<uint32_t>(nowMs() / 1000));
    }
}

void rs485Task(void* /*arg*/) {
    for (;;) {
        // One feed per iteration; the 120 s budget (see the watchdog setup in setup()) covers a
        // normal one. An extended discovery run does not fit in one feed and feeds per probe.
        esp_task_wdt_reset();
        // Own stack headroom into diagnostics: the 8192 sizing rests on one measured crash, and
        // this keeps creeping growth visible in the API. ESP-IDF returns BYTES (StackType_t is
        // uint8_t on xtensa); the scan only walks the unused region.
        g_diagnostics.recordRs485StackFree(
            static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr)));
        // The driver capture does NOT `continue`. Every other branch here takes the iteration
        // away from polling because it needs the bus to itself; this one arms a recorder and
        // gets out of the way, because the poll further down is the traffic it records. It is
        // first so that a capture armed this iteration covers the poll in the same iteration.
        switch (g_driverCapture.service(g_transport)) {
            case DriverCaptureService::Armed:
                log::info("driver capture: recording the bus for %u s",
                          static_cast<unsigned>(g_driverCapture.report().config.durationMs / 1000));
                break;
            case DriverCaptureService::Collected: {
                const auto report = g_driverCapture.report();
                log::info("driver capture: %u frames (%u sent, %u received), %u bytes",
                          static_cast<unsigned>(report.frames.size()),
                          static_cast<unsigned>(report.txFrames),
                          static_cast<unsigned>(report.rxFrames),
                          static_cast<unsigned>(report.totalBytes));
                break;
            }
            case DriverCaptureService::Idle:
            case DriverCaptureService::Recording:
                break;
        }
        // Discovery first, and instead of polling this cycle: probing re-registers every
        // inverter on the bus, so the two must never interleave. This task owns the bus, which
        // is why the web handler only ever *requests* a run.
        // The watchdog is fed per PROBE, not once per iteration: an extended run sweeps many
        // addresses per driver per profile, and on a silent bus every probe is a response
        // timeout.
        if (g_discovery.runIfRequested(g_transport, [] { esp_task_wdt_reset(); })) {
            Serial.printf("[discovery] %s\n", g_discovery.report().outcome.reason.c_str());
            // The probe left the bus re-registered and the line on the driver's default; make
            // every device pick that up rather than poll a stale address.
            restoreDriverLine();
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        // A capture, on exactly the same terms: instead of this cycle's poll, never alongside
        // it, so the bus is never listened to AND polled at once.
        //
        // The watchdog is fed per read iteration, not once here: a window is tens of seconds
        // inside this single iteration, which the 120 s budget would not survive at the
        // maximum window length.
        if (g_capture.runIfRequested(g_transport, [] { esp_task_wdt_reset(); })) {
            const auto report = g_capture.report();
            log::info("capture: %u frames, %u bytes, %u with a valid Modbus CRC",
                      static_cast<unsigned>(report.frames.size()),
                      static_cast<unsigned>(report.totalBytes),
                      static_cast<unsigned>(report.modbusFrames));
            // Only when the line was actually changed. The capture listens at settings the
            // operator chose, which for an unidentified device is NOT the driver's, so leaving
            // them in place would silence a working inverter until the next reboot. But a run
            // that could not take the bus never got that far, and re-running begin() on every
            // driver is a registration handshake on the AA55 family -- real traffic, on a bus
            // that just said it was busy.
            if (report.lineReconfigured) {
                restoreDriverLine();
            }
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        // A register read, on the same terms: one transaction in place of this cycle's poll,
        // on the line the driver is using, which is the line the device is listening at.
        if (g_registerReader.runIfRequested(g_transport)) {
            const auto report = g_registerReader.report();
            log::info("register read: unit %u fn 0x%02X %u+%u -> status %u",
                      report.request.unitId, report.request.functionCode, report.request.start,
                      report.request.count, static_cast<unsigned>(report.outcome.status));
            continue;
        }
        // An address change, on the same terms but up to fourteen transactions: each a pause of a
        // second and at most a 3 s deadline, so under a minute of the 120 s watchdog budget.
        if (g_busAddress.runIfRequested(g_transport, !g_commandDispatcher.readOnlyMode(),
                                        [] { vTaskDelay(pdMS_TO_TICKS(kBusAddressGapMs)); })) {
            const auto report = g_busAddress.report();
            log::info("bus address %s: %u -> %u: %s%s", busAddressActionName(report.request.action),
                      static_cast<unsigned>(report.request.from),
                      static_cast<unsigned>(report.request.to), busAddressResultName(report.result),
                      report.written ? " (written)" : "");
            if (report.request.line.has_value()) {
                restoreDriverLine();
            }
            continue;
        }
        // A driver query, on the same terms: one transaction in place of this cycle's poll.
        if (g_driverQuery.runIfRequested([](const std::string& id) -> InverterDriver* {
                for (size_t i = 0; i < g_deviceIds.size() && i < g_contexts.size(); ++i) {
                    if (g_deviceIds[i] == id) {
                        return &g_contexts[i]->driver();
                    }
                }
                return nullptr;
            })) {
            const auto report = g_driverQuery.report();
            log::info("driver query %s on %s -> %s", report.query.c_str(), report.deviceId.c_str(),
                      report.deviceFound ? diagnosticStatusName(report.result.status)
                                         : "unknown_device");
            continue;
        }
        // A queued write command, on the same terms as discovery and capture above: instead of
        // this cycle's poll, never alongside it. dispatch() may run a real RS485 transaction
        // (execute() on a writable driver), so it gets the same exclusive slot a poll would.
        //
        // REST and MQTT both reach g_commandQueue (see submitCommand() above). A driver that
        // does not declare the capability is refused by dispatch() before execute() runs; see
        // docs/security.md for which drivers accept writes.
        std::optional<CommandQueue::Request> expired;
        if (auto request = g_commandQueue.take(nowMs(), &expired)) {
            DeviceContext* target = nullptr;
            for (size_t i = 0; i < g_deviceIds.size(); ++i) {
                if (g_deviceIds[i] == request->deviceId) {
                    target = g_contexts[i].get();
                    break;
                }
            }
            const DispatchOutcome outcome =
                target != nullptr
                    ? g_commandDispatcher.dispatch(request->command, target->driver())
                    : DispatchOutcome{CommandResult::Rejected,
                                      "unknown device id '" + request->deviceId + "'"};
            log::info("command %s on %s: %s", commandTypeName(request->command.type),
                      request->deviceId.c_str(), outcome.reason.c_str());
            g_commandQueue.recordOutcome(request->deviceId, request->command.requestId, outcome);
            continue;
        }
        if (expired) {
            log::warn("command %s on %s: refused, waited more than %u s for the bus",
                      commandTypeName(expired->command.type), expired->deviceId.c_str(),
                      static_cast<unsigned>(kMaxCommandAgeMs / 1000));
        }
        // At most ONE device per iteration, round-robin. Not a loop over all of them: the
        // watchdog is fed once per iteration, and a bus of eight silent devices would spend
        // eight transaction deadlines back to back before the outputs below ever ran. One per
        // pass keeps the loop's timing independent of how many inverters are chained, and the
        // cursor keeps a device whose backoff has expired from always losing to the one before
        // it in the list.
        if (!g_contexts.empty()) {
            // A manual poll always goes to the first started device, never to whichever device
            // the cursor sits on: the wizard's test poll and POST /actions/poll are both read
            // back through /api/v1/status, which serves the FIRST device. exchange() clears the
            // flag, so one request is one poll.
            if (g_manualPollRequested.exchange(false)) {
                const uint64_t   pollStart = nowMs();
                const PollResult r         = g_contexts.front()->pollOnce();
                recordFaultFrames(0);
                if (r == PollResult::Ok) {
                    g_diagnostics.recordPollDuration(
                        static_cast<uint32_t>(nowMs() - pollStart));
                }
                if (r != PollResult::Ok) {
                    log::warn("manual poll of %s: %s", g_deviceIds.front().c_str(),
                              pollResultName(r));
                }
            }
            for (size_t i = 0; i < g_contexts.size(); ++i) {
                const size_t index = (g_pollCursor + i) % g_contexts.size();
                DeviceContext& ctx = *g_contexts[index];
                if (!ctx.due(nowMs())) {
                    continue;
                }
                const uint64_t   pollStart = nowMs();
                const PollResult r         = ctx.pollOnce();
                recordFaultFrames(index);
                if (r == PollResult::Ok) {
                    // Wall time of the whole transaction as this task experienced it,
                    // preemption included: this is the number that moves when something else
                    // contends for the core or the bus stalls short of a timeout. Failures are
                    // excluded; the snapshot field's comment says why.
                    g_diagnostics.recordPollDuration(
                        static_cast<uint32_t>(nowMs() - pollStart));
                }
                if (r != PollResult::Ok) {
                    // One line per attempt, no payload. The device ID rather than a position:
                    // a position among the STARTED devices is not the position in the config,
                    // and the ID carries the address someone standing at the bus needs.
                    log::warn("poll %s: %s", g_deviceIds[index].c_str(), pollResultName(r));
                }
                g_pollCursor = (index + 1) % g_contexts.size();
                break;
            }
        }
        // Every output takes every device: MQTT/Home Assistant by topic subtree, REST by device
        // id, Modbus TCP by unit id, Prometheus by a `device` label. docs/architecture.md has
        // the table of what each one did about backwards compatibility for device 1.
        //
        // Unconditionally: with no device started (a relay board with no inverter, or every
        // configured device failed) MQTT must still say `online` and subscribe to the relay/DRM
        // topics. The views are then empty: MQTT announces the bridge alone, and Modbus TCP,
        // which updates a unit's map only for a device that started, keeps every unit at its
        // "unknown" sentinels.
        {
            const auto bridge = bridgeInfo();
            const auto diag   = g_diagnostics.snapshot();
            // Snapshots held for the whole block: MqttOutput::DeviceView keeps raw pointers
            // into them, so the shared_ptrs have to outlive the loop() call.
            std::vector<StateHandle>               held;
            std::vector<mqtt::MqttOutput::DeviceView> views;
            held.reserve(g_deviceIds.size());
            views.reserve(g_deviceIds.size());
            for (const auto& id : g_deviceIds) {
                if (StateHandle h = g_devices.state(id)) {
                    held.push_back(std::move(h));
                    // Primary is the CONFIGURED first device, not the first that happened to
                    // start. When it fails to start no device is primary and nobody inherits
                    // its topics, its Home Assistant entities or its history.
                    views.push_back({id, held.back().get(), id == g_primaryDeviceId});
                }
            }
            // Every device, one Modbus unit id each: configuration slot i is served at
            // inverterUnitId + i. Keyed on g_configSlotIds, not on the compacted g_deviceIds
            // (see its declaration). A slot with no device is passed as null; refresh() leaves
            // its map at the constructed sentinels, so that unit answers offline with no
            // readings rather than someone else's.
            std::vector<const DeviceState*> modbusDevices;
            modbusDevices.reserve(g_configSlotIds.size());
            for (const auto& slotId : g_configSlotIds) {
                const auto it = std::find_if(views.begin(), views.end(),
                                             [&slotId](const mqtt::MqttOutput::DeviceView& v) {
                                                 return !slotId.empty() && v.id == slotId;
                                             });
                modbusDevices.push_back(it == views.end() ? nullptr : it->state);
            }
            g_modbus.refresh(modbusDevices, bridge, diag, nowMs());
            if (g_mqtt) {
                // Once, on the first connected pass -- before loop() below, so the clears are
                // queued ahead of this boot's own discovery announcements.
                if (!g_announcedReconciled && g_mqtt->connected()) {
                    reconcileAnnouncedDevices(bridge);
                }
                g_mqtt->loop(views, bridge, diag, nowMs());
            }
            if (g_rest) {
                g_rest->notifyState(nowMs(), diag.pollSuccessTotal + diag.pollFailureTotal);
            }
        }
        // Never a long delay: an unreachable inverter must not stall the task or the watchdog.
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

}  // namespace

void setup() {
    // No GPIO is driven here: the safest state for a pin with no known function is untouched
    // hi-Z. Relay pins are configured further down, on the boards that have them.
    // First thing, before anything that could crash: a boot that dies during setup still
    // leaves its predecessor's death recorded, and its own becomes the next entry.
    g_bootRecord = breadcrumbs::begin(
        g_rtcStore.crumbs, (static_cast<uint32_t>(kFirmwareMajor) << 16) |
                               (static_cast<uint32_t>(kFirmwareMinor) << 8) | kFirmwarePatch);
    g_faultLog.begin();

    Serial.begin(115200);
    const uint32_t serialDeadline = millis() + 2000;
    while (!Serial && millis() < serialDeadline) {
        delay(10);
    }
    // Headless operation is the normal state: no USB host for months. HWCDC's default TX
    // timeout is 100 ms PER WRITE once the 256-byte ring fills with nobody draining it, and
    // the logger runs on rs485Task too, so every log line would stall polling for up to that
    // timeout. Zero means drop-when-full: the REST log ring keeps every line anyway.
    Serial.setTxTimeoutMs(0);

    Serial.printf("\nHeliograph %s\nboard: %s\nreset reason: %d\n", kFirmwareVersion,
                  board::kName, static_cast<int>(esp_reset_reason()));

    // From the very first log line: uptime stamps until the clock is valid, wall-clock the
    // moment it is -- which on RTC boards is seconds from now, long before any network.
    TimeManager::installLogTimestamps();

    const auto loaded = g_store.load(g_config);
    // Apply the stored level before anything else logs, or the first lines ignore it.
    log::setLevel(g_config.logLevel);

    // TZ before the FIRST log:: call, not merely before the RTC restore. formatLogTimestamp
    // renders through localtime_r, so a stamped line written while TZ is unset comes out in
    // UTC with nothing saying so. A warm reset (OTA reboot, the reboot action) keeps the system
    // clock, so the clock is already valid here and the config line below was stamped in UTC on
    // every OTA boot, the one whose log gets read; a cold start has no valid clock yet and
    // carries an uptime stamp instead.
    //
    // This is as early as it can go: the zone comes out of the stored configuration, so the
    // load above has to have happened, and nothing on that path logs.
    setenv("TZ", g_config.ntp.timezone.c_str(), 1);
    tzset();

    log::info("config: %s (log level %s)", loadResultName(loaded), logLevelName(g_config.logLevel));
    // What a salvage of a refused configuration had to leave out -- collected by load() and
    // logged here, after tzset, for the reason above.
    for (const auto& note : g_store.salvageNotes()) {
        log::warn("config: %s", note.c_str());
    }

    // Once per boot, before anything else can panic on top of it. A dump here means the PREVIOUS
    // run crashed; saying so in the boot log is half the value, because that log is what gets
    // read after an unexplained reboot.
    g_coredump = diag::readCoredumpSummary();
    if (g_coredump.present) {
        log::warn("coredump: previous boot crashed in task '%s' at pc 0x%08lX "
                  "(clear it from Diagnostics once handled)",
                  g_coredump.taskName.empty() ? "?" : g_coredump.taskName.c_str(),
                  static_cast<unsigned long>(g_coredump.programCounter));
    }
    if (loaded == LoadResult::Corrupt || loaded == LoadResult::FutureVersion) {
        // Defaults, so the device lands in the setup portal. Better than running on values we
        // could not parse or do not understand.
        Serial.println("[config] falling back to defaults; the setup portal will start");
    }

    // RTC restore, before anything else that logs at length: with a battery-backed
    // PCF85063 (board::kHasRtc) the system clock is valid from here on, so every log line
    // below carries a wall-clock timestamp even when the network never comes up -- which
    // is exactly the boot you end up debugging.
    if (rtc::begin()) {
        time_t stored = 0;
        if (rtc::readUtc(stored)) {
            const timeval tv{stored, 0};
            settimeofday(&tv, nullptr);
            char         buf[24];
            const size_t n = log::formatIsoLocalTime(buf, sizeof(buf), stored);
            // formatIsoLocalTime leaves buf untouched when localtime_r rejects the epoch or
            // strftime does not fit, so printing it unconditionally would read uninitialised
            // stack. Same guard as the NTP-sync line in time_manager.cpp.
            log::info("rtc: clock restored: %s (awaiting ntp for drift correction)",
                      n > 0 ? buf : "?");
        } else {
            // Deliberately does not name a cause. readUtc() refuses for several distinct
            // reasons -- I2C read failed, oscillator stopped, a byte that is not valid BCD, a
            // field out of range, a year outside 2024-2099, a date that does not exist -- and
            // only the oscillator one means "flat backup cell"; naming it would send someone to
            // replace a battery over a wiring or I2C fault.
            log::warn("rtc: present but gave no usable time; running without it until ntp "
                      "(flat backup cell, or a bad read -- check the I2C wiring if it persists)");
        }
    }

    // Relays, on boards that have them: pins to OUTPUT and everything de-energised before
    // anything else can fail. The gates start closed (read-only on, enabled off) and only
    // the config below opens them. Under HELIOGRAPH_MOCK_RELAYS the mock build exposes
    // virtual relays through the full MQTT/REST/HA stack without touching a single pin.
#if defined(HELIOGRAPH_MOCK_RELAYS)
    g_relays.begin(HELIOGRAPH_MOCK_RELAYS, [](uint8_t i, bool on) {
        log::info("relay[mock] %u -> %s", i + 1, on ? "ON" : "OFF");
    });
#else
    if (board::kRelayCount > 0) {
        for (int i = 0; i < board::kRelayCount; ++i) {
            pinMode(board::kRelayPins[i], OUTPUT);
        }
        g_relays.begin(static_cast<uint8_t>(board::kRelayCount), [](uint8_t i, bool on) {
            digitalWrite(board::kRelayPins[i],
                         (on == board::kRelayActiveHigh) ? HIGH : LOW);
        });
    }
#endif
    g_relays.setReadOnlyMode(g_config.security.readOnlyMode);
    g_relays.setEnabled(g_config.relays.enabled);
    g_commandDispatcher.setReadOnlyMode(g_config.security.readOnlyMode);
    g_commandDispatcher.setWritesEnabled(g_config.control.inverterWritesEnabled);

    // BOOT button, status LED and buzzer, on the boards that have each. No-op elsewhere.
    initOnboardIndicators();

    // A factory-fresh device gets a UNIQUE default hostname (heliograph-a1b2c3, from the MAC)
    // instead of the shared "heliograph": two bridges on one LAN would otherwise fight over the
    // same mDNS name. Provisioned devices keep whatever hostname they were given.
    if (!g_config.provisioned() && g_config.wifi.hostname == "heliograph") {
        g_config.wifi.hostname = g_wifi.bridgeId();
    }

    registerBuiltinDrivers(g_registry);
    g_wifi.setDiagnostics(&g_diagnostics);
    // lwip only harvests the DHCP-offered NTP server (option 42) if this is armed when the
    // lease arrives -- but the arming call is dispatched via the tcpip thread, so it must
    // run AFTER the network stack exists and BEFORE the lease: exactly the hook's moment.
    // Calling it here directly, before WiFi, aborted the boot.
    g_wifi.setNetworkStackReadyHook([] { g_time.prepareDhcp(g_config); });
    g_wifi.begin(g_config);
    if (!g_config.provisioned()) {
        Serial.printf("[wifi] not provisioned; setup AP '%s' is up\n", g_wifi.apSsid().c_str());
    }

    // The driver starts regardless of the network: RS485 does not need WiFi, and a bridge
    // sitting in the setup portal should already be polling so the first page load has real
    // data on it.
    const std::string driverId = selectedDriverId();
    // Pass the configured driver options through: a unit_id or profile set in the web UI
    // must reach the driver, not silently fall back to factory defaults.
    // Device 1 comes from `driver`, the rest from `additional_devices`, in that order. One list
    // so the poll loop has one thing to walk, and so a bring-up log reads in the same order the
    // settings page shows.
    // The plan -- which devices to start and which to refuse -- is decided in app/device_plan,
    // where the host build can reach it. Its rule keeps a second instance of a single-device
    // driver from wiping the first one's address off the bus.
    const std::vector<app::PlannedDevice> planned =
        app::planDevices(g_config, driverId, g_registry);
    g_devicesConfigured = planned.size();
    // One slot per CONFIGURED device, filled in as each one starts. The Modbus unit ids are
    // keyed on this, not on the compacted g_deviceIds -- see the declaration.
    g_configSlotIds.assign(planned.size(), DeviceId{});
    if (planned.empty()) {
        log::warn("no driver configured and none compiled in; nothing will be polled");
    }

    for (size_t plannedIndex = 0; plannedIndex < planned.size(); ++plannedIndex) {
        const auto& p = planned[plannedIndex];
        // "Device 1" is the `driver` section; 2..N are additional_devices, which is how the
        // settings page numbers them. Three inverters can share one driver id, so the row and
        // the label go in the problem text: the label names the device ("device 2 (shed)") and
        // the row number is what the settings page shows.
        const std::string row = app::describeRow(p.row, p.label);

        // The refusal was decided in planDevices(), before anything was created, because for a
        // driver that cannot share a bus begin() IS the damage: the AA55 handshake opens with a
        // bus-wide RE_REGISTER, so a second instance tells the first, already-polling inverter
        // to forget its address. Only the reporting is left here.
        if (!p.shouldStart()) {
            log::warn("device '%s' skipped: this driver supports only one device per bridge",
                      p.id.c_str());
            g_deviceProblems.push_back(p.problem);
            continue;
        }

        auto driver = g_registry.create(p.id, g_transport, *p.options);
        if (!driver || !driver->begin(g_transport)) {
            // Named, and the loop continues: one unconfigurable device must not cost the others
            // their poll.
            log::warn("device '%s' could not be started; the others still poll", p.id.c_str());
            g_deviceProblems.push_back(row + " ('" + p.id + "') could not be started");
            continue;
        }
        Serial.printf("[driver] %s (%s)\n", driver->descriptor().id.c_str(),
                      supportLevelName(driver->descriptor().supportLevel));
        const DeviceId id = driver->identity().deviceId();
        // Checked BEFORE add(), because add() is idempotent: re-adding a known id hands back
        // the existing store rather than refusing. That is right for a caller re-registering
        // the same device, and wrong here -- two configured devices sharing an id would share
        // one store and overwrite each other's readings into one set of Home Assistant
        // entities.
        if (g_devices.contains(id)) {
            log::warn("device '%s' skipped: another configured device already resolves to id "
                      "'%s' -- give them different addresses", p.id.c_str(), id.c_str());
            g_deviceProblems.push_back(row + " ('" + p.id + "') resolves to " + id +
                                       ", which another configured device already uses; give "
                                       "them different addresses");
            continue;
        }
        StateStore* store = g_devices.add(id);
        if (store == nullptr) {
            log::warn("device '%s' skipped: no free device slot (max %u)", p.id.c_str(),
                      static_cast<unsigned>(kMaxDevices));
            g_deviceProblems.push_back(row + " ('" + p.id + "') has no free device slot");
            continue;
        }
        PollPolicy policy;
        policy.intervalMs = g_config.polling.intervalSeconds * 1000;
        g_contexts.push_back(std::make_unique<DeviceContext>(*driver, *store, g_diagnostics,
                                                             nowMs, policy, p.label));
        g_deviceIds.push_back(id);
        g_configSlotIds[plannedIndex] = id;
        // `planned` is in configuration order and `p` is the entry being started, so this is
        // true only for the first configured device -- never for a later one that starts first.
        if (&p == &planned.front()) {
            g_primaryDeviceId = id;
        }
        long address = 0;
        if (driver->descriptor().addressOptionKey == "unit_id" &&
            driver->descriptor().numericOption(*p.options, "unit_id", address)) {
            g_polledAddresses.push_back(address);
        }
        g_drivers.push_back(std::move(driver));
        if (g_driver == nullptr) {
            g_driver  = g_drivers.front().get();
            g_context = g_contexts.front().get();
        }
    }
    if (!g_drivers.empty()) {
        // Once, after the LAST begin(): every begin() reconfigures the line to its own driver's
        // first profile, so applying the override per device would only be undone by the next
        // one. All devices share the bus, so there is one line to set, not one per device --
        // which also means that on a MIXED bus, with the override off, the line is left on the
        // last driver's profile. Drivers whose profiles differ need the override set explicitly.
        applySerialOverride(/*captureBoot=*/true);
        if (g_drivers.size() > 1) {
            Serial.printf("[driver] polling %u devices in turn on one bus\n",
                          static_cast<unsigned>(g_drivers.size()));
        }
    }

    // The web server runs on the portal AP too -- that is how setup happens at all.
    startRestApi();

    // Pinned to core 1: WiFi and lwIP live on core 0, so network load cannot disturb RS485
    // timing. See docs/architecture.md.
    //
    // 8192, not 4096: this task runs the whole driver chain, and the deepest real path --
    // poll -> registerDevice -> transact (two ~300 B frame buffers) -> traceHex -> emit ->
    // newlib vsnprintf (~1.3 KB by itself) -- blew the 4 KB canary within seconds of the
    // first contact with a real inverter. The mock never came close:
    // its poll is pure arithmetic and never touches the transport or the hexdump path.
    TaskHandle_t rs485Handle = nullptr;
    xTaskCreatePinnedToCore(rs485Task, "rs485", 8192, nullptr, 5, &rs485Handle, 1);

    // Watchdog coverage for both application tasks, so a HANG (as opposed to a crash) in
    // loop() or rs485Task is recovered: a hang after the OTA image was confirmed healthy would
    // otherwise be permanent, because a never-resetting device also never rolls back. 120 s,
    // not the 5 s default: an extended discovery scan legitimately runs many back-to-back 3 s
    // transactions between feeds, and the purpose here is catching forever-hangs, not latency
    // policing.
    //
    // Side effect: esp_task_wdt_reconfigure applies to EVERY watched task, including the core-0
    // idle task kept by idle_core_mask. So idle starvation on core 0, which the IDF default
    // would have caught in 5 s, now takes two minutes to trip. The API has no per-task
    // timeout, so the choice is this or no idle coverage at all.
    //
    // The AsyncTCP task is watched too, though not by our choice: AsyncTCP.h defaults
    // CONFIG_ASYNC_TCP_USE_WDT to 1, we do not override it, and the library adds its own task
    // to the watchdog. Any web handler that blocks for longer than the timeout below panics
    // the device; the longest today is a WiFi scan of a few seconds. The task espMqttClient
    // creates for itself is unwatched.
    esp_task_wdt_config_t wdtConfig = {
        .timeout_ms    = 120000,
        .idle_core_mask = 1 << 0,  // keep the idle-task coverage the sdkconfig had
        .trigger_panic = true,     // panic -> reset -> (unconfirmed image) -> rollback
    };
    esp_task_wdt_reconfigure(&wdtConfig);
    enableLoopWDT();
    if (rs485Handle != nullptr) {
        esp_task_wdt_add(rs485Handle);
    }
}

void loop() {
    if (g_rebootAtMs != 0 && nowMs() >= g_rebootAtMs) {
        Serial.println("[sys] rebooting");
        Serial.flush();
        ESP.restart();
    }

    // Confirm a freshly-flashed image to the bootloader once it has run healthily, so it is not
    // rolled back on the next reboot. Latched: the check runs until it fires once. With a
    // network the gate is network health, not an inverter poll -- the inverter is gone every
    // night; without one it also needs a successful poll (see shouldConfirmHealthyBoot).
    static bool bootConfirmed = false;
    if (ota::shouldConfirmHealthyBoot(g_wifi.connected(), nowMs(), bootConfirmed,
                                      g_diagnostics.pollSuccessTotal() > 0)) {
        ota::confirmHealthyBoot();
        bootConfirmed = true;
        log::info("ota: image confirmed healthy; rollback cancelled");
    }

    // Breadcrumb heartbeat: "this life reached this uptime". Throttled inside to one RTC-RAM
    // write per second.
    breadcrumbs::tick(g_rtcStore.crumbs, nowMs());

    g_wifi.loop(nowMs());
    startOutputs();  // no-op until there is a network, and only ever runs once
    serviceOnboard();  // BOOT-hold factory reset + status LED (no-op on boards without them)

    // After every NTP sync, put the corrected time into the battery-backed RTC (when the
    // board has one), so the next boot restores an accurate clock. Runs on the loop task,
    // not in the SNTP callback: I2C from lwip's thread is asking for trouble.
    static time_t lastRtcSync = 0;
    const time_t  ntpSync     = g_time.lastSyncEpoch();
    if (ntpSync != 0 && ntpSync != lastRtcSync) {
        lastRtcSync = ntpSync;
        if (rtc::writeUtc(time(nullptr))) {
            log::debug("rtc: updated from ntp");
        }
    }

    // Feeds modbus_client_connections_total. eModbus exposes no connect hook, so count rising
    // edges of the active-client count instead. Sampled per loop pass; a connection
    // shorter than one pass can be missed, which is fine for a trend counter.
    {
        static uint16_t prevModbusClients = 0;
        const uint16_t  nowClients        = g_modbus.activeClients();
        for (uint16_t i = prevModbusClients; i < nowClients; ++i) {
            g_diagnostics.recordModbusClient();
        }
        // Say when the ceiling is reached, because eModbus will not: past maxNoClients it
        // accepts the socket, closes it and logs nothing (ModbusServerTCPasync::onClientConnect).
        // From outside that is a client which connects and is never answered, and the only way
        // to find out why is to go and read eModbus's source.
        //
        // This reports being AT the limit, not a refusal. Counting refusals would need a hook
        // eModbus does not offer. Being at the limit is the condition under which the next
        // connection is refused, which is the part worth knowing in advance.
        //
        // Edge-triggered: the limit stays reached for as long as the clients stay connected,
        // and a warning every loop pass would bury the log it belongs in.
        const uint16_t limit = g_modbus.config().maxClients;
        if (nowClients >= limit && prevModbusClients < limit) {
            log::warn("modbus: %u of %u client slots in use -- further connections are refused "
                      "until one frees. Raise modbus.max_clients if this is normal here.",
                      static_cast<unsigned>(nowClients), static_cast<unsigned>(limit));
        }
        prevModbusClients = nowClients;
    }

    static uint32_t lastReport = 0;
    if (millis() - lastReport > 10000) {
        lastReport = millis();
        // Same per-task self-report as rs485Task; see the note there.
        g_diagnostics.recordLoopStackFree(
            static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr)));
        // The whole fleet, not the first device: with three of four inverters dead the line
        // must not report the healthy one. Summed by rest::totalsFor so the heartbeat and
        // /api/v1/status cannot disagree about what "answering" means. Through the logger, not
        // a raw print, so the heartbeat carries the same wall-clock stamp as everything else,
        // which is what makes an unattended capture legible.
        {
            const uint64_t                   now = nowMs();
            std::vector<rest::DeviceSummary> fleet;
            fleet.reserve(g_deviceIds.size());
            for (const auto& id : g_deviceIds) {
                if (StateHandle h = g_devices.state(id)) {
                    fleet.push_back(rest::summariseDevice(*h, id, now));
                }
            }
            const auto t = rest::totalsFor(fleet);
            log::info("state: wifi=%s devices=%u/%u answering power=%s heap=%lu",
                      provisioningStateName(g_wifi.state()), t.answering,
                      static_cast<unsigned>(g_devicesConfigured),
                      t.acCount != 0 ? String(t.acPowerW, 1).c_str() : "unknown",
                      static_cast<unsigned long>(ESP.getFreeHeap()));
            // One line each for the devices that are NOT answering, and none at all when the
            // fleet is healthy. A capture from a working bridge stays one line per heartbeat;
            // a sick one names the inverter instead of leaving it to be deduced from a count.
            // Bounded by kMaxDevices, so this can never be more than eight lines.
            for (const auto& f : fleet) {
                if (f.online && f.dataValid && !f.dataStale) {
                    continue;
                }
                if (f.everPolled) {
                    // Offline before stale: a device that drops is marked offline AND stale by
                    // markAllStale(), and the offline is the cause.
                    const char* why = !f.online          ? "offline"
                                      : f.dataStale      ? "stale"
                                                         : "no valid reading";
                    log::info("state:   %s not answering (%s, last reply %us ago)",
                              rest::displayName(f).c_str(), why,
                              static_cast<unsigned>(f.lastPollSecondsAgo));
                } else {
                    // Never a byte since boot: a bus or addressing fault, not an inverter that
                    // went quiet, and the two need different things done about them.
                    log::info("state:   %s has never answered", rest::displayName(f).c_str());
                }
            }
            // A device that never STARTED is not in the fleet at all (it has no driver, so no
            // id; see reconcileAnnouncedDevices), so without this the count would read "3/4"
            // with nothing named. Said at boot too, but a capture taken hours later has long
            // since lost that line out of the ring.
            for (const auto& p : g_deviceProblems) {
                log::info("state:   %s", p.c_str());
            }
        }
    }
    delay(100);
}
