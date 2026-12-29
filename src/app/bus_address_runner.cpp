// SPDX-License-Identifier: MIT

#include "bus_address_runner.h"

namespace heliograph {
namespace {

/// How often to look for the device after the write. A silent address costs a full response
/// timeout, which is also the time a device gets to switch over.
constexpr int kCheckRounds = 3;

/// Exception 05: "accepted, still working on it". Not a refusal, so it is settled by looking.
constexpr uint8_t kExceptionAcknowledge = 0x05;

enum class Seen : uint8_t { Serial, Silent, Garbled, NoSerial, Transport };

struct Look {
    Seen        seen = Seen::Silent;
    std::string serial;

    bool is(const std::string& expected) const {
        return seen == Seen::Serial && serial == expected;
    }
};

Look lookAt(Transport& transport, const BusAddressRequest& r, uint8_t unit) {
    uint16_t                  registers[kMaxSerialRegisters] = {};
    const modbus::ReadOutcome outcome =
        modbus::readRegisters(transport, unit, modbus::kReadHoldingRegisters, r.serialStart,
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
BusAddressResult identify(Transport& transport, const BusAddressRequest& r, std::string& serial) {
    const Look first = lookAt(transport, r, r.from);
    if (first.seen != Seen::Serial) {
        return resultOf(first.seen);
    }
    const Look second = lookAt(transport, r, r.from);
    if (second.seen == Seen::Transport) {
        return BusAddressResult::TransportError;
    }
    if (!second.is(first.serial)) {
        return BusAddressResult::Unstable;
    }
    serial = first.serial;
    return BusAddressResult::Identified;
}

BusAddressResult check(Transport& transport, const BusAddressRequest& r, std::string& serial) {
    Look atNew;
    Look atOld;
    for (int round = 0; round < kCheckRounds; ++round) {
        atNew = lookAt(transport, r, r.to);
        atOld = lookAt(transport, r, r.from);
        // The old address has to be silent twice, as the new one had to be before the write: a
        // second device left there may miss one request.
        if (atNew.is(r.serial) && atOld.seen == Seen::Silent) {
            atOld = lookAt(transport, r, r.from);
        } else {
            continue;
        }
        if (atOld.seen == Seen::Silent) {
            serial = atNew.serial;
            return BusAddressResult::Moved;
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

BusAddressResult change(Transport& transport, const BusAddressRequest& r, std::string& serial,
                        bool& written) {
    const BusAddressResult found = identify(transport, r, serial);
    if (found != BusAddressResult::Identified) {
        return found;
    }
    if (serial != r.serial) {
        return BusAddressResult::SerialMismatch;
    }
    // Twice as well: one lost request must not make an occupied address look free.
    for (int i = 0; i < 2; ++i) {
        const Look target = lookAt(transport, r, r.to);
        if (target.seen == Seen::Transport) {
            return BusAddressResult::TransportError;
        }
        if (target.seen != Seen::Silent) {
            return BusAddressResult::TargetInUse;
        }
    }
    const modbus::TransactionOutcome outcome =
        modbus::writeSingleRegister(transport, r.from, r.addressRegister, r.to);
    if (outcome.status == modbus::TransactionStatus::Exception &&
        outcome.exceptionCode != kExceptionAcknowledge) {
        return BusAddressResult::Refused;
    }
    if (outcome.status == modbus::TransactionStatus::TransportError) {
        return BusAddressResult::TransportError;
    }
    // Any other outcome, a missing echo included, is settled by looking: a device may switch
    // before it answers, or answer from its new address.
    written = true;
    return check(transport, r, serial);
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
    if (text.find_first_not_of(text.empty() ? '\0' : text.front()) == std::string::npos) {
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

bool BusAddressRunner::runIfRequested(Transport& transport, bool writesAllowed) {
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
    if (request.action == BusAddressAction::Change && !writesAllowed) {
        result = BusAddressResult::ReadOnly;
    } else if (!request.line.has_value() || transport.configure(*request.line)) {
        switch (request.action) {
            case BusAddressAction::Identify:
                result = identify(transport, request, serial);
                break;
            case BusAddressAction::Change:
                result = change(transport, request, serial, written);
                break;
            case BusAddressAction::Verify:
                result = check(transport, request, serial);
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
