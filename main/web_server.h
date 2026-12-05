#pragma once

#include <atomic>
#include <esp_http_server.h>
#include <esp_ota_ops.h>
#include <freertos/FreeRTOS.h>
#include "web_ws_transport.h"
#include "cn105_protocol.h"
#include "settings.h"

class WebUI {
public:
    bool begin(CN105Controller *ctrl);   // True only after all handlers and WS delivery are ready
    void loop();                        // Called from main loop to push state updates
    void broadcastLog(const char *msg, size_t len); // Send log line to WS client
    void setAPMode(bool active);        // Toggle AP mode flag (controls page routing)
    bool isAPMode() const { return _apMode; }
    // Main loop polls this to run RoomAvg/BleSensor/LinkSensor immediately after
    // a room-source config write instead of waiting up to 1 s for the next tick.
    bool consumeRoomSyncRequested() { return _roomSyncRequested.exchange(false); }
    void pushStateNow() { pushState(); }

private:
    httpd_handle_t   _server = NULL;
    CN105Controller *_ctrl   = nullptr;
    uint32_t _lastStatePush  = 0;
    std::atomic<uint32_t> _stateRev{1};           // bumped after every WS state/config write
    std::atomic<bool> _roomSyncRequested{false};  // HTTPD -> main: re-run room blend promptly
    std::atomic<bool> _discoveryRequested{false}; // HTTPD -> main command
    std::atomic<bool> _discoveryResync{false};    // HTTPD -> main: a client joined mid-scan
    bool _discoveryPushPending = false; // main-owned admission retries
    bool _discoveryDonePending = false;
    bool _apMode = false;               // True when fallback AP is active
    WebWsTransport _ws;
    std::atomic<bool> _wsReady{false}; // close_fn may run during server startup
    static void closeClient(httpd_handle_t server, int fd);

    void applyCaptivePortalHandler();   // Install guarded 404 handler; AP flag controls CNA

    // Sends a 403 and returns false for a foreign/malformed Host or cross-site
    // Origin (see web_security.h). Call first in every HTTP handler; WebSocket
    // upgrades run it from wsPreHandshake before the 101 response.
    static bool requireSameOrigin(httpd_req_t *req);

    // ── HTTP handlers (static, access global webUI instance) ────────────────
    static esp_err_t handleRoot(httpd_req_t *req);
    static esp_err_t handleRecoveryPage(httpd_req_t *req);
    static esp_err_t handleLicenses(httpd_req_t *req);
    static esp_err_t handleRedirect404(httpd_req_t *req, httpd_err_code_t error);
    static esp_err_t handleWifiStatus(httpd_req_t *req);
    static esp_err_t handleWifiSetup(httpd_req_t *req);
    static esp_err_t handleWifiScan(httpd_req_t *req);
    static esp_err_t handleIdentify(httpd_req_t *req);
    static esp_err_t handleOtaUpload(httpd_req_t *req);
    static esp_err_t handleWebSocket(httpd_req_t *req);
    static esp_err_t wsPreHandshake(httpd_req_t *req);   // Host/Origin check before the 101
    static esp_err_t wsClientConnected(httpd_req_t *req); // after the 101: register the client
    static esp_err_t handleManifest(httpd_req_t *req);
    static esp_err_t handleIcon192(httpd_req_t *req);
    static esp_err_t handleIcon512(httpd_req_t *req);
    static esp_err_t handleFavicon(httpd_req_t *req);

    // ── WebSocket message handling ──────────────────────────────────────────
    void handleWsMessage(httpd_req_t *req, const char *msg);
    void sendDeviceInfo(int fd);        // one-shot identity/diagnostics frame on WS connect
    void pushState(int directFd = -1);
    bool pushDiscoveryResults(bool done);
    void sendWsText(int fd, const char *text);
    bool broadcastWs(const char *text, WebWsTransport::Kind kind = WebWsTransport::Kind::Log);

    // ── WiFi credential handling (shared by REST + WS paths) ────────────────
    bool applyWifiCredentials(const char *json, const char **outError);

    // ── Helpers ─────────────────────────────────────────────────────────────
    static esp_err_t sendGzipPage(httpd_req_t *req, const uint8_t *data, size_t len);
};

extern WebUI webUI;

bool webota_active();   // web_ota.cpp — OTA upload in flight
