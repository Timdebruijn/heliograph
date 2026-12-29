// SPDX-License-Identifier: MIT
//
// ESPAsyncWebServer wiring. API read from the library sources (ESPAsyncWebServer.h, v3.12.1).

#include "rest_api.h"

#include "capture_request.h"

#if defined(ESP32)

#include <algorithm>
#include <ESPAsyncWebServer.h>
#include <WiFi.h>  // softAPIP() for the captive-portal redirect target

#include <cstdlib>
#include <cstring>
#include <esp_heap_caps.h>

#include "diagnostics/log_buffer.h"
#include "diagnostics/logger.h"
#include "outputs/json_util.h"
#include "outputs/prometheus/prometheus_metrics.h"
#include "outputs/rest/auth_throttle.h"
#include "outputs/rest/cross_site.h"
#include "outputs/rest/rest_payloads.h"
#include "config/configuration_store.h"
#include "ota/ota_manager.h"
// Generated at build time by tools/build_web.py from web/assets/*.h; gitignored. Only the gzipped
// pages are compiled in, so flash holds one copy of each page.
#include "web/assets/generated/index_html_gz.h"
#include "web/assets/generated/setup_html_gz.h"

namespace heliograph::rest {
namespace {

AsyncWebServer*   g_server = nullptr;
AsyncEventSource* g_events = nullptr;
ota::OtaManager   g_ota;
AuthThrottle      g_authThrottle;  // AsyncTCP task only, like every handler; see auth_throttle.h

constexpr const char* kJson = "application/json";

/// The 400 a rejected configuration gets, whoever rejected it. A ConfigError's field name is
/// optional, so the message is either "field: reason" or the bare reason; PATCH and restore
/// share this wording.
ApiError invalidConfig(const ConfigError& error) {
    return {400, "invalid_config",
            error.field.empty() ? error.message : error.field + ": " + error.message};
}

void sendError(AsyncWebServerRequest* request, const ApiError& error) {
    std::string body;
    if (!buildErrorPayload(error, "", body)) {
        // docs/rest-api.md promises a message on every error. No interpolated value: this runs
        // when the builder that would have escaped one has just refused.
        request->send(error.httpStatus, kJson,
                      "{\"error\":{\"code\":\"internal\","
                      "\"message\":\"the error response could not be built\"}}");
        return;
    }
    // Never a 200 with an error inside: a client must be able to trust the status code.
    request->send(error.httpStatus, kJson, body.c_str());
}

/// Sends what a bounded payload builder produced, or the 500 it owes when the builder refused:
/// the builder leaves `body` empty then, and an empty 200 would reach the client as an
/// unexplained JSON parse error.
void sendBuilt(AsyncWebServerRequest* request, bool built, const std::string& body,
               const char* tooLargeMessage) {
    if (!built) {
        sendError(request, {500, "payload_too_large", tooLargeMessage});
        return;
    }
    request->send(200, kJson, body.c_str());
}

/// The parser's view of the query string: the value of `name`, or nullptr when it is absent.
rest::QueryParam queryParamOf(AsyncWebServerRequest* request) {
    return [request](const char* name) -> const char* {
        return request->hasParam(name) ? request->getParam(name)->value().c_str() : nullptr;
    };
}

/// send() for the responses that carry a device's measurement list (up to
/// kMaxMeasurementResponseBytes). AsyncBasicResponse copies the body into a String of its own, so
/// for the life of the response the bytes exist twice, and the copy must be ONE contiguous block.
/// On a fragmented heap that allocation can fail, and the library then sends an empty 200 with no
/// error anywhere. Checked first, against the largest block malloc could hand out (PSRAM counts,
/// on the boards that have it): a 503 a client can retry beats an empty body it cannot tell from
/// "no data".
void sendMeasurementBody(AsyncWebServerRequest* request, const std::string& body) {
    constexpr size_t kMargin = 1024;  // the response object and its headers
    if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < body.size() + kMargin) {
        sendError(request, {503, "low_memory",
                            "not enough contiguous memory to send this response; try again"});
        return;
    }
    request->send(200, kJson, body.c_str());
}

StateHandle firstDevice(const RestContext& context) {
    const auto ids = context.devices->devices();
    if (ids.empty()) {
        return nullptr;
    }
    return context.devices->state(ids.front());
}

const DriverDescriptor* activeDescriptor(const RestContext& context, const DeviceState& state) {
    return context.registry->find(state.identity.driverId);
}

}  // namespace

RestApi::RestApi(RestContext context) : context_(std::move(context)) {}

/// Accumulates a chunked request body. Returns true when the body is complete and `out` holds
/// it; false means "keep waiting" or "already answered with an error".
///
/// Auth is NOT checked here. The body handler runs before the request handler, which would then
/// overwrite a 401 sent from here with its own error. Authorisation belongs in the request
/// handler, where the response is formed.
bool RestApi::collectBody(AsyncWebServerRequest* request, const uint8_t* data, size_t len,
                          size_t index, size_t total, std::string*& out, size_t maxBytes) {
    out = nullptr;
    if (total > maxBytes) {
        sendError(request, {413, "body_too_large",
                            "request body exceeds " + std::to_string(maxBytes) + " bytes"});
        bodyRejected_ = request;  // or the request handler replaces this with "empty body"
        return false;
    }
    if (index == 0) {
        if (bodyOwner_ != nullptr && bodyOwner_ != request) {
            sendError(request, {409, "busy", "another request is already being processed"});
            bodyRejected_ = request;
            return false;
        }
        // A fresh body from a different request: whatever the previous rejection referred to
        // is over, and keeping a stale pointer risks a recycled address matching it.
        bodyRejected_ = nullptr;
        bodyOwner_    = request;
        bodyBuffer_.clear();
        bodyBuffer_.reserve(total);

        // A client that vanishes mid-body (WiFi drop on the setup AP is the realistic case)
        // never reaches the request handler, so nothing else would release the buffer and every
        // later body-carrying request would answer 409 "busy". After a normal completion the
        // handler has already released and the owner check makes this a no-op.
        request->onDisconnect([this, request] {
            if (bodyOwner_ == request) {
                releaseBody();
            }
        });
    }
    if (bodyOwner_ != request) {
        return false;
    }
    bodyBuffer_.append(reinterpret_cast<const char*>(data), len);
    if (bodyBuffer_.size() < total) {
        return false;  // more chunks coming
    }
    out = &bodyBuffer_;
    return true;
}

bool RestApi::bodyAlreadyAnswered(AsyncWebServerRequest* request) {
    if (bodyRejected_ != request) {
        return false;
    }
    bodyRejected_ = nullptr;  // consumed: this request has now been dealt with
    return true;
}

bool RestApi::bodyMissing(AsyncWebServerRequest* request, const char* expected) {
    if (bodyAlreadyAnswered(request)) {
        return true;
    }
    if (bodyOwner_ != request) {
        sendError(request, {400, "empty_body", expected});
        return true;
    }
    return false;
}

void RestApi::releaseBody() {
    bodyOwner_    = nullptr;
    bodyRejected_ = nullptr;
    bodyBuffer_.clear();
    bodyBuffer_.shrink_to_fit();
}

bool RestApi::applyBodyTo(AsyncWebServerRequest* request, Configuration& updated,
                          const DriverLookupFn& lookupDriver) {
    ConfigError error;
    const bool  parsed = applyConfigPatch(bodyBuffer_, updated, error, lookupDriver);
    // Before the branch: the buffer must go back whether the patch was accepted or refused.
    releaseBody();
    if (!parsed) {
        sendError(request, invalidConfig(error));
        return false;
    }
    return true;
}

bool RestApi::saveAndApply(AsyncWebServerRequest* request, const Configuration& updated,
                           bool* undoStored) {
    const bool saved = undoStored != nullptr && context_.saveKeepingUndo != nullptr
                           ? context_.saveKeepingUndo(updated, *undoStored)
                           : context_.saveConfig(updated);
    if (!saved) {
        sendError(request, saveFailure(updated));
        return false;
    }
    context_.applyConfig(updated);  // lock-guarded publish; see RestContext
    return true;
}

RestApi::~RestApi() { stop(); }

void RestApi::notifyState(uint64_t nowMs, uint32_t pollTotal) {
    if (g_events == nullptr || !started_) {
        return;
    }
    // Bounded: at most one event per second regardless of how fast polls land, and the
    // library caps client count. A page left open must not become a load source.
    if (nowMs - lastSseMs_ < kSseMinIntervalMs) {
        return;
    }
    lastSseMs_ = nowMs;
    char data[24];
    snprintf(data, sizeof(data), "{\"polls\":%lu}", static_cast<unsigned long>(pollTotal));
    g_events->send(data, "state", static_cast<uint32_t>(nowMs));
}

// A state-changing request a browser sent from ANOTHER site's page (CSRF); see
// cross_site.h for why Basic auth alone does not stop it and what the rule is. Answers 403
// and returns true when refused. GET and HEAD are never refused: they change nothing, and a
// link from elsewhere to a page or a backup download must keep working.
//
// Called from authorised(), so every admin route has it, and separately on the two routes
// that skip authorised() while the setup portal is unsealed (provision, restore). A NEW
// route that changes anything must go through one of the two; no host test can see it.
//
// The log line is throttled to one per kCrossSiteLogIntervalMs, with a count: a refused
// request needs no credential, so otherwise any page could flood the log ring, push out boot
// and fault history, and stall this task on the serial console.
bool RestApi::crossSiteRefused(AsyncWebServerRequest* request) {
    const WebRequestMethod method = request->method();
    if (method == HTTP_GET || method == HTTP_HEAD) {
        return false;
    }
    const auto header = [request](const char* name) -> std::string {
        const AsyncWebHeader* h = request->getHeader(name);
        return h != nullptr ? std::string(h->value().c_str()) : std::string();
    };
    if (!isCrossSiteRequest(header("Sec-Fetch-Site"), header("Origin"), header("Host"))) {
        return false;
    }
    ++crossSiteRefusals_;
    const uint64_t now = context_.clock();
    if (!crossSiteLogged_ || now - lastCrossSiteLogMs_ >= kCrossSiteLogIntervalMs) {
        log::warn("REST: refused %u cross-site write(s), latest %s %.48s from Origin '%.64s'",
                  static_cast<unsigned>(crossSiteRefusals_), request->methodToString(),
                  request->url().c_str(), header("Origin").c_str());
        crossSiteRefusals_  = 0;
        crossSiteLogged_    = true;
        lastCrossSiteLogMs_ = now;
    }
    sendError(request, {403, "cross_site",
                        "refused: this request came from another site's page. Use the "
                        "bridge's own page; if that is where it came from, a browser "
                        "setting or extension is hiding the page's origin (Origin: null)"});
    return true;
}

// Authentication for every admin endpoint. Without a configured password these are refused
// rather than left open: an unprovisioned device must not be controllable by whoever finds
// it first.
bool RestApi::authorised(AsyncWebServerRequest* request) {
    if (crossSiteRefused(request)) {
        return false;
    }
    const auto& sec = context_.config->security;
    if (sec.adminPassword.empty()) {
        sendError(request, {401, "not_configured",
                            "no admin password is set; configure one before making changes"});
        return false;
    }
    // Guessing is throttled; see auth_throttle.h. A locked-out client's password is not even
    // looked at, and only a credential that was SENT and wrong counts (a request without one
    // is how a browser asks for the prompt).
    AsyncClient*      tcp    = request->client();
    const std::string client = tcp != nullptr ? tcp->remoteIP().toString().c_str() : "";
    const uint64_t    now    = context_.clock();
    switch (g_authThrottle.check(client, now, request->hasHeader("Authorization"), [&] {
        return request->authenticate(sec.adminUsername.c_str(), sec.adminPassword.c_str());
    })) {
        case AuthVerdict::Ok:
            return true;
        case AuthVerdict::Locked: {
            // A 429 and no WWW-Authenticate: re-prompting for a password that will be
            // refused anyway only invites another guess.
            const uint64_t seconds = (g_authThrottle.retryAfterMs(client, now) + 999) / 1000;
            sendError(request, {429, "auth_locked",
                                "too many wrong admin passwords; try again in " +
                                    std::to_string(seconds) + " s"});
            return false;
        }
        case AuthVerdict::Wrong: {
            // Bounded by the throttle itself: five per address, twenty a minute overall.
            const uint64_t lockMs = g_authThrottle.retryAfterMs(client, now);
            if (lockMs > 0) {
                log::warn("REST: wrong admin credentials from %s; refused for the next %u s",
                          client.c_str(), static_cast<unsigned>((lockMs + 999) / 1000));
            } else {
                log::warn("REST: wrong admin credentials from %s", client.c_str());
            }
            break;
        }
        case AuthVerdict::NoCredential:
            break;
    }
    request->requestAuthentication();
    return false;
}

bool RestApi::rateLimited(AsyncWebServerRequest* request) {
    const uint64_t now = context_.clock();
    if (now - lastActionMs_ < kActionRateLimitMs) {
        sendError(request, {429, "rate_limited", "too many actions; try again shortly"});
        return true;
    }
    lastActionMs_ = now;
    return false;
}

bool RestApi::begin() {
    if (started_) {
        return true;
    }
    g_server = new AsyncWebServer(80);
    g_events = new AsyncEventSource("/api/v1/events");
    // Every SSE client holds a TCP socket and a send queue for as long as the tab lives, so the
    // bound is enforced here. Refused clients fall back to polling /status (see notifyState).
    g_events->authorizeConnect(
        [](AsyncWebServerRequest*) { return g_events->count() < kMaxSseClients; });

    // The order is part of the routing: the library hands a request to the FIRST registered
    // handler that matches it.
    registerPortalRoutes();
    registerReadRoutes();
    registerConfigRoutes();
    registerControlRoutes();
    registerBusToolRoutes();
    registerMaintenanceRoutes();

#if ENABLE_PROMETHEUS
    g_server->on("/metrics", HTTP_GET, [this](AsyncWebServerRequest* request) {
        // Every polled device, each with its own `device` label. The handles are held for the
        // whole render: DeviceMetrics keeps a raw pointer into each snapshot.
        const auto                                ids = context_.devices->devices();
        std::vector<StateHandle>                  held;
        std::vector<prometheus::DeviceMetrics>    devices;
        held.reserve(ids.size());
        devices.reserve(ids.size());
        for (const auto& id : ids) {
            if (StateHandle h = context_.devices->state(id)) {
                held.push_back(std::move(h));
                devices.push_back({id, held.back().get()});
            }
        }
        if (devices.empty()) {
            request->send(503, "text/plain", "# no device configured\n");
            return;
        }
        const auto body = prometheus::buildMetrics(devices, context_.bridgeInfo(),
                                                   context_.diagnostics->snapshot());
        request->send(200, "text/plain; version=0.0.4", body.c_str());
    });
#endif

    g_server->onNotFound([this](AsyncWebServerRequest* request) {
        // Captive portal: while the setup AP is up, the DNS server resolves every name to
        // us, so the phone's connectivity probes (Android /generate_204, Apple
        // /hotspot-detect.html, Windows /connecttest.txt) arrive here as unknown paths.
        // Redirecting them to the setup page is what makes the OS pop it up by itself.
        // API paths keep their 404 -- a typo'd endpoint must not return HTML.
        const bool portal = context_.portalActive && context_.portalActive();
        if (portal && !request->url().startsWith("/api/")) {
            request->redirect("http://" + WiFi.softAPIP().toString() + "/");
            return;
        }
        sendError(request, {404, "not_found", "no such endpoint"});
    });

    g_server->addHandler(g_events);
    g_server->begin();
    started_ = true;
    return true;
}

void RestApi::registerPortalRoutes() {
    g_server->on("/", HTTP_GET, [this](AsyncWebServerRequest* request) {
        // While the portal is up there is no network, no device and no data: serve the setup
        // page instead of a dashboard full of dashes.
        const bool portal = context_.portalActive && context_.portalActive();
        // Stream straight from flash. The plain beginResponse(code, type, const char*) form
        // copies the whole page into a heap String on every load, competing with the
        // MQTT/JSON/RS485 buffers; the chunked filler serves it in place.
        //
        // What ships is the gzipped page built by tools/build_web.py. No uncompressed copy is
        // kept as a fallback: every browser that can run this page accepts gzip, and a second
        // copy would spend the flash saving again. The response is gzipped whether or not the
        // client asked, so `curl /` needs --compressed.
        const uint8_t* html    = portal ? web::kSetupHtmlGz : web::kIndexHtmlGz;
        const size_t   htmlLen = portal ? web::kSetupHtmlGzLen : web::kIndexHtmlGzLen;
        const char*    etag    = portal ? web::kSetupHtmlGzEtag : web::kIndexHtmlGzEtag;
        // no-cache, or an OTA that changes the UI keeps showing the old page until the user
        // hard-refreshes. no-cache means "revalidate", and the ETag makes that cheap: without it
        // every reload pulls the whole page again over WiFi. The tag is a hash of these exact
        // bytes, so it moves with any change to the page and with the portal/dashboard switch.
        if (request->header("If-None-Match") == etag) {
            auto* notModified = request->beginResponse(304);
            notModified->addHeader("ETag", etag);
            notModified->addHeader("Cache-Control", "no-cache");
            request->send(notModified);
            return;
        }
        auto* response = request->beginResponse(
            "text/html", htmlLen,
            [html, htmlLen](uint8_t* buffer, size_t maxLen, size_t index) -> size_t {
                const size_t remaining = htmlLen - index;
                const size_t n         = std::min(remaining, maxLen);
                std::memcpy(buffer, html + index, n);
                return n;
            });
        response->addHeader("Content-Encoding", "gzip");
        response->addHeader("ETag", etag);
        response->addHeader("Cache-Control", "no-cache");
        request->send(response);
    });

    // During setup: unauthenticated by necessity (no password exists yet on first boot).
    // Outside the portal: admin-only, so the settings page can offer the same network picker as
    // the wizard without exposing the neighbourhood's SSIDs to anyone on the LAN. The scan blocks
    // the web task for a couple of seconds and briefly takes the radio off-channel.
    g_server->on("/api/v1/wifi/scan", HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        // Same gate as /provision, and for the same reason: the portal also returns on an
        // already-configured device after repeated WiFi failures, so "the portal is up" does
        // not imply "there is nothing to protect". Open only while no password exists yet.
        const bool portal   = context_.portalActive && context_.portalActive();
        const bool unsealed = context_.config->security.adminPassword.empty();
        if (!(portal && unsealed) && !authorised(request)) {
            return;  // authorised() answered with 401
        }
        request->send(200, kJson, context_.scanNetworks().c_str());
    });

    g_server->on(
        "/api/v1/provision", HTTP_POST,
        [this](AsyncWebServerRequest* request) {
            // The request handler forms the response; the body handler only collects. If the
            // body never completed, nothing was queued and this is a genuinely empty POST.
            if (bodyMissing(request, "a JSON body is required")) {
                return;
            }
            if (!context_.portalActive || !context_.portalActive()) {
                releaseBody();
                sendError(request, {403, "portal_only", "only available during setup"});
                return;
            }
            // Skipping auth here is safe only while there is nothing to protect. The portal is
            // NOT exclusive to first boot: WifiManager raises it again on an already-provisioned
            // device after ProvisioningPolicy::failuresBeforePortal failed WiFi attempts, and that
            // AP is open. Gated on portalActive() alone, anyone in radio range could POST a full
            // config patch over a configured bridge: admin password, broker, relays.enabled,
            // read_only_mode. So the gate is "does a credential exist yet", not "is the portal
            // up".
            if (!context_.config->security.adminPassword.empty() && !authorised(request)) {
                releaseBody();
                return;  // authorised() stored the 401
            }
            // Also while unsealed, when authorised() is not reached: a page of another site,
            // opened on a phone joined to the setup AP, must not be the one that provisions.
            if (crossSiteRefused(request)) {
                releaseBody();
                return;
            }

            Configuration updated = *context_.config;
            if (!applyBodyTo(request, updated)) {
                return;
            }
            // Refuse to finish setup without an admin password: everything after this
            // (settings, OTA, reboot) is gated on it, and a device without one is a device
            // anyone on the LAN can reconfigure.
            if (updated.security.adminPassword.empty()) {
                sendError(request, {400, "password_required",
                                    "an admin password is required to complete setup"});
                return;
            }
            if (updated.wifi.ssid.empty()) {
                sendError(request, {400, "ssid_required", "a WiFi network is required"});
                return;
            }
            if (!saveAndApply(request, updated)) {
                return;
            }
            // Echo the hostname: after the reboot this AP is gone and the user needs a concrete
            // address to go to. The setup page turns this into a clickable link. Built through
            // the payload builder, not concatenated, because the value lands in the setup page's
            // innerHTML.
            //
            // The reboot happens either way: the configuration is already saved AND applied, so
            // failing to render this courtesy body must not leave the device in the portal. The
            // fallback carries no interpolated value, so it cannot fail in turn.
            std::string body;
            if (buildProvisionPayload(updated.wifi.hostname, body)) {
                request->send(200, kJson, body.c_str());
            } else {
                request->send(200, kJson, "{\"status\":\"saved\",\"rebooting\":true}");
            }
            context_.requestReboot();
        },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index,
               size_t total) {
            std::string* body = nullptr;
            collectBody(request, data, len, index, total, body);
        });
}

void RestApi::registerReadRoutes() {
    g_server->on("/api/v1/status", HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        const auto snapshot = firstDevice(context_);
        if (!snapshot) {
            // A bridge with nothing polling is exactly when someone needs this payload: it says
            // how many devices were CONFIGURED and why each one is missing (docs/rest-api.md:
            // 200 even when nothing is polling).
            //
            // An empty DeviceState, not a fabricated one: every measurement is absent, online
            // and data_valid are false, and the bridge half of the payload carries the answer.
            const DeviceState empty;
            std::string       body;
            if (!rest::buildStatusPayload(empty, "", context_.bridgeInfo(),
                                          context_.diagnostics->snapshot(), nullptr,
                                          context_.clock(), {}, body)) {
                sendError(request, {500, "payload_too_large", "status payload exceeded its bound"});
                return;
            }
            sendMeasurementBody(request, body);
            return;
        }
        // The registered id: the key the per-device routes actually answer on.
        const auto     ids = context_.devices->devices();
        const uint64_t now = context_.clock();
        // One snapshot per device, each taken at its own instant. The first device is
        // snapshotted ONCE: `snapshot` is reused for its row, so `device` and `devices[0]`
        // cannot contradict each other inside one response.
        //
        // The dashboard and the header indicator are built from this; walking the per-device
        // routes instead would be 1+N requests a second on the board that is also driving the
        // bus.
        std::vector<rest::DeviceSummary> fleet;
        fleet.reserve(ids.size());
        for (const auto& id : ids) {
            if (!ids.empty() && id == ids.front()) {
                fleet.push_back(rest::summariseDevice(*snapshot, id, now));
            } else if (StateHandle h = context_.devices->state(id)) {
                fleet.push_back(rest::summariseDevice(*h, id, now));
            } else {
                continue;
            }
            if (context_.modbusUnitIdFor) {
                fleet.back().modbusUnitId = context_.modbusUnitIdFor(id);
            }
        }
        std::string body;
        if (!buildStatusPayload(*snapshot, ids.empty() ? std::string{} : ids.front(),
                                context_.bridgeInfo(), context_.diagnostics->snapshot(),
                                activeDescriptor(context_, *snapshot), now, fleet, body)) {
            sendError(request, {500, "payload_too_large", "status payload exceeded its bound"});
            return;
        }
        sendMeasurementBody(request, body);
    });

    // AsyncURIMatcher::exact, not a bare string: a plain string URI defaults to
    // "BackwardCompatible" matching (^uri(/.*)?$), so "/api/v1/devices" would also swallow
    // "/api/v1/devices/<id>/capabilities" and answer it with the device *list*. Every route that
    // has a sub-route below it is registered exact for this reason.
    g_server->on(AsyncURIMatcher::exact("/api/v1/devices"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        std::string body;
        // At most kMaxDevices ids, far below the bound, so a refusal here means the document
        // could not be allocated. An empty 200 would hide that behind a JSON parse error.
        const bool built = buildDevicesPayload(context_.devices->devices(), body);
        sendBuilt(request, built, body, "device list exceeded its bound or could not be allocated");
    });

    // /api/v1/devices/<id>[/measurements|/capabilities]
    //
    // Prefix matching plus manual parsing rather than AsyncURIMatcher::regex: the regex matcher
    // needs -D ASYNCWEBSERVER_REGEX, which drags std::regex into the image. That is a lot of
    // flash and heap for a few routes with one variable path segment.
    g_server->on(AsyncURIMatcher::prefix("/api/v1/devices/"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();

        std::string path = request->url().c_str();
        path.erase(0, std::strlen("/api/v1/devices/"));

        std::string deviceId = path;
        std::string sub;
        if (const size_t slash = path.find('/'); slash != std::string::npos) {
            deviceId = path.substr(0, slash);
            sub      = path.substr(slash + 1);
        }
        if (deviceId.empty()) {
            sendError(request, {404, "not_found", "no such endpoint"});
            return;
        }

        const auto snapshot = context_.devices->state(deviceId);
        if (!snapshot) {
            sendError(request, {404, "device_not_found", "no device with id '" + deviceId + "'"});
            return;
        }

        std::string body;
        bool        ok = false;
        if (sub.empty()) {
            ok = buildDevicePayload(*snapshot, deviceId, activeDescriptor(context_, *snapshot),
                                    context_.configSlotFor?context_.configSlotFor(deviceId):-1,
                                    context_.clock(), body);
        } else if (sub == "measurements") {
            ok = buildMeasurementsPayload(*snapshot, body);
        } else if (sub == "capabilities") {
            ok = json_util::buildCapabilitiesPayload(snapshot->capabilities, body,
                                                     kMaxResponseBytes);
        } else if (sub.rfind("commands/", 0) == 0) {
            // The read side of POST /api/v1/devices/<id>/commands: whether a submitted request
            // has finished, and what happened. The queue tracks by request id alone; the route
            // is nested under the device's path to match how it was submitted.
            const std::string requestId = sub.substr(std::strlen("commands/"));
            if (requestId.empty()) {
                sendError(request, {404, "not_found", "no such endpoint"});
                return;
            }
            if (!context_.commandOutcome) {
                sendError(request,
                          {404, "no_command_path", "no write path is wired for commands yet"});
                return;
            }
            const auto outcome = context_.commandOutcome(deviceId, requestId);
            if (!outcome.has_value()) {
                sendError(request, {404, "unknown_request",
                                    "no completed command with this request id"});
                return;
            }
            ok = json_util::buildCommandOutcomePayload(*outcome, body);
        } else {
            sendError(request, {404, "not_found", "no such endpoint"});
            return;
        }
        if (!ok) {
            sendError(request, {500, "payload_too_large", "response exceeded its bound"});
            return;
        }
        sendMeasurementBody(request, body);  // /measurements is the large one; the rest are small
    });

    g_server->on("/api/v1/diagnostics", HTTP_GET, [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        std::string body;
        // Low memory is one of the two things that make this builder refuse, and also what sends
        // someone here to look; an empty 200 at that moment would explain nothing.
        const bool built = buildDiagnosticsPayload(context_.diagnostics->snapshot(),
                                                   context_.bridgeInfo(), body);
        sendBuilt(request, built, body,
                  "diagnostics exceeded their bound or could not be allocated");
    });

    // Admin-gated: the sanitized diagnostics are public, but raw log lines carry protocol
    // traffic and internal state. They contain no credentials -- the logger may never emit one
    // -- yet they are still richer than anything else this API hands out unauthenticated.
    g_server->on("/api/v1/logs", HTTP_GET, [this](AsyncWebServerRequest* request) {
        if (!authorised(request)) {
            return;
        }
        context_.diagnostics->recordRestRequest();
        size_t limit = 40;
        if (request->hasParam("limit")) {
            const long requested = strtol(request->getParam("limit")->value().c_str(), nullptr, 10);
            if (requested > 0) {
                limit = static_cast<size_t>(requested) > log::kLogBufferLines
                            ? log::kLogBufferLines
                            : static_cast<size_t>(requested);
            }
        }
        std::string body;
        const bool built = buildLogsPayload(log::recentLines(limit), log::totalLines(),
                                            logLevelName(log::level()), body);
        sendBuilt(request, built, body, "log page exceeded its bound");
    });

    g_server->on("/api/v1/discovery", HTTP_GET, [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        std::string body;
        const bool built = buildDiscoveryPayload(context_.discoveryReport(), context_.clock(),
                                                 body);
        sendBuilt(request, built, body, "discovery report exceeded its bound");
    });

    g_server->on("/api/v1/drivers", HTTP_GET, [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        std::string body;
        const bool built = buildDriversPayload(context_.registry->availableDrivers(), body);
        sendBuilt(request, built, body, "driver list exceeded its bound");
    });
}

void RestApi::registerConfigRoutes() {
    // Unauthenticated on purpose: it contains no secrets by construction (serializeConfig
    // omits every password), and the UI needs it to render the settings form.
    //
    // AsyncURIMatcher::exact, or this route would also swallow /api/v1/config/backup and answer
    // a download request with the redacted settings document (see /api/v1/devices above).
    g_server->on(AsyncURIMatcher::exact("/api/v1/config"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        std::string body;
        const bool built = serializeConfig(*context_.config, body);
        sendBuilt(request, built, body, "config payload exceeded its bound");
    });

    // Exact, like the GET above: a PATCH aimed at /api/v1/config/restore must reach a 404
    // rather than being read as a settings patch against a body that is a backup file.
    g_server->on(
        AsyncURIMatcher::exact("/api/v1/config"), HTTP_PATCH,
        [this](AsyncWebServerRequest* request) {
            // Auth here, not in the body handler (see collectBody).
            if (!authorised(request)) {
                releaseBody();
                return;
            }
            if (bodyMissing(request, "a JSON body is required")) {
                return;
            }

            // Snapshot before merging: reboot_required in the response is computed against
            // this, and applyConfig() below overwrites what context_.config points at.
            const Configuration before  = *context_.config;
            Configuration       updated = before;
            // The lookup lets the config layer drop options orphaned by a previous driver
            // without itself knowing what a driver is; see applyConfigPatch's contract.
            const auto lookupDriver = [this](const std::string& id) -> const DriverDescriptor* {
                return context_.registry != nullptr ? context_.registry->find(id) : nullptr;
            };
            if (!applyBodyTo(request, updated, lookupDriver)) {
                return;
            }

            // Driver options are checked HERE and not in validate(): the config layer knows
            // nothing about drivers by design, and only the registry can say what a given
            // driver accepts. Refusing at save time is the last moment a mistake is still
            // visible to whoever made it: at boot a driver can only warn and fall back to its
            // default, and for an option that selects a register map that fallback means quietly
            // reading a different register map and publishing plausible-looking values.
            //
            // Only the PATCH path is gated. A config already in flash is still loaded with the
            // warn-and-fall-back behaviour, or a bad option would make the bridge unbootable.
            if (const DriverDescriptor* d = lookupDriver(updated.driver.id)) {
                DriverOptionError optionError;
                if (!validateDriverOptions(*d, updated.driver.options, optionError)) {
                    sendError(request, {400, "invalid_config",
                                        "driver.options." + optionError.key + ": " +
                                            optionError.message});
                    return;
                }
            } else if (!updated.driver.id.empty() && updated.driver.id != before.driver.id) {
                // An id naming no compiled-in driver is refused rather than stored: it leaves the
                // bridge pointed at nothing, and it blinds the orphan cleanup above, which cannot
                // judge options for a driver it cannot resolve. Empty stays legal; it means "let
                // the firmware pick the highest-priority driver".
                //
                // Only when THIS patch changes it. A stored id can become unresolvable without
                // anyone touching it (flashing a build that compiles that driver out), and
                // refusing on the stored value would make every unrelated setting unsaveable.
                sendError(request, {400, "invalid_config",
                                    "driver.id: unknown driver '" + updated.driver.id + "'"});
                return;
            }

            // The same two gates for every additional device, for the same hazard as above: an
            // unknown driver id or a typo'd register-map option would otherwise surface only at
            // boot, as a log line and a fallback to the default profile.
            //
            // Only when this patch actually changed the list: applyConfigPatch leaves the array
            // alone when it is omitted, so validating the merged list unconditionally would
            // refuse every later PATCH over a stored value the firmware has since stopped
            // accepting. Same rule as driver.id above.
            const bool extraDevicesChanged = updated.additionalDevices != before.additionalDevices;
            for (size_t i = 0; extraDevicesChanged && i < updated.additionalDevices.size(); ++i) {
                const auto&             dev   = updated.additionalDevices[i];
                const std::string       where = "additional_devices[" + std::to_string(i) + "]";
                const DriverDescriptor* d     = lookupDriver(dev.id);
                if (d == nullptr) {
                    sendError(request, {400, "invalid_config",
                                        where + ".driver_id: unknown driver '" + dev.id + "'"});
                    return;
                }
                DriverOptionError optionError;
                if (!validateDriverOptions(*d, dev.options, optionError)) {
                    sendError(request, {400, "invalid_config",
                                        where + ".options." + optionError.key + ": " +
                                            optionError.message});
                    return;
                }
            }

            if (!saveAndApply(request, updated)) {
                return;
            }
            const bool  rebootRequired = configChangeRequiresReboot(before, updated);
            std::string body;
            // Still a 200 when the document cannot be rendered: the change is saved and applied
            // by now, and an error status would report a failure that did not happen. The
            // fallback keeps the one thing the caller cannot get from a later GET, and carries
            // no interpolated value, so it cannot fail in turn. Same reasoning as /provision.
            if (serializeConfig(updated, body, kMaxConfigResponseBytes, &rebootRequired)) {
                request->send(200, kJson, body.c_str());
            } else {
                request->send(200, kJson, rebootRequired ? "{\"reboot_required\":true}"
                                                         : "{\"reboot_required\":false}");
            }
        },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index,
               size_t total) {
            std::string* body = nullptr;
            collectBody(request, data, len, index, total, body);
        });

    // Download the whole configuration as one file.
    //
    // Admin-gated even in its redacted form, unlike GET /config: it carries everything but the
    // passwords in one document, and nothing needs it except a signed-in human.
    g_server->on(AsyncURIMatcher::exact("/api/v1/config/backup"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request)) {
            return;
        }
        context_.diagnostics->recordRestRequest();
        const BridgeInfo info = context_.bridgeInfo();
        BackupOptions    options;
        // Opt-in; see the SECRETS note at the top of config_backup.h.
        options.includeSecrets =
            request->hasParam("secrets") && request->getParam("secrets")->value() == "true";
        options.firmwareVersion = info.firmwareVersion;
        // Only from a synced clock; isoUtcTimestamp also refuses an implausible epoch.
        options.exportedAt =
            info.timeSynced ? isoUtcTimestamp(static_cast<time_t>(info.currentEpoch))
                            : std::string{};

        std::string body;
        if (!buildConfigBackup(*context_.config, options, body)) {
            sendError(request, {500, "backup_failed", "the configuration could not be exported"});
            return;
        }
        auto* response = request->beginResponse(200, kJson, body.c_str());
        // The hostname, not the display name: it is already constrained to [A-Za-z0-9-] by
        // validate(), so it cannot break out of the quoted filename, and a display name can
        // contain anything including a quote.
        std::string filename = "heliograph-" + context_.config->wifi.hostname;
        if (!options.exportedAt.empty()) {
            filename += "-" + options.exportedAt.substr(0, 10);  // date only
        }
        response->addHeader("Content-Disposition",
                            ("attachment; filename=\"" + filename + ".json\"").c_str());
        request->send(response);
    });

    // Restore, in two steps that share one implementation: ?dry_run=true previews, without it
    // applies. The file is parsed afresh both times rather than stored between them, so there
    // is no server-side session to expire, to be raced by a second browser tab, or to apply
    // something other than what was shown.
    g_server->on(
        AsyncURIMatcher::exact("/api/v1/config/restore"), HTTP_POST,
        [this](AsyncWebServerRequest* request) {
            // The same gate as /provision, for the same reason: the open setup portal also
            // returns on an ALREADY-CONFIGURED bridge after repeated WiFi failures, so it is gated
            // on whether a credential exists yet, not on whether the portal is up.
            const bool portal   = context_.portalActive && context_.portalActive();
            const bool unsealed = context_.config->security.adminPassword.empty();
            if (!(portal && unsealed) && !authorised(request)) {
                releaseBody();
                return;  // authorised() stored the 401
            }
            // The unsealed path skips authorised(), and with it this check; see /provision.
            if (crossSiteRefused(request)) {
                releaseBody();
                return;
            }
            if (bodyMissing(request, "a backup file is required")) {
                return;
            }
            BackupContents contents;
            std::string    detail;
            const BackupResult parsed = parseConfigBackup(bodyBuffer_, contents, detail);
            releaseBody();
            if (parsed != BackupResult::Ok) {
                // The parser's own sentence, verbatim: the operator is holding a file and needs
                // to know whether it is the wrong file, a newer one, or a damaged one.
                sendError(request, {400, backupResultName(parsed), detail});
                return;
            }

            const Configuration before = *context_.config;
            Configuration       merged = before;
            applyBackup(contents, merged);

            // Checked although both halves were validated: this is the one place they are
            // combined, and a bound that involves both is invisible to either check alone.
            ConfigError error;
            if (!validate(merged, error)) {
                sendError(request, invalidConfig(error));
                return;
            }
            // Never leave the bridge without an admin password: a redacted backup restored onto
            // a factory-fresh board would come up on the WiFi with every mutation refused, and
            // the only way back in is a BOOT hold. Same rule /provision enforces.
            if (merged.security.adminPassword.empty()) {
                sendError(request, {400, "password_required",
                                    "this backup carries no admin password and this bridge has "
                                    "none yet; export again with secrets included, or complete "
                                    "setup first and restore afterwards"});
                return;
            }
            // The floor a PATCH applies to a NEW admin password (applyConfigPatch), applied to
            // the one a backup brings. A backup carrying the password this bridge already has
            // passes whatever its length, like a stored one does.
            if (merged.security.adminPassword != before.security.adminPassword &&
                merged.security.adminPassword.size() < kMinAdminPasswordLength) {
                sendError(request,
                          invalidConfig({"security.admin_password",
                                         "the backup's admin password is shorter than " +
                                             std::to_string(kMinAdminPasswordLength) +
                                             " bytes; set security.admin_password in the "
                                             "file to a longer one" +
                                             (before.security.adminPassword.empty()
                                                  ? std::string()
                                                  : std::string(", or remove it from the file "
                                                                "to keep this bridge's "
                                                                "password"))}));
                return;
            }

            std::vector<ConfigDiffEntry> diff;
            // Without an admin password the portal lets whoever can reach its open network
            // restore. Such a bridge can still hold WiFi and MQTT passwords (PATCH clears the
            // admin password with null), and that caller must not be told whether a password
            // they sent matches the stored one.
            if (!diffConfigurations(before, merged, diff, !(portal && unsealed))) {
                sendError(request, {500, "diff_failed", "could not compare the two configurations"});
                return;
            }
            const bool rebootRequired = configChangeRequiresReboot(before, merged);

            const bool dryRun = request->hasParam("dry_run") &&
                                request->getParam("dry_run")->value() == "true";
            if (dryRun) {
                std::string body;
                const bool rollbackExists =
                    context_.hasRollback != nullptr && context_.hasRollback();
                const bool built = buildRestorePreviewPayload(contents, diff, rebootRequired,
                                                              rollbackExists, body);
                sendBuilt(request, built, body, "the restore preview exceeded its bound");
                return;
            }

            // The undo copy is taken by the save itself, not ahead of it: stashed first, a
            // refused restore would already have replaced the previous undo copy. A copy that does
            // not fit (a full NVS) is reported, not fatal: losing the safety net is a smaller harm
            // than refusing the operation it was for.
            bool rollbackStored = false;
            if (!saveAndApply(request, merged, &rollbackStored)) {
                return;
            }

            std::string body;
            if (!buildRestoreResultPayload(diff.size(), rebootRequired, rollbackStored, body)) {
                request->send(200, kJson, "{\"status\":\"restored\"}");
            } else {
                request->send(200, kJson, body.c_str());
            }
            // Deferred, like every other reboot here: the send is queued, not flushed, and
            // restarting now would drop the response that says what happened.
            if (rebootRequired) {
                context_.requestReboot();
            }
        },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index,
               size_t total) {
            std::string* body = nullptr;
            // The one route with a larger bound: a backup is the whole configuration plus an
            // envelope, which does not fit kMaxRequestBytes.
            collectBody(request, data, len, index, total, body, kMaxBackupBytes);
        });

    g_server->on("/api/v1/actions/undo-restore", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request)) {
            return;
        }
        // The preview changes nothing, so it is answered before the rate limit: the call it
        // previews follows within the second and would otherwise get a 429.
        const bool dryRun = request->hasParam("dry_run") &&
                            request->getParam("dry_run")->value() == "true";
        if (dryRun) {
            context_.diagnostics->recordRestRequest();
            Configuration undoPoint;
            bool          sameAsRunning = false;
            if (context_.peekRollback == nullptr ||
                !context_.peekRollback(undoPoint, sameAsRunning)) {
                sendError(request, {404, "no_rollback",
                                    "there is no earlier configuration to go back to"});
                return;
            }
            std::vector<ConfigDiffEntry> diff;
            if (!diffConfigurations(*context_.config, undoPoint, diff)) {
                sendError(request, {500, "diff_failed", "could not compare the two configurations"});
                return;
            }
            std::string body;
            const bool built = buildUndoPreviewPayload(
                diff, configChangeRequiresReboot(*context_.config, undoPoint), sameAsRunning, body);
            sendBuilt(request, built, body, "the undo preview exceeded its bound");
            return;
        }
        if (rateLimited(request)) {
            return;
        }
        context_.diagnostics->recordRestRequest();
        Configuration restored;
        if (context_.rollbackConfig == nullptr || !context_.rollbackConfig(restored)) {
            // 404 rather than 500: the likeliest reason is that no restore has been done on this
            // bridge, which is the normal state and not something to retry.
            sendError(request, {404, "no_rollback",
                                "there is no earlier configuration to go back to"});
            return;
        }
        // rollbackConfig has already written to NVS (it swaps the two stored blobs), so there is
        // deliberately no saveConfig() here: it would re-serialise the same configuration over the
        // copy just put in place.
        const Configuration before = *context_.config;
        context_.applyConfig(restored);
        const bool rebootRequired = configChangeRequiresReboot(before, restored);
        request->send(200, kJson,
                      rebootRequired ? "{\"status\":\"rolled_back\",\"rebooting\":true}"
                                     : "{\"status\":\"rolled_back\",\"rebooting\":false}");
        if (rebootRequired) {
            context_.requestReboot();
        }
    });
}

void RestApi::registerControlRoutes() {
    g_server->on("/api/v1/actions/poll", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        // requestPoll only *requests*: the RS485 task owns the bus and runs the poll on its
        // next cycle (<=250 ms). It refuses solely when no driver is running at all.
        if (!context_.requestPoll()) {
            sendError(request, {503, "no_driver", "no driver is running"});
            return;
        }
        request->send(202, kJson, "{\"status\":\"accepted\"}");
    });

    // A write command for one device: `{"type": "...", "value": <number>}` (or "enum_value"
    // for a mode, or neither for start/stop). Prefix matching because the device id is a
    // variable path segment.
    //
    // This only ever accepts the command FOR THE QUEUE, same as /actions/poll: the RS485 task
    // owns the bus and runs the actual transaction on its next cycle, and the outcome is read
    // back with GET /api/v1/devices/<id>/commands/<request_id>.
    g_server->on(
        AsyncURIMatcher::prefix("/api/v1/devices/"), HTTP_POST,
        [this](AsyncWebServerRequest* request) {
            if (!authorised(request) || rateLimited(request)) {
                releaseBody();
                return;
            }
            std::string path = request->url().c_str();
            path.erase(0, std::strlen("/api/v1/devices/"));
            const size_t slash = path.find('/');
            if (slash == std::string::npos || path.substr(slash) != "/commands") {
                releaseBody();
                sendError(request, {404, "not_found", "no such endpoint"});
                return;
            }
            const std::string deviceId = path.substr(0, slash);

            if (bodyMissing(request, "a JSON body is required")) {
                return;
            }
            InverterCommand     command;
            json_util::CommandRequestError parseError;
            const bool parsed = json_util::parseCommandRequest(bodyBuffer_, command, parseError);
            releaseBody();
            if (!parsed) {
                sendError(request,
                          {400, "invalid_command", parseError.field + ": " + parseError.message});
                return;
            }
            if (!context_.devices->contains(deviceId)) {
                sendError(request,
                          {404, "device_not_found", "no device with id '" + deviceId + "'"});
                return;
            }
            if (!context_.submitCommand) {
                sendError(request,
                          {404, "no_command_path", "no write path is wired for commands yet"});
                return;
            }
            command.source      = CommandSource::Rest;
            command.createdAtMs = context_.clock();
            const auto requestId = context_.submitCommand(deviceId, command);
            if (!requestId.has_value()) {
                sendError(request, {409, "busy", "a command is already pending"});
                return;
            }
            std::string body;
            if (!json_util::buildCommandAcceptedPayload(*requestId, body)) {
                // The command is enqueued at this point; only the ack body failed to serialise.
                // A 500 rather than an empty 202, which would give the caller no request_id to
                // poll the outcome by.
                sendError(request, {500, "payload_too_large", "response exceeded its bound"});
                return;
            }
            request->send(202, kJson, body.c_str());
        },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index,
               size_t total) {
            std::string* body = nullptr;
            collectBody(request, data, len, index, total, body);
        });

    // Bridge relay control (DRM contacts). One explicit route per possible index (max 8)
    // rather than a regex route, which needs ASYNCWEBSERVER_REGEX (see the devices routes). The
    // state travels in the query (?on=true|false) to avoid the collectBody dance for one
    // boolean. After auth and the rate limit, the RelayController's gates (read-only mode,
    // relays.enabled) decide.
    for (uint8_t relayIndex = 0; relayIndex < 8; ++relayIndex) {
        const std::string path = "/api/v1/relays/" + std::to_string(relayIndex) + "/set";
        g_server->on(path.c_str(), HTTP_POST,
                     [this, relayIndex](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        if (!context_.setRelay) {
            sendError(request, {404, "no_relays", "this board has no relays"});
            return;
        }
        if (!request->hasParam("on")) {
            sendError(request, {400, "missing_parameter", "expected ?on=true or ?on=false"});
            return;
        }
        const String v = request->getParam("on")->value();
        if (v != "true" && v != "false") {
            sendError(request, {400, "invalid_parameter", "expected ?on=true or ?on=false"});
            return;
        }
        switch (context_.setRelay(relayIndex, v == "true")) {
            case CommandResult::Ok:
                request->send(200, kJson, "{\"status\":\"ok\"}");
                return;
            case CommandResult::ReadOnlyMode:
                sendError(request, {403, "read_only_mode",
                                    "security.read_only_mode is on; relays cannot move"});
                return;
            case CommandResult::Rejected:
                sendError(request, {403, "relays_disabled",
                                    "relays.enabled is off in the configuration"});
                return;
            case CommandResult::OutOfRange:
                sendError(request, {404, "no_such_relay", "relay index out of range"});
                return;
            case CommandResult::RateLimited:
                sendError(request, {429, "rate_limited", "too many relay commands"});
                return;
            default:
                sendError(request, {500, "relay_error", "relay command failed"});
                return;
        }
        });
    }

    // DRM mode: assert one named demand-response mode, release everything else. The mode
    // vocabulary comes from the configured relay roles (src/relays/drm.h).
    g_server->on("/api/v1/drm/set", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        if (!context_.setDrmMode) {
            sendError(request, {404, "no_relays", "this board has no relays"});
            return;
        }
        if (!request->hasParam("mode")) {
            sendError(request, {400, "missing_parameter", "expected ?mode=<name>"});
            return;
        }
        // Same bound as the MQTT path: mode names are short ("normal", "drm0".."drm8"), so
        // anything empty or oversized is rejected before it is copied around.
        const String& raw = request->getParam("mode")->value();
        if (raw.length() == 0 || raw.length() > 16) {
            sendError(request, {400, "invalid_mode", "mode names are short strings"});
            return;
        }
        const std::string mode = raw.c_str();
        switch (context_.setDrmMode(mode)) {
            case CommandResult::Ok:
                request->send(200, kJson, "{\"status\":\"ok\"}");
                return;
            case CommandResult::ReadOnlyMode:
                sendError(request, {403, "read_only_mode",
                                    "security.read_only_mode is on; relays cannot move"});
                return;
            case CommandResult::Rejected:
                sendError(request, {403, "relays_disabled",
                                    "relays.enabled is off in the configuration"});
                return;
            case CommandResult::OutOfRange:
                sendError(request, {400, "invalid_mode",
                                    "not a mode for the configured relay roles"});
                return;
            case CommandResult::RateLimited:
                sendError(request, {429, "rate_limited", "too many relay commands"});
                return;
            default:
                sendError(request, {500, "relay_error", "drm command failed"});
                return;
        }
    });
}

void RestApi::registerBusToolRoutes() {
    g_server->on("/api/v1/actions/discover", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        const bool extended = request->hasParam("extended") &&
                              request->getParam("extended")->value() == "true";
        if (!context_.requestDiscovery(extended)) {
            // Not only discovery: a capture holds the same bus, and main refuses this while one
            // is pending or running.
            sendError(request, {409, "bus_busy",
                                "a discovery run or a capture is already using the bus"});
            return;
        }
        request->send(202, kJson, "{\"status\":\"accepted\"}");
    });

    // The register reader. Reads only (0x03/0x04), so read_only_mode does not apply; it is
    // still admin-gated, because it takes a poll slot and talks on the bus.
    g_server->on("/api/v1/actions/read-registers", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        if (context_.requestRegisterRead == nullptr) {
            sendError(request, {404, "no_register_reader", "this build cannot read registers"});
            return;
        }
        const rest::QueryParam param = queryParamOf(request);
        RegisterReadRequest parsed;
        if (const auto error = rest::parseRegisterReadRequest(param, parsed)) {
            sendError(request, *error);
            return;
        }
        if (context_.registerReadFitsBus && !context_.registerReadFitsBus()) {
            sendError(request, {409, "not_modbus",
                                "the inverter on this bus does not speak Modbus, so a register "
                                "read would only put foreign frames on its line"});
            return;
        }
        if (!context_.requestRegisterRead(parsed)) {
            sendError(request, {409, "bus_busy",
                                "a read, capture or discovery run is already using the bus"});
            return;
        }
        request->send(202, kJson, "{\"status\":\"accepted\"}");
    });

    g_server->on(AsyncURIMatcher::exact("/api/v1/registers"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        if (context_.registerReadReport == nullptr) {
            sendError(request, {404, "no_register_reader", "this build cannot read registers"});
            return;
        }
        std::string body;
        const bool built = buildRegisterReadPayload(context_.registerReadReport(), body);
        sendBuilt(request, built, body, "register read exceeded its bound");
    });

    // Moving a device to another bus address. `change` is the one write outside the dispatcher:
    // it is not a setpoint, and MQTT must not reach it. So read_only_mode is checked here, for a
    // clear answer, and again by the bus task when it runs.
    g_server->on("/api/v1/actions/bus-address", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        if (context_.requestBusAddress == nullptr || context_.busAddressProfiles == nullptr) {
            sendError(request, {404, "no_bus_address", "this build cannot change bus addresses"});
            return;
        }
        const rest::QueryParam param = queryParamOf(request);
        BusAddressRequest      parsed;
        if (const auto error =
                rest::parseBusAddressRequest(param, context_.busAddressProfiles(), parsed)) {
            sendError(request, *error);
            return;
        }
        if (parsed.action == BusAddressAction::Change &&
            context_.config->security.readOnlyMode) {
            sendError(request, {403, "read_only_mode",
                                "security.read_only_mode is on; no address can be changed"});
            return;
        }
        if (context_.busAddressFitsBus && !context_.busAddressFitsBus()) {
            sendError(request, {409, "not_modbus",
                                "a configured inverter on this bus does not speak Modbus"});
            return;
        }
        // The bus cannot answer for an inverter that is switched off; the configuration can.
        if (parsed.action == BusAddressAction::Change && context_.busAddressOwner) {
            const std::string owner = context_.busAddressOwner(parsed.to);
            if (!owner.empty()) {
                sendError(request, {409, "address_configured",
                                    "address " + std::to_string(parsed.to) + " belongs to " +
                                        owner + " in the configuration"});
                return;
            }
        }
        if (!context_.requestBusAddress(parsed)) {
            sendError(request, {409, "bus_busy",
                                "another request, a capture or a discovery run is already using "
                                "the bus"});
            return;
        }
        request->send(202, kJson, "{\"status\":\"accepted\"}");
    });

    g_server->on(AsyncURIMatcher::exact("/api/v1/bus-address"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        if (context_.busAddressReport == nullptr || context_.busAddressProfiles == nullptr) {
            sendError(request, {404, "no_bus_address", "this build cannot change bus addresses"});
            return;
        }
        std::string body;
        const bool  built = buildBusAddressPayload(context_.busAddressReport(),
                                                   context_.busAddressProfiles(), body);
        sendBuilt(request, built, body, "bus address report exceeded its bound");
    });

    // A driver's diagnostic queries: named READs, raw hex back. Same terms as the register
    // reader -- reads only, so read_only_mode does not apply, but admin-gated because it takes a
    // poll slot and talks on the bus.
    g_server->on("/api/v1/actions/driver-query", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        if (context_.requestDriverQuery == nullptr || context_.driverQueryCatalog == nullptr) {
            sendError(request, {404, "no_driver_query", "this build has no driver queries"});
            return;
        }
        const rest::QueryParam param = queryParamOf(request);
        std::string deviceId;
        std::string query;
        if (const auto error = rest::parseDriverQueryRequest(param, context_.driverQueryCatalog(),
                                                             deviceId, query)) {
            sendError(request, *error);
            return;
        }
        if (!context_.requestDriverQuery(deviceId, query)) {
            sendError(request, {409, "bus_busy",
                                "a query, read, capture or discovery run is already using the bus"});
            return;
        }
        request->send(202, kJson, "{\"status\":\"accepted\"}");
    });

    g_server->on(AsyncURIMatcher::exact("/api/v1/driver-query"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        if (context_.driverQueryReport == nullptr || context_.driverQueryCatalog == nullptr) {
            sendError(request, {404, "no_driver_query", "this build has no driver queries"});
            return;
        }
        std::string body;
        const bool built = buildDriverQueryPayload(context_.driverQueryReport(),
                                                   context_.driverQueryCatalog(), body);
        sendBuilt(request, built, body, "driver query exceeded its bound");
    });

    // The kept fault frames: a read of RAM, no bus.
    g_server->on(AsyncURIMatcher::exact("/api/v1/fault-frames"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        if (context_.faultFrames == nullptr) {
            sendError(request, {404, "no_fault_frames", "this build has no fault-frame log"});
            return;
        }
        std::string body;
        const bool built = buildFaultFramesPayload(context_.faultFrames(),
                                                   context_.decodeFaultFrame, body);
        sendBuilt(request, built, body, "fault frames exceeded their bound");
    });

    // Bus capture, in either of its two modes: `passive` for a device discovery could not name,
    // `driver` for one we already talk to. Every parameter travels in the query: a handful of
    // numbers and two enums.
    g_server->on("/api/v1/actions/capture", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        // Every bound and every refusal lives in parseCaptureRequest, which is host-tested.
        // `value()` returns a reference owned by the request, so the pointer stays good for the
        // whole call.
        const rest::QueryParam param = queryParamOf(request);
        rest::CaptureRequest parsed;
        if (const auto error = rest::parseCaptureRequest(param, parsed)) {
            sendError(request, *error);
            return;
        }

        // The capability check asks about the mode that was requested, so it comes after
        // validation. A malformed request to a build with no capture support gets 400 rather
        // than 404.
        const bool available = parsed.driverMode ? context_.requestDriverCapture != nullptr
                                                 : context_.requestCapture != nullptr;
        if (!available) {
            sendError(request, {404, "no_capture", "this build cannot capture"});
            return;
        }

        if (parsed.driverMode) {
            if (!context_.requestDriverCapture(parsed.tap)) {
                sendError(request, {409, "bus_busy",
                                    "a capture or discovery run is already using the bus"});
                return;
            }
            request->send(202, kJson, "{\"status\":\"accepted\"}");
            return;
        }

        if (!context_.requestCapture(parsed.config, parsed.profile)) {
            sendError(request, {409, "bus_busy",
                                "a capture or discovery run is already using the bus"});
            return;
        }
        request->send(202, kJson, "{\"status\":\"accepted\"}");
    });

    // AsyncURIMatcher::exact: a bare string URI matches ^uri(/.*)?$, so without it this route
    // would also answer /api/v1/capture/driver, always with the PASSIVE report.
    g_server->on(AsyncURIMatcher::exact("/api/v1/capture"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        if (context_.captureReport == nullptr) {
            sendError(request, {404, "no_capture", "this build cannot capture"});
            return;
        }
        std::string body;
        const bool built = buildCapturePayload(context_.captureReport(), context_.clock(), body);
        sendBuilt(request, built, body, "the capture exceeded its bound");
    });

    // Its own route rather than a mode on the one above, because the two reports are different
    // documents: every frame here carries a direction and the rule that ended it, and the
    // summary counts requests against replies. One route would also have to pick which of two
    // independent last-reports to return. Exact, like its parent, so a later subpath cannot be
    // swallowed by it.
    g_server->on(AsyncURIMatcher::exact("/api/v1/capture/driver"), HTTP_GET,
                 [this](AsyncWebServerRequest* request) {
        context_.diagnostics->recordRestRequest();
        if (context_.driverCaptureReport == nullptr) {
            sendError(request, {404, "no_capture", "this build cannot capture"});
            return;
        }
        std::string body;
        const bool built = buildDriverCapturePayload(context_.driverCaptureReport(),
                                                     context_.clock(), body);
        sendBuilt(request, built, body, "the capture exceeded its bound");
    });
}

void RestApi::registerMaintenanceRoutes() {
    g_server->on("/api/v1/actions/factory-reset", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        if (g_ota.running()) {  // same reasoning as the reboot action
            sendError(request, {409, "ota_in_progress",
                                "an OTA upload is in progress; retry when it has finished"});
            return;
        }
        if (!context_.requestFactoryReset()) {
            sendError(request, {500, "reset_failed", "could not clear stored configuration"});
            return;
        }
        request->send(202, kJson, "{\"status\":\"reset\",\"rebooting\":true}");
        context_.requestReboot();
    });

    // OTA. Authenticated, size-checked, and the image magic is verified before a single byte
    // reaches the inactive partition. The running image stays bootable until Update.end()
    // succeeds -- that is what the dual-app partition table is for.
    // The completion handler below always runs once the body is parsed, even when the upload
    // callback already answered with 401/409/a specific write error, and send() replaces any
    // previously stored response. A per-request marker in _tempObject (freed by the library
    // with the request) records that a definitive error response was already stored.
    g_server->on(
        "/api/v1/ota", HTTP_POST,
        [this](AsyncWebServerRequest* request) {
            if (request->_tempObject != nullptr) {
                return;  // the upload callback already stored the specific error response
            }
            // Gated here as well as in the upload callback, because the two run on different
            // conditions. handleUpload is reached ONLY from the multipart parser (ESPAsyncWebServer
            // 3.12.1, WebRequest.cpp: guarded by _isMultipart), so a POST with an empty or
            // non-multipart body never runs the upload callback, and therefore never authorised(),
            // yet still lands here. Unguarded, anyone on the LAN could call end() on an admin's
            // in-flight image: a failed verify destroys the update, and a complete one flips the
            // boot partition and reboots.
            if (!authorised(request)) {
                return;  // authorised() stored the 401
            }
            const auto result = g_ota.end();
            if (result != ota::OtaResult::Ok) {
                // Through sendError like every other failure: it has a fixed fallback for the
                // case where the error document itself cannot be built.
                sendError(request, {400, ota::otaResultName(result), g_ota.lastError()});
                return;
            }
            // end() only flips the boot partition; the reboot is what starts the new image.
            // Deferred like every other reboot so the response still reaches the client.
            context_.requestReboot();
            // The digest of what was actually written, so the caller can record what it
            // installed. An upload with no expected hash still gets one back.
            std::string body = "{\"status\":\"ok\",\"rebooting\":true,\"sha256\":\"" +
                               g_ota.writtenSha256() + "\"}";
            request->send(200, kJson, body.c_str());
        },
        [this](AsyncWebServerRequest* request, const String& filename, size_t index,
                           uint8_t* data, size_t len, bool final) {
            (void)filename;
            (void)final;
            const auto failed = [request] { request->_tempObject = malloc(1); };
            if (request->_tempObject != nullptr) {
                return;  // an earlier chunk failed; drain the rest of the body silently
            }
            if (index == 0) {
                if (!authorised(request)) {
                    failed();  // authorised() stored the 401
                    return;
                }
                // The board the image was built for, checked against this one. All firmware
                // images start with the same magic byte, so nothing else in this path could tell
                // a Relay-6CH image from an RS485-CAN one, and the wrong one boots happily on the
                // wrong pins without tripping the rollback. A metadata check, not a property of
                // the binary: it stops the realistic accident (a stale link, a UI bug), not a
                // determined client.
                if (request->hasParam("board")) {
                    const std::string want = request->getParam("board")->value().c_str();
                    const std::string have = context_.bridgeInfo().boardId;
                    if (want != have) {
                        sendError(request, {400, "wrong_board",
                                            "that image is for '" + want + "'; this bridge is a '" +
                                                have + "'"});
                        failed();
                        return;
                    }
                }
                // Optional: a hand-picked file from the settings page has nothing to compare
                // against. When the dashboard installs a release it passes the digest from the
                // release feed, and the image is refused before the boot partition flips.
                const std::string expectedSha =
                    request->hasParam("sha256")
                        ? std::string(request->getParam("sha256")->value().c_str())
                        : std::string{};
                const auto begun = g_ota.begin(request->contentLength(), expectedSha);
                if (begun != ota::OtaResult::Ok) {
                    sendError(request, {409, ota::otaResultName(begun), g_ota.lastError()});
                    failed();
                    return;
                }
                // A client that vanishes mid-upload (WiFi drop, phone sleep, closed tab) never
                // delivers a final chunk, and the update would stay `running` with every later
                // attempt answering 409 until a reboot. After a normal completion the
                // disconnect still fires, but running() is false by then and abort() is a no-op.
                request->onDisconnect([] {
                    if (g_ota.running()) {
                        g_ota.abort();
                    }
                });
            }
            const auto wrote = g_ota.write(data, len);
            if (wrote != ota::OtaResult::Ok) {
                // write() aborts the update internally; nothing to clean up here.
                sendError(request, {400, ota::otaResultName(wrote), g_ota.lastError()});
                failed();
                return;
            }
        });

    g_server->on("/api/v1/actions/clear-coredump", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        context_.diagnostics->recordRestRequest();
        if (context_.clearCoredump == nullptr || !context_.clearCoredump()) {
            // 404, not 500: the likeliest reason is that nothing is stored, which is the normal
            // state and not an error the caller should retry.
            sendError(request, {404, "no_coredump", "no crash dump is stored"});
            return;
        }
        request->send(200, kJson, "{\"status\":\"cleared\"}");
    });

    g_server->on("/api/v1/actions/reboot", HTTP_POST,
                 [this](AsyncWebServerRequest* request) {
        if (!authorised(request) || rateLimited(request)) {
            return;
        }
        // A reboot 1.5 s from now would tear down an OTA upload running on another
        // connection; the half-written image is harmless (the boot pointer only flips on a
        // successful end()) but the wasted upload is not. Refuse instead.
        if (g_ota.running()) {
            sendError(request, {409, "ota_in_progress",
                                "an OTA upload is in progress; retry when it has finished"});
            return;
        }
        request->send(202, kJson, "{\"status\":\"rebooting\"}");
        context_.requestReboot();
    });
}

void RestApi::stop() {
    if (!started_) {
        return;
    }
    g_server->end();
    delete g_server;
    g_server = nullptr;
    delete g_events;
    g_events = nullptr;
    started_ = false;
}

}  // namespace heliograph::rest

#else  // !ESP32

namespace heliograph::rest {

// Host builds have no TCP stack to bind to. Everything worth testing -- the payloads, the
// config redaction, the Prometheus text -- lives in pure units and is covered by test_rest.

RestApi::RestApi(RestContext context) : context_(std::move(context)) {}
RestApi::~RestApi() = default;
bool RestApi::begin() { return false; }
void RestApi::stop() { started_ = false; }
void RestApi::notifyState(uint64_t, uint32_t) {}

bool RestApi::collectBody(AsyncWebServerRequest*, const uint8_t*, size_t, size_t, size_t,
                          std::string*& out, size_t) {
    out = nullptr;
    return false;
}
bool RestApi::bodyAlreadyAnswered(AsyncWebServerRequest*) { return false; }
// No server, so no body ever arrives. Stubbed because the header declares one class for both
// builds.
bool RestApi::bodyMissing(AsyncWebServerRequest*, const char*) { return true; }

void RestApi::releaseBody() {
    bodyOwner_    = nullptr;
    bodyRejected_ = nullptr;
    bodyBuffer_.clear();
}
bool RestApi::applyBodyTo(AsyncWebServerRequest*, Configuration&, const DriverLookupFn&) {
    return false;
}
bool RestApi::saveAndApply(AsyncWebServerRequest*, const Configuration&, bool*) { return false; }

}  // namespace heliograph::rest

#endif
