// SPDX-License-Identifier: MIT
//
// Runs a capture that does NOT stop the bridge polling.
//
// The opposite mechanics to CaptureRunner. That one takes an iteration of rs485Task away from
// polling and spends the whole window inside it, because for an unidentified device the
// bridge's own traffic would be noise in the recording. Here the bridge's own traffic IS the
// recording, so taking the bus away would record nothing (issue #62).
//
// So this runner never occupies an iteration. It ARMS: hangs a BusTap on the transport and
// returns immediately. Polling continues, the tap fills from inside the driver's own
// transactions, and a later visit unhooks it when the window has closed. No `continue` in
// rs485Task, no bus lock, and no line reconfiguration, so the lineReconfigured /
// restoreDriverLine() handling of the passive mode does not apply.
//
// Which task does what; the split is the only thing keeping this safe without a lock on the
// byte path:
//
//   - request() runs on the web task. It only sets a pending state.
//   - service() runs on rs485Task. It is the ONLY thing that touches the tap or the transport's
//     tap pointer, which is what the transport's lifetime rule requires.
//   - report() runs on the web task, under the mutex, and returns frames only once the capture
//     is Done. A page polling for progress gets status and elapsed time while it runs; handing
//     out a half-written frame list would mean copying a vector the bus task is appending to.

#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "device/clock.h"
#include "diagnostics/bus_tap.h"
#include "transport/transport.h"

namespace heliograph {

enum class DriverCaptureStatus : uint8_t {
    Idle,
    /// Requested, not yet picked up by rs485Task.
    Requested,
    /// Armed: the tap is on the transport and the bridge is polling normally.
    Running,
    Done,
};

const char* driverCaptureStatusName(DriverCaptureStatus status);

/// What one visit from the bus task actually did.
enum class DriverCaptureService : uint8_t {
    /// Nothing pending, nothing running.
    Idle,
    /// A pending request was armed on this visit. The tap is now on the transport.
    Armed,
    /// Armed on an earlier visit and still inside its window.
    Recording,
    /// The window closed on this visit: the tap is off and the report is complete.
    Collected,
};

struct DriverCaptureReport {
    DriverCaptureStatus            status = DriverCaptureStatus::Idle;
    diag::TapConfig                config;
    /// The driver's own line, echoed back (not an operator guess). The idle gap derives from it,
    /// and the framing cannot be checked without it.
    SerialProfile                  profile;
    std::vector<diag::TappedFrame> frames;
    uint32_t totalBytes   = 0;
    uint32_t txFrames     = 0;
    uint32_t rxFrames     = 0;
    uint32_t modbusFrames = 0;
    uint32_t pmuFrames    = 0;
    bool     truncated    = false;
    uint32_t idleGapMs    = 0;
    uint64_t requestedMs  = 0;
    uint64_t startedMs    = 0;
    uint64_t finishedMs   = 0;
};

class DriverCaptureRunner {
public:
    explicit DriverCaptureRunner(ClockFn clock);

    /// Called from the web task. False when one is already pending or running; the REST layer
    /// turns that into 409.
    bool request(const diag::TapConfig& config, const SerialProfile& profile);

    /// Called from rs485Task, once per iteration, before anything else it does.
    ///
    /// Arms a pending request and unhooks a finished one. Returns immediately in every case --
    /// this must NEVER cause the caller to skip its poll, because the poll is what it is
    /// recording.
    ///
    /// The return says which transition happened, so the caller can log arming and collecting
    /// exactly once each.
    DriverCaptureService service(Transport& transport);

    // No cancel: nothing that would take the bus for itself can start while this is armed --
    // discovery and the passive capture are both refused at request time.

    DriverCaptureReport report() const;
    bool                busy() const;

private:
    void collect(uint64_t nowMs);

    ClockFn                        clock_;
    mutable std::mutex             mutex_;
    DriverCaptureReport            report_;
    /// Touched only by service(), i.e. only by the bus task. Deliberately outside the mutex:
    /// no other task may look at it, and a lock would drag the web task's mutex into the
    /// per-byte path.
    std::unique_ptr<diag::BusTap>  tap_;
};

/// Ceiling on a requested window.
///
/// The same number as the passive capture, for a different reason. There it bounds how long one
/// request can stop the inverter being polled; nothing is stopped here, so this bounds how long
/// a recorder sits in the RS485 path and how much of the report can accumulate.
inline constexpr uint32_t kMaxDriverCaptureSeconds = 300;

/// Ceiling on the number of records, and LOWER than the passive capture's 256 on purpose.
///
/// Not a memory limit on the tap -- it is what keeps a finished capture fetchable. Each record
/// in this report carries two fields the passive one does not (`direction`, `cut_by`), which is
/// roughly 48 extra bytes of JSON per record, and the response is bounded at
/// kMaxCaptureResponseBytes. Measured against the true worst case (six-digit timestamps, the
/// longest cut_by name, the full 12 KB of bytes): 128 records render to 56.0 KB, 160 to 60.3 KB,
/// and 200 does not fit at all.
///
/// A larger request would complete and spend real bus time, then only ever answer 500, so it is
/// refused up front. 128 records is 64 exchanges, many poll cycles.
inline constexpr long kMaxDriverCaptureFrames = 128;

}  // namespace heliograph
