// SPDX-License-Identifier: MIT
//
// Canonical measurement model. Driver-agnostic by construction: nothing here knows about any
// specific manufacturer or protocol. Platform independent (host-testable).

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace heliograph {

enum class Unit : uint8_t {
    None,
    Watt,
    Volt,
    Ampere,
    Hertz,
    Celsius,
    KilowattHour,
    Hour,
    Percent,
    Decibel,
    Second,
};

enum class MeasurementType : uint8_t {
    Power,
    Voltage,
    Current,
    Frequency,
    Temperature,
    Energy,
    Duration,
    Ratio,
    SignalStrength,
    Generic,
    /// A yes/no state: 1 or 0, nothing in between. Published as a number like every other
    /// reading, but Home Assistant gets a binary_sensor rather than a sensor graphing a square
    /// wave.
    Flag,
};

const char* unitSymbol(Unit unit);

/// One measurement channel.
///
/// The flags are deliberately distinct and must not be collapsed:
///   supported=false            -> the driver never provides this; do not publish at all
///   supported, !valid          -> known channel, no usable reading yet -> publish null/NaN
///   supported, valid, stale    -> last known value, too old to trust
///   supported, valid, !stale   -> current reading
///
/// An unsupported or invalid channel must never be published as 0: a zero is a real
/// measurement (an inverter at night genuinely produces 0 W) and the two must stay
/// distinguishable downstream.
struct Measurement {
    // const char*, not std::string: these are always compile-time literals (the
    // measurement_id::k* constants and fixed display names), and declare() runs from inside
    // poll() every cycle while the whole set is copied twice per poll (DeviceContext::pollOnce
    // and StateStore::publish). std::string would be a heap allocation per copy per channel,
    // a fragmentation hazard on a months-uptime device. Callers must pass pointers with static
    // lifetime. Default "" keeps strcmp safe.
    const char*     id          = "";  ///< semantic id, e.g. "ac.power.total"
    const char*     displayName = "";
    MeasurementType type      = MeasurementType::Generic;
    Unit            unit      = Unit::None;
    double          value     = 0.0;
    bool            supported = false;
    bool            valid     = false;
    bool            stale     = false;
    /// Computed rather than measured (e.g. dc.power.total = V x I). Consumers should not
    /// infer meter-grade precision from a derived value.
    bool     derived     = false;
    uint64_t timestampMs = 0;

    /// Whether this reading may be published as a number right now.
    ///
    /// `supported` says the device has this channel at all, `valid` says the last read produced
    /// a figure, `stale` says that figure is too old to stand for the present. Anything else is
    /// absent -- never zero. One predicate here so no output spells the rule out itself.
    bool publishable() const { return supported && valid && !stale; }
};

/// The same question for a pointer that may be null, which is how every output reaches a
/// measurement it looked up by id: `find()` returns nullptr for a channel this device does not
/// publish, and a missing channel is exactly as unpublishable as an invalid one.
inline bool publishable(const Measurement* m) { return m != nullptr && m->publishable(); }

/// Well-known measurement ids. Drivers fill only what they actually read.
namespace measurement_id {
inline constexpr const char* kAcPowerTotal   = "ac.power.total";
inline constexpr const char* kAcFrequency    = "ac.frequency";
inline constexpr const char* kAcL1Voltage    = "ac.phase_l1.voltage";
inline constexpr const char* kAcL1Current    = "ac.phase_l1.current";
inline constexpr const char* kAcL1Power      = "ac.phase_l1.power";
// Every id must be a constant listed in kAll: an id that only lives as a string literal inside
// a driver cannot be enumerated, and so its retained entity cannot be cleared.
inline constexpr const char* kAcL2Voltage    = "ac.phase_l2.voltage";
inline constexpr const char* kAcL2Current    = "ac.phase_l2.current";
inline constexpr const char* kAcL2Power      = "ac.phase_l2.power";
inline constexpr const char* kAcL3Voltage    = "ac.phase_l3.voltage";
inline constexpr const char* kAcL3Current    = "ac.phase_l3.current";
inline constexpr const char* kAcL3Power      = "ac.phase_l3.power";
inline constexpr const char* kDcPowerTotal   = "dc.power.total";
inline constexpr const char* kDcMppt1Voltage = "dc.mppt_1.voltage";
inline constexpr const char* kDcMppt1Current = "dc.mppt_1.current";
inline constexpr const char* kDcMppt1Power   = "dc.mppt_1.power";
inline constexpr const char* kDcMppt2Voltage = "dc.mppt_2.voltage";
inline constexpr const char* kDcMppt2Current = "dc.mppt_2.current";
inline constexpr const char* kDcMppt2Power   = "dc.mppt_2.power";
/// Strings 3 to 5. A profile may declare up to eight trackers (`mppts` allows 0-8), but the
/// ceiling here is five and not arbitrary: the Modbus TCP map gives each tracker a 20-register
/// slot in the region 200-299 and the battery block starts at 300 (reg::kMaxMpptSlots). Going
/// further means moving a published region, a schema break for every client reading it.
inline constexpr const char* kDcMppt3Voltage = "dc.mppt_3.voltage";
inline constexpr const char* kDcMppt3Current = "dc.mppt_3.current";
inline constexpr const char* kDcMppt3Power   = "dc.mppt_3.power";
inline constexpr const char* kDcMppt4Voltage = "dc.mppt_4.voltage";
inline constexpr const char* kDcMppt4Current = "dc.mppt_4.current";
inline constexpr const char* kDcMppt4Power   = "dc.mppt_4.power";
inline constexpr const char* kDcMppt5Voltage = "dc.mppt_5.voltage";
inline constexpr const char* kDcMppt5Current = "dc.mppt_5.current";
inline constexpr const char* kDcMppt5Power   = "dc.mppt_5.power";
inline constexpr const char* kEnergyToday    = "energy.today";
inline constexpr const char* kEnergyTotal    = "energy.total";
inline constexpr const char* kTemperature    = "inverter.temperature";
inline constexpr const char* kOperatingHours = "inverter.operating_hours";
// Battery / hybrid channels. Named after the physical quantity, not any vendor register, and
// shaped after the SunSpec energy-storage model (Model 120: SoC, charge/discharge power,
// setpoints).
// Sign convention for battery.power: positive = charging, negative = discharging (the SunSpec
// convention); a driver that reads separate charge/discharge rails combines them into this.
inline constexpr const char* kBatterySoc          = "battery.soc";
inline constexpr const char* kBatteryPower        = "battery.power";
inline constexpr const char* kBatteryVoltage      = "battery.voltage";
inline constexpr const char* kBatteryCurrent      = "battery.current";
inline constexpr const char* kBatteryTemperature  = "battery.temperature";
inline constexpr const char* kBatteryEnergyCharged    = "battery.energy_charged";
inline constexpr const char* kBatteryEnergyDischarged = "battery.energy_discharged";
/// The raw rails, for a device that reads them separately and a consumer that wants them apart
/// (the Modbus TCP register map has registers for both).
inline constexpr const char* kBatteryChargePower    = "battery.charge_power";
inline constexpr const char* kBatteryDischargePower = "battery.discharge_power";
/// One battery input of an inverter that has more than one (#242). Some three-phase hybrids
/// carry two, each with its own SoC, voltage, current, power and temperature; the plain
/// battery.* ids above stay "the battery as the inverter reports it". Where the device has a
/// total it goes there; where it has none the profile maps port 1 to the plain id as well, and
/// says so -- a capacity-weighted SoC would need derived channels this codebase does not have.
///
/// "Port", not "pack": these are the inverter's own inputs, which it measures separately; the
/// modules stacked behind one BMS are not readable over RS485. Two, because two is what
/// hardware has shown; no energy counters, because no device keeps them per input.
inline constexpr const char* kBatteryPort1Soc         = "battery.port_1.soc";
inline constexpr const char* kBatteryPort1Power       = "battery.port_1.power";
inline constexpr const char* kBatteryPort1Voltage     = "battery.port_1.voltage";
inline constexpr const char* kBatteryPort1Current     = "battery.port_1.current";
inline constexpr const char* kBatteryPort1Temperature = "battery.port_1.temperature";
inline constexpr const char* kBatteryPort2Soc         = "battery.port_2.soc";
inline constexpr const char* kBatteryPort2Power       = "battery.port_2.power";
inline constexpr const char* kBatteryPort2Voltage     = "battery.port_2.voltage";
inline constexpr const char* kBatteryPort2Current     = "battery.port_2.current";
inline constexpr const char* kBatteryPort2Temperature = "battery.port_2.temperature";
/// House-level flows, for hybrids with a meter. Also long-standing Modbus registers.
inline constexpr const char* kGridImportPower = "grid.import_power";
inline constexpr const char* kGridExportPower = "grid.export_power";
/// Net grid flow, signed: positive = importing from the grid, negative = exporting to it.
///
/// The rails above are two unsigned channels; most meters and hybrid registers report ONE
/// SIGNED NUMBER, and splitting it into two rails needs arithmetic a profile cannot do. Same
/// arrangement as signed battery.power alongside the raw charge/discharge rails.
///
/// PRECEDENCE: where a device publishes both, this signed channel is the one to act on and the
/// rails are informational. A consumer must never arbitrate between two sources of one
/// quantity; if they disagree that is a fault to report, not an average to take. Nothing
/// enforces this yet, because no code in this tree consumes these channels together.
///
/// Sign follows the prevailing convention among grid meters (import positive), not
/// battery.power's "into the thing being measured" reading, which would point the other way, so
/// that no device mapping needs a hidden negation. The survey behind that is in
/// docs/grid-source-and-control-plan-2026-08-08.md.
inline constexpr const char* kGridPower = "grid.power";
/// What the house is drawing, as the inverter measures it. Positive = consuming.
///
/// Distinct from the grid rails above: on a hybrid the house can be fed by PV, by the battery,
/// by the grid, or by any mix, so load is not derivable from grid flow.
inline constexpr const char* kLoadPower = "load.power";
/// Whether the inverter is tied to the grid right now: 1 = its grid relay is closed, 0 = it is
/// running islanded (backup) or disconnected. A Flag.
///
/// What the device reports about its own relay, not a measurement of the grid: an inverter that
/// opened its relay over a fault reads 0 while the grid itself is fine. One yes/no rather than
/// per phase, because the registers this comes from are relay states.
inline constexpr const char* kGridConnected = "grid.connected";

/// The inverter says it is in a fault state: true for a fault mode, false for a normal one,
/// ABSENT for a mode the driver does not know. A Flag.
///
/// Derived from the device's own operating-mode word, never from error bits. An unrecognised
/// mode is not "no fault": it publishes nothing, so Home Assistant shows "unknown" instead of
/// a reassuring "OK".
inline constexpr const char* kInverterFault = "inverter.fault";
/// Whether the device's undecoded error words differ from the baseline the driver learned for
/// this boot: true or false once a baseline exists, absent before that and on a device that
/// does not report such words. A Flag.
///
/// A change detector, not a diagnosis: it says "something moved", not what. The words
/// themselves are published raw as `error_raw` on the device status.
inline constexpr const char* kInverterErrorWordsChanged = "inverter.error_words_changed";

/// What the inverter is currently limited TO, as a percentage of its nameplate maximum, and
/// whether that limit is switched on at all.
///
/// A control that is written must also be readable, or nobody can tell what the device is doing
/// -- only what it was last asked to do. Those differ whenever a write was refused, a second
/// controller is on the bus, or the inverter reverted the limit on its own timer, which several
/// of them do by design.
inline constexpr const char* kActivePowerLimitPct = "control.active_power_limit";
inline constexpr const char* kActivePowerLimitEnabled = "control.active_power_limit_enabled";

/// Every id above, in one place.
///
/// Needed because a device removed from the configuration leaves retained Home Assistant
/// discovery topics behind, and clearing them means naming every topic it could have
/// published -- which is derived from these ids. Kept in sync by tools/check_measurement_ids.py,
/// which fails if a constant above is missing here.
inline constexpr const char* kAll[] = {
    kAcPowerTotal,   kAcFrequency,    kAcL1Voltage,    kAcL1Current,    kAcL1Power,
    kAcL2Voltage,    kAcL2Current,    kAcL2Power,      kAcL3Voltage,    kAcL3Current,
    kAcL3Power,      kDcPowerTotal,   kDcMppt1Voltage, kDcMppt1Current, kDcMppt1Power,
    kDcMppt2Voltage, kDcMppt2Current, kDcMppt2Power,
    kDcMppt3Voltage, kDcMppt3Current, kDcMppt3Power,
    kDcMppt4Voltage, kDcMppt4Current, kDcMppt4Power,
    kDcMppt5Voltage, kDcMppt5Current, kDcMppt5Power,
    kEnergyToday,    kEnergyTotal,
    kTemperature,    kOperatingHours, kBatterySoc,     kBatteryPower,   kBatteryVoltage,
    kBatteryCurrent, kBatteryTemperature, kBatteryEnergyCharged, kBatteryEnergyDischarged,
    kBatteryChargePower, kBatteryDischargePower,
    kBatteryPort1Soc, kBatteryPort1Power, kBatteryPort1Voltage, kBatteryPort1Current,
    kBatteryPort1Temperature,
    kBatteryPort2Soc, kBatteryPort2Power, kBatteryPort2Voltage, kBatteryPort2Current,
    kBatteryPort2Temperature,
    kGridImportPower, kGridExportPower,
    kGridPower,      kGridConnected,
    kLoadPower,
    kInverterFault, kInverterErrorWordsChanged,
    kActivePowerLimitPct, kActivePowerLimitEnabled,
};

}  // namespace measurement_id

/// An ordered collection of measurements keyed by id.
///
/// Deliberately a vector rather than a map: the sets are small, iteration order is stable
/// (insertion order), and a lookup does not allocate.
class MeasurementSet {
public:
    /// Registers a channel the driver can provide. Idempotent: re-declaring updates metadata
    /// but keeps any existing value. Declared channels start supported but not valid.
    void declare(const char* id, MeasurementType type, Unit unit,
                 const char* displayName, bool derived = false);

    /// Registers a channel the driver knows about but cannot read. Outputs publish nothing for
    /// it, exactly as for an omitted channel; the difference is intent:
    ///   - omit, when the device simply has no such thing (a string inverter has no battery);
    ///   - declare unsupported, when the device has it but this protocol or firmware does not
    ///     expose it, so a fixed schema stays visible and a later driver revision can fill it
    ///     in without the channel set changing shape.
    void declareUnsupported(const char* id, MeasurementType type, Unit unit,
                            const char* displayName);

    /// Records a reading. No-op if the id was never declared or was declared unsupported, so a
    /// driver cannot silently introduce a channel it did not advertise via its capabilities.
    void set(const char* id, double value, uint64_t timestampMs);

    /// Marks a declared channel as having no usable reading. Keeps it supported.
    void invalidate(const char* id);

    const Measurement* find(const char* id) const;
    bool               isValid(const char* id) const;

    /// Marks every valid channel older than `maxAgeMs` as stale, and clears the flag on
    /// those that are fresh again. Values are retained either way.
    void updateStaleness(uint64_t nowMs, uint64_t maxAgeMs);

    /// Marks every valid channel stale without touching its values, e.g. when the device goes
    /// offline but the last readings remain informative.
    void markAllStale();

    const std::vector<Measurement>& all() const { return measurements_; }
    size_t                          size() const { return measurements_.size(); }
    void                            clear() { measurements_.clear(); }

private:
    Measurement*             findMutable(const char* id);
    std::vector<Measurement> measurements_;
};

}  // namespace heliograph
