// SPDX-License-Identifier: MIT
//
// The read channels a single-phase PV inverter on the PMU protocol family reports.
//
// Both PMU-family drivers speak the same framing and their parsers emit the same measurement
// ids, because the channels come from the payload layout rather than from the manufacturer, so
// they share one capability list. The list is what /api/v1/devices/<id>/capabilities publishes
// and what the dashboard uses to decide which rows exist: a driver that stops declaring a
// channel it still delivers simply stops showing it.
//
// It lives in the drivers layer, not in src/protocols/pmu/, which is framing only and knows
// nothing of the device model.
//
// It deliberately does not cover anything a specific device adds or lacks. The two payload
// variants differ (one carries a fault bitmask, the other has no error field), so each driver
// states its own difference next to the call, where the reason can be read.

#pragma once

#include "device/capability.h"

namespace heliograph {

/// Every read channel the PMU-family PV payload carries, with the single-phase, single-string
/// shape both devices boot with.
///
/// mpptCount is the value at boot, not a verdict: both drivers revise it upward when a second
/// string turns out to report real voltage, which is why it is set here rather than derived.
inline InverterCapabilities pmuPvCapabilities() {
    InverterCapabilities caps;
    caps.addRead(InverterCapability::ReadAcPower);
    caps.addRead(InverterCapability::ReadAcVoltage);
    caps.addRead(InverterCapability::ReadAcCurrent);
    caps.addRead(InverterCapability::ReadGridFrequency);
    caps.addRead(InverterCapability::ReadDcVoltage);
    caps.addRead(InverterCapability::ReadDcCurrent);
    caps.addRead(InverterCapability::ReadDcPower);
    caps.addRead(InverterCapability::ReadEnergyToday);
    caps.addRead(InverterCapability::ReadEnergyTotal);
    caps.addRead(InverterCapability::ReadTemperature);
    caps.addRead(InverterCapability::ReadOperatingHours);
    caps.addRead(InverterCapability::ReadStatus);
    caps.phaseCount = 1;
    caps.mpptCount  = 1;
    caps.hasBattery = false;
    return caps;
}

}  // namespace heliograph
