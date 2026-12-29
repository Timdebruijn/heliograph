// SPDX-License-Identifier: MIT
// Which configured devices get started, and which are refused before they can do damage.
//
// The rule is not cosmetic. For a driver that cannot share a bus, begin() IS the damage: the AA55
// handshake opens with a bus-wide RE_REGISTER broadcast, so a second instance starting up tells the
// first, already-polling inverter to forget its address. Every case below describes a bus that
// would be corrupted if the answer were wrong.

#include <unity.h>

#include <string>

#include "app/device_plan.h"
#include "config/configuration.h"
#include "drivers/driver_registry.h"

using namespace heliograph;

void setUp() {}
void tearDown() {}

namespace {

/// A registry with two drivers: one that can share the bus and one that cannot.
DriverRegistry makeRegistry() {
    DriverRegistry registry;

    DriverDescriptor shareable;
    shareable.id                     = "modbus_profile";
    shareable.supportsMultipleDevices = true;
    registry.registerDriver(shareable, [](Transport&, const DriverOptions&) { return nullptr; });

    DriverDescriptor exclusive;
    exclusive.id                      = "eversolar_legacy";
    exclusive.supportsMultipleDevices = false;
    registry.registerDriver(exclusive, [](Transport&, const DriverOptions&) { return nullptr; });

    return registry;
}

/// A configuration with `driver` set and however many additional devices are named.
Configuration configWith(const std::string& first, const std::vector<std::string>& extra,
                         const std::vector<std::string>& labels = {}) {
    Configuration config;
    config.driver.id = first;
    for (size_t i = 0; i < extra.size(); ++i) {
        DriverSettings device;
        device.id    = extra[i];
        device.label = i < labels.size() ? labels[i] : "";
        config.additionalDevices.push_back(device);
    }
    return config;
}

}  // namespace

static void test_a_driver_that_shares_the_bus_may_appear_many_times() {
    const auto registry = makeRegistry();
    const auto config   = configWith("modbus_profile", {"modbus_profile", "modbus_profile"});
    const auto plan     = app::planDevices(config, "modbus_profile",
        registry);

    // Several identical devices on one bus is the case multi-device support exists for.
    // Refusing any of them would be the bug.
    TEST_ASSERT_EQUAL_UINT32(3, plan.size());
    for (const auto& device : plan) {
        TEST_ASSERT_TRUE(device.shouldStart());
        TEST_ASSERT_TRUE(device.problem.empty());
    }
}

static void test_a_second_exclusive_device_is_refused_before_it_can_speak() {
    const auto registry = makeRegistry();
    const auto config   = configWith("eversolar_legacy", {"eversolar_legacy"});
    const auto plan     = app::planDevices(config,
                                           "eversolar_legacy", registry);

    TEST_ASSERT_EQUAL_UINT32(2, plan.size());
    // The FIRST one keeps the bus. Which one is refused is not arbitrary: it decides which
    // inverter goes on reporting and which goes quiet.
    TEST_ASSERT_TRUE(plan[0].shouldStart());
    TEST_ASSERT_FALSE(plan[1].shouldStart());
    TEST_ASSERT_TRUE(plan[1].problem.find("only one device per bridge") != std::string::npos);
}

static void test_a_third_copy_is_refused_too_and_names_its_own_row() {
    const auto registry = makeRegistry();
    const auto config   = configWith("eversolar_legacy", {"eversolar_legacy", "eversolar_legacy"});
    const auto plan     = app::planDevices(config,
        "eversolar_legacy", registry);

    TEST_ASSERT_TRUE(plan[0].shouldStart());
    TEST_ASSERT_FALSE(plan[1].shouldStart());
    TEST_ASSERT_FALSE(plan[2].shouldStart());
    // Each refusal names its OWN row: identical messages for devices sharing a driver id are
    // useless on the very bus this exists for.
    TEST_ASSERT_TRUE(plan[1].problem.find("device 2") != std::string::npos);
    TEST_ASSERT_TRUE(plan[2].problem.find("device 3") != std::string::npos);
}

static void test_the_label_goes_in_the_refusal() {
    const auto registry = makeRegistry();
    const auto config   = configWith("eversolar_legacy", {"eversolar_legacy"}, {"Schuur"});
    const auto plan     = app::planDevices(config, "eversolar_legacy",
        registry);

    // "device 2 could not be started" sends someone to count rows on a settings page.
    // "device 2 (Schuur)" sends them to the shed.
    TEST_ASSERT_TRUE(plan[1].problem.find("device 2 (Schuur)") != std::string::npos);
}

static void test_an_unknown_driver_is_planned_and_left_to_fail_later() {
    const auto registry = makeRegistry();
    const auto config   = configWith("not_a_driver", {"not_a_driver"});
    const auto plan     = app::planDevices(config,
                                           "not_a_driver", registry);

    // The registry has no opinion, so this rule has none either: both are planned, and both
    // fail at create() with their own message. Refusing here would report the wrong reason --
    // "only one per bridge" for a driver that does not exist.
    TEST_ASSERT_EQUAL_UINT32(2, plan.size());
    TEST_ASSERT_TRUE(plan[0].shouldStart());
    TEST_ASSERT_TRUE(plan[1].shouldStart());
}

static void test_two_different_exclusive_drivers_do_not_collide() {
    const auto registry = makeRegistry();
    const auto config   = configWith("eversolar_legacy", {"modbus_profile"});
    const auto plan     = app::planDevices(config,
                                           "eversolar_legacy", registry);

    // The rule is per DRIVER, not per bus. Two different drivers each get their one instance.
    TEST_ASSERT_TRUE(plan[0].shouldStart());
    TEST_ASSERT_TRUE(plan[1].shouldStart());
}

static void test_an_empty_driver_id_leaves_it_out_of_the_plan() {
    const auto registry = makeRegistry();
    const auto config   = configWith("", {"modbus_profile"});
    const auto plan     = app::planDevices(config, "", registry);

    // Nothing configured and nothing compiled in: the additional device is device 1, not
    // device 2 with a hole where the first should be.
    TEST_ASSERT_EQUAL_UINT32(1, plan.size());
    TEST_ASSERT_EQUAL_STRING("modbus_profile", plan[0].id.c_str());
    TEST_ASSERT_EQUAL_UINT32(1, plan[0].row);
}

static void test_rows_are_numbered_as_the_settings_page_shows_them() {
    const auto registry = makeRegistry();
    const auto config   = configWith("modbus_profile", {"modbus_profile", "modbus_profile"});
    const auto plan     = app::planDevices(config, "modbus_profile",
        registry);

    TEST_ASSERT_EQUAL_UINT32(1, plan[0].row);
    TEST_ASSERT_EQUAL_UINT32(2, plan[1].row);
    TEST_ASSERT_EQUAL_UINT32(3, plan[2].row);
}

// The plan points INTO the configuration rather than copying it, so the configuration has to
// outlive the plan. This reads the options through that pointer, so the contract is exercised
// rather than merely written down.
static void test_the_options_pointer_reaches_the_configured_options() {
    const auto registry = makeRegistry();
    Configuration config;
    config.driver.id                       = "modbus_profile";
    config.driver.options["unit_id"] = "7";
    DriverSettings second;
    second.id                       = "modbus_profile";
    second.options["unit_id"] = "9";
    config.additionalDevices.push_back(second);

    const auto plan = app::planDevices(config, "modbus_profile", registry);

    TEST_ASSERT_EQUAL_UINT32(2, plan.size());
    TEST_ASSERT_NOT_NULL(plan[0].options);
    TEST_ASSERT_NOT_NULL(plan[1].options);
    // Each device's OWN options, not the first one's twice: a unit_id shared between two
    // Modbus devices is a bus where both answer to the same address.
    TEST_ASSERT_EQUAL_STRING("7", plan[0].options->at("unit_id").c_str());
    TEST_ASSERT_EQUAL_STRING("9", plan[1].options->at("unit_id").c_str());
}

static void test_describe_row_names_the_label_when_there_is_one() {
    TEST_ASSERT_EQUAL_STRING("device 1", app::describeRow(1, "").c_str());
    TEST_ASSERT_EQUAL_STRING("device 2 (Schuur)", app::describeRow(2, "Schuur").c_str());
}

/// The cases above use hand-built descriptors, which test the PLANNER. This one uses the real
/// registry, because what it is about is one real driver's answer to "may I share a bus?".
///
/// SunSpec declares a unit_id option, which only means something if several devices can differ
/// in it. Modbus RTU addresses by unit id, so several SunSpec devices on one bus is the ordinary
/// arrangement, and the driver must say it can share the bus.
///
/// It is not a hardware claim: two SunSpec devices have never shared a real bus here.
static void test_two_sunspec_devices_on_different_unit_ids_both_start() {
    DriverRegistry registry;
    registerBuiltinDrivers(registry);

    Configuration config;
    config.driver.id                 = "sunspec";
    config.driver.options["unit_id"] = "1";
    DriverSettings second;
    second.id                 = "sunspec";
    second.options["unit_id"] = "2";
    config.additionalDevices.push_back(second);

    const auto plan = app::planDevices(config, "sunspec", registry);

    TEST_ASSERT_EQUAL_UINT32(2, plan.size());
    TEST_ASSERT_TRUE(plan[0].shouldStart());
    TEST_ASSERT_TRUE_MESSAGE(plan[1].shouldStart(), plan[1].problem.c_str());
}

// An inverter that is asleep is silent, so a free-looking address may be taken. Asked of the real
// Modbus-shaped descriptor: an address option with a default.
static void test_an_address_in_the_configuration_has_an_owner() {
    DriverRegistry   registry;
    DriverDescriptor d;
    d.id                      = "modbus_profile";
    d.supportsMultipleDevices = true;
    d.addressOptionKey        = "unit_id";
    DriverOption unit;
    unit.key          = "unit_id";
    unit.defaultValue = "1";
    unit.minValue     = 1;
    unit.maxValue     = 247;
    d.options         = {unit};
    registry.registerDriver(d, [](Transport&, const DriverOptions&) { return nullptr; });

    Configuration config = configWith("modbus_profile", {"modbus_profile"}, {"shed"});
    config.additionalDevices[0].options["unit_id"] = "2";
    TEST_ASSERT_EQUAL_STRING("device 1", app::addressOwner(config, registry, 1).c_str());
    TEST_ASSERT_EQUAL_STRING("device 2 (shed)", app::addressOwner(config, registry, 2).c_str());
    TEST_ASSERT_TRUE(app::addressOwner(config, registry, 3).empty());

    // Nothing configured: the application's own pick is not an owner of anything.
    TEST_ASSERT_TRUE(app::addressOwner(Configuration{}, registry, 1).empty());
    TEST_ASSERT_TRUE(app::configuredDrivers(Configuration{}, registry).empty());
    TEST_ASSERT_EQUAL_size_t(2, app::configuredDrivers(config, registry).size());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_a_driver_that_shares_the_bus_may_appear_many_times);
    RUN_TEST(test_a_second_exclusive_device_is_refused_before_it_can_speak);
    RUN_TEST(test_a_third_copy_is_refused_too_and_names_its_own_row);
    RUN_TEST(test_the_label_goes_in_the_refusal);
    RUN_TEST(test_an_unknown_driver_is_planned_and_left_to_fail_later);
    RUN_TEST(test_two_different_exclusive_drivers_do_not_collide);
    RUN_TEST(test_an_empty_driver_id_leaves_it_out_of_the_plan);
    RUN_TEST(test_rows_are_numbered_as_the_settings_page_shows_them);
    RUN_TEST(test_the_options_pointer_reaches_the_configured_options);
    RUN_TEST(test_describe_row_names_the_label_when_there_is_one);
    RUN_TEST(test_two_sunspec_devices_on_different_unit_ids_both_start);
    RUN_TEST(test_an_address_in_the_configuration_has_an_owner);
    return UNITY_END();
}
