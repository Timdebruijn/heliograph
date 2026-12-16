// SPDX-License-Identifier: MIT
//
// Shared JSON helpers for the output adapters: serialisation, and the one command request
// format REST and MQTT both parse.
//
// This lives here and not in device/command.*: device/ is the host-testable core that
// check_layering.sh holds to no Arduino-family includes, and ArduinoJson.h trips that pattern.
// device/command.h keeps only the command type and the name tables.

#pragma once

#include <ArduinoJson.h>

#include <cmath>
#include <optional>
#include <string>

#include "json_limits.h"

#include "commands/command_dispatcher.h"
#include "device/bridge_info.h"
#include "device/capability.h"
#include "device/command.h"
#include "device/device_state.h"
#include "diagnostics/coredump.h"
#include "diagnostics/diagnostics.h"
#include "diagnostics/log_timestamp.h"

namespace heliograph::json_util {

/// Re-exported so the payload builders keep saying `finish(...)`. The definition lives in
/// json_limits.h because config/ needs the same rule for the NVS blob.
using json_limits::finish;

/// Omit rather than emit "": absent means "this protocol does not report it".
inline void addOptional(JsonObject obj, const char* key, const std::string& value) {
    if (!value.empty()) {
        obj[key] = value;
    }
}

/// Wall-clock feedback, shared by the status and diagnostics payloads. Rule:
/// before the first NTP sync there is no time, so `time` and `ntp_last_sync` are null --
/// never a formatted 1970 date presented as if it were real.
inline void addClockFields(JsonObject obj, const BridgeInfo& bridge) {
    obj["time_synced"] = bridge.timeSynced;
    if (!bridge.timeSynced) {
        obj["time"]          = nullptr;
        obj["ntp_last_sync"] = nullptr;
        return;
    }
    char buf[24];
    if (log::formatIsoLocalTime(buf, sizeof(buf), static_cast<time_t>(bridge.currentEpoch)) > 0) {
        obj["time"] = buf;  // ArduinoJson copies the string
    } else {
        obj["time"] = nullptr;
    }
    if (bridge.lastNtpSyncEpoch > 0 &&
        log::formatIsoLocalTime(buf, sizeof(buf), static_cast<time_t>(bridge.lastNtpSyncEpoch)) > 0) {
        obj["ntp_last_sync"] = buf;
    } else {
        obj["ntp_last_sync"] = nullptr;
    }
    // The server the clock actually came from, and whether DHCP (option 42) supplied it
    // or the configured fallback answered. Unknown stays null -- never a guessed name.
    if (!bridge.ntpServer.empty()) {
        obj["ntp_server"]        = bridge.ntpServer;
        obj["ntp_server_source"] = bridge.ntpFromDhcp ? "dhcp" : "configured";
    } else {
        obj["ntp_server"]        = nullptr;
        obj["ntp_server_source"] = nullptr;
    }
}

/// One measurement entry: `{"value": …, "unit": …, "valid": …, "stale": …[, "derived": true]
/// [, "last_value": …]}`.
///
/// null, never 0, for anything not currently usable. Home Assistant maps null to "unknown" and
/// keeps it out of the statistics; a zero is recorded as a genuine reading, so a dead inverter
/// would drag an energy average down all night.
///
/// `lastKnown` (REST only) adds `last_value` while the reading is stale: what the channel held
/// when the device went quiet. `value` stays null, so nothing that reads `value` can mistake it for
/// a current reading; the field is for a human looking at a cumulative counter (energy today,
/// lifetime, operating hours). Not in MQTT: a retained state topic is read by Home Assistant,
/// which wants unknown here, and the payload is capped.
inline void writeMeasurement(JsonObject entry, const Measurement& m, bool lastKnown = false) {
    if (m.valid && !m.stale) {
        entry["value"] = m.value;
    } else {
        entry["value"] = nullptr;
        if (lastKnown && m.valid) {
            entry["last_value"] = m.value;
        }
    }
    entry["unit"]  = unitSymbol(m.unit);
    entry["valid"] = m.valid;
    entry["stale"] = m.stale;
    if (m.derived) {
        entry["derived"] = true;
    }
}

/// The `status_code` / `status_text` / `error_code` / `error_raw` set, under the same absent-as-null rule.
///
/// A protocol with no error-code field must not report 0: that reads as "no fault". A driver
/// with no status text must not report "": the UI renders that as a blank tile rather than as
/// "this protocol does not say".
inline void writeDeviceStatus(JsonObject obj, const DeviceState& state) {
    const bool usable = state.dataValid && !state.dataStale;
    if (state.statusCodeSupported && usable) {
        obj["status_code"] = state.statusCode;
        if (state.statusText.empty()) {
            obj["status_text"] = nullptr;
        } else {
            obj["status_text"] = state.statusText;
        }
    } else {
        obj["status_code"] = nullptr;
        obj["status_text"] = nullptr;
    }
    if (state.errorCodeSupported && usable) {
        obj["error_code"] = state.errorCode;
    } else {
        obj["error_code"] = nullptr;
    }
    // Undecoded vendor words, as the driver formatted them. Additive: a key no consumer of the
    // older payload reads.
    if (state.errorRawSupported && usable && !state.errorRaw.empty()) {
        obj["error_raw"] = state.errorRaw;
    } else {
        obj["error_raw"] = nullptr;
    }
}

/// Everything both diagnostics payloads (REST and MQTT) report, so a field cannot be added to
/// one and missed in the other.
///
/// The two callers differ in two fields, which is why they are parameters:
///   - `boardName` empty omits `board`. MQTT already carries the board as the Home Assistant
///     device model, so repeating it on the diagnostics topic says nothing new.
///   - `mqttConnected` unset omits `mqtt_connected`. On a payload that arrived over MQTT the
///     field can only ever say true; it is a fact worth reporting over REST and a tautology
///     over MQTT.
inline void writeDiagnostics(JsonObject doc, const DiagnosticsSnapshot& d,
                             const BridgeInfo& bridge, const std::string& boardName,
                             std::optional<bool> mqttConnected) {
    doc["uptime_seconds"]   = bridge.uptimeSeconds;
    doc["firmware_version"] = bridge.firmwareVersion;
    addOptional(doc, "board", boardName);
    doc["free_heap_bytes"]         = bridge.freeHeapBytes;
    doc["minimum_free_heap_bytes"] = bridge.minFreeHeapBytes;
    doc["max_alloc_heap_bytes"]    = bridge.maxAllocHeapBytes;

    // Absent, not zero, when the board has none -- and 0 is a legitimate reading for
    // psram_free_bytes on a board that HAS PSRAM and has exhausted it, so the two must not
    // collapse onto the same value. Reported at all because the three heap figures above are
    // MALLOC_CAP_INTERNAL and say nothing about it.
    if (bridge.psramSizeBytes > 0) {
        doc["psram_size_bytes"] = bridge.psramSizeBytes;
        doc["psram_free_bytes"] = bridge.psramFreeBytes;
    } else {
        doc["psram_size_bytes"] = nullptr;
        doc["psram_free_bytes"] = nullptr;
    }
    doc["reset_reason"]    = bridge.resetReason;
    addOptional(doc, "wifi_power_save", bridge.wifiPowerSave);
    doc["ota_image_state"] = bridge.otaImageState;

    // Absent, not zero, when no dump is stored: task "" at PC 0 is not a fact about anything,
    // and `coredump_present` false already carries the whole message.
    doc["coredump_present"] = bridge.coredumpPresent;
    if (bridge.coredumpPresent && !bridge.coredumpTask.empty()) {
        doc["coredump_task"] = bridge.coredumpTask;  // std::string: copied into the document
    } else {
        doc["coredump_task"] = nullptr;
    }
    if (bridge.coredumpPresent) {
        doc["coredump_pc"] = bridge.coredumpPc;
    } else {
        doc["coredump_pc"] = nullptr;
    }
    // Why it faulted, and what it was reaching for. Shared with MQTT so a Home Assistant
    // notification can say "crashed on a null dereference". The backtrace is deliberately not
    // here: sixteen unchanging addresses republished every interval. It is on the REST payload.
    //
    // Null, not 0, when the dump carries no extra info: 0 is a real cause (IllegalInstruction)
    // and a real address. Whether a cause was recorded and whether that cause has a faulting
    // address are separate questions, hence two flags.
    if (bridge.coredumpPresent && bridge.coredumpCauseKnown) {
        doc["coredump_cause"] = bridge.coredumpCause;
        // The number stays alongside the name: a cause this table does not know is still worth
        // reporting, and a reader with the Xtensa manual can look it up.
        const char* name = diag::exceptionCauseName(bridge.coredumpCause);
        if (name != nullptr) {
            doc["coredump_cause_name"] = name;
        } else {
            doc["coredump_cause_name"] = nullptr;
        }
    } else {
        doc["coredump_cause"]      = nullptr;
        doc["coredump_cause_name"] = nullptr;
    }
    if (bridge.coredumpPresent && bridge.coredumpFaultAddressKnown) {
        doc["coredump_fault_address"] = bridge.coredumpFaultAddress;
    } else {
        doc["coredump_fault_address"] = nullptr;
    }
    doc["wifi_connected"] = bridge.wifiConnected;
    // Only meaningful while associated; 0 dBm would look like an excellent signal.
    if (bridge.wifiConnected) {
        doc["wifi_rssi_dbm"] = bridge.wifiRssiDbm;
    } else {
        doc["wifi_rssi_dbm"] = nullptr;
    }
    if (mqttConnected.has_value()) {
        doc["mqtt_connected"] = *mqttConnected;
    }
    addClockFields(doc, bridge);

    doc["poll_success_total"]              = d.pollSuccessTotal;
    // Absent, not zero, until a poll has succeeded. The mock driver polls in 0 ms, so a zero
    // duration is a real measurement -- the count is the presence signal, not the values.
    // Successful polls only; DiagnosticsSnapshot's field comment carries the reason.
    if (d.pollDurationCount > 0) {
        doc["poll_duration_count"]   = d.pollDurationCount;
        doc["poll_duration_last_ms"] = d.pollDurationLastMs;
        doc["poll_duration_min_ms"]  = d.pollDurationMinMs;
        doc["poll_duration_max_ms"]  = d.pollDurationMaxMs;
        doc["poll_duration_ewma_ms"] = d.pollDurationEwmaMs;
    }
    doc["poll_failure_total"]              = d.pollFailureTotal;
    doc["consecutive_poll_failures"]       = d.consecutivePollFailures;
    doc["checksum_error_total"]            = d.checksumErrorTotal;
    doc["rs485_timeout_total"]             = d.rs485TimeoutTotal;
    doc["invalid_frame_total"]             = d.invalidFrameTotal;
    doc["wifi_reconnect_total"]            = d.wifiReconnectTotal;
    doc["mqtt_reconnect_total"]            = d.mqttReconnectTotal;
    doc["modbus_client_connections_total"] = d.modbusClientConnections;
    doc["rest_requests_total"]             = d.restRequestTotal;
    doc["mqtt_publish_failure_total"]      = d.mqttPublishFailureTotal;
    // Null before the first successful poll, not 0.
    if (d.lastSuccessfulPollMs != 0) {
        doc["last_successful_poll_ms"] = d.lastSuccessfulPollMs;
    } else {
        doc["last_successful_poll_ms"] = nullptr;
    }
    // Null until the first sample, not 0: a monitoring rule on "stack headroom == 0" must not
    // fire during the first seconds after boot.
    if (d.rs485StackFreeBytes > 0) {
        doc["rs485_stack_free_bytes"] = d.rs485StackFreeBytes;
    } else {
        doc["rs485_stack_free_bytes"] = nullptr;
    }
    if (d.loopStackFreeBytes > 0) {
        doc["loop_stack_free_bytes"] = d.loopStackFreeBytes;
    } else {
        doc["loop_stack_free_bytes"] = nullptr;
    }
    // Set from fixed result names, never from payload bytes or config.
    doc["last_error"] = d.lastError;
}

/// The capabilities document, byte-for-byte the same over MQTT and REST.
///
/// `maxBytes` has no default on purpose: the two outputs cap their payloads differently
/// (mqtt::kMaxPayloadBytes vs rest::kMaxResponseBytes), so each caller states its own ceiling.
inline bool buildCapabilitiesPayload(const InverterCapabilities& capabilities, std::string& out,
                                     size_t maxBytes) {
    JsonDocument doc;
    doc["read_only"]   = capabilities.isReadOnly();
    doc["phase_count"] = capabilities.phaseCount;
    doc["mppt_count"]  = capabilities.mpptCount;
    doc["has_battery"] = capabilities.hasBattery;

    JsonArray read = doc["read"].to<JsonArray>();
    for (size_t i = 0; i < kCapabilityCount; ++i) {
        if (capabilities.read.test(i)) {
            read.add(capabilityName(static_cast<InverterCapability>(i)));
        }
    }
    JsonArray write = doc["write"].to<JsonArray>();
    for (size_t i = 0; i < kCapabilityCount; ++i) {
        if (capabilities.write.test(i)) {
            write.add(capabilityName(static_cast<InverterCapability>(i)));
        }
    }
    // Numeric bounds, so a client can render a writable driver's min/max/step for bring-up
    // rather than only discover that the command exists.
    JsonObject numeric = doc["numeric"].to<JsonObject>();
    for (size_t i = 0; i < kCommandTypeCount; ++i) {
        const NumericCapability& cap = capabilities.numeric[i];
        if (!cap.supported) {
            continue;
        }
        JsonObject entry = numeric[commandTypeName(static_cast<InverterCommandType>(i))]
                               .to<JsonObject>();
        entry["writable"] = cap.writable;
        entry["minimum"]  = cap.minimum;
        entry["maximum"]  = cap.maximum;
        entry["step"]     = cap.step;
        entry["unit"]     = unitSymbol(cap.unit);
    }
    return finish(doc, out, maxBytes);
}

/// What was wrong with a wire-format command request (a REST body or an MQTT payload).
struct CommandRequestError {
    std::string field;
    std::string message;
};

/// Parses `{"type": "<name>", "value": <number>}` (or `"enum_value": <int>` for a mode command,
/// or neither for start/stop) into an InverterCommand. An optional `"request_id"` is carried
/// through unchanged, for a caller that wants to pick its own.
///
/// Shared by REST and MQTT, which take the same wire shape.
///
/// Does not set `source` or `createdAtMs` -- this function knows neither which transport is
/// calling nor the time. Both are the caller's to fill in on the returned command.
inline bool parseCommandRequest(const std::string& json, InverterCommand& out,
                                CommandRequestError& error) {
    JsonDocument doc;
    if (deserializeJson(doc, json) != DeserializationError::Ok) {
        error = {"body", "not valid JSON"};
        return false;
    }
    if (!doc["type"].is<const char*>()) {
        error = {"type", "required and must be a string"};
        return false;
    }
    InverterCommandType type{};
    if (!commandTypeFromName(doc["type"].as<const char*>(), type)) {
        error = {"type", "not a known command type"};
        return false;
    }

    InverterCommand parsed;
    parsed.type = type;
    // Which field a command needs comes from the type, the same rule the dispatcher's range
    // check uses (commandTakesNumericValue).
    if (commandTakesNumericValue(type)) {
        if (!doc["value"].is<double>()) {
            error = {"value", "required and must be a number for this command type"};
            return false;
        }
        const double value = doc["value"].as<double>();
        if (!std::isfinite(value)) {
            error = {"value", "must be finite"};
            return false;
        }
        parsed.numericValue = value;
    } else if (commandTakesEnumValue(type)) {
        if (!doc["enum_value"].is<int>()) {
            error = {"enum_value", "required and must be an integer for this command type"};
            return false;
        }
        parsed.enumValue = doc["enum_value"].as<int>();
    }
    if (doc["request_id"].is<const char*>()) {
        const std::string requestId = doc["request_id"].as<const char*>();
        if (requestId.size() > kMaxRequestIdLength) {
            error = {"request_id", "too long"};
            return false;
        }
        // Reserved for auto-generated ids (kAutoRequestIdPrefix): the two id spaces must not
        // collide.
        if (requestId.rfind(kAutoRequestIdPrefix, 0) == 0) {
            error = {"request_id", "the 'auto-' prefix is reserved"};
            return false;
        }
        parsed.requestId = requestId;
    }

    out = parsed;
    return true;
}

/// `{"status":"accepted","request_id":"..."}` -- the REST 202 body and the MQTT command-result
/// ack share this shape.
inline bool buildCommandAcceptedPayload(const std::string& requestId, std::string& out) {
    JsonDocument doc;
    doc["status"]     = "accepted";
    doc["request_id"] = requestId;
    return finish(doc, out, 128);
}

/// `{"status":"rejected","reason":"..."}` -- refused before it reached the queue (a command was
/// already pending, or no write path is wired for this build).
inline bool buildCommandRejectedPayload(const std::string& reason, std::string& out) {
    JsonDocument doc;
    doc["status"] = "rejected";
    doc["reason"] = reason;
    return finish(doc, out, 256);
}

/// `{"result":"...","reason":"..."}` -- CommandDispatcher::dispatch()'s outcome, once rs485Task
/// has run it.
inline bool buildCommandOutcomePayload(const DispatchOutcome& outcome, std::string& out) {
    JsonDocument doc;
    doc["result"] = commandResultName(outcome.result);
    doc["reason"] = outcome.reason;
    return finish(doc, out, 384);
}

/// Same shape plus `"request_id"`, for MQTT's async result republish: a subscriber has no URL
/// to carry the id. The REST outcome route has the id in its path and uses the form above.
inline bool buildCommandOutcomePayload(const std::string& requestId,
                                       const DispatchOutcome& outcome, std::string& out) {
    JsonDocument doc;
    doc["request_id"] = requestId;
    doc["result"]      = commandResultName(outcome.result);
    doc["reason"]      = outcome.reason;
    return finish(doc, out, 384);
}

}  // namespace heliograph::json_util
