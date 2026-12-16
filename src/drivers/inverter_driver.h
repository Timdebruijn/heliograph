// SPDX-License-Identifier: MIT
//
// The driver interface. Brand-specific code is reachable only through it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "device/capability.h"
#include "device/command.h"
#include "device/device_identity.h"
#include "device/device_state.h"
#include "device/fault_record.h"
#include "diagnostic_query.h"
#include "driver_descriptor.h"
#include "transport/transport.h"

namespace heliograph {

struct ProbeResult {
    bool responded      = false;
    bool checksumValid  = false;
    /// Bytes came back but did not identify anything -- a reply that failed its checksum, or a
    /// frame that made no sense. Deliberately separate from `responded`, which stops the profile
    /// sweep: garbage at the wrong line speed must not claim a device.
    ///
    /// On an ADDRESS sweep the same signal means something different: two inverters left on one
    /// unit id answer together and their replies collide into a bad checksum, so "traffic here,
    /// no device" is the duplicate-address diagnosis (DiscoveryOutcome::unidentified).
    bool sawTraffic = false;
    /// 0-100. Only meaningful relative to other drivers probed on the same bus.
    int  confidenceScore = 0;

    std::string detectedManufacturer;
    std::string detectedModel;
    std::string serialNumber;
    std::string firmwareVersion;

    /// Human-readable trail of what was observed, shown verbatim in the discovery wizard.
    /// The user has to be able to judge a match themselves when the score is ambiguous.
    std::vector<std::string> evidence;
};

enum class PollResult : uint8_t {
    Ok,
    Timeout,
    ChecksumError,
    InvalidFrame,
    NotRegistered,
    TransportError,
};

const char* pollResultName(PollResult result);

/// What the wire did, counted per transaction rather than per poll.
///
/// A poll is a verdict over several transactions: a driver that reads more than one block
/// reports Ok as soon as one of them decodes, so a PollResult would hide a bus that corrupts a
/// third of its frames. These counts are the early warning for the cabling.
///
/// Cumulative and monotonic for the driver's lifetime. DeviceContext takes the difference
/// across each poll (unsigned, so correct across a wrap), so a driver only has to count.
struct BusErrorCounts {
    /// Bytes came back corrupted: the wire. See docs/rs485-bus.md.
    uint32_t checksumErrors = 0;
    /// A read that got no answer at all.
    uint32_t timeouts       = 0;
    /// An intact frame that was not usable: a reply from the wrong unit, a structurally
    /// unreadable one, or a payload this driver cannot decode. Addressing or a device quirk,
    /// not cabling.
    ///
    /// One deliberate asymmetry: the PMU drivers do NOT count a well-formed frame addressed to
    /// someone else. On a half-duplex bus that branch also catches our own transmission coming
    /// back, and the two are not distinguishable there, so counting it would put a per-poll
    /// slope on every installation that echoes. The Modbus drivers have no such ambiguity and
    /// do count it. Compare installations of the same protocol, not across protocols.
    uint32_t invalidFrames  = 0;
};

class InverterDriver {
public:
    virtual ~InverterDriver() = default;

    virtual const DriverDescriptor& descriptor() const = 0;

    virtual bool begin(Transport& transport) = 0;

    /// Read-only identification attempt. Must never write to the device.
    virtual ProbeResult probe() = 0;

    /// Reads the device and fills `state`.
    ///
    /// Contract: `state` may only be modified when returning Ok. On any failure the caller
    /// keeps the previous state, so a partially decoded frame can never surface as data.
    virtual PollResult poll(DeviceState& state) = 0;

    /// Frame-level tallies for the metrics. Pure virtual on purpose: a default returning zero
    /// would let a new driver ship with a permanently flat checksum counter.
    ///
    /// Errors seen during probe() count too. DiscoveryEngine probes through its own throwaway
    /// driver instances, never the polling one, so a discovery sweep does not land in the
    /// installation's metrics.
    virtual BusErrorCounts busErrors() const = 0;

    virtual DeviceIdentity       identity() const     = 0;
    virtual InverterCapabilities capabilities() const = 0;

    /// Returns CommandResult::Unsupported for a read-only driver.
    virtual CommandResult execute(const InverterCommand& command) = 0;

    /// Optional: named READ queries for someone working out what the device supports. Empty by
    /// default. See diagnostic_query.h.
    virtual std::vector<DiagnosticQuery> diagnosticQueries() const { return {}; }

    /// Optional: raw frames worth keeping because the device's fault state changed. Drains what
    /// polls produced since the last call. Bus task only, like poll(): it moves state the poll
    /// wrote. Empty by default. See device/fault_record.h.
    virtual std::vector<FaultRecord> takeFaultRecords() { return {}; }

    /// Optional: reads values out of a frame this driver put in a FaultRecord. A PURE function
    /// of its arguments -- const, and it must not touch anything a poll writes -- because the
    /// web task calls it while the bus task polls. That is the same safety argument as
    /// diagnosticQueries(), which the web task also calls: both only read what is fixed once the
    /// driver is built. Empty when the frame holds nothing it can read.
    virtual std::vector<FaultFrameField> decodeFaultFrame(const uint8_t* frame,
                                                          size_t         len) const {
        (void)frame;
        (void)len;
        return {};
    }

    /// Runs one query from diagnosticQueries() by name. Called from the bus task only, in place
    /// of a poll. An unlisted name must return UnknownQuery without touching the bus.
    virtual DiagnosticQueryResult runDiagnosticQuery(const std::string& name) {
        (void)name;
        return {};
    }
};

}  // namespace heliograph
