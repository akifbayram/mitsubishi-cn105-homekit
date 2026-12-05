#include "web_ws_transport.h"
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <lwip/sockets.h>

bool WebWsTransport::start(httpd_handle_t server) {
    if (_mutex || _worker || !server) return false;
    _mutex = xSemaphoreCreateMutex();
    _ready = xSemaphoreCreateBinary();
    _sent = xSemaphoreCreateBinary();
    _exited = xSemaphoreCreateBinary();
    if (!_mutex || !_ready || !_sent || !_exited) {
        stop();
        release();
        return false;
    }
    _server = server;
    _stopping = false;
    if (xTaskCreate(run, "ws_publish", 3072, this, tskIDLE_PRIORITY + 1,
                    &_worker) != pdPASS) {
        _worker = nullptr;
        stop();
        release();
        return false;
    }
    return true;
}

void WebWsTransport::stop() {
    if (_worker) {
        xSemaphoreTake(_mutex, portMAX_DELAY);
        _stopping = true;
        xSemaphoreGive(_mutex);
        xSemaphoreGive(_ready);
        xSemaphoreGive(_sent); // wake a scheduler waiting for a lost callback
        xSemaphoreTake(_exited, portMAX_DELAY);
        _worker = nullptr;
    }
    if (_mutex) xSemaphoreTake(_mutex, portMAX_DELAY);
    while (_count) discard(0);
    for (auto &client : _clients) client = {};
    if (_mutex) xSemaphoreGive(_mutex);
}

void WebWsTransport::release() {
    _server = nullptr;
    for (auto *semaphore : {&_mutex, &_ready, &_sent, &_exited}) {
        if (*semaphore) vSemaphoreDelete(*semaphore);
        *semaphore = nullptr;
    }
}

void WebWsTransport::connected(int fd) {
    if (!_mutex) return;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    if (_stopping) {
        xSemaphoreGive(_mutex);
        return;
    }
    for (auto &client : _clients) {
        if (client.fd == fd || client.fd < 0) {
            if (++_generation == 0) ++_generation;
            client = {fd, _generation};
            break;
        }
    }
    xSemaphoreGive(_mutex);
}

void WebWsTransport::disconnected(int fd) {
    if (!_mutex) return;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    for (auto &client : _clients) if (client.fd == fd) client = {};
    xSemaphoreGive(_mutex);
}

bool WebWsTransport::hasClients() {
    if (!_mutex || xSemaphoreTake(_mutex, 0) != pdTRUE) return false;
    bool found = false;
    for (const auto &client : _clients) found |= client.fd >= 0;
    xSemaphoreGive(_mutex);
    return found;
}

void WebWsTransport::discard(size_t index) {
    _bytes -= _pending[index].bytes;
    free(_pending[index].text);
    for (size_t i = index + 1; i < _count; ++i) _pending[i - 1] = _pending[i];
    _pending[--_count] = {};
}

bool WebWsTransport::publish(const char *text, Kind kind, int excludeFd, uint32_t stateRev) {
    if (!text || !_mutex) return false;
    const size_t length = strnlen(text, MAX_FRAME);
    if (!length || length == MAX_FRAME) return false;
    if (xSemaphoreTake(_mutex, 0) != pdTRUE) return false;
    bool haveClient = false;
    bool haveTarget = false;
    Client targets[MAX_CLIENTS];
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        haveClient |= _clients[i].fd >= 0;
        if (_clients[i].fd >= 0 && _clients[i].fd != excludeFd) {
            targets[i] = _clients[i];
            haveTarget = true;
        }
    }
    if (_stopping || !haveClient) {
        xSemaphoreGive(_mutex);
        return false;
    }
    // State/discovery are snapshots: replace an unsent older snapshot, unless a
    // newer stateRev is already queued (e.g. main finishing a stale 1 Hz build
    // after httpd already published a post-write snapshot).
    if (kind != Kind::Log) {
        for (size_t i = 0; i < _count; ) {
            if (_pending[i].kind == kind) {
                if (kind == Kind::State && stateRev > 0 && _pending[i].stateRev > stateRev) {
                    xSemaphoreGive(_mutex);
                    return true;
                }
                discard(i);
            } else {
                ++i;
            }
        }
    }
    // Single-client direct send already delivered this frame synchronously;
    // older queued state was evicted above, so skip allocating a duplicate copy.
    if (!haveTarget) {
        xSemaphoreGive(_mutex);
        return true;
    }
    const size_t bytes = length + 1;
    while (kind != Kind::Log && (_count == MAX_PENDING || _bytes + bytes > MAX_BYTES)) {
        size_t i = 0;
        while (i < _count && _pending[i].kind != Kind::Log) ++i;
        if (i == _count && kind == Kind::Discovery) {
            // Discovery completion is one-shot; state is periodic. Make room
            // for the final scan snapshot even if a large state is in flight.
            i = 0;
            while (i < _count && _pending[i].kind != Kind::State) ++i;
        }
        if (i == _count) break;
        discard(i);
    }
    if (_count == MAX_PENDING || _bytes + bytes > MAX_BYTES) {
        xSemaphoreGive(_mutex);
        return false;
    }
    char *copy = static_cast<char *>(malloc(bytes));
    if (!copy) {
        xSemaphoreGive(_mutex);
        return false;
    }
    memcpy(copy, text, bytes);
    Message &message = _pending[_count++];
    message.text = copy;
    message.bytes = bytes;
    message.kind = kind;
    message.stateRev = stateRev;
    memcpy(message.clients, targets, sizeof(targets));
    _bytes += bytes;
    xSemaphoreGive(_mutex);
    xSemaphoreGive(_ready);
    return true;
}

bool WebWsTransport::hasPending() {
    xSemaphoreTake(_mutex, portMAX_DELAY);
    const bool pending = !_stopping && _count;
    xSemaphoreGive(_mutex);
    return pending;
}

bool WebWsTransport::takeNext(Message &message) {
    xSemaphoreTake(_mutex, portMAX_DELAY);
    const bool available = !_stopping && _count;
    if (available) {
        message = _pending[0];
        for (size_t i = 1; i < _count; ++i) _pending[i - 1] = _pending[i];
        _pending[--_count] = {};
        // Keep these bytes charged until the httpd callback finishes.
    }
    xSemaphoreGive(_mutex);
    return available;
}

void WebWsTransport::run(void *arg) {
    auto &self = *static_cast<WebWsTransport *>(arg);
    for (;;) {
        xSemaphoreTake(self._ready, portMAX_DELAY);
        while (self.hasPending()) {
            // In IDF's default nonblocking mode a full UDP control mailbox can
            // lose even a successful-looking submission. Retry at 500 ms, not
            // once per publish. Work uses only our persistent address; delayed
            // duplicates safely drain one next message, or do nothing.
            httpd_queue_work(self._server, deliver, &self);
            xSemaphoreTake(self._sent, pdMS_TO_TICKS(500));
        }
        xSemaphoreTake(self._mutex, portMAX_DELAY);
        bool stopping = self._stopping;
        xSemaphoreGive(self._mutex);
        if (stopping) break;
    }
    xSemaphoreGive(self._exited);
    vTaskDelete(nullptr);
}

void WebWsTransport::deliver(void *arg) {
    auto &self = *static_cast<WebWsTransport *>(arg);
    Message message;
    if (self.takeNext(message)) {
        for (const auto &client : message.clients)
            if (client.fd >= 0) self.sendTo(client, message.text);
        xSemaphoreTake(self._mutex, portMAX_DELAY);
        self._bytes -= message.bytes;
        free(message.text);
        xSemaphoreGive(self._mutex);
    }
    xSemaphoreGive(self._sent);
}

void WebWsTransport::sendText(int fd, const char *text) {
    if (!_mutex || !text) return;
    Client target;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    for (const auto &client : _clients) if (client.fd == fd) target = client;
    xSemaphoreGive(_mutex);
    if (target.fd >= 0) sendTo(target, text);
}

void WebWsTransport::sendTo(Client target, const char *text) {
    bool current = false;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    for (const auto &client : _clients)
        current |= client.fd == target.fd && client.generation == target.generation;
    xSemaphoreGive(_mutex);
    if (!current || httpd_ws_get_fd_info(_server, target.fd) != HTTPD_WS_CLIENT_WEBSOCKET)
        return;
    httpd_ws_frame_t frame = {};
    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = reinterpret_cast<uint8_t *>(const_cast<char *>(text));
    frame.len = strlen(text);
    if (httpd_ws_send_frame_async(_server, target.fd, &frame) == ESP_OK) {
        httpd_sess_update_lru_counter(_server, target.fd);
    } else {
        // Do not queue close work from a work callback: the HTTPD control
        // semaphore can already be full. shutdown makes select reap it; mark
        // it unavailable NOW, so queued broadcasts never retry a broken frame.
        disconnected(target.fd);
        shutdown(target.fd, SHUT_RDWR);
    }
}

int WebWsTransport::sendComplete(httpd_handle_t, int fd, const char *data,
                                 size_t length, int flags) {
    // IDF's WS encoder accepts positive SHORT writes as complete. A timeout
    // after partial progress would therefore corrupt the next frame. Treat it
    // as failure and close the connection instead. SO_SNDTIMEO bounds each
    // call to 250 ms; a frame has at most a header call and a payload call.
    const int sent = send(fd, data, length, flags);
    return sent == static_cast<int>(length) ? sent : -1;
}
