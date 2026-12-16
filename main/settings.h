#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <nvs_flash.h>
#include "logging.h"
#include "branding.h"
#include "ble_config.h"
#include "mode_caps.h"
#include "cn105_baud.h"
#include "vane_preset.h"
#include "hk_service_slots.h"
#include "setpoint_range.h"

// Bump when a stored key's meaning or encoding changes, and add a
// `if (storedVer < N) { ...migrate... }` branch in SettingsStore::begin().
// The version has been written since it was introduced, so a device that
// reports 0 predates it (treat as "oldest known layout"). Adding a NEW key
// with a sane default does NOT need a bump — absent keys already fall back
// to defaults on load.
//
// RENAMING a key needs neither a bump nor a branch: add {"oldKey","newKey"}
// to KEY_MIGRATIONS in settings.cpp (RevK `.old=` pattern). On the next boot
// the stored value moves to the new key (type-generic copy) and the old key
// is erased — existing devices keep the setting instead of silently
// resetting to the default.
inline constexpr uint8_t SETTINGS_SCHEMA_VERSION = 1;

// ── Room-sensor blending ────────────────────────────────────────────────────
// Stable member-bit assignment shared by roomMembers, the roomOffsets index,
// the web UI, and NVS. Never renumber: the mask and offsets persist.
//   bit 0        = heat pump internal thermistor
//   bit 1        = Serin Link dial sensor
//   bit 2 + i    = BLE sensor slot i
inline constexpr int ROOM_MAX_BLE_SENSORS = 4;
inline constexpr int ROOM_MEMBER_INTERNAL = 0;
inline constexpr int ROOM_MEMBER_LINK     = 1;
inline constexpr int ROOM_MEMBER_BLE0     = 2;
inline constexpr int ROOM_MEMBER_COUNT    = ROOM_MEMBER_BLE0 + ROOM_MAX_BLE_SENSORS;
inline constexpr int8_t ROOM_OFFSET_MAX_TENTHS = 99;   // ±9.9 °C

// One configured BLE sensor. addr empty = free slot. Fixed-size so the whole
// list round-trips NVS as a single blob.
struct BleSensorCfg {
    char addr[18];   // "AA:BB:CC:DD:EE:FF" or "" (empty slot)
    char name[24];   // user-assigned display name
};

struct DeviceSettings {
    LogLevel logLevel    = LOG_LEVEL_INFO;
    uint32_t pollMs      = 2000;
    uint32_t cn105Baud   = CN105_BAUD_DEFAULT;  // 2400 or 9600 (cn105_baud.h)
    char     deviceName[32] = BRAND_NAME;
    // One extra name the web UI answers to (web_security.h), for a device
    // reached by a name on the user's own DNS. Empty = none.
    char     trustedHost[64] = "";
    float    heatingThreshold = 20.0f;  // AUTO mode heating target
    float    coolingThreshold = 25.0f;  // AUTO mode cooling target
    // Night gate location (solar.h). NAN = unset: the SL2 night bits are
    // never asserted until the user sets a location in the web UI.
    float    latitude  = NAN;
    float    longitude = NAN;
    // Night wake-brightness ceiling the paired dials dim to, percent (5..60
    // at the web edge; wire allows 1..100). Declared on every STATE while the
    // gate runs, so "default" is simply this value's default.
    uint8_t  nightCeilPct = 20;
    // Night gate edge offsets, minutes (±180, clamped at the web edge).
    // Positive dusk = night starts later after civil dusk; positive dawn =
    // night ends later after civil dawn. 0/0 = raw civil twilight.
    int16_t  nightDuskOffMin = 0;
    int16_t  nightDawnOffMin = 0;
    bool     useFahrenheit = false;     // Web UI display unit
    bool     betaChannel = false;      // Update check also reads the beta manifest
    char     setupCode[9] = "";        // HomeKit pairing code (8 digits)
    bool     homekitPaired = false;    // Latched until an explicit pairing reset
    // This device has fed the heat pump a remote temperature at some point.
    // Latched for good on the first send (main.cpp); gates the first-connect
    // clear of a value the pump kept across a restart (cn105 enableBootClear).
    bool     remoteEverFed = false;
    // true = the heat pump's own controller (wall controller, IR remote) last
    // set the Auto operating point; the dual-setpoint engine stays off until
    // this device writes the band again (auto_band.h). Persisted so a reboot
    // neither re-imposes a band on a wall user nor silences a HomeKit one.
    bool     autoOwnerUnit = false;
    // Auto setpoint mode: false = Range (a heating/cooling band this device
    // steers), true = Single (the unit's native setpoint, edited directly).
    // begin() defaults fresh installations to Single and upgrades to Range;
    // an explicit saved choice wins. Range is the fallback if storage cannot
    // be opened. Behaviour follows autoSingleBoot() until the next restart:
    // HomeKit's database is fixed once it starts.
    bool     autoSingleSetpoint = false;
    bool     wifiChangePending = false; // True after WiFi creds changed via web UI (shorter fallback timeout)
    uint8_t  vaneConfig = 2;          // Vane Type: VANE_TYPE_* (vane_preset.h)
    // Vane Switch (vane_preset.h): an opt-in HomeKit switch that applies vaneOn
    // when turned on and vaneOff when turned off. The service set is fixed at
    // boot, so the flag takes effect at the next restart; the presets apply
    // immediately. Never cleared by a Vane Type change.
    bool     vaneSwitch = false;
    VanePreset vaneOn  = VANE_PRESET_ON_DEFAULT;
    VanePreset vaneOff = VANE_PRESET_OFF_DEFAULT;
    // HomeKit services the owner removed (hk_service_slots.h): HK_SVC_* bits,
    // bit set = not built. NVS "hkHidden", a stable contract: bit 0 Fan,
    // bit 1 Fan Auto, bit 2 Fan Mode, bit 3 Dry Mode, never renumbered.
    // 0 (also a missing key and Factory Reset) shows every service. Takes
    // effect at the next restart; modeMask still gates Fan Mode and Dry Mode.
    uint8_t  hkHidden = 0;
    // Power Meter service (homekit_power_meter.cpp), off unless the owner
    // turns it on. NVS "pwrMeter". Takes effect at the next restart.
    bool     powerMeter = false;
    uint8_t  modeMask = MODE_CAP_ALL; // MODE_CAP_* bits — operating modes this unit supports (mode_caps.h)
    // Which source drives the heat pump's room temperature. Outside the BLE
    // ifdef on purpose: a build without BLE still chooses Internal vs Link.
    // DERIVED from (roomMode, roomSingle) on every save — kept stored so the
    // Serin Link dial (sl2_room_src) and a firmware downgrade keep working.
    uint8_t  roomSource = 0;              // enum sl2_room_src
    // DERIVED like roomSource (see room_source_id_derived); stored so a
    // per-dial Link pin survives a reboot. 0 = Internal.
    uint64_t roomSourceId = 0;            // protocol-v4 canonical source id
    uint16_t roomStaleTimeoutS = 600;     // Seconds before a source is stale (30-3600)
    // Blending model. Single mode reproduces the legacy one-source behavior;
    // Average mode feeds the equal-weight mean of the checked members.
    uint8_t  roomMode = 0;                // 0 = single, 1 = average
    uint8_t  roomSingle = 0;              // single-mode pick, ROOM_MEMBER_* bit index
    uint8_t  roomMembers = 0;             // average-mode membership bitmask
    int8_t   roomOffsets[ROOM_MEMBER_COUNT] = {0};  // tenths °C, ±ROOM_OFFSET_MAX_TENTHS
#ifdef BLE_ENABLE
    bool     bleEnabled = false;          // Master BLE on/off (lazy NimBLE init)
    // Legacy single-sensor key, kept in lockstep with bleSensors[0].addr so a
    // downgrade to <= the pre-averaging firmware keeps its sensor.
    char     bleSensorAddr[18] = "";      // "AA:BB:CC:DD:EE:FF" or empty
    BleSensorCfg bleSensors[ROOM_MAX_BLE_SENSORS] = {};
#endif
};

// (roomMode, roomSingle) -> the legacy sl2_room_src enum the dial speaks.
// Averaging maps to Internal by contract (the dial has no "average" concept).
uint8_t room_source_derived(const DeviceSettings &s);

// The inverse, for legacy-enum writers (dial edit, old web command): a pick
// is a single-mode selection; BLE maps to the first CONFIGURED slot (slot 0
// may be empty after a remove), or to internal when none is configured.
uint8_t room_single_from_legacy(uint8_t src);

// roomSourceId is DERIVED from (roomMode, roomSingle) exactly like roomSource,
// on load and on every save. The stored value carries one thing that pair
// cannot encode — which Link dial a per-dial pin chose — so callers that set a
// pin write roomSourceId; every other writer just sets roomMode/roomSingle.
uint64_t room_source_id_derived(const DeviceSettings &s);
uint64_t room_sensor_id_from_addr(const char *addr);

// "AA:BB:CC:DD:EE:FF" (any case) -> 6 bytes. The single acceptance rule for a
// sensor address: BleSensor's slot validation and the room-source id share it,
// so a slot can never be rejected as a sensor yet still name a source.
bool mac_from_str(const char *s, uint8_t out[6]);

// A member's calibration offset, in tenths °C. Every path that feeds the heat
// pump goes through these — the Average blend AND both single-source paths —
// so an offset means the same thing in either mode. Out-of-range bits read as
// no offset rather than off the end of the array.
inline int room_offset_dc(const DeviceSettings &s, int bit) {
    return (bit >= 0 && bit < ROOM_MEMBER_COUNT) ? s.roomOffsets[bit] : 0;
}
inline float room_apply_offset(const DeviceSettings &s, int bit, float t) {
    return t + room_offset_dc(s, bit) / 10.0f;
}

struct SetpointSettings {
    SetpointRange::Preferences preferences{};
    SetpointRange::Band band{40, 50};
    bool autoOwnerUnit = false;
    SetpointRange::Encoding lastEncoding = SetpointRange::Encoding::Unknown;
};

class SettingsStore {
public:
    void begin();
    void save();
    SetpointSettings setpointSettings() const;
    // False for malformed/unknown storage or an unconfirmed failed restoration.
    // Only an explicit checked save repairs unavailable policy.
    bool setpointSettingsAvailable() const;
    // Structural persistence validation retains manual intent across encoding changes.
    // The coordinator validates deliberate edits against the current encoding.
    bool saveSetpointSettings(const SetpointSettings& next);
    SetpointRange::Detection detectedRanges() const;
    bool saveDetectedRanges(const SetpointRange::Detection& next);
    // Checked save of the Auto setpoint mode: on failure the saved choice stays
    // as it was, so the caller can report it and the user can retry.
    bool saveAutoSingle(bool single);
    // Boot-latched before factory erase; all normal NVS writers must stop.
    static void beginFactoryReset();
    static bool isFactoryResetting();
    DeviceSettings& get() { return _settings; }
    const DeviceSettings& get() const { return _settings; }
    // The Auto setpoint mode this boot runs. Written once by begin(), before
    // any other task starts, so every surface agrees until the next restart.
    bool autoSingleBoot() const { return _autoSingleBoot; }
    // Bumped on every save() — lets consumers poll "did settings change?"
    // with one integer compare instead of per-field compares each loop tick.
    uint32_t generation() const { return _generation; }
private:
    void runKeyMigrations();
    void syncSetpointViews();
    bool saveSetpointSettingsLocked(const SetpointSettings& next);
    bool saveAutoSingleLocked(bool single);
    SetpointSettings _setpoint;
    SetpointRange::Detection _detected{};
    bool _setpointAvailable = false;
    bool _setpointStored = false;
    bool _autoSingleBoot = false;
    bool _autoSingleStored = false;
    nvs_handle_t _handle = 0;
    DeviceSettings _settings;
    uint32_t _generation = 0;
};

extern SettingsStore settings;
