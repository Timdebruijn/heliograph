// SPDX-License-Identifier: MIT

#include "command_dispatcher.h"

#include <cmath>

namespace heliograph {
namespace {

bool onStep(double value, double minimum, double step) {
    if (step <= 0.0) {
        return true;
    }
    const double steps = (value - minimum) / step;
    return std::fabs(steps - std::round(steps)) < 1e-6;
}

}  // namespace

CommandDispatcher::CommandDispatcher(ClockFn clock, RateLimitPolicy rateLimit)
    : clock_(std::move(clock)), rateLimit_(rateLimit), limiter_(rateLimit) {}

namespace {

/// Whether this command changes whether the inverter runs at all, rather than by how much.
///
/// These get their own rate-limit track: never blocked by a burst of restricting traffic, but
/// still spaced, so they cannot be looped to saturate the bus either.
///
/// Why: a register write has no passive fallback. Unlike a relay, which falls back when its coil
/// is de-energised (docs/drm.md), a curtailment written to a holding register survives a dead
/// bridge, so the only way out of a commanded state is another command, and the throttle must
/// not be the reason one cannot be issued. RateLimited is a drop, not a defer: nothing queues
/// or retries. Losing "run" or "stop" is worse than losing "run at 60%", which an automation
/// sends again on its next tick.
///
/// Both directions, because which failure is safer depends on whose hazard is meant (grid
/// protection wants a guaranteed stop, availability a guaranteed start), and both are a single
/// small frame that carries no value that could be wrong.
///
/// Value-carrying commands are NOT included, not even a limit set to its maximum: deriving
/// "no limit" from driver-declared bounds fails when a driver declares minimum == maximum (or
/// leaves both at 0), because full curtailment then satisfies "value >= maximum".
bool changesRunState(const InverterCommand& command) {
    return command.type == InverterCommandType::Start ||
           command.type == InverterCommandType::Stop;
}

}  // namespace

bool CommandDispatcher::allowedAsRelease(uint64_t nowMs) {
    const uint64_t since = nowMs > lastReleaseMs_ ? nowMs - lastReleaseMs_ : 0;
    if (everReleased_ && since < rateLimit_.minIntervalMs) {
        return false;
    }
    everReleased_  = true;
    lastReleaseMs_ = nowMs;
    return true;
}

DispatchOutcome CommandDispatcher::dispatch(const InverterCommand& command,
                                            InverterDriver&        driver) {
    const uint64_t now = clock_ ? clock_() : 0;

    // 1. Global read-only mode. Checked first and independently of the driver, so that
    //    turning it on is sufficient on its own -- it cannot be defeated by a driver that
    //    advertises capabilities it should not have.
    if (readOnly_) {
        return {CommandResult::ReadOnlyMode,
                "bridge is in read-only mode; no write commands are accepted"};
    }

    // 1b. The write path's own enable. Rejected rather than ReadOnlyMode: the bridge is not in
    //     read-only mode -- the DRM relays may well be live -- this one path is switched off.
    if (!writesEnabled_) {
        return {CommandResult::Rejected,
                "inverter writes are disabled (control.inverter_writes_enabled is off)"};
    }

    const auto caps         = driver.capabilities();
    const auto needed       = requiredCapability(command.type);
    const std::string cname = commandTypeName(command.type);

    // 2. Capability. Note this asks the capabilities, never the driver id.
    if (needed == InverterCapability::_Count || !caps.canWrite(needed)) {
        return {CommandResult::Unsupported,
                "the active driver does not support '" + cname + "'"};
    }

    // 3. Range and step. Whether a value is required comes from the COMMAND TYPE, not from what
    //    the driver declared: a driver that sets the write bit but publishes no bounds is
    //    refused, because it claims it can move something without saying how far.
    const NumericCapability& nc = caps.numeric[static_cast<size_t>(command.type)];
    if (commandTakesNumericValue(command.type)) {
        if (!nc.supported || !nc.writable) {
            return {CommandResult::Unsupported,
                    "the active driver declares '" + cname +
                        "' writable but publishes no range for it"};
        }
        if (!command.numericValue.has_value()) {
            return {CommandResult::OutOfRange, "'" + cname + "' requires a numeric value"};
        }
        const double v = *command.numericValue;
        if (std::isnan(v) || v < nc.minimum || v > nc.maximum) {
            return {CommandResult::OutOfRange,
                    "value for '" + cname + "' is outside the supported range"};
        }
        if (!onStep(v, nc.minimum, nc.step)) {
            return {CommandResult::OutOfRange,
                    "value for '" + cname + "' is not a multiple of the step size"};
        }
    } else if (commandTakesEnumValue(command.type)) {
        // Membership, not range: a mode number the device does not implement is not a near
        // miss, it is a register set to something nobody has tested. As above, a driver that
        // declares the write and publishes no modes is refused.
        const EnumCapability& ec = caps.enums[static_cast<size_t>(command.type)];
        if (!ec.supported || !ec.writable) {
            return {CommandResult::Unsupported,
                    "the active driver declares '" + cname +
                        "' writable but publishes no modes for it"};
        }
        if (!command.enumValue.has_value()) {
            return {CommandResult::OutOfRange, "'" + cname + "' requires a mode selection"};
        }
        if (!ec.accepts(*command.enumValue)) {
            return {CommandResult::OutOfRange,
                    "mode for '" + cname + "' is not one this device declares"};
        }
    }

    // 4. Rate limit, last: a rejected command should not consume the allowance. Run/stop
    //    commands use a separate track so a burst of restricting traffic cannot swallow them --
    //    see changesRunState(). Only this bookkeeping is locked; the driver runs outside it.
    {
        std::lock_guard<std::mutex> lock(m_);
        const bool allowed = changesRunState(command) ? allowedAsRelease(now)
                                                      : limiter_.allow(now);
        if (!allowed) {
            return {CommandResult::RateLimited, "too many commands; try again shortly"};
        }
    }

    // Re-read both switches as late as possible: neither is held across the gates, so either
    // can have been thrown while this command was being checked. Narrows the window to the call
    // itself -- a command already on the bus cannot be recalled either way.
    if (readOnly_) {
        return {CommandResult::ReadOnlyMode,
                "bridge is in read-only mode; no write commands are accepted"};
    }
    if (!writesEnabled_) {
        return {CommandResult::Rejected,
                "inverter writes are disabled (control.inverter_writes_enabled is off)"};
    }

    const auto result = driver.execute(command);
    if (result == CommandResult::Ok) {
        return {result, "accepted"};
    }
    return {result, std::string("driver rejected the command: ") + commandResultName(result)};
}

}  // namespace heliograph
