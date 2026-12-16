// SPDX-License-Identifier: MIT
//
// Prometheus text exposition. Pure string building, host-tested.
//
// Naming rules followed here: lowercase, snake_case, base unit in the name, counters end in
// _total. An unknown measurement is OMITTED rather than exported as 0 -- Prometheus handles a
// missing sample correctly (the series simply has a gap), whereas a zero would be recorded as
// a real reading and averaged into the graph.

#pragma once

#include <string>
#include <vector>

#include "device/bridge_info.h"
#include "device/device_state.h"
#include "diagnostics/diagnostics.h"

namespace heliograph::prometheus {

/// One inverter, as /metrics sees it.
struct DeviceMetrics {
    /// The registered device id -- the same string REST serves at /api/v1/devices, and the same
    /// one in the MQTT topic subtree for devices 2..N.
    ///
    /// Not for device 1: it keeps the bridge-scoped MQTT topics, so its device id appears
    /// nowhere in MQTT, and the Home Assistant device is named after the model rather than the
    /// id. Lining a Grafana panel up with an HA entity is therefore a short lookup, not a
    /// string match.
    std::string        id;
    const DeviceState* state = nullptr;
};

/// Renders the /metrics body.
///
/// Every inverter series carries a `device` label, including the first. That breaks a
/// dashboard built for one inverter (the query still matches but returns one series per
/// device), and it was chosen over leaving the first unlabelled to avoid an asymmetry and a
/// blank `device` label in `sum by (device)`. docs/prometheus.md says what to change.
///
/// Bridge-wide series (uptime, heap, WiFi, the RS485 and poll counters, relays) carry no device
/// label, because they are not per device: the counters live in one Diagnostics for the whole
/// bus.
///
/// The serial number is deliberately not a label: it is high cardinality by definition and
/// would multiply every series by the number of devices ever seen by a scraper.
std::string buildMetrics(const std::vector<DeviceMetrics>& devices, const BridgeInfo& bridge,
                         const DiagnosticsSnapshot& diagnostics);

}  // namespace heliograph::prometheus
