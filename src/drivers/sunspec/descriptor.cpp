// SPDX-License-Identifier: MIT

#include "diagnostics/logger.h"
#include "sunspec_driver.h"

namespace heliograph::sunspec {

const DriverDescriptor& descriptor() {
    static const DriverDescriptor d = [] {
        DriverDescriptor x;
        x.id          = "sunspec";
        x.displayName = "SunSpec Modbus (generic)";
        // Named after the protocol, not a manufacturer: no vendor map is involved.
        x.manufacturer = "SunSpec";
        x.protocol     = "SunSpec Modbus RTU";
        x.description =
            "Any inverter implementing the SunSpec Modbus standard (models 101/102/103). The "
            "device describes its own register layout at runtime, so no per-vendor map is "
            "needed. A device that also publishes model 123 gains an active power limit, "
            "bounded by the scale factor it publishes for it. Not yet confirmed against "
            "physical hardware -- see docs/sunspec.md for which devices are expected to work "
            "and which have actually been tested.";
        x.supportedTransports = {TransportType::Rs485, TransportType::Mock};
        // SunSpec does not mandate a line speed; 9600 and 19200 are both common, so both are
        // offered and discovery tries them in order.
        x.recommendedSerialProfiles = {SerialProfile{9600, SerialParity::None, 8, 1, 1000},
                                       SerialProfile{19200, SerialParity::None, 8, 1, 1000}};
        x.supportLevel              = DriverSupportLevel::Experimental;
        // Above the vendor Modbus driver: the "SunS" marker is a far stronger fingerprint than
        // any register-shape heuristic, so when a device answers it, it is not a guess.
        x.probePriority           = 20;
        x.supportsAutoDetection   = true;
        // Modbus RTU addresses by unit id, so several SunSpec devices on one bus is the ordinary
        // arrangement, and the driver carries what that needs (a unit_id option and an
        // addressOptionKey). The sibling Modbus driver says true for the same reason.
        //
        // NOT hardware-verified. Two SunSpec devices have never shared a real bus here -- the
        // driver is Experimental and has only ever met one. What is verified is that the plan
        // starts both rows (test/test_device_plan) and that the protocol permits it.
        x.supportsMultipleDevices = true;
        x.supportsRead            = true;
        // The driver has a write path; whether a given DEVICE has one is answered by
        // capabilities() after model 123 has been read (and allow_unverified_writes is on).
        // This flag is the static claim about the driver.
        x.supportsWrite           = true;
        x.addressOptionKey        = "unit_id";
        x.options                 = {
            DriverOption{"unit_id", "Modbus unit id",
                                         "Slave address of the inverter on the RS485 bus. Range 1-247.", "1", {},
                                         1, 247},
            DriverOption{"base_address", "SunSpec base register",
                                         "Where the 'SunS' marker lives. 40000 covers most devices; 50000 is the "
                                         "other common choice, and some vendors sit elsewhere. Each extra guess "
                                         "would cost a discovery round trip, so this is set rather than searched.",
                                         "40000",
                                         {},
                                         // Base 0 is accepted; the marker is two registers,
                                         // so 65534 is the last base that still fits.
                                         0, 65534},
            allowUnverifiedWritesOption()};
        return x;
    }();
    return d;
}

std::unique_ptr<InverterDriver> factory(Transport& transport, const DriverOptions& options) {
    (void)transport;
    const DriverDescriptor& d = descriptor();
    SunspecOptions          o;

    // Both ranges come from the descriptor's own DriverOption rows, not from literals here.
    long unit = 0;
    if (d.numericOption(options, "unit_id", unit)) {
        o.unitId = static_cast<uint8_t>(unit);
    } else {
        log::warn("SUNSPEC unit_id '%s' invalid, using %u",
                  d.optionOr(options, "unit_id").c_str(), static_cast<unsigned>(o.unitId));
    }
    long base = 0;
    if (d.numericOption(options, "base_address", base)) {
        o.baseAddress = static_cast<uint16_t>(base);
    } else {
        log::warn("SUNSPEC base_address '%s' invalid, using %u",
                  d.optionOr(options, "base_address").c_str(), static_cast<unsigned>(o.baseAddress));
    }
    o.allowUnverifiedWrites = allowsUnverifiedWrites(d, options);
    return std::make_unique<SunspecDriver>(o);
}

}  // namespace heliograph::sunspec
