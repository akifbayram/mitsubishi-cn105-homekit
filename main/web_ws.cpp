#include "web_server.h"
#include "cn105_strings.h"
#include "json_utils.h"
#include "event_log.h"
#include "time_sync.h"
#include "wifi_manager.h"
#include "wifi_recovery.h"
#include "homekit_setup.h"
#include "esp_utils.h"
#include "board_profile.h"
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_app_desc.h>
#include <nvs_flash.h>
#include <lwip/sockets.h>
#include <ctime>
#include <algorithm>
#include <atomic>
#include <cmath>
#include "web_security.h"
#include <cstdarg>
#include "ble_config.h"
#ifdef BLE_ENABLE
#include "ble_sensor.h"
#endif
#include "espnow_link.h"
#include "link_sensor.h"
#include "room_avg.h"
#include "auto_band.h"
#include "setpoint_control.h"
#include "cJSON.h"
#include <memory>
#include <cctype>
#include <climits>
#include "sl2_proto.h"

static const char *TAG = "web_ws";

// Free-heap floor for the WS log stream (bytes). Sustained DEBUG streaming to
// a connected client consumed ~45 KB/min and the WiFi driver dies silently
// (no disconnect event) once free heap reaches ~40 KB — observed 2026-07-12 on
// AtomS3 Lite. Shed log frames well above that line; resume with hysteresis so
// the stream doesn't flap at the boundary. State pushes (1 Hz, ~1.4 KB) are
// deliberately NOT gated — they keep the UI alive and are too small to matter.
static constexpr uint32_t WS_LOG_SHED_HEAP   = 60 * 1024;
static constexpr uint32_t WS_LOG_RESUME_HEAP = 70 * 1024;


// ══════════════════════════════════════════════════════════════════════════════
// WebSocket handler: GET /ws
// ══════════════════════════════════════════════════════════════════════════════

// Host allowlisting and same-host Origin checking prevent DNS rebinding and
// cross-site WebSocket hijacking. Runs before the 101
// response, so a refusal is a plain HTTP 403 and no upgrade happens.
esp_err_t WebUI::wsPreHandshake(httpd_req_t *req) {
    return requireSameOrigin(req) ? ESP_OK : ESP_FAIL;
}

// A client finished its upgrade: bound its sends, register it for broadcasts
// and bring it up to date. ESP-IDF up to 5.5.4 reaches this through the URI
// handler's handshake call (HTTP_GET); 5.5.6 stopped making that call and
// offers ws_post_handshake_cb in its place, so both paths lead here.
esp_err_t WebUI::wsClientConnected(httpd_req_t *req) {
    // The Host/Origin check already ran in wsPreHandshake, before the 101.
    int fd = httpd_req_to_sockfd(req);

    // All WS writes (including SDK control frames) run on httpd. Retire
    // clients that cannot accept a frame promptly instead of retrying
    // them for seconds on every queued log/state broadcast.
    struct timeval tv = {.tv_sec = 0, .tv_usec = 250000};
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0 ||
        httpd_sess_set_send_override(req->handle, fd, WebWsTransport::sendComplete) != ESP_OK)
        return ESP_FAIL;
    webUI._ws.connected(fd);

    LOG_INFO("WebSocket client connected (fd=%d)", fd);
    // Push initial state synchronously to this client (and broadcast to others)
    webUI.pushState(fd);
    webUI.sendDeviceInfo(fd);
    // A page (re)loaded during a long Add Sensor session missed the
    // sensors found so far; main re-sends the list if a scan is open.
    webUI._discoveryResync.store(true);
    return ESP_OK;
}

esp_err_t WebUI::handleWebSocket(httpd_req_t *req) {
    // Handshake call (ESP-IDF <= 5.5.4 only): req->method == HTTP_GET
    if (req->method == HTTP_GET) return wsClientConnected(req);

    // Receive WebSocket frame
    httpd_ws_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.type = HTTPD_WS_TYPE_TEXT;

    // First call with max_len=0 to get the frame length
    esp_err_t ret = httpd_ws_recv_frame(req, &frame, 0);
    if (ret != ESP_OK) {
        return ret;
    }

    if (frame.len == 0) {
        return ESP_OK;  // Control frames handled by ESP-IDF (handle_ws_control_frames=false)
    }

    // Allocate buffer and receive payload
    if (frame.len > 1024) {
        LOG_WARN("WS frame too large (%d bytes), ignoring", (int)frame.len);
        return ESP_OK;
    }

    uint8_t *buf = (uint8_t *)malloc(frame.len + 1);
    if (!buf) {
        LOG_ERROR("Failed to allocate WS receive buffer");
        return ESP_ERR_NO_MEM;
    }

    frame.payload = buf;
    ret = httpd_ws_recv_frame(req, &frame, frame.len);
    if (ret != ESP_OK) {
        free(buf);
        return ret;
    }

    // Null-terminate for string processing
    buf[frame.len] = '\0';

    if (frame.type == HTTPD_WS_TYPE_TEXT) {
        LOG_DEBUG("WS received: %s", (char *)buf);
        webUI.handleWsMessage(req, (const char *)buf);
    }

    free(buf);
    return ESP_OK;
}

// ══════════════════════════════════════════════════════════════════════════════
// WebSocket message dispatcher
// ══════════════════════════════════════════════════════════════════════════════

// The availability rule now lives in RoomAvg (room_avg.h) so the legacy
// roomSource command and the dial's own source edit apply the same test.
static inline bool roomMemberAvailable(int bit) { return RoomAvg::memberAvailable(bit); }

// A web-UI write choosing Serin Link as the room source has no way to say
// *which* dial (unlike a v3 dial edit, which pins the sender) — there is no
// automatic mode any more, so an unpinned Link write is meaningless: the
// 1 Hz reconcile in espnow_link.cpp would immediately revert it to Internal,
// making the write look accepted and then silently snap back. Pin it here,
// at the moment the web UI asks for Link, when there is exactly one bonded
// dial to pin to (no ambiguity, no round trip); otherwise reject the write
// the same way any other invalid write is rejected on this edge. Callers set
// roomSingle = ROOM_MEMBER_LINK only when this returns true.
static bool pinSoleLinkOrReject(const char *what) {
    const int n = espnowLink.bondedDialCount();
    if (n != 1) {
        LOG_WARN("Config %s=Link rejected — the Link must be chosen from a "
                 "dial until per-dial selection exists in the web UI (%d bonded)",
                 what, n);
        return false;
    }
    uint8_t mac[6];
    if (!espnowLink.bondedDialMac(0, mac)) {
        LOG_WARN("Config %s=Link rejected — bonded dial MAC unavailable", what);
        return false;
    }
    settings.get().roomSourceId = sl2_room_source_mac_id(SL2_ROOM_SOURCE_NS_LINK, mac);
    return true;
}

// ── range-config:start
using WebJson = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

// cJSON preserves duplicate members; reject them before any configuration side effect.
static bool webUniqueFields(const cJSON* value) {
    for (const cJSON* item = value->child; item; item = item->next) {
        if (cJSON_IsNumber(item) && !std::isfinite(item->valuedouble)) return false;
        if (cJSON_IsObject(value)) {
            for (const cJSON* other = item->next; other; other = other->next)
                if (!strcmp(item->string, other->string)) return false;
        }
        if (!webUniqueFields(item)) return false;
    }
    return true;
}
// cJSON's number reader accepts leading zeroes and missing fractional digits.
// Check JSON number grammar as well, without interpreting numbers inside strings.
static bool webNumberTokens(const char* text) {
    const char* p = text;
    while (*p) {
        if (*p == '"') {
            ++p;
            while (*p && *p != '"') { if (*p == '\\' && p[1]) ++p; ++p; }
            if (*p) ++p;
        } else if (*p == '-' || (*p >= '0' && *p <= '9')) {
            if (*p == '-') ++p;
            if (*p == '0') ++p;
            else {
                if (*p < '1' || *p > '9') return false;
                while (*p >= '0' && *p <= '9') ++p;
            }
            if (*p == '.') {
                ++p;
                if (*p < '0' || *p > '9') return false;
                while (*p >= '0' && *p <= '9') ++p;
            }
            if (*p == 'e' || *p == 'E') {
                ++p;
                if (*p == '+' || *p == '-') ++p;
                if (*p < '0' || *p > '9') return false;
                while (*p >= '0' && *p <= '9') ++p;
            }
            if (*p && *p != ',' && *p != '}' && *p != ']' && !std::isspace(static_cast<unsigned char>(*p))) return false;
        } else ++p;
    }
    return true;
}
static WebJson webParseObject(const char* text) {
    WebJson root(cJSON_ParseWithOpts(text, nullptr, true), cJSON_Delete);
    if (!cJSON_IsObject(root.get()) || !webUniqueFields(root.get()) || !webNumberTokens(text)) root.reset();
    return root;
}
static bool webGetInt(const cJSON* root, const char* key, int* out) {
    const auto* value = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsNumber(value) || value->valuedouble < INT_MIN || value->valuedouble > INT_MAX ||
        std::floor(value->valuedouble) != value->valuedouble) return false;
    *out = static_cast<int>(value->valuedouble);
    return true;
}
static bool webGetFloat(const cJSON* root, const char* key, float* out) {
    const auto* value = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
        !std::isfinite(static_cast<float>(value->valuedouble))) return false;
    *out = static_cast<float>(value->valuedouble);
    return true;
}
static bool webGetBool(const cJSON* root, const char* key, bool* out) {
    const auto* value = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsBool(value)) return false;
    *out = cJSON_IsTrue(value);
    return true;
}
static bool webGetString(const cJSON* root, const char* key, char* out, size_t cap) {
    const auto* value = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsString(value)) return false;
    snprintf(out, cap, "%s", value->valuestring);
    return true;
}
static bool webConfigTypes(const cJSON* root) {
    int integer;
    for (const char* key : {"logLevel", "pollInterval", "cn105Baud", "vaneConfig", "modeMask", "bleTimeout",
                           "roomSource", "roomMode", "roomSingle", "roomMembers", "roomOffIdx", "roomOffVal",
                           "bleDelIdx", "bleRenIdx", "hkHidden"})
        if (cJSON_HasObjectItem(root, key) && !webGetInt(root, key, &integer)) return false;
    for (const char* key : {"deviceName", "trustedHost", "tempUnit", "bleAddr", "bleAddMac", "bleAddName", "bleRenName",
                           "vaneOnV", "vaneOnW", "vaneOffV", "vaneOffW"})
        if (cJSON_HasObjectItem(root, key) && !cJSON_IsString(cJSON_GetObjectItemCaseSensitive(root, key))) return false;
    for (const char* key : {"betaChannel", "bleEnabled", "autoSingle", "vaneSwitch", "powerMeter"})
        if (cJSON_HasObjectItem(root, key) && !cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(root, key))) return false;
    return true;
}
static bool webHalfDegrees(const cJSON* value, int16_t* out) {
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble)) return false;
    const double halves = value->valuedouble * 2;
    if (halves < INT16_MIN || halves > INT16_MAX || std::round(halves) != halves) return false;
    *out = static_cast<int16_t>(halves);
    return true;
}
static const char* webRangeCode(SetpointRange::Result result) {
    using SetpointRange::Result;
    switch (result) {
        case Result::Ok: return "ok";
        case Result::OutsideRange: return "outside_range";
        case Result::AwaitingBaseline: return "awaiting_baseline";
        case Result::Incompatible: return "incompatible";
        case Result::Unavailable: return "unavailable";
        case Result::StorageFailure: return "storage_failed";
        default: return "invalid";
    }
}
static const char* webRangeMessage(SetpointRange::Result result) {
    using SetpointRange::Result;
    switch (result) {
        case Result::OutsideRange: return "Temperature is outside the selected range";
        case Result::AwaitingBaseline: return "Waiting for the heat pump settings";
        case Result::Incompatible: return "Range is incompatible with the heat pump";
        case Result::Unavailable: return "Settings are unavailable";
        case Result::StorageFailure: return "Could not save settings";
        default: return "Check the range and temperature values";
    }
}
static void webRangeReply(const cJSON* root, SetpointRange::Result result, char* reply, size_t cap) {
    const cJSON* id = cJSON_GetObjectItemCaseSensitive(root, "requestId");
    char request[64] = "";
    if (cJSON_IsNumber(id) && std::isfinite(id->valuedouble) && id->valuedouble >= 0 &&
        id->valuedouble <= 9007199254740991.0 && std::floor(id->valuedouble) == id->valuedouble)
        snprintf(request, sizeof(request), ",\"requestId\":%.0f", id->valuedouble);
    if (result == SetpointRange::Result::Ok)
        snprintf(reply, cap, "{\"type\":\"rangeResult\"%s,\"ok\":true}", request);
    else
        snprintf(reply, cap, "{\"type\":\"rangeResult\"%s,\"ok\":false,\"code\":\"%s\",\"msg\":\"%s\"}",
                 request, webRangeCode(result), webRangeMessage(result));
}
static SetpointRange::Result webApplyRangeConfig(const char* text, char* reply, size_t cap) {
    using namespace SetpointRange;
    auto root = webParseObject(text);
    auto result = Result::Invalid;
    const auto view = SetpointControl::settingsView();
    auto next = view.saved;
    if (cJSON_HasObjectItem(root.get(), "heatThresh") || cJSON_HasObjectItem(root.get(), "coolThresh"))
        next.band = view.effectiveBand;
    bool edited = false;
    bool valid = root != nullptr && webConfigTypes(root.get());
    const cJSON* id = cJSON_GetObjectItemCaseSensitive(root.get(), "requestId");
    if (id && (!cJSON_IsNumber(id) || id->valuedouble < 0 || id->valuedouble > 9007199254740991.0 ||
               std::floor(id->valuedouble) != id->valuedouble)) valid = false;
    const char* modes[] = {"Heat", "Cool", "Auto"};
    for (int i = 0; valid && i < 3; ++i) {
        char key[32];
        snprintf(key, sizeof(key), "range%sSource", modes[i]);
        const auto* source = cJSON_GetObjectItemCaseSensitive(root.get(), key);
        snprintf(key, sizeof(key), "range%sMin", modes[i]);
        const auto* min = cJSON_GetObjectItemCaseSensitive(root.get(), key);
        snprintf(key, sizeof(key), "range%sMax", modes[i]);
        const auto* max = cJSON_GetObjectItemCaseSensitive(root.get(), key);
        if (!source && !min && !max) continue;
        edited = true;
        auto& preference = next.preferences.mode[i];
        if (source) {
            if (!cJSON_IsString(source)) { valid = false; break; }
            if (!strcmp(source->valuestring, "compatibility")) preference.selection = Selection::Compatibility;
            else if (!strcmp(source->valuestring, "automatic")) preference.selection = Selection::Automatic;
            else if (!strcmp(source->valuestring, "manual")) preference.selection = Selection::Manual;
            else { valid = false; break; }
        }
        if ((min == nullptr) != (max == nullptr)) { valid = false; break; }
        if (min && (!webHalfDegrees(min, &preference.manual.min2) ||
                    !webHalfDegrees(max, &preference.manual.max2) || preference.manual.min2 > preference.manual.max2)) {
            valid = false; break;
        }
        // Bounds imply a custom range, never a silent edit of an automatic profile.
        if (!source && min) preference.selection = Selection::Manual;
        if (preference.selection == Selection::Manual && (!min || !max)) { valid = false; break; }
    }
    for (const char* field : {"heatThresh", "coolThresh"}) {
        const auto* value = cJSON_GetObjectItemCaseSensitive(root.get(), field);
        if (!value) continue;
        edited = true;
        int16_t halves;
        if (!webHalfDegrees(value, &halves) || halves < 20 || halves > 62) { valid = false; break; }
        if (!strcmp(field, "heatThresh")) next.band.heat2 = halves;
        else next.band.cool2 = halves;
        next.autoOwnerUnit = false;
    }
    if (valid) result = edited ? SetpointControl::applySettings(next) : Result::Ok;
    // Stored now, applied at the next boot. A file without the key keeps the mode.
    bool autoSingle;
    if (result == Result::Ok && webGetBool(root.get(), "autoSingle", &autoSingle))
        result = SetpointControl::saveAutoSingle(autoSingle);
    webRangeReply(root.get(), result, reply, cap);
    return result;
}
// ── range-config:end

void WebUI::handleWsMessage(httpd_req_t *req, const char *msg) {
    auto parsed = webParseObject(msg);
    const cJSON* command = cJSON_GetObjectItemCaseSensitive(parsed.get(), "cmd");
    if (!parsed || !cJSON_IsString(command)) {
        char reply[256];
        webRangeReply(parsed.get(), SetpointRange::Result::Invalid, reply, sizeof(reply));
        sendWsText(httpd_req_to_sockfd(req), reply);
        return;
    }
    const char* cmd = command->valuestring;

    if (strcmp(cmd, "set") == 0) {
        // Decode the complete climate request before applying any part of it.
        SetpointControl::Command batch;
        bool invalid = false, boolVal;
        float floatVal;
        char strVal[16];
        if (cJSON_HasObjectItem(parsed.get(), "power")) {
            if (webGetBool(parsed.get(), "power", &boolVal)) batch.unit.power = boolVal;
            else invalid = true;
        }
        for (const char* key : {"target", "heatThresh", "coolThresh"}) {
            if (!cJSON_HasObjectItem(parsed.get(), key)) continue;
            const auto* value = cJSON_GetObjectItemCaseSensitive(parsed.get(), key);
            if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble)) { invalid = true; continue; }
            floatVal = static_cast<float>(value->valuedouble);
            if (!strcmp(key, "target")) batch.unit.targetTemp = floatVal;
            else if (!strcmp(key, "heatThresh")) batch.heatingThreshold = floatVal;
            else batch.coolingThreshold = floatVal;
        }
        for (const char* key : {"mode", "fan", "vane", "wideVane"}) {
            if (!cJSON_HasObjectItem(parsed.get(), key)) continue;
            if (!webGetString(parsed.get(), key, strVal, sizeof(strVal))) { invalid = true; continue; }
            if (!strcmp(key, "mode")) {
                if (strcmp(strVal, "heat") && strcmp(strVal, "cool") && strcmp(strVal, "dry") &&
                    strcmp(strVal, "fan") && strcmp(strVal, "auto")) invalid = true;
                else batch.unit.mode = strToMode(strVal);
            } else if (!strcmp(key, "fan")) batch.unit.fanSpeed = strToFan(strVal);
            else if (!strcmp(key, "vane")) batch.unit.vane = strToVane(strVal);
            else batch.unit.wideVane = strToWideVane(strVal);
        }
        const int fd = httpd_req_to_sockfd(req);
        const auto result = invalid ? SetpointRange::Result::Invalid : SetpointControl::submit(batch);
        if (result != SetpointRange::Result::Ok) {
            char reply[256];
            webRangeReply(parsed.get(), result, reply, sizeof(reply));
            _stateRev.fetch_add(1, std::memory_order_acq_rel);
            pushState(fd);
            sendWsText(fd, reply);
            return;
        }

        // Night gate: gather every field first, save once — the batching
        // idiom heatThresh/coolThresh use above. Offsets clamp to ±180 min
        // (beyond three hours "offset from twilight" stops being what the
        // control means). The explicit clear (both web-UI fields left empty;
        // presence-triggered like bleDelIdx below) is applied LAST so a
        // message carrying clear + coordinates deterministically clears.
        // Zero-init: the jsonGet* helpers only write on success and every read
        // below is guarded by its *Set flag, but GCC 14.2 on xtensa loses that
        // correlation once the helpers inline into std::clamp and trips
        // -Werror=maybe-uninitialized (riscv/c6 doesn't).
        float lat = 0, lon = 0;
        int duskOff = 0, dawnOff = 0, ceilPct = 0, nightLocClearVal = 0;
        bool latSet   = webGetFloat(parsed.get(), "nightLat", &lat);
        bool lonSet   = webGetFloat(parsed.get(), "nightLon", &lon);
        bool duskSet  = webGetInt(parsed.get(), "nightDuskOff", &duskOff);
        bool dawnSet  = webGetInt(parsed.get(), "nightDawnOff", &dawnOff);
        bool ceilSet  = webGetInt(parsed.get(), "nightCeil", &ceilPct);
        bool clearSet = webGetInt(parsed.get(), "nightLocClear", &nightLocClearVal);
        if (latSet || lonSet || duskSet || dawnSet || ceilSet || clearSet) {
            if (latSet)  settings.get().latitude  = std::clamp(lat, -90.0f, 90.0f);
            if (lonSet)  settings.get().longitude = std::clamp(lon, -180.0f, 180.0f);
            if (duskSet) settings.get().nightDuskOffMin = (int16_t)std::clamp(duskOff, -180, 180);
            if (dawnSet) settings.get().nightDawnOffMin = (int16_t)std::clamp(dawnOff, -180, 180);
            if (ceilSet) settings.get().nightCeilPct = (uint8_t)std::clamp(ceilPct, 5, 60);
            if (clearSet) {
                settings.get().latitude  = NAN;
                settings.get().longitude = NAN;
            }
            settings.save();
            LOG_INFO("Set night: lat=%.4f lon=%.4f dusk=%+d dawn=%+d%s",
                     settings.get().latitude, settings.get().longitude,
                     settings.get().nightDuskOffMin, settings.get().nightDawnOffMin,
                     clearSet ? " (location cleared)" : "");
        }

        // Bump revision and push directly to the caller synchronously before
        // any requestId ack, so stale in-flight 1 Hz pushes can never overwrite
        // this command's state.
        _stateRev.fetch_add(1, std::memory_order_acq_rel);
        pushState(fd);
        if (cJSON_HasObjectItem(parsed.get(), "requestId")) {
            char reply[256];
            webRangeReply(parsed.get(), result, reply, sizeof(reply));
            sendWsText(fd, reply);
        }

    } else if (strcmp(cmd, "config") == 0) {
        // Checked configuration: validate and persist the entire range/band first.
        const int fd = httpd_req_to_sockfd(req);
        char reply[256];
        const auto result = webApplyRangeConfig(msg, reply, sizeof(reply));
        if (result != SetpointRange::Result::Ok) {
            _stateRev.fetch_add(1, std::memory_order_acq_rel);
            pushState(fd);
            sendWsText(fd, reply);
            return;
        }
        // ── Configuration commands ───────────────────────────────────────
        bool changed = false;
        int intVal;

        if (webGetInt(parsed.get(), "logLevel", &intVal)) {
            if (intVal >= LOG_LEVEL_ERROR && intVal <= LOG_LEVEL_DEBUG) {
                settings.get().logLevel = (LogLevel)intVal;
                currentLogLevel = (LogLevel)intVal;
                logging_set_level((LogLevel)intVal);
                LOG_INFO("Config logLevel=%d", intVal);
                changed = true;
            }
        }

        if (webGetInt(parsed.get(), "pollInterval", &intVal)) {
            if (intVal >= 500 && intVal <= 30000) {
                settings.get().pollMs = (uint32_t)intVal;
                _ctrl->setUpdateInterval((uint32_t)intVal);
                LOG_INFO("Config pollInterval=%d", intVal);
                changed = true;
            }
        }

        // Keyed on presence, not on a successful parse, so a string or null
        // (a hand-edited settings file) is rejected and logged, not skipped.
        // The controller ignores the rate it already runs at, so the same
        // value from every Save Settings leaves a working link alone — and
        // re-saving retries a switch the UART refused.
        if (cJSON_HasObjectItem(parsed.get(), "cn105Baud")) {
            const uint32_t oldBaud = settings.get().cn105Baud;
            if (!webGetInt(parsed.get(), "cn105Baud", &intVal)) {
                LOG_WARN("Config cn105Baud rejected (not a number), keeping %lu",
                         (unsigned long)oldBaud);
            } else if (!cn105_baud_valid(intVal)) {
                LOG_WARN("Config cn105Baud=%d rejected (2400 or 9600 only), keeping %lu",
                         intVal, (unsigned long)oldBaud);
            } else {
                if ((uint32_t)intVal != oldBaud)
                    LOG_INFO("Config cn105Baud=%d (was %lu)", intVal, (unsigned long)oldBaud);
                settings.get().cn105Baud = (uint32_t)intVal;
                _ctrl->setBaudRate((uint32_t)intVal);
                changed = true;
            }
        }

        if (webGetInt(parsed.get(), "vaneConfig", &intVal)) {
            if (intVal >= 0 && intVal <= 2) {
                settings.get().vaneConfig = (uint8_t)intVal;
                LOG_INFO("Config vaneConfig=%d", intVal);
                changed = true;
            }
        }

        if (webGetInt(parsed.get(), "modeMask", &intVal)) {
            uint8_t m = mode_mask_sanitize((uint8_t)intVal);
            settings.get().modeMask = m;
            LOG_INFO("Config modeMask=0x%02X", m);
            changed = true;
        }

        // Vane Switch presets: one web-vocabulary string per axis. Keyed on
        // presence so a bad string in a hand-edited file is logged, not
        // skipped; a rejected axis leaves the stored preset as it was.
        {
            struct Axis { const char* key; uint8_t* field; bool wide; };
            const Axis axes[] = {
                {"vaneOnV",  &settings.get().vaneOn.vane,      false},
                {"vaneOnW",  &settings.get().vaneOn.wideVane,  true},
                {"vaneOffV", &settings.get().vaneOff.vane,     false},
                {"vaneOffW", &settings.get().vaneOff.wideVane, true},
            };
            // Staged on a copy: while the switch is enabled, an edit that would
            // make On equal Off is refused as a whole, the same rule as enable.
            const VanePreset wasOn = settings.get().vaneOn, wasOff = settings.get().vaneOff;
            bool edited = false;
            char strVal[8];
            for (const Axis& a : axes) {
                if (!cJSON_HasObjectItem(parsed.get(), a.key)) continue;
                uint8_t v;
                const bool ok = webGetString(parsed.get(), a.key, strVal, sizeof(strVal)) &&
                                (a.wide ? wide_vane_from_web_str(strVal, &v) : vane_from_web_str(strVal, &v));
                if (!ok) {
                    LOG_WARN("Config %s rejected (not a vane position), keeping %u", a.key, (unsigned)*a.field);
                    continue;
                }
                if (*a.field != v) LOG_INFO("Config %s=%s", a.key, strVal);
                *a.field = v;
                edited = true;
            }
            if (edited) {
                DeviceSettings& cfg = settings.get();
                if (cfg.vaneSwitch && !vane_switch_enable_allowed(cfg.vaneOn, cfg.vaneOff, cfg.vaneConfig)) {
                    LOG_WARN("Config vane preset rejected (On and Off would be equal while the switch is on)");
                    cfg.vaneOn = wasOn; cfg.vaneOff = wasOff;
                    sendWsText(httpd_req_to_sockfd(req),
                               "{\"type\":\"error\",\"msg\":\"Vane Switch: the On and Off presets must differ\"}");
                } else {
                    changed = true;
                }
            }
        }
        // HomeKit service visibility: HK_SVC_* bits, set = removed. Stored now,
        // built at the next boot. A value naming an unknown service is refused
        // whole, so a typo cannot hide something by accident.
        if (webGetInt(parsed.get(), "hkHidden", &intVal)) {
            if (intVal < 0 || (intVal & ~HK_SVC_ALL)) {
                LOG_WARN("Config hkHidden=%d rejected (unknown service bits), keeping 0x%02X",
                         intVal, (unsigned)settings.get().hkHidden);
            } else {
                if (settings.get().hkHidden != intVal) LOG_INFO("Config hkHidden=0x%02X", (unsigned)intVal);
                settings.get().hkHidden = (uint8_t)intVal;
                changed = true;
            }
        }

        // Power Meter service. Stored now, built at the next boot.
        bool powerMeterVal;
        if (webGetBool(parsed.get(), "powerMeter", &powerMeterVal)) {
            if (settings.get().powerMeter != powerMeterVal) LOG_INFO("Config powerMeter=%s", powerMeterVal ? "ON" : "OFF");
            settings.get().powerMeter = powerMeterVal;
            changed = true;
        }

        // The flag, after the presets so a file that sets both in one message
        // is judged on its own presets. Stored now, built at the next boot.
        bool vaneSwitchVal;
        if (webGetBool(parsed.get(), "vaneSwitch", &vaneSwitchVal)) {
            const DeviceSettings& cfg = settings.get();
            if (vaneSwitchVal && !vane_switch_enable_allowed(cfg.vaneOn, cfg.vaneOff, cfg.vaneConfig)) {
                LOG_WARN("Config vaneSwitch=ON rejected (On and Off presets are equal)");
                sendWsText(httpd_req_to_sockfd(req),
                           "{\"type\":\"error\",\"msg\":\"Vane Switch: the On and Off presets must differ\"}");
            } else {
                settings.get().vaneSwitch = vaneSwitchVal;
                LOG_INFO("Config vaneSwitch=%s", vaneSwitchVal ? "ON" : "OFF");
                changed = true;
            }
        }

        char unitVal[4];
        if (webGetString(parsed.get(), "tempUnit", unitVal, sizeof(unitVal))) {
            bool useF = (strcmp(unitVal, "F") == 0);
            settings.get().useFahrenheit = useF;
            LOG_INFO("Config tempUnit=%s", useF ? "F" : "C");
            changed = true;
        }

        // Board-independent, so deliberately outside any BLE_ENABLE block.
        bool betaVal;
        if (webGetBool(parsed.get(), "betaChannel", &betaVal)) {
            settings.get().betaChannel = betaVal;
            LOG_INFO("Config betaChannel=%s", betaVal ? "ON" : "OFF");
            changed = true;
        }

        // Rejected outright rather than trimmed: a name that isn't exactly the
        // one in the address bar would just lock the browser out anyway.
        char hostVal[sizeof(settings.get().trustedHost) + 1];
        if (webGetString(parsed.get(), "trustedHost", hostVal, sizeof(hostVal))) {
            if (!webTrustedHostValid(hostVal, sizeof(settings.get().trustedHost))) {
                LOG_WARN("Config trustedHost=%.64s rejected (not a bare hostname)", hostVal);
            } else {
                strcpy(settings.get().trustedHost, hostVal);
                LOG_INFO("Config trustedHost=%s", hostVal[0] ? hostVal : "(none)");
                changed = true;
            }
        }

        char nameVal[32];
        if (webGetString(parsed.get(), "deviceName", nameVal, sizeof(nameVal))) {
            // Trim leading whitespace
            char *start = nameVal;
            while (*start == ' ') start++;
            // Trim trailing whitespace
            char *end = start + strlen(start) - 1;
            while (end > start && *end == ' ') *end-- = '\0';
            // Empty after trim -> reset to default
            if (strlen(start) == 0) {
                start = (char *)BRAND_NAME;
            }
            strncpy(settings.get().deviceName, start, sizeof(settings.get().deviceName) - 1);
            settings.get().deviceName[sizeof(settings.get().deviceName) - 1] = '\0';
            LOG_INFO("Config deviceName=%s", settings.get().deviceName);
            changed = true;
        }

        bool roomChanged = false;
#ifdef BLE_ENABLE
        bool bleEnabledVal;
        if (webGetBool(parsed.get(), "bleEnabled", &bleEnabledVal)) {
            BleSensor::setBleEnabled(bleEnabledVal);
            LOG_INFO("Config bleEnabled=%s", bleEnabledVal ? "ON" : "OFF");
            roomChanged = true;
        }

        char bleAddrVal[18];
        if (webGetString(parsed.get(), "bleAddr", bleAddrVal, sizeof(bleAddrVal))) {
            BleSensor::setAddr(bleAddrVal);
            LOG_INFO("Config bleAddr=%s", bleAddrVal);
            roomChanged = true;
        }
#endif

        // roomStaleTimeoutS governs BOTH remote feeds (BLE + Link), so like
        // roomSource it's handled outside the BLE ifdef. Key name is legacy.
        int bleTimeoutVal;
        if (webGetInt(parsed.get(), "bleTimeout", &bleTimeoutVal)) {
            if (bleTimeoutVal >= 30 && bleTimeoutVal <= 3600) {
                settings.get().roomStaleTimeoutS = (uint16_t)bleTimeoutVal;
                LOG_INFO("Config bleTimeout=%ds", bleTimeoutVal);
                changed = true;  // saved + pushState() handled by the `changed` block below
                roomChanged = true;
            }
        }

        // roomSource is not BLE-specific (Internal/Link don't need BLE at
        // all) so it's validated and saved unconditionally, outside the
        // #ifdef above. Same acceptance test as h_room_sensor()
        // (espnow_link.cpp) so the dial and the web UI can't disagree —
        // RoomAvg::legacySrcSelectable() is that one test. It rejects
        // out-of-range values, Link with no sensing dial, and BLE with no
        // configured slot; any of those would silently leave the pump on its
        // internal sensor while the UI claimed otherwise.
        int roomSourceVal;
        if (webGetInt(parsed.get(), "roomSource", &roomSourceVal)) {
            if (roomSourceVal >= 0 && roomSourceVal <= UINT8_MAX &&
                RoomAvg::legacySrcSelectable((uint8_t)roomSourceVal)) {
                const uint8_t single = room_single_from_legacy((uint8_t)roomSourceVal);
                // Legacy enum command (kept for a cached pre-averaging UI):
                // an explicit pick is a single-mode selection. Link needs a
                // pin (see pinSoleLinkOrReject) before it can be saved.
                if (single != ROOM_MEMBER_LINK || pinSoleLinkOrReject("roomSource")) {
                    settings.get().roomMode   = 0;
                    settings.get().roomSingle = single;
                    settings.save();
                    roomChanged = true;
                    LOG_INFO("Config roomSource=%d", roomSourceVal);
                }
            }
        }

        // ── Blending model (averaging rework). Writes are echoed with ONE
        //    pushState at the end, on accept AND reject, same contract as
        //    roomSource: the UI paints optimistically and self-corrects.
        //    Saves coalesce the same way — one NVS commit per message. ──
        bool roomSave = false;   // an accepted room-model write needs a save

        int roomModeVal;
        if (webGetInt(parsed.get(), "roomMode", &roomModeVal)) {
            if (roomModeVal == 0 || roomModeVal == 1) {
                settings.get().roomMode = (uint8_t)roomModeVal;
                roomSave = true;
                LOG_INFO("Config roomMode=%d", roomModeVal);
            }
        }

        int roomSingleVal;
        if (webGetInt(parsed.get(), "roomSingle", &roomSingleVal)) {
            if (roomSingleVal >= 0 && roomSingleVal < ROOM_MEMBER_COUNT &&
                roomMemberAvailable(roomSingleVal) &&
                (roomSingleVal != ROOM_MEMBER_LINK || pinSoleLinkOrReject("roomSingle"))) {
                settings.get().roomSingle = (uint8_t)roomSingleVal;
                roomSave = true;
                LOG_INFO("Config roomSingle=%d", roomSingleVal);
            }
        }

        int roomMembersVal;
        if (webGetInt(parsed.get(), "roomMembers", &roomMembersVal)) {
            uint8_t m = (uint8_t)roomMembersVal & (uint8_t)((1u << ROOM_MEMBER_COUNT) - 1);
            // Strip bits with nothing behind them so a stray client can't
            // check a ghost member. Internal is stripped too: it is never a
            // blend member (see room_avg.cpp) and the UI offers no checkbox.
            for (int bit = 0; bit < ROOM_MEMBER_COUNT; bit++) {
                if (bit == ROOM_MEMBER_INTERNAL || !roomMemberAvailable(bit))
                    m &= (uint8_t)~(1u << bit);
            }
            settings.get().roomMembers = m;
            roomSave = true;
            LOG_INFO("Config roomMembers=0x%02X", m);
        }

        int roomOffIdx;
        if (webGetInt(parsed.get(), "roomOffIdx", &roomOffIdx)) {
            int v = 0;
            if (webGetInt(parsed.get(), "roomOffVal", &v) &&
                roomOffIdx >= 0 && roomOffIdx < ROOM_MEMBER_COUNT) {
                v = std::clamp(v, (int)-ROOM_OFFSET_MAX_TENTHS, (int)ROOM_OFFSET_MAX_TENTHS);
                settings.get().roomOffsets[roomOffIdx] = (int8_t)v;
                roomSave = true;
                LOG_INFO("Config roomOff[%d]=%d", roomOffIdx, v);
            }
        }

#ifdef BLE_ENABLE
        // The sensor-list commands save inside BleSensor (setSensor owns the
        // readings/scan side effects) — they only need the ack push here.
        char addMac[18];
        if (webGetString(parsed.get(), "bleAddMac", addMac, sizeof(addMac))) {
            // Re-adding a known MAC updates that sensor; otherwise take the
            // first free slot. Full list -> tell the client, nothing changes.
            int slot = -1;
            for (int i = ROOM_MAX_BLE_SENSORS - 1; i >= 0; i--) {
                if (!settings.get().bleSensors[i].addr[0]) slot = i;
                if (strcasecmp(settings.get().bleSensors[i].addr, addMac) == 0) { slot = i; break; }
            }
            if (slot < 0) {
                sendWsText(httpd_req_to_sockfd(req),
                           "{\"type\":\"error\",\"msg\":\"Sensor list is full\"}");
            } else {
                char addName[24] = "";
                webGetString(parsed.get(), "bleAddName", addName, sizeof(addName));
                char defName[24];
                snprintf(defName, sizeof(defName), "Sensor %d", slot + 1);
                bool keepStored = settings.get().bleSensors[slot].name[0] != '\0';
                BleSensor::setSensor(slot, addMac,
                                     addName[0] ? addName : (keepStored ? nullptr : defName));
                LOG_INFO("Config bleAdd slot=%d mac=%s", slot, addMac);
                BleSensor::stopDiscovery();   // a pick (or manual add) ends Add Sensor
                roomChanged = true;
            }
        }

        int delIdx;
        if (webGetInt(parsed.get(), "bleDelIdx", &delIdx)) {
            BleSensor::setSensor(delIdx, "", nullptr);
            LOG_INFO("Config bleDel slot=%d", delIdx);
            roomChanged = true;
        }

        int renIdx;
        if (webGetInt(parsed.get(), "bleRenIdx", &renIdx)) {
            char renName[24];
            if (webGetString(parsed.get(), "bleRenName", renName, sizeof(renName)) && renName[0])
                BleSensor::renameSensor(renIdx, renName);
        }
#endif

        if (roomSave) {
            settings.save();
            roomChanged = true;
        }
        if (changed) settings.save();
        // Bump stateRev after all NVS writes finish, then signal main's room
        // sync (so main's follow-up pushStateNow() stamps this new stateRev)
        // and send state directly to the caller BEFORE rangeResult.
        _stateRev.fetch_add(1, std::memory_order_acq_rel);
        if (roomChanged) _roomSyncRequested.store(true);
        pushState(fd);
        sendWsText(fd, reply);

    } else if (strcmp(cmd, "bleScan") == 0) {
#ifdef BLE_ENABLE
        if (!BleSensor::isBleEnabled()) {
            LOG_WARN("BLE scan rejected — BLE not enabled");
        } else if (!BleSensor::isDiscovering() || BleSensor::isDiscoveryStopping()) {
            _discoveryRequested.store(true); // start/reset pending results on main
            LOG_INFO("BLE discovery scan requested");
        }
        _stateRev.fetch_add(1, std::memory_order_acq_rel);
        pushState(httpd_req_to_sockfd(req));
#endif

    } else if (strcmp(cmd, "bleScanStop") == 0) {
#ifdef BLE_ENABLE
        // Cancel. A start still queued for main is dropped with it; the
        // session itself ends on main, which then pushes done to every client.
        _discoveryRequested.store(false);
        BleSensor::stopDiscovery();
        LOG_INFO("BLE discovery stop requested");
        _stateRev.fetch_add(1, std::memory_order_acq_rel);
        pushState(httpd_req_to_sockfd(req));
#endif

    } else if (strcmp(cmd, "wifi") == 0) {
        // ── WiFi credential update ──────────────────────────────────────
        const char *error = nullptr;
        if (!applyWifiCredentials(msg, &error)) {
            char errBuf[128];
            snprintf(errBuf, sizeof(errBuf), "{\"type\":\"error\",\"msg\":\"%s\"}", error);
            sendWsText(httpd_req_to_sockfd(req), errBuf);
            return;
        }
        sendWsText(httpd_req_to_sockfd(req), "{\"type\":\"wifiSaved\"}");

    } else if (strcmp(cmd, "diag") == 0) {
        // ── Device event history (About card / diagnostics copy) ────────
        // 24 events × ~75 B + counters — too big for a stack frame here.
        constexpr size_t DIAG_BUF = 2816;
        char *out = (char *)malloc(DIAG_BUF);
        if (!out) return;
        int n = snprintf(out, DIAG_BUF, "{\"type\":\"events\",");
        int m = eventlog_json(out + n, DIAG_BUF - n);
        if (m > 0 && n + m + 1 < (int)DIAG_BUF) {
            n += m;
            out[n++] = '}';
            out[n] = '\0';
            sendWsText(httpd_req_to_sockfd(req), out);
        }
        free(out);

    } else if (strcmp(cmd, "factoryReset") == 0) {
        // ── Full factory reset — wipes EVERYTHING in NVS ─────────────────
        // Settings, WiFi credentials, HomeKit pairings + setup code, dial
        // bonds, event history: all namespaces live in the default "nvs"
        // partition. Guarded by an explicit confirm string so a stray or
        // malformed frame can't wipe a unit.
        char confirmVal[8] = {0};
        jsonGetString(msg, "confirm", confirmVal, sizeof(confirmVal));
        if (strcmp(confirmVal, "ERASE") != 0) {
            sendWsText(httpd_req_to_sockfd(req),
                       "{\"type\":\"error\",\"msg\":\"Factory reset not confirmed\"}");
            return;
        }
        LOG_WARN("FACTORY RESET — erasing all NVS and restarting");
        sendWsText(httpd_req_to_sockfd(req),
                   "{\"type\":\"info\",\"msg\":\"Factory reset — erasing all settings and restarting...\"}");
        vTaskDelay(pdMS_TO_TICKS(300));   // let the frame flush
        // The erase owner latches the normal-writer guard before erasing.
        // It restores only the unit's Serin Link identity, so dials that
        // pinned it can pair again, then leaves NVS deinitialized.
        espnow_factory_erase_nvs();
        esp_restart();

    } else if (strcmp(cmd, "restart") == 0) {
        if (!webConfirmed(msg, "RESTART")) {
            sendWsText(httpd_req_to_sockfd(req),
                       "{\"type\":\"error\",\"msg\":\"Restart not confirmed\"}");
            return;
        }
        LOG_INFO("Restart requested");
        sendWsText(httpd_req_to_sockfd(req), "{\"type\":\"info\",\"msg\":\"Restarting...\"}");
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();

    } else if (strcmp(cmd, "hkReset") == 0) {
        if (!webConfirmed(msg, "RESET")) {
            sendWsText(httpd_req_to_sockfd(req),
                       "{\"type\":\"error\",\"msg\":\"HomeKit reset not confirmed\"}");
            return;
        }
        LOG_WARN("HomeKit pairing reset requested");
        eventlog_append(EV_HK_RESET);
        if (homekit_reset_pairings()) {
            // Success path reboots shortly after (SDK behavior)
            sendWsText(httpd_req_to_sockfd(req), "{\"type\":\"info\",\"msg\":\"Removing HomeKit pairings...\"}");
        } else {
            sendWsText(httpd_req_to_sockfd(req),
                       "{\"type\":\"error\",\"msg\":\"HomeKit is not running - nothing to reset\"}");
        }

    } else if (strcmp(cmd, "wifiForget") == 0) {
        // ── Erase stored WiFi credentials, reboot into the setup AP ──────
        // Gated by a typed confirm string like factoryReset: with no LAN
        // authentication, a single forged frame must not be able to drop the
        // unit off the network.
        if (!webConfirmed(msg, "FORGET")) {
            sendWsText(httpd_req_to_sockfd(req),
                       "{\"type\":\"error\",\"msg\":\"Wi-Fi forget not confirmed\"}");
            return;
        }
        LOG_WARN("WiFi credential erase requested");
        eventlog_append(EV_WIFI_CREDS_CHANGED, 1);   // code 1 = erased
        sendWsText(httpd_req_to_sockfd(req), "{\"type\":\"wifiForgotten\"}");
        vTaskDelay(pdMS_TO_TICKS(300));   // let the frame flush before we go
        WifiManager::eraseCredentials();
        esp_restart();

    } else if (strcmp(cmd, "forgetRemote") == 0) {
        if (!webConfirmed(msg, "FORGET")) {
            sendWsText(httpd_req_to_sockfd(req),
                       "{\"type\":\"error\",\"msg\":\"Remote forget not confirmed\"}");
            return;
        }
        LOG_WARN("ESP-NOW remote forget requested");
        sendWsText(httpd_req_to_sockfd(req), "{\"type\":\"info\",\"msg\":\"Forgetting remote...\"}");
        espnow_forget_and_restart();

    } else if (strcmp(cmd, "forgetDial") == 0) {
        // One bonded dial, by MAC: the others stay paired and nothing
        // restarts. 24 B so an over-long value fails the 17-char MAC parse
        // instead of being truncated into one.
        char macStr[24] = "";
        uint8_t mac[6];
        if (!espnowLink.isStarted()) {
            sendWsText(httpd_req_to_sockfd(req),
                       "{\"type\":\"error\",\"msg\":\"Serin Link is not running on this unit\"}");
            return;
        }
        if (!jsonGetString(msg, "mac", macStr, sizeof(macStr)) ||
            !mac_from_str(macStr, mac) || !espnowLink.forgetDial(mac)) {
            sendWsText(httpd_req_to_sockfd(req),
                       "{\"type\":\"error\",\"msg\":\"That Link is not paired to this unit\"}");
            return;
        }
        LOG_WARN("Serin Link forget requested for %s", macStr);
        sendWsText(httpd_req_to_sockfd(req), "{\"type\":\"info\",\"msg\":\"Forgetting Link...\"}");

    } else if (strcmp(cmd, "pairRemote") == 0) {
        LOG_INFO("ESP-NOW pairing window requested");
        espnowLink.startPairing();
        sendWsText(httpd_req_to_sockfd(req),
                   "{\"type\":\"info\",\"msg\":\"Listening for a remote...\"}");

    } else if (strcmp(cmd, "pairCancel") == 0) {
        LOG_INFO("ESP-NOW pairing cancelled");
        espnowLink.cancelPairing();
        sendWsText(httpd_req_to_sockfd(req),
                   "{\"type\":\"info\",\"msg\":\"Pairing cancelled\"}");

    } else {
        LOG_WARN("Unknown command: %s", cmd);
    }
}

// ══════════════════════════════════════════════════════════════════════════════
// Send text to WebSocket client
// ══════════════════════════════════════════════════════════════════════════════

void WebUI::sendWsText(int fd, const char *text) {
    // Command/device-info replies originate on httpd, including replies that
    // must flush before their handler reboots. Never queue these behind it.
    _ws.sendText(fd, text);
}

bool WebUI::broadcastWs(const char *text, WebWsTransport::Kind kind) {
    return _ws.publish(text, kind);
}

// ══════════════════════════════════════════════════════════════════════════════
// Push full state JSON to all connected WebSocket clients
// ══════════════════════════════════════════════════════════════════════════════

// jsonAppend, plus `*want`: what the text appended so far would have measured
// with an unlimited buffer. jsonAppend stops advancing `*pos` once the buffer
// is full, so every field appended after the first one that overflowed goes
// uncounted — a size read off `*pos` under-reports, and a buffer resized to it
// would still truncate. The sizing-only vsnprintf runs only while the buffer
// is already full, so a frame that fits pays nothing for the tally.
static void stateAppend(char *buf, size_t cap, int *pos, int *want,
                        const char *fmt, ...) {
    const bool room = (*pos >= 0 && (size_t)*pos < cap);
    va_list args;
    va_start(args, fmt);
    int w = room ? vsnprintf(buf + *pos, cap - (size_t)*pos, fmt, args)
                 : vsnprintf(nullptr, 0, fmt, args);
    va_end(args);
    if (w < 0) {                    // encoding error — mark truncated, count nothing
        if (room) *pos = (int)cap;
        return;
    }
    if (room) *pos += w;            // may pass cap, so truncation stays detectable
    *want += w;
}

// ── range-state:start
static void webAppendRangeState(char* buf, size_t cap, int* n, int* want) {
    using namespace SetpointRange;
    const auto view = SetpointControl::settingsView();
    const auto& snapshot = view.ranges;
    const auto& saved = view.saved;
    const auto& status = view.status;
    const auto& detected = view.reference;
    const char* modes[] = {"heat", "cool", "auto"};
    const char* selections[] = {"compatibility", "automatic", "manual"};
    const char* sources[] = {"compatibility", "fresh", "cached", "fallback", "manual"};
    const char* availability[] = {"ready", "awaiting_baseline", "incompatible"};
    const char* conditions[] = {"satisfied", "pending", "refused", "incompatible"};
    stateAppend(buf, cap, n, want, ",\"setpointRanges\":{\"generation\":%lu,\"ftabId\":%u,\"step\":%.1f",
                (unsigned long)snapshot.generation, snapshot.ftabId, snapshot.advertisedStep2 / 2.f);
    for (int i = 0; i < 3; ++i) {
        const auto& mode = snapshot.mode[i];
        const auto& preference = saved.preferences.mode[i];
        stateAppend(buf, cap, n, want,
                    ",\"%s\":{\"min\":%.1f,\"max\":%.1f,\"step\":%.1f,\"source\":\"%s\",\"availability\":\"%s\","
                    "\"selection\":\"%s\",\"manualMin\":%.1f,\"manualMax\":%.1f,\"reference\":",
                    modes[i], mode.range.min2 / 2.f, mode.range.max2 / 2.f, mode.step2 / 2.f,
                    sources[static_cast<int>(mode.source)], availability[static_cast<int>(mode.availability)],
                    selections[static_cast<int>(preference.selection)], preference.manual.min2 / 2.f, preference.manual.max2 / 2.f);
        const bool live = detected.freshMask & (1 << i);
        if (live || (detected.validMask & (1 << i)))
            stateAppend(buf, cap, n, want, "{\"min\":%.1f,\"max\":%.1f,\"source\":\"%s\"}",
                        detected.mode[i].min2 / 2.f, detected.mode[i].max2 / 2.f, live ? "fresh" : "cached");
        else stateAppend(buf, cap, n, want, "null");
        stateAppend(buf, cap, n, want, "}");
    }
    stateAppend(buf, cap, n, want, "},\"rangeCondition\":\"%s\",\"targetReadable\":%s",
                conditions[static_cast<int>(status.condition)], status.targetReadable ? "true" : "false");
    // Live thresholds and saved export intent share the same policy observation.
    // Keep them in this rollback section so export never combines generations.
    stateAppend(buf, cap, n, want, ",\"heatThresh\":%.1f,\"coolThresh\":%.1f,\"autoUnit\":%s",
                view.effectiveBand.heat2 / 2.f, view.effectiveBand.cool2 / 2.f,
                saved.autoOwnerUnit ? "true" : "false");
    stateAppend(buf, cap, n, want, ",\"savedHeatThresh\":%.1f,\"savedCoolThresh\":%.1f",
                saved.band.heat2 / 2.f, saved.band.cool2 / 2.f);
    // Saved and boot-latched Auto setpoint mode; they differ until a restart.
    stateAppend(buf, cap, n, want, ",\"autoSingle\":%s,\"autoSingleBoot\":%s",
                settings.get().autoSingleSetpoint ? "true" : "false",
                settings.autoSingleBoot() ? "true" : "false");
    for (int i = 0; i < 2; ++i) {
        const float value = i ? status.desiredC : status.actualC;
        const char* field = i ? "desiredTarget" : "actualTarget";
        if (std::isfinite(value)) stateAppend(buf, cap, n, want, ",\"%s\":%.1f", field, value);
        else stateAppend(buf, cap, n, want, ",\"%s\":null", field);
    }
}
// ── range-state:end

void WebUI::pushState(int directFd) {
    if (directFd < 0 && !_ws.hasClients()) return; // main never reads httpd session storage

    // Sample stateRev before reading settings/state: any main-task snapshot
    // racing an httpd write that hasn't bumped _stateRev yet carries an older
    // revision, so browsers reject it once the direct post-write frame arrives.
    const uint32_t stateRev = _stateRev.load(std::memory_order_acquire);
    const CN105State st = _ctrl->getEffectiveState();
    const DeviceSettings &cfg = settings.get();

    char escName[65];
    jsonEscape(cfg.deviceName, escName, sizeof(escName));

    unsigned long wifiUptimeSec = wifiRecovery.getWifiUptimeSeconds();

    /* Cached copy (refreshed on credential change/reconnect) — getSSID() is an
     * esp_wifi_get_config() struct copy, too heavy for a 1 Hz push. */
    char ssid[33] = "";
    wifiRecovery.getCachedSSID(ssid, sizeof(ssid));
    char escSsid[65];
    jsonEscape(ssid, escSsid, sizeof(escSsid));

    // Heap, not stack: the averaging rework (per-sensor list + blend status)
    // outgrew what pushState may burn on the httpd task's stack.
    //
    // bufSz is derived, not guessed. Worst case over today's fields, taking
    // every escaped string at the length jsonEscape can actually emit
    // (dstLen - 2): header 497 (31-char deviceName + 32-char SSID, both fully
    // escaped, plus stateRev + roomMembers) + 58 outsideTemp/errorCode/runtime
    // + 34 powerW/energyKwh + 183 heap/health + 108 night gate + 387 remote/dial
    // (escaped model + fw) + 304 remoteDials (four bonded dials) + 512
    // config + HomeKit (setup code + URI) + 195 room/Link + 215 blend +
    // roomOffs + 278 legacy BLE + 928 for four bleSensors[] entries with
    // 48-char escaped names + 1 closing brace = 3700 B. The complete ranges,
    // saved preferences/band/owner, Auto setpoint mode, three detection
    // references and target status add at most 1186 B (bounded enum strings
    // and half-degree endpoints). 3700 + 1186 = 4886 B; 5120 leaves 234 B of
    // headroom. Whole sections still roll back atomically if future fields
    // exceed that budget.
    constexpr size_t bufSz = 5120;
    // Tail the sections can never eat, so the closing brace (and the
    // truncation marker) always fit however full the body ran.
    constexpr size_t allocSz = bufSz + 16;
    char *buf = (char *)malloc(allocSz);
    if (!buf) return;
    int n = snprintf(buf, bufSz,
        "{\"type\":\"state\""
        ",\"stateRev\":%lu"
        ",\"power\":%s"
        ",\"mode\":\"%s\""
        ",\"target\":%.1f"
        ",\"room\":%.1f"
        ",\"fan\":\"%s\""
        ",\"vane\":\"%s\""
        ",\"wideVane\":\"%s\""
        ",\"operating\":%s"
        ",\"compressorHz\":%u"
        ",\"connected\":%s"
        ",\"uptime\":%lu"
        ",\"rssi\":%d"
        ",\"wifiUptime\":%lu"
        ",\"subMode\":\"%s\""
        ",\"stage\":\"%s\""
        ",\"autoSubMode\":\"%s\""
        ",\"deviceName\":\"%s\""
        ",\"ssid\":\"%s\""
        // Header, not the blend section below: each sensor row's editor
        // read-modify-writes roomMembers, so a frame that dropped it would
        // have the browser toggle a bit into a map it can no longer see.
        ",\"roomMembers\":%u",
        (unsigned long)stateRev,
        st.power ? "true" : "false",
        modeToWebStr(st.mode),
        st.targetTemp,
        st.roomTemp,
        fanToWebStr(st.fanSpeed),
        vaneToWebStr(st.vane),
        wideVaneToWebStr(st.wideVane),
        st.operating ? "true" : "false",
        st.compressorHz,
        _ctrl->isConnected() ? "true" : "false",
        (unsigned long)(uptime_ms() / 1000),
        (int)WifiManager::getRSSI(),
        wifiUptimeSec,
        subModeToWebStr(st.subMode),
        stageToWebStr(st.stage),
        autoSubModeToWebStr(st.autoSubMode),
        escName,
        escSsid,
        (unsigned)cfg.roomMembers
    );

    // The header is fixed-bounded (475 B worst case, see bufSz), so it cannot
    // overflow; a later field that broke that would leave it cut mid-value,
    // which is not something to hand a browser.
    if (n >= (int)bufSz) {
        LOG_WARN("pushState header overflow (%d >= %zu), skipping send", n, bufSz);
        free(buf);
        return;
    }

    // Everything below is built in sections, committed one at a time. An
    // overflowing frame used to be dropped ENTIRELY and silently — the UI
    // froze on a live WebSocket with only a WARN in the 12-line log ring — so
    // now the section that doesn't fit is rolled back whole (never half a
    // field) and the rest still ships as valid JSON.
    int kept = n;      // end of the last section that fit
    int dropped = 0;   // sections rolled back from this frame
    int want = n;      // length this frame would have taken with nothing dropped
    auto section = [&]() {
        if (n < (int)bufSz) { kept = n; return; }
        n = kept;
        dropped++;
    };

    // Keep the complete profile and its truthful status in one rollback section.
    webAppendRangeState(buf, bufSz, &n, &want);
    section();

    if (st.outsideTempValid) {
        stateAppend(buf, bufSz, &n, &want, ",\"outsideTemp\":%.1f", st.outsideTemp);
    } else {
        stateAppend(buf, bufSz, &n, &want, ",\"outsideTemp\":null");
    }
    section();

    // Error code
    if (st.hasError) {
        stateAppend(buf, bufSz, &n, &want, ",\"errorCode\":%u", st.errorCode);
    } else {
        stateAppend(buf, bufSz, &n, &want, ",\"errorCode\":null");
    }
    section();

    // Runtime hours
    if (st.runtimeValid) {
        stateAppend(buf, bufSz, &n, &want, ",\"runtime\":%.1f", st.runtimeHours);
    } else {
        stateAppend(buf, bufSz, &n, &want, ",\"runtime\":null");
    }
    section();

    // Input power (W) and lifetime energy (kWh), from the 0x06 status reply.
    // null on units that never report either (see CN105State::meterValid).
    if (st.meterValid) {
        stateAppend(buf, bufSz, &n, &want, ",\"powerW\":%u,\"energyKwh\":%.1f",
                    (unsigned)st.inputPowerW, st.energyKwh);
    } else {
        stateAppend(buf, bufSz, &n, &want, ",\"powerW\":null,\"energyKwh\":null");
    }
    section();

    // Heap + reboot/connectivity health. resetReason/crashCount make a silent
    // field reboot classifiable over the network (the boot banner scrolls out
    // of the 12-line log ring before a client can reconnect); wifiDrops/
    // cn105Drops/epoch add connectivity health (epoch 0 = wall clock not
    // SNTP-synced yet).
    stateAppend(buf, bufSz, &n, &want,
        ",\"heapFree\":%lu"
        ",\"heapMin\":%lu"
        ",\"heapBlock\":%lu"
        ",\"resetReason\":\"%s\""
        ",\"crashCount\":%lu"
        ",\"wifiDrops\":%lu"
        ",\"cn105Drops\":%lu"
        ",\"epoch\":%lu",
        (unsigned long)esp_get_free_heap_size(),
        (unsigned long)heap_caps_get_minimum_free_size(MALLOC_CAP_DEFAULT),
        (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT),
        resetReasonStr(esp_reset_reason()),
        (unsigned long)appCrashCount(),
        (unsigned long)WifiManager::getDisconnectCount(),
        (unsigned long)eventlog_session_count(EV_CN105_LOST),
        (unsigned long)time_sync_epoch()
    );
    section();

    // Night gate location. NAN (unset) must serialize as JSON null, never
    // the literal "nan" — pre-format into buffers so the format string can
    // stay a plain %s either way.
    {
        // NAN serializes as null — same conditional-append shape as
        // outsideTemp/errorCode above.
        if (std::isnan(cfg.latitude))  stateAppend(buf, bufSz, &n, &want, ",\"nightLat\":null");
        else                           stateAppend(buf, bufSz, &n, &want, ",\"nightLat\":%.4f", cfg.latitude);
        if (std::isnan(cfg.longitude)) stateAppend(buf, bufSz, &n, &want, ",\"nightLon\":null");
        else                           stateAppend(buf, bufSz, &n, &want, ",\"nightLon\":%.4f", cfg.longitude);
        stateAppend(buf, bufSz, &n, &want, ",\"nightDuskOff\":%d,\"nightDawnOff\":%d,\"nightCeil\":%d",
                   (int)cfg.nightDuskOffMin, (int)cfg.nightDawnOffMin,
                   (int)cfg.nightCeilPct);
    }
    section();

    // ── ESP-NOW remote (Dial) status ──────────────────────────────────────
    {
        uint8_t rm[6]; espnowLink.getPeerMac(rm);
        char macStr[18];
        snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
                 rm[0],rm[1],rm[2],rm[3],rm[4],rm[5]);
        stateAppend(buf, bufSz, &n, &want,
            ",\"remoteBonded\":%s,\"remoteLive\":%s,\"remoteMac\":\"%s\""
            ",\"remotePairing\":%s,\"remotePairSecs\":%d,\"remotePairResult\":\"%s\"",
            espnowLink.isBonded() ? "true" : "false",
            espnowLink.isPeerLive() ? "true" : "false",
            espnowLink.isBonded() ? macStr : "",
            espnowLink.pairingActive() ? "true" : "false",
            espnowLink.pairingSecondsLeft(),
            espnowLink.pairResult());

        // Every bonded dial, for the card's per-dial Forget list; t is that
        // dial's own fresh reading. Worst case 304 B: 17 B framing + 71 B for
        // the first entry + 3 x 72 B ("false", seen at full %ld width, t at
        // its 7-char buffer limit).
        LinkSensor::Reading rd[SL2_MAX_DIALS];
        const int nr = LinkSensor::readings(rd);
        stateAppend(buf, bufSz, &n, &want, ",\"remoteDials\":[");
        EspnowDialRow row;
        for (int i = 0; espnowLink.bondedDial(i, row); i++) {
            char t[8] = "null";
            for (int j = 0; j < nr; j++)
                if (memcmp(rd[j].mac, row.mac, 6) == 0 && rd[j].fresh &&
                    !std::isnan(rd[j].temperature))
                    snprintf(t, sizeof(t), "%.2f", rd[j].temperature);
            stateAppend(buf, bufSz, &n, &want,
                "%s{\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"live\":%s,\"seen\":%ld,\"t\":%s}",
                i ? "," : "", row.mac[0], row.mac[1], row.mac[2], row.mac[3],
                row.mac[4], row.mac[5], row.live ? "true" : "false",
                (long)row.lastSeenSec, t);
        }
        stateAppend(buf, bufSz, &n, &want, "]");

        EspnowDialDetail dd;
        if (espnowLink.getDialDetail(dd)) {
            // remoteCertState: sl2_cert_state_t — 0 NONE (unprovisioned dial,
            // the common home-built case) / 1 PRESENT / 2 INVALID / 3 OK.
            stateAppend(buf, bufSz, &n, &want,
                ",\"remoteLastSeen\":%ld,\"remoteSyncing\":%s,\"remoteCertState\":%u",
                (long)dd.lastSeenSec, dd.syncing ? "true" : "false",
                (unsigned)dd.certState);
            if (dd.rssi != 0)
                stateAppend(buf, bufSz, &n, &want, ",\"remoteRssi\":%d", dd.rssi);
            if (dd.haveInfo && dd.model[0]) {
                char escModel[64], escFw[48];
                jsonEscape(dd.model, escModel, sizeof(escModel));
                jsonEscape(dd.fw, escFw, sizeof(escFw));
                stateAppend(buf, bufSz, &n, &want,
                    ",\"remoteModel\":\"%s\",\"remoteFw\":\"%s\"", escModel, escFw);
            }
        }
    }
    section();

    // Before HomeKit has started, its fields are placeholders — neutralize
    // them here so clients don't need started-ness special cases: boot mask
    // mirrors the current mask (nothing pending a restart), setup code/URI
    // are empty. hkReady itself still drives the panel's placeholder state.
    bool hkReady = homekit_is_started();
    int hkControllers = homekit_get_controller_count();
    char escHost[sizeof(cfg.trustedHost) * 2];
    jsonEscape(cfg.trustedHost, escHost, sizeof(escHost));

    stateAppend(buf, bufSz, &n, &want,
        ",\"logLevel\":%d"
        ",\"pollInterval\":%lu"
        ",\"cn105Baud\":%lu"
        ",\"tempUnit\":\"%s\""
        ",\"betaChannel\":%s"
        ",\"vaneConfig\":%d"
        ",\"vaneSwitch\":%s"
        ",\"vaneSwitchBoot\":%s"
        ",\"hkHidden\":%d,\"hkHiddenBoot\":%d"
        ",\"powerMeter\":%s,\"powerMeterBoot\":%s"
        ",\"vaneOnV\":\"%s\",\"vaneOnW\":\"%s\""
        ",\"vaneOffV\":\"%s\",\"vaneOffW\":\"%s\""
        ",\"modeMask\":%d"
        ",\"modeMaskBoot\":%d"
        ",\"trustedHost\":\"%s\""
        ",\"hkReady\":%s"
        ",\"hkPaired\":%s"
        ",\"hkControllers\":%d"
        ",\"hkStatus\":\"%s\""
        ",\"hkSetupCode\":\"%s\""
        ",\"hkSetupURI\":\"%s\"",
        (int)cfg.logLevel,
        (unsigned long)cfg.pollMs,
        (unsigned long)cfg.cn105Baud,
        cfg.useFahrenheit ? "F" : "C",
        cfg.betaChannel ? "true" : "false",
        (int)cfg.vaneConfig,
        cfg.vaneSwitch ? "true" : "false",
        // Before HomeKit starts, mirror the saved flag (nothing pending);
        // after, what was actually built this boot.
        (hkReady ? homekit_get_boot_vane_switch()
                 : vane_switch_service_wanted(cfg.vaneSwitch, cfg.vaneConfig)) ? "true" : "false",
        (int)cfg.hkHidden,
        (int)(hkReady ? homekit_get_boot_hidden() : cfg.hkHidden),
        cfg.powerMeter ? "true" : "false",
        (hkReady ? homekit_get_boot_power_meter() : cfg.powerMeter) ? "true" : "false",
        vane_to_web_str(cfg.vaneOn.vane), wide_vane_to_web_str(cfg.vaneOn.wideVane),
        vane_to_web_str(cfg.vaneOff.vane), wide_vane_to_web_str(cfg.vaneOff.wideVane),
        (int)cfg.modeMask,
        (int)(hkReady ? homekit_get_boot_mode_mask() : cfg.modeMask),
        escHost,
        hkReady ? "true" : "false",
        (cfg.homekitPaired || hkControllers > 0) ? "true" : "false",
        hkControllers,
        homekit_get_status_string(),
        webHkSetupValue(hkReady, hkControllers, homekit_get_setup_code(), cfg.homekitPaired),
        webHkSetupValue(hkReady, hkControllers, homekit_get_setup_payload(), cfg.homekitPaired)
    );
    section();

    {
        // Room source + Serin Link sensor — deliberately OUTSIDE the
        // BLE_ENABLE block: Internal/Link need no BLE, and a BLE-disabled
        // build must still render the Room Sensor card (Heat Pump + Serin
        // Link rows). roomSource/roomStatus are the same values Task 14's
        // INFO TLV sends the dial, so web and dial can't disagree.
        // "bleTimeout" keeps its legacy key — it now governs both feeds,
        // but renaming would break exported settings files.
        float linkT = LinkSensor::temperature();
        float linkH = LinkSensor::humidity();
        uint32_t linkAge = LinkSensor::lastUpdateAge();
        if (linkAge == UINT32_MAX) linkAge = 0;
        char linkTStr[8] = "null", linkHStr[8] = "null";
        if (!std::isnan(linkT)) snprintf(linkTStr, sizeof(linkTStr), "%.2f", linkT);
        if (!std::isnan(linkH)) snprintf(linkHStr, sizeof(linkHStr), "%.0f", linkH);

        stateAppend(buf, bufSz, &n, &want,
            ",\"roomSource\":%d"
            ",\"roomStatus\":%d"
            ",\"bleTimeout\":%u"
            ",\"hasLinkSensor\":%s"
            ",\"linkTemp\":%s"
            ",\"linkHumidity\":%s"
            ",\"linkActive\":%s"
            ",\"linkStale\":%s"
            ",\"linkStaleMs\":%lu",
            (int)settings.get().roomSource,
            (int)espnowLink.roomSourceStatus(),
            (unsigned int)settings.get().roomStaleTimeoutS,
            LinkSensor::hasSensor() ? "true" : "false",
            linkTStr,
            linkHStr,
            LinkSensor::isActive() ? "true" : "false",
            LinkSensor::isStale() ? "true" : "false",
            (unsigned long)linkAge);
    }
    section();

    {
        // Blending model + last blend pass. Everything the card needs to
        // render modes/exclusions/banners rides here — no client inference.
        // roomMembers is the exception, up in the header, because it is the
        // one field the UI writes back bit by bit.
        const RoomAvg::Status av = RoomAvg::status();
        char effStr[8] = "null";
        if (!std::isnan(av.effective)) snprintf(effStr, sizeof(effStr), "%.2f", av.effective);
        stateAppend(buf, bufSz, &n, &want,
            ",\"roomMode\":%u"
            ",\"roomSingle\":%u"
            ",\"avgFeeding\":%s"
            ",\"avgFallback\":%s"
            ",\"effTemp\":%s"
            ",\"spread\":%.2f"
            ",\"effAge\":%lu"
            ",\"contrib\":%u"
            ",\"exclStale\":%u"
            ",\"exclOff\":%u",
            (unsigned)cfg.roomMode,
            (unsigned)cfg.roomSingle,
            av.feeding ? "true" : "false",
            av.fallback ? "true" : "false",
            effStr,
            av.spread,
            (unsigned long)(av.effAgeMs == UINT32_MAX ? 0 : av.effAgeMs),
            (unsigned)av.contributors,
            (unsigned)av.exclStale,
            (unsigned)av.exclOff);
        stateAppend(buf, bufSz, &n, &want, ",\"roomOffs\":[");
        for (int i = 0; i < ROOM_MEMBER_COUNT; i++)
            stateAppend(buf, bufSz, &n, &want, "%s%d", i ? "," : "", (int)cfg.roomOffsets[i]);
        stateAppend(buf, bufSz, &n, &want, "]");
    }
    section();

#ifdef BLE_ENABLE
    {
        // Legacy flat slot-0 fields, duplicated by bleSensors[0] below. Kept
        // deliberately: a cached pre-averaging index.html renders from these
        // after an OTA (same compat window as the roomSource command), and
        // the diagnostics copy embeds bleAddr. Drop once that window closes.
        float bleT = BleSensor::temperature();
        float bleH = BleSensor::humidity();
        int8_t bleB = BleSensor::battery();
        uint32_t staleMs = BleSensor::lastUpdateAge();
        if (staleMs == UINT32_MAX) staleMs = 0;

        char bleTStr[8] = "null", bleHStr[8] = "null";
        if (!std::isnan(bleT)) snprintf(bleTStr, sizeof(bleTStr), "%.2f", bleT);
        if (!std::isnan(bleH)) snprintf(bleHStr, sizeof(bleHStr), "%.0f", bleH);

        const char* sType = BleSensor::sensorType();

        stateAppend(buf, bufSz, &n, &want,
            ",\"bleEnabled\":%s"
            ",\"bleTemp\":%s"
            ",\"bleHumidity\":%s"
            ",\"bleBattery\":%d"
            ",\"bleRssi\":%d"
            ",\"bleActive\":%s"
            ",\"bleStale\":%s"
            ",\"bleReverted\":%s"
            ",\"bleStaleMs\":%lu"
            ",\"bleAddr\":\"%s\""
            ",\"bleBattLow\":%s"
            ",\"bleDiscovering\":%s"
            ",\"bleScanSec\":%lu"
            ",\"bleSensorType\":%s%s%s",
            BleSensor::isBleEnabled() ? "true" : "false",
            bleTStr,
            bleHStr,
            (int)bleB,
            BleSensor::rssi(),
            BleSensor::isActive() ? "true" : "false",
            BleSensor::isStale() ? "true" : "false",
            BleSensor::isReverted() ? "true" : "false",
            (unsigned long)staleMs,
            BleSensor::getAddr(),
            (bleB >= 0 && bleB <= BLE_BATT_LOW_PCT) ? "true" : "false",
            ((BleSensor::isDiscovering() && !BleSensor::isDiscoveryStopping()) || _discoveryRequested.load()) ? "true" : "false",
            (unsigned long)(BleSensor::discoveryElapsedMs() / 1000),
            sType ? "\"" : "", sType ? sType : "null", sType ? "\"" : ""
        );
    }
    section();

    {
        // Named sensor list — one entry per configured slot, slot index
        // included so member bits and offsets line up client-side.
        stateAppend(buf, bufSz, &n, &want, ",\"bleSensors\":[");
        bool first = true;
        for (int i = 0; i < ROOM_MAX_BLE_SENSORS; i++) {
            if (!BleSensor::isConfigured(i)) continue;
            float t = BleSensor::temperature(i);
            float h = BleSensor::humidity(i);
            uint32_t age = BleSensor::lastUpdateAge(i);
            char tS[8] = "null", hS[8] = "null";
            if (!std::isnan(t)) snprintf(tS, sizeof(tS), "%.2f", t);
            if (!std::isnan(h)) snprintf(hS, sizeof(hS), "%.0f", h);
            char escSensName[50];
            jsonEscape(settings.get().bleSensors[i].name, escSensName, sizeof(escSensName));
            const char* ty = BleSensor::sensorType(i);
            stateAppend(buf, bufSz, &n, &want,
                "%s{\"i\":%d,\"addr\":\"%s\",\"name\":\"%s\",\"type\":%s%s%s"
                ",\"temp\":%s,\"hum\":%s,\"batt\":%d,\"rssi\":%d,\"age\":%lu"
                ",\"active\":%s,\"stale\":%s}",
                first ? "" : ",", i,
                settings.get().bleSensors[i].addr, escSensName,
                ty ? "\"" : "", ty ? ty : "null", ty ? "\"" : "",
                tS, hS, (int)BleSensor::battery(i), BleSensor::rssi(i),
                (unsigned long)(age == UINT32_MAX ? 0 : age),
                BleSensor::isActive(i) ? "true" : "false",
                BleSensor::isStale(i) ? "true" : "false");
            first = false;
        }
        stateAppend(buf, bufSz, &n, &want, "]");
    }
    section();
#endif

    // Close on the last section that fit — always a section boundary, so the
    // object is well formed — and flag the loss in-band. The UI ignores keys
    // it doesn't know and reads every optional field defensively
    // (`s.x != null`, `(s.bleSensors||[])`), so a short frame renders instead
    // of freezing.
    n = kept;
    if (dropped) jsonAppend(buf, allocSz, &n, ",\"trunc\":true");
    stateAppend(buf, allocSz, &n, &want, "}");

    if (dropped) {
        // Loud but bounded: at 1 Hz a persistent overflow would flood the
        // 12-line log ring and bury every other line, so warn on the first
        // frame and then once a minute, carrying the running total. `want` is
        // the length this frame would have taken had nothing been dropped,
        // closing brace included and the `trunc` marker excluded — i.e. what
        // bufSz must reach for it to ship whole. main and httpd both push,
        // hence the atomics.
        static std::atomic<uint32_t> truncFrames{0};
        static std::atomic<uint32_t> lastWarnMs{0};
        uint32_t frames = ++truncFrames;
        uint32_t now = uptime_ms();
        if (frames == 1 || now - lastWarnMs >= 60000) {
            lastWarnMs = now;
            LOG_WARN("pushState buffer truncated (needs %d B, have %zu): "
                     "%d section(s) dropped, %lu frame(s) so far",
                     want, bufSz, dropped, (unsigned long)frames);
        }
    }

    if (directFd >= 0) sendWsText(directFd, buf);
    _ws.publish(buf, WebWsTransport::Kind::State, directFd, stateRev);
    free(buf);
}

// ══════════════════════════════════════════════════════════════════════════════
// Broadcast a log message to connected WebSocket client
// ══════════════════════════════════════════════════════════════════════════════

void WebUI::broadcastLog(const char *msg, size_t len) {
    if (!_server) return;

    // Heap-floor shed (thresholds + rationale above). CONFIG_LOG_VERSION_1
    // calls the vprintf hook UNLOCKED, so concurrent loggers can race this
    // gate: the atomic keeps the flag un-torn, and the worst case is one
    // frame shed or sent late — the threshold check self-corrects on the
    // next log line.
    static std::atomic<bool> shedding{false};
    uint32_t freeHeap = esp_get_free_heap_size();
    if (!shedding && freeHeap < WS_LOG_SHED_HEAP) {
        shedding = true;
        // Queued into the log ring like any line and drained next tick; safe
        // because it fires only on the off->on shed transition, and while
        // shedding is on the drained copy is dropped right here — no loop.
        LOG_WARN("WS log stream paused: heapFree=%lu below %u",
                 (unsigned long)freeHeap, (unsigned)WS_LOG_SHED_HEAP);
    } else if (shedding && freeHeap > WS_LOG_RESUME_HEAP) {
        shedding = false;
    }
    if (shedding) return;

    // Static buffers — safe by design: broadcastLog's only caller is the
    // main-task drain in WebUI::loop() (single consumer of the log ring),
    // so no two invocations can overlap. Static keeps ~600 B off the stack.
    static char escaped[280];
    jsonEscape(msg, escaped, sizeof(escaped));

    static char buf[320];
    snprintf(buf, sizeof(buf), "{\"type\":\"log\",\"msg\":\"%s\"}", escaped);
    broadcastWs(buf);
}

// ══════════════════════════════════════════════════════════════════════════════
// Device info frame — one-shot on WebSocket connect
// ══════════════════════════════════════════════════════════════════════════════

// Everything here is constant for the life of the connection (or changes only
// with a reboot), so it rides a single frame at connect instead of bloating
// the 1 Hz state push. The UI keeps it for the About card + diagnostics copy.
void WebUI::sendDeviceInfo(int fd) {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char ip[16] = "";
    WifiManager::getIP(ip, sizeof(ip));
    const esp_app_desc_t *app = esp_app_get_description();

    char buf[512];
    snprintf(buf, sizeof(buf),
        "{\"type\":\"deviceInfo\""
        ",\"board\":\"%s\""
        ",\"fw\":\"%s\""
        ",\"idf\":\"%s\""
        ",\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\""
        ",\"ip\":\"%s\""
        ",\"hostname\":\"%s\""
        ",\"resetReason\":\"%s\""
        ",\"bootCount\":%lu"
        ",\"crashTotal\":%lu"
        ",\"safeMode\":%s}",
        BOARD_NAME,
        app->version,
        esp_get_idf_version(),
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        ip,
        WifiManager::getHostname(),
        resetReasonStr(esp_reset_reason()),
        (unsigned long)eventlog_boot_count(),
        (unsigned long)eventlog_crash_total(),
        eventlog_safe_mode() ? "true" : "false");
    sendWsText(fd, buf);
}

// ══════════════════════════════════════════════════════════════════════════════
// BLE discovery results push
// ══════════════════════════════════════════════════════════════════════════════

bool WebUI::pushDiscoveryResults(bool done) {
#ifdef BLE_ENABLE
    if (!_server || !_ws.hasClients()) return false;

    BleDiscoveredDevice devs[BLE_MAX_DISCOVERED];
    bool truncated = false;
    int count = BleSensor::discoveryResults(devs, BLE_MAX_DISCOVERED, &truncated);

    // Worst-case JSON per device (addr + escaped name + type + fields); also the
    // loop's reserve bound, so the buffer always fits BLE_MAX_DISCOVERED entries
    constexpr size_t ENTRY_JSON_MAX = 160;
    char buf[128 /* header + closing */ + BLE_MAX_DISCOVERED * ENTRY_JSON_MAX];
    int n = snprintf(buf, sizeof(buf),
                     "{\"type\":\"bleScanResults\",\"done\":%s,\"truncated\":%s,\"devices\":[",
                     done ? "true" : "false", truncated ? "true" : "false");

    for (int i = 0; i < count; i++) {
        if (n >= (int)(sizeof(buf) - ENTRY_JSON_MAX)) break;  // Reserve space for entry + closing
        char escName[50];
        jsonEscape(devs[i].name, escName, sizeof(escName));
        char tStr[8] = "null", hStr[8] = "null";
        if (!std::isnan(devs[i].temperature)) snprintf(tStr, sizeof(tStr), "%.1f", devs[i].temperature);
        if (!std::isnan(devs[i].humidity))    snprintf(hStr, sizeof(hStr), "%.0f", devs[i].humidity);
        jsonAppend(buf, sizeof(buf), &n,
            "%s{\"addr\":\"%s\",\"name\":\"%s\",\"type\":\"%s\",\"rssi\":%d,\"temp\":%s,\"hum\":%s}",
            i > 0 ? "," : "",
            devs[i].addr, escName, devs[i].type, devs[i].rssi, tStr, hStr);
    }

    jsonAppend(buf, sizeof(buf), &n, "]}");

    if (n >= (int)sizeof(buf)) {
        LOG_WARN("pushDiscoveryResults buffer truncated (%d >= %zu), skipping send", n, sizeof(buf));
        return false;
    }

    return broadcastWs(buf, WebWsTransport::Kind::Discovery);
#else
    (void)done;
    return false;
#endif
}

// ══════════════════════════════════════════════════════════════════════════════
// loop() — called from main loop, pushes state every 1 second
// ══════════════════════════════════════════════════════════════════════════════

void WebUI::loop() {
    if (!_server) return;

    uint32_t now = uptime_ms();
    if (now - _lastStatePush >= 1000) {
        _lastStatePush = now;
        pushState();
    }
    // Main only captures state and queues owned messages. Socket waits and
    // client enumeration run on httpd; a full mailbox sheds best-effort logs.
    // Four log lines cap the formatting/copy work in this 100 ms tick.
    char logLine[256];
    for (int i = 0; i < 4; i++) {
        size_t len = logging_drain(logLine, sizeof(logLine));
        if (len == 0) break;
        broadcastLog(logLine, len);
    }

#ifdef BLE_ENABLE
    // Completion is a one-shot event, while mailbox admission is best effort.
    // Keep it pending on main until accepted; HTTPD only posts start requests,
    // so a new scan cannot race a retry flag or inherit a previous done=true.
    if (_discoveryRequested.exchange(false)) {
        BleSensor::startDiscovery();
        _discoveryDonePending = false;
        _discoveryPushPending = true;
    }
    if (_discoveryResync.exchange(false) && BleSensor::isDiscovering())
        _discoveryPushPending = true;
    if (BleSensor::pollDiscoveryComplete()) {
        _discoveryDonePending = true;
        _discoveryPushPending = true;
    } else if (BleSensor::pollDiscoveryUpdate()) {
        _discoveryPushPending = true;
    }
    if (_discoveryPushPending && pushDiscoveryResults(_discoveryDonePending))
        _discoveryPushPending = false;
#endif
}
