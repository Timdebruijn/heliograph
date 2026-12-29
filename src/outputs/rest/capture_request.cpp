// SPDX-License-Identifier: MIT

#include "capture_request.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>  // std::move in invalid(); reaching it transitively is luck, not a contract

namespace heliograph::rest {
namespace {

/// A numeric parameter, or its default when absent.
///
/// strtol with no errno check, deliberately: every unparseable form ("", "abc", "-5") yields a
/// value that the caller's range check rejects anyway, so a second error path would only add a
/// different message for the same outcome. "30abc" reads as 30, the one lenient case.
long number(const QueryParam& param, const char* name, long fallback) {
    const char* raw = param(name);
    return raw == nullptr ? fallback : std::strtol(raw, nullptr, 10);
}

ApiError invalid(std::string message) {
    return ApiError{400, "invalid_parameter", std::move(message)};
}

/// Decimal digits only, so "5oo" or "" is an error rather than 5 or 0: a read of the wrong
/// register that looks like an answer is worse than a refusal. Anything that is not digits comes
/// back as -1; a digit string too long for a long comes back as LONG_MAX. Both fail every
/// caller's range check.
long strictNumber(const char* raw) {
    // The first character is checked by hand because strtol skips leading whitespace (any of
    // it, tabs and newlines too) and accepts a sign.
    if (raw == nullptr || *raw < '0' || *raw > '9') {
        return -1;
    }
    char*      end   = nullptr;
    const long value = std::strtol(raw, &end, 10);
    return *end != '\0' ? -1 : value;
}

}  // namespace

std::optional<ApiError> parseRegisterReadRequest(const QueryParam& param,
                                                 RegisterReadRequest& out) {
    out = RegisterReadRequest{};

    const char* unit = param("unit");
    const long  id   = unit == nullptr ? 1 : strictNumber(unit);
    if (id < 1 || id > 247) {
        return invalid("unit must be between 1 and 247");
    }
    out.unitId = static_cast<uint8_t>(id);

    if (const char* space = param("space")) {
        if (std::strcmp(space, "input") == 0) {
            out.functionCode = modbus::kReadInputRegisters;
        } else if (std::strcmp(space, "holding") != 0) {
            return invalid("space must be holding or input");
        }
    }

    const long address = strictNumber(param("address"));
    if (address < 0 || address > 0xFFFF) {
        return invalid("address must be between 0 and 65535");
    }
    out.start = static_cast<uint16_t>(address);

    const char* countRaw = param("count");
    const long  count    = countRaw == nullptr ? 1 : strictNumber(countRaw);
    if (count < 1 || count > kMaxRegisterReadCount) {
        return invalid("count must be between 1 and " + std::to_string(kMaxRegisterReadCount));
    }
    if (address + count > 0x10000) {
        return invalid("address + count runs past register 65535");
    }
    out.count = static_cast<uint16_t>(count);
    return std::nullopt;
}

std::optional<ApiError> parseBusAddressRequest(const QueryParam& param,
                                               const std::vector<BusAddressProfile>& profiles,
                                               BusAddressRequest& out) {
    out = BusAddressRequest{};

    const char* action = param("action");
    if (action != nullptr && std::strcmp(action, "identify") == 0) {
        out.action = BusAddressAction::Identify;
    } else if (action != nullptr && std::strcmp(action, "change") == 0) {
        out.action = BusAddressAction::Change;
    } else if (action != nullptr && std::strcmp(action, "verify") == 0) {
        out.action = BusAddressAction::Verify;
    } else {
        return invalid("action must be identify, change or verify");
    }

    const char* id = param("profile");
    if (id == nullptr || *id == '\0') {
        return invalid("profile is required");
    }
    const BusAddressProfile* profile = nullptr;
    for (const BusAddressProfile& p : profiles) {
        if (p.id == id) {
            profile = &p;
            break;
        }
    }
    if (profile == nullptr) {
        return ApiError{404, "unsupported_profile",
                        "that register map does not say how to change the device's address"};
    }
    out.profile         = profile->id;
    out.addressRegister = profile->addressRegister;
    out.serialStart     = profile->serialStart;
    out.serialCount     = profile->serialCount;
    out.line            = profile->line;  // main drops it when the drivers already hold the line

    const char* fromRaw = param("from");
    const long  from    = fromRaw == nullptr ? 1 : strictNumber(fromRaw);
    if (from < kMinUnitId || from > kMaxUnitId) {
        return invalid("from must be between 1 and 247");
    }
    out.from = static_cast<uint8_t>(from);
    if (out.action == BusAddressAction::Identify) {
        return std::nullopt;
    }

    const long to = strictNumber(param("to"));
    if (to < kMinUnitId || to > kMaxUnitId) {
        return invalid("to must be between 1 and 247");
    }
    if (to == from) {
        return invalid("to must differ from from");
    }
    out.to = static_cast<uint8_t>(to);

    const char* serial = param("serial");
    if (serial == nullptr || *serial == '\0' ||
        std::strlen(serial) > static_cast<size_t>(kMaxSerialRegisters) * 2) {
        return invalid("serial is required: the one identify returned for this device");
    }
    out.serial = serial;

    if (out.action == BusAddressAction::Change && !profile->verified) {
        const char* accepted = param("allow_unverified");
        if (accepted == nullptr || std::strcmp(accepted, "true") != 0) {
            return ApiError{403, "unverified_register",
                            "this address register was never confirmed on hardware; "
                            "pass allow_unverified=true to use it anyway"};
        }
    }
    return std::nullopt;
}

std::optional<ApiError> parseDriverQueryRequest(const QueryParam& param,
                                                const std::vector<DriverQueryCatalogEntry>& catalog,
                                                std::string& deviceId, std::string& query) {
    const char* device = param("device");
    const char* name   = param("query");
    if (device == nullptr || *device == '\0' || name == nullptr || *name == '\0') {
        return invalid("device and query are both required");
    }
    for (const DriverQueryCatalogEntry& entry : catalog) {
        if (entry.deviceId != device) {
            continue;
        }
        for (const DiagnosticQuery& q : entry.queries) {
            if (q.name == name) {
                deviceId = entry.deviceId;
                query    = q.name;
                return std::nullopt;
            }
        }
        return ApiError{404, "unknown_query", "this device's driver does not list that query"};
    }
    return ApiError{404, "unknown_device", "no configured device has that id and offers queries"};
}

std::optional<ApiError> parseCaptureRequest(const QueryParam& param, CaptureRequest& out) {
    out = CaptureRequest{};

    // Absent means passive.
    const char* mode = param("mode");
    if (mode != nullptr) {
        if (std::strcmp(mode, "driver") == 0) {
            out.driverMode = true;
        } else if (std::strcmp(mode, "passive") != 0) {
            return invalid("mode must be passive or driver");
        }
    }

    if (out.driverMode) {
        // Refused, not ignored: the line is the driver's, and accepting a baud rate and then
        // recording at a different one would put a number in the report the capture never ran at.
        for (const char* name : {"baud", "parity", "data_bits", "stop_bits"}) {
            if (param(name) != nullptr) {
                return invalid(std::string("mode=driver records the line the driver is already "
                                           "using; remove '") +
                               name + "'");
            }
        }
        const long seconds = number(param, "seconds", 30);
        if (seconds < 1 || seconds > static_cast<long>(kMaxDriverCaptureSeconds)) {
            return invalid("seconds must be between 1 and " +
                           std::to_string(kMaxDriverCaptureSeconds));
        }
        out.tap.durationMs = static_cast<uint32_t>(seconds) * 1000u;

        const long frames = number(param, "frames", 64);
        // Lower than the passive ceiling and refused rather than clamped: each record also
        // carries a direction and a cut reason, and a larger report would not fit the response
        // bound (see kMaxDriverCaptureFrames).
        if (frames < 1 || frames > kMaxDriverCaptureFrames) {
            return invalid("frames must be between 1 and " +
                           std::to_string(kMaxDriverCaptureFrames) + " in mode=driver");
        }
        out.tap.maxFrames = static_cast<size_t>(frames);
        return std::nullopt;
    }

    const long seconds = number(param, "seconds", 30);
    if (seconds < 1 || seconds > static_cast<long>(kMaxCaptureSeconds)) {
        // A passive capture holds the bus for its whole window, so this is also the longest one
        // authenticated request can stop the inverter being polled.
        return invalid("seconds must be between 1 and " + std::to_string(kMaxCaptureSeconds));
    }
    out.config.durationMs = static_cast<uint32_t>(seconds) * 1000u;

    const long frames = number(param, "frames", 64);
    if (frames < 1 || frames > kMaxPassiveCaptureFrames) {
        return invalid("frames must be between 1 and " + std::to_string(kMaxPassiveCaptureFrames));
    }
    out.config.maxFrames = static_cast<size_t>(frames);

    // The line to listen at. There is no driver to ask, so the operator supplies it; a wrong
    // guess shows up in the report as bytes with no valid checksums rather than as silence.
    const long baud = number(param, "baud", 9600);
    if (baud < kMinBaudRate || baud > kMaxBaudRate) {
        return invalid("baud must be between " + std::to_string(kMinBaudRate) + " and " +
                       std::to_string(kMaxBaudRate));
    }
    out.profile.baudRate = static_cast<uint32_t>(baud);

    if (const char* parity = param("parity")) {
        SerialParity parsed{};
        if (!parseParity(parity, parsed)) {
            return invalid("parity must be none, even or odd");
        }
        out.profile.parity = parsed;
    }

    const long dataBits = number(param, "data_bits", 8);
    const long stopBits = number(param, "stop_bits", 1);
    if (dataBits < 5 || dataBits > 8 || stopBits < 1 || stopBits > 2) {
        return invalid("data_bits must be 5-8 and stop_bits 1 or 2");
    }
    out.profile.dataBits = static_cast<uint8_t>(dataBits);
    out.profile.stopBits = static_cast<uint8_t>(stopBits);
    return std::nullopt;
}

}  // namespace heliograph::rest
