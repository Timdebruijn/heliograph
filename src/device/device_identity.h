// SPDX-License-Identifier: MIT
//
// Generic device identity. Unknown fields stay empty; nothing here is ever invented.

#pragma once

#include <string>

namespace heliograph {

struct DeviceIdentity {
    std::string manufacturer;
    std::string model;
    std::string serialNumber;
    std::string firmwareVersion;
    std::string hardwareVersion;
    std::string protocolName;
    std::string driverId;
    /// What distinguishes THIS device from another one served by the same driver on the same
    /// bus: the Modbus unit id, the PMU address. Set by the driver from its own options, which
    /// is the only place that knows which option does the addressing.
    ///
    /// Exists because the serial number is not known when it is needed: deviceId() is read once
    /// in setup(), right after begin(), to key the state store, and no driver in this build has
    /// a serial by then (some never read one, the rest learn it during the first poll or chain
    /// walk). Without it, identical inverters would resolve to the bare driver id and share one
    /// store.
    std::string instanceKey;

    /// A field is "not available" precisely when it is empty. Outputs must omit such fields
    /// rather than emit an empty string, so consumers can tell "unknown" from "blank".
    static bool available(const std::string& field) { return !field.empty(); }

    /// Stable per-device id, used in REST paths and MQTT topics.
    ///
    /// Prefers the serial number, which identifies the physical unit no matter how it is
    /// addressed. Falls back to the instance key, which is known at boot and keeps two
    /// inverters of the same model on one bus apart. Only when neither exists is it the bare
    /// driver id, which is correct for the single-device case.
    ///
    /// Made of [A-Za-z0-9_-] only; see idSafe(). The serial itself stays verbatim in
    /// `serialNumber`, which is what identity payloads report.
    std::string deviceId() const {
        if (!serialNumber.empty()) {
            return idSafe(driverId + "-" + serialNumber);
        }
        if (!instanceKey.empty()) {
            return idSafe(driverId + "-" + instanceKey);
        }
        return idSafe(driverId);
    }

    /// Every character outside [A-Za-z0-9_-] replaced by '_'.
    ///
    /// Defensive: today the id is driver id plus a numeric instance key, already safe, but a
    /// driver that knows its serial at begin() would put whatever the inverter sends into an
    /// MQTT topic, a Home Assistant discovery node id and a REST path. A '+' or '#' in a PUBLISH
    /// topic is a protocol violation (the broker drops the connection and the reconnect loop
    /// repeats it); a '/' splits the topic and the REST path; anything outside this set in the
    /// node id makes Home Assistant ignore the discovery config. It also keeps the identity
    /// payload's `device_id` (which follows the live identity) in the same alphabet. Ids already
    /// in the set come out unchanged, so no existing topic or entity moves. Lossy: two serials
    /// that differ only in replaced characters collapse, and the boot loop's duplicate-id check
    /// then refuses the second device with a named problem.
    static std::string idSafe(std::string id) {
        for (char& c : id) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!ok) {
                c = '_';
            }
        }
        return id;
    }
};

}  // namespace heliograph
