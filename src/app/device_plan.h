// SPDX-License-Identifier: MIT
//
// Which configured devices get started, and which are refused before they can do damage.
//
// The rule is not cosmetic: for a driver that cannot share a bus, begin() IS the damage. The
// AA55 handshake opens with a bus-wide RE_REGISTER broadcast, so a second instance starting up
// tells the first, already-polling inverter to forget its address. A check that ran afterwards
// would report the refusal after the harm.
//
// Pure (no transport, clock or hardware): a configuration and a registry in, a plan out, so the
// host build can test it.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "config/configuration.h"
#include "drivers/driver_registry.h"

namespace heliograph::app {

/// One configured device and what should happen to it.
struct PlannedDevice {
    std::string          id;
    std::string          label;
    /// Points INTO the configuration that was planned. The plan does not own it, so the
    /// configuration must outlive the plan (g_config is a global in main.cpp).
    const DriverOptions* options = nullptr;
    /// As the settings page numbers them: 1 is the `driver` section, 2..N are the additional
    /// devices. Carried because a bring-up failure has to say which ROW to go and look at.
    size_t row = 0;
    /// Empty means start it. Set means refused, in the words the diagnostics surface reports.
    /// One field rather than a bool beside a string, so "start it, and here is why it was
    /// refused" cannot be represented.
    std::string problem;

    bool shouldStart() const { return problem.empty(); }
};

/// "device 2" or "device 2 (Schuur)".
///
/// The label points a person at the device rather than at a row to count; the number stays
/// because an unlabelled device still has to be told apart.
std::string describeRow(size_t row, const std::string& label);

/// The devices to start, in the order they are configured, each carrying its verdict.
///
/// Order is load-bearing twice over: the poll loop walks this, and the refusal rule is
/// "the FIRST one wins" -- so a plan that reordered would change which device gets the bus.
std::vector<PlannedDevice> planDevices(const Configuration& config, const std::string& driverId,
                                       const DriverRegistry& registry);

/// The drivers the configuration names, in configuration order. NOT necessarily the ones running:
/// an empty driver id lets the application pick one, and a saved change waits for a restart.
std::vector<const DriverDescriptor*> configuredDrivers(const Configuration&  config,
                                                       const DriverRegistry& registry);

/// Which configured device owns this Modbus address, as describeRow() words it; empty when none.
/// A device that is switched off is silent, so only the configuration can say its address is taken.
std::string addressOwner(const Configuration& config, const DriverRegistry& registry,
                         long address);

}  // namespace heliograph::app
