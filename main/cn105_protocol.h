#pragma once

#include <cmath>
#include <optional>
#include <mutex>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include "esp_utils.h"
#include <driver/uart.h>
#include <driver/gpio.h>
#include <freertos/task.h>
#include "logging.h"
#include "uart_interface.h"
#include "cn105_baud.h"
#include "vane_preset.h"
#include "setpoint_range.h"
#ifndef UNIT_TEST
#include "hardware_uart.h"
#endif

// ── CN105 Packet Constants ──────────────────────────────────────────────────
constexpr uint8_t CN105_SYNC           = 0xFC;
constexpr uint8_t CN105_PKT_CONNECT_OK = 0x7A;
constexpr uint8_t CN105_PKT_SET        = 0x41;
constexpr uint8_t CN105_PKT_SET_ACK    = 0x61;
constexpr uint8_t CN105_PKT_INFO_REQ   = 0x42;
constexpr uint8_t CN105_PKT_INFO_RESP  = 0x62;

constexpr uint8_t CN105_HEADER_BYTE2   = 0x01;
constexpr uint8_t CN105_HEADER_BYTE3   = 0x30;
constexpr uint8_t CN105_DATA_LEN       = 0x10;  // 16 bytes data

// ── Info Request Types ──────────────────────────────────────────────────────
constexpr uint8_t CN105_INFO_SETTINGS  = 0x02;
constexpr uint8_t CN105_INFO_ROOMTEMP  = 0x03;
constexpr uint8_t CN105_INFO_STATUS    = 0x06;
constexpr uint8_t CN105_INFO_STANDBY   = 0x09;
constexpr uint8_t CN105_INFO_ERRORCODE = 0x04;

// ── Set Command Flags (byte[6] bitmask) ─────────────────────────────────────
constexpr uint8_t CN105_FLAG_POWER     = 0x01;
constexpr uint8_t CN105_FLAG_MODE      = 0x02;
constexpr uint8_t CN105_FLAG_TEMP      = 0x04;
constexpr uint8_t CN105_FLAG_FAN       = 0x08;
constexpr uint8_t CN105_FLAG_VANE      = 0x10;

// ── Set Command Flags (byte[7] bitmask — second control byte) ────────────
constexpr uint8_t CN105_FLAG2_WVANE    = 0x01;

// ── Power Values ────────────────────────────────────────────────────────────
constexpr uint8_t CN105_POWER_OFF      = 0x00;
constexpr uint8_t CN105_POWER_ON       = 0x01;

// ── Mode Values ─────────────────────────────────────────────────────────────
constexpr uint8_t CN105_MODE_HEAT      = 0x01;
constexpr uint8_t CN105_MODE_DRY       = 0x02;
constexpr uint8_t CN105_MODE_COOL      = 0x03;
constexpr uint8_t CN105_MODE_FAN       = 0x07;
constexpr uint8_t CN105_MODE_AUTO      = 0x08;

// ── Fan Speed Values ────────────────────────────────────────────────────────
constexpr uint8_t CN105_FAN_AUTO       = 0x00;
constexpr uint8_t CN105_FAN_QUIET      = 0x01;
constexpr uint8_t CN105_FAN_1          = 0x02;
constexpr uint8_t CN105_FAN_2          = 0x03;
constexpr uint8_t CN105_FAN_3          = 0x05;
constexpr uint8_t CN105_FAN_4          = 0x06;

// ── Vane (vertical) Position Values ───────────────────────────────────────
constexpr uint8_t CN105_VANE_AUTO       = 0x00;
constexpr uint8_t CN105_VANE_1          = 0x01;  // most horizontal
constexpr uint8_t CN105_VANE_2          = 0x02;
constexpr uint8_t CN105_VANE_3          = 0x03;  // middle
constexpr uint8_t CN105_VANE_4          = 0x04;
constexpr uint8_t CN105_VANE_5          = 0x05;  // most vertical
constexpr uint8_t CN105_VANE_SWING      = 0x07;

// ── Wide Vane (horizontal) Position Values ──────────────────────────────
constexpr uint8_t CN105_WVANE_LEFT_LEFT   = 0x01;
constexpr uint8_t CN105_WVANE_LEFT        = 0x02;
constexpr uint8_t CN105_WVANE_CENTER      = 0x03;
constexpr uint8_t CN105_WVANE_RIGHT       = 0x04;
constexpr uint8_t CN105_WVANE_RIGHT_RIGHT = 0x05;
constexpr uint8_t CN105_WVANE_SPLIT       = 0x08;
constexpr uint8_t CN105_WVANE_SWING       = 0x0C;

// vane_preset.h restates these so it can stay ESP-IDF-free; keep them equal.
static_assert(vane_value_valid(CN105_VANE_AUTO) && vane_value_valid(CN105_VANE_5) &&
              vane_value_valid(CN105_VANE_SWING) && !vane_value_valid(CN105_VANE_SWING - 1),
              "vane_preset.h Vane values drifted from CN105_VANE_*");
static_assert(wide_vane_value_valid(CN105_WVANE_LEFT_LEFT) && wide_vane_value_valid(CN105_WVANE_RIGHT_RIGHT) &&
              wide_vane_value_valid(CN105_WVANE_SPLIT) && wide_vane_value_valid(CN105_WVANE_SWING) &&
              !wide_vane_value_valid(CN105_WVANE_LEFT_LEFT - 1),
              "vane_preset.h Wide Vane values drifted from CN105_WVANE_*");

// ── Sub Mode Values (from 0x09 data[3]) ─────────────────────────────────
constexpr uint8_t CN105_SUB_NORMAL      = 0x00;
constexpr uint8_t CN105_SUB_DEFROST     = 0x02;
constexpr uint8_t CN105_SUB_PREHEAT     = 0x04;
constexpr uint8_t CN105_SUB_STANDBY     = 0x08;

// ── Auto Sub Mode Values (from 0x09 data[5]; meaningful in AUTO mode) ────
constexpr uint8_t CN105_AUTOSUB_OFF     = 0x00;
constexpr uint8_t CN105_AUTOSUB_COOL    = 0x01;
constexpr uint8_t CN105_AUTOSUB_HEAT    = 0x02;
constexpr uint8_t CN105_AUTOSUB_LEADER  = 0x03;

// ── Temperature Encoding ────────────────────────────────────────────────────
constexpr float CN105_TEMP_MIN         = 16.0f;
// 30.5 (not 31.0) so the settable °C range matches the °F range exactly:
// 30.5 °C == 88 °F, the top of the F-table (sl2_proto.h). Keeps the Dial,
// web sliders and HomeKit constraints symmetric across units. The CN105 wire
// encoding still uses a fixed 31 °C origin (cn105_protocol.cpp) — that is the
// protocol datum, not the settable ceiling, and is intentionally left at 31.
constexpr float CN105_TEMP_MAX         = 30.5f;

// ── Timing ──────────────────────────────────────────────────────────────────
// Follows MitsubishiCN105ESPHome reference project timing
constexpr uint32_t CN105_RESPONSE_TIMEOUT  = 1000;   // ms
// Per-request reply deadline for loop(): longer than any observed unit
// latency, well under the comms timeout. A reply of the expected type that
// lands inside the quiet period after this deadline still resumes the cycle.
constexpr uint32_t CN105_REPLY_DEADLINE_MS = 2500;   // ms
constexpr uint32_t CN105_UPDATE_INTERVAL   = 2000;    // ms — matches reference default (2s)
constexpr uint32_t CN105_CONNECT_INTERVAL  = 3000;    // ms between connect retries
constexpr uint32_t CN105_DEFER_DELAY       = 750;     // ms — defer next cycle after set command
constexpr uint8_t  CN105_MAX_CONNECT_RETRIES = 5;

// ── Communication Health ─────────────────────────────────────────────────────
// Floor for the communication-loss timeout. The effective timeout is
// commsTimeoutMs() = max(this, 6 × runtime poll interval); past it the device
// is considered disconnected and HomeKit reports "Not Responding".
constexpr uint32_t CN105_COMMS_TIMEOUT     = CN105_UPDATE_INTERVAL * 6;  // 12000 ms

// How long a commanded ("wanted") value masks the unit's reported one while
// we wait for the SETTINGS confirmation. A transmitted field has its own
// attribution window, independent of commands staged later.
constexpr uint32_t CN105_GRACE_SAFETY_MS   = 10000;

// Number of info request types polled per cycle
constexpr uint8_t  CN105_POLL_PHASE_COUNT  = 5;   // 0x02, 0x03, 0x04, 0x06, 0x09

// ── State structure ─────────────────────────────────────────────────────────
struct CN105State {
    bool     power       = false;
    uint8_t  mode        = CN105_MODE_AUTO;
    float    targetTemp  = 22.0f;
    uint8_t  fanSpeed    = CN105_FAN_AUTO;
    uint8_t  vane        = CN105_VANE_AUTO;
    uint8_t  wideVane    = CN105_WVANE_CENTER;
    float    roomTemp    = 20.0f;
    bool     operating   = false;   // compressor actively running
    uint8_t  compressorHz = 0;
    float    outsideTemp  = 0.0f;   // outside air temperature (from 0x03 data[5])
    bool     outsideTempValid = false; // false if unit doesn't report OAT
    uint8_t  subMode     = 0;         // CN105_SUB_* (NORMAL/DEFROST/PREHEAT/STANDBY)
    uint8_t  stage       = 0;         // 0x00=IDLE..0x06=DIFFUSE (actual indoor fan activity)
    uint8_t  autoSubMode = 0;         // CN105_AUTOSUB_* (OFF/COOL/HEAT/LEADER, Auto only)
    uint8_t  errorCode  = 0x80;       // 0x80 = normal, other = error (from 0x04)
    bool     hasError   = false;
    float    runtimeHours = 0.0f;     // accumulated runtime from 0x03 data[11:13]
    bool     runtimeValid = false;
    uint16_t inputPowerW = 0;         // instantaneous input power, 0x06 data[5:6] (W)
    float    energyKwh   = 0.0f;      // lifetime energy counter, 0x06 data[7:8] / 10 (kWh)
    bool     energyValid = false;     // latched once the unit reports non-zero power or energy
    bool     connected   = false;
    uint32_t lastUpdate  = 0;
    uint32_t settingsRevision = 0;
    uint32_t connectionRevision = 0;
    SetpointRange::Encoding encoding = SetpointRange::Encoding::Unknown;
};

enum class SetpointDelivery : uint8_t { None, Pending, Refused };
struct CN105RangeCapabilities {
    SetpointRange::Detection detected{};
    uint32_t revision = 0;
};

// Complete, validated transport intent. Range validation belongs to SetpointControl.
struct CN105Command {
    std::optional<bool> power;
    std::optional<uint8_t> mode;
    std::optional<float> targetTemp;
    std::optional<uint8_t> fanSpeed, vane, wideVane;
};

// ── Wanted settings (echavet anti-flicker pattern) ────────────────────────
// Tracks user-commanded values per-field. During the grace window after a
// command, getters return wanted values instead of actual heat pump state,
// preventing UI flicker while the heat pump processes the command.
struct WantedSettings {
    bool     power       = false;
    uint8_t  mode        = 0;
    float    targetTemp  = 0;
    uint8_t  fanSpeed    = 0;
    uint8_t  vane        = 0;
    uint8_t  wideVane    = 0;

    // Per-field flags: true = user has requested this value
    bool hasPower    = false;
    bool hasMode     = false;
    bool hasTemp     = false;
    bool hasFan      = false;
    bool hasVane     = false;
    bool hasWideVane = false;

    bool hasBeenSent = false;   // Set packet was transmitted to heat pump
    // CN105_FLAG_* of the fields whose latest wanted value has been
    // transmitted. hasBeenSent is shared by every field — a fan command
    // staged after our setpoint went out clears it — so setpoint confirmation
    // asks per field instead. Ownership also retains the transmitted snapshot.
    uint8_t  sentFlags = 0;
    float    tempAtSend = 0;    // setpoint the unit reported when the latest temp SET went out
    uint32_t lastChange = 0;    // uptime_ms() of most recent user command
};

// ── CN105 Controller Class ──────────────────────────────────────────────────
// Threading contract: the CN105 task (startTask) owns the UART and all
// protocol state. Other tasks (HomeKit callbacks, web server, main loop) may
// call the const getters and the command methods below — commands only stage
// intent under a spinlock; the actual SET packet is transmitted by the CN105
// task from loop(), between poll cycles. This keeps a single UART writer and
// guarantees a SET can never land mid-poll-cycle (the heat pump silently
// drops those).
class CN105Controller {
public:
    CN105Controller();

    /// Initialize UART via ESP-IDF driver (call once in setup)
    void begin(uart_port_t uartNum, int rxPin, int txPin, uint32_t baud);

    /// Initialize with an injected UART (for testing)
    void begin(UartInterface *uart);

    /// Must be called frequently from loop()
    void loop();

    /// Returns true when communication with the unit is established
    bool isConnected() const { return _state.connected; }

    /// Returns true when the unit is reporting an error code. Lock-free single
    /// field read — for callers on the 10 ms path that would otherwise pay
    /// getState()'s critical section and whole-struct copy for one bool.
    bool hasError() const { return _state.hasError; }

    /// Returns true when connected AND last response was within CN105_COMMS_TIMEOUT.
    /// Use this from HomeKit services to decide whether to report "Not Responding".
    bool isHealthy() const;

    /// Get the current state (actual heat pump values, no grace-window
    /// masking). Locked snapshot; safe to call from any task. Use
    /// getEffectiveState() for anything user-facing.
    CN105State getState() const;

    /// Get effective state — substitutes wanted values during grace window.
    /// Use this instead of getState() for UI/HomeKit sync to prevent flicker.
    /// Safe to call from any task.
    CN105State getEffectiveState() const;

    /// Optional discovery retains validated pairs; only this connection is fresh.
    CN105RangeCapabilities rangeCapabilities() const;
    /// Distinguishes staged/in-flight intent from an equipment refusal.
    SetpointDelivery setpointDelivery(float targetC) const;
    void clearSetpointRefusal();

    // Conditional internal steering: a newer unit observation invalidates the
    // decision without changing the mailbox or claiming user ownership.
    bool queueAutoTarget(float targetC, const CN105State& observed, uint32_t externalRevision);
    // Pause drains a transmission already in progress, then holds the existing
    // mailbox. It never holds the spinlock over persistence or UART IO.
    void holdCommands();
    CN105Command heldCommand() const;
    bool commandsHeld() const;
    // Replace held intent after validation. A changed connection stays held.
    void resumeCommands(const CN105Command&, const CN105State& validatedState);

    /// ── Commands (safe to call from any task) ───────────────────────────────
    /// Each setX() stages one field of a batch; sendPendingChanges() commits
    /// the batch for transmission by the CN105 task. Nothing is sent until
    /// sendPendingChanges() is called, so a multi-field batch (e.g. power +
    /// mode from a HomeKit write) always goes out as a single SET packet.
    void setPower(bool on);
    void setMode(uint8_t mode);
    void setTargetTemp(float tempC);
    void setFanSpeed(uint8_t speed);
    void setVane(uint8_t position);
    void setWideVane(uint8_t position);

    /// Commit the staged batch. The CN105 task transmits it from loop() as
    /// soon as no poll cycle is active (typically within ~100 ms).
    void sendPendingChanges();

    /// Feed an external room temperature to the heat pump (0x07 packet),
    /// overriding its internal thermistor. Clamped to the protocol's encodable
    /// range (see sendRemoteTempPacket). NAN is rejected.
    /// Uses deferred-send pattern — actual UART write happens between poll cycles.
    void sendRemoteTemperature(float tempC);

    /// Hand temperature control back to the heat pump's internal thermistor
    /// (0x07 packet with the disable marker). Same deferred-send pattern.
    void clearRemoteTemperature();

    /// The 0.5°C wire grid + clamp applied to remote temperatures before
    /// encoding. Public so feeders can compare what the HP will actually see
    /// (e.g. the BLE keepalive's change detection).
    static float quantizeRemoteTemp(float tempC);

    /// The clamp + rounding the SET path applies to a target temperature —
    /// i.e. the setpoint the heat pump will report back after accepting it.
    /// Public for the same reason as quantizeRemoteTemp(): callers that
    /// compare a desired setpoint against the reported one (the HomeKit AUTO
    /// logic) use this instead of hard-coding encoding knowledge. Depends on
    /// the connection encoding (0.5°C grid vs legacy whole degrees). Unknown
    /// retains the former conservative legacy quantization.
    float quantizeSetpoint(float tempC) const;

    static uint8_t calcChecksum(const uint8_t *pkt, uint8_t len);
    static void    buildHeader(uint8_t *buf, uint8_t pktType, uint8_t dataLen);

    /// Runtime-configurable update interval (poll period)
    void setUpdateInterval(uint32_t ms) { _updateInterval = ms; }

    /// Switch the UART to `baud` and restart the connect handshake at it.
    /// Safe to call from any task: the CN105 task applies it from loop().
    /// Callers validate with cn105_baud_valid() first.
    void setBaudRate(uint32_t baud);

    /// Allow the first-connect clear of a remote temperature the pump kept
    /// across a controller restart. Off by default: only a device that has
    /// fed the pump itself may have left such a value behind, and on a unit
    /// with a wall controller the register is that controller's to own.
    /// Call before begin(); read by the CN105 task on CONNECT_OK.
    void enableBootClear(bool enabled) { _bootClearEnabled = enabled; }

    /// True once any source has sent or cleared a remote temperature through
    /// this controller since boot. main.cpp latches it into NVS so the next
    /// boot knows this device, not a wall controller, owns the register.
    bool remoteWrittenSinceBoot() const {
        taskENTER_CRITICAL(&_mux);
        const bool w = _remoteWritten;
        taskEXIT_CRITICAL(&_mux);
        return w;
    }

    /// Count of SETTINGS responses in which the unit was running in Auto with
    /// a setpoint, or an entry into Auto, that this controller did not command
    /// — a wall controller or IR remote at work. Attribution follows the
    /// actual transmitted fields, including a clamped first answer during
    /// their grace window or a delayed exact answer. A later change is
    /// external even if the wanted value remains unconfirmed. The first
    /// response after each connect is a baseline. Consumers compare successive
    /// reads; the AutoBand engine yields on movement.
    uint32_t externalAutoChanges() const {
        taskENTER_CRITICAL(&_mux);
        const uint32_t n = _externalAutoChanges;
        taskEXIT_CRITICAL(&_mux);
        return n;
    }

    /// True when sending this setpoint again would change nothing: a SET of
    /// the same value is queued/sent and awaiting the unit's answer, or the
    /// unit answered it with another value (it will not hold it — e.g. an
    /// Auto floor its wall controller enforces) and still reports that value
    /// in the same mode. A unit that did not move at all gets one retry first,
    /// since the SET may have been lost. Forgotten on every connect. The Auto
    /// engine checks this so it never re-sends a value the unit declined.
    bool refusedSetpoint(float tempC) const {
        return setpointDelivery(tempC) != SetpointDelivery::None;
    }

    /// Communication-loss timeout: 6 × the runtime poll interval, floored at
    /// the compile-time default. The poll interval is user-settable up to
    /// 30 s; a fixed 12 s timeout would falsely declare the link dead there.
    uint32_t commsTimeoutMs() const {
        uint32_t t = _updateInterval * 6;
        return t > CN105_COMMS_TIMEOUT ? t : CN105_COMMS_TIMEOUT;
    }

#ifndef UNIT_TEST
    /// Start a dedicated FreeRTOS task for UART I/O and protocol management.
    /// After calling this, do not call loop() from other tasks.
    void startTask(int priority = 5, int stackSize = 4096);
#endif

private:
    UartInterface* _uart = nullptr;
#ifndef UNIT_TEST
    HardwareUart* _hwUart = nullptr;  // Owned, created by begin(uart_port_t,...)
    TaskHandle_t _taskHandle = nullptr;
    static void taskFunc(void *arg);
#endif
    CN105State      _state;

    // ── Connection state ────────────────────────────────────────────────────
    uint8_t  _connectRetries     = 0;
    uint32_t _lastConnectAttempt = 0;

    // ── Communication health tracking ────────────────────────────────────────
    // Timestamp (uptime_ms()) of the last valid CN105 response packet received.
    // Used by isHealthy() and the communication-loss detector in loop().
    uint32_t _lastSuccessfulResponse = 0;

    // ── Cycle-based polling state (matches MitsubishiCN105ESPHome approach) ─
    // A "cycle" sends all info requests (0x02, 0x03, 0x06) sequentially,
    // waiting for each response before sending the next request.
    uint32_t _lastCycleEnd    = 0;   // uptime_ms() when last cycle completed
    uint32_t _lastWriteMs     = 0;   // completed SET/remote-temp transmission
    bool     _writeDeferred   = false; // wait for the post-write quiet period
    uint32_t _cycleStartMs    = 0;   // uptime_ms() when current cycle started
    uint32_t _requestSentMs   = 0;   // response deadline independent of idle poll interval
    uint32_t _lastTimeoutMs   = 0;
    bool     _replyDeferred   = false; // drain late replies before another transaction
    bool     _confirmSettings = false;
    uint32_t _lastConfirmMs   = 0;
    bool     _cycleRunning    = false;
    uint8_t  _pollPhase       = 0;   // index into pollTypes[] within a cycle
    bool     _awaitingResponse = false; // waiting for response to current request

    // ── Staged set command (cross-task mailbox) ─────────────────────────────
    // Producers (any task) stage fields via setX() and commit with
    // sendPendingChanges(); the CN105 task snapshots-and-clears in loop() and
    // transmits from the snapshot. All access under _mux.
    struct PendingCommand {
        uint8_t flags1   = 0;    // SET pkt[6]: power/mode/temp/fan/vane
        uint8_t flags2   = 0;    // SET pkt[7]: wide vane
        bool    power    = false;
        uint8_t mode     = 0;
        float   temp     = 0;
        uint8_t fan      = 0;
        uint8_t vane     = 0;
        uint8_t wideVane = 0;
    };
    PendingCommand _staged;
    // Transmitted ownership fields survive a newer value being staged while
    // the old reply is on the wire. Cleared on confirmation/movement/expiry.
    // The timestamps also prevent unrelated writes extending their grace.
    PendingCommand _sent;
    uint32_t _tempSentMs = 0, _modeSentMs = 0, _powerSentMs = 0;
    bool           _sendRequested = false;  // set by sendPendingChanges(), cleared by loop()
    // Watchdog for a producer that stages fields but never commits them
    // (a caller bug — see the contract above). CN105 task only, no lock.
    uint32_t       _stagedOrphanSince = 0;  // 0 = nothing orphaned

    // ── Wanted settings (anti-flicker) ───────────────────────────────────────
    WantedSettings _wanted;
    std::mutex _transmitMutex;
    bool _commandsHeld = false;
    bool _rangeAwareCommand = false;
    uint32_t _commandConnection = 0;
    SetpointRange::Encoding _commandEncoding = SetpointRange::Encoding::Unknown;
    void queueCommandLocked(const CN105Command&);
    void cancelWantedLocked(uint8_t flags1, uint8_t flags2);

    // One rule for all cross-task protocol state: _staged/_sendRequested,
    // _wanted, _pendingRemoteTemp*, _pendingBaud, _state,
    // _lastSuccessfulResponse, and _rangeCapabilities are only touched under
    // this lock — writers (the CN105 task) and readers alike.
    // Held only for short copies/flag flips —
    // never across UART I/O or logging.
    mutable portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;

    // ── Runtime-configurable timing ─────────────────────────────────────────
    uint32_t _updateInterval = CN105_UPDATE_INTERVAL;

    // ── Line rate ────────────────────────────────────────────────────────────
    // _baudRate is CN105-task state (set by begin(), changed only by
    // applyBaudRate()), not cross-task. _pendingBaud is setBaudRate()'s
    // request for the CN105 task, 0 = none.
    uint32_t _baudRate    = CN105_BAUD_DEFAULT;
    uint32_t _pendingBaud = 0;

    // Optional identify exchange is independent of normal polling (task only).
    enum class Discovery : uint8_t { Idle, Waiting, Done };
    Discovery _discovery = Discovery::Idle;
    uint32_t _discoverySentMs = 0;
    CN105RangeCapabilities _rangeCapabilities;  // read/write under _mux

    // ── Error code polling (0x04) soft timeout ───────────────────────────
    uint8_t  _errorPollFailures = 0;   // consecutive failures
    bool     _errorPollDisabled = false; // true after 3 failures

    // ── Pending remote temperature (NAN = clear/revert to internal) ─────
    bool     _pendingRemoteTemp  = false;
    float    _pendingRemoteTempC = 0.0f;   // only read while _pendingRemoteTemp is set
    bool     _remoteWritten      = false;  // any send/clearRemoteTemperature() since boot

    // ── First-connect clear (CN105 task only) ─────────────────────────────
    // The pump keeps a fed remote temperature across a controller restart.
    // Armed by each CONNECT_OK until it has run once; runs when that
    // connection's first poll cycle ends, so the handshake still polls first.
    enum : uint8_t { BOOT_CLEAR_IDLE, BOOT_CLEAR_ARMED, BOOT_CLEAR_POLLING, BOOT_CLEAR_DONE };
    uint8_t  _bootClear = BOOT_CLEAR_IDLE;
    bool     _bootClearEnabled = false;   // enableBootClear(); set before begin()

    // ── External Auto changes (see externalAutoChanges()) ──────────────────
    // _settingsBaselined: a SETTINGS response has been seen on this
    // connection, so the next one can be compared against _state. Reset on
    // CONNECT_OK. Both under _mux.
    uint32_t _externalAutoChanges = 0;
    bool     _settingsBaselined   = false;

    // ── Refused setpoint (see refusedSetpoint()) ───────────────────────────
    // The quantized value the unit declined, what it answered and in which
    // mode; _unconfirmedTemp is a value whose first SET left the unit
    // unmoved and is on its one retry. NAN = none. Reset on CONNECT_OK; all
    // under _mux.
    float    _refusedTemp     = NAN;
    float    _refusedAnswer   = NAN;
    uint8_t  _refusedMode     = 0;
    float    _unconfirmedTemp = NAN;
    float    _supersededTemp = NAN;
    uint32_t _supersededAt = 0;

    // ── RX buffer ───────────────────────────────────────────────────────────
    uint8_t  _rxBuf[32];
    uint8_t  _rxLen           = 0;
    uint32_t _rxLastByte      = 0;

    // ── Internal methods ────────────────────────────────────────────────────
    void sendConnectPacket();
    void handleIdentifyResponse(const uint8_t *data, uint8_t dataLen);
    void sendInfoRequest(uint8_t infoType);
    void sendSetPacket(const PendingCommand &cmd);
    void processPacket(const uint8_t *pkt, uint8_t len);
    void handleInfoResponse(const uint8_t *data, uint8_t dataLen);
    void readSerial();
    void sendRemoteTempPacket(float tempC);
    void applyBaudRate(uint32_t baud);
    void restartHandshake();
    void expireWantedLocked(uint32_t now);
};
