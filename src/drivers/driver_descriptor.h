// SPDX-License-Identifier: MIT
//
// Driver metadata. Everything an output adapter or the web UI needs to talk about a driver
// without knowing which driver it is.

#pragma once

#include <algorithm>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "transport/serial_profile.h"
#include "transport/transport.h"

namespace heliograph {

/// A driver-specific setting, declared by the driver rather than baked into the config model,
/// so that no manufacturer-specific field ever appears in Configuration.
///
/// Self-describing: the web UI renders these generically, so a new driver's options appear in
/// the interface without frontend work.
struct DriverOption {
    std::string key;          ///< stable, snake_case, e.g. "layout"
    std::string displayName;
    std::string description;
    std::string defaultValue;
    /// Empty means free-form text. Otherwise the value must be one of these.
    std::vector<std::string> allowedValues;

    /// Inclusive bounds for a numeric option. Both zero means "not numeric", which is the
    /// default and leaves the value free-form.
    ///
    /// Declared here rather than checked only in each driver's parser, because the config layer
    /// only length-checks option strings and a driver falls back to its default for an invalid
    /// value. On a bus of identical inverters that default is the address the first one already
    /// uses, so a typo'd unit id would become an id collision. Declared bounds let the REST gate
    /// refuse the value at PATCH time, before a reboot, and let the settings page render a
    /// bounded number field.
    long minValue = 0;
    long maxValue = 0;

    /// What to SHOW for each allowed value, when the stored value is not something to put in
    /// front of a person. Either empty, or exactly as long as allowedValues -- a partial list
    /// would let labels slide against their values, so the REST layer emits it only when the
    /// lengths agree.
    ///
    /// For an option whose stored value is an id while the choice being made is which register
    /// map to trust and how far it has been proven. The driver's support level cannot say that:
    /// one driver serves every map, so its badge describes the least-proven one in the build.
    ///
    /// Declared last, with an explicit default: without a default member initialiser, -Wextra
    /// warns on every aggregate initialiser that stops before this field.
    std::vector<std::string> allowedLabels = {};

    bool isNumeric() const { return minValue != 0 || maxValue != 0; }
};

using DriverOptions = std::map<std::string, std::string>;

enum class DriverSupportLevel : uint8_t {
    /// Protocol re-implemented from a reference, not yet confirmed against real hardware.
    Experimental,
    /// Confirmed against real hardware, not yet run long enough to trust unattended.
    Beta,
    /// Validated and soak-tested.
    Stable,
    Deprecated,
};

const char* supportLevelName(DriverSupportLevel level);

struct DriverDescriptor {
    /// Stable identifier, used in config, MQTT topics and REST paths. Never rename: doing so
    /// silently orphans a user's stored configuration.
    std::string id;
    std::string displayName;
    std::string manufacturer;
    std::string protocol;
    std::string description;

    std::vector<TransportType> supportedTransports;
    /// Profiles that are actually plausible for this protocol. Discovery tries these and
    /// nothing else: guessing baud rates on a live bus is not a read-only operation in any
    /// meaningful sense.
    std::vector<SerialProfile> recommendedSerialProfiles;

    DriverSupportLevel supportLevel = DriverSupportLevel::Experimental;

    /// Higher runs first during discovery. Lets a specific driver claim a device before a
    /// generic one gets to it.
    int probePriority = 0;

    bool supportsAutoDetection   = false;
    bool supportsMultipleDevices = false;
    bool supportsRead            = true;
    bool supportsWrite           = false;

    /// Settings this driver understands. See DriverOption.
    std::vector<DriverOption> options;

    /// The option naming an address the device ALREADY answers at, which a probe can therefore
    /// select: "unit_id" for Modbus.
    ///
    /// Named rather than inferred, because two distinctions matter and neither is visible from
    /// an option's name or type:
    ///   - a driver may have several numeric options (SunSpec has a base register too), and
    ///     probing the wrong one at every swept value is that many pointless transactions on a live bus;
    ///   - an option may be an address the bridge HANDS OUT rather than one the device has.
    ///     The registration protocols work that way, and sweeping such an option would assign
    ///     a string of addresses in a row rather than discover anything.
    ///
    /// Empty means there is nothing to sweep, and that is the safe default for a new driver.
    /// Two places read it: extended discovery sweeps this option, and the register reader takes
    /// "unit_id" here to mean the driver speaks Modbus (registerReadFitsBus). So a non-Modbus
    /// driver must not borrow "unit_id" as the name of its address, and a Modbus driver that
    /// leaves this empty gets its register reads refused.
    std::string addressOptionKey;

    /// The option declared under this key, or nullptr.
    const DriverOption* findOption(const std::string& key) const {
        const auto it = std::find_if(options.begin(), options.end(),
                                     [&](const DriverOption& o) { return o.key == key; });
        return it == options.end() ? nullptr : &*it;
    }

    /// True when addressOptionKey names a declared, numeric option with a default -- the only
    /// shape a sweep can use. A key naming nothing, or an enum, would be swept over values the
    /// driver never accepts.
    bool hasSweepableAddress() const {
        const DriverOption* o = addressOptionKey.empty() ? nullptr : findOption(addressOptionKey);
        return o != nullptr && o->isNumeric() && !o->defaultValue.empty();
    }

    /// The declared bounds of addressOptionKey. Only meaningful when hasSweepableAddress().
    std::pair<long, long> addressRange() const {
        const DriverOption* o = findOption(addressOptionKey);
        if (o == nullptr || !o->isNumeric()) {
            return {0, 0};
        }
        return {o->minValue, o->maxValue};
    }

    /// Looks up an option value, falling back to the declared default.
    std::string optionOr(const DriverOptions& values, const std::string& key) const {
        if (const auto it = values.find(key); it != values.end()) {
            return it->second;
        }
        const DriverOption* o = findOption(key);
        return o == nullptr ? std::string{} : o->defaultValue;
    }

    /// Reads a numeric option and checks it against the bounds the option ITSELF declares.
    ///
    /// A driver states its range once, in the descriptor, where the REST gate and the settings
    /// page read it too, instead of repeating it as a literal in its factory.
    ///
    /// True with `out` filled when the stored value -- or, absent that, the declared default --
    /// is a whole decimal number inside the declared range. False with `out` untouched when the
    /// option is unknown, not numeric, empty, not a number, or out of range.
    ///
    /// Deliberately NOT the stricter parse validateDriverOptions applies: that one also refuses
    /// " 7", "+7" and "007" so a typed value is never silently rewritten. That is a rule about
    /// what a user may SUBMIT. This is about what the firmware may READ back out of a stored
    /// config, where refusing to boot a driver over a leading zero would be the wrong trade.
    bool numericOption(const DriverOptions& values, const std::string& key, long& out) const {
        const DriverOption* option = findOption(key);
        if (option == nullptr || !option->isNumeric()) {
            return false;
        }
        const std::string value = optionOr(values, key);
        if (value.empty()) {
            return false;
        }
        char*      end    = nullptr;
        const long parsed = std::strtol(value.c_str(), &end, 10);  // base 10: "010" is ten
        if (end == value.c_str() || *end != '\0') {
            return false;
        }
        if (parsed < option->minValue || parsed > option->maxValue) {
            return false;
        }
        out = parsed;
        return true;
    }
};

/// Per-device opt-in to write rows nobody has yet confirmed on real hardware.
///
/// A write row goes live by default only once it is marked verified. This lets the bench check
/// that verifies one run through the bridge itself, on one device, by somebody who has said so.
/// It does not bypass any dispatcher gate: read-only mode and control.inverter_writes_enabled
/// still have to be open. Shared by every driver with a write path, so the key and its wording
/// are the same wherever it appears.
inline constexpr const char* kAllowUnverifiedWritesKey = "allow_unverified_writes";

inline DriverOption allowUnverifiedWritesOption() {
    DriverOption o{kAllowUnverifiedWritesKey, "Allow unverified writes",
                   "Offer write controls that have not been confirmed on real hardware for this "
                   "device. For a bench test: a wrong register or scaling can change settings "
                   "on the inverter. Allow control and inverter writes must also be on.",
                   "false",
                   {"false", "true"}};
    o.allowedLabels = {"No", "Yes -- unverified, at your own risk"};
    return o;
}

inline bool allowsUnverifiedWrites(const DriverDescriptor& descriptor, const DriverOptions& values) {
    return descriptor.optionOr(values, kAllowUnverifiedWritesKey) == "true";
}

struct DriverOptionError {
    std::string key;
    std::string message;
};

/// Validates option values against what the driver declares. Unknown keys are rejected: a
/// silently ignored setting is worse than a refused one, because the user believes it applied.
bool validateDriverOptions(const DriverDescriptor& descriptor, const DriverOptions& values,
                           DriverOptionError& error);

}  // namespace heliograph
