// SPDX-License-Identifier: MIT
//
// Generic command model. Every command passes the dispatcher's gates (read-only mode, the
// write path's own switch, capability, range, rate limit) before a driver sees it, and those
// gates are a tested contract rather than a promise. See docs/device-profiles/write-path.md.

#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "capability.h"

namespace heliograph {

/// Where a command came from. Provenance, not routing -- nothing dispatches on this.
///
/// It is set (MQTT and REST handlers) and, today, never read. It stays because Internal is the
/// marker the grid-source design depends on: a freshness gate has to tell a command derived
/// from our own measurements apart from one an outside system decided, and only the originator
/// knows which. That consumer does not exist yet. There is no Web value: the dashboard sends an
/// HTTP request and arrives as Rest. There is no ModbusTcp value: that server refuses writes.
enum class CommandSource : uint8_t {
    Mqtt,
    Rest,
    Internal,
};

struct InverterCommand {
    InverterCommandType     type{};
    std::optional<double>   numericValue;
    std::optional<int32_t>  enumValue;
    CommandSource           source = CommandSource::Internal;
    std::string             requestId;
    uint64_t                createdAtMs = 0;
};

/// Every request id this firmware generates itself (see submitCommand() in main.cpp) starts
/// with this. A caller-supplied id (REST body or MQTT payload) is refused if it also starts
/// with it, so the two namespaces cannot collide and a caller-chosen "auto-3" cannot steal or
/// leak another request's outcome from CommandQueue::outcomeFor().
inline constexpr const char* kAutoRequestIdPrefix = "auto-";

/// A caller-supplied request id longer than this is refused rather than truncated. Bounds the
/// JSON accept/reject/outcome acks that embed it (see json_util.h's buildCommand*Payload) well
/// under their byte budgets, so an oversized id cannot itself make one of those payloads
/// overflow and silently ship empty.
inline constexpr size_t kMaxRequestIdLength = 64;

/// Ceiling on a raw command-request body (REST POST /commands or an MQTT command/set message)
/// before it is handed to parseCommandRequest. A real body fits well under 200 bytes. REST
/// bodies are already bounded by kMaxRequestBytes (rest_payloads.h); MQTT has no equivalent
/// gate upstream of this.
inline constexpr size_t kMaxCommandPayloadBytes = 512;

enum class CommandResult : uint8_t {
    Ok,
    /// The driver does not implement this command at all. A read-only driver returns this
    /// for every command type.
    Unsupported,
    Rejected,
    ReadOnlyMode,
    OutOfRange,
    RateLimited,
    DriverError,
    Timeout,
};

const char* commandResultName(CommandResult result);
const char* commandTypeName(InverterCommandType type);

/// The reverse of commandTypeName: the type whose name is `name`, or false if none matches.
/// Compares against commandTypeName's own table, so the two directions cannot drift apart.
bool commandTypeFromName(const std::string& name, InverterCommandType& out);

/// The capability a command type requires. Used by the dispatcher to check a command
/// against the active driver's capabilities without knowing which driver it is.
InverterCapability requiredCapability(InverterCommandType type);

/// Whether this command type carries a number at all.
///
/// A property of the COMMAND, not of what a driver declared: a driver that sets the write bit
/// but publishes no bounds is refused rather than skipping the range check.
bool commandTakesNumericValue(InverterCommandType type);

/// Whether this command type carries an enum selection instead of a number.
bool commandTakesEnumValue(InverterCommandType type);

}  // namespace heliograph
