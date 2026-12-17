// SPDX-License-Identifier: MIT

#include "eversolar_driver.h"

namespace heliograph::eversolar {

const DriverDescriptor& descriptor() {
    static const DriverDescriptor d = [] {
        DriverDescriptor x;
        x.id           = "eversolar_legacy";
        x.displayName  = "Ever-Solar / Zeversolar (legacy PMU)";
        x.manufacturer = "Ever-Solar";
        x.protocol     = "EverSolar PMU RS485";
        x.description =
            "Manufacturer-specific PMU protocol over RS485, as used by Ever-Solar and "
            "Zeversolar TL- and TLC-series inverters. Read-only: the vendor protocol document "
            "lists write functions, but this driver sends none.";
        x.supportedTransports = {TransportType::Rs485, TransportType::Mock};
        // 9600 8N1 is hardcoded in the reference implementation and is the only profile
        // known to work. Offering more would be guessing on a live bus.
        x.recommendedSerialProfiles = {SerialProfile{9600, SerialParity::None, 8, 1, 1000}};
        // Stable, for the single-phase TL series. Beta's exit criteria were met first against a
        // real TL3000-20: stable reads over hours, values matching eversolar-monitor within the
        // documented tolerance (energy.total exactly +HI*0.1 kWh, hours/status/impedance/serial
        // exact), and both captured frames committed as fixtures.
        //
        // What Beta still withheld was "run long enough to trust unattended", and the thing to
        // trust is the sunrise path: the registration bug only appeared at the night->morning
        // transition, which a flash or reboot hides by starting cold. The gate was ~7 clean
        // unassisted sunrises on the production bridge. Eight were counted from Home Assistant's
        // recorder (2026-07-22 through 2026-07-29), each an evening standby followed by an
        // unattended recovery at first light; on the last three, standby 06:20:33 ->
        // grid-connected 06:23:57, 06:04:11 -> 06:06:23 and 06:09:44 -> 06:12:06. Recovery got
        // faster over the run (~5 min at first, ~2 min by the end) and no morning showed a stuck
        // timeout. An overnight soak measured 515 poll failures, all plain RS485 timeouts (no
        // checksum errors, no invalid frames), with the back-off behaving as designed, so first
        // light is picked up within 60 s.
        //
        // Not covered: two inverters on one bus (see below) and any write path: the driver sends
        // none (docs/eversolar-control-plan-2026-11-17.md). The three-phase TLC series was added
        // later and is Beta (docs/eversolar-protocol.md).
        x.supportLevel            = DriverSupportLevel::Stable;
        x.probePriority           = 10;
        x.supportsAutoDetection   = true;
        // True, with one device per inverter and each holding its own bus address.
        //
        // The enumeration needs no loop of its own: a registered inverter ignores the broadcast
        // offline query, so the second instance's query is answered by the next unregistered
        // one. Instances start sequentially from the configuration, which is what makes that
        // work; the reference implementation drives the same mechanism from a timer
        // (eversolar.pl:1038).
        //
        // NOT verified against two physical inverters; nobody involved has two. See #82 and
        // the pitfalls in docs/eversolar-protocol.md before wiring a second one.
        x.supportsMultipleDevices = true;
        x.supportsRead            = true;
        x.supportsWrite           = false;
        // Declared here, not in Configuration, which must stay free of manufacturer specifics.
        // See docs/eversolar-protocol.md for why a layout override exists at all.
        x.options = {DriverOption{
            "layout", "Payload layout",
            "How to interpret the measurement payload. 'auto' derives it from the frame "
            "length (28 or 44 bytes = 1 string, 32 or 50 = 2, 48 = three-phase). Force one "
            "only if a device contradicts that.",
            "auto", {"auto", "single", "dual", "three"}},
            DriverOption{
            "address", "Assigned bus address",
            "Address this bridge hands to its inverter at registration. Leave at 16 unless you "
            "have more than one inverter on the same RS485 loop; then give each its own, "
            "counting up (16, 17, 18...). The inverter does not store it -- it is handed out "
            "at registration and forgotten on power loss. Range 16-254.",
            "16",
            {},
            kFirstInverterAddress, 254}};
        // Deliberately NOT addressOptionKey, as in the SolaX driver: this is the address the
        // bridge HANDS the inverter at registration, not one it already answers at. Sweeping it
        // would assign a string of addresses in a row and leave the device on the last one while
        // the report named the first. A PMU device is found by its broadcast offline query,
        // which needs no address at all.
        return x;
    }();
    return d;
}

std::unique_ptr<InverterDriver> factory(Transport& transport, const DriverOptions& options) {
    return std::make_unique<EversolarDriver>(transport, optionsFrom(options));
}

}  // namespace heliograph::eversolar
