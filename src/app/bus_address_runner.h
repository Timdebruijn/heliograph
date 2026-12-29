// SPDX-License-Identifier: MIT
//
// Changes the Modbus address a device answers at, and checks that it moved.
//
// Devices leave the factory on the same address, so a chain has to be set up one unit at a time.
// The danger is writing to two units at once: both would take the new address and stay stuck
// together. So nothing is written unless one serial number reads back twice, identically, and
// matches the one the caller confirmed, and unless the new address is silent.
//
// That is strong evidence and not proof. Two units whose replies collide normally garble each
// other, but one much stronger on the wire could mask the other; and a unit that is switched off
// is silent at an address it still owns. Connecting one new unit at a time is what closes both.
//
// Same handover as the register reader: the web handler requests, rs485Task runs it in place of
// one poll. This one WRITES, so unlike the reader it is under security.read_only_mode, checked
// again when it runs. It is not an InverterCommand and does not pass through the dispatcher:
// MQTT and Home Assistant must not be able to reach it.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "protocols/modbus/modbus_client.h"
#include "transport/serial_profile.h"
#include "transport/transport.h"

namespace heliograph {

inline constexpr uint8_t  kMinUnitId          = 1;
inline constexpr uint8_t  kMaxUnitId          = 247;
inline constexpr uint16_t kMaxSerialRegisters = 16;
/// At least one vendor's Modbus document asks for 850 ms between commands and advises a second.
inline constexpr uint32_t kBusAddressGapMs = 1000;

enum class BusAddressAction : uint8_t {
    Identify,  ///< read the serial number at `from`; writes nothing
    Change,    ///< move the device with `serial` from `from` to `to`, then check
    Verify,    ///< only the check, for a device that needed a power cycle; writes nothing
};

/// A register map that says how to change its device's address. Filled in by main from the
/// compiled-in profiles, so neither this file nor the REST layer knows a profile table.
struct BusAddressProfile {
    std::string id;
    std::string displayName;
    uint16_t    addressRegister = 0;
    uint16_t    serialStart     = 0;
    uint16_t    serialCount     = 0;
    bool        verified        = false;  ///< the register was confirmed on hardware
    SerialProfile line{};                 ///< the settings this family ships with
};

struct BusAddressRequest {
    BusAddressAction action = BusAddressAction::Identify;
    std::string      profile;      ///< carried for the report only
    uint16_t         addressRegister = 0;
    uint16_t         serialStart     = 0;
    uint16_t         serialCount     = 0;
    uint8_t          from            = 1;
    uint8_t          to              = 0;  ///< not used by Identify
    std::string      serial;               ///< the confirmed serial; not used by Identify
    /// The line settings to put on the bus first. Empty when the running drivers already hold it
    /// at the device's settings. After a run with it set, the caller must give the drivers their
    /// line back.
    std::optional<SerialProfile> line;
};

enum class BusAddressStatus : uint8_t { Idle, Requested, Done };

enum class BusAddressResult : uint8_t {
    None,
    Identified,      ///< Identify: `serial` holds what the device answered
    Moved,           ///< the serial answers at `to`, and `from` is silent
    NotApplied,      ///< still at `from`: it may need a power cycle; use Verify after one
    NoAnswer,        ///< silence where the device should be
    Unstable,        ///< garbled or changing replies: probably two devices on one address
    NoSerial,        ///< it answered, but without a usable serial number
    SerialMismatch,  ///< another device than the confirmed one
    TargetInUse,     ///< something answers at `to`; nothing was written
    Refused,         ///< the device answered the write with a Modbus exception
    Conflict,        ///< both addresses answer, or one gives a garbled or unexpected reply
    ReadOnly,        ///< control was switched off before the request ran; nothing was written
    TransportError,
};

const char* busAddressActionName(BusAddressAction action);
const char* busAddressStatusName(BusAddressStatus status);
const char* busAddressResultName(BusAddressResult result);

struct BusAddressReport {
    BusAddressStatus  status = BusAddressStatus::Idle;
    BusAddressRequest request;
    BusAddressResult  result = BusAddressResult::None;
    std::string       serial;  ///< read from the device; empty when none was
    /// The write went out and was not refused. With any result but Moved, the device's address
    /// is then not certain until Verify says so.
    bool written = false;
};

/// Two ASCII characters per register, high byte first, trailing padding removed. Empty when that
/// is not a serial number: unprintable bytes, or one character repeated (a blank field reads as
/// all zeros or all spaces, and would "match" on every unit).
std::string decodeSerial(const uint16_t* registers, uint16_t count);

class BusAddressRunner {
public:
    /// Web task. False when one is waiting or the request is out of bounds. The REST layer
    /// validates first; this is the last line.
    bool request(const BusAddressRequest& request);

    /// rs485Task. Runs a waiting request and returns true if it did. `writesAllowed` is read at
    /// this moment, not when the request was accepted.
    ///
    /// `pause` is called before every transaction and should wait kBusAddressGapMs. A device may
    /// ignore a request that follows too soon, which here would read as a free address, and a
    /// reply that arrives late must be flushed rather than taken for the next one's.
    bool runIfRequested(Transport& transport, bool writesAllowed,
                        const std::function<void()>& pause);

    BusAddressReport report() const;
    bool             busy() const;

private:
    mutable std::mutex mutex_;
    BusAddressReport   report_;
};

}  // namespace heliograph
