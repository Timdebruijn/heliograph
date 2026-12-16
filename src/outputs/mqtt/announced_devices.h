// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace heliograph::mqtt {

/// One device as it was last announced to the broker, with the topic tree it was announced on.
///
/// The id alone is not enough. A device's topics are a function of (id, primary): the primary
/// device publishes on the bridge-scoped tree, every other device on
/// `<base>/<bridgeId>/device/<id>/`. A device that keeps its id but moves between those two
/// trees leaves the one it came from behind, and only this flag tells.
struct AnnouncedDevice {
    std::string id;
    bool        primary = false;
};

/// What was last SUCCESSFULLY announced, and the tree it went to.
///
/// The prefixes are recorded with the ids because every topic MqttOutput builds comes from the
/// CURRENT config, so after a rename nothing else knows where the previous tree was.
///
/// The record is updated only after a publish that actually left, so it always names the last
/// tree that received anything -- the only tree with something to clear. Two renames in a row
/// with a broker outage between them need no list of previous prefixes: the second rename finds
/// the record still naming the first tree, because the middle one never published.
///
/// Empty prefixes mean UNKNOWN, not "the default". A record written before this bridge tracked
/// them says nothing about where its topics went, and guessing would risk clearing the live
/// tree.
struct AnnouncementRecord {
    std::string                  baseTopic;
    std::string                  discoveryPrefix;
    std::vector<AnnouncedDevice> devices;

    bool prefixesKnown() const { return !baseTopic.empty() && !discoveryPrefix.empty(); }
};

/// Which previously announced devices left a DEVICE-SCOPED topic tree that nothing publishes to
/// any more, and whose retained payloads therefore have to be cleared.
///
/// Two cases, both of which leave a device's entities in Home Assistant forever with their last
/// value (availability is bridge-scoped, so an orphan never goes unavailable):
///   - it is gone from the configuration, or its address changed, which changes its id;
///   - it was promoted into the `driver` slot, so it publishes on the bridge-scoped tree now
///     and its old per-device tree has no owner.
///
/// The bridge-scoped tree is never cleared, deliberately. It is either owned by the device that
/// is primary now, or about to be inherited by the next one, so an existing install's entities
/// and recorder history survive the first device being re-addressed or replaced. Clearing it
/// would delete the live primary's entities. The residue is the discovery configs of
/// measurements the old primary published and the new one does not (see docs/mqtt.md).
///
/// Pure and host-testable on purpose: MqttOutput is compiled only for ESP32.
inline std::vector<std::string> devicesToForget(const std::vector<AnnouncedDevice>& announced,
                                                const std::vector<std::string>&     current,
                                                const std::string&                  primaryNow) {
    std::vector<std::string> out;
    for (const auto& a : announced) {
        if (a.primary) {
            continue;
        }
        const bool stillDeviceScoped =
            a.id != primaryNow &&
            std::find(current.begin(), current.end(), a.id) != current.end();
        if (!stillDeviceScoped &&
            std::find(out.begin(), out.end(), a.id) == out.end()) {
            out.push_back(a.id);
        }
    }
    return out;
}

}  // namespace heliograph::mqtt
