// SPDX-License-Identifier: MIT
//
// Capability model. This is the only gate between drivers and output adapters: an output
// asks "can this device do X?" and never "which driver is this?".

#pragma once

#include <array>
#include <bitset>
#include <cstdint>

#include "measurement.h"

namespace heliograph {

enum class InverterCapability : uint8_t {
    ReadAcPower = 0,
    ReadAcVoltage,
    ReadAcCurrent,
    ReadGridFrequency,
    ReadDcPower,
    ReadDcVoltage,
    ReadDcCurrent,
    ReadEnergyToday,
    ReadEnergyTotal,
    ReadTemperature,
    ReadOperatingHours,
    ReadStatus,
    ReadErrors,
    ReadMultiplePhases,
    ReadMultipleMppts,
    ReadBatteryState,
    SetActivePowerLimit,
    SetExportLimit,
    StartStop,
    SetReactivePower,
    SetBatteryChargeLimit,
    SetBatteryDischargeLimit,
    SetBatteryOperatingMode,
    SetMinimumSoc,
    SetMaximumSoc,
    SynchronizeTime,
    _Count,
};

inline constexpr size_t kCapabilityCount = static_cast<size_t>(InverterCapability::_Count);

enum class InverterCommandType : uint8_t {
    SetActivePowerLimitPercent = 0,
    SetActivePowerLimitWatts,
    SetExportLimitWatts,
    Start,
    Stop,
    SetReactivePower,
    SetBatteryChargeLimitWatts,
    SetBatteryDischargeLimitWatts,
    SetBatteryOperatingMode,
    SetMinimumSoc,
    SetMaximumSoc,
    SynchronizeTime,
    _Count,
};

inline constexpr size_t kCommandTypeCount = static_cast<size_t>(InverterCommandType::_Count);

/// Stable snake_case name for a capability, used in the MQTT and REST capabilities payloads.
///
/// Lives next to the enum, like commandTypeName and unitSymbol, so no output adapter has to
/// reach into a sibling adapter to name a device-model value.
const char* capabilityName(InverterCapability capability);

/// Bounds for a writable numeric property. Validated centrally by the dispatcher so that
/// every driver gets range checking without implementing it.
struct NumericCapability {
    bool   supported = false;
    bool   writable  = false;
    double minimum   = 0.0;
    double maximum   = 0.0;
    double step      = 0.0;
    Unit   unit      = Unit::None;
};

/// One selectable value of an enum setpoint -- a battery work mode, an EMS mode, a load-limit
/// selector. `value` is the raw number the device expects; `label` is what a human picks.
struct EnumOption {
    int         value = 0;
    const char* label = nullptr;
};

/// The selectable values of one enum setpoint.
///
/// `options` POINTS at the driver's own compile-time table and is never owned here: this struct
/// rides along on every DeviceState copy, and copying the list per poll would be heap churn for
/// values fixed at build time. The pointer stays valid because it targets static data.
struct EnumCapability {
    bool              supported   = false;
    bool              writable    = false;
    const EnumOption* options     = nullptr;
    size_t            optionCount = 0;

    /// Whether `value` is one of the declared options.
    ///
    /// Unlike a numeric range there is no interpolating between valid values: a mode number the
    /// device does not implement is a register set to something nobody has tested. An empty
    /// option list therefore accepts nothing.
    bool accepts(int value) const;
};

struct InverterCapabilities {
    std::bitset<kCapabilityCount> read;
    std::bitset<kCapabilityCount> write;
    // std::array, not std::map: this struct rides on every full DeviceState copy, and a map
    // would heap-allocate per node. Indexed by static_cast<size_t>(InverterCommandType); the
    // per-entry `supported` flag replaces "is the key present". Default = all unsupported.
    std::array<NumericCapability, kCommandTypeCount> numeric{};
    /// Same shape and reasoning as `numeric`, for setpoints that select from a list rather than
    /// moving along a range. Only the option POINTER travels here (see EnumCapability).
    std::array<EnumCapability, kCommandTypeCount> enums{};

    uint8_t phaseCount = 1;
    uint8_t mpptCount  = 1;
    bool    hasBattery = false;

    // _Count is what requiredCapability() returns for a command with no capability; test() on
    // it would read one past the bitset (std::out_of_range), so it answers false instead.
    bool has(InverterCapability c) const {
        return static_cast<size_t>(c) < kCapabilityCount && read.test(static_cast<size_t>(c));
    }
    bool canWrite(InverterCapability c) const {
        return static_cast<size_t>(c) < kCapabilityCount && write.test(static_cast<size_t>(c));
    }
    void addRead(InverterCapability c) { read.set(static_cast<size_t>(c)); }
    void addWrite(InverterCapability c) { write.set(static_cast<size_t>(c)); }

    /// True when the device exposes no write operation at all. Outputs use this to decide
    /// whether to expose any control surface — not a driver id check.
    bool isReadOnly() const { return write.none(); }
};

}  // namespace heliograph
