// SPDX-License-Identifier: MIT
//
// The part of the configuration document that both writers agree on.
//
// A Configuration is serialised twice: serializeConfigForStorage writes the blob that goes into
// NVS, serializeConfig writes the body of GET /api/v1/config. They differ only in credentials.
// The store keeps them, because the bridge has to reconnect after a reboot; the API replaces
// each with a `*_set` flag, because that endpoint is unauthenticated and a mask is not a
// redaction.
//
// Everything else is the same field written the same way, so it is written once, here. Two
// writers fail quietly: a setting added to the API writer only is shown, accepted, reported as
// saved, and lost on the next reboot.
//
// An internal header rather than part of configuration.h, which is included widely enough that
// pulling ArduinoJson into it would be a real cost.

#pragma once

#include <ArduinoJson.h>

#include "configuration.h"

namespace heliograph::config_sections {

/// Writes every section that is identical in both documents. Callers add `version` and their
/// own credential handling on top; the objects this creates (`wifi`, `mqtt`) are left open for
/// that.
void writeCommon(JsonDocument& doc, const Configuration& config);

}  // namespace heliograph::config_sections
