// SPDX-License-Identifier: MIT
// REST payloads, configuration redaction/validation and Prometheus output.

#include <unity.h>

#include <cmath>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <string>

#include <ArduinoJson.h>

#include "config/configuration.h"
#include "config/configuration_store.h"
#include "diagnostics/breadcrumbs.h"
#include "diagnostics/coredump.h"
#include "diagnostics/fault_frame_log.h"
#include "diagnostics/logger.h"
#include "outputs/modbus_tcp/modbus_tcp_server.h"
#include "device/device_context.h"
#include "drivers/driver_registry.h"
#include "drivers/eversolar_legacy/eversolar_driver.h"
#include "drivers/mock/mock_driver.h"
#include "drivers/modbus_profile/modbus_profile_driver.h"
#include "outputs/prometheus/prometheus_metrics.h"
#include <map>
#include <optional>

#include "outputs/rest/auth_throttle.h"
#include "outputs/rest/capture_request.h"
#include "outputs/rest/cross_site.h"
#include "outputs/rest/rest_payloads.h"
#include "state/state_store.h"
#include "support/configured_device.h"
#include "support/eversolar_rig.h"
#include "support/fake_eversolar_device.h"
#include "support/mock_transport.h"
#include "support/modbus_frame.h"
#include "fixtures/eversolar_frames.h"

using namespace heliograph;
using test::clockFn;
using test::FakeEversolarDevice;
using test::g_now;
using test::makeBridge;
using test::MockTransport;
using test::Rig;
namespace fx = heliograph::fixtures;

void setUp() { g_now = 100000; }
void tearDown() {}

static JsonDocument parse(const std::string& json) {
    JsonDocument doc;
    TEST_ASSERT_EQUAL_MESSAGE(DeserializationError::Ok, deserializeJson(doc, json).code(),
                              "response is not valid JSON");
    return doc;
}

/// A configuration with every secret populated, so a leak has something to leak.
static Configuration configWithSecrets() {
    Configuration c;
    c.wifi.ssid                = "thuisnetwerk";
    c.wifi.password            = "SuperSecretWifiPassword123";
    c.mqtt.enabled             = true;
    c.mqtt.host                = "10.0.0.5";
    c.mqtt.username            = "solar";
    c.mqtt.password            = "SuperSecretMqttPassword456";
    c.security.adminPassword   = "SuperSecretAdminPassword789";
    // Deliberately not the factory "admin": a leak of the default would be invisible in a body
    // that legitimately contains the word "admin" in prose or in a driver id.
    c.security.adminUsername   = "beheerder";
    return c;
}

// --- the thing that must never go wrong -----------------------------------------------------

static void test_config_response_contains_no_secret_anywhere() {
    const auto  c = configWithSecrets();
    std::string json;
    TEST_ASSERT_TRUE(serializeConfig(c, json));

    // Not masked. Absent. Searching the raw body is the point: a structural check could miss
    // a password that leaked into some other field.
    TEST_ASSERT_TRUE(json.find("SuperSecretWifiPassword123") == std::string::npos);
    TEST_ASSERT_TRUE(json.find("SuperSecretMqttPassword456") == std::string::npos);
    TEST_ASSERT_TRUE(json.find("SuperSecretAdminPassword789") == std::string::npos);
    // The admin username is half of the login, and this endpoint needs no credentials at all.
    // mqtt.username, in the same serialiser, is omitted for the same reason.
    TEST_ASSERT_TRUE(json.find("beheerder") == std::string::npos);
    // And no masked placeholder either: a client could round-trip "***" back in as a literal.
    TEST_ASSERT_TRUE(json.find("***") == std::string::npos);
}

static void test_config_reports_whether_a_secret_is_set() {
    auto        c = configWithSecrets();
    std::string json;
    TEST_ASSERT_TRUE(serializeConfig(c, json));
    auto doc = parse(json);

    TEST_ASSERT_TRUE(doc["wifi"]["password_set"].as<bool>());
    TEST_ASSERT_TRUE(doc["mqtt"]["password_set"].as<bool>());
    TEST_ASSERT_TRUE(doc["security"]["password_set"].as<bool>());
    // The MQTT username is credential material: reported as a flag, never as the value.
    TEST_ASSERT_TRUE(doc["mqtt"]["username_set"].as<bool>());
    TEST_ASSERT_TRUE(doc["mqtt"]["username"].isNull());
    TEST_ASSERT_TRUE(json.find("solar") == std::string::npos);
    // No admin_username, and no *_set flag for it either: validate() refuses an empty one, so
    // the flag could only ever be true.
    TEST_ASSERT_TRUE(doc["security"]["admin_username"].isNull());
    TEST_ASSERT_TRUE(doc["security"]["username_set"].isNull());
    // Non-secret fields are readable, which is what makes the UI usable.
    TEST_ASSERT_EQUAL_STRING("thuisnetwerk", doc["wifi"]["ssid"]);
    TEST_ASSERT_EQUAL_STRING("10.0.0.5", doc["mqtt"]["host"]);

    c.wifi.password.clear();
    c.mqtt.password.clear();
    c.mqtt.username.clear();
    c.security.adminPassword.clear();
    TEST_ASSERT_TRUE(serializeConfig(c, json));
    doc = parse(json);
    TEST_ASSERT_FALSE(doc["wifi"]["password_set"].as<bool>());
    TEST_ASSERT_FALSE(doc["mqtt"]["password_set"].as<bool>());
    TEST_ASSERT_FALSE(doc["mqtt"]["username_set"].as<bool>());
    TEST_ASSERT_FALSE(doc["security"]["password_set"].as<bool>());
}

// --- serial override -------------------------------------------------------------------

// Discovery sweeps every profile a driver advertises and reports the one that answered. Saving
// the driver alone would make the next boot configure the driver's FIRST profile instead, and a
// device that had just been identified would go silent. The override carries the answer across
// the reboot.
static void test_a_serial_override_round_trips_through_a_patch() {
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_FALSE(c.serial.enabled);  // off unless something asks for it

    TEST_ASSERT_TRUE(applyConfigPatch(
        R"({"serial":{"override":true,"baud_rate":4800,"parity":"even","data_bits":8,)"
        R"("stop_bits":2}})", c, e));
    TEST_ASSERT_TRUE(c.serial.enabled);
    TEST_ASSERT_EQUAL_UINT32(4800, c.serial.profile.baudRate);
    TEST_ASSERT_EQUAL(SerialParity::Even, c.serial.profile.parity);
    TEST_ASSERT_EQUAL_UINT8(2, c.serial.profile.stopBits);

    std::string json;
    TEST_ASSERT_TRUE(serializeConfig(c, json));
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["serial"]["override"].as<bool>());
    TEST_ASSERT_EQUAL_UINT32(4800, doc["serial"]["baud_rate"].as<uint32_t>());
    TEST_ASSERT_EQUAL_STRING("even", doc["serial"]["parity"]);
}

// A typo must not quietly become "none": that configures a line the user did not ask for, and
// the symptom is a silent bus, which points the diagnosis straight at the cabling instead.
static void test_an_unknown_parity_is_refused_rather_than_defaulted() {
    Configuration c;
    c.serial.profile.parity = SerialParity::Odd;
    ConfigError e;
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"serial":{"parity":"evne"}})", c, e));
    TEST_ASSERT_EQUAL_STRING("serial.parity", e.field.c_str());
    TEST_ASSERT_EQUAL(SerialParity::Odd, c.serial.profile.parity);  // untouched
}

static void test_serial_bounds_are_checked_only_when_the_override_is_on() {
    Configuration c;
    ConfigError   e;
    // Off: nothing configures the line from these fields, so a stale value must not block a
    // save of something unrelated.
    c.serial.profile.baudRate = 300;
    TEST_ASSERT_TRUE(validate(c, e));

    c.serial.enabled = true;
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("serial.baud_rate", e.field.c_str());

    c.serial.profile.baudRate = 4800;
    c.serial.profile.dataBits = 9;
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("serial.data_bits", e.field.c_str());

    c.serial.profile.dataBits = 8;
    TEST_ASSERT_TRUE(validate(c, e));

    // 7-bit framing is refused rather than coerced. The transport maps a profile onto the
    // ESP32's SERIAL_* constants and only handles the 8-bit ones; anything else falls through
    // to SERIAL_8N1, losing the data bits AND the parity while configure() still reports
    // success.
    c.serial.profile.dataBits = 7;
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("serial.data_bits", e.field.c_str());
}

// An override is derived from one driver's profile sweep. Carried across to another driver it
// forces line settings never measured against it, and the symptom is a silent bus right after
// the restart the Driver card asked for -- with the cause in a different card.
static void test_switching_driver_drops_a_line_override_it_did_not_ask_for() {
    Configuration c;
    c.driver.id               = "eversolar_legacy";
    c.serial.enabled          = true;
    c.serial.profile.baudRate = 115200;
    ConfigError e;

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"id":"sunspec"}})", c, e));
    TEST_ASSERT_FALSE(c.serial.enabled);
    // The numbers stay put; only the flag drops, so turning it back on in Settings does not
    // mean retyping what discovery measured.
    TEST_ASSERT_EQUAL_UINT32(115200, c.serial.profile.baudRate);
}

// ...but not when the caller supplied `serial` in the same request, which is what the wizard
// does (driver and line together): what the caller just asked for must not be cleared.
static void test_a_patch_that_sets_both_keeps_the_line_it_asked_for() {
    Configuration c;
    c.driver.id = "eversolar_legacy";
    ConfigError e;

    TEST_ASSERT_TRUE(applyConfigPatch(
        R"({"driver":{"id":"modbus_profile"},"serial":{"override":true,"baud_rate":115200}})", c,
        e));
    TEST_ASSERT_TRUE(c.serial.enabled);
    TEST_ASSERT_EQUAL_UINT32(115200, c.serial.profile.baudRate);
}

// And an unchanged driver never triggers it: a save of something unrelated must not quietly
// undo a working line override.
static void test_an_unrelated_save_leaves_the_line_override_alone() {
    Configuration c;
    c.driver.id      = "modbus_profile";
    c.serial.enabled = true;
    ConfigError e;

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"bridge_name":"Zolder"})", c, e));
    TEST_ASSERT_TRUE(c.serial.enabled);
}

// The override is captured once, in setup(); later restores replay that boot-time line, never
// the saved config. Claiming the change is already in force would leave someone watching a bus
// still running at the old rate.
static void test_changing_the_serial_override_requires_a_reboot() {
    const Configuration base;
    auto                on = base;
    on.serial.enabled      = true;
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, on));

    auto faster = on;
    faster.serial.profile.baudRate = 19200;
    TEST_ASSERT_TRUE(configChangeRequiresReboot(on, faster));

    // While the override is off the stored numbers configure nothing, so editing them is not a
    // reason to make someone restart a working bridge.
    auto idle = base;
    idle.serial.profile.baudRate = 19200;
    TEST_ASSERT_FALSE(configChangeRequiresReboot(base, idle));
}

// --- several devices on one bus ----------------------------------------------------------

static void test_additional_devices_round_trip_through_a_patch() {
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_TRUE(c.additionalDevices.empty());  // invisible on a single-inverter install

    TEST_ASSERT_TRUE(applyConfigPatch(
        R"({"additional_devices":[{"driver_id":"modbus_profile","options":{"unit_id":"2"}},)"
        R"({"driver_id":"modbus_profile","options":{"unit_id":"3"}}]})", c, e));
    TEST_ASSERT_EQUAL_UINT32(2, c.additionalDevices.size());
    TEST_ASSERT_EQUAL_STRING("modbus_profile", c.additionalDevices[1].id.c_str());
    TEST_ASSERT_EQUAL_STRING("3", c.additionalDevices[1].options["unit_id"].c_str());

    std::string json;
    TEST_ASSERT_TRUE(serializeConfig(c, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(2, doc["additional_devices"].size());
    TEST_ASSERT_EQUAL_STRING("2", doc["additional_devices"][0]["options"]["unit_id"]);
}

// Whole-list replacement, not a merge: there is no stable key to merge on, and an index the
// caller believes is element 2 may not be after someone else's edit.
static void test_sending_the_list_replaces_it_and_omitting_it_does_not() {
    Configuration c;
    ConfigError   e;
    applyConfigPatch(R"({"additional_devices":[{"driver_id":"sunspec"}]})", c, e);
    TEST_ASSERT_EQUAL_UINT32(1, c.additionalDevices.size());

    applyConfigPatch(R"({"bridge_name":"Zolder"})", c, e);
    TEST_ASSERT_EQUAL_UINT32(1, c.additionalDevices.size());  // untouched

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"additional_devices":[]})", c, e));
    TEST_ASSERT_EQUAL_UINT32(0, c.additionalDevices.size());  // explicitly cleared
}

static void test_an_extra_device_must_name_a_driver() {
    Configuration c;
    ConfigError   e;
    // Empty is legal for `driver` -- it means "pick the highest-priority one". For an extra
    // device it is a poll slot that can never be filled, so the whole patch is refused and the
    // config is left untouched (applyConfigPatch validates the merged copy before adopting it).
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"additional_devices":[{"options":{"unit_id":"2"}}]})",
                                       c, e));
    TEST_ASSERT_EQUAL_STRING("additional_devices[0].driver_id", e.field.c_str());
    TEST_ASSERT_TRUE(c.additionalDevices.empty());
}

static void test_the_device_count_is_bounded() {
    Configuration c;
    ConfigError   e;
    for (size_t i = 0; i < kMaxDevices - 1; ++i) {
        c.additionalDevices.push_back(test::configuredDevice("modbus_profile"));
    }
    TEST_ASSERT_TRUE(validate(c, e));  // driver + kMaxDevices-1 == the cap

    c.additionalDevices.push_back(test::configuredDevice("modbus_profile"));
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("additional_devices", e.field.c_str());
}

// The drivers and their poll contexts are built once, in setup(). Adding an inverter changes
// nothing until the next boot, and saying otherwise would leave someone waiting for a device
// that is never going to appear.
static void test_adding_a_device_requires_a_reboot() {
    const Configuration base;
    auto                more = base;
    more.additionalDevices.push_back(test::configuredDevice("sunspec"));
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, more));

    auto retuned = more;
    retuned.additionalDevices[0].options["unit_id"] = "4";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(more, retuned));
}

// Three identical inverters on one bus differ only in their address, and no driver has a serial
// number at the moment setup() keys the state store. Without the address they would all resolve
// to the bare driver id, DeviceManager would hand them the SAME store, and they would overwrite
// each other into one set of Home Assistant entities.
static void test_devices_on_one_bus_get_distinct_ids_without_a_serial() {
    DeviceIdentity a;
    a.driverId    = "modbus_profile";
    a.instanceKey = "1";
    DeviceIdentity b = a;
    b.instanceKey    = "2";

    TEST_ASSERT_EQUAL_STRING("modbus_profile-1", a.deviceId().c_str());
    TEST_ASSERT_TRUE(a.deviceId() != b.deviceId());
}

// A real serial still wins: it identifies the physical unit however it happens to be addressed,
// so re-addressing an inverter must not make it look like a new device.
static void test_a_serial_number_outranks_the_address() {
    DeviceIdentity id;
    id.driverId     = "eversolar_legacy";
    id.instanceKey  = "10";
    id.serialNumber = "XH300060115506193600V610";
    TEST_ASSERT_EQUAL_STRING("eversolar_legacy-XH300060115506193600V610", id.deviceId().c_str());
}

// Defensive (no driver has its serial when the id is registered, see idSafe), and pinned because
// the day one does, its serial lands in MQTT topics, a Home Assistant node id and a REST path.
// '+' or '#' in a topic drops the broker connection, '/' splits topic and path, anything outside
// [A-Za-z0-9_-] makes Home Assistant ignore the device. Those become '_'; a serial already in
// the set (every one seen so far) is untouched, so nothing existing moves.
static void test_a_device_id_carries_only_topic_and_path_safe_characters() {
    DeviceIdentity id;
    id.driverId     = "sunspec";
    id.serialNumber = "AB/12+3#x y.z\x7f";  // ends in DEL, a control character
    TEST_ASSERT_EQUAL_STRING("sunspec-AB_12_3_x_y_z_", id.deviceId().c_str());
    TEST_ASSERT_EQUAL_STRING("AB/12+3#x y.z\x7f", id.serialNumber.c_str());  // verbatim

    id.serialNumber = "XH3000-60115506_V6";
    TEST_ASSERT_EQUAL_STRING("sunspec-XH3000-60115506_V6", id.deviceId().c_str());
}

// One device and no address option: unchanged from before multi-device existed, which is what
// keeps every existing install's REST path and MQTT topic exactly where it was.
static void test_a_lone_device_without_either_keeps_the_bare_driver_id() {
    DeviceIdentity id;
    id.driverId = "eversolar_legacy";
    TEST_ASSERT_EQUAL_STRING("eversolar_legacy", id.deviceId().c_str());
}

// add() is idempotent by contract -- re-adding a known id hands back the existing store. That is
// right for a caller re-registering the same device and exactly wrong for two CONFIGURED devices
// sharing an id, so the boot loop has to ask contains() first. This pins the contract the loop
// depends on: a null return is not the collision signal.
static void test_re_adding_an_id_returns_the_same_store_rather_than_failing() {
    DeviceManager devices;
    StateStore*   first = devices.add("modbus_profile-1");
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_EQUAL_PTR(first, devices.add("modbus_profile-1"));
    TEST_ASSERT_EQUAL_UINT32(1, devices.size());
    TEST_ASSERT_TRUE(devices.contains("modbus_profile-1"));
    TEST_ASSERT_FALSE(devices.contains("modbus_profile-2"));
}

static void test_the_device_manager_refuses_past_its_cap() {
    DeviceManager devices;
    for (size_t i = 0; i < kMaxDevices; ++i) {
        TEST_ASSERT_NOT_NULL(devices.add("d" + std::to_string(i)));
    }
    TEST_ASSERT_NULL(devices.add("one-too-many"));
    TEST_ASSERT_EQUAL_UINT32(kMaxDevices, devices.size());
}

// The worst case the vocabulary allows, as test_mqtt has for the state payload: every canonical
// id supported and valid, with values that serialise long, plus a full fleet on /status. A device
// past the bound makes the route answer 500 payload_too_large and the dashboard tab goes blank
// for it, so the ceiling is asserted with headroom, not "just fits".
static DeviceState everyChannelValid() {
    DeviceState state;
    state.inverterOnline        = true;
    state.dataValid             = true;
    state.identity.manufacturer = "Manufacturer Name Ltd";
    state.identity.model        = "SUN-20K-SG05LP3-EU-SM2";
    state.identity.serialNumber = "2512052525";
    state.identity.driverId     = "modbus_profile";
    for (const char* id : measurement_id::kAll) {
        state.measurements.declare(id, MeasurementType::Power, Unit::Watt, id);
        state.measurements.set(id, -12345.678901234567, 1'800'000'000'000ULL);
    }
    return state;
}

static void test_every_canonical_channel_at_once_fits_the_rest_bound() {
    const DeviceState state = everyChannelValid();
    std::string       json;
    TEST_ASSERT_TRUE_MESSAGE(rest::buildMeasurementsPayload(state, json),
                             "measurements payload refused");
    TEST_ASSERT_TRUE(json.size() < rest::kMaxMeasurementResponseBytes * 3 / 4);

    std::vector<rest::DeviceSummary> fleet(kMaxDevices);
    for (size_t i = 0; i < fleet.size(); ++i) {
        fleet[i].id    = "modbus_profile-" + std::to_string(200 + i);
        // The longest label validate() allows: 32 characters, two bytes each.
        fleet[i].label.clear();
        for (int k = 0; k < 32; ++k) {
            fleet[i].label += "\xC3\xA9";  // é
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(rest::buildStatusPayload(state, "modbus_profile-200", makeBridge(),
                                                      Diagnostics{}.snapshot(), nullptr,
                                                      2'000'000'000'000ULL, fleet, json),
                             "status payload refused");
    TEST_ASSERT_TRUE(json.size() < rest::kMaxMeasurementResponseBytes * 3 / 4);
}

/// ip_mode says how the address was ASKED FOR; ip_address says what the interface ended up
/// with. Both, because on a bridge whose static address was refused they disagree -- and that
/// disagreement is the only visible sign of it. Reporting only the configuration would state an
/// intention as if it were a fact.
static void test_the_status_payload_reports_the_address_and_how_it_was_obtained() {
    Rig         r;
    const auto  state = r.poll();
    std::string json;

    auto bridge      = makeBridge();
    bridge.ipAddress = "192.168.1.50";
    bridge.staticIp  = true;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", bridge,
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_STRING("static", doc["bridge"]["ip_mode"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("192.168.1.50", doc["bridge"]["ip_address"].as<const char*>());

    bridge.staticIp = false;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", bridge,
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    TEST_ASSERT_EQUAL_STRING("dhcp", parse(json)["bridge"]["ip_mode"].as<const char*>());

    // No address yet -- the portal is up, nothing has been assigned. Omitted rather than "",
    // which would read like an answer.
    bridge.ipAddress.clear();
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", bridge,
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    TEST_ASSERT_TRUE(parse(json)["bridge"]["ip_address"].isNull());
}

// The settings page stops offering "Add a device" at this number, so it is a contract between
// the firmware and the page: without the field the UI falls back to a hardcoded cap.
static void test_the_status_payload_publishes_the_device_cap() {
    Rig         r;
    const auto  state = r.poll();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", makeBridge(),
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    TEST_ASSERT_EQUAL_UINT32(kMaxDevices, parse(json)["bridge"]["max_devices"].as<uint32_t>());
}

// --- the fleet summary the Dashboard and the header indicator are built from ---------------
//
// The always-visible parts of the UI (header dot, dashboard tiles) must describe the whole
// fleet, not device 1: on a bus of three, one dead inverter must not leave a green indicator
// and a healthy-looking dashboard.

/// A device whose readings are whatever the test says, so a fleet can be assembled without
/// three simulated inverters. Only the channels the summary reads are declared.
///
/// `stale` goes through markAllStale(), which is what the firmware actually does: it leaves
/// every measurement VALID and only sets the stale flag. Setting `dataStale` alone would build
/// a combination the state machine cannot reach: fresh measurements under a stale device.
static DeviceState fakeDevice(bool online, bool valid, bool stale, double watts,
                              double today, uint64_t lastPollMs) {
    DeviceState s;
    s.inverterOnline       = online;
    s.dataValid            = valid;
    s.dataStale            = stale;
    s.lastSuccessfulPollMs = lastPollMs;
    s.measurements.declare(measurement_id::kAcPowerTotal, MeasurementType::Power, Unit::Watt,
                           "AC Power");
    s.measurements.declare(measurement_id::kEnergyToday, MeasurementType::Energy,
                           Unit::KilowattHour, "Energy Today");
    // Every other channel the summary reads, so the size test below weighs the EXPENSIVE case.
    // With these absent they serialise as null -- four characters where a full-precision double
    // is twenty -- and "a full bus still fits" would be measuring the cheapest bus there is.
    s.measurements.declare(measurement_id::kAcL1Voltage, MeasurementType::Voltage, Unit::Volt,
                           "AC Voltage");
    s.measurements.declare(measurement_id::kTemperature, MeasurementType::Temperature,
                           Unit::Celsius, "Temperature");
    s.measurements.declare(measurement_id::kBatterySoc, MeasurementType::Ratio,
                           Unit::Percent, "Battery SOC");
    s.measurements.declare(measurement_id::kBatteryPower, MeasurementType::Power, Unit::Watt,
                           "Battery Power");
    if (valid) {
        s.measurements.set(measurement_id::kAcPowerTotal, watts, lastPollMs);
        s.measurements.set(measurement_id::kEnergyToday, today, lastPollMs);
        s.measurements.set(measurement_id::kAcL1Voltage, 242.13456789, lastPollMs);
        s.measurements.set(measurement_id::kTemperature, 48.256789, lastPollMs);
        s.measurements.set(measurement_id::kBatterySoc, 64.5, lastPollMs);
        s.measurements.set(measurement_id::kBatteryPower, -1523.456789, lastPollMs);
    }
    if (stale) {
        s.measurements.markAllStale();
    }
    return s;
}

static JsonDocument statusOf(const std::vector<rest::DeviceSummary>& fleet) {
    Rig         r;
    const auto  state = r.poll();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", makeBridge(),
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, fleet, json));
    return parse(json);
}

// totalsFor is the ONE definition of "answering": the status payload and the log heartbeat
// both call it, so the dashboard and the logs cannot disagree. Tested directly rather than only
// through the payload: the heartbeat has no JSON to assert on.
static void test_only_a_device_that_is_online_valid_and_fresh_is_answering() {
    const auto ok = rest::summariseDevice(fakeDevice(true, true, false, 100.0, 1.0, g_now - 1000),
                                          "a", g_now);
    // Offline AND stale: that is how the firmware leaves a device that stopped answering.
    // (false, true, false) is a combination the state machine cannot produce, see fakeDevice.
    const auto offline  = rest::summariseDevice(fakeDevice(false, true, true, 100.0, 1.0, g_now - 1000),
                                                "b", g_now);
    const auto invalid  = rest::summariseDevice(fakeDevice(true, false, false, 100.0, 1.0, g_now - 1000),
                                                "c", g_now);
    const auto stale    = rest::summariseDevice(fakeDevice(true, true, true, 100.0, 1.0, g_now - 1000),
                                                "d", g_now);

    const auto t = rest::totalsFor({ok, offline, invalid, stale});
    TEST_ASSERT_EQUAL_UINT32(4, t.polled);
    TEST_ASSERT_EQUAL_UINT32(1, t.answering);
    // Only the answering device contributes a reading. A stale one still holds valid==true, so
    // without the freshness rule a dead inverter's last daylight value keeps being summed.
    TEST_ASSERT_EQUAL_UINT32(1, t.acCount);
    TEST_ASSERT_EQUAL_DOUBLE(100.0, t.acPowerW);
}

// A fleet with nothing in it has no readings, not zero readings: the count is what tells the
// heartbeat to print "unknown" rather than "0.0 W" on a bridge whose inverters are all dark.
static void test_an_empty_fleet_reports_no_readings_rather_than_zero() {
    const auto t = rest::totalsFor({});
    TEST_ASSERT_EQUAL_UINT32(0, t.polled);
    TEST_ASSERT_EQUAL_UINT32(0, t.answering);
    TEST_ASSERT_EQUAL_UINT32(0, t.acCount);
}

static void test_the_status_payload_totals_every_polled_device() {
    const auto a = rest::summariseDevice(fakeDevice(true, true, false, 1200.0, 5.0, g_now - 2000),
                                         "modbus_profile-1", g_now);
    const auto b = rest::summariseDevice(fakeDevice(true, true, false, 800.0, 3.5, g_now - 1000),
                                         "modbus_profile-2", g_now);
    const auto doc = statusOf({a, b});

    TEST_ASSERT_EQUAL_UINT32(2, doc["devices"].size());
    TEST_ASSERT_EQUAL_STRING("modbus_profile-2", doc["devices"][1]["id"]);
    TEST_ASSERT_EQUAL_DOUBLE(2000.0, doc["totals"]["ac_power_w"].as<double>());
    TEST_ASSERT_EQUAL_DOUBLE(8.5, doc["totals"]["energy_today_kwh"].as<double>());
    TEST_ASSERT_EQUAL_UINT32(2, doc["totals"]["devices_answering"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(2, doc["totals"]["devices_polled"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(2, doc["totals"]["ac_power_devices"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(2, doc["devices"][0]["last_successful_poll_seconds_ago"].as<uint32_t>());
}

// The reason the count travels with every total: a sum over two of three inverters is
// indistinguishable from a sum over three that had a bad afternoon.
static void test_a_device_that_reports_nothing_does_not_count_towards_a_total() {
    const auto live = rest::summariseDevice(
        fakeDevice(true, true, false, 1200.0, 5.0, g_now - 2000), "modbus_profile-1", g_now);
    // Started, never returned a byte: every channel declared, none valid.
    const auto dead = rest::summariseDevice(fakeDevice(false, false, false, 0.0, 0.0, 0),
                                            "modbus_profile-2", g_now);
    const auto doc = statusOf({live, dead});

    // 1200, not 1200 + a fabricated 0.
    TEST_ASSERT_EQUAL_DOUBLE(1200.0, doc["totals"]["ac_power_w"].as<double>());
    TEST_ASSERT_EQUAL_UINT32(1, doc["totals"]["ac_power_devices"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(2, doc["totals"]["devices_polled"].as<uint32_t>());
    // The header dot keys off this: one of two answering must never read as healthy.
    TEST_ASSERT_EQUAL_UINT32(1, doc["totals"]["devices_answering"].as<uint32_t>());
    TEST_ASSERT_TRUE(doc["devices"][1]["ac_power_w"].isNull());
    TEST_ASSERT_TRUE(doc["devices"][1]["last_successful_poll_seconds_ago"].isNull());
    // Never read, so there is no last reading either -- not a 0 W one that would read as asleep.
    TEST_ASSERT_TRUE(doc["devices"][1]["last_ac_power_w"].isNull());
    TEST_ASSERT_EQUAL_DOUBLE(1200.0, doc["devices"][0]["last_ac_power_w"].as<double>());
    // Present AS null: a missing key also reads as null, and would pass on a payload without it.
    TEST_ASSERT_TRUE(doc["devices"][1].as<JsonObjectConst>().containsKey("last_energy_today_kwh"));
    TEST_ASSERT_TRUE(doc["devices"][1]["last_energy_today_kwh"].isNull());
    TEST_ASSERT_TRUE(doc["devices"][1].as<JsonObjectConst>().containsKey("last_energy_total_kwh"));
    TEST_ASSERT_TRUE(doc["devices"][1]["last_energy_total_kwh"].isNull());
}

// A stale reading leaves the total, and the row says when the device last answered instead.
//
// This is the state every inverter is in all night: markAllStale() keeps `valid` true, so a
// summary that only checked validity would keep summing yesterday's watts at 03:00.
static void test_a_stale_reading_leaves_the_total_and_the_device_is_not_answering() {
    const auto stale = rest::summariseDevice(
        fakeDevice(true, true, true, 900.0, 4.0, g_now - 60000), "modbus_profile-1", g_now);
    const auto doc = statusOf({stale});

    TEST_ASSERT_TRUE(doc["totals"]["ac_power_w"].isNull());
    TEST_ASSERT_TRUE(doc["totals"]["energy_today_kwh"].isNull());
    // Zero of one reporting, which is what turns the tile's sub-label red.
    TEST_ASSERT_EQUAL_UINT32(0, doc["totals"]["ac_power_devices"].as<uint32_t>());
    TEST_ASSERT_TRUE(doc["devices"][0]["ac_power_w"].isNull());
    TEST_ASSERT_EQUAL_UINT32(0, doc["totals"]["devices_answering"].as<uint32_t>());
    TEST_ASSERT_TRUE(doc["devices"][0]["data_stale"].as<bool>());
    TEST_ASSERT_EQUAL_UINT32(60, doc["devices"][0]["last_successful_poll_seconds_ago"].as<uint32_t>());
    // The counter stays on the row as last known, and stays out of the total.
    TEST_ASSERT_TRUE(doc["devices"][0]["energy_today_kwh"].isNull());
    TEST_ASSERT_EQUAL_DOUBLE(4.0, doc["devices"][0]["last_energy_today_kwh"].as<double>());
}

// The same thing again, but reached the way the firmware reaches it: a real poll followed by
// enough failures to take the device offline, so no fixture can misstate the state machine.
static void test_the_night_state_reports_no_production() {
    Rig             r;
    const auto      polled = r.poll();
    const StalenessPolicy policy;
    DeviceState     s = polled;
    TEST_ASSERT_TRUE(s.measurements.isValid(measurement_id::kAcPowerTotal));

    for (uint32_t i = 0; i <= policy.failuresBeforeOffline; ++i) {
        s.recordPollFailure(g_now + (i + 1) * 10000, policy);
    }
    TEST_ASSERT_FALSE(s.inverterOnline);
    // The trap in one assertion: still valid, and stale.
    const Measurement* m = s.measurements.find(measurement_id::kAcPowerTotal);
    TEST_ASSERT_TRUE(m != nullptr && m->valid && m->stale);

    const auto doc = statusOf({rest::summariseDevice(s, "modbus_profile-1", g_now + 120000)});
    TEST_ASSERT_TRUE(doc["totals"]["ac_power_w"].isNull());
    TEST_ASSERT_EQUAL_UINT32(0, doc["totals"]["ac_power_devices"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(0, doc["totals"]["devices_answering"].as<uint32_t>());
    // The live value is gone, the last one is not: it is how the web UI tells an inverter
    // asleep since dusk from one that died at full output.
    TEST_ASSERT_TRUE(doc["devices"][0]["ac_power_w"].isNull());
    TEST_ASSERT_EQUAL_DOUBLE(m->value, doc["devices"][0]["last_ac_power_w"].as<double>());
    const Measurement* total = s.measurements.find(measurement_id::kEnergyTotal);
    TEST_ASSERT_TRUE(total != nullptr && total->valid);
    TEST_ASSERT_TRUE(doc["totals"]["energy_total_kwh"].isNull());
    // Within 10 Wh: the payload carries 18452.7 kWh as 18452.7012, single precision.
    TEST_ASSERT_DOUBLE_WITHIN(0.01, total->value, doc["devices"][0]["last_energy_total_kwh"].as<double>());
}

// A bridge with nothing polling still answers /status -- it is the only payload that says how
// many devices were configured and why each is missing. A total over no devices is unknown.
static void test_totals_over_no_devices_are_null_not_zero() {
    const auto doc = statusOf({});
    TEST_ASSERT_EQUAL_UINT32(0, doc["devices"].size());
    TEST_ASSERT_TRUE(doc["totals"]["ac_power_w"].isNull());
    TEST_ASSERT_TRUE(doc["totals"]["energy_today_kwh"].isNull());
    TEST_ASSERT_TRUE(doc["totals"]["energy_total_kwh"].isNull());
    TEST_ASSERT_EQUAL_UINT32(0, doc["totals"]["devices_polled"].as<uint32_t>());
}

// The bound is 8 KB and a full bus is eight devices. The fleet rows add weight to the payload
// the page polls for its live view; if they push it over, the whole UI goes dark.
static void test_a_full_bus_of_summaries_still_fits() {
    std::vector<rest::DeviceSummary> fleet;
    for (size_t i = 0; i < kMaxDevices; ++i) {
        fleet.push_back(rest::summariseDevice(
            fakeDevice(true, true, false, 1234.5, 6.78, g_now - 1000),
            "modbus_profile-" + std::to_string(i + 1), g_now));
    }
    Rig         r;
    const auto  state = r.poll();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "modbus_profile-1", makeBridge(),
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, fleet, json));
    // LESS_THAN, not TRUE(<): on failure Unity prints both numbers, so the report says how
    // far over the cap a new field pushed it instead of only that it did.
    TEST_ASSERT_LESS_THAN_UINT32(rest::kMaxResponseBytes, json.size());
    TEST_ASSERT_EQUAL_UINT32(kMaxDevices, parse(json)["devices"].size());

    // The bound must actually bite: the assertion above only says this payload is small enough,
    // not that anything would stop a larger one (the check is `needed > maxBytes` in
    // json_limits.h). Refusing at one byte under the measured size is self-calibrating: it
    // cannot go vacuous when the payload grows.
    std::string refused = "untouched";
    TEST_ASSERT_FALSE(rest::buildStatusPayload(state, "modbus_profile-1", makeBridge(),
                                               r.diagnostics.snapshot(), &eversolar::descriptor(),
                                               g_now, fleet, refused, json.size() - 1));
    TEST_ASSERT_EQUAL_STRING("untouched", refused.c_str());
}

// A configured device that is not polling is the failure every mistake on the settings page
// ends in, and until this it existed only as one warn line in a ring buffer: the device list
// showed the ones that worked and the dashboard showed one.
static void test_the_status_payload_reports_devices_that_did_not_start() {
    Rig        r;
    const auto state  = r.poll();
    BridgeInfo bridge = makeBridge();
    bridge.devicesConfigured = 3;
    bridge.devicesStarted    = 2;
    bridge.deviceProblems    = {"device 3 ('modbus_profile') resolves to modbus_profile-2, "
                                "which another configured device already uses"};

    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", bridge,
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(3, doc["bridge"]["devices_configured"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(2, doc["bridge"]["devices_started"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(1, doc["bridge"]["device_problems"].size());
    // The string has to name the configuration ROW, not just the driver: three inverters on
    // one bus share a driver id, so "'modbus_profile' could not be started" identifies none
    // of them. This asserts the shape the boot loop produces.
    TEST_ASSERT_TRUE(std::string(doc["bridge"]["device_problems"][0]).find("device 3") !=
                     std::string::npos);
}

// Emitted empty rather than omitted: "no problems" and "this firmware cannot report problems"
// must not look identical to a client.
static void test_the_problem_list_is_always_present() {
    Rig         r;
    const auto  state = r.poll();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", makeBridge(),
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    auto doc = parse(json);
    TEST_ASSERT_FALSE(doc["bridge"]["device_problems"].isNull());
    TEST_ASSERT_EQUAL_UINT32(0, doc["bridge"]["device_problems"].size());
}

// Every device carries when it last answered, not only the first. Without it "started" and
// "answering" look the same for devices 2..N, and an inverter with A and B swapped starts
// perfectly and never returns a byte.
static void test_a_device_payload_says_when_it_last_answered() {
    Rig        r;
    const auto state = r.poll();

    std::string json;
    TEST_ASSERT_TRUE(rest::buildDevicePayload(state, "modbus_profile-2",
                                              &eversolar::descriptor(), 1, g_now + 45000, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(45, doc["last_successful_poll_seconds_ago"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(0, doc["consecutive_poll_failures"].as<uint32_t>());

    // Never answered is its own state, not "0 seconds ago" -- that is a bus fault, and it must
    // not read as a device that replied a moment ago.
    DeviceState fresh;
    TEST_ASSERT_TRUE(rest::buildDevicePayload(fresh, "modbus_profile-3", nullptr, -1, g_now, json));
    TEST_ASSERT_TRUE(parse(json)["last_successful_poll_seconds_ago"].isNull());
}

static const DriverDescriptor& boundedUnitIdDescriptor() {
    static const DriverDescriptor d = [] {
        DriverDescriptor x;
        x.id      = "modbus_profile";
        x.options = {DriverOption{"unit_id", "Modbus unit id", "", "1", {}, 1, 247}};
        return x;
    }();
    return d;
}

// A stored value that its option's bounds now refuse would lock the owner out: the REST gate
// validates the MERGED map, so every later PATCH would fail, including one touching nothing
// driver-related. Healed on the same terms as orphaned and no-longer-allowed values: only a
// value this request did NOT assert.
static void test_a_stored_out_of_range_option_is_healed_not_fatal() {
    Configuration c;
    c.driver.id                  = "modbus_profile";
    c.driver.options["unit_id"]  = "300";  // above the declared bound of 247
    ConfigError e;

    // A locally declared descriptor rather than a real driver's: the behaviour under test is the
    // config layer's, not any one driver's option list.
    const auto lookup = [](const std::string& id) -> const DriverDescriptor* {
        return id == "modbus_profile" ? &boundedUnitIdDescriptor() : nullptr;
    };
    // A patch that touches nothing driver-related must still go through.
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"logging":{"level":"debug"}})", c, e, lookup));
    TEST_ASSERT_EQUAL_STRING("1", c.driver.options["unit_id"].c_str());  // back to the default
}

// ...but a bad value the caller just supplied is reported, not silently rewritten. Swallowing
// it would tell someone their typo had been accepted.
static void test_an_asserted_out_of_range_option_is_left_for_the_caller() {
    Configuration c;
    c.driver.id = "modbus_profile";
    ConfigError e;
    const auto  lookup = [](const std::string& id) -> const DriverDescriptor* {
        return id == "modbus_profile" ? &boundedUnitIdDescriptor() : nullptr;
    };
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"options":{"unit_id":"300"}}})", c, e, lookup));
    TEST_ASSERT_EQUAL_STRING("300", c.driver.options["unit_id"].c_str());
    DriverOptionError optionError;
    TEST_ASSERT_FALSE(validateDriverOptions(boundedUnitIdDescriptor(), c.driver.options,
                                           optionError));
}

// The extra devices heal too: one stored value their driver no longer accepts must not make the
// whole configuration unsaveable with nothing naming the row.
static void test_a_stored_out_of_range_extra_device_option_is_healed() {
    Configuration c;
    c.driver.id = "modbus_profile";
    c.additionalDevices.push_back(test::configuredDevice("modbus_profile", {{"unit_id", "300"}}));
    ConfigError e;
    const auto  lookup = [](const std::string& id) -> const DriverDescriptor* {
        return id == "modbus_profile" ? &boundedUnitIdDescriptor() : nullptr;
    };
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"logging":{"level":"debug"}})", c, e, lookup));
    TEST_ASSERT_EQUAL_STRING("1", c.additionalDevices[0].options["unit_id"].c_str());
}

static void test_reboot_required_flag_is_patch_only() {
    auto        c = configWithSecrets();
    std::string json;
    // GET path: no flag emitted.
    TEST_ASSERT_TRUE(serializeConfig(c, json));
    TEST_ASSERT_TRUE(parse(json)["reboot_required"].isNull());
    // PATCH path: the caller's computed value is echoed verbatim.
    bool needed = true;
    TEST_ASSERT_TRUE(serializeConfig(c, json, 4096, &needed));
    TEST_ASSERT_TRUE(parse(json)["reboot_required"].as<bool>());
    needed = false;
    TEST_ASSERT_TRUE(serializeConfig(c, json, 4096, &needed));
    TEST_ASSERT_FALSE(parse(json)["reboot_required"].as<bool>());
}

static void test_reboot_required_only_for_boot_time_settings() {
    const Configuration base;

    // No change -> no reboot.
    TEST_ASSERT_FALSE(configChangeRequiresReboot(base, base));

    // Each boot-time domain forces a reboot.
    auto wifi = base;   wifi.wifi.ssid = "other";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, wifi));
    auto mqttHost = base; mqttHost.mqtt.host = "10.0.0.9";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, mqttHost));
    auto mqttUser = base; mqttUser.mqtt.username = "u";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, mqttUser));
    auto qos = base;    qos.mqtt.qos = 1;  // editable only via the API, still boot-only
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, qos));
    auto diag = base;   diag.modbus.diagnosticsUnitId = 200;
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, diag));
    auto poll = base;   poll.polling.intervalSeconds = 30;
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, poll));
    auto drv = base;    drv.driver.options["layout"] = "dual";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, drv));
    auto ntp = base;    ntp.ntp.timezone = "UTC0";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(base, ntp));

    // Live-applied settings never demand one.
    auto name = base;   name.bridgeName = "Zonnebrug";
    TEST_ASSERT_FALSE(configChangeRequiresReboot(base, name));
    auto sec = base;    sec.security.readOnlyMode = !base.security.readOnlyMode;
    TEST_ASSERT_FALSE(configChangeRequiresReboot(base, sec));
    auto log = base;    log.logLevel = LogLevel::Debug;
    TEST_ASSERT_FALSE(configChangeRequiresReboot(base, log));
    auto rel = base;    rel.relays.enabled = !base.relays.enabled;
    TEST_ASSERT_FALSE(configChangeRequiresReboot(base, rel));
    // timezone_name is display metadata with no runtime effect.
    auto tzn = base;    tzn.ntp.timezoneName = "Europe/Berlin";
    TEST_ASSERT_FALSE(configChangeRequiresReboot(base, tzn));
}

// --- config patching -------------------------------------------------------------------------

static void test_patch_leaves_absent_fields_alone() {
    auto        c = configWithSecrets();
    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"polling":{"interval_seconds":30}})", c, e));

    TEST_ASSERT_EQUAL_UINT32(30, c.polling.intervalSeconds);
    TEST_ASSERT_EQUAL_STRING("SuperSecretWifiPassword123", c.wifi.password.c_str());
    TEST_ASSERT_EQUAL_STRING("10.0.0.5", c.mqtt.host.c_str());
}

static void test_patch_sets_a_password() {
    auto        c = configWithSecrets();
    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"mqtt":{"password":"nieuw"}})", c, e));
    TEST_ASSERT_EQUAL_STRING("nieuw", c.mqtt.password.c_str());
}

static void test_explicit_null_clears_a_password() {
    auto        c = configWithSecrets();
    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"mqtt":{"password":null}})", c, e));
    TEST_ASSERT_TRUE(c.mqtt.password.empty());
}

// The settings page renders its Read-only checkbox from this field and diffs the saved value
// against it, so both halves are a contract, not an implementation detail. If GET stopped
// emitting it the box would render from an absent value; if PATCH stopped accepting it the
// switch would be unreachable from the UI.
static void test_read_only_mode_survives_a_get_patch_round_trip() {
    auto        c = configWithSecrets();
    std::string json;
    TEST_ASSERT_TRUE(serializeConfig(c, json));
    TEST_ASSERT_TRUE(parse(json)["security"]["read_only_mode"].as<bool>());

    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"security":{"read_only_mode":false}})", c, e));
    TEST_ASSERT_FALSE(c.security.readOnlyMode);
    TEST_ASSERT_TRUE(serializeConfig(c, json));
    TEST_ASSERT_FALSE(parse(json)["security"]["read_only_mode"].as<bool>());

    // And back on: the kill switch must be re-armable over the same path it was opened.
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"security":{"read_only_mode":true}})", c, e));
    TEST_ASSERT_TRUE(c.security.readOnlyMode);
}

static void test_read_only_mode_is_untouched_by_an_unrelated_patch() {
    // The UI omits unchanged fields; a patch that never mentions the gate must leave it alone.
    auto c = configWithSecrets();
    c.security.readOnlyMode = false;
    ConfigError e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"logging":{"level":"debug"}})", c, e));
    TEST_ASSERT_FALSE(c.security.readOnlyMode);

    c.security.readOnlyMode = true;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"security":{"admin_username":"tim"}})", c, e));
    TEST_ASSERT_TRUE(c.security.readOnlyMode);
}

static void test_a_rejected_patch_changes_nothing() {
    // The merge-then-validate rule: a bad field must not leave earlier fields applied.
    auto        c = configWithSecrets();
    ConfigError e;
    const auto  before = c.polling.intervalSeconds;
    TEST_ASSERT_FALSE(applyConfigPatch(
        R"({"polling":{"interval_seconds":30},"modbus":{"unit_id":0}})", c, e));

    TEST_ASSERT_EQUAL_UINT32(before, c.polling.intervalSeconds);  // not 30
    TEST_ASSERT_EQUAL_STRING("modbus.unit_id", e.field.c_str());
}

static void test_invalid_json_is_refused() {
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_FALSE(applyConfigPatch("{not json", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch("[1,2,3]", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"polling":{"interval_seconds":"tien"}})", c, e));
}

static void test_out_of_range_values_are_refused() {
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"polling":{"interval_seconds":0}})", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"polling":{"interval_seconds":99999}})", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"mqtt":{"qos":3}})", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"modbus":{"unit_id":248}})", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"logging":{"level":"chatty"}})", c, e));
}

static void test_modbus_write_cannot_be_enabled() {
    // The Modbus TCP server never forwards a write; allowing the flag would advertise a
    // capability that does not exist. Inverter control has its own gate.
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"modbus":{"write_enabled":true}})", c, e));
    TEST_ASSERT_EQUAL_STRING("modbus.write_enabled", e.field.c_str());
}

// --- Device labels -------------------------------------------------------------------

// The whole feature rests on this: a label is additional, never a rename. `id` keys
// /api/v1/devices/<id>, the state store, the MQTT topic tree and the Modbus unit mapping, and
// rest_payloads.h already carries a note about a payload that reported a different id there and
// sent clients to a path that 404s.
static void test_a_label_is_reported_beside_the_id_never_instead_of_it() {
    DeviceState state;
    state.identity.driverId = "mock_inverter";
    state.label             = "Schuur";

    std::string out;
    TEST_ASSERT_TRUE(rest::buildDevicePayload(state, "mock_inverter-1", nullptr, -1, 1000, out, 4096));
    auto doc = parse(out);
    TEST_ASSERT_EQUAL_STRING("mock_inverter-1", doc["id"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("Schuur", doc["label"].as<const char*>());
}

// An unlabelled device emits no label key at all, so a client that never heard of labels does
// not see an empty string where it expects a missing key.
static void test_no_label_means_no_key_at_all() {
    DeviceState state;
    state.identity.driverId = "mock_inverter";

    std::string out;
    TEST_ASSERT_TRUE(rest::buildDevicePayload(state, "mock_inverter-1", nullptr, -1, 1000, out, 4096));
    auto doc = parse(out);
    TEST_ASSERT_TRUE(doc["label"].isNull());
}

static void test_the_fleet_entry_carries_the_label() {
    DeviceState state;
    state.label = "Balkon";
    const auto summary = rest::summariseDevice(state, "mock_inverter-2", 1000);
    TEST_ASSERT_EQUAL_STRING("Balkon", summary.label.c_str());
    // displayName is what every human-facing line uses. Label when set, id otherwise.
    TEST_ASSERT_EQUAL_STRING("Balkon", rest::displayName(summary).c_str());

    DeviceState plain;
    TEST_ASSERT_EQUAL_STRING("mock_inverter-3",
                             rest::displayName(rest::summariseDevice(plain, "mock_inverter-3", 1000)).c_str());
}

// A label is free text on purpose -- "Schuur", "Balkon achter" -- but it is announced to Home
// Assistant as a device name and written into log lines, and a newline there splits one log
// line into two with the second one unattributed.
static void test_a_label_may_not_carry_control_characters() {
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_FALSE(applyConfigPatch("{\"driver\":{\"label\":\"Schuur\\nBalkon\"}}", c, e));
    TEST_ASSERT_EQUAL_STRING("driver.label", e.field.c_str());
    // Accented and non-ASCII names are fine: they are multi-byte UTF-8, not control bytes.
    TEST_ASSERT_TRUE(applyConfigPatch("{\"driver\":{\"label\":\"Schuur achter\"}}", c, e));
    TEST_ASSERT_EQUAL_STRING("Schuur achter", c.driver.label.c_str());
}

// The limit is in characters, which is what the error message promises and what the person
// typing sees. Counting bytes (right for an SSID, which is ASCII by specification) would refuse
// a 20-character name once accents pushed it past 32 bytes.
static void test_the_label_limit_counts_characters_not_bytes() {
    Configuration c;
    ConfigError   e;
    // 24 characters, 48 bytes: every one of these is two bytes in UTF-8.
    const std::string accented(24, 'x');
    std::string       twoByteEach;
    for (int i = 0; i < 24; ++i) {
        twoByteEach += "\xC3\xA9";  // e-acute
    }
    TEST_ASSERT_EQUAL_size_t(48, twoByteEach.size());
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"label":")" + twoByteEach + R"("}})", c, e));

    // And the limit still bites at 33 characters.
    std::string tooMany;
    for (int i = 0; i < 33; ++i) {
        tooMany += "\xC3\xA9";
    }
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"driver":{"label":")" + tooMany + R"("}})", c, e));
    TEST_ASSERT_EQUAL_STRING("driver.label", e.field.c_str());
}

static void test_renaming_a_device_needs_a_restart() {
    // The label is applied when the device is created in setup() and announced to Home Assistant
    // at connect. A page that said "applied immediately" would show the old name until reboot.
    Configuration a;
    Configuration b = a;
    b.driver.label  = "Schuur";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(a, b));

    Configuration c = a;
    c.additionalDevices.push_back(test::configuredDevice("mock_inverter", {}, "Balkon"));
    Configuration d = c;
    d.additionalDevices[0].label = "Garage";
    TEST_ASSERT_TRUE(configChangeRequiresReboot(c, d));
}

static void test_diagnostics_unit_id_must_differ_from_the_inverter() {
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"modbus":{"diagnostics_unit_id":1}})", c, e));
}

static void test_max_clients_is_bounded_at_both_ends() {
    Configuration c;
    ConfigError   e;
    // 0 would leave a server listening that answers nobody, which is not what "off" looks like.
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"modbus":{"max_clients":0}})", c, e));
    TEST_ASSERT_EQUAL_STRING("modbus.max_clients", e.field.c_str());
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"modbus":{"max_clients":9}})", c, e));
    TEST_ASSERT_EQUAL_STRING("modbus.max_clients", e.field.c_str());
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"modbus":{"max_clients":8}})", c, e));
    TEST_ASSERT_EQUAL_UINT8(8, c.modbus.maxClients);
}

// 0 is a value here, not an omission: eModbus skips the idle check entirely at 0, so it means
// "never drop an idle client". A bounds check written as a plain range would refuse it.
static void test_idle_timeout_of_zero_means_never_and_is_allowed() {
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"modbus":{"idle_timeout_seconds":0}})", c, e));
    TEST_ASSERT_EQUAL_UINT32(0, c.modbus.idleTimeoutSeconds);
    // Non-zero still has to be sane: below 5 s a client is dropped between its own polls.
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"modbus":{"idle_timeout_seconds":4}})", c, e));
    TEST_ASSERT_EQUAL_STRING("modbus.idle_timeout_seconds", e.field.c_str());
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"modbus":{"idle_timeout_seconds":3601}})", c, e));
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"modbus":{"idle_timeout_seconds":3600}})", c, e));
    TEST_ASSERT_EQUAL_UINT32(3600, c.modbus.idleTimeoutSeconds);
}

// Both need a reboot: they are read once by begin() and handed to eModbus's start(), and there
// is no path that reapplies either to a running server. Claiming otherwise would leave the page
// saying a new limit is in force while the old one is still refusing connections.
static void test_client_limits_require_a_restart() {
    Configuration a;
    Configuration b = a;
    b.modbus.maxClients = 8;
    TEST_ASSERT_TRUE(configChangeRequiresReboot(a, b));

    Configuration d = a;
    d.modbus.idleTimeoutSeconds = 120;
    TEST_ASSERT_TRUE(configChangeRequiresReboot(a, d));
}

// A value too large for the field must be refused, not cast first and validated afterwards: it
// would wrap into something validate() accepts and the stored config would not be the one asked
// for, with no error anywhere. 65537 would become 1 (a privileged port) and 70000 would become
// 4464, and both would pass.
static void test_a_value_too_large_for_the_field_is_refused_not_wrapped() {
    Configuration c;
    ConfigError   e;
    const uint16_t before = c.mqtt.port;

    TEST_ASSERT_FALSE(applyConfigPatch(R"({"mqtt":{"port":65537}})", c, e));
    TEST_ASSERT_EQUAL_STRING("mqtt.port", e.field.c_str());
    TEST_ASSERT_EQUAL_UINT16(before, c.mqtt.port);  // and nothing was half-applied

    TEST_ASSERT_FALSE(applyConfigPatch(R"({"mqtt":{"port":70000}})", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"mqtt":{"port":-1}})", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"modbus":{"unit_id":259}})", c, e));
    TEST_ASSERT_FALSE(applyConfigPatch(R"({"polling":{"interval_seconds":4294967306}})", c, e));

    // The boundary itself still works.
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"mqtt":{"port":65535}})", c, e));
    TEST_ASSERT_EQUAL_UINT16(65535, c.mqtt.port);
}

static void test_driver_options_are_opaque_to_the_config_model() {
    // The config model must never gain a manufacturer-specific field. Options are a string
    // map here; what the keys mean is the driver's business.
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"options":{"layout":"dual"}}})", c, e));
    TEST_ASSERT_EQUAL_STRING("dual", c.driver.options["layout"].c_str());

    std::string json;
    TEST_ASSERT_TRUE(serializeConfig(c, json));
    TEST_ASSERT_EQUAL_STRING("dual", parse(json)["driver"]["options"]["layout"]);
}

// A stand-in registry: driver "alpha" declares {layout}, "beta" declares {address}. Returning
// nullptr for anything else models a typo'd driver id, which is the case the orphan cleanup
// must refuse to act on.
static const DriverDescriptor* fakeLookup(const std::string& id) {
    static const DriverDescriptor alpha = [] {
        DriverDescriptor d;
        d.id = "alpha";
        // Two options, one of them an enum with a default: a single-option driver could not tell
        // "keeps the others" from "replaces the map", and the enum is what the value-healing
        // rule below is judged against.
        d.options = {DriverOption{"layout", "Layout", "", "auto", {"auto", "single", "dual"}},
                     DriverOption{"note", "Note", "", "", {}}};
        return d;
    }();
    static const DriverDescriptor beta = [] {
        DriverDescriptor d;
        d.id      = "beta";
        d.options = {DriverOption{"address", "Address", "", "", {}}};
        return d;
    }();
    if (id == "alpha") return &alpha;
    if (id == "beta") return &beta;
    return nullptr;
}

// Options are scoped to the driver that declares them, and the merge has no delete, so an
// option left by a previous driver would survive forever. The REST layer validates options
// against the descriptor, so the orphan would fail every later PATCH with "unknown option" and
// switching drivers would be impossible short of a factory reset.
static void test_an_option_orphaned_by_a_driver_change_is_dropped() {
    Configuration c;
    ConfigError   e;
    c.driver.id                = "alpha";
    c.driver.options["layout"] = "dual";

    TEST_ASSERT_TRUE(applyConfigPatch(
        R"({"driver":{"id":"beta","options":{"address":"10"}}})", c, e, fakeLookup));

    TEST_ASSERT_EQUAL_STRING("beta", c.driver.id.c_str());
    TEST_ASSERT_EQUAL_STRING("10", c.driver.options["address"].c_str());
    TEST_ASSERT_TRUE(c.driver.options.find("layout") == c.driver.options.end());
}

// An already-stuck config must heal on any patch, not only on a driver change -- otherwise
// every already-orphaned bridge stays locked out.
static void test_an_existing_orphan_is_dropped_even_without_a_driver_change() {
    Configuration c;
    ConfigError   e;
    c.driver.id                 = "beta";
    c.driver.options["address"] = "10";
    c.driver.options["layout"]  = "dual";  // orphan from a previous driver

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"bridge_name":"iets anders"})", c, e, fakeLookup));

    TEST_ASSERT_EQUAL_STRING("10", c.driver.options["address"].c_str());
    TEST_ASSERT_TRUE(c.driver.options.find("layout") == c.driver.options.end());
}

// A key THIS patch supplied is never dropped, even when the driver does not declare it: a
// typo'd option must be reported by validateDriverOptions, not silently swallowed here.
static void test_an_unknown_option_supplied_by_the_patch_survives_to_be_reported() {
    Configuration c;
    ConfigError   e;
    c.driver.id = "beta";

    TEST_ASSERT_TRUE(applyConfigPatch(
        R"({"driver":{"options":{"addres":"10"}}})", c, e, fakeLookup));  // typo
    TEST_ASSERT_EQUAL_STRING("10", c.driver.options["addres"].c_str());
}

// Nothing is dropped for a driver id that resolves to nothing. A typo'd DRIVER id would
// otherwise orphan every option at once and make the mistake unrecoverable; correcting the id
// must bring the configuration back.
static void test_a_typo_d_driver_id_destroys_no_options() {
    Configuration c;
    ConfigError   e;
    c.driver.id                = "alpha";
    c.driver.options["layout"] = "dual";

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"id":"alfa"}})", c, e, fakeLookup));
    TEST_ASSERT_EQUAL_STRING("dual", c.driver.options["layout"].c_str());

    // ...and correcting it restores a working configuration.
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"id":"alpha"}})", c, e, fakeLookup));
    TEST_ASSERT_EQUAL_STRING("dual", c.driver.options["layout"].c_str());
}

// A declared key can hold a value the driver no longer accepts without anyone editing it -- a
// firmware update that renames or drops a choice is enough, and the `profile` option
// takes its allowed values from the generated profile list. validateDriverOptions then refuses
// every later PATCH, including ones touching nothing driver-related: the same lockout as an
// orphan, so it heals the same way, back to the declared default.
static void test_a_value_the_driver_no_longer_accepts_is_healed_to_the_default() {
    Configuration c;
    ConfigError   e;
    c.driver.id                = "alpha";
    c.driver.options["layout"] = "triple";  // no longer in allowedValues

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"bridge_name":"iets anders"})", c, e, fakeLookup));
    TEST_ASSERT_EQUAL_STRING("auto", c.driver.options["layout"].c_str());
}

// A value this patch genuinely asserts is left alone, so the REST layer reports the mistake
// rather than this code silently correcting it.
static void test_a_bad_value_supplied_by_the_patch_is_left_for_the_validator() {
    Configuration c;
    ConfigError   e;
    c.driver.id = "alpha";

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"options":{"layout":"triple"}}})", c, e,
                                      fakeLookup));
    TEST_ASSERT_EQUAL_STRING("triple", c.driver.options["layout"].c_str());
}

// Echoing back what was just read is the obvious read-modify-write script, and it asserts
// nothing. Treating it as an assertion would let a broken stored value pin itself forever.
static void test_echoing_a_stored_bad_value_still_heals() {
    Configuration c;
    ConfigError   e;
    c.driver.id                = "alpha";
    c.driver.options["layout"] = "triple";
    c.driver.options["stale"]  = "x";  // orphan, echoed back too

    TEST_ASSERT_TRUE(applyConfigPatch(
        R"({"driver":{"options":{"layout":"triple","stale":"x"}}})", c, e, fakeLookup));

    TEST_ASSERT_EQUAL_STRING("auto", c.driver.options["layout"].c_str());
    TEST_ASSERT_TRUE(c.driver.options.find("stale") == c.driver.options.end());
}

// An empty id means "let the firmware pick", so there is no descriptor to judge against and
// nothing may be dropped.
static void test_an_empty_driver_id_keeps_the_options() {
    Configuration c;
    ConfigError   e;
    c.driver.id                = "alpha";
    c.driver.options["layout"] = "dual";

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"id":""}})", c, e, fakeLookup));
    TEST_ASSERT_EQUAL_STRING("dual", c.driver.options["layout"].c_str());
}

// Within one driver a partial patch must still MERGE, or setting one option would erase the
// others.
static void test_patching_one_option_keeps_the_others_on_the_same_driver() {
    Configuration c;
    ConfigError   e;
    c.driver.id                = "alpha";
    c.driver.options["layout"] = "dual";
    c.driver.options["note"]   = "keep me";

    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"options":{"layout":"single"}}})", c, e,
                                      fakeLookup));
    TEST_ASSERT_EQUAL_STRING("single", c.driver.options["layout"].c_str());
    TEST_ASSERT_EQUAL_STRING("keep me", c.driver.options["note"].c_str());

    // Without a lookup nothing is ever dropped -- the pre-existing behaviour is untouched.
    Configuration d;
    ConfigError   e2;
    d.driver.id                = "alpha";
    d.driver.options["stale"]  = "x";
    TEST_ASSERT_TRUE(applyConfigPatch(R"({"driver":{"id":"beta"}})", d, e2));
    TEST_ASSERT_EQUAL_STRING("x", d.driver.options["stale"].c_str());
}

static void test_driver_options_are_validated_against_the_driver() {
    // Validation lives with the driver that declares the option, not in the config validator
    // -- which has no way to know what a "layout" is.
    DriverRegistry reg;
    registerBuiltinDrivers(reg);
    const auto* d = reg.find("eversolar_legacy");
    TEST_ASSERT_NOT_NULL(d);

    DriverOptionError e;
    TEST_ASSERT_TRUE(validateDriverOptions(*d, {{"layout", "dual"}}, e));
    TEST_ASSERT_TRUE(validateDriverOptions(*d, {{"layout", "auto"}}, e));

    TEST_ASSERT_FALSE(validateDriverOptions(*d, {{"layout", "triple"}}, e));
    TEST_ASSERT_EQUAL_STRING("layout", e.key.c_str());

    // A silently ignored setting is worse than a refused one: the user believes it applied.
    TEST_ASSERT_FALSE(validateDriverOptions(*d, {{"laoyut", "dual"}}, e));
    TEST_ASSERT_TRUE(e.message.find("unknown option") != std::string::npos);
}

static void test_an_unset_option_falls_back_to_the_declared_default() {
    DriverRegistry reg;
    registerBuiltinDrivers(reg);
    const auto* d = reg.find("eversolar_legacy");
    TEST_ASSERT_EQUAL_STRING("auto", d->optionOr({}, "layout").c_str());
    TEST_ASSERT_EQUAL_STRING("dual", d->optionOr({{"layout", "dual"}}, "layout").c_str());
}

static void test_driver_options_reach_the_driver() {
    // End to end: a config string turns into the driver's own enum.
    TEST_ASSERT_EQUAL(eversolar::LayoutSelection::Auto, eversolar::optionsFrom({}).layout);
    TEST_ASSERT_EQUAL(eversolar::LayoutSelection::ForceDualString,
                      eversolar::optionsFrom({{"layout", "dual"}}).layout);
    TEST_ASSERT_EQUAL(eversolar::LayoutSelection::ForceSingleString,
                      eversolar::optionsFrom({{"layout", "single"}}).layout);
}

static void test_driver_id_defaults_to_empty_not_to_a_manufacturer() {
    // A default naming one manufacturer is that manufacturer leaking into the config model.
    // Empty means "the application picks the highest-priority driver compiled in".
    const Configuration c;
    ConfigError         e;
    TEST_ASSERT_TRUE(c.driver.id.empty());
    TEST_ASSERT_TRUE(validate(c, e));
}

static void test_defaults_are_valid_and_read_only() {
    Configuration c;
    ConfigError   e;
    TEST_ASSERT_TRUE(validate(c, e));
    TEST_ASSERT_TRUE(c.security.readOnlyMode);
    TEST_ASSERT_FALSE(c.modbus.writeEnabled);
    TEST_ASSERT_FALSE(c.provisioned());  // no credentials baked in
    TEST_ASSERT_TRUE(c.security.adminPassword.empty());
}

static void test_hostname_must_be_a_valid_dns_label() {
    // The hostname is promised as http://<hostname>.local and sent as the DHCP client name.
    // A space or punctuation would silently break both.
    Configuration c;
    ConfigError   e;
    c.wifi.hostname = "solar-bridge-2";
    TEST_ASSERT_TRUE(validate(c, e));
    c.wifi.hostname = "Mijn Bridge!";
    TEST_ASSERT_FALSE(validate(c, e));
    TEST_ASSERT_EQUAL_STRING("wifi.hostname", e.field.c_str());
    c.wifi.hostname = "solar.bridge";  // dots make it a hierarchy, not a label
    TEST_ASSERT_FALSE(validate(c, e));
    c.wifi.hostname = "-heliograph";
    TEST_ASSERT_FALSE(validate(c, e));
    c.wifi.hostname = "heliograph-";
    TEST_ASSERT_FALSE(validate(c, e));
}

// --- logging level ---------------------------------------------------------------------------

static void test_log_level_gates_output() {
    // A setting that silently does nothing is worse than a missing one: the user believes it
    // applied.
    log::setLevel(LogLevel::Info);
    TEST_ASSERT_TRUE(log::enabled(LogLevel::Error));
    TEST_ASSERT_TRUE(log::enabled(LogLevel::Warn));
    TEST_ASSERT_TRUE(log::enabled(LogLevel::Info));
    TEST_ASSERT_FALSE(log::enabled(LogLevel::Debug));
    TEST_ASSERT_FALSE(log::enabled(LogLevel::Trace));

    log::setLevel(LogLevel::Error);
    TEST_ASSERT_TRUE(log::enabled(LogLevel::Error));
    TEST_ASSERT_FALSE(log::enabled(LogLevel::Warn));

    log::setLevel(LogLevel::Trace);
    TEST_ASSERT_TRUE(log::enabled(LogLevel::Trace));
    TEST_ASSERT_TRUE(log::enabled(LogLevel::Error));
    log::setLevel(LogLevel::Info);
}

static void test_raw_frames_are_trace_only() {
    // Raw RS485 frames are logged at TRACE only; otherwise a busy bus floods the console at the
    // default level.
    log::setLevel(LogLevel::Debug);
    TEST_ASSERT_FALSE(log::enabled(LogLevel::Trace));
    log::setLevel(LogLevel::Info);
}

// --- Modbus server configuration ----------------------------------------------------------

static void test_modbus_config_is_actually_applied() {
    // setConfig() must take the configured port and unit ids rather than leave the server on
    // its defaults.
    modbus::ModbusServerConfig cfg;
    cfg.port              = 5020;
    cfg.inverterUnitId    = 7;
    cfg.diagnosticsUnitId = 200;

    modbus::ModbusTcpServer server;
    TEST_ASSERT_TRUE(server.setConfig(cfg));
    TEST_ASSERT_EQUAL_UINT16(5020, server.config().port);
    TEST_ASSERT_EQUAL_UINT8(7, server.config().inverterUnitId);
    TEST_ASSERT_EQUAL_UINT8(200, server.config().diagnosticsUnitId);
}

// The settings have to REACH the server, which is a different claim from "the field exists":
// a stored setting that nothing assigns leaves the server on its struct default, with no
// failure anywhere.
static void test_stored_settings_reach_the_server_config() {
    ModbusSettings settings;
    settings.port               = 5020;
    settings.unitId             = 7;
    settings.diagnosticsUnitId  = 200;
    settings.maxClients         = 8;
    settings.idleTimeoutSeconds = 120;

    const auto cfg = modbus::serverConfigFrom(settings, 3);
    TEST_ASSERT_EQUAL_UINT16(5020, cfg.port);
    TEST_ASSERT_EQUAL_UINT8(7, cfg.inverterUnitId);
    TEST_ASSERT_EQUAL_UINT8(200, cfg.diagnosticsUnitId);
    TEST_ASSERT_EQUAL_UINT8(8, cfg.maxClients);
    // Seconds in, milliseconds out. eModbus takes milliseconds; an operator types seconds.
    TEST_ASSERT_EQUAL_UINT32(120000, cfg.idleTimeoutMs);
    TEST_ASSERT_EQUAL_UINT8(3, cfg.deviceCount);
    // Not from settings, whatever they say: the server never accepts writes.
    TEST_ASSERT_FALSE(cfg.writeEnabled);
}

// 0 has to survive the seconds-to-milliseconds conversion as 0, because that is the value
// eModbus reads as "never drop an idle client". Any other handling silently turns the one
// deliberate special case into an immediate disconnect.
static void test_an_idle_timeout_of_zero_stays_zero_at_the_server() {
    ModbusSettings settings;
    settings.idleTimeoutSeconds = 0;
    TEST_ASSERT_EQUAL_UINT32(0, modbus::serverConfigFrom(settings, 1).idleTimeoutMs);
}

static void test_modbus_write_stays_off_whatever_the_config_says() {
    modbus::ModbusServerConfig cfg;
    cfg.writeEnabled = true;  // a caller could try
    modbus::ModbusTcpServer server;
    server.setConfig(cfg);
    // The struct carries it, but validate() refuses it and serverConfigFrom hardcodes false. The
    // guarantee lives in those two places, not in a hopeful default.
    Configuration c;
    c.modbus.writeEnabled = true;
    ConfigError e;
    TEST_ASSERT_FALSE(validate(c, e));
}

// --- capture payload ------------------------------------------------------------------------

static CaptureReport captureWithOneFrame() {
    CaptureReport report;
    report.status            = CaptureStatus::Done;
    report.profile.baudRate  = 19200;
    report.config.durationMs = 30000;
    report.config.maxFrames  = 64;
    report.idleGapMs         = 2;
    report.startedMs         = 1000;
    report.finishedMs        = 31000;
    report.totalBytes        = 4;
    report.modbusFrames      = 1;
    diag::CapturedFrame frame;
    frame.offsetMs       = 120;
    frame.gapBeforeMs    = 33;
    frame.bytes          = {0x01, 0x03, 0xC0, 0x0B};
    frame.modbusCrcValid = true;
    report.frames.push_back(frame);
    return report;
}

/// Hex uppercase and space-separated, matching every protocol document and decoder example in
/// docs/ -- so a captured frame can be held up against one by eye.
static void test_capture_payload_renders_hex_the_way_the_docs_do() {
    std::string body;
    TEST_ASSERT_TRUE(rest::buildCapturePayload(captureWithOneFrame(), 31000, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING("01 03 C0 0B", doc["frames"][0]["hex"]);
    TEST_ASSERT_EQUAL_INT(4, doc["frames"][0]["length"].as<int>());
    TEST_ASSERT_EQUAL_INT(120, doc["frames"][0]["offset_ms"].as<int>());
    TEST_ASSERT_EQUAL_INT(33, doc["frames"][0]["gap_before_ms"].as<int>());
    TEST_ASSERT_TRUE(doc["frames"][0]["modbus_crc_ok"].as<bool>());
}

/// The line is echoed in full because on an unidentified device it is a guess, and every
/// number in the report is only meaningful against the guess that produced it.
static void test_capture_payload_echoes_the_line_it_listened_at() {
    std::string body;
    TEST_ASSERT_TRUE(rest::buildCapturePayload(captureWithOneFrame(), 31000, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING("done", doc["status"]);
    TEST_ASSERT_EQUAL_INT(19200, doc["line"]["baud_rate"].as<int>());
    TEST_ASSERT_EQUAL_STRING("none", doc["line"]["parity"]);
    TEST_ASSERT_EQUAL_INT(2, doc["line"]["idle_gap_ms"].as<int>());
    TEST_ASSERT_EQUAL_INT(30, doc["requested_seconds"].as<int>());
    TEST_ASSERT_EQUAL_INT(30000, doc["elapsed_ms"].as<int>());
    TEST_ASSERT_EQUAL_INT(1, doc["summary"]["modbus_crc_ok"].as<int>());
    TEST_ASSERT_EQUAL_INT(4, doc["summary"]["bytes"].as<int>());
    TEST_ASSERT_FALSE(doc["summary"]["truncated"].as<bool>());
}

static DriverCaptureReport driverCaptureWithAnExchange() {
    DriverCaptureReport report;
    report.status            = DriverCaptureStatus::Done;
    report.profile.baudRate  = 9600;
    report.config.durationMs = 30000;
    report.config.maxFrames  = 64;
    report.idleGapMs         = 4;
    report.startedMs         = 1000;
    report.finishedMs        = 31000;
    report.totalBytes        = 13;
    report.txFrames          = 1;
    report.rxFrames          = 1;
    report.modbusFrames      = 2;

    diag::TappedFrame request;
    request.direction      = diag::BusDirection::Tx;
    request.offsetMs       = 5;
    request.bytes          = {0x03, 0x03, 0x00, 0x00};
    request.modbusCrcValid = true;
    request.cutBy          = diag::CutReason::DirectionChange;
    report.frames.push_back(request);

    diag::TappedFrame reply;
    reply.direction      = diag::BusDirection::Rx;
    reply.offsetMs       = 47;
    reply.gapBeforeMs    = 42;
    reply.bytes          = {0x03, 0x03, 0x02, 0x00, 0x7B};
    reply.modbusCrcValid = true;
    reply.cutBy          = diag::CutReason::WindowEnd;
    report.frames.push_back(reply);
    return report;
}

/// Direction is the entire reason this report exists, so it is per frame and spelled out rather
/// than implied by ordering -- an exchange that lost a reply would otherwise renumber silently.
static void test_driver_capture_payload_labels_each_frame_with_its_direction() {
    std::string body;
    TEST_ASSERT_TRUE(
        rest::buildDriverCapturePayload(driverCaptureWithAnExchange(), 31000, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING("tx", doc["frames"][0]["direction"]);
    TEST_ASSERT_EQUAL_STRING("rx", doc["frames"][1]["direction"]);
    TEST_ASSERT_EQUAL_STRING("03 03 00 00", doc["frames"][0]["hex"]);
    // The device's response time, which is what a driver's read timeout has to cover.
    TEST_ASSERT_EQUAL_INT(42, doc["frames"][1]["gap_before_ms"].as<int>());
}

/// Which rule ended a record. A reader cannot otherwise tell a boundary the protocol made from
/// one the recorder imposed, and only the first kind means "these bytes are one frame".
static void test_driver_capture_payload_says_what_ended_each_record() {
    std::string body;
    TEST_ASSERT_TRUE(
        rest::buildDriverCapturePayload(driverCaptureWithAnExchange(), 31000, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING("direction_change", doc["frames"][0]["cut_by"]);
    TEST_ASSERT_EQUAL_STRING("window_end", doc["frames"][1]["cut_by"]);
}

/// Requests against replies. This is the diagnosis a passive capture structurally cannot make --
/// there the bridge is the silent one, so "nothing is talking" and "the device is not answering"
/// produce the same empty report.
static void test_driver_capture_payload_counts_requests_against_replies() {
    std::string body;
    TEST_ASSERT_TRUE(
        rest::buildDriverCapturePayload(driverCaptureWithAnExchange(), 31000, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING("done", doc["status"]);
    TEST_ASSERT_EQUAL_INT(1, doc["summary"]["sent"].as<int>());
    TEST_ASSERT_EQUAL_INT(1, doc["summary"]["received"].as<int>());
    TEST_ASSERT_EQUAL_INT(2, doc["summary"]["modbus_crc_ok"].as<int>());
    // The line is reported even though the operator did not choose it: the idle gap derives
    // from it, and the framing cannot be checked against a document without it.
    TEST_ASSERT_EQUAL_INT(9600, doc["line"]["baud_rate"].as<int>());
    TEST_ASSERT_EQUAL_INT(4, doc["line"]["idle_gap_ms"].as<int>());
    TEST_ASSERT_EQUAL_INT(30000, doc["elapsed_ms"].as<int>());
}

// ---------------------------------------------------------------------------------------
// The capture endpoint's query rules.
//
// rest_api.cpp is almost entirely inside `#if defined(ESP32)`, so on the native build the
// handler is a stub. The rules live in parseCaptureRequest so a host test can reach them.
// ---------------------------------------------------------------------------------------

/// A query, as the handler sees it: present-with-a-value, or absent.
using Query = std::map<std::string, std::string>;

static rest::QueryParam queryOf(const Query& q) {
    return [&q](const char* name) -> const char* {
        const auto it = q.find(name);
        return it == q.end() ? nullptr : it->second.c_str();
    };
}

static std::optional<rest::ApiError> parseQuery(const Query& q, rest::CaptureRequest& out) {
    return rest::parseCaptureRequest(queryOf(q), out);
}

/// No parameters at all is a valid request, and the defaults are part of the contract: this is
/// what the "Start recording" button sends before anyone touches a field.
static void test_an_empty_capture_query_is_the_documented_default() {
    rest::CaptureRequest r;
    TEST_ASSERT_FALSE(parseQuery({}, r).has_value());
    TEST_ASSERT_FALSE(r.driverMode);
    TEST_ASSERT_EQUAL_UINT32(30000, r.config.durationMs);
    TEST_ASSERT_EQUAL_size_t(64, r.config.maxFrames);
    TEST_ASSERT_EQUAL_UINT32(9600, r.profile.baudRate);
    TEST_ASSERT_EQUAL_UINT8(8, r.profile.dataBits);
    TEST_ASSERT_EQUAL_UINT8(1, r.profile.stopBits);
}

/// Absent mode means passive, which is what keeps every caller written before the second mode
/// existed meaning what it meant.
static void test_mode_defaults_to_passive_and_only_two_values_are_accepted() {
    rest::CaptureRequest r;
    TEST_ASSERT_FALSE(parseQuery({{"mode", "passive"}}, r).has_value());
    TEST_ASSERT_FALSE(r.driverMode);
    TEST_ASSERT_FALSE(parseQuery({{"mode", "driver"}}, r).has_value());
    TEST_ASSERT_TRUE(r.driverMode);

    // Case-sensitive, and an empty value is a value the operator typed rather than an absence.
    for (const char* bad : {"DRIVER", "", "both", "active"}) {
        const auto error = parseQuery({{"mode", bad}}, r);
        TEST_ASSERT_TRUE(error.has_value());
        TEST_ASSERT_EQUAL_INT(400, error->httpStatus);
        TEST_ASSERT_EQUAL_STRING("invalid_parameter", error->code.c_str());
    }
}

/// The rule that matters most in driver mode: the line is a fact about the bridge, so a supplied
/// line setting is REFUSED rather than ignored. Accepting a baud rate and recording at another
/// would put a number in the report the capture never ran at.
static void test_driver_mode_refuses_every_line_parameter_by_name() {
    for (const char* name : {"baud", "parity", "data_bits", "stop_bits"}) {
        rest::CaptureRequest r;
        const auto error = parseQuery({{"mode", "driver"}, {name, "9600"}}, r);
        TEST_ASSERT_TRUE(error.has_value());
        TEST_ASSERT_EQUAL_INT(400, error->httpStatus);
        // The message names the offending parameter, so the caller knows which one to drop
        // rather than being told to remove "a line setting".
        TEST_ASSERT_TRUE(error->message.find(name) != std::string::npos);
    }
}

/// ...and the same parameters are perfectly legal in passive mode, where there is no driver to
/// ask. A guard that refused them everywhere would break passive mode.
static void test_the_same_line_parameters_are_accepted_in_passive_mode() {
    rest::CaptureRequest r;
    const Query q{{"baud", "19200"}, {"parity", "even"}, {"data_bits", "7"}, {"stop_bits", "2"}};
    TEST_ASSERT_FALSE(parseQuery(q, r).has_value());
    TEST_ASSERT_EQUAL_UINT32(19200, r.profile.baudRate);
    TEST_ASSERT_EQUAL(SerialParity::Even, r.profile.parity);
    TEST_ASSERT_EQUAL_UINT8(7, r.profile.dataBits);
    TEST_ASSERT_EQUAL_UINT8(2, r.profile.stopBits);
}

/// Both modes bound the window, and the boundary values themselves are the interesting part:
/// off-by-one here is the difference between a legal request and a 400.
static void test_the_window_bounds_hold_at_their_edges() {
    rest::CaptureRequest r;
    for (const char* mode : {"passive", "driver"}) {
        TEST_ASSERT_FALSE(parseQuery({{"mode", mode}, {"seconds", "1"}}, r).has_value());
        TEST_ASSERT_EQUAL_UINT32(1000, mode[0] == 'd' ? r.tap.durationMs : r.config.durationMs);
        TEST_ASSERT_FALSE(parseQuery({{"mode", mode}, {"seconds", "300"}}, r).has_value());
        TEST_ASSERT_TRUE(parseQuery({{"mode", mode}, {"seconds", "0"}}, r).has_value());
        TEST_ASSERT_TRUE(parseQuery({{"mode", mode}, {"seconds", "301"}}, r).has_value());
        TEST_ASSERT_TRUE(parseQuery({{"mode", mode}, {"seconds", "-1"}}, r).has_value());
    }
}

/// The frame ceilings DIFFER by mode, and that asymmetry is load-bearing: the driver report
/// carries two extra fields per record, and a larger report would not fit the response bound.
static void test_driver_mode_has_a_lower_frame_ceiling_than_passive() {
    rest::CaptureRequest r;
    TEST_ASSERT_FALSE(parseQuery({{"frames", "256"}}, r).has_value());
    TEST_ASSERT_EQUAL_size_t(256, r.config.maxFrames);
    TEST_ASSERT_TRUE(parseQuery({{"frames", "257"}}, r).has_value());

    TEST_ASSERT_FALSE(parseQuery({{"mode", "driver"}, {"frames", "128"}}, r).has_value());
    TEST_ASSERT_EQUAL_size_t(128, r.tap.maxFrames);
    const auto error = parseQuery({{"mode", "driver"}, {"frames", "129"}}, r);
    TEST_ASSERT_TRUE(error.has_value());
    // Says which mode's limit was hit, because 129 is legal in the other one.
    TEST_ASSERT_TRUE(error->message.find("driver") != std::string::npos);
}

static void test_the_line_bounds_are_enforced() {
    rest::CaptureRequest r;
    TEST_ASSERT_FALSE(parseQuery({{"baud", "300"}}, r).has_value());
    TEST_ASSERT_FALSE(parseQuery({{"baud", "921600"}}, r).has_value());
    TEST_ASSERT_TRUE(parseQuery({{"baud", "299"}}, r).has_value());
    TEST_ASSERT_TRUE(parseQuery({{"baud", "921601"}}, r).has_value());
    TEST_ASSERT_TRUE(parseQuery({{"parity", "mark"}}, r).has_value());
    TEST_ASSERT_TRUE(parseQuery({{"data_bits", "4"}}, r).has_value());
    TEST_ASSERT_TRUE(parseQuery({{"data_bits", "9"}}, r).has_value());
    TEST_ASSERT_TRUE(parseQuery({{"stop_bits", "0"}}, r).has_value());
    TEST_ASSERT_TRUE(parseQuery({{"stop_bits", "3"}}, r).has_value());
}

/// Unparseable numbers are caught by the range check rather than by a parse error. Recorded as
/// the behaviour it is: the caller gets a 400 either way.
static void test_a_number_that_is_not_a_number_is_refused_by_its_range() {
    rest::CaptureRequest r;
    for (const char* junk : {"abc", "", "  "}) {
        const auto error = parseQuery({{"seconds", junk}}, r);
        TEST_ASSERT_TRUE(error.has_value());
        TEST_ASSERT_EQUAL_INT(400, error->httpStatus);
    }
    // The one lenient case, stated rather than discovered: a trailing tail is ignored.
    TEST_ASSERT_FALSE(parseQuery({{"seconds", "30abc"}}, r).has_value());
    TEST_ASSERT_EQUAL_UINT32(30000, r.config.durationMs);
}

/// A rejected request must not leave half-filled settings behind for a caller that ignores the
/// error -- and a second parse must not inherit anything from the first.
static void test_a_refused_request_leaves_nothing_behind() {
    rest::CaptureRequest r;
    TEST_ASSERT_FALSE(parseQuery({{"mode", "driver"}, {"frames", "99"}}, r).has_value());
    TEST_ASSERT_TRUE(r.driverMode);

    // The second parse resets everything: no leftover driverMode, and no leftover 99.
    TEST_ASSERT_TRUE(parseQuery({{"baud", "1"}}, r).has_value());
    TEST_ASSERT_FALSE(r.driverMode);
    TEST_ASSERT_NOT_EQUAL(99u, r.tap.maxFrames);
}

/// A failure has to carry its reason. "failed" alone leaves the operator unable to tell a busy
/// bus from line settings the UART refused.
static void test_a_failed_capture_carries_its_reason() {
    CaptureReport report;
    report.status = CaptureStatus::Failed;
    report.error  = "the RS485 bus was busy";
    std::string body;
    TEST_ASSERT_TRUE(rest::buildCapturePayload(report, 0, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING("failed", doc["status"]);
    TEST_ASSERT_EQUAL_STRING("the RS485 bus was busy", doc["error"]);
}

/// A capture filled to its byte ceiling must still serialise, because that is the case a
/// contributor reaches on a busy bus -- and a 500 at the moment the artefact matters is exactly
/// the failure this bound exists to prevent.
///
/// The ceiling is maxTotalBytes, deliberately, and not maxFrames x maxFrameBytes: the product
/// of two independently chosen limits is not a bound on anything. 256 x 256 renders to about
/// 220 KB of hex, which no board here can hold. Asserting on the reachable worst case rather
/// than an unreachable one is the whole point.
static void test_a_capture_filled_to_its_byte_ceiling_fits_in_the_response() {
    const diag::CaptureConfig limits;  // the defaults the REST layer cannot exceed
    CaptureReport             report;
    report.status = CaptureStatus::Done;
    size_t written = 0;
    while (written < limits.maxTotalBytes) {
        const size_t n = std::min(limits.maxFrameBytes, limits.maxTotalBytes - written);
        diag::CapturedFrame frame;
        frame.offsetMs    = 4294967295u;  // widest rendering of every numeric field
        frame.gapBeforeMs = 4294967295u;
        frame.bytes.assign(n, 0xA5);
        report.frames.push_back(frame);
        written += n;
    }
    report.totalBytes = static_cast<uint32_t>(written);

    std::string body;
    TEST_ASSERT_TRUE(rest::buildCapturePayload(report, 0, body));
    TEST_ASSERT_TRUE(body.size() <= rest::kMaxCaptureResponseBytes);

    // The bound must bite too: refuse at one byte under the measured size, as in
    // test_a_full_bus_of_summaries_still_fits.
    std::string refused = "untouched";
    TEST_ASSERT_FALSE(rest::buildCapturePayload(report, 0, refused, body.size() - 1));
    TEST_ASSERT_EQUAL_STRING("untouched", refused.c_str());
}

// --- restore preview ----------------------------------------------------------------------

/// The preview is the last thing between a wrong file and an applied configuration, so it has
/// to carry the three facts the decision rests on: what the file is, what changes, and whether
/// there is a way back.
static void test_restore_preview_carries_the_file_and_the_changes() {
    BackupContents backup;
    backup.formatVersion   = kBackupFormatVersion;
    backup.firmwareVersion = "0.13.2";
    backup.exportedAt      = "2026-07-26T12:00:00Z";
    backup.includesSecrets = false;
    const std::vector<ConfigDiffEntry> diff{{"mqtt.host", "old.broker", "new.broker"},
                                            {"polling.interval_seconds", "10", "30"}};

    std::string body;
    TEST_ASSERT_TRUE(rest::buildRestorePreviewPayload(backup, diff, true, true, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING("0.13.2", doc["backup"]["firmware_version"]);
    TEST_ASSERT_EQUAL_STRING("2026-07-26T12:00:00Z", doc["backup"]["exported_at"]);
    TEST_ASSERT_FALSE(doc["backup"]["includes_secrets"].as<bool>());
    TEST_ASSERT_EQUAL_INT(2, doc["change_count"].as<int>());
    TEST_ASSERT_TRUE(doc["reboot_required"].as<bool>());
    TEST_ASSERT_TRUE(doc["rollback_exists"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("mqtt.host", doc["changes"][0]["field"]);
    TEST_ASSERT_EQUAL_STRING("old.broker", doc["changes"][0]["before"]);
    TEST_ASSERT_EQUAL_STRING("new.broker", doc["changes"][0]["after"]);
}

/// An undated backup renders as undated. Emitting "" would put an empty cell in a date column,
/// which reads as a bug rather than as "the bridge that wrote this had no clock".
static void test_restore_preview_omits_an_absent_export_date() {
    BackupContents backup;
    backup.formatVersion = kBackupFormatVersion;
    std::string body;
    TEST_ASSERT_TRUE(rest::buildRestorePreviewPayload(backup, {}, false, false, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_TRUE(doc["backup"]["exported_at"].isNull());
    TEST_ASSERT_TRUE(doc["backup"]["firmware_version"].isNull());
    TEST_ASSERT_EQUAL_INT(0, doc["change_count"].as<int>());
    TEST_ASSERT_FALSE(doc["rollback_exists"].as<bool>());
}

/// The preview is rendered in a browser and is exactly the sort of screen that ends up in a
/// support thread. diffConfigurations already redacts; this asserts the payload does not
/// reintroduce a value on its way out.
static void test_restore_preview_of_a_real_backup_leaks_no_password() {
    Configuration before;
    before.wifi.ssid              = "HomeNet";
    before.wifi.password          = "before-secret";
    before.security.adminPassword = "before-admin";

    Configuration after           = before;
    after.wifi.password           = "after-secret";
    after.security.adminPassword  = "";
    after.mqtt.host               = "broker.local";

    std::vector<ConfigDiffEntry> diff;
    TEST_ASSERT_TRUE(diffConfigurations(before, after, diff));

    BackupContents backup;
    backup.formatVersion = kBackupFormatVersion;
    std::string body;
    TEST_ASSERT_TRUE(rest::buildRestorePreviewPayload(backup, diff, false, true, body));
    TEST_ASSERT_NULL(std::strstr(body.c_str(), "before-secret"));
    TEST_ASSERT_NULL(std::strstr(body.c_str(), "after-secret"));
    TEST_ASSERT_NULL(std::strstr(body.c_str(), "before-admin"));
    TEST_ASSERT_NOT_NULL(std::strstr(body.c_str(), "(not set)"));
}

/// rollback_stored is reported separately from status on purpose: the restore succeeded AND
/// there is no undo is a real combination on a full flash, and one field cannot say both.
static void test_restore_result_reports_a_missing_undo_separately() {
    std::string body;
    TEST_ASSERT_TRUE(rest::buildRestoreResultPayload(7, true, false, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_EQUAL_STRING("restored", doc["status"]);
    TEST_ASSERT_EQUAL_INT(7, doc["changed_fields"].as<int>());
    TEST_ASSERT_TRUE(doc["reboot_required"].as<bool>());
    TEST_ASSERT_FALSE(doc["rollback_stored"].as<bool>());
}

/// The undo preview says where the swap would go. same_as_running is its own field because it
/// compares the stored bytes; an empty list of changes only says that no setting differs.
static void test_undo_preview_lists_the_changes_and_says_when_there_is_nothing_to_switch_to() {
    const std::vector<ConfigDiffEntry> diff = {{"bridge_name", "Zolder", "Schuur"},
                                               {"mqtt.port", "1883", "8883"}};
    std::string body;
    TEST_ASSERT_TRUE(rest::buildUndoPreviewPayload(diff, true, false, body));
    JsonDocument doc;
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_FALSE(doc["same_as_running"].as<bool>());
    TEST_ASSERT_EQUAL_INT(2, doc["change_count"].as<int>());
    TEST_ASSERT_TRUE(doc["reboot_required"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("mqtt.port", doc["changes"][1]["field"]);
    TEST_ASSERT_EQUAL_STRING("1883", doc["changes"][1]["before"]);
    TEST_ASSERT_EQUAL_STRING("8883", doc["changes"][1]["after"]);
    // Nothing about a backup file: there is none in an undo.
    TEST_ASSERT_TRUE(doc["backup"].isNull());

    TEST_ASSERT_TRUE(rest::buildUndoPreviewPayload({}, false, true, body));
    TEST_ASSERT_TRUE(deserializeJson(doc, body) == DeserializationError::Ok);
    TEST_ASSERT_TRUE(doc["same_as_running"].as<bool>());
    TEST_ASSERT_EQUAL_INT(0, doc["change_count"].as<int>());
    TEST_ASSERT_EQUAL_UINT32(0, doc["changes"].size());

    std::string refused = "untouched";
    TEST_ASSERT_FALSE(rest::buildUndoPreviewPayload(diff, true, false, refused, 16));
    TEST_ASSERT_EQUAL_STRING("untouched", refused.c_str());
}

// NTP feedback: before sync the API must say so (null, never a 1970 date dressed
// up as real); after sync it carries the local wall-clock and the last sync moment.
static void test_status_payload_reports_clock_sync_state() {
    Rig        r;
    const auto state = r.poll();

    BridgeInfo unsynced = makeBridge();
    unsynced.timeSynced = false;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", unsynced,
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    auto doc = parse(json);
    TEST_ASSERT_FALSE(doc["bridge"]["time_synced"].as<bool>());
    TEST_ASSERT_TRUE(doc["bridge"]["time"].isNull());
    TEST_ASSERT_TRUE(doc["bridge"]["ntp_last_sync"].isNull());
    TEST_ASSERT_TRUE(doc["bridge"]["ntp_server"].isNull());
    TEST_ASSERT_TRUE(doc["bridge"]["ntp_server_source"].isNull());

    setenv("TZ", "UTC0", 1);
    tzset();
    BridgeInfo synced       = makeBridge();
    synced.timeSynced       = true;
    synced.currentEpoch     = 1704067200;  // 2024-01-01 00:00:00 UTC
    synced.lastNtpSyncEpoch = 1704067200 - 30;
    synced.ntpServer        = "192.168.2.1";  // DHCP option 42 hands out an IP
    synced.ntpFromDhcp      = true;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", synced,
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    doc = parse(json);
    TEST_ASSERT_TRUE(doc["bridge"]["time_synced"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("2024-01-01 00:00:00", doc["bridge"]["time"]);
    TEST_ASSERT_EQUAL_STRING("2023-12-31 23:59:30", doc["bridge"]["ntp_last_sync"]);
    // Which server answered, and where it came from -- DHCP option 42 vs the configured
    // fallback. An unknown source must be null, never a guessed server name.
    TEST_ASSERT_EQUAL_STRING("192.168.2.1", doc["bridge"]["ntp_server"]);
    TEST_ASSERT_EQUAL_STRING("dhcp", doc["bridge"]["ntp_server_source"]);
}

static void test_status_payload() {
    Rig        r;
    const auto state = r.poll();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", makeBridge(),
                                              r.diagnostics.snapshot(),
                                              &eversolar::descriptor(), g_now, {}, json));
    auto doc = parse(json);

    TEST_ASSERT_EQUAL_STRING("heliograph-a1b2c3", doc["bridge"]["id"]);
    // The REGISTERED id, verbatim, not identity.deviceId(): the store key is minted before the
    // bus hands over a serial number, and recomputing the id afterwards points the Device page
    // at /api/v1/devices/eversolar_legacy-XH.../capabilities, which 404s (seen live).
    TEST_ASSERT_EQUAL_STRING("eversolar_legacy", doc["device"]["id"]);
    TEST_ASSERT_EQUAL_STRING("0.1.0", doc["bridge"]["firmware_version"]);
    TEST_ASSERT_EQUAL_INT(-57, doc["bridge"]["wifi_rssi_dbm"].as<int>());
    TEST_ASSERT_EQUAL_STRING("eversolar_legacy", doc["device"]["driver_id"]);
    TEST_ASSERT_EQUAL_STRING("stable", doc["device"]["support_level"]);
    TEST_ASSERT_TRUE(doc["device"]["online"].as<bool>());
    TEST_ASSERT_DOUBLE_WITHIN(0.01, fx::expected::kAcPowerW,
                              doc["measurements"]["ac.power.total"]["value"].as<double>());
}

static void test_status_reports_unknown_before_the_first_poll() {
    // 0 seconds ago would read as "just polled".
    DeviceState state;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", makeBridge(),
                                              DiagnosticsSnapshot{}, nullptr, g_now, {}, json));
    TEST_ASSERT_TRUE(parse(json)["device"]["last_successful_poll_seconds_ago"].isNull());
}

static void test_stale_status_is_null() {
    Rig r;
    DeviceContext ctx(r.driver, r.store, r.diagnostics, clockFn);
    ctx.pollOnce();
    r.device.offline = true;
    for (int i = 0; i < 10; ++i) {
        g_now += 10000;
        ctx.pollOnce();
    }
    std::string json;
    rest::buildStatusPayload(*r.store.snapshot(), "eversolar_legacy", makeBridge(),
                             r.diagnostics.snapshot(), &eversolar::descriptor(), g_now, {}, json);
    auto doc = parse(json);

    TEST_ASSERT_TRUE(doc["measurements"]["ac.power.total"]["value"].isNull());
    // /status is what the dashboard reads: the last reading rides along beside the null.
    TEST_ASSERT_TRUE(doc["measurements"]["ac.power.total"]["last_value"].is<double>());
    TEST_ASSERT_TRUE(doc["status_code"].isNull());
    TEST_ASSERT_FALSE(doc["device"]["online"].as<bool>());
}

// A cumulative counter is still worth showing after the inverter goes quiet: `value` stays null
// (nothing may read it as current) and `last_value` carries what it held. Fresh readings and
// readings that never existed carry no `last_value`.
static void test_a_stale_reading_keeps_its_last_value_beside_a_null_value() {
    const DeviceState fresh = fakeDevice(true, true, false, 1500.0, 7.25, 1000);
    std::string       json;
    TEST_ASSERT_TRUE(rest::buildMeasurementsPayload(fresh, json));
    auto doc = parse(json);
    TEST_ASSERT_FALSE(doc["measurements"]["energy.today"]["value"].isNull());
    TEST_ASSERT_FALSE(doc["measurements"]["energy.today"]["last_value"].is<double>());

    const DeviceState stale = fakeDevice(false, true, true, 1500.0, 7.25, 1000);
    TEST_ASSERT_TRUE(rest::buildMeasurementsPayload(stale, json));
    doc = parse(json);
    TEST_ASSERT_TRUE(doc["measurements"]["energy.today"]["value"].isNull());
    TEST_ASSERT_EQUAL_DOUBLE(7.25, doc["measurements"]["energy.today"]["last_value"].as<double>());

    // Never read: nothing to remember.
    const DeviceState never = fakeDevice(false, false, false, 0.0, 0.0, 0);
    TEST_ASSERT_TRUE(rest::buildMeasurementsPayload(never, json));
    doc = parse(json);
    TEST_ASSERT_TRUE(doc["measurements"]["energy.today"]["value"].isNull());
    TEST_ASSERT_FALSE(doc["measurements"]["energy.today"]["last_value"].is<double>());
}

static void test_error_payload_is_uniform() {
    std::string json;
    TEST_ASSERT_TRUE(rest::buildErrorPayload(
        {404, "device_not_found", "No device with id 'foo'"}, "a3f1", json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_STRING("device_not_found", doc["error"]["code"]);
    TEST_ASSERT_EQUAL_STRING("No device with id 'foo'", doc["error"]["message"]);
    TEST_ASSERT_EQUAL_STRING("a3f1", doc["error"]["request_id"]);
}

// The provision response echoes an operator-supplied hostname that the setup page drops into
// innerHTML. Validation restricts it to [A-Za-z0-9-] today, so the quotes and backslash below
// cannot currently reach this builder -- which is exactly why the escaping is pinned here
// rather than left to that validation: the builder must stay safe on its own terms if the
// character rules are ever relaxed.
static void test_provision_payload_escapes_the_hostname() {
    std::string json;
    TEST_ASSERT_TRUE(rest::buildProvisionPayload("he\"llo\\bridge", json));
    auto doc = parse(json);  // would fail outright on a broken splice
    TEST_ASSERT_EQUAL_STRING("saved", doc["status"]);
    TEST_ASSERT_TRUE(doc["rebooting"].as<bool>());
    // Round-trips byte-exact: escaped on the wire, original after parsing.
    TEST_ASSERT_EQUAL_STRING("he\"llo\\bridge", doc["hostname"]);

    std::string plain;
    TEST_ASSERT_TRUE(rest::buildProvisionPayload("heliograph-5af4e4", plain));
    TEST_ASSERT_EQUAL_STRING("heliograph-5af4e4", parse(plain)["hostname"]);
}

static void test_devices_payload() {
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDevicesPayload({"eversolar_legacy-ABC123"}, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_size_t(1, doc["devices"].as<JsonArray>().size());
    TEST_ASSERT_EQUAL_STRING("eversolar_legacy-ABC123", doc["devices"][0]);
}

static void test_measurements_payload_omits_unsupported() {
    Rig        r;
    const auto state = r.poll();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildMeasurementsPayload(state, json));
    auto doc = parse(json);

    TEST_ASSERT_TRUE(doc["measurements"]["ac.power.total"].is<JsonObject>());
    TEST_ASSERT_FALSE(doc["measurements"].as<JsonObject>()["battery.soc"].is<JsonObject>());
    TEST_ASSERT_TRUE(doc["measurements"]["dc.power.total"]["derived"].as<bool>());
}

static void test_drivers_payload_drives_the_wizard() {
    DriverRegistry reg;
    registerBuiltinDrivers(reg);
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDriversPayload(reg.availableDrivers(), json));
    auto doc = parse(json);

    // Both answers must travel: the page needs a driver's refusal, not only its consent, to
    // stop offering a second row of it. Otherwise the only way to learn the answer is to save a
    // row, restart, and read the plan's complaint.
    bool sawExclusive = false, sawShareable = false;
    for (JsonObject d : doc["drivers"].as<JsonArray>()) {
        TEST_ASSERT_TRUE_MESSAGE(d["supports_multiple_devices"].is<bool>(),
                                 d["id"].as<const char*>());
        if (d["supports_multiple_devices"].as<bool>()) sawShareable = true; else sawExclusive = true;
    }
    TEST_ASSERT_TRUE_MESSAGE(sawShareable, "no driver reported that it can share the bus");
    TEST_ASSERT_TRUE_MESSAGE(sawExclusive, "no driver reported that it cannot");

    bool foundEversolar = false;
    for (JsonObject d : doc["drivers"].as<JsonArray>()) {
        if (std::string(d["id"].as<const char*>()) == "eversolar_legacy") {
            foundEversolar = true;
            TEST_ASSERT_TRUE(d["supports_multiple_devices"].as<bool>());
            TEST_ASSERT_EQUAL_STRING("stable", d["support_level"]);
            TEST_ASSERT_FALSE(d["supports_write"].as<bool>());
            // The wizard shows which line settings will actually be tried.
            TEST_ASSERT_EQUAL_size_t(1, d["serial_profiles"].as<JsonArray>().size());
            TEST_ASSERT_EQUAL_UINT32(9600, d["serial_profiles"][0]["baud_rate"].as<uint32_t>());
            TEST_ASSERT_EQUAL_STRING("none", d["serial_profiles"][0]["parity"]);
        }
    }
    TEST_ASSERT_TRUE(foundEversolar);
}

/// validate() bounds every string and not their sum, so a configuration can pass it and still
/// be refused by storage. A generic 500 "could not persist the configuration" names nothing the
/// person saving can act on, so a size refusal says so.
static void test_a_save_refused_for_size_says_so() {
    Configuration c;
    for (int i = 0; i < 30; ++i) {
        c.driver.options["option_" + std::to_string(i)] = std::string(128, 'x');
    }
    ConfigError error;
    TEST_ASSERT_TRUE_MESSAGE(validate(c, error), "the case needs a config validate() accepts");
    std::string blob;
    TEST_ASSERT_FALSE_MESSAGE(serializeConfigForStorage(c, blob),
                              "the case needs a config storage refuses");

    const size_t needed = storedConfigSize(c);
    TEST_ASSERT_GREATER_THAN_UINT32(kMaxStoredConfigBytes, needed);
    const rest::ApiError tooLarge = rest::saveFailure(c);
    TEST_ASSERT_EQUAL_INT(400, tooLarge.httpStatus);
    TEST_ASSERT_EQUAL_STRING("invalid_config", tooLarge.code.c_str());
    TEST_ASSERT_NOT_NULL_MESSAGE(std::strstr(tooLarge.message.c_str(),
                                             std::to_string(needed).c_str()),
                                 tooLarge.message.c_str());
    TEST_ASSERT_NOT_NULL_MESSAGE(
        std::strstr(tooLarge.message.c_str(), std::to_string(kMaxStoredConfigBytes).c_str()),
        tooLarge.message.c_str());

    // A configuration that does fit was refused for some other reason: still a 500, and the
    // size reported for it is the size of the blob that would have been written.
    const Configuration fits;
    TEST_ASSERT_TRUE(serializeConfigForStorage(fits, blob));
    TEST_ASSERT_EQUAL_UINT32(blob.size(), storedConfigSize(fits));
    const rest::ApiError other = rest::saveFailure(fits);
    TEST_ASSERT_EQUAL_INT(500, other.httpStatus);
    TEST_ASSERT_EQUAL_STRING("save_failed", other.code.c_str());

    // Exactly on the bound is stored, so it is not "too large".
    Configuration edge;
    edge.bridgeName.append(kMaxStoredConfigBytes - blob.size(), 'x');
    TEST_ASSERT_EQUAL_UINT32(kMaxStoredConfigBytes, storedConfigSize(edge));
    TEST_ASSERT_TRUE(serializeConfigForStorage(edge, blob));
    TEST_ASSERT_EQUAL_INT(500, rest::saveFailure(edge).httpStatus);
}

/// GET /api/v1/drivers is the one payload a profile author grows without touching C++: each
/// profile adds its id and label to the `profile` option. Nothing in it depends on runtime
/// state, so what this test measures is byte for byte what a board serves, and a payload over
/// its ceiling is a settings page without a driver list on every device running that build.
/// The margin makes that a failing test about ten profiles early instead.
///
/// "What a board serves" holds because [env:native] and [esp32common] in platformio.ini enable
/// the same ENABLE_DRIVER_* set. Nothing enforces that: a driver enabled for the boards only
/// is a payload this test does not see.
static void test_drivers_payload_keeps_headroom() {
    constexpr size_t kMarginBytes = 1024;  // about ten profiles; see kMaxDriversResponseBytes

    DriverRegistry reg;
    registerBuiltinDrivers(reg);
    const auto  drivers = reg.availableDrivers();
    std::string json;
    TEST_ASSERT_TRUE_MESSAGE(
        rest::buildDriversPayload(drivers, json),
        "GET /api/v1/drivers no longer fits rest::kMaxDriversResponseBytes and answers 500");
    // LESS_OR_EQUAL, not TRUE(<=): Unity prints both numbers, so the report says how far in.
    TEST_ASSERT_LESS_OR_EQUAL_UINT32_MESSAGE(
        rest::kMaxDriversResponseBytes - kMarginBytes, json.size(),
        "GET /api/v1/drivers is within kMarginBytes of rest::kMaxDriversResponseBytes. Raise "
        "that ceiling in rest_payloads.h after reading what it costs in heap; a shorter "
        "display_name only postpones this");

    // And the ceiling refuses rather than truncates, leaving the caller's string alone: that
    // is what lets the handler answer 500 instead of a 200 with half a document.
    std::string refused = "untouched";
    TEST_ASSERT_FALSE(rest::buildDriversPayload(drivers, refused, json.size() - 1));
    TEST_ASSERT_EQUAL_STRING("untouched", refused.c_str());
}

/// The EWMA/min/max math behind poll_duration_*. Directly on Diagnostics: the numbers exist
/// to detect contention, so quietly wrong math would defeat the only reason the metric exists.
static void test_poll_duration_math() {
    Diagnostics d;

    // Before any sample: count 0, and the payload must omit the fields entirely (below).
    TEST_ASSERT_EQUAL_UINT32(0, d.snapshot().pollDurationCount);

    // First sample seeds everything, including the EWMA -- no drift up from a zero seed.
    d.recordPollDuration(400);
    auto s = d.snapshot();
    TEST_ASSERT_EQUAL_UINT32(1, s.pollDurationCount);
    TEST_ASSERT_EQUAL_UINT32(400, s.pollDurationLastMs);
    TEST_ASSERT_EQUAL_UINT32(400, s.pollDurationMinMs);
    TEST_ASSERT_EQUAL_UINT32(400, s.pollDurationMaxMs);
    TEST_ASSERT_EQUAL_UINT32(400, s.pollDurationEwmaMs);

    // A slower poll: max moves, min stays, ewma steps 1/8 of the gap: 400 + (720-400)/8 = 440.
    d.recordPollDuration(720);
    s = d.snapshot();
    TEST_ASSERT_EQUAL_UINT32(400, s.pollDurationMinMs);
    TEST_ASSERT_EQUAL_UINT32(720, s.pollDurationMaxMs);
    TEST_ASSERT_EQUAL_UINT32(440, s.pollDurationEwmaMs);

    // A faster poll must pull the EWMA DOWN -- the signed-intermediate case. A mock-speed
    // 0 ms sample is also a legal value, not a sentinel: 440 + (0-440)/8 = 385.
    d.recordPollDuration(0);
    s = d.snapshot();
    TEST_ASSERT_EQUAL_UINT32(0, s.pollDurationMinMs);
    TEST_ASSERT_EQUAL_UINT32(0, s.pollDurationLastMs);
    TEST_ASSERT_EQUAL_UINT32(385, s.pollDurationEwmaMs);
    TEST_ASSERT_EQUAL_UINT32(3, s.pollDurationCount);
}

// The diagnostics' last successful poll, like the state payload's: null until there was one.
static void test_diagnostics_last_successful_poll_is_null_until_the_first_success() {
    Diagnostics d;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), makeBridge(), json));
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["last_successful_poll_ms"].isNull());
    d.recordPollSuccess(1234);
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), makeBridge(), json));
    doc = parse(json);
    TEST_ASSERT_EQUAL_UINT64(1234, doc["last_successful_poll_ms"].as<uint64_t>());
}

/// Absent-not-zero on the wire: no fields before the first sample, all five after -- and a
/// 0 ms mock poll must still count as present.
static void test_poll_duration_payload_absent_until_sampled() {
    Diagnostics d;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), makeBridge(), json));
    auto doc = parse(json);
    TEST_ASSERT_FALSE(doc["poll_duration_count"].is<uint32_t>());
    TEST_ASSERT_FALSE(doc["poll_duration_ewma_ms"].is<uint32_t>());

    d.recordPollDuration(0);
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), makeBridge(), json));
    doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(1, doc["poll_duration_count"].as<uint32_t>());
    TEST_ASSERT_TRUE(doc["poll_duration_last_ms"].is<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(0, doc["poll_duration_max_ms"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(0, doc["poll_duration_ewma_ms"].as<uint32_t>());
}

/// Reset breadcrumbs (sixteen-byte variant): the logic that must never fabricate
/// a past. Garbage storage -- what RTC RAM holds after power loss -- must read as a clean
/// cold start, and a warm reset must report the previous life's heartbeat and firmware.
static void test_breadcrumbs_cold_then_warm() {
    breadcrumbs::Storage st;
    std::memset(&st, 0xA5, sizeof st);  // power-loss garbage

    auto rec = breadcrumbs::begin(st, 0x00001801);  // 0.24.1
    TEST_ASSERT_TRUE(rec.coldStart);
    TEST_ASSERT_EQUAL_UINT32(1, rec.bootCount);

    // This life runs 65 s; the heartbeat throttles to 1 Hz, so a second tick inside the
    // same second must not move it. Reported to the whole second, the rate it is written at.
    breadcrumbs::tick(st, 65400);
    breadcrumbs::tick(st, 65900);

    auto rec2 = breadcrumbs::begin(st, 0x00001802);  // the next boot runs 0.24.2
    TEST_ASSERT_FALSE(rec2.coldStart);
    TEST_ASSERT_EQUAL_UINT32(2, rec2.bootCount);
    TEST_ASSERT_EQUAL_UINT64(65000, rec2.previousUptimeMs);
    TEST_ASSERT_EQUAL_UINT32(0x00001801, rec2.previousFirmware);

    // And the record begin() left behind must itself survive a third boot: count keeps
    // climbing, and the previous firmware is now the one THIS boot wrote.
    auto rec3 = breadcrumbs::begin(st, 0x00001802);
    TEST_ASSERT_FALSE(rec3.coldStart);
    TEST_ASSERT_EQUAL_UINT32(3, rec3.bootCount);
    TEST_ASSERT_EQUAL_UINT64(0, rec3.previousUptimeMs);  // that life never ticked
    TEST_ASSERT_EQUAL_UINT32(0x00001802, rec3.previousFirmware);
}

/// The record exists to describe a bridge that had been up a long time, and as milliseconds in
/// a uint32 it would wrap at 49.7 days: the lives it is for would be misreported as a plausible
/// smaller number rather than as an error.
static void test_a_life_past_the_32_bit_millisecond_wrap_is_recorded_whole() {
    breadcrumbs::Storage st;
    std::memset(&st, 0, sizeof st);
    breadcrumbs::begin(st, 1);

    constexpr uint64_t kSixtyDaysMs = 60ULL * 86400ULL * 1000ULL;  // 5184000000, over 2^32
    breadcrumbs::tick(st, kSixtyDaysMs);

    const auto rec = breadcrumbs::begin(st, 1);
    TEST_ASSERT_FALSE(rec.coldStart);
    TEST_ASSERT_EQUAL_UINT64(kSixtyDaysMs, rec.previousUptimeMs);
}

/// "How far this life got" can only go up. esp_timer_get_time() does not run backwards, so
/// nothing in the firmware reaches this; tick() takes the clock as an argument, so the property
/// can be asserted directly.
static void test_the_heartbeat_never_moves_backwards() {
    breadcrumbs::Storage st;
    std::memset(&st, 0, sizeof st);
    breadcrumbs::begin(st, 1);

    breadcrumbs::tick(st, 9000);
    breadcrumbs::tick(st, 3000);  // a clock that went back must not rewrite the high-water mark

    const auto rec = breadcrumbs::begin(st, 1);
    TEST_ASSERT_FALSE(rec.coldStart);
    TEST_ASSERT_EQUAL_UINT64(9000, rec.previousUptimeMs);
}

/// The checksum a firmware from before the seconds field would have written: the same twelve
/// bytes, with no schema tag folded in. Spelled out rather than calling the current helper,
/// because it is the OTHER system's checksum -- if ours changes again, this must NOT follow it.
static uint32_t legacyStorageCrc(const breadcrumbs::Storage& st) {
    const auto* p   = reinterpret_cast<const uint8_t*>(&st);
    uint32_t    crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < offsetof(breadcrumbs::Storage, crc); ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

/// heartbeatUptimeSeconds replaced a millisecond field without changing the layout, so a record
/// left in RTC RAM by firmware from before the change would still checksum correctly and be read
/// back as warm -- multiplied by a thousand. RTC_NOINIT survives exactly the reset an OTA
/// performs.
///
/// Folding the schema tag into the CRC makes such a record fail validation instead. One cold
/// start is the price, and it is the correct outcome: those bytes cannot be interpreted.
static void test_a_record_written_under_the_millisecond_schema_reads_as_cold() {
    breadcrumbs::Storage st;
    std::memset(&st, 0, sizeof st);
    st.bootCount              = 7;
    st.runningFirmware        = 0x00001801;
    st.heartbeatUptimeSeconds = 259200000;  // three days, written by firmware that meant ms
    st.crc                    = legacyStorageCrc(st);

    const auto rec = breadcrumbs::begin(st, 0x00001802);

    TEST_ASSERT_TRUE_MESSAGE(rec.coldStart,
                             "a record whose fields mean something else is not a past");
    TEST_ASSERT_EQUAL_UINT64(0, rec.previousUptimeMs);  // not 259200000000
    TEST_ASSERT_EQUAL_UINT32(1, rec.bootCount);
}

/// One flipped bit must read as cold: a torn RTC write may never become an invented past.
static void test_breadcrumbs_corruption_reads_as_cold() {
    breadcrumbs::Storage st;
    std::memset(&st, 0, sizeof st);
    breadcrumbs::begin(st, 1);
    breadcrumbs::tick(st, 5000);
    st.heartbeatUptimeSeconds ^= 0x4;  // torn write, CRC now stale

    auto rec = breadcrumbs::begin(st, 1);
    TEST_ASSERT_TRUE(rec.coldStart);
    TEST_ASSERT_EQUAL_UINT32(1, rec.bootCount);
}

/// On the wire: absent when not wired (bootCount 0), null previous fields on a cold start,
/// values with a decoded firmware string on a warm one. The death reason is deliberately
/// NOT here -- it is the payload's existing reset_reason.
static void test_breadcrumbs_payload_shapes() {
    auto bridge = makeBridge();
    std::string json;
    Diagnostics d;

    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_FALSE(doc["boot_count"].is<uint32_t>());

    bridge.bootCount       = 1;
    bridge.breadcrumbsCold = true;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), bridge, json));
    doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(1, doc["boot_count"].as<uint32_t>());
    TEST_ASSERT_TRUE(doc["previous_uptime_ms"].isNull());
    TEST_ASSERT_TRUE(doc["previous_firmware"].isNull());

    bridge.bootCount        = 4;
    bridge.breadcrumbsCold  = false;
    bridge.previousUptimeMs = 65000;
    bridge.previousFirmware = 0x00001801;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), bridge, json));
    doc = parse(json);
    TEST_ASSERT_EQUAL_UINT64(65000, doc["previous_uptime_ms"].as<uint64_t>());
    TEST_ASSERT_EQUAL_STRING("0.24.1", doc["previous_firmware"]);

    // And the payload must carry a value past 2^32 without narrowing it on the way out: the
    // field is milliseconds and the storage behind it reaches 136 years, so the JSON is the
    // last place that could still wrap it at 49.7 days.
    bridge.previousUptimeMs = 60ULL * 86400ULL * 1000ULL;  // 5184000000
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), bridge, json));
    TEST_ASSERT_EQUAL_UINT64(5184000000ULL, parse(json)["previous_uptime_ms"].as<uint64_t>());
    bridge.previousUptimeMs = 65000;

    // A version whose three components are all DIFFERENT and all nonzero. Every firmware
    // shipped so far is 0.x, so the assertion above would hold just as well if the major were
    // decoded from the wrong byte.
    bridge.previousFirmware = 0x00010203;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(d.snapshot(), bridge, json));
    doc = parse(json);
    TEST_ASSERT_EQUAL_STRING("1.2.3", doc["previous_firmware"]);
}

static void test_diagnostics_payload_has_no_secrets() {
    Rig r;
    r.poll();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), makeBridge(), json));
    TEST_ASSERT_TRUE(json.find("password") == std::string::npos);
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(1, doc["poll_success_total"].as<uint32_t>());
    TEST_ASSERT_EQUAL_STRING("Waveshare ESP32-S3-RS485-CAN", doc["board"]);
}

static void test_diagnostics_report_stack_marks_and_fragmentation() {
    Rig r;
    r.diagnostics.recordRs485StackFree(2500);
    r.diagnostics.recordLoopStackFree(4100);
    auto bridge              = makeBridge();
    bridge.maxAllocHeapBytes = 65536;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(2500, doc["rs485_stack_free_bytes"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(4100, doc["loop_stack_free_bytes"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(65536, doc["max_alloc_heap_bytes"].as<uint32_t>());
}

// The three heap figures are MALLOC_CAP_INTERNAL and exclude PSRAM, so without these two an
// 8 MB board would look like ~300 KB of RAM, and a board whose PSRAM never trained would look
// identical to one where it worked.
static void test_psram_is_reported_when_the_board_has_it() {
    Rig  r;
    auto bridge            = makeBridge();
    bridge.psramSizeBytes  = 8 * 1024 * 1024;
    bridge.psramFreeBytes  = 7 * 1024 * 1024;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(8388608, doc["psram_size_bytes"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(7340032, doc["psram_free_bytes"].as<uint32_t>());
}

// Null, not 0. Zero free is a real reading on a board that HAS PSRAM and has exhausted it;
// collapsing that onto "no PSRAM fitted" would hide the more alarming of the two.
static void test_psram_is_null_on_a_board_without_it() {
    Rig  r;
    auto bridge           = makeBridge();
    bridge.psramSizeBytes = 0;  // Relay-6CH: ESP32-S3-WROOM-1U-N8, no PSRAM
    bridge.psramFreeBytes = 0;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["psram_size_bytes"].isNull());
    TEST_ASSERT_TRUE(doc["psram_free_bytes"].isNull());
}

// Read back from the driver, not echoed from the request: setSleep(false) is what the firmware
// asks for, and a radio that dozes anyway holds every inbound frame until the next DTIM.
static void test_wifi_power_save_is_reported_when_read() {
    Rig  r;
    auto bridge          = makeBridge();
    bridge.wifiPowerSave = "min_modem";
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_STRING("min_modem", doc["wifi_power_save"].as<const char*>());
}

// Before the WiFi driver is up there is no mode to read; absent, not a guessed "none".
static void test_wifi_power_save_is_absent_before_the_driver_is_up() {
    Rig  r;
    auto bridge = makeBridge();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["wifi_power_save"].isNull());
}

// publish() returning 0 (link down, or the client's outbox out of memory) must be counted,
// or a message that never left looks exactly like one that did. A wedged client reports
// connected the whole time, so mqtt_connected alone is not enough.
static void test_mqtt_publish_failures_are_counted_and_published() {
    Rig r;
    r.diagnostics.recordMqttPublishFailure();
    r.diagnostics.recordMqttPublishFailure();
    r.diagnostics.recordMqttPublishFailure();

    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), makeBridge(), json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(3, doc["mqtt_publish_failure_total"].as<uint32_t>());
}

// The coredump tests pin the reporting, not the reading: the esp_core_dump_* calls are
// ESP32-only and the summary reaches the builder as a plain struct.
static void test_coredump_is_reported_when_one_is_stored() {
    Rig  r;
    auto bridge            = makeBridge();
    bridge.coredumpPresent = true;
    bridge.coredumpTask    = "rs485";
    bridge.coredumpPc      = 0x42011AF0;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["coredump_present"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("rs485", doc["coredump_task"].as<const char*>());
    TEST_ASSERT_EQUAL_UINT32(0x42011AF0u, doc["coredump_pc"].as<uint32_t>());
}

// Task "" at PC 0 is not a fact about anything, and coredump_present already carries the whole
// message. Null keeps a dashboard from rendering a crash that did not happen.
static void test_coredump_details_are_null_when_none_is_stored() {
    Rig  r;
    auto bridge            = makeBridge();
    bridge.coredumpPresent = false;
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_FALSE(doc["coredump_present"].as<bool>());
    TEST_ASSERT_TRUE(doc["coredump_task"].isNull());
    TEST_ASSERT_TRUE(doc["coredump_pc"].isNull());
}

static void test_a_crash_reports_why_and_where_without_an_elf() {
    Rig  r;
    auto bridge               = makeBridge();
    bridge.coredumpPresent    = true;
    bridge.coredumpTask       = "loopTask";
    bridge.coredumpPc         = 0x4037DAA9;
    bridge.coredumpCause      = 28;  // EXCCAUSE_LOAD_PROHIBITED
    bridge.coredumpFaultAddress = 0x00000000;
    bridge.coredumpCauseKnown = true;
    bridge.coredumpBacktrace  = {0x42011AF0, 0x42010C34, 0x4200FE18};

    // Cause and fault address say "null dereference on a load" without decoding a single
    // symbol. The single PC this dump also carries is where the PANIC HANDLER was running:
    // decoding it landed in the IDF's cache code and explained nothing.
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(28, doc["coredump_cause"].as<uint32_t>());
    TEST_ASSERT_EQUAL_STRING("LoadProhibited", doc["coredump_cause_name"].as<const char*>());
    TEST_ASSERT_EQUAL_UINT32(0, doc["coredump_fault_address"].as<uint32_t>());
    TEST_ASSERT_EQUAL_UINT32(3, doc["coredump_backtrace"].size());
    TEST_ASSERT_EQUAL_UINT32(0x42011AF0, doc["coredump_backtrace"][0].as<uint32_t>());
}

// The cause table answers both questions (the name, and whether a faulting address means
// anything) from one table, so the two cannot drift apart. It sits outside the ESP32-only
// block so host tests can reach it.
static void test_the_cause_table_answers_both_questions_consistently() {
    // Named and carrying an address: the load and store faults.
    TEST_ASSERT_EQUAL_STRING("LoadProhibited", diag::exceptionCauseName(28));
    TEST_ASSERT_TRUE(diag::causeHasFaultAddress(28));
    TEST_ASSERT_EQUAL_STRING("StoreProhibited", diag::exceptionCauseName(29));
    TEST_ASSERT_TRUE(diag::causeHasFaultAddress(29));
    TEST_ASSERT_EQUAL_STRING("UnalignedLoadStore", diag::exceptionCauseName(9));
    TEST_ASSERT_TRUE(diag::causeHasFaultAddress(9));

    // Named, but no address is involved: nothing was being addressed.
    TEST_ASSERT_EQUAL_STRING("DivideByZero", diag::exceptionCauseName(6));
    TEST_ASSERT_FALSE(diag::causeHasFaultAddress(6));
    TEST_ASSERT_EQUAL_STRING("IllegalInstruction", diag::exceptionCauseName(0));
    TEST_ASSERT_FALSE(diag::causeHasFaultAddress(0));

    // Unknown to the table: no name, and certainly no address to claim.
    TEST_ASSERT_NULL(diag::exceptionCauseName(61));
    TEST_ASSERT_FALSE(diag::causeHasFaultAddress(61));
}

// A zero cause is reported as no cause. 0 is EXCCAUSE_ILLEGAL, but a real dump arrived with
// cause 0, vaddr 0 and a fault PC of 0x4037DAA9, inside the chip's ROM. An illegal instruction
// in Espressif's own ROM does not happen; an abort, a failed assert or a watchdog walking out
// through the panic handler does, and every one of those leaves the whole ex_info zeroed.
//
// The trade: a genuine illegal instruction now goes unnamed. Naming an abort after a fault it
// did not have is worse, and inventing a reading is the one thing this project does not do.
static void test_a_zero_cause_is_reported_as_no_cause() {
    Rig  r;
    auto bridge                 = makeBridge();
    bridge.coredumpPresent      = true;
    bridge.coredumpTask         = "loopTask";
    bridge.coredumpCause        = 0;
    bridge.coredumpFaultAddress = 0;
    bridge.coredumpCauseKnown   = false;  // what the reader now decides for a zero cause

    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["coredump_present"].as<bool>());
    TEST_ASSERT_TRUE(doc["coredump_cause"].isNull());
    TEST_ASSERT_TRUE(doc["coredump_cause_name"].isNull());
    TEST_ASSERT_TRUE(doc["coredump_fault_address"].isNull());
}

// A faulting address belongs to a fault that HAS one. exc_vaddr is what a load or a store
// reached for; on a divide-by-zero it is leftover, and a 0 there reads exactly like a null
// dereference without being one.
static void test_a_fault_address_is_only_reported_where_it_means_something() {
    Rig  r;
    auto withAddress                 = makeBridge();
    withAddress.coredumpPresent      = true;
    withAddress.coredumpCause        = 28;  // LoadProhibited: vaddr is the address it read
    withAddress.coredumpFaultAddress = 0x0000002C;
    withAddress.coredumpCauseKnown   = true;
    withAddress.coredumpFaultAddressKnown = true;

    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), withAddress, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(0x2C, doc["coredump_fault_address"].as<uint32_t>());

    auto without                 = makeBridge();
    without.coredumpPresent      = true;
    without.coredumpCause        = 6;  // DivideByZero: no address is involved
    without.coredumpFaultAddress = 0;
    without.coredumpCauseKnown   = true;
    without.coredumpFaultAddressKnown = false;

    std::string json2;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), without, json2));
    auto doc2 = parse(json2);
    // The cause survives; only the address that does not apply is withheld.
    TEST_ASSERT_EQUAL_STRING("DivideByZero", doc2["coredump_cause_name"].as<const char*>());
    TEST_ASSERT_TRUE(doc2["coredump_fault_address"].isNull());
}

// A dump whose summary could not be parsed still says present: the ELF is retrievable with the
// host tool even when the on-device summariser cannot read it.
static void test_a_dump_without_extra_info_reports_null_not_zero() {
    Rig  r;
    auto bridge               = makeBridge();
    bridge.coredumpPresent    = true;
    bridge.coredumpTask       = "loopTask";
    bridge.coredumpCauseKnown = false;  // the dump could not be summarised that far

    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["coredump_present"].as<bool>());
    TEST_ASSERT_TRUE(doc["coredump_cause"].isNull());
    TEST_ASSERT_TRUE(doc["coredump_cause_name"].isNull());
    TEST_ASSERT_TRUE(doc["coredump_fault_address"].isNull());
    TEST_ASSERT_TRUE(doc["coredump_backtrace"].isNull());
}

static void test_an_unknown_cause_keeps_its_number() {
    Rig  r;
    auto bridge               = makeBridge();
    bridge.coredumpPresent    = true;
    bridge.coredumpCause      = 61;  // not in the table, and not going to be
    bridge.coredumpCauseKnown = true;

    // The name is null and the number survives: a cause this table does not know is still worth
    // reporting to someone holding the Xtensa manual.
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_EQUAL_UINT32(61, doc["coredump_cause"].as<uint32_t>());
    TEST_ASSERT_TRUE(doc["coredump_cause_name"].isNull());
}

static void test_a_nameless_coredump_still_reports_present() {
    Rig  r;
    auto bridge            = makeBridge();
    bridge.coredumpPresent = true;
    bridge.coredumpTask    = "";
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(r.diagnostics.snapshot(), bridge, json));
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["coredump_present"].as<bool>());
    TEST_ASSERT_TRUE(doc["coredump_task"].isNull());
}

static void test_stack_marks_are_null_before_the_first_sample() {
    // 0 would read as an exhausted stack to any alerting rule; before the tasks have
    // sampled themselves the answer is "unknown".
    std::string json;
    TEST_ASSERT_TRUE(rest::buildDiagnosticsPayload(DiagnosticsSnapshot{}, makeBridge(), json));
    TEST_ASSERT_TRUE(json.find("rs485_stack_free_bytes") != std::string::npos);
    TEST_ASSERT_TRUE(json.find("loop_stack_free_bytes") != std::string::npos);
    auto doc = parse(json);
    TEST_ASSERT_TRUE(doc["rs485_stack_free_bytes"].isNull());
    TEST_ASSERT_TRUE(doc["loop_stack_free_bytes"].isNull());
}

static void test_oversized_response_is_refused() {
    Rig        r;
    const auto state = r.poll();
    std::string json = "untouched";
    TEST_ASSERT_FALSE(rest::buildStatusPayload(state, "eversolar_legacy", makeBridge(),
                                               r.diagnostics.snapshot(), nullptr, g_now, {}, json, 50));
    TEST_ASSERT_EQUAL_STRING("untouched", json.c_str());
}

// --- Prometheus ------------------------------------------------------------------------------

/// One device passed to buildMetrics. The id is what lands in the `device` label, so the
/// assertions read the same shape a scraper sees.
static std::string metricsOf(const DeviceState& state, const BridgeInfo& bridge,
                             const DiagnosticsSnapshot& diagnostics,
                             const char* id = "eversolar_legacy") {
    return prometheus::buildMetrics({{id, &state}}, bridge, diagnostics);
}

static void test_prometheus_stack_and_fragmentation_gauges() {
    Rig        r;
    const auto state = r.poll();
    // Unsampled stack marks: the gauges are omitted entirely, like the RSSI gauge.
    auto text = metricsOf(state, makeBridge(), r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("rs485_stack_free_bytes") == std::string::npos);
    TEST_ASSERT_TRUE(text.find("loop_stack_free_bytes") == std::string::npos);

    r.diagnostics.recordRs485StackFree(2500);
    r.diagnostics.recordLoopStackFree(4100);
    auto bridge              = makeBridge();
    bridge.maxAllocHeapBytes = 65536;
    text = metricsOf(state, bridge, r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_rs485_stack_free_bytes 2500\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_loop_stack_free_bytes 4100\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_max_alloc_heap_bytes 65536\n") != std::string::npos);
}

// A counter, so 0 is emitted from the start: a rate() rule needs the series to exist before
// the first failure, not to appear at the moment things go wrong.
static void test_prometheus_exports_the_publish_failure_counter() {
    Rig        r;
    const auto state = r.poll();
    auto       text  = metricsOf(state, makeBridge(), r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_mqtt_publish_failures_total 0\n") != std::string::npos);

    r.diagnostics.recordMqttPublishFailure();
    text = metricsOf(state, makeBridge(), r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_mqtt_publish_failures_total 1\n") != std::string::npos);
}

// 0 is a fact here ("no crash stored"), not a missing sample, so unlike the PSRAM gauges this
// one is always emitted: it is the series an alert rule watches for going to 1.
static void test_prometheus_always_reports_the_coredump_flag() {
    Rig        r;
    const auto state = r.poll();

    auto clean = makeBridge();
    clean.coredumpPresent = false;
    auto text = metricsOf(state, clean, r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_coredump_present 0\n") != std::string::npos);

    auto crashed = makeBridge();
    crashed.coredumpPresent = true;
    text = metricsOf(state, crashed, r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_coredump_present 1\n") != std::string::npos);
}

// Omitted rather than zero on a board with no PSRAM, like the RSSI and stack gauges: a flat 0
// would read as exhaustion to an alerting rule.
static void test_prometheus_reports_psram_only_when_present() {
    Rig        r;
    const auto state = r.poll();

    auto without = makeBridge();
    without.psramSizeBytes = 0;
    auto text = metricsOf(state, without, r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_psram_size_bytes") == std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_psram_free_bytes") == std::string::npos);

    auto with_ = makeBridge();
    with_.psramSizeBytes = 8388608;
    with_.psramFreeBytes = 7340032;
    text = metricsOf(state, with_, r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_psram_size_bytes 8388608\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_psram_free_bytes 7340032\n") != std::string::npos);
}

static void test_prometheus_exports_current_readings() {
    Rig        r;
    const auto state = r.poll();
    const auto text  = metricsOf(state, makeBridge(), r.diagnostics.snapshot());

    TEST_ASSERT_TRUE(text.find("heliograph_inverter_online{device=\"eversolar_legacy\"} 1\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_inverter_ac_power_watts{device=\"eversolar_legacy\"} 1842.000\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_poll_success_total 1\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_wifi_rssi_dbm -57\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_uptime_seconds 86400\n") != std::string::npos);
}

static void test_prometheus_omits_unknown_rather_than_exporting_zero() {
    // A missing sample is handled correctly by Prometheus; a 0 would be averaged into the
    // graph as a real reading.
    Rig r;
    DeviceContext ctx(r.driver, r.store, r.diagnostics, clockFn);
    ctx.pollOnce();
    r.device.offline = true;
    for (int i = 0; i < 10; ++i) {
        g_now += 10000;
        ctx.pollOnce();
    }
    const auto text =
        metricsOf(*r.store.snapshot(), makeBridge(), r.diagnostics.snapshot());

    TEST_ASSERT_TRUE(text.find("heliograph_inverter_ac_power_watts") == std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_inverter_online{device=\"eversolar_legacy\"} 0\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_data_stale{device=\"eversolar_legacy\"} 1\n") != std::string::npos);
    // Counters still work while the inverter is away.
    TEST_ASSERT_TRUE(text.find("heliograph_poll_failure_total 10\n") != std::string::npos);
}

// A board without relays must not export relay series at all -- the same absent-not-zero rule
// the measurements follow. A permanent "heliograph_relay_energised 0" on a monitoring-only
// bridge would invite a dashboard panel for hardware that is not there.
static void test_prometheus_omits_relays_on_a_board_without_them() {
    Rig r;
    DeviceContext ctx(r.driver, r.store, r.diagnostics, clockFn);
    ctx.pollOnce();
    BridgeInfo b = makeBridge();  // relayCount stays 0
    const auto text = metricsOf(*r.store.snapshot(), b, r.diagnostics.snapshot());

    TEST_ASSERT_TRUE(text.find("heliograph_relay_energised") == std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_relays_enabled") == std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_drm_mode") == std::string::npos);
}

static void test_prometheus_exports_relay_and_drm_state() {
    Rig r;
    DeviceContext ctx(r.driver, r.store, r.diagnostics, clockFn);
    ctx.pollOnce();
    BridgeInfo b   = makeBridge();
    b.relayCount   = 3;
    b.relaysEnabled = true;
    b.relayMask    = 0b010;  // only relay index 1 energised
    b.relayRoles   = {"drm0", "drm5", "none"};
    const auto text = metricsOf(*r.store.snapshot(), b, r.diagnostics.snapshot());

    TEST_ASSERT_TRUE(text.find("heliograph_relays_enabled 1\n") != std::string::npos);
    // Labels carry the SAME 0-based index as the MQTT topic and the REST route.
    TEST_ASSERT_TRUE(text.find("heliograph_relay_energised{relay=\"0\"} 0\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_relay_energised{relay=\"1\"} 1\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_relay_energised{relay=\"2\"} 0\n") != std::string::npos);
    // Exactly relay 1 is on, and relay 1 carries the drm5 role, so that is the active mode.
    TEST_ASSERT_TRUE(text.find("heliograph_drm_mode{mode=\"drm5\"} 1\n") != std::string::npos);
}

// A metric family with labels carries exactly ONE HELP and ONE TYPE line, however many series
// it has. Repeating them per series is a parse error in strict Prometheus parsers, and it is
// the natural mistake to make when a later edit moves the header inside the loop -- at which
// point scraping breaks in the field while every other test here still passes.
static void test_prometheus_labelled_family_declares_help_once() {
    Rig r;
    DeviceContext ctx(r.driver, r.store, r.diagnostics, clockFn);
    ctx.pollOnce();
    BridgeInfo b = makeBridge();
    b.relayCount = 6;
    b.relayMask  = 0b101010;
    const auto text = metricsOf(*r.store.snapshot(), b, r.diagnostics.snapshot());

    auto count = [&text](const std::string& needle) {
        size_t n = 0;
        for (size_t at = text.find(needle); at != std::string::npos;
             at        = text.find(needle, at + needle.size())) {
            ++n;
        }
        return n;
    };
    TEST_ASSERT_EQUAL_size_t(1, count("# HELP heliograph_relay_energised"));
    TEST_ASSERT_EQUAL_size_t(1, count("# TYPE heliograph_relay_energised"));
    TEST_ASSERT_EQUAL_size_t(6, count("heliograph_relay_energised{relay="));
}

// Relays present but no DRM roles configured: the switches are reportable, the mode is not.
// Inventing "normal" would claim a curtailment model the operator never set up.
static void test_prometheus_omits_drm_mode_without_roles() {
    Rig r;
    DeviceContext ctx(r.driver, r.store, r.diagnostics, clockFn);
    ctx.pollOnce();
    BridgeInfo b = makeBridge();
    b.relayCount = 2;
    b.relayRoles = {"none", "none"};
    const auto text = metricsOf(*r.store.snapshot(), b, r.diagnostics.snapshot());

    TEST_ASSERT_TRUE(text.find("heliograph_relay_energised{relay=\"0\"}") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_drm_mode") == std::string::npos);
}

// A clock that has never synced must not export a 1970 timestamp: any "last sync was long ago"
// rule would then fire forever on a device that simply has no clock yet.
static void test_prometheus_omits_ntp_timestamp_until_synced() {
    Rig r;
    DeviceContext ctx(r.driver, r.store, r.diagnostics, clockFn);
    ctx.pollOnce();

    BridgeInfo unsynced = makeBridge();
    const auto before =
        metricsOf(*r.store.snapshot(), unsynced, r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(before.find("heliograph_time_synced 0\n") != std::string::npos);
    TEST_ASSERT_TRUE(before.find("heliograph_ntp_last_sync_timestamp_seconds") ==
                     std::string::npos);

    BridgeInfo synced      = makeBridge();
    synced.timeSynced      = true;
    synced.lastNtpSyncEpoch = 1753000000;
    const auto after =
        metricsOf(*r.store.snapshot(), synced, r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(after.find("heliograph_time_synced 1\n") != std::string::npos);
    TEST_ASSERT_TRUE(after.find("heliograph_ntp_last_sync_timestamp_seconds 1753000000\n") !=
                     std::string::npos);
}

static void test_prometheus_has_no_high_cardinality_labels() {
    Rig        r;
    const auto state = r.poll();
    const auto text  = metricsOf(state, makeBridge(), r.diagnostics.snapshot());

    // The serial number must never become a label: cardinality explodes across a fleet.
    TEST_ASSERT_TRUE(text.find(fx::kExpectedSerial) == std::string::npos);
}

static void test_prometheus_naming_conventions() {
    Rig        r;
    const auto state = r.poll();
    const auto text  = metricsOf(state, makeBridge(), r.diagnostics.snapshot());

    // Counters end in _total and are typed as counters; gauges are typed as gauges.
    TEST_ASSERT_TRUE(text.find("# TYPE heliograph_poll_success_total counter") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("# TYPE heliograph_inverter_ac_power_watts gauge") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("# HELP heliograph_uptime_seconds") != std::string::npos);
    // No uppercase in metric names.
    for (size_t i = 0; i < text.size(); ++i) {
        if (text.compare(i, 12, "heliograph_") == 0) {
            size_t j = i;
            while (j < text.size() && (isalnum(text[j]) || text[j] == '_')) {
                TEST_ASSERT_FALSE(isupper(text[j]));
                ++j;
            }
        }
    }
}

// --- Prometheus with more than one inverter ---------------------------------------------
//
// Every inverter series carries a `device` label, the first one included. The alternative --
// leaving device 1 unlabelled for back-compatibility, the way MQTT keeps its bridge-scoped
// topics -- would have made `sum by (device)` produce a blank label forever.

static void test_every_inverter_series_carries_its_device_label() {
    Rig r1;
    Rig r2;
    const auto a = r1.poll();
    const auto b = r2.poll();
    const auto text =
        prometheus::buildMetrics({{"modbus_profile-1", &a}, {"modbus_profile-2", &b}},
                                 makeBridge(), r1.diagnostics.snapshot());

    TEST_ASSERT_TRUE(text.find("heliograph_inverter_ac_power_watts{device=\"modbus_profile-1\"} "
                               "1842.000\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_inverter_ac_power_watts{device=\"modbus_profile-2\"} "
                               "1842.000\n") != std::string::npos);
    // Bridge-wide series stay unlabelled: the counters live in one Diagnostics for the bus.
    TEST_ASSERT_TRUE(text.find("heliograph_uptime_seconds 86400\n") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_uptime_seconds{") == std::string::npos);
}

// HELP and TYPE appear once per metric family, whatever the device count. Repeating them per
// series is a parse error in strict parsers; the relay family has the same rule, see
// test_prometheus_labelled_family_declares_help_once.
static void test_help_and_type_appear_once_per_family_across_devices() {
    Rig r1;
    Rig r2;
    const auto a = r1.poll();
    const auto b = r2.poll();
    const auto text =
        prometheus::buildMetrics({{"modbus_profile-1", &a}, {"modbus_profile-2", &b}},
                                 makeBridge(), r1.diagnostics.snapshot());

    const std::string help = "# HELP heliograph_inverter_ac_power_watts";
    size_t            count = 0;
    for (size_t at = text.find(help); at != std::string::npos; at = text.find(help, at + 1)) {
        ++count;
    }
    TEST_ASSERT_EQUAL_UINT32(1, count);
}

// A family no device reports is absent entirely -- not a bare HELP/TYPE header with no series
// under it, which is what a lazily-written header exists to prevent.
static void test_a_family_no_device_reports_has_no_header() {
    Rig r;
    DeviceContext ctx(r.driver, r.store, r.diagnostics, clockFn);
    ctx.pollOnce();
    r.device.offline = true;
    for (int i = 0; i < 10; ++i) {
        g_now += 10000;
        ctx.pollOnce();
    }
    const auto text = metricsOf(*r.store.snapshot(), makeBridge(), r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("# HELP heliograph_inverter_ac_power_watts") == std::string::npos);
    TEST_ASSERT_TRUE(text.find("# TYPE heliograph_inverter_ac_power_watts") == std::string::npos);
}

// --- Modbus TCP unit ids --------------------------------------------------------------------
//
// One unit id per inverter, consecutively from modbus.unit_id: the Modbus specification's Unit
// Identifier is exactly the field for addressing a device behind a gateway, so a client needs
// no vendor-specific arithmetic. Device 1 keeps the configured base unit id.

static modbus::ModbusServerConfig serverConfig(uint8_t base, uint8_t devices,
                                               uint8_t diagnostics = 250) {
    modbus::ModbusServerConfig cfg;
    cfg.inverterUnitId    = base;
    cfg.diagnosticsUnitId = diagnostics;
    cfg.deviceCount       = devices;
    return cfg;
}

static void test_each_device_gets_the_next_unit_id() {
    modbus::ModbusTcpServer server(serverConfig(1, 3));
    TEST_ASSERT_EQUAL_UINT8(3, server.servedDevices());
    TEST_ASSERT_EQUAL_UINT8(1, server.unitIdFor(0));
    TEST_ASSERT_EQUAL_UINT8(2, server.unitIdFor(1));
    TEST_ASSERT_EQUAL_UINT8(3, server.unitIdFor(2));
    TEST_ASSERT_EQUAL_UINT8(0, server.unitIdFor(3));  // not served
}

// A single-inverter bridge is served at exactly the configured unit id, whatever the base.
static void test_one_device_is_unchanged_at_the_configured_unit_id() {
    modbus::ModbusTcpServer server(serverConfig(7, 1));
    TEST_ASSERT_EQUAL_UINT8(1, server.servedDevices());
    TEST_ASSERT_EQUAL_UINT8(7, server.unitIdFor(0));
}

// The run has to be unbroken: a client derives device N's unit id by adding, so skipping a
// taken id and carrying on would leave a hole nothing can express. It stops instead, and
// main() logs how many were dropped.
static void test_the_run_stops_at_the_diagnostics_unit() {
    modbus::ModbusTcpServer server(serverConfig(8, 4, 10));
    TEST_ASSERT_EQUAL_UINT8(2, server.servedDevices());  // 8, 9; 10 is the diagnostics unit
    TEST_ASSERT_EQUAL_UINT8(0, server.unitIdFor(2));
}

// The routing itself, not just the arithmetic: "unit base+i returns device i" is checked
// through readUnit(), because the worker that serves it is inside #if defined(ESP32) and would
// otherwise need a real Modbus client on real hardware.
static void test_each_unit_id_reads_its_own_devices_registers() {
    modbus::ModbusTcpServer server(serverConfig(1, 3));
    Rig                     r;
    DeviceState             a = r.poll();
    DeviceState             b = a;
    DeviceState             c = a;
    // Distinct AC power per device, so a wrong map is visible rather than plausible.
    b.measurements.set(measurement_id::kAcPowerTotal, 100.0, g_now);
    c.measurements.set(measurement_id::kAcPowerTotal, 200.0, g_now);
    server.refresh({&a, &b, &c}, makeBridge(), r.diagnostics.snapshot(), g_now);

    const auto watts = [&server](uint8_t unit) {
        uint16_t raw[2] = {0, 0};
        TEST_ASSERT_TRUE(server.readUnit(unit, modbus::reg::kAcPowerTotal, 2, raw));
        const uint32_t bits = (static_cast<uint32_t>(raw[0]) << 16) | raw[1];
        float          f    = 0.0f;
        std::memcpy(&f, &bits, sizeof(f));
        return f;
    };
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 1842.0f, watts(1));
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 100.0f, watts(2));
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 200.0f, watts(3));
    // The diagnostics unit reads device 1.
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 1842.0f, watts(250));
}

// A client with no unit-id field of its own sends 0 or 255. Both read device 1, so a
// configuration copied from a single-inverter example works instead of erroring.
static void test_unit_zero_and_255_read_the_first_device() {
    modbus::ModbusTcpServer server(serverConfig(1, 2));
    TEST_ASSERT_EQUAL_UINT32(0, server.mapIndexFor(0));
    TEST_ASSERT_EQUAL_UINT32(0, server.mapIndexFor(255));
    TEST_ASSERT_EQUAL_UINT32(0, server.mapIndexFor(250));  // diagnostics, unchanged
    TEST_ASSERT_EQUAL_UINT32(1, server.mapIndexFor(2));
}

// A unit below the base has no map at all rather than falling back to device 1 -- silently
// serving inverter 1 to a client that asked for something else is the failure to avoid.
static void test_a_unit_below_the_base_has_no_map() {
    modbus::ModbusTcpServer server(serverConfig(10, 2));
    TEST_ASSERT_EQUAL_UINT32(modbus::ModbusTcpServer::kNoMap, server.mapIndexFor(9));
    uint16_t raw[2] = {0, 0};
    TEST_ASSERT_FALSE(server.readUnit(9, modbus::reg::kAcPowerTotal, 2, raw));
    TEST_ASSERT_FALSE(server.readUnit(12, modbus::reg::kAcPowerTotal, 2, raw));  // past the run
}

// A configured device that did not start keeps its unit id, and that unit reports nothing
// rather than the next inverter's readings. This is the whole reason the ids are keyed on the
// configuration: skipping it would move every later inverter down one.
static void test_a_slot_with_no_device_answers_with_no_readings() {
    modbus::ModbusTcpServer server(serverConfig(1, 3));
    Rig                     r;
    const DeviceState       a = r.poll();
    DeviceState             c = a;
    c.measurements.set(measurement_id::kAcPowerTotal, 200.0, g_now);
    // Device 2 did not start.
    server.refresh({&a, nullptr, &c}, makeBridge(), r.diagnostics.snapshot(), g_now);

    uint16_t raw[2] = {0, 0};
    TEST_ASSERT_TRUE(server.readUnit(2, modbus::reg::kAcPowerTotal, 2, raw));
    const uint32_t bits = (static_cast<uint32_t>(raw[0]) << 16) | raw[1];
    float          f    = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    TEST_ASSERT_TRUE_MESSAGE(std::isnan(f), "an unstarted slot must not serve a reading");
    TEST_ASSERT_TRUE(server.readUnit(3, modbus::reg::kAcPowerTotal, 2, raw));
    const uint32_t bits3 = (static_cast<uint32_t>(raw[0]) << 16) | raw[1];
    std::memcpy(&f, &bits3, sizeof(f));
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 200.0f, f);  // device 3 did NOT move down to unit 2
}

// One map per served device -- not one per possible device. 900 registers is 1.8 KB apiece, so
// reserving eight on a one-inverter bridge would be 14 KB of heap for nothing.
static void test_maps_are_allocated_per_served_device() {
    modbus::ModbusTcpServer three(serverConfig(1, 3));
    TEST_ASSERT_EQUAL_UINT32(3, three.registerMapCount());
    modbus::ModbusTcpServer one(serverConfig(1, 1));
    TEST_ASSERT_EQUAL_UINT32(1, one.registerMapCount());
}

// ...but never zero. The diagnostics unit reads map 0, and a bridge with nothing polling is
// exactly when someone scrapes it for uptime and heap, so refusing that read would be a
// regression.
static void test_the_diagnostics_unit_keeps_a_map_when_no_inverter_started() {
    modbus::ModbusTcpServer server(serverConfig(1, 0));
    TEST_ASSERT_EQUAL_UINT8(0, server.servedDevices());
    TEST_ASSERT_EQUAL_UINT32(1, server.registerMapCount());
}

// Re-applying a configuration replaces the maps rather than accumulating them.
static void test_reconfiguring_does_not_accumulate_maps() {
    modbus::ModbusTcpServer server(serverConfig(1, 3));
    TEST_ASSERT_TRUE(server.setConfig(serverConfig(1, 2)));
    TEST_ASSERT_EQUAL_UINT32(2, server.registerMapCount());
    TEST_ASSERT_EQUAL_UINT8(2, server.servedDevices());
}

static void test_the_run_stops_at_the_last_valid_slave_address() {
    // 247 is the last valid Modbus slave address; 248 and up are reserved.
    modbus::ModbusTcpServer server(serverConfig(246, 4, 10));
    TEST_ASSERT_EQUAL_UINT8(2, server.servedDevices());  // 246, 247
}

static void test_prometheus_build_info_carries_the_version() {
    Rig        r;
    const auto state = r.poll();
    const auto text  = metricsOf(state, makeBridge(), r.diagnostics.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_build_info{device=\"eversolar_legacy\",version=\"0.1.0\",driver=\"eversolar_legacy\"") !=
                     std::string::npos);
}

static void test_the_mock_hybrid_also_exports() {
    mock::MockDriver driver(clockFn, mock::MockOptions{});
    StateStore       store;
    Diagnostics      diag;
    g_now = 12ULL * 60 * 60 * 1000;
    DeviceContext ctx(driver, store, diag, clockFn);
    ctx.pollOnce();

    const auto text = metricsOf(*store.snapshot(), makeBridge(), diag.snapshot());
    TEST_ASSERT_TRUE(text.find("heliograph_inverter_ac_power_watts") != std::string::npos);
    TEST_ASSERT_TRUE(text.find("heliograph_build_info{device=\"eversolar_legacy\",version=\"0.1.0\",driver=\"mock_inverter\"") !=
                     std::string::npos);
}

// ---------------------------------------------------------------------------------------
// The register reader: query rules, the handover to the bus task, and the payload.
// ---------------------------------------------------------------------------------------

static std::optional<rest::ApiError> parseRead(const Query& q, RegisterReadRequest& out) {
    return rest::parseRegisterReadRequest(queryOf(q), out);
}

static void test_a_register_read_needs_only_an_address() {
    RegisterReadRequest r;
    TEST_ASSERT_FALSE(parseRead({{"address", "500"}}, r).has_value());
    TEST_ASSERT_EQUAL_UINT8(1, r.unitId);
    TEST_ASSERT_EQUAL_UINT8(modbus::kReadHoldingRegisters, r.functionCode);
    TEST_ASSERT_EQUAL_UINT16(500, r.start);
    TEST_ASSERT_EQUAL_UINT16(1, r.count);
}

static void test_a_register_read_takes_unit_space_and_count() {
    RegisterReadRequest r;
    TEST_ASSERT_FALSE(
        parseRead({{"unit", "3"}, {"space", "input"}, {"address", "0"}, {"count", "16"}}, r)
            .has_value());
    TEST_ASSERT_EQUAL_UINT8(3, r.unitId);
    TEST_ASSERT_EQUAL_UINT8(modbus::kReadInputRegisters, r.functionCode);
    TEST_ASSERT_EQUAL_UINT16(16, r.count);
}

// Typed by hand, so the typos are refused rather than read as a different register: "5oo" is
// not 5, an empty field is not 0.
static void test_a_register_read_refuses_what_is_not_a_plain_number() {
    RegisterReadRequest r;
    const Query bad[] = {
        {},                                        // no address
        {{"address", ""}},
        {{"address", "5oo"}},
        {{"address", "-1"}},
        {{"address", "65536"}},
        {{"address", "65535"}, {"count", "2"}},    // runs off the end
        {{"address", "1"}, {"count", "0"}},
        {{"address", "1"}, {"count", "17"}},
        {{"address", "1"}, {"unit", "0"}},
        {{"address", "1"}, {"unit", "248"}},
        {{"address", "1"}, {"space", "coil"}},
        {{"address", "0x10"}},
        {{"address", " 5"}},
        {{"address", "\t5"}},
        {{"address", "+5"}},
        {{"address", "99999999999999999999"}},  // overflows long
        {{"address", "1"}, {"unit", "1x"}},
        {{"address", "1"}, {"count", "2x"}},
        {{"address", "1"}, {"count", ""}},
    };
    for (const Query& q : bad) {
        const auto error = parseRead(q, r);
        TEST_ASSERT_TRUE(error.has_value());
        TEST_ASSERT_EQUAL(400, error->httpStatus);
    }
    TEST_ASSERT_FALSE(parseRead({{"address", "65535"}, {"count", "1"}}, r).has_value());
}

// Answers fn 0x03/0x04 with register value = address + 1, so a test can tell which registers
// came back. Records the function code it was asked for.
static uint8_t g_lastUnit = 0;
static test::Responder countingDevice(uint8_t& lastFunction) {
    return [&lastFunction](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        if (req.size() < 8) return false;
        g_lastUnit           = req[0];
        lastFunction         = req[1];
        const uint16_t start = static_cast<uint16_t>((req[2] << 8) | req[3]);
        const uint16_t count = static_cast<uint16_t>((req[4] << 8) | req[5]);
        reply                = {req[0], req[1], static_cast<uint8_t>(count * 2)};
        for (uint16_t i = 0; i < count; ++i) {
            const uint16_t v = static_cast<uint16_t>(start + i + 1);
            reply.push_back(static_cast<uint8_t>(v >> 8));
            reply.push_back(static_cast<uint8_t>(v & 0xFF));
        }
        test::appendModbusCrc(reply);
        return true;
    };
}

static void test_a_register_read_runs_on_the_bus_task_and_reports_the_words() {
    uint8_t             function = 0;
    test::MockTransport transport;
    transport.setResponder(countingDevice(function));
    RegisterReader reader;

    TEST_ASSERT_FALSE(reader.runIfRequested(transport));  // nothing asked: the poll keeps its slot
    TEST_ASSERT_TRUE(reader.request({7, modbus::kReadInputRegisters, 32, 2}));
    TEST_ASSERT_TRUE(reader.busy());
    TEST_ASSERT_FALSE(reader.request({1, modbus::kReadInputRegisters, 40, 1}));  // one at a time

    TEST_ASSERT_TRUE(reader.runIfRequested(transport));
    TEST_ASSERT_EQUAL_HEX8(modbus::kReadInputRegisters, function);
    TEST_ASSERT_EQUAL_UINT8(7, g_lastUnit);  // the unit asked for, not the driver's
    const RegisterReadReport report = reader.report();
    TEST_ASSERT_EQUAL(RegisterReadStatus::Done, report.status);
    TEST_ASSERT_EQUAL(modbus::ReadStatus::Ok, report.outcome.status);
    TEST_ASSERT_EQUAL_size_t(2, report.values.size());
    TEST_ASSERT_EQUAL_UINT16(33, report.values[0]);
    TEST_ASSERT_EQUAL_UINT16(34, report.values[1]);
    TEST_ASSERT_FALSE(reader.busy());
    TEST_ASSERT_FALSE(reader.runIfRequested(transport));  // one request is one read
}

// The reader's own guard, behind the REST parser: nothing but a read, nothing past the bound.
static void test_the_register_reader_sends_nothing_but_reads() {
    RegisterReader reader;
    TEST_ASSERT_FALSE(reader.request({1, 0x06, 100, 1}));  // write single register
    TEST_ASSERT_FALSE(reader.request({1, 0x10, 100, 1}));  // write multiple
    TEST_ASSERT_FALSE(reader.request({1, modbus::kReadHoldingRegisters, 100, 0}));
    TEST_ASSERT_FALSE(
        reader.request({1, modbus::kReadHoldingRegisters, 100, kMaxRegisterReadCount + 1}));
    TEST_ASSERT_FALSE(reader.request({1, modbus::kReadHoldingRegisters, 65535, 2}));
    TEST_ASSERT_FALSE(reader.busy());
}

// The reader belongs on a Modbus line only. Both descriptors are the real ones, so the check
// breaks if either driver's address option is ever renamed.
static void test_a_register_read_fits_only_a_bus_where_every_driver_speaks_modbus() {
    const DriverDescriptor& modbus       = profile::descriptor();
    const DriverDescriptor& registration = eversolar::descriptor();

    TEST_ASSERT_TRUE(registerReadFitsBus({}));  // nothing configured: mapping a new device
    TEST_ASSERT_TRUE(registerReadFitsBus({&modbus}));
    TEST_ASSERT_TRUE(registerReadFitsBus({&modbus, &modbus}));
    TEST_ASSERT_FALSE(registerReadFitsBus({&registration}));
    TEST_ASSERT_FALSE(registerReadFitsBus({&modbus, &registration}));  // one foreign driver is enough
}

static void test_a_silent_unit_is_reported_as_a_timeout_with_no_values() {
    test::MockTransport transport;  // no responder: silence
    RegisterReader      reader;
    TEST_ASSERT_TRUE(reader.request({9, modbus::kReadHoldingRegisters, 500, 1}));
    TEST_ASSERT_TRUE(reader.runIfRequested(transport));

    std::string body;
    TEST_ASSERT_TRUE(rest::buildRegisterReadPayload(reader.report(), body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("done", doc["status"]);
    TEST_ASSERT_EQUAL_STRING("timeout", doc["result"]);
    TEST_ASSERT_EQUAL(9, doc["unit"].as<int>());
    TEST_ASSERT_EQUAL(0, doc["values"].size());
}

static void test_a_register_read_payload_carries_the_raw_words() {
    uint8_t             function = 0;
    test::MockTransport transport;
    transport.setResponder(countingDevice(function));
    RegisterReader reader;
    reader.request({1, modbus::kReadHoldingRegisters, 499, 2});
    reader.runIfRequested(transport);

    std::string body;
    TEST_ASSERT_TRUE(rest::buildRegisterReadPayload(reader.report(), body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("ok", doc["result"]);
    TEST_ASSERT_EQUAL_STRING("holding", doc["space"]);
    TEST_ASSERT_EQUAL(499, doc["address"].as<int>());
    TEST_ASSERT_EQUAL(500, doc["values"][0].as<int>());
    TEST_ASSERT_EQUAL(501, doc["values"][1].as<int>());
    TEST_ASSERT_FALSE(doc["busy"].as<bool>());
}

// A refusal is an answer, and its code is what tells "no such register" (2) from the rest.
static void test_a_refused_register_read_reports_the_exception_code() {
    test::MockTransport transport;
    transport.setResponder([](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        if (req.size() < 2) return false;
        reply = {req[0], static_cast<uint8_t>(req[1] | modbus::kExceptionFlag), 0x02};
        test::appendModbusCrc(reply);
        return true;
    });
    RegisterReader reader;
    reader.request({1, modbus::kReadHoldingRegisters, 9999, 1});
    reader.runIfRequested(transport);

    std::string body;
    TEST_ASSERT_TRUE(rest::buildRegisterReadPayload(reader.report(), body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("exception", doc["result"]);
    TEST_ASSERT_EQUAL(2, doc["exception_code"].as<int>());
    TEST_ASSERT_EQUAL(0, doc["values"].size());
}

static void test_an_unused_register_reader_reports_idle_and_nothing_else() {
    RegisterReader reader;
    std::string    body;
    TEST_ASSERT_TRUE(rest::buildRegisterReadPayload(reader.report(), body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("idle", doc["status"]);
    TEST_ASSERT_FALSE(doc["address"].is<int>());
}

// ---------------------------------------------------------------------------------------
// Bus address changes: the request rules, the checks around the one write, and the payload.
// ---------------------------------------------------------------------------------------

namespace {

/// A chain of Modbus devices that keep their address in holding register 30 and their serial
/// number in 23-27. Two on one address answer together, which on a wire is a garbled frame, and
/// BOTH obey a write -- the accident the runner exists to prevent.
struct FakeChain {
    struct Unit {
        uint8_t     address;
        std::string serial;
        bool        needsPowerCycle = false;
        uint8_t     pending         = 0;
        int         staysFor        = 0;  ///< requests it still answers at the old address
    };
    std::vector<Unit> units;
    bool              refuseWrites = false;
    bool              echoWrites   = true;
    uint8_t           moveWithException = 0;  ///< answers this exception, and then does move
    int               writes       = 0;

    void powerCycle() {
        for (Unit& u : units) {
            if (u.pending != 0) {
                u.address = u.pending;
                u.pending = 0;
            }
        }
    }

    bool answer(const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        std::vector<std::vector<uint8_t>> replies;
        const uint16_t reg = static_cast<uint16_t>((req[2] << 8) | req[3]);
        const uint16_t arg = static_cast<uint16_t>((req[4] << 8) | req[5]);
        writes += req[1] == 0x06 ? 1 : 0;
        for (Unit& u : units) {
            if (u.staysFor > 0 && u.pending != 0 && --u.staysFor == 0) {
                u.address = u.pending;
                u.pending = 0;
            }
            if (u.address != req[0]) {
                continue;
            }
            std::vector<uint8_t> r;
            if (req[1] == 0x06 && refuseWrites) {
                r = {req[0], 0x86, 0x02};
            } else if (req[1] == 0x06 && moveWithException != 0) {
                r         = {req[0], 0x86, moveWithException};
                u.address = static_cast<uint8_t>(arg);
            } else if (req[1] == 0x06) {
                TEST_ASSERT_EQUAL_UINT16(30, reg);
                r.assign(req.begin(), req.begin() + 6);
                (u.needsPowerCycle || u.staysFor > 0 ? u.pending : u.address) = static_cast<uint8_t>(arg);
                if (!echoWrites) {
                    continue;
                }
            } else {
                TEST_ASSERT_EQUAL_UINT16(23, reg);
                r = {req[0], req[1], static_cast<uint8_t>(arg * 2)};
                for (size_t i = 0; i < static_cast<size_t>(arg) * 2; ++i) {
                    r.push_back(i < u.serial.size() ? static_cast<uint8_t>(u.serial[i]) : 0);
                }
            }
            test::appendModbusCrc(r);
            replies.push_back(r);
        }
        if (replies.empty()) {
            return false;
        }
        reply = replies.front();
        for (size_t n = 1; n < replies.size(); ++n) {
            for (size_t i = 0; i < reply.size() && i < replies[n].size(); ++i) {
                reply[i] &= replies[n][i];
            }
        }
        return true;
    }

    void attach(test::MockTransport& t) {
        t.setResponder([this](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
            return answer(req, reply);
        });
    }
};

BusAddressRequest addressRequest(BusAddressAction action, uint8_t from, uint8_t to,
                                 const std::string& serial) {
    BusAddressRequest r;
    r.action          = action;
    r.profile         = "mic_tl_x";
    r.addressRegister = 30;
    r.serialStart     = 23;
    r.serialCount     = 5;
    r.from            = from;
    r.to              = to;
    r.serial          = serial;
    return r;
}

BusAddressReport runAddress(test::MockTransport& t, const BusAddressRequest& r,
                            bool writesAllowed = true) {
    BusAddressRunner runner;
    TEST_ASSERT_TRUE(runner.request(r));
    TEST_ASSERT_TRUE(runner.runIfRequested(t, writesAllowed, [&t] { t.advanceClock(kBusAddressGapMs); }));
    TEST_ASSERT_FALSE(runner.busy());
    return runner.report();
}

std::vector<BusAddressProfile> addressProfiles(bool verified = false) {
    BusAddressProfile p{"mic_tl_x", "A map", 30, 23, 5, verified, {}};
    p.line.baudRate = 19200;  // not the default, so a test can tell it was carried over
    return {p};
}

std::optional<rest::ApiError> parseAddress(const Query& q, BusAddressRequest& out,
                                           bool verified = false) {
    return rest::parseBusAddressRequest(queryOf(q), addressProfiles(verified), out);
}

}  // namespace

static void test_a_chain_is_set_up_one_device_at_a_time_without_unplugging() {
    test::MockTransport t;
    FakeChain           chain;
    chain.attach(t);
    const char* serials[] = {"AAA0000001", "BBB0000002", "CCC0000003"};
    for (uint8_t i = 0; i < 3; ++i) {
        chain.units.push_back({1, serials[i]});
        const auto found = runAddress(t, addressRequest(BusAddressAction::Identify, 1, 0, ""));
        TEST_ASSERT_EQUAL(BusAddressResult::Identified, found.result);
        TEST_ASSERT_EQUAL_STRING(serials[i], found.serial.c_str());
        const auto moved = runAddress(t, addressRequest(BusAddressAction::Change, 1,
                                                        static_cast<uint8_t>(i + 2), found.serial));
        TEST_ASSERT_EQUAL(BusAddressResult::Moved, moved.result);
        TEST_ASSERT_TRUE(moved.written);
    }
    TEST_ASSERT_EQUAL(3, chain.writes);
    for (uint8_t i = 0; i < 3; ++i) {
        TEST_ASSERT_EQUAL_UINT8(i + 2, chain.units[i].address);
    }
}

// The accident: both would take the address.
static void test_two_devices_on_one_address_are_never_written() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001"}, {1, "BBB0000002"}};
    chain.attach(t);
    const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Unstable, r.result);
    TEST_ASSERT_FALSE(r.written);
    TEST_ASSERT_EQUAL(0, chain.writes);
}

static void test_a_serial_that_changes_between_reads_is_not_written() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001"}};
    int reads   = 0;
    t.setResponder([&](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        chain.units[0].serial = ++reads == 1 ? "AAA0000001" : "BBB0000002";
        return chain.answer(req, reply);
    });
    const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Unstable, r.result);
    TEST_ASSERT_EQUAL(0, chain.writes);
}

static void test_another_device_than_the_confirmed_one_is_not_written() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "BBB0000002"}};
    chain.attach(t);
    const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::SerialMismatch, r.result);
    TEST_ASSERT_EQUAL_STRING("BBB0000002", r.serial.c_str());
    TEST_ASSERT_EQUAL(0, chain.writes);
}

static void test_an_occupied_target_address_is_not_written() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001"}, {2, "BBB0000002"}};
    chain.attach(t);
    auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::TargetInUse, r.result);

    // One lost reply must not make it look free.
    int asked = 0;
    t.setResponder([&](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        return (req[0] == 2 && ++asked == 1) ? false : chain.answer(req, reply);
    });
    r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::TargetInUse, r.result);

    // Neither must a reply cut short: a Modbus timeout, but not silence.
    t.setResponder([&](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        const bool answered = chain.answer(req, reply);
        if (req[0] == 2) reply.resize(3);
        return answered;
    });
    r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::TargetInUse, r.result);
    TEST_ASSERT_EQUAL(0, chain.writes);
}

static void test_a_device_without_a_usable_serial_is_not_written() {
    for (const std::string& serial : {std::string(), std::string(10, ' '), std::string(10, '0'),
                                      std::string("AB\x01""CD")}) {
        test::MockTransport t;
        FakeChain           chain;
        chain.units = {{1, serial}};
        chain.attach(t);
        const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
        TEST_ASSERT_EQUAL(BusAddressResult::NoSerial, r.result);
        TEST_ASSERT_EQUAL(0, chain.writes);
    }
}

// Checked when it runs: control may be switched off while the request waits. The reads are not
// under that gate.
static void test_read_only_mode_stops_the_write_and_not_the_reads() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001"}};
    chain.attach(t);
    auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"), false);
    TEST_ASSERT_EQUAL(BusAddressResult::ReadOnly, r.result);
    TEST_ASSERT_EQUAL_size_t(0, t.writes.size());  // nothing on the bus at all
    r = runAddress(t, addressRequest(BusAddressAction::Identify, 1, 0, ""), false);
    TEST_ASSERT_EQUAL(BusAddressResult::Identified, r.result);
    r = runAddress(t, addressRequest(BusAddressAction::Verify, 1, 2, "AAA0000001"), false);
    TEST_ASSERT_EQUAL(BusAddressResult::NotApplied, r.result);
    TEST_ASSERT_EQUAL(0, chain.writes);
}

static void test_a_device_that_needs_a_power_cycle_is_verified_after_it() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001", true}};
    chain.attach(t);
    auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::NotApplied, r.result);
    TEST_ASSERT_TRUE(r.written);
    chain.powerCycle();
    r = runAddress(t, addressRequest(BusAddressAction::Verify, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Moved, r.result);
    TEST_ASSERT_FALSE(r.written);
    TEST_ASSERT_EQUAL(1, chain.writes);  // never sent twice
}

static void test_the_outcome_is_what_the_bus_shows_and_not_the_echo() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units      = {{1, "AAA0000001"}};
    chain.echoWrites = false;  // moved before it answered
    chain.attach(t);
    auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Moved, r.result);

    chain.refuseWrites = true;
    r = runAddress(t, addressRequest(BusAddressAction::Change, 2, 3, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Refused, r.result);
    TEST_ASSERT_FALSE(r.written);

    // A second device still on the old address: moved is not the whole truth.
    chain.units.push_back({1, "BBB0000002"});
    r = runAddress(t, addressRequest(BusAddressAction::Verify, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Conflict, r.result);

    chain.units.clear();
    r = runAddress(t, addressRequest(BusAddressAction::Verify, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::NoAnswer, r.result);
}

// Some devices finish what they are doing first. One look is too early to call it not applied.
static void test_a_device_that_switches_a_little_later_is_still_seen_to_move() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units             = {{1, "AAA0000001"}};
    chain.units[0].staysFor = 4;
    chain.attach(t);
    const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Moved, r.result);
    TEST_ASSERT_EQUAL(1, chain.writes);
}

static void test_an_exception_that_does_not_rule_out_the_write_is_checked() {
    for (const uint8_t code : {0x04, 0x05, 0x06}) {
        test::MockTransport t;
        FakeChain           chain;
        chain.units             = {{1, "AAA0000001"}};
        chain.moveWithException = code;
        chain.attach(t);
        const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
        TEST_ASSERT_EQUAL(BusAddressResult::Moved, r.result);
        TEST_ASSERT_TRUE(r.written);
    }
}

// Seen once at the old address, then silent: still there.
static void test_a_second_device_seen_once_is_not_forgotten() {
    for (const bool garbled : {false, true}) {
        test::MockTransport t;
        FakeChain           chain;
        chain.units = {{2, "AAA0000001"}, {1, "BBB0000002"}};
        int asked   = 0;
        t.setResponder([&](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
            if (req[0] == 1 && ++asked != 2) {
                return false;
            }
            const bool answered = chain.answer(req, reply);
            if (req[0] == 1 && garbled) {
                reply.back() ^= 0xFF;
            }
            return answered;
        });
        const auto r = runAddress(t, addressRequest(BusAddressAction::Verify, 1, 2, "AAA0000001"));
        TEST_ASSERT_EQUAL(BusAddressResult::Conflict, r.result);
    }
}

static void test_another_device_at_the_new_address_is_not_a_move() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{2, "BBB0000002"}};
    chain.attach(t);
    const auto r = runAddress(t, addressRequest(BusAddressAction::Verify, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Conflict, r.result);
}

// One good reply may be luck; without a second there is no write.
static void test_a_missing_second_read_stops_the_change() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001"}};
    int asked   = 0;
    t.setResponder([&](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        return ++asked == 2 ? false : chain.answer(req, reply);
    });
    const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Unstable, r.result);
    TEST_ASSERT_EQUAL(0, chain.writes);
}

// It answers without a readable serial number, but it does answer.
static void test_a_target_without_a_serial_is_still_in_use() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001"}, {2, ""}};
    chain.attach(t);
    const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::TargetInUse, r.result);
    TEST_ASSERT_EQUAL(0, chain.writes);
}

static void test_a_finished_change_does_not_run_again() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001"}};
    chain.attach(t);
    BusAddressRunner runner;
    TEST_ASSERT_TRUE(runner.request(addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001")));
    TEST_ASSERT_TRUE(runner.runIfRequested(t, true, nullptr));
    TEST_ASSERT_FALSE(runner.runIfRequested(t, true, nullptr));
    TEST_ASSERT_EQUAL(1, chain.writes);
}

static void test_a_serial_with_a_space_or_a_control_byte_is_refused() {
    const uint16_t spaced[]  = {0x4120, 0x4231};  // "A B1"
    const uint16_t high[]    = {0x4142, 0x43FF};
    const uint16_t trailed[] = {0x4142, 0x3120};  // "AB1 "
    TEST_ASSERT_TRUE(decodeSerial(spaced, 2).empty());
    TEST_ASSERT_TRUE(decodeSerial(high, 2).empty());
    TEST_ASSERT_EQUAL_STRING("AB1", decodeSerial(trailed, 2).c_str());
}

// A second device at the old address that misses the first look is still found.
static void test_one_missed_request_does_not_make_the_old_address_look_empty() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{2, "AAA0000001"}, {1, "BBB0000002"}};
    int asked   = 0;
    t.setResponder([&](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        return (req[0] == 1 && ++asked == 1) ? false : chain.answer(req, reply);
    });
    const auto r = runAddress(t, addressRequest(BusAddressAction::Verify, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Conflict, r.result);
}

// A vendor asks for the gap; a request sent sooner may simply be ignored.
static void test_every_transaction_waits_for_the_gap() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units   = {{1, "AAA0000001"}};
    uint64_t last = 0;
    t.setResponder([&](const std::vector<uint8_t>& req, std::vector<uint8_t>& reply) {
        const bool tooSoon = t.nowMs() < last + 850;
        last               = t.nowMs();
        return !tooSoon && chain.answer(req, reply);
    });
    const auto r = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA0000001"));
    TEST_ASSERT_EQUAL(BusAddressResult::Moved, r.result);
}

static void test_the_line_is_set_only_when_the_request_carries_one() {
    test::MockTransport t;
    FakeChain           chain;
    chain.units = {{1, "AAA0000001"}};
    chain.attach(t);
    auto request = addressRequest(BusAddressAction::Identify, 1, 0, "");
    runAddress(t, request);
    TEST_ASSERT_EQUAL_UINT32(0, t.configureCalls);
    request.line           = SerialProfile{};
    request.line->baudRate = 19200;
    runAddress(t, request);
    TEST_ASSERT_EQUAL_UINT32(1, t.configureCalls);
    TEST_ASSERT_EQUAL_UINT32(19200, t.profile().baudRate);
    t.configureSucceeds = false;
    TEST_ASSERT_EQUAL(BusAddressResult::TransportError, runAddress(t, request).result);
}

static void test_the_runner_takes_one_request_and_only_a_sane_one() {
    BusAddressRunner runner;
    TEST_ASSERT_FALSE(runner.request(addressRequest(BusAddressAction::Change, 1, 1, "AAA1")));
    TEST_ASSERT_FALSE(runner.request(addressRequest(BusAddressAction::Change, 1, 248, "AAA1")));
    TEST_ASSERT_FALSE(runner.request(addressRequest(BusAddressAction::Change, 0, 2, "AAA1")));
    TEST_ASSERT_FALSE(runner.request(addressRequest(BusAddressAction::Change, 1, 2, "")));
    auto tooLong        = addressRequest(BusAddressAction::Identify, 1, 0, "");
    tooLong.serialCount = kMaxSerialRegisters + 1;
    TEST_ASSERT_FALSE(runner.request(tooLong));
    TEST_ASSERT_TRUE(runner.request(addressRequest(BusAddressAction::Identify, 1, 0, "")));
    TEST_ASSERT_TRUE(runner.busy());
    TEST_ASSERT_FALSE(runner.request(addressRequest(BusAddressAction::Identify, 1, 0, "")));
}

static void test_an_address_request_is_checked_before_it_reaches_the_bus() {
    BusAddressRequest r;
    TEST_ASSERT_FALSE(parseAddress({{"action", "identify"}, {"profile", "mic_tl_x"}}, r));
    TEST_ASSERT_EQUAL_UINT8(1, r.from);
    TEST_ASSERT_EQUAL_UINT16(30, r.addressRegister);
    TEST_ASSERT_EQUAL_UINT16(23, r.serialStart);
    TEST_ASSERT_EQUAL_UINT16(5, r.serialCount);
    TEST_ASSERT_EQUAL_UINT32(19200, r.line->baudRate);

    const Query good = {{"action", "change"}, {"profile", "mic_tl_x"}, {"from", "1"},
                        {"to", "2"},          {"serial", "AAA1"},      {"allow_unverified", "true"}};
    TEST_ASSERT_FALSE(parseAddress(good, r));
    TEST_ASSERT_EQUAL_UINT8(2, r.to);
    TEST_ASSERT_EQUAL_STRING("AAA1", r.serial.c_str());

    const std::pair<const char*, const char*> bad[] = {
        {"action", "write"}, {"action", ""},   {"profile", ""}, {"from", "0"}, {"from", "257"},
        {"from", "1x"},      {"to", "1"},      {"to", "248"},   {"to", ""},
        {"to", "0"},         {"serial", ""},   {"serial", "123456789012345678901234567890123"}};
    for (const auto& [key, value] : bad) {
        Query q = good;
        q[key]  = value;
        const auto error = parseAddress(q, r);
        TEST_ASSERT_TRUE(error.has_value());
        TEST_ASSERT_EQUAL(400, error->httpStatus);
    }
    Query other      = good;
    other["profile"] = "sph";
    TEST_ASSERT_EQUAL(404, parseAddress(other, r)->httpStatus);
}

static void test_an_unverified_address_register_needs_the_explicit_yes() {
    BusAddressRequest r;
    Query q = {{"action", "change"}, {"profile", "mic_tl_x"}, {"to", "2"}, {"serial", "AAA1"}};
    TEST_ASSERT_EQUAL(403, parseAddress(q, r)->httpStatus);
    TEST_ASSERT_FALSE(parseAddress(q, r, /*verified=*/true).has_value());
    q["allow_unverified"] = "1";
    TEST_ASSERT_EQUAL(403, parseAddress(q, r)->httpStatus);
    q["action"] = "verify";  // writes nothing, so needs no yes
    TEST_ASSERT_FALSE(parseAddress(q, r).has_value());
}

static void test_the_address_payload_says_what_was_asked_and_what_was_found() {
    BusAddressRunner idle;
    std::string      body;
    TEST_ASSERT_TRUE(rest::buildBusAddressPayload(idle.report(), addressProfiles(), body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("idle", doc["status"]);
    TEST_ASSERT_EQUAL_STRING("mic_tl_x", doc["profiles"][0]["id"]);
    TEST_ASSERT_FALSE(doc["profiles"][0]["verified"].as<bool>());
    TEST_ASSERT_FALSE(doc["result"].is<const char*>());

    test::MockTransport t;  // silence
    const auto report = runAddress(t, addressRequest(BusAddressAction::Change, 1, 2, "AAA1"));
    TEST_ASSERT_TRUE(rest::buildBusAddressPayload(report, addressProfiles(), body));
    doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("done", doc["status"]);
    TEST_ASSERT_EQUAL_STRING("change", doc["action"]);
    TEST_ASSERT_EQUAL_STRING("no_answer", doc["result"]);
    TEST_ASSERT_EQUAL_STRING("AAA1", doc["expected_serial"]);
    TEST_ASSERT_TRUE(doc["serial"].isNull());
    TEST_ASSERT_FALSE(doc["written"].as<bool>());
    TEST_ASSERT_EQUAL(2, doc["to"].as<int>());
}

// The shipped map, so a typo in the TOML does not reach a device as a write to register 3.
static void test_the_mic_profile_names_its_address_register() {
    const profile::DeviceProfile* mic = profile::findProfile("mic_tl_x");
    TEST_ASSERT_NOT_NULL(mic->busAddress);
    TEST_ASSERT_EQUAL_UINT16(30, mic->busAddress->address);
    TEST_ASSERT_EQUAL_UINT16(23, mic->busAddress->serialStart);
    TEST_ASSERT_EQUAL_UINT16(5, mic->busAddress->serialCount);
    TEST_ASSERT_FALSE(mic->busAddress->verified);
    TEST_ASSERT_NULL(profile::findProfile("sph")->busAddress);
}

// ---------------------------------------------------------------------------------------
// The driver query runner: request rules, the handover to the bus task, and the payload.
// ---------------------------------------------------------------------------------------

static std::vector<DriverQueryCatalogEntry> oneDeviceCatalog() {
    return {{"dev1", {{"versions", "master, slave and logger versions"}}}};
}

static std::optional<rest::ApiError> parseQuery(const Query& q, std::string& device,
                                                std::string& query) {
    return rest::parseDriverQueryRequest(queryOf(q), oneDeviceCatalog(), device, query);
}

static void test_a_driver_query_needs_a_configured_device_and_a_query_it_lists() {
    std::string device, query;
    TEST_ASSERT_FALSE(parseQuery({{"device", "dev1"}, {"query", "versions"}}, device, query)
                          .has_value());
    TEST_ASSERT_EQUAL_STRING("dev1", device.c_str());
    TEST_ASSERT_EQUAL_STRING("versions", query.c_str());

    auto e = parseQuery({{"query", "versions"}}, device, query);
    TEST_ASSERT_TRUE(e.has_value());
    TEST_ASSERT_EQUAL(400, e->httpStatus);
    e = parseQuery({{"device", "dev1"}, {"query", ""}}, device, query);
    TEST_ASSERT_EQUAL(400, e->httpStatus);
    e = parseQuery({{"device", "nope"}, {"query", "versions"}}, device, query);
    TEST_ASSERT_EQUAL(404, e->httpStatus);
    TEST_ASSERT_EQUAL_STRING("unknown_device", e->code.c_str());
    e = parseQuery({{"device", "dev1"}, {"query", "set_power"}}, device, query);
    TEST_ASSERT_EQUAL(404, e->httpStatus);
    TEST_ASSERT_EQUAL_STRING("unknown_query", e->code.c_str());
}

static void test_a_driver_query_runs_on_the_bus_task_and_reports_raw_hex() {
    Rig r;
    r.poll();  // registers
    DriverQueryRunner runner;
    const DriverLookup lookup = [&](const std::string& id) -> InverterDriver* {
        return id == "dev1" ? &r.driver : nullptr;
    };

    TEST_ASSERT_FALSE(runner.runIfRequested(lookup));  // nothing asked: the poll keeps its slot
    TEST_ASSERT_TRUE(runner.request("dev1", "versions"));
    TEST_ASSERT_TRUE(runner.busy());
    TEST_ASSERT_FALSE(runner.request("dev1", "set_info"));  // one at a time
    TEST_ASSERT_TRUE(runner.runIfRequested(lookup));
    TEST_ASSERT_FALSE(runner.busy());
    TEST_ASSERT_FALSE(runner.runIfRequested(lookup));  // one request is one query

    std::string body;
    TEST_ASSERT_TRUE(rest::buildDriverQueryPayload(runner.report(), oneDeviceCatalog(), body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("done", doc["status"]);
    TEST_ASSERT_EQUAL_STRING("ok", doc["result"]);
    TEST_ASSERT_EQUAL_STRING("AA 55 01 00 00 10 11 42 00 01 63", doc["tx"]);
    TEST_ASSERT_TRUE(doc["rx"].is<const char*>());
    TEST_ASSERT_EQUAL_STRING("4D 31 2E 30 20 53 31 2E 31 20 4C 31 2E 32", doc["payload"]);
    TEST_ASSERT_EQUAL_STRING("versions", doc["devices"][0]["queries"][0]["name"]);
}

// The runner's own guard, behind the REST parser: an id that is not configured and a name the
// driver does not list both end in a report, never in a frame on the bus.
static void test_the_driver_query_runner_refuses_unknown_devices_and_queries() {
    Rig r;
    r.poll();
    DriverQueryRunner runner;
    const DriverLookup lookup = [&](const std::string& id) -> InverterDriver* {
        return id == "dev1" ? &r.driver : nullptr;
    };
    const size_t before = r.transport.writes.size();

    runner.request("ghost", "versions");
    TEST_ASSERT_TRUE(runner.runIfRequested(lookup));
    TEST_ASSERT_FALSE(runner.report().deviceFound);
    runner.request("dev1", "set_power");
    TEST_ASSERT_TRUE(runner.runIfRequested(lookup));
    TEST_ASSERT_EQUAL(static_cast<int>(DiagnosticStatus::UnknownQuery),
                      static_cast<int>(runner.report().result.status));
    TEST_ASSERT_EQUAL_size_t(before, r.transport.writes.size());

    std::string body;
    runner.request("ghost", "versions");
    runner.runIfRequested(lookup);
    TEST_ASSERT_TRUE(rest::buildDriverQueryPayload(runner.report(), {}, body));
    TEST_ASSERT_EQUAL_STRING("unknown_device", parse(body)["result"]);
}

// Silence reports a timeout and leaves rx and payload out entirely.
static void test_a_silent_driver_query_has_no_rx_and_no_payload_in_the_report() {
    Rig r;
    r.poll();
    r.device.withholdQueries = true;
    DriverQueryRunner runner;
    runner.request("dev1", "set_info");
    runner.runIfRequested([&](const std::string&) -> InverterDriver* { return &r.driver; });

    std::string body;
    TEST_ASSERT_TRUE(rest::buildDriverQueryPayload(runner.report(), oneDeviceCatalog(), body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("timeout", doc["result"]);
    TEST_ASSERT_TRUE(doc["tx"].is<const char*>());
    TEST_ASSERT_FALSE(doc["rx"].is<const char*>());
    TEST_ASSERT_FALSE(doc["payload"].is<const char*>());
}

static void test_an_unused_driver_query_runner_reports_idle_and_the_catalog_only() {
    DriverQueryRunner runner;
    std::string       body;
    TEST_ASSERT_TRUE(rest::buildDriverQueryPayload(runner.report(), oneDeviceCatalog(), body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_EQUAL_STRING("idle", doc["status"]);
    TEST_ASSERT_EQUAL_STRING("dev1", doc["devices"][0]["id"]);
    TEST_ASSERT_FALSE(doc["result"].is<const char*>());
}

// ---------------------------------------------------------------------------------------
// The fault-frame log: the ring, its survival of a reboot, and the REST payload over it.
// ---------------------------------------------------------------------------------------

static FaultRecord faultRecord(FaultRecordReason reason, uint16_t status, uint32_t signature,
                               size_t frameLen = 4, uint8_t fill = 0xAB) {
    FaultRecord r;
    r.reason     = reason;
    r.statusCode = status;
    r.signature  = signature;
    r.frame.assign(frameLen, fill);
    return r;
}

static void test_the_fault_log_returns_oldest_first_and_wraps_at_eight() {
    faultlog::Storage st;
    std::memset(&st, 0xA5, sizeof st);
    faultlog::FaultFrameLog log(st);
    log.begin();
    TEST_ASSERT_TRUE(log.snapshot().empty());

    for (uint32_t i = 0; i < 11; ++i) {
        TEST_ASSERT_TRUE(log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, i),
                                  1000 + i, 50 + i));
    }
    const auto all = log.snapshot();
    TEST_ASSERT_EQUAL_size_t(faultlog::kCapacity, all.size());
    // 11 pushed, 8 kept: the three oldest are gone and the order is still oldest first.
    for (size_t i = 0; i < all.size(); ++i) {
        TEST_ASSERT_EQUAL_UINT32(3 + i, all[i].signature);
        TEST_ASSERT_EQUAL_UINT32(1003 + i, all[i].epochSeconds);
        TEST_ASSERT_EQUAL_UINT32(53 + i, all[i].uptimeSeconds);
    }
}

static void test_a_repeated_baseline_does_not_evict_fault_frames() {
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    faultlog::FaultFrameLog log(st);
    log.begin();

    TEST_ASSERT_TRUE(log.push("dev1", faultRecord(FaultRecordReason::Baseline, 1, 0xFF000000), 0, 1));
    TEST_ASSERT_TRUE(log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 0xFF400004), 0, 2));
    // The bridge reboots on every deploy: the same baseline again, for the same device, is dropped.
    for (int boot = 0; boot < 20; ++boot) {
        TEST_ASSERT_FALSE(
            log.push("dev1", faultRecord(FaultRecordReason::Baseline, 1, 0xFF000000), 0, 3));
    }
    TEST_ASSERT_EQUAL_size_t(2, log.snapshot().size());

    // A different signature, or a different device, is a different baseline.
    TEST_ASSERT_TRUE(log.push("dev1", faultRecord(FaultRecordReason::Baseline, 1, 0xFF000001), 0, 4));
    TEST_ASSERT_TRUE(log.push("dev2", faultRecord(FaultRecordReason::Baseline, 1, 0xFF000000), 0, 5));
    // And the dedup never applies to a fault: the same fault twice is two events.
    TEST_ASSERT_TRUE(log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 0xFF400004), 0, 6));
    TEST_ASSERT_EQUAL_size_t(5, log.snapshot().size());
}

static void test_a_change_that_repeats_every_day_is_kept_once() {
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    faultlog::FaultFrameLog log(st);
    log.begin();

    // What an EverSolar does: a baseline in mode 1, and at every dusk one standby reply with
    // other error words followed by one that has the baseline's words again.
    TEST_ASSERT_TRUE(log.push("dev1", faultRecord(FaultRecordReason::Baseline, 1, 0xFF000000), 0, 1));
    TEST_ASSERT_TRUE(
        log.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 0, 0xFF1E0000), 0, 2));
    // Same words as the baseline, but in another mode: a state the ring does not hold yet.
    TEST_ASSERT_TRUE(
        log.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 0, 0xFF000000), 0, 3));
    for (int dusk = 0; dusk < 20; ++dusk) {
        TEST_ASSERT_FALSE(
            log.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 0, 0xFF1E0000), 0, 4));
        TEST_ASSERT_FALSE(
            log.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 0, 0xFF000000), 0, 5));
    }
    TEST_ASSERT_EQUAL_size_t(3, log.snapshot().size());

    // The same words while producing are not the dusk blip, and another device is another story.
    TEST_ASSERT_TRUE(
        log.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 1, 0xFF1E0000), 0, 6));
    TEST_ASSERT_TRUE(
        log.push("dev2", faultRecord(FaultRecordReason::ErrorWordsChanged, 0, 0xFF1E0000), 0, 7));
    // A change back to a state another reason already recorded is not stored twice either.
    TEST_ASSERT_FALSE(
        log.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 1, 0xFF000000), 0, 8));
    // A fault with words the ring has seen is still an event.
    TEST_ASSERT_TRUE(
        log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 0xFF1E0000), 0, 9));
    TEST_ASSERT_TRUE(
        log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 0xFF1E0000), 0, 10));
    // Words that come back to what a fault record already shows, within that fault: held.
    TEST_ASSERT_FALSE(
        log.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 2, 0xFF1E0000), 0, 11));
    TEST_ASSERT_EQUAL_size_t(7, log.snapshot().size());

    // Once the ring has turned over, the state is new again.
    for (uint32_t i = 0; i < faultlog::kCapacity; ++i) {
        log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 0x100 + i), 0, 20 + i);
    }
    TEST_ASSERT_TRUE(
        log.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 0, 0xFF1E0000), 0, 40));
}

static void test_a_corrupt_or_blank_fault_block_reads_as_empty() {
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    {
        faultlog::FaultFrameLog log(st);
        log.begin();
        log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 7), 0, 1);
    }
    // One flipped bit inside a record: the CRC no longer holds, so nothing is invented.
    reinterpret_cast<uint8_t*>(&st)[offsetof(faultlog::Storage, entries) + 20] ^= 0x01;
    faultlog::FaultFrameLog corrupted(st);
    corrupted.begin();
    TEST_ASSERT_TRUE(corrupted.snapshot().empty());
    // ...and it is usable afterwards, not stuck.
    TEST_ASSERT_TRUE(corrupted.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 8), 0, 2));
    TEST_ASSERT_EQUAL_size_t(1, corrupted.snapshot().size());

    // Power-on garbage, and an all-zero block.
    std::memset(&st, 0xA5, sizeof st);
    faultlog::FaultFrameLog garbage(st);
    garbage.begin();
    TEST_ASSERT_TRUE(garbage.snapshot().empty());
    std::memset(&st, 0, sizeof st);
    faultlog::FaultFrameLog blank(st);
    blank.begin();
    TEST_ASSERT_TRUE(blank.snapshot().empty());
}

static void test_the_fault_log_survives_a_simulated_reboot() {
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    {
        faultlog::FaultFrameLog before(st);
        before.begin();
        before.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 0x11, 10, 0x5A), 1700000000, 99);
        before.push("dev1", faultRecord(FaultRecordReason::ErrorWordsChanged, 2, 0x22), 0, 120);
    }
    // A new object over the same RTC block, as after a software reset or an OTA restart.
    faultlog::FaultFrameLog after(st);
    after.begin();
    const auto records = after.snapshot();
    TEST_ASSERT_EQUAL_size_t(2, records.size());
    TEST_ASSERT_EQUAL_UINT32(0x11, records[0].signature);
    TEST_ASSERT_EQUAL_UINT32(1700000000, records[0].epochSeconds);
    TEST_ASSERT_EQUAL_size_t(10, records[0].frame.size());
    TEST_ASSERT_EQUAL_HEX8(0x5A, records[0].frame[9]);
    TEST_ASSERT_EQUAL(FaultRecordReason::ErrorWordsChanged, records[1].reason);
    TEST_ASSERT_EQUAL_UINT32(0, records[1].epochSeconds);  // the clock was not synced

    // And the next record continues the ring where it left off.
    after.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 3, 0x33), 0, 130);
    TEST_ASSERT_EQUAL_UINT32(0x33, after.snapshot().back().signature);
}

static void test_a_long_frame_is_truncated_and_says_so_and_a_long_id_is_cut_safely() {
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    faultlog::FaultFrameLog log(st);
    log.begin();
    const std::string longId(60, 'x');
    log.push(longId, faultRecord(FaultRecordReason::StatusChanged, 2, 1, 100), 0, 1);
    log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 2, faultlog::kFrameBytes), 0, 2);
    // A real id with a serial number in it (driver id + serial) is longer than a short test
    // id: it has to come back whole, or a reader cannot match the record to its device.
    const std::string serialId = "some_driver_name-XH300060115506193600V610";
    log.push(serialId, faultRecord(FaultRecordReason::StatusChanged, 2, 3), 0, 3);

    const auto records = log.snapshot();
    TEST_ASSERT_EQUAL_size_t(faultlog::kFrameBytes, records[0].frame.size());
    TEST_ASSERT_TRUE(records[0].truncated);
    TEST_ASSERT_EQUAL_size_t(faultlog::kDeviceIdBytes - 1, records[0].deviceId.size());
    TEST_ASSERT_TRUE(records[0].deviceId == longId.substr(0, faultlog::kDeviceIdBytes - 1));
    // Exactly the capacity is not a truncation.
    TEST_ASSERT_FALSE(records[1].truncated);
    TEST_ASSERT_TRUE(records[2].deviceId == serialId);
    // And how a reader matches a live id against a stored one, cut or not.
    TEST_ASSERT_TRUE(faultlog::storedId(serialId) == records[2].deviceId);
    TEST_ASSERT_TRUE(faultlog::storedId(longId) == records[0].deviceId);
}

/// The whole chain with the real driver: poll a healthy unit, then a (constructed) faulted one,
/// drain the driver's records into the log, and read the REST payload.
static std::string faultFramesJson(Rig& r, faultlog::FaultFrameLog& log) {
    rest::FaultFrameDecoder decode = [&r](const std::string& id, const std::vector<uint8_t>& frame) {
        return id == "dev1" ? r.driver.decodeFaultFrame(frame.data(), frame.size())
                            : std::vector<FaultFrameField>{};
    };
    std::string body;
    TEST_ASSERT_TRUE(rest::buildFaultFramesPayload(log.snapshot(), decode, body));
    return body;
}

static void test_the_fault_frames_endpoint_lists_raw_frames_and_unverified_values() {
    Rig r;
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    faultlog::FaultFrameLog log(st);
    log.begin();

    r.device.payload = FakeEversolarDevice::Payload::Captured;
    r.poll();
    r.device.payload = FakeEversolarDevice::Payload::Fault;
    r.poll();
    for (const FaultRecord& rec : r.driver.takeFaultRecords()) {
        log.push("dev1", rec, 0, 77);
    }

    JsonDocument doc = parse(faultFramesJson(r, log));
    TEST_ASSERT_EQUAL_UINT32(8, doc["capacity"].as<uint32_t>());
    JsonArray records = doc["records"].as<JsonArray>();
    // baseline, then ONE record for the reply in which both the status and the words moved
    TEST_ASSERT_EQUAL_size_t(2, records.size());

    JsonObject baseline = records[0];
    TEST_ASSERT_EQUAL_STRING("baseline", baseline["reason"]);
    TEST_ASSERT_TRUE(baseline["time"].isNull());  // epoch 0: the clock was not synced
    TEST_ASSERT_EQUAL_UINT32(77, baseline["uptime_s"].as<uint32_t>());
    TEST_ASSERT_EQUAL_STRING("dev1", baseline["device"]);
    TEST_ASSERT_EQUAL_UINT32(1, baseline["status_code"].as<uint32_t>());
    TEST_ASSERT_FALSE(baseline["truncated"].as<bool>());
    TEST_ASSERT_TRUE(std::string(baseline["frame"].as<const char*>()).rfind("AA 55 00 10 01 00 11 82 2C", 0) == 0);

    JsonObject fault = records[1];
    TEST_ASSERT_EQUAL_STRING("status_changed", fault["reason"]);
    TEST_ASSERT_EQUAL_UINT32(2, fault["status_code"].as<uint32_t>());
    // The vendor-scaled values, under a key that says they are unverified.
    JsonArray decoded = fault["decoded_unverified"].as<JsonArray>();
    TEST_ASSERT_EQUAL_size_t(6, decoded.size());
    TEST_ASSERT_EQUAL_STRING("grid_voltage_at_fault", decoded[0]["name"]);
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 265.0, decoded[0]["value"].as<double>());
    TEST_ASSERT_EQUAL_STRING("V", decoded[0]["unit"]);
}

static void test_a_time_is_published_when_the_clock_was_synced_and_decoding_is_optional() {
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    faultlog::FaultFrameLog log(st);
    log.begin();
    log.push("gone", faultRecord(FaultRecordReason::StatusChanged, 2, 1), 1700000000, 5);
    log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, 2, 100), 0, 6);

    // A decoder that finds nothing: the key is omitted, not an empty array. A truncated frame is
    // never offered to the decoder at all (it has lost its checksum).
    std::vector<std::string> asked;
    rest::FaultFrameDecoder decode = [&asked](const std::string& id, const std::vector<uint8_t>&) {
        asked.push_back(id);
        return std::vector<FaultFrameField>{};
    };
    std::string body;
    TEST_ASSERT_TRUE(rest::buildFaultFramesPayload(log.snapshot(), decode, body));
    JsonDocument doc = parse(body);
    TEST_ASSERT_TRUE(doc["records"][0]["time"].is<const char*>());
    TEST_ASSERT_TRUE(doc["records"][0]["decoded_unverified"].isNull());
    TEST_ASSERT_TRUE(doc["records"][1]["truncated"].as<bool>());
    TEST_ASSERT_EQUAL_size_t(1, asked.size());
    TEST_ASSERT_EQUAL_STRING("gone", asked[0].c_str());

    // No decoder at all (a build without one) is the same as a decoder that finds nothing.
    TEST_ASSERT_TRUE(rest::buildFaultFramesPayload(log.snapshot(), nullptr, body));
    TEST_ASSERT_EQUAL_size_t(2, parse(body)["records"].as<JsonArray>().size());
}

static void test_an_empty_fault_log_is_an_empty_list_and_the_size_bound_is_enforced() {
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    faultlog::FaultFrameLog log(st);
    log.begin();
    std::string body;
    TEST_ASSERT_TRUE(rest::buildFaultFramesPayload(log.snapshot(), nullptr, body));
    TEST_ASSERT_EQUAL_size_t(0, parse(body)["records"].as<JsonArray>().size());

    for (uint32_t i = 0; i < 8; ++i) {
        log.push("dev1", faultRecord(FaultRecordReason::StatusChanged, 2, i, faultlog::kFrameBytes), 0, i);
    }
    TEST_ASSERT_FALSE(rest::buildFaultFramesPayload(log.snapshot(), nullptr, body, 200));
}

static void test_a_full_ring_of_fully_decoded_records_fits_the_response_bound() {
    // The worst case the endpoint can meet: eight records, each a full-size frame with all six
    // values decoded. It has to fit kMaxResponseBytes or the endpoint answers 500 when it matters.
    faultlog::Storage st;
    std::memset(&st, 0, sizeof st);
    faultlog::FaultFrameLog log(st);
    log.begin();
    for (uint32_t i = 0; i < 8; ++i) {
        // A device id at the full stored width, so the bound is tested at its real worst case.
        log.push(std::string(faultlog::kDeviceIdBytes - 1, 'x'), faultRecord(FaultRecordReason::ErrorWordsChanged, 65535, i, faultlog::kFrameBytes), 1700000000, i);
    }
    rest::FaultFrameDecoder decode = [](const std::string&, const std::vector<uint8_t>&) {
        return std::vector<FaultFrameField>{{"residual_current_at_fault", 65534.999, "A"},
                                            {"grid_impedance_at_fault", 65534.999, "ohm"},
                                            {"grid_frequency_at_fault", 655.35, "Hz"},
                                            {"grid_voltage_at_fault", 6553.4, "V"},
                                            {"temperature_at_fault", -3276.8, "C"},
                                            {"pv1_voltage_at_fault", 6553.4, "V"}};
    };
    std::string body;
    TEST_ASSERT_TRUE(rest::buildFaultFramesPayload(log.snapshot(), decode, body));
    TEST_ASSERT_TRUE(body.size() < rest::kMaxResponseBytes);
}

/// `error_raw` sits beside status_code / error_code, which REST serves in the status payload.
static std::string statusJson(Rig& r, const DeviceState& state) {
    std::string json;
    TEST_ASSERT_TRUE(rest::buildStatusPayload(state, "eversolar_legacy", makeBridge(),
                                              r.diagnostics.snapshot(), &eversolar::descriptor(),
                                              g_now, {}, json));
    return json;
}

// CSRF. Basic auth is ambient: once typed into the browser's prompt, any page can make the
// browser send it. What a page cannot forge is where the browser says the request came from.
static void test_cross_site_requests_are_told_apart_from_the_bridges_own_page() {
    using heliograph::rest::isCrossSiteRequest;
    // The bridge's own page on its plain-HTTP address: no Sec-Fetch-Site (browsers send it only
    // to a secure origin), Origin equal to Host -- by IP, by mDNS name, on a non-default port.
    TEST_ASSERT_FALSE(isCrossSiteRequest("", "http://192.168.20.254", "192.168.20.254"));
    TEST_ASSERT_FALSE(isCrossSiteRequest("", "http://heliograph.local", "heliograph.local"));
    TEST_ASSERT_FALSE(isCrossSiteRequest("", "http://10.0.0.5:8080", "10.0.0.5:8080"));
    // Behind a TLS reverse proxy: the scheme differs from what the bridge speaks; the host does
    // not. And there the browser does send Sec-Fetch-Site, which then decides alone.
    TEST_ASSERT_FALSE(isCrossSiteRequest("", "https://solar.example.nl", "solar.example.nl"));
    TEST_ASSERT_FALSE(isCrossSiteRequest("same-origin", "https://solar.example.nl", "10.0.0.5"));
    TEST_ASSERT_FALSE(isCrossSiteRequest("none", "", "solar.example.nl"));

    // Not a browser: curl, Home Assistant's rest_command, a script. No ambient credential to
    // abuse, so they keep working exactly as before.
    TEST_ASSERT_FALSE(isCrossSiteRequest("", "", "192.168.20.254"));

    // The attack: a page elsewhere posting to the bridge.
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "http://evil.example", "192.168.20.254"));
    TEST_ASSERT_TRUE(isCrossSiteRequest("cross-site", "https://evil.example", "solar.example.nl"));
    // Another host on the same site is still another origin.
    TEST_ASSERT_TRUE(isCrossSiteRequest("same-site", "https://ha.example.nl", "solar.example.nl"));
    // A different port on the same host is a different origin too.
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "http://192.168.20.254:8123", "192.168.20.254"));
    // Sandboxed frames and file:// pages send `null`; never our own page.
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "null", "192.168.20.254"));
    // A prefix is not a match.
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "http://192.168.20.25", "192.168.20.254"));
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "http://192.168.20.254.evil.example", "192.168.20.254"));
    // Malformed or missing parts refuse rather than accept.
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "http://", "192.168.20.254"));
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "http://192.168.20.254", ""));
    // Exact comparison. Browsers lowercase the host and drop a default port in both headers, so
    // these only ever come from a hand-made client, and they fail closed (a false reject).
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "http://Heliograph.local", "heliograph.local"));
    TEST_ASSERT_TRUE(isCrossSiteRequest("", "http://192.168.20.254:80", "192.168.20.254"));
}

// Password guessing. Five free tries per address, then a lockout that doubles; while locked out
// the right password is refused too, or the lockout would cost a guesser nothing.
static void test_wrong_admin_passwords_lock_out_the_address_that_sent_them() {
    using heliograph::rest::AuthThrottle;
    AuthThrottle t;
    const std::string a = "192.168.20.50";
    const std::string b = "192.168.20.51";
    uint64_t          now = 1000;

    for (int i = 0; i < 4; ++i) {
        t.recordFailure(a, now);
        TEST_ASSERT_EQUAL_UINT64(0, t.retryAfterMs(a, now));  // typos are free
    }
    t.recordFailure(a, now);  // the fifth
    TEST_ASSERT_EQUAL_UINT64(30000, t.retryAfterMs(a, now));
    // Per address: the owner on another machine is not locked out by someone else's typos.
    TEST_ASSERT_EQUAL_UINT64(0, t.retryAfterMs(b, now));

    now += 30000;
    TEST_ASSERT_EQUAL_UINT64(0, t.retryAfterMs(a, now));
    t.recordFailure(a, now);  // still guessing: twice as long
    TEST_ASSERT_EQUAL_UINT64(60000, t.retryAfterMs(a, now));
    for (int i = 0; i < 20; ++i) {
        now += t.retryAfterMs(a, now);
        t.recordFailure(a, now);
    }
    TEST_ASSERT_EQUAL_UINT64(15ULL * 60 * 1000, t.retryAfterMs(a, now));  // capped, no overflow

    // Waiting out the cap does not buy fresh attempts: forgiveness counts from the END of the
    // lockout, so the next failure right after it locks again, at the cap.
    now += t.retryAfterMs(a, now) + 1;
    t.recordFailure(a, now);
    TEST_ASSERT_EQUAL_UINT64(15ULL * 60 * 1000, t.retryAfterMs(a, now));

    // The right password after a lockout clears the count.
    now += t.retryAfterMs(a, now);
    t.recordSuccess(a);
    t.recordFailure(a, now);
    TEST_ASSERT_EQUAL_UINT64(0, t.retryAfterMs(a, now));
}

// The decision as authorised() makes it: lock first, then the password; only a sent credential
// counts. Each branch is one that a wiring mistake would silently break.
static void test_the_auth_decision_checks_the_lock_before_the_password() {
    using heliograph::rest::AuthThrottle;
    using heliograph::rest::AuthVerdict;
    AuthThrottle t;
    const std::string a     = "10.0.0.7";
    int               asked = 0;
    const auto wrong = [&] { ++asked; return false; };
    const auto right = [&] { ++asked; return true; };

    // No credential sent: a browser asking for the prompt. Never counted, however often.
    for (int i = 0; i < 50; ++i) {
        TEST_ASSERT_EQUAL(AuthVerdict::NoCredential, t.check(a, 1000, false, wrong));
    }
    TEST_ASSERT_EQUAL_UINT64(0, t.retryAfterMs(a, 1000));

    for (int i = 0; i < 5; ++i) {
        TEST_ASSERT_EQUAL(AuthVerdict::Wrong, t.check(a, 1000, true, wrong));
    }
    asked = 0;
    // Locked: the right password is refused, and not even checked.
    TEST_ASSERT_EQUAL(AuthVerdict::Locked, t.check(a, 1000, true, right));
    TEST_ASSERT_EQUAL(0, asked);

    TEST_ASSERT_EQUAL(AuthVerdict::Ok, t.check(a, 1000 + 30000, true, right));
    TEST_ASSERT_EQUAL_UINT64(0, t.retryAfterMs(a, 1000 + 30000));  // success cleared it
}

// A per-address table alone falls to a host with more addresses than slots: evicting a locked
// entry would hand it fresh attempts. The global limit caps guessing however many are used.
static void test_many_addresses_cannot_outguess_the_global_limit() {
    using heliograph::rest::AuthThrottle;
    AuthThrottle t;
    const uint64_t now = 5000;
    // Four addresses x five tries reaches the global twenty within the minute.
    for (int ip = 0; ip < 4; ++ip) {
        for (int k = 0; k < 5; ++k) {
            t.recordFailure("10.2.0." + std::to_string(ip), now);
        }
    }
    // Everyone is refused now, a fresh address and the owner's included, for the global lockout.
    TEST_ASSERT_EQUAL_UINT64(60000, t.retryAfterMs("10.2.0.200", now));
    TEST_ASSERT_EQUAL_UINT64(0, t.retryAfterMs("10.2.0.200", now + 60000));

    // The cheap version of the attack: many aliases, one try each, so no address ever reaches
    // its own lock and every entry is evictable. The twentieth failure locks everyone anyway.
    AuthThrottle wide;
    for (int ip = 0; ip < 19; ++ip) {
        wide.recordFailure("10.6.0." + std::to_string(ip), now);
        TEST_ASSERT_EQUAL_UINT64(0, wide.retryAfterMs("10.6.1.1", now));
    }
    wide.recordFailure("10.6.0.19", now);
    TEST_ASSERT_EQUAL_UINT64(60000, wide.retryAfterMs("10.6.1.1", now));

    // The window is a minute: nineteen now and one a minute later do not add up.
    AuthThrottle spread;
    for (int ip = 0; ip < 19; ++ip) {
        spread.recordFailure("10.7.0." + std::to_string(ip), now);
    }
    spread.recordFailure("10.7.0.19", now + 60000);
    TEST_ASSERT_EQUAL_UINT64(0, spread.retryAfterMs("10.7.1.1", now + 60000));

    // Below the limit, a fresh address is unaffected by others' lockouts.
    AuthThrottle quiet;
    for (int k = 0; k < 5; ++k) {
        quiet.recordFailure("10.3.0.1", now);
    }
    TEST_ASSERT_EQUAL_UINT64(0, quiet.retryAfterMs("10.3.0.2", now));
}

// The owner's way through an attack: an address that signed in with the right password since
// boot is not subject to the global limit -- only to its own, which still locks it at five.
static void test_an_address_that_signed_in_is_exempt_from_the_global_limit_only() {
    using heliograph::rest::AuthThrottle;
    using heliograph::rest::AuthVerdict;
    AuthThrottle   t;
    const std::string owner = "192.168.20.10";
    const uint64_t now      = 9000;
    TEST_ASSERT_EQUAL(AuthVerdict::Ok, t.check(owner, now, true, [] { return true; }));

    for (int ip = 0; ip < 20; ++ip) {  // an attack from twenty other addresses
        t.recordFailure("10.8.0." + std::to_string(ip), now);
    }
    TEST_ASSERT_EQUAL_UINT64(60000, t.retryAfterMs("10.8.1.1", now));  // a stranger: refused
    TEST_ASSERT_EQUAL(AuthVerdict::Ok, t.check(owner, now, true, [] { return true; }));

    // Not a free pass: the exempt address's own five-and-doubling still holds.
    for (int k = 0; k < 5; ++k) {
        t.check(owner, now, true, [] { return false; });
    }
    TEST_ASSERT_EQUAL(AuthVerdict::Locked, t.check(owner, now, true, [] { return true; }));

    // Only the last kTrusted addresses are remembered.
    AuthThrottle few;
    for (size_t i = 0; i <= AuthThrottle::kTrusted; ++i) {
        few.recordSuccess("10.9.0." + std::to_string(i));
    }
    for (int ip = 0; ip < 20; ++ip) {
        few.recordFailure("10.9.1." + std::to_string(ip), now);
    }
    TEST_ASSERT_EQUAL_UINT64(60000, few.retryAfterMs("10.9.0.0", now));  // pushed out
    TEST_ASSERT_EQUAL_UINT64(0, few.retryAfterMs("10.9.0.1", now));
}

static void test_eviction_prefers_unlocked_entries_and_an_unnamed_client_is_throttled() {
    using heliograph::rest::AuthThrottle;
    heliograph::rest::AuthThrottlePolicy policy;
    policy.globalMaxFailures = 1000;  // this test is about the table, not the global limit
    AuthThrottle t(policy);
    // One locked address, then more unlocked ones than there are slots.
    for (int k = 0; k < 5; ++k) {
        t.recordFailure("10.4.0.250", 1000);
    }
    for (size_t i = 0; i < AuthThrottle::kSlots + 4; ++i) {
        t.recordFailure("10.4.0." + std::to_string(i), 2000 + i);
    }
    // The locked one was the oldest, yet it is still locked: unlocked entries went first.
    TEST_ASSERT_TRUE(t.retryAfterMs("10.4.0.250", 3000) > 0);

    // An old run of typos is forgiven: quiet for longer than the longest lockout, the next
    // failure is the first again.
    AuthThrottle typos;
    for (int k = 0; k < 4; ++k) {
        typos.recordFailure("10.5.0.1", 1000);
    }
    typos.recordFailure("10.5.0.1", 1000 + 15ULL * 60 * 1000 + 1);
    TEST_ASSERT_EQUAL_UINT64(0, typos.retryAfterMs("10.5.0.1", 1000 + 15ULL * 60 * 1000 + 1));

    // A client the server could not name gets a bucket ("?"), not a free pass.
    AuthThrottle unnamed;
    for (int k = 0; k < 5; ++k) {
        unnamed.recordFailure("", 1000);
    }
    TEST_ASSERT_TRUE(unnamed.retryAfterMs("", 1000) > 0);
}

static void test_error_raw_is_in_the_rest_status_payload_as_a_string_or_null() {
    Rig r;
    r.device.payload = FakeEversolarDevice::Payload::Captured;
    auto state = r.poll();
    auto json  = statusJson(r, state);
    TEST_ASSERT_EQUAL_STRING("FF00 0000", parse(json)["error_raw"]);
    // A healthy FF000000 must not have leaked into the 0-means-healthy field.
    TEST_ASSERT_TRUE(parse(json)["error_code"].isNull());

    // A reply with no tail: null, never an empty string or zeros.
    Rig plain;
    state = plain.poll();
    json  = statusJson(plain, state);
    TEST_ASSERT_TRUE(parse(json)["error_raw"].isNull());
    TEST_ASSERT_TRUE(json.find("\"error_raw\":null") != std::string::npos);

    // Stale data: the last words are not published as current.
    state           = r.poll();
    state.dataStale = true;
    TEST_ASSERT_TRUE(parse(statusJson(r, state))["error_raw"].isNull());
}

static void test_unset_fault_flags_are_null_in_the_rest_measurements() {
    Rig r;
    r.device.payload = FakeEversolarDevice::Payload::UnknownMode;  // mode 7, no baseline yet
    const auto  state = r.poll();
    std::string json;
    TEST_ASSERT_TRUE(rest::buildMeasurementsPayload(state, json));
    JsonDocument doc = parse(json);
    // The key is there (the device has the channel) and the value is null: "unknown", not false.
    TEST_ASSERT_TRUE(doc["measurements"]["inverter.fault"].is<JsonObject>());
    TEST_ASSERT_TRUE(doc["measurements"]["inverter.fault"]["value"].isNull());
    TEST_ASSERT_TRUE(doc["measurements"]["inverter.error_words_changed"]["value"].isNull());
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_the_fault_log_returns_oldest_first_and_wraps_at_eight);
    RUN_TEST(test_a_repeated_baseline_does_not_evict_fault_frames);
    RUN_TEST(test_a_change_that_repeats_every_day_is_kept_once);
    RUN_TEST(test_a_corrupt_or_blank_fault_block_reads_as_empty);
    RUN_TEST(test_the_fault_log_survives_a_simulated_reboot);
    RUN_TEST(test_a_long_frame_is_truncated_and_says_so_and_a_long_id_is_cut_safely);
    RUN_TEST(test_the_fault_frames_endpoint_lists_raw_frames_and_unverified_values);
    RUN_TEST(test_a_time_is_published_when_the_clock_was_synced_and_decoding_is_optional);
    RUN_TEST(test_an_empty_fault_log_is_an_empty_list_and_the_size_bound_is_enforced);
    RUN_TEST(test_a_full_ring_of_fully_decoded_records_fits_the_response_bound);
    RUN_TEST(test_cross_site_requests_are_told_apart_from_the_bridges_own_page);
    RUN_TEST(test_wrong_admin_passwords_lock_out_the_address_that_sent_them);
    RUN_TEST(test_the_auth_decision_checks_the_lock_before_the_password);
    RUN_TEST(test_many_addresses_cannot_outguess_the_global_limit);
    RUN_TEST(test_an_address_that_signed_in_is_exempt_from_the_global_limit_only);
    RUN_TEST(test_eviction_prefers_unlocked_entries_and_an_unnamed_client_is_throttled);
    RUN_TEST(test_error_raw_is_in_the_rest_status_payload_as_a_string_or_null);
    RUN_TEST(test_unset_fault_flags_are_null_in_the_rest_measurements);
    RUN_TEST(test_config_response_contains_no_secret_anywhere);
    RUN_TEST(test_config_reports_whether_a_secret_is_set);
    RUN_TEST(test_a_serial_override_round_trips_through_a_patch);
    RUN_TEST(test_an_unknown_parity_is_refused_rather_than_defaulted);
    RUN_TEST(test_serial_bounds_are_checked_only_when_the_override_is_on);
    RUN_TEST(test_switching_driver_drops_a_line_override_it_did_not_ask_for);
    RUN_TEST(test_a_patch_that_sets_both_keeps_the_line_it_asked_for);
    RUN_TEST(test_an_unrelated_save_leaves_the_line_override_alone);
    RUN_TEST(test_changing_the_serial_override_requires_a_reboot);
    RUN_TEST(test_additional_devices_round_trip_through_a_patch);
    RUN_TEST(test_sending_the_list_replaces_it_and_omitting_it_does_not);
    RUN_TEST(test_an_extra_device_must_name_a_driver);
    RUN_TEST(test_the_device_count_is_bounded);
    RUN_TEST(test_adding_a_device_requires_a_reboot);
    RUN_TEST(test_devices_on_one_bus_get_distinct_ids_without_a_serial);
    RUN_TEST(test_a_serial_number_outranks_the_address);
    RUN_TEST(test_a_device_id_carries_only_topic_and_path_safe_characters);
    RUN_TEST(test_a_lone_device_without_either_keeps_the_bare_driver_id);
    RUN_TEST(test_re_adding_an_id_returns_the_same_store_rather_than_failing);
    RUN_TEST(test_the_device_manager_refuses_past_its_cap);
    RUN_TEST(test_every_canonical_channel_at_once_fits_the_rest_bound);
    RUN_TEST(test_the_status_payload_reports_the_address_and_how_it_was_obtained);
    RUN_TEST(test_the_status_payload_publishes_the_device_cap);
    RUN_TEST(test_only_a_device_that_is_online_valid_and_fresh_is_answering);
    RUN_TEST(test_an_empty_fleet_reports_no_readings_rather_than_zero);
    RUN_TEST(test_the_status_payload_totals_every_polled_device);
    RUN_TEST(test_a_device_that_reports_nothing_does_not_count_towards_a_total);
    RUN_TEST(test_a_stale_reading_leaves_the_total_and_the_device_is_not_answering);
    RUN_TEST(test_the_night_state_reports_no_production);
    RUN_TEST(test_totals_over_no_devices_are_null_not_zero);
    RUN_TEST(test_a_full_bus_of_summaries_still_fits);
    RUN_TEST(test_the_status_payload_reports_devices_that_did_not_start);
    RUN_TEST(test_the_problem_list_is_always_present);
    RUN_TEST(test_a_device_payload_says_when_it_last_answered);
    RUN_TEST(test_a_stored_out_of_range_option_is_healed_not_fatal);
    RUN_TEST(test_an_asserted_out_of_range_option_is_left_for_the_caller);
    RUN_TEST(test_a_stored_out_of_range_extra_device_option_is_healed);
    RUN_TEST(test_reboot_required_flag_is_patch_only);
    RUN_TEST(test_reboot_required_only_for_boot_time_settings);
    RUN_TEST(test_patch_leaves_absent_fields_alone);
    RUN_TEST(test_patch_sets_a_password);
    RUN_TEST(test_read_only_mode_survives_a_get_patch_round_trip);
    RUN_TEST(test_read_only_mode_is_untouched_by_an_unrelated_patch);
    RUN_TEST(test_explicit_null_clears_a_password);
    RUN_TEST(test_a_rejected_patch_changes_nothing);
    RUN_TEST(test_invalid_json_is_refused);
    RUN_TEST(test_out_of_range_values_are_refused);
    RUN_TEST(test_modbus_write_cannot_be_enabled);
    RUN_TEST(test_a_label_is_reported_beside_the_id_never_instead_of_it);
    RUN_TEST(test_no_label_means_no_key_at_all);
    RUN_TEST(test_the_fleet_entry_carries_the_label);
    RUN_TEST(test_a_label_may_not_carry_control_characters);
    RUN_TEST(test_the_label_limit_counts_characters_not_bytes);
    RUN_TEST(test_renaming_a_device_needs_a_restart);
    RUN_TEST(test_diagnostics_unit_id_must_differ_from_the_inverter);
    RUN_TEST(test_max_clients_is_bounded_at_both_ends);
    RUN_TEST(test_idle_timeout_of_zero_means_never_and_is_allowed);
    RUN_TEST(test_client_limits_require_a_restart);
    RUN_TEST(test_stored_settings_reach_the_server_config);
    RUN_TEST(test_an_idle_timeout_of_zero_stays_zero_at_the_server);
    RUN_TEST(test_a_value_too_large_for_the_field_is_refused_not_wrapped);
    RUN_TEST(test_driver_options_are_opaque_to_the_config_model);
    RUN_TEST(test_an_option_orphaned_by_a_driver_change_is_dropped);
    RUN_TEST(test_an_existing_orphan_is_dropped_even_without_a_driver_change);
    RUN_TEST(test_an_unknown_option_supplied_by_the_patch_survives_to_be_reported);
    RUN_TEST(test_a_value_the_driver_no_longer_accepts_is_healed_to_the_default);
    RUN_TEST(test_a_bad_value_supplied_by_the_patch_is_left_for_the_validator);
    RUN_TEST(test_echoing_a_stored_bad_value_still_heals);
    RUN_TEST(test_a_typo_d_driver_id_destroys_no_options);
    RUN_TEST(test_an_empty_driver_id_keeps_the_options);
    RUN_TEST(test_patching_one_option_keeps_the_others_on_the_same_driver);
    RUN_TEST(test_driver_options_are_validated_against_the_driver);
    RUN_TEST(test_an_unset_option_falls_back_to_the_declared_default);
    RUN_TEST(test_driver_options_reach_the_driver);
    RUN_TEST(test_driver_id_defaults_to_empty_not_to_a_manufacturer);
    RUN_TEST(test_defaults_are_valid_and_read_only);
    RUN_TEST(test_hostname_must_be_a_valid_dns_label);
    RUN_TEST(test_log_level_gates_output);
    RUN_TEST(test_raw_frames_are_trace_only);
    RUN_TEST(test_modbus_config_is_actually_applied);
    RUN_TEST(test_modbus_write_stays_off_whatever_the_config_says);
    RUN_TEST(test_status_payload);
    RUN_TEST(test_status_reports_unknown_before_the_first_poll);
    RUN_TEST(test_stale_status_is_null);
    RUN_TEST(test_a_stale_reading_keeps_its_last_value_beside_a_null_value);
    RUN_TEST(test_error_payload_is_uniform);
    RUN_TEST(test_provision_payload_escapes_the_hostname);
    RUN_TEST(test_devices_payload);
    RUN_TEST(test_measurements_payload_omits_unsupported);
    RUN_TEST(test_drivers_payload_drives_the_wizard);
    RUN_TEST(test_drivers_payload_keeps_headroom);
    RUN_TEST(test_a_save_refused_for_size_says_so);
    RUN_TEST(test_poll_duration_math);
    RUN_TEST(test_diagnostics_last_successful_poll_is_null_until_the_first_success);
    RUN_TEST(test_poll_duration_payload_absent_until_sampled);
    RUN_TEST(test_breadcrumbs_cold_then_warm);
    RUN_TEST(test_breadcrumbs_corruption_reads_as_cold);
    RUN_TEST(test_a_life_past_the_32_bit_millisecond_wrap_is_recorded_whole);
    RUN_TEST(test_a_record_written_under_the_millisecond_schema_reads_as_cold);
    RUN_TEST(test_the_heartbeat_never_moves_backwards);
    RUN_TEST(test_breadcrumbs_payload_shapes);
    RUN_TEST(test_diagnostics_payload_has_no_secrets);
    RUN_TEST(test_diagnostics_report_stack_marks_and_fragmentation);
    RUN_TEST(test_psram_is_reported_when_the_board_has_it);
    RUN_TEST(test_psram_is_null_on_a_board_without_it);
    RUN_TEST(test_wifi_power_save_is_reported_when_read);
    RUN_TEST(test_wifi_power_save_is_absent_before_the_driver_is_up);
    RUN_TEST(test_prometheus_reports_psram_only_when_present);
    RUN_TEST(test_mqtt_publish_failures_are_counted_and_published);
    RUN_TEST(test_prometheus_exports_the_publish_failure_counter);
    RUN_TEST(test_coredump_is_reported_when_one_is_stored);
    RUN_TEST(test_coredump_details_are_null_when_none_is_stored);
    RUN_TEST(test_a_crash_reports_why_and_where_without_an_elf);
    RUN_TEST(test_the_cause_table_answers_both_questions_consistently);
    RUN_TEST(test_a_zero_cause_is_reported_as_no_cause);
    RUN_TEST(test_a_fault_address_is_only_reported_where_it_means_something);
    RUN_TEST(test_a_dump_without_extra_info_reports_null_not_zero);
    RUN_TEST(test_an_unknown_cause_keeps_its_number);
    RUN_TEST(test_a_nameless_coredump_still_reports_present);
    RUN_TEST(test_prometheus_always_reports_the_coredump_flag);
    RUN_TEST(test_stack_marks_are_null_before_the_first_sample);
    RUN_TEST(test_oversized_response_is_refused);
    RUN_TEST(test_prometheus_stack_and_fragmentation_gauges);
    RUN_TEST(test_prometheus_exports_current_readings);
    RUN_TEST(test_prometheus_omits_unknown_rather_than_exporting_zero);
    RUN_TEST(test_prometheus_omits_relays_on_a_board_without_them);
    RUN_TEST(test_prometheus_exports_relay_and_drm_state);
    RUN_TEST(test_prometheus_labelled_family_declares_help_once);
    RUN_TEST(test_prometheus_omits_drm_mode_without_roles);
    RUN_TEST(test_prometheus_omits_ntp_timestamp_until_synced);
    RUN_TEST(test_prometheus_has_no_high_cardinality_labels);
    RUN_TEST(test_prometheus_naming_conventions);
    RUN_TEST(test_every_inverter_series_carries_its_device_label);
    RUN_TEST(test_help_and_type_appear_once_per_family_across_devices);
    RUN_TEST(test_a_family_no_device_reports_has_no_header);
    RUN_TEST(test_each_device_gets_the_next_unit_id);
    RUN_TEST(test_one_device_is_unchanged_at_the_configured_unit_id);
    RUN_TEST(test_the_run_stops_at_the_diagnostics_unit);
    RUN_TEST(test_the_run_stops_at_the_last_valid_slave_address);
    RUN_TEST(test_each_unit_id_reads_its_own_devices_registers);
    RUN_TEST(test_unit_zero_and_255_read_the_first_device);
    RUN_TEST(test_a_unit_below_the_base_has_no_map);
    RUN_TEST(test_a_slot_with_no_device_answers_with_no_readings);
    RUN_TEST(test_maps_are_allocated_per_served_device);
    RUN_TEST(test_the_diagnostics_unit_keeps_a_map_when_no_inverter_started);
    RUN_TEST(test_reconfiguring_does_not_accumulate_maps);
    RUN_TEST(test_prometheus_build_info_carries_the_version);
    RUN_TEST(test_the_mock_hybrid_also_exports);
    RUN_TEST(test_status_payload_reports_clock_sync_state);
    RUN_TEST(test_capture_payload_renders_hex_the_way_the_docs_do);
    RUN_TEST(test_capture_payload_echoes_the_line_it_listened_at);
    RUN_TEST(test_driver_capture_payload_labels_each_frame_with_its_direction);
    RUN_TEST(test_driver_capture_payload_says_what_ended_each_record);
    RUN_TEST(test_driver_capture_payload_counts_requests_against_replies);
    RUN_TEST(test_an_empty_capture_query_is_the_documented_default);
    RUN_TEST(test_mode_defaults_to_passive_and_only_two_values_are_accepted);
    RUN_TEST(test_driver_mode_refuses_every_line_parameter_by_name);
    RUN_TEST(test_the_same_line_parameters_are_accepted_in_passive_mode);
    RUN_TEST(test_the_window_bounds_hold_at_their_edges);
    RUN_TEST(test_driver_mode_has_a_lower_frame_ceiling_than_passive);
    RUN_TEST(test_the_line_bounds_are_enforced);
    RUN_TEST(test_a_number_that_is_not_a_number_is_refused_by_its_range);
    RUN_TEST(test_a_refused_request_leaves_nothing_behind);
    RUN_TEST(test_a_failed_capture_carries_its_reason);
    RUN_TEST(test_a_capture_filled_to_its_byte_ceiling_fits_in_the_response);
    RUN_TEST(test_restore_preview_carries_the_file_and_the_changes);
    RUN_TEST(test_restore_preview_omits_an_absent_export_date);
    RUN_TEST(test_restore_preview_of_a_real_backup_leaks_no_password);
    RUN_TEST(test_restore_result_reports_a_missing_undo_separately);
    RUN_TEST(test_undo_preview_lists_the_changes_and_says_when_there_is_nothing_to_switch_to);
    RUN_TEST(test_a_driver_query_needs_a_configured_device_and_a_query_it_lists);
    RUN_TEST(test_a_driver_query_runs_on_the_bus_task_and_reports_raw_hex);
    RUN_TEST(test_the_driver_query_runner_refuses_unknown_devices_and_queries);
    RUN_TEST(test_a_silent_driver_query_has_no_rx_and_no_payload_in_the_report);
    RUN_TEST(test_an_unused_driver_query_runner_reports_idle_and_the_catalog_only);
    RUN_TEST(test_a_register_read_needs_only_an_address);
    RUN_TEST(test_a_register_read_takes_unit_space_and_count);
    RUN_TEST(test_a_register_read_refuses_what_is_not_a_plain_number);
    RUN_TEST(test_a_register_read_runs_on_the_bus_task_and_reports_the_words);
    RUN_TEST(test_the_register_reader_sends_nothing_but_reads);
    RUN_TEST(test_a_register_read_fits_only_a_bus_where_every_driver_speaks_modbus);
    RUN_TEST(test_a_silent_unit_is_reported_as_a_timeout_with_no_values);
    RUN_TEST(test_a_register_read_payload_carries_the_raw_words);
    RUN_TEST(test_an_unused_register_reader_reports_idle_and_nothing_else);
    RUN_TEST(test_a_chain_is_set_up_one_device_at_a_time_without_unplugging);
    RUN_TEST(test_two_devices_on_one_address_are_never_written);
    RUN_TEST(test_a_serial_that_changes_between_reads_is_not_written);
    RUN_TEST(test_another_device_than_the_confirmed_one_is_not_written);
    RUN_TEST(test_an_occupied_target_address_is_not_written);
    RUN_TEST(test_a_device_without_a_usable_serial_is_not_written);
    RUN_TEST(test_read_only_mode_stops_the_write_and_not_the_reads);
    RUN_TEST(test_a_device_that_needs_a_power_cycle_is_verified_after_it);
    RUN_TEST(test_the_outcome_is_what_the_bus_shows_and_not_the_echo);
    RUN_TEST(test_a_device_that_switches_a_little_later_is_still_seen_to_move);
    RUN_TEST(test_an_exception_that_does_not_rule_out_the_write_is_checked);
    RUN_TEST(test_a_second_device_seen_once_is_not_forgotten);
    RUN_TEST(test_another_device_at_the_new_address_is_not_a_move);
    RUN_TEST(test_a_missing_second_read_stops_the_change);
    RUN_TEST(test_a_target_without_a_serial_is_still_in_use);
    RUN_TEST(test_a_finished_change_does_not_run_again);
    RUN_TEST(test_a_serial_with_a_space_or_a_control_byte_is_refused);
    RUN_TEST(test_one_missed_request_does_not_make_the_old_address_look_empty);
    RUN_TEST(test_every_transaction_waits_for_the_gap);
    RUN_TEST(test_the_line_is_set_only_when_the_request_carries_one);
    RUN_TEST(test_the_runner_takes_one_request_and_only_a_sane_one);
    RUN_TEST(test_an_address_request_is_checked_before_it_reaches_the_bus);
    RUN_TEST(test_an_unverified_address_register_needs_the_explicit_yes);
    RUN_TEST(test_the_address_payload_says_what_was_asked_and_what_was_found);
    RUN_TEST(test_the_mic_profile_names_its_address_register);
    RUN_TEST(test_a_refused_register_read_reports_the_exception_code);
    return UNITY_END();
}
