// SPDX-License-Identifier: MIT

#include <string>
#include <vector>

#include "modbus_profile_driver.h"

namespace heliograph::profile {
namespace {

/// The `profile` option's allowed values: every compiled-in profile id, plus the empty
/// string, which keeps meaning "use the default profile" rather than becoming a rejected
/// value the moment this list stops being empty.
std::vector<std::string> profileOptionValues() {
    std::vector<std::string> values;
    values.reserve(profileCount() + 1);
    values.emplace_back("");
    for (size_t i = 0; i < profileCount(); ++i) {
        values.emplace_back(profileAt(i).id);
    }
    return values;
}

/// The same list, as something worth reading: "<display name> — <manufacturer> (<status>)".
/// Built in the same order as profileOptionValues(), because the two are matched by index.
///
/// The status belongs here rather than on the driver badge: picking a profile is picking how
/// far the register map has been proven, and the badge describes the least-proven map in the
/// build.
std::vector<std::string> profileOptionLabels() {
    std::vector<std::string> labels;
    labels.reserve(profileCount() + 1);
    labels.emplace_back("");  // the "— choose —" entry; the page supplies its own wording
    for (size_t i = 0; i < profileCount(); ++i) {
        const DeviceProfile& p = profileAt(i);
        labels.emplace_back(std::string(p.displayName) + " — " + p.manufacturer + " (" +
                            profileStatusName(p.status) + ")");
    }
    return labels;
}

/// Built as a named value because allowedLabels sits after the numeric bounds in DriverOption,
/// which a positional initialiser would have to spell out.
DriverOption profileOption() {
    DriverOption o{"profile", "Register-map profile",
                   "Which register map to use (see profiles/). Empty = the default profile. "
                   "The status shown per entry is how far THAT MAP has been proven -- not how "
                   "far this driver has.",
                   "",
                   profileOptionValues()};
    o.allowedLabels = profileOptionLabels();
    return o;
}

}  // namespace

const DriverDescriptor& descriptor() {
    static const DriverDescriptor d = [] {
        DriverDescriptor x;
        x.id          = "modbus_profile";
        x.displayName = "Modbus RTU (profile-driven)";
        // Named after the protocol, not a vendor: the brand belongs to the profile, which
        // declares its own manufacturer and reports it as the device identity.
        x.manufacturer = "Various";
        x.protocol     = "Modbus RTU";
        x.description =
            "String inverters and hybrids that answer Modbus RTU register reads. The register "
            "map is data, not code: pick the profile matching your model. Adding a model is a "
            "TOML file -- see docs/adding-a-device.md.";
        x.supportedTransports = {TransportType::Rs485, TransportType::Mock};
        // Discovery's fallbacks, used only when the selected profile declares no [serial]
        // section of its own. 9600 8N1 is what every vendor protocol document consulted so far
        // specifies; 115200 stays because some units genuinely ship that way.
        x.recommendedSerialProfiles = {
            SerialProfile{9600, SerialParity::None, 8, 1, 1000},
            SerialProfile{115200, SerialParity::None, 8, 1, 1000},
        };
        // Experimental as a driver-level floor: every profile is transcribed from documentation
        // or community maps, and none has yet been confirmed against the device it describes.
        // Per-model status lives in each profile's `status` and in README's table.
        x.supportLevel            = DriverSupportLevel::Experimental;
        x.probePriority           = 5;
        x.supportsAutoDetection   = true;
        x.supportsMultipleDevices = true;
        x.supportsRead            = true;
        // The driver has a write path: execute() writes one holding register over FC06. Whether
        // a given DEVICE can be written to is a per-profile question (a [[write]] row with a
        // read-back that is verified or opted in), and capabilities() is the authoritative
        // answer. This flag says only "this driver can ever write". See
        // docs/device-profiles/write-path.md.
        x.supportsWrite    = true;
        x.addressOptionKey = "unit_id";
        x.options          = {
            // Bounded here, not only in optionsFrom(): that parser falls back with only a
            // warning, and on a bus of identical inverters the fallback is the address the
            // first one already uses.
            DriverOption{"unit_id", "Modbus unit id",
                         "The inverter's Modbus slave address. Most vendors ship 1, some ship "
                         "247 -- check the profile's notes. Range 1-247.",
                         "1",
                         {},
                         1, 247},
            profileOption(),
            allowUnverifiedWritesOption(),
        };
        return x;
    }();
    return d;
}

std::unique_ptr<InverterDriver> factory(Transport& transport, const DriverOptions& options) {
    return std::make_unique<ModbusProfileDriver>(transport, optionsFrom(options));
}

}  // namespace heliograph::profile
