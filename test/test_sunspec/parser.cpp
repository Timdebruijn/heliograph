// SPDX-License-Identifier: MIT
//
// SunSpec decoding. The offsets came from the official model definitions, but the rules that
// actually keep a reading correct are the scale factor and the not-implemented sentinels --
// get either wrong and the bridge publishes a confident number that is simply false. Those
// are what this file pins hardest.

#include <unity.h>

#include <limits>
#include <vector>

#include "drivers/sunspec/sunspec_parser.h"

using namespace heliograph::sunspec;


namespace {

/// A model 103 block with every point not-implemented, so each test can set exactly the ones
/// it cares about and nothing leaks in from a neighbouring offset.
std::vector<uint16_t> blankInverter() {
    std::vector<uint16_t> b(inverter::kMinRegisters + 1, kNotImplementedU16);
    b[0] = kModelInverterThreePhase;
    b[1] = 50;
    // Signed points carry the int16 sentinel, NOT the uint16 one: 0xFFFF in an int16 point
    // is simply -1, a perfectly valid reading. Getting this wrong in the fixture is the same
    // mistake a device firmware can make, and it is why the two sentinels are kept distinct.
    b[inverter::kW]      = kNotImplementedS16;
    b[inverter::kDCW]    = kNotImplementedS16;
    b[inverter::kTmpCab] = kNotImplementedS16;
    // Scale factors have their own sentinel.
    b[inverter::kA_SF]   = kNotImplementedS16;
    b[inverter::kV_SF]   = kNotImplementedS16;
    b[inverter::kW_SF]   = kNotImplementedS16;
    b[inverter::kHz_SF]  = kNotImplementedS16;
    b[inverter::kWH_SF]  = kNotImplementedS16;
    b[inverter::kDCW_SF] = kNotImplementedS16;
    b[inverter::kTmp_SF] = kNotImplementedS16;
    return b;
}

uint16_t sf(int exponent) { return static_cast<uint16_t>(static_cast<int16_t>(exponent)); }

}  // namespace

static void test_model_ids() {
    TEST_ASSERT_TRUE(isInverterModel(101));
    TEST_ASSERT_TRUE(isInverterModel(102));
    TEST_ASSERT_TRUE(isInverterModel(103));
    TEST_ASSERT_FALSE(isInverterModel(1));    // common model
    TEST_ASSERT_FALSE(isInverterModel(120));  // nameplate
}

// The whole point of a scale factor: the same raw register means different things.
static void test_scale_factor_is_applied_with_its_sign() {
    auto b = blankInverter();
    b[inverter::kW]    = 1234;
    b[inverter::kW_SF] = sf(0);
    InverterReadings r;
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_TRUE(r.hasAcPower);
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 1234.0, r.acPowerW);

    b[inverter::kW_SF] = sf(-1);  // x0.1
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 123.4, r.acPowerW);

    b[inverter::kW_SF] = sf(2);  // x100
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 123400.0, r.acPowerW);
}

// AC power is int16: a device exporting nothing and importing must not read as +64 kW.
static void test_signed_points_decode_negative() {
    auto b = blankInverter();
    b[inverter::kW]    = static_cast<uint16_t>(static_cast<int16_t>(-250));
    b[inverter::kW_SF] = sf(0);
    InverterReadings r;
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_DOUBLE_WITHIN(0.001, -250.0, r.acPowerW);
}

// An unusable scale factor makes the value ABSENT, never unscaled. Publishing the raw number
// would be wrong by an unknown power of ten while looking perfectly plausible.
static void test_a_missing_scale_factor_drops_the_value() {
    auto b = blankInverter();
    b[inverter::kW]    = 1234;
    b[inverter::kW_SF] = kNotImplementedS16;
    InverterReadings r;
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_FALSE(r.hasAcPower);
}

static void test_not_implemented_values_are_absent_not_zero() {
    auto b = blankInverter();
    // Real scale factors, but the values themselves are not implemented.
    b[inverter::kW_SF]  = sf(0);
    b[inverter::kV_SF]  = sf(-1);
    b[inverter::kHz_SF] = sf(-2);
    InverterReadings r;
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_FALSE(r.hasAcPower);     // int16 sentinel
    TEST_ASSERT_FALSE(r.hasAcVoltage);   // uint16 sentinel
    TEST_ASSERT_FALSE(r.hasFrequency);
    TEST_ASSERT_FALSE(r.hasState);
}

static void test_an_absurd_scale_factor_is_refused() {
    auto b = blankInverter();
    b[inverter::kW]    = 100;
    b[inverter::kW_SF] = sf(30);  // outside the documented -10..10
    InverterReadings r;
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_FALSE(r.hasAcPower);
}

// Lifetime energy is a 32-bit accumulator in watt-hours; the canonical channel is kWh.
static void test_lifetime_energy_is_converted_to_kwh() {
    auto b = blankInverter();
    b[inverter::kWH]     = 0x0021;  // 0x0021E240 = 2 220 608 Wh
    b[inverter::kWH + 1] = 0xE240;
    b[inverter::kWH_SF]  = sf(0);
    InverterReadings r;
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_TRUE(r.hasEnergyTotal);
    TEST_ASSERT_DOUBLE_WITHIN(0.001, 2220.608, r.energyTotalKwh);
}

// 0 is the specification's "not implemented" for an accumulator, like 0x8000/0xFFFF for the
// 16-bit types. This test used to pin the opposite ("a brand-new inverter really has produced
// zero"), but a device without the counter then reported 0 kWh lifetime forever, and Home
// Assistant's total_increasing sensor saw the total collapse to 0 whenever it alternated. A
// new unit reads unknown until its first watt-hour instead; one watt-hour later it is a value.
static void test_a_zero_accumulator_is_not_implemented_not_zero() {
    auto b = blankInverter();
    b[inverter::kWH]     = 0;
    b[inverter::kWH + 1] = 0;
    b[inverter::kWH_SF]  = sf(0);
    InverterReadings r;
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_FALSE(r.hasEnergyTotal);

    b[inverter::kWH + 1] = 1;  // one watt-hour: a reading
    TEST_ASSERT_TRUE(decodeInverter(b.data(), b.size(), r));
    TEST_ASSERT_TRUE(r.hasEnergyTotal);
    TEST_ASSERT_DOUBLE_WITHIN(0.0001, 0.001, r.energyTotalKwh);
}

// A short read must never be decoded from whatever happened to be in the buffer.
static void test_a_truncated_block_is_refused() {
    auto             b = blankInverter();
    InverterReadings r;
    TEST_ASSERT_FALSE(decodeInverter(b.data(), inverter::kMinRegisters - 1, r));
    TEST_ASSERT_FALSE(decodeInverter(nullptr, 100, r));
}

static void test_common_model_strings() {
    std::vector<uint16_t> b(common::kMinRegisters, 0);
    b[0] = kModelCommon;
    b[1] = 66;
    // "Acme" then NUL padding, big-endian register pairs.
    b[common::kMn]     = ('A' << 8) | 'c';
    b[common::kMn + 1] = ('m' << 8) | 'e';
    b[common::kSN]     = ('1' << 8) | '2';
    b[common::kSN + 1] = ('3' << 8) | '\0';

    CommonIdentity id;
    TEST_ASSERT_TRUE(decodeCommon(b.data(), b.size(), id));
    TEST_ASSERT_EQUAL_STRING("Acme", id.manufacturer.c_str());
    TEST_ASSERT_EQUAL_STRING("123", id.serial.c_str());
}

static void test_common_model_too_short_is_refused() {
    std::vector<uint16_t> b(10, 0);
    CommonIdentity        id;
    TEST_ASSERT_FALSE(decodeCommon(b.data(), b.size(), id));
}

// --- model 123, immediate controls ---------------------------------------------------------

namespace {
std::vector<uint16_t> controlsBlock(int sf, uint16_t limit, uint16_t ena, uint16_t conn) {
    std::vector<uint16_t> b(controls::kMinRegisters, kNotImplementedU16);
    b[controls::kWMaxLimPct]    = limit;
    b[controls::kWMaxLim_Ena]   = ena;
    b[controls::kConn]          = conn;
    b[controls::kWMaxLimPct_SF] = static_cast<uint16_t>(static_cast<int16_t>(sf));
    return b;
}
}  // namespace

static void test_controls_decode_with_the_scale_factor() {
    const auto       b = controlsBlock(-1, 875, controls::kEnabled, controls::kConnect);
    ControlsReadings c;
    TEST_ASSERT_TRUE(decodeControls(b.data(), b.size(), c));
    TEST_ASSERT_TRUE(c.hasPowerLimit);
    TEST_ASSERT_DOUBLE_WITHIN(0.01, 87.5, c.powerLimitPct);
    TEST_ASSERT_TRUE(c.hasLimitEnabled);
    TEST_ASSERT_TRUE(c.limitEnabled);
    TEST_ASSERT_TRUE(c.hasConnection);
    TEST_ASSERT_TRUE(c.connected);
}

/// The enums carry no scale factor, so only their sentinel can make them absent -- and anything
/// that is neither 0 nor 1 has no defined meaning. Guessing "non-zero is on" is how a
/// disconnected inverter gets reported as connected.
static void test_an_out_of_range_enum_is_absent_rather_than_true() {
    auto b = controlsBlock(0, 50, 7, 9);
    ControlsReadings c;
    TEST_ASSERT_TRUE(decodeControls(b.data(), b.size(), c));
    TEST_ASSERT_FALSE(c.hasLimitEnabled);
    TEST_ASSERT_FALSE(c.hasConnection);
}

static void test_a_truncated_controls_block_is_refused() {
    std::vector<uint16_t> b(controls::kMinRegisters - 1, 0);
    ControlsReadings      c;
    TEST_ASSERT_FALSE(decodeControls(b.data(), b.size(), c));
}

static void test_the_limit_is_bounded_by_the_standard_not_by_the_register() {
    ScaleFactor sf = decodeScaleFactor(0);  // exponent 0
    const auto  b  = limitBounds(sf);
    TEST_ASSERT_TRUE(b.usable);
    TEST_ASSERT_EQUAL_DOUBLE(0.0, b.minimum);
    // A uint16 could carry 65534, but WMaxLimPct is a percentage of nameplate: above 100 the
    // standard defines nothing.
    TEST_ASSERT_EQUAL_DOUBLE(100.0, b.maximum);
    TEST_ASSERT_EQUAL_DOUBLE(1.0, b.step);
}

static void test_a_scale_factor_coarser_than_the_range_grants_nothing() {
    // sf = 3 means the smallest step the device can express is 1000%.
    const auto b = limitBounds(decodeScaleFactor(3));
    TEST_ASSERT_FALSE(b.usable);
    uint16_t raw = 0;
    TEST_ASSERT_FALSE(encodePowerLimitPct(50.0, decodeScaleFactor(3), raw));
}

static void test_encoding_rounds_rather_than_truncates() {
    uint16_t raw = 0;
    // At sf = 0 a request for 49.9% is far better served by 50 than by 49; truncation would
    // bias every setpoint downwards.
    TEST_ASSERT_TRUE(encodePowerLimitPct(49.9, decodeScaleFactor(0), raw));
    TEST_ASSERT_EQUAL_UINT16(50, raw);
    TEST_ASSERT_TRUE(encodePowerLimitPct(62.5, decodeScaleFactor(-1), raw));
    TEST_ASSERT_EQUAL_UINT16(625, raw);
}

static void test_encoding_refuses_what_it_cannot_represent() {
    uint16_t raw = 0;
    TEST_ASSERT_FALSE(encodePowerLimitPct(100.1, decodeScaleFactor(0), raw));
    TEST_ASSERT_FALSE(encodePowerLimitPct(-0.1, decodeScaleFactor(0), raw));
    // No usable exponent: nothing can be encoded at all.
    TEST_ASSERT_FALSE(encodePowerLimitPct(50.0, decodeScaleFactor(kNotImplementedS16), raw));
    // NaN must not sail through the comparisons and be cast to whatever the conversion yields.
    TEST_ASSERT_FALSE(
        encodePowerLimitPct(std::numeric_limits<double>::quiet_NaN(), decodeScaleFactor(0), raw));
}

/// The value that would land on the not-implemented sentinel must never be written: it would
/// tell the device "no value" while the caller believes a limit was set.
static void test_encoding_never_produces_the_not_implemented_sentinel() {
    uint16_t raw = 0;
    // sf = -3 puts 65.535% at exactly 65535.
    TEST_ASSERT_FALSE(encodePowerLimitPct(65.535, decodeScaleFactor(-3), raw));
    // The neighbour below is fine.
    TEST_ASSERT_TRUE(encodePowerLimitPct(65.534, decodeScaleFactor(-3), raw));
    TEST_ASSERT_EQUAL_UINT16(65534, raw);
}

void run_sunspec_parser() {
    RUN_TEST(test_model_ids);
    RUN_TEST(test_scale_factor_is_applied_with_its_sign);
    RUN_TEST(test_signed_points_decode_negative);
    RUN_TEST(test_a_missing_scale_factor_drops_the_value);
    RUN_TEST(test_not_implemented_values_are_absent_not_zero);
    RUN_TEST(test_an_absurd_scale_factor_is_refused);
    RUN_TEST(test_lifetime_energy_is_converted_to_kwh);
    RUN_TEST(test_a_zero_accumulator_is_not_implemented_not_zero);
    RUN_TEST(test_a_truncated_block_is_refused);
    RUN_TEST(test_common_model_strings);
    RUN_TEST(test_common_model_too_short_is_refused);
    RUN_TEST(test_controls_decode_with_the_scale_factor);
    RUN_TEST(test_an_out_of_range_enum_is_absent_rather_than_true);
    RUN_TEST(test_a_truncated_controls_block_is_refused);
    RUN_TEST(test_the_limit_is_bounded_by_the_standard_not_by_the_register);
    RUN_TEST(test_a_scale_factor_coarser_than_the_range_grants_nothing);
    RUN_TEST(test_encoding_rounds_rather_than_truncates);
    RUN_TEST(test_encoding_refuses_what_it_cannot_represent);
    RUN_TEST(test_encoding_never_produces_the_not_implemented_sentinel);
}
