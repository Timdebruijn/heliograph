// SPDX-License-Identifier: MIT
//
// Token-bucket throttle: a burst allowance that refills after a quiet period.
//
// Shared by the command dispatcher and the relay controller. A value type, not a base class:
// each user owns an instance, its own policy, its own locking, and its own choice of which
// operations are throttled. Only the arithmetic is shared, and it has two traps, both hit
// first in the relay controller's own copy before this was shared:
//
//  1. "Never accepted" is an explicit flag, not a lastAcceptedMs_ == 0 sentinel. millis() at
//     boot IS near zero, so the sentinel would let an unlimited burst through during the first
//     seconds after a restart, exactly when something is retrying.
//
//  2. Elapsed time is clamped, never wrapped. On an unsigned type a clock that steps backwards
//     makes the subtraction enormous, which reads as "quiet for ages" and refills the whole
//     allowance: the throttle fails OPEN. The esp_timer clock this ships with is monotonic,
//     but the clock is injectable and the failure direction is the permissive one.
//
// Header-only, so no new translation unit has to be added to build_src_filter in
// platformio.ini.

#pragma once

#include <cstdint>

namespace heliograph {

struct RateLimitPolicy {
    /// Minimum spacing between accepted commands.
    uint32_t minIntervalMs = 1000;
    /// How many may be issued back to back before the spacing applies.
    uint32_t burst = 3;
};

/// Not thread-safe by design. Callers that need it hold their own lock around allow(), because
/// only they know how much else belongs inside the same critical section.
class RateLimiter {
public:
    RateLimiter() = default;
    explicit RateLimiter(RateLimitPolicy policy) : policy_(policy) {}

    /// True if this call may proceed, and records it as accepted. False leaves the state
    /// untouched, so a refused call does not consume the allowance.
    bool allow(uint64_t nowMs) {
        const uint64_t since = nowMs > lastAcceptedMs_ ? nowMs - lastAcceptedMs_ : 0;  // trap 2
        if (everAccepted_ && since >= policy_.minIntervalMs) {
            burstUsed_ = 0;  // quiet long enough, the allowance refills
        }
        if (burstUsed_ < policy_.burst) {
            ++burstUsed_;
            accept(nowMs);
            return true;
        }
        if (!everAccepted_ || since >= policy_.minIntervalMs) {  // trap 1
            accept(nowMs);
            return true;
        }
        return false;
    }

private:
    void accept(uint64_t nowMs) {
        everAccepted_   = true;
        lastAcceptedMs_ = nowMs;
    }

    RateLimitPolicy policy_{};
    bool            everAccepted_   = false;
    uint64_t        lastAcceptedMs_ = 0;
    uint32_t        burstUsed_      = 0;
};

}  // namespace heliograph
