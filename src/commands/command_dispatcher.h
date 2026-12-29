// SPDX-License-Identifier: MIT
//
// The single gate every inverter command must pass through, whatever asked for it. The one write
// that is not a command, a bus address change, is gated in app/bus_address_runner instead.
//
// Two drivers declare a write path (see docs/security.md); every command passes these gates
// first.

#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <string>

#include "rate_limiter.h"

#include "device/capability.h"
#include "device/clock.h"
#include "device/command.h"
#include "drivers/inverter_driver.h"

namespace heliograph {

struct DispatchOutcome {
    CommandResult result = CommandResult::Rejected;
    /// Why, in terms a REST client or the web UI can show verbatim.
    std::string reason;
};

class CommandDispatcher {
public:
    explicit CommandDispatcher(ClockFn clock, RateLimitPolicy rateLimit = {});

    /// Global kill switch, independent of driver capabilities. On by default (the web UI shows it
    /// inverted, as "Allow control").
    ///
    /// Atomic rather than mutex-guarded: a kill switch must never wait behind a dispatch that
    /// holds the rate-limiter mutex.
    void setReadOnlyMode(bool readOnly) { readOnly_ = readOnly; }
    bool readOnlyMode() const { return readOnly_; }

    /// The inverter-write path's own enable (control.inverter_writes_enabled), checked right
    /// after the kill switch. Separate from it so that turning read-only mode off for the DRM
    /// relays does not, by itself, open the inverter-write path as well. Off by default and
    /// atomic for the same reason readOnly_ is.
    void setWritesEnabled(bool enabled) { writesEnabled_ = enabled; }
    bool writesEnabled() const { return writesEnabled_; }

    /// Checks, in order: read-only mode, the write path's enable, capability, value range, rate
    /// limit. Only then does the command reach the driver.
    ///
    /// Thread-safe for its own state: the burst counter is read-modify-write, so two concurrent
    /// callers could each take the last free slot. Today dispatch() is only called from
    /// rs485Task, one at a time (CommandQueue's single pending slot serialises every submission),
    /// but the contract holds if that changes.
    ///
    /// The lock covers ONLY the rate-limiter bookkeeping and is released before the driver runs.
    /// execute() on a real driver is an RS485 transaction that waits up to 2 s for the bus lock
    /// and then up to 3 s for the reply; holding a mutex across that would stall every other
    /// caller. Bus exclusivity is the transport's job (Transport::lock).
    ///
    /// Both switches are re-read immediately before execute() to narrow the window, but a
    /// command already on the bus cannot be recalled by switching to read-only, exactly as a
    /// poll in flight cannot be.
    DispatchOutcome dispatch(const InverterCommand& command, InverterDriver& driver);

private:
    bool allowedAsRelease(uint64_t nowMs);

    ClockFn clock_;
    /// Backs the RELEASE track only. The ordinary track's copy lives inside limiter_; this one
    /// stays because allowedAsRelease() needs the interval and is not a RateLimiter.
    RateLimitPolicy   rateLimit_;
    std::atomic<bool> readOnly_{true};
    std::atomic<bool> writesEnabled_{false};

    /// Guards the rate-limiter fields below, and nothing else.
    std::mutex m_;

    /// The ordinary track. See rate_limiter.h for the two traps its arithmetic avoids.
    RateLimiter limiter_;

    // Run/stop commands run on their own track (see changesRunState() in the .cpp). Two plain
    // fields rather than a second RateLimiter: a burst of 0 would reproduce this only by
    // accident of the arithmetic.
    bool     everReleased_  = false;
    uint64_t lastReleaseMs_ = 0;
};

}  // namespace heliograph
