// SPDX-License-Identifier: MIT
//
// What a POST /api/v1/actions/capture query asks for, and whether it is allowed to ask it.
//
// Split out of the route handler because rest_api.cpp is almost entirely inside
// `#if defined(ESP32)` and compiles to a stub on the host, so the validation could not be
// tested there. The caller passes a parameter lookup, so the same rules run against a std::map on
// the host and against AsyncWebServerRequest on the device.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "app/bus_address_runner.h"
#include "app/driver_capture_runner.h"
#include "app/driver_query_runner.h"
#include "app/register_reader.h"
#include "diagnostics/bus_tap.h"
#include "diagnostics/frame_capture.h"
#include "rest_payloads.h"
#include "transport/serial_profile.h"

namespace heliograph::rest {

/// A checked request. Exactly one of the two halves is meaningful, per `driverMode`.
struct CaptureRequest {
    bool                driverMode = false;
    diag::CaptureConfig config;   ///< passive mode
    SerialProfile       profile;  ///< passive mode
    diag::TapConfig     tap;      ///< driver mode
};

/// Reads one query parameter. Returns nullptr when it is absent, which differs from
/// present-and-empty: `?parity=` is a value the operator typed and gets validated, while an
/// absent parity keeps the default.
using QueryParam = std::function<const char*(const char* name)>;

/// Validates, and fills `out` when it passes. Returns the error to send otherwise.
///
/// Knows nothing about whether the build can capture or whether the bus is free; those are facts
/// about the running bridge and stay with the handler.
std::optional<ApiError> parseCaptureRequest(const QueryParam& param, CaptureRequest& out);

/// The register reader's query: unit (1-247, default 1), space (holding|input, default
/// holding), address (required, 0-65535) and count (1-kMaxRegisterReadCount, default 1).
std::optional<ApiError> parseRegisterReadRequest(const QueryParam& param, RegisterReadRequest& out);

/// The driver query's two parameters, `device` and `query`, both required, checked against what
/// the configured devices offer: 404 for a device that is not configured, 404 for a query its
/// driver does not list. Nothing reaches the bus task unless both are known.
std::optional<ApiError> parseDriverQueryRequest(const QueryParam& param,
                                                const std::vector<DriverQueryCatalogEntry>& catalog,
                                                std::string& deviceId, std::string& query);

/// The address change: action (identify|change|verify) and profile, both required; from (1-247,
/// default 1); for change and verify also to (1-247, not `from`) and the serial identify
/// returned. A change through a register nobody confirmed on hardware needs
/// allow_unverified=true, or it is refused with 403.
std::optional<ApiError> parseBusAddressRequest(const QueryParam& param,
                                               const std::vector<BusAddressProfile>& profiles,
                                               BusAddressRequest& out);

/// Bounds for the passive mode, shared so a test asserts the numbers the endpoint enforces.
inline constexpr long kMaxPassiveCaptureFrames = 256;
inline constexpr long kMinBaudRate             = 300;
inline constexpr long kMaxBaudRate             = 921600;

}  // namespace heliograph::rest
