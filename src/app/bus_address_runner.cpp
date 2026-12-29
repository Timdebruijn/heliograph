// SPDX-License-Identifier: MIT

#include "bus_address_runner.h"

namespace heliograph {
namespace {

/// How often to look for the device after the write. A silent address costs a full response
/// timeout, which is also the time a device gets to switch over.
constexpr int kCheckRounds = 3;

/// Exceptions 01 to 03 say the request itself was not acceptable, so nothing was written. The
/// later codes (failed halfway, acknowledged, busy) do not say that, and are settled by looking.
constexpr uint8_t kLastPlainRefusal = 0x03;

enum class Seen : uint8_t { Serial, Silent, Garbled, NoSerial, Transport };

struct Look {
    Seen        seen = Seen::Silent;
    std::string serial;

    bool is(const std::string& expected) const {
        return seen == Seen::Serial && serial == expected;
    }
};

/// The transport, with a pause before every transaction.
struct Bus {
    Transport&                   transport;
    const std::function<void()>& pause;

    Transport& ready() {
        if (pause) {
            pause();
        }
        return transport;
    }
};

Look lookAt(Bus& bus, const BusAddressRequest& r, uint8_t unit) {
    uint16_t                  registers[kMaxSerialRegisters] = {};
    const modbus::ReadOutcome outcome =
        modbus::readRegisters(bus.ready(), unit, modbus::kReadHoldingRegisters, r.serialStart,
                              r.serialCount, registers, kMaxSerialRegisters);
    Look look;
    switch (outcome.status) {
        case modbus::ReadStatus::Ok:
            look.serial = decodeSerial(registers, r.serialCount);
            look.seen   = look.serial.empty() ? Seen::NoSerial : Seen::Serial;
            break;
        case modbus::ReadStatus::Exception:
            look.seen = Seen::NoSerial;
            break;
        case modbus::ReadStatus::Timeout:
            look.seen = outcome.sawBytes ? Seen::Garbled : Seen::Silent;
            break;
        case modbus::ReadStatus::Crc:
        case modbus::ReadStatus::Protocol:
            look.seen = Seen::Garbled;
            break;
        case modbus::ReadStatus::TransportError:
            look.seen = Seen::Transport;
            break;
    }
    return look;
}

BusAddressResult resultOf(Seen seen) {
    switch (seen) {
        case Seen::Serial:    return BusAddressResult::Identified;
        case Seen::Silent:    return BusAddressResult::NoAnswer;
        case Seen::Garbled:   return BusAddressResult::Unstable;
        case Seen::NoSerial:  return BusAddressResult::NoSerial;
        case Seen::Transport: return BusAddressResult::TransportError;
    }
    return BusAddressResult::TransportError;
}

/// Reads the serial twice. Two units on one address garble each other's replies because their
/// serials differ; twice, because once could be luck.
BusAddressResult identify(Bus& bus, const BusAddressRequest& r, std::string& serial) {
    const Look first = lookAt(bus, r, r.from);
    if (first.seen != Seen::Serial) {
        return resultOf(first.seen);
    }
    const Look second = lookAt(bus, r, r.from);
    if (second.seen == Seen::Transport) {
        return BusAddressResult::TransportError;
    }
    if (!second.is(first.serial)) {
        return BusAddressResult::Unstable;
    }
    serial = first.serial;
    return BusAddressResult::Identified;
}

BusAddressResult check(Bus& bus, const BusAddressRequest& r, std::string& serial) {
    Look atNew;
    Look atOld;
    // Anything at the old address that is not the device on its way out. One sighting settles it:
    // a second device that then misses a few requests has not gone away.
    const auto strangerAtOld = [&] {
        return atOld.seen != Seen::Silent && atOld.seen != Seen::Transport &&
               (!atOld.is(r.serial) || atNew.is(r.serial));
    };
    for (int round = 0; round < kCheckRounds; ++round) {
        atNew = lookAt(bus, r, r.to);
        atOld = lookAt(bus, r, r.from);
        // Silent twice, as the new address had to be before the write.
        if (atNew.is(r.serial) && atOld.seen == Seen::Silent) {
            atOld = lookAt(bus, r, r.from);
            if (atOld.seen == Seen::Silent) {
                serial = atNew.serial;
                return BusAddressResult::Moved;
            }
        }
        if (strangerAtOld()) {
            return BusAddressResult::Conflict;
        }
    }
    if (atNew.seen == Seen::Transport || atOld.seen == Seen::Transport) {
        return BusAddressResult::TransportError;
    }
    if (atNew.seen == Seen::Silent && atOld.is(r.serial)) {
        serial = atOld.serial;
        return BusAddressResult::NotApplied;
    }
    if (atNew.seen == Seen::Silent && atOld.seen == Seen::Silent) {
        return BusAddressResult::NoAnswer;
    }
    return BusAddressResult::Conflict;
}

BusAddressResult change(Bus& bus, const BusAddressRequest& r, std::string& serial,
                        bool& written) {
    const BusAddressResult found = identify(bus, r, serial);
    if (found != BusAddressResult::Identified) {
        return found;
    }
    if (serial != r.serial) {
        return BusAddressResult::SerialMismatch;
    }
    // Twice as well: one lost request must not make an occupied address look free.
    for (int i = 0; i < 2; ++i) {
        const Look target = lookAt(bus, r, r.to);
        if (target.seen == Seen::Transport) {
            return BusAddressResult::TransportError;
        }
        if (target.seen != Seen::Silent) {
            return BusAddressResult::TargetInUse;
        }
    }
    const modbus::TransactionOutcome outcome =
        modbus::writeSingleRegister(bus.ready(), r.from, r.addressRegister, r.to);
    if (outcome.status == modbus::TransactionStatus::Exception &&
        outcome.exceptionCode <= kLastPlainRefusal) {
        return BusAddressResult::Refused;
    }
    if (outcome.status == modbus::TransactionStatus::TransportError) {
        return BusAddressResult::TransportError;
    }
    // Any other outcome, a missing echo included, is settled by looking: a device may switch
    // before it answers, or answer from its new address.
    written = true;
    return check(bus, r, serial);
}

}  // namespace

const char* busAddressActionName(BusAddressAction action) {
    switch (action) {
        case BusAddressAction::Identify: return "identify";
        case BusAddressAction::Change:   return "change";
        case BusAddressAction::Verify:   return "verify";
    }
    return "unknown";
}

const char* busAddressStatusName(BusAddressStatus status) {
    switch (status) {
        case BusAddressStatus::Idle:      return "idle";
        case BusAddressStatus::Requested: return "requested";
        case BusAddressStatus::Done:      return "done";
    }
    return "unknown";
}

const char* busAddressResultName(BusAddressResult result) {
    switch (result) {
        case BusAddressResult::None:           return "none";
        case BusAddressResult::Identified:     return "identified";
        case BusAddressResult::Moved:          return "moved";
        case BusAddressResult::NotApplied:     return "not_applied";
        case BusAddressResult::NoAnswer:       return "no_answer";
        case BusAddressResult::Unstable:       return "unstable";
        case BusAddressResult::NoSerial:       return "no_serial";
        case BusAddressResult::SerialMismatch: return "serial_mismatch";
        case BusAddressResult::TargetInUse:    return "target_in_use";
        case BusAddressResult::Refused:        return "refused";
        case BusAddressResult::Conflict:       return "conflict";
        case BusAddressResult::ReadOnly:       return "read_only_mode";
        case BusAddressResult::TransportError: return "transport_error";
    }
    return "unknown";
}

std::string decodeSerial(const uint16_t* registers, uint16_t count) {
    std::string text;
    for (uint16_t i = 0; i < count; ++i) {
        text.push_back(static_cast<char>(registers[i] >> 8));
        text.push_back(static_cast<char>(registers[i] & 0xFF));
    }
    while (!text.empty() && (text.back() == '\0' || text.back() == ' ')) {
        text.pop_back();
    }
    // Space is refused inside the text too: the serial travels back in a query parameter.
    for (const char c : text) {
        if (c <= ' ' || c > '~') {
            return {};
        }
    }
    if (text.empty() || text.find_first_not_of(text.front()) == std::string::npos) {
        return {};
    }
    return text;
}

bool BusAddressRunner::request(const BusAddressRequest& request) {
    const auto validUnit = [](uint8_t unit) { return unit >= kMinUnitId && unit <= kMaxUnitId; };
    if (!validUnit(request.from) || request.serialCount == 0 ||
        request.serialCount > kMaxSerialRegisters) {
        return false;
    }
    if (request.action != BusAddressAction::Identify &&
        (!validUnit(request.to) || request.to == request.from || request.serial.empty())) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (report_.status == BusAddressStatus::Requested) {
        return false;
    }
    report_         = BusAddressReport{};
    report_.status  = BusAddressStatus::Requested;
    report_.request = request;
    return true;
}

bool BusAddressRunner::runIfRequested(Transport& transport, bool writesAllowed,
                                      const std::function<void()>& pause) {
    BusAddressRequest request;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (report_.status != BusAddressStatus::Requested) {
            return false;
        }
        request = report_.request;
    }
    // Outside the lock, as in RegisterReader: report() has to stay answerable meanwhile, and
    // request() refuses while the status is Requested.
    BusAddressResult result  = BusAddressResult::TransportError;
    std::string      serial;
    bool             written = false;
    Bus              bus{transport, pause};
    if (request.action == BusAddressAction::Change && !writesAllowed) {
        result = BusAddressResult::ReadOnly;
    } else if (!request.line.has_value() || transport.configure(*request.line)) {
        switch (request.action) {
            case BusAddressAction::Identify:
                result = identify(bus, request, serial);
                break;
            case BusAddressAction::Change:
                result = change(bus, request, serial, written);
                break;
            case BusAddressAction::Verify:
                result = check(bus, request, serial);
                break;
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    report_.result  = result;
    report_.serial  = serial;
    report_.written = written;
    report_.status  = BusAddressStatus::Done;
    return true;
}

BusAddressReport BusAddressRunner::report() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return report_;
}

bool BusAddressRunner::busy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return report_.status == BusAddressStatus::Requested;
}

}  // namespace heliograph
