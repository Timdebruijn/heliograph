// SPDX-License-Identifier: MIT

#include "app/device_plan.h"

namespace heliograph::app {

std::string describeRow(size_t row, const std::string& label) {
    const std::string base = "device " + std::to_string(row);
    return label.empty() ? base : base + " (" + label + ")";
}

std::vector<PlannedDevice> planDevices(const Configuration& config, const std::string& driverId,
                                       const DriverRegistry& registry) {
    std::vector<PlannedDevice> planned;

    // Device 1 comes from `driver`, the rest from `additional_devices`, in that order: one list
    // for the poll loop to walk, in the order the settings page shows.
    //
    // driverId is passed in rather than read from the config: it is the EFFECTIVE id, which may
    // come from auto-detection or from what is compiled in.
    if (!driverId.empty()) {
        planned.push_back({driverId, config.driver.label, &config.driver.options,
                           planned.size() + 1, ""});
    }
    for (const auto& device : config.additionalDevices) {
        planned.push_back(
            {device.id, device.label, &device.options, planned.size() + 1, ""});
    }

    // Refused BEFORE anything is created or begun, because for a driver that cannot share a bus
    // begin() is itself the harm.
    //
    // Asked of the registry, not the configuration: whether a driver can share a bus is a
    // property of the driver, and the config layer knows nothing about drivers.
    //
    // The FIRST occurrence wins and later ones are refused, so the order above decides which of
    // two identically-configured devices gets the bus.
    for (size_t i = 0; i < planned.size(); ++i) {
        const auto* descriptor = registry.find(planned[i].id);
        if (descriptor == nullptr || descriptor->supportsMultipleDevices) {
            continue;
        }
        for (size_t earlier = 0; earlier < i; ++earlier) {
            // Only an earlier device that is itself STARTING can claim the bus: a refused one
            // never calls begin(). Today the first match is always one that started, so this
            // guards against a future second reason for refusing a device.
            if (planned[earlier].id == planned[i].id && planned[earlier].shouldStart()) {
                planned[i].problem = describeRow(planned[i].row, planned[i].label) + " ('" +
                                     planned[i].id +
                                     "') was not started: this driver supports only one device "
                                     "per bridge";
                break;
            }
        }
    }
    return planned;
}

std::vector<const DriverDescriptor*> configuredDrivers(const Configuration&  config,
                                                       const DriverRegistry& registry) {
    std::vector<const DriverDescriptor*> out;
    for (const PlannedDevice& p : planDevices(config, config.driver.id, registry)) {
        if (const DriverDescriptor* descriptor = registry.find(p.id)) {
            out.push_back(descriptor);
        }
    }
    return out;
}

std::string addressOwner(const Configuration& config, const DriverRegistry& registry,
                         long address) {
    for (const PlannedDevice& p : planDevices(config, config.driver.id, registry)) {
        const DriverDescriptor* descriptor = registry.find(p.id);
        long                    configured = 0;
        // Through numericOption: a device that stores no address answers at the declared default.
        if (descriptor != nullptr &&
            descriptor->numericOption(*p.options, descriptor->addressOptionKey, configured) &&
            configured == address) {
            return describeRow(p.row, p.label);
        }
    }
    return {};
}

}  // namespace heliograph::app
