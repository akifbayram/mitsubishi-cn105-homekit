#pragma once

#include <cstdint>

// ════════════════════════════════════════════════════════════════════════════
// HomeKit (HAP) initialization and management — esp-homekit-sdk backend
// ════════════════════════════════════════════════════════════════════════════

#ifdef __cplusplus
extern "C" {
#endif

/// Initialize HAP framework: create accessory, services, register callbacks,
/// and start the HAP HTTP server (port from CONFIG_HAP_HTTP_SERVER_PORT, 8080;
/// clients discover it via the _hap._tcp mDNS record).
/// Call after NVS, WiFi, and CN105 are initialized.
/// Returns true on success, false if HAP failed to start.
bool homekit_init(const char* name, const char* manufacturer,
                  const char* model, const char* serialNumber,
                  const char* fwRevision, const char* mdnsHostname);

/// Generate (or load from NVS) the 8-digit setup code, then set it on HAP.
void homekit_generate_setup_code(void);

/// Get the X-HM:// setup payload URI (for QR code). Caller must NOT free.
const char* homekit_get_setup_payload(void);

/// Get the formatted setup code (XXX-XX-XXX). Caller must NOT free.
const char* homekit_get_setup_code(void);

/// Get the number of paired controllers.
int homekit_get_controller_count(void);

/// Remove all HomeKit pairings and reboot. Returns false when HomeKit isn't
/// running (nothing was reset); on success the device reboots shortly after.
/// The persistent pairing latch clears when HAP reports reset completion.
bool homekit_reset_pairings(void);

/// Get a human-readable status string reflecting the current HAP state.
const char* homekit_get_status_string(void);

/// True once homekit_init() has fully succeeded (HAP server running).
bool homekit_is_started(void);

// Mode capability mask the HAP accessory database was built with at boot.
// Differs from settings.get().modeMask after a web-UI change until restart.
uint8_t homekit_get_boot_mode_mask(void);

// Whether the Vane Switch service was built at boot (vane_switch_service_wanted
// over the boot-time flag and Vane Type). Differs from the saved flag after a
// web-UI change until restart.
bool homekit_get_boot_vane_switch(void);

// The hkHidden value the services were built with this boot (HK_SVC_* bits,
// hk_service_slots.h). Differs from settings.get().hkHidden after a web-UI
// change until restart.
uint8_t homekit_get_boot_hidden(void);

// Whether the Power Meter service was built at boot. Differs from
// settings.get().powerMeter after a web-UI change until restart.
bool homekit_get_boot_power_meter(void);

// Installed temperature metadata, in canonical half-degrees (target, heat, cool).
struct HomekitTemperatureMetadata {
    int16_t min2[3], max2[3];
    uint8_t step2[3];
};
/// Called in the HAP HTTP context (or before hap_start) after installation.
/// Reconciles metadata and service shape in a single configuration update.
void homekit_record_temperature_metadata(const HomekitTemperatureMetadata& metadata);

/// Reconcile the live HAP service shape (mode-gated services + Remote Sensor
/// accessory presence) against the shape recorded in NVS, bumping the HAP
/// config number on mismatch so paired Home apps refresh their cached
/// accessory database. Runs after hap_start(). No-op before HomeKit has
/// started.
void homekit_reconcile_service_shape(void);

/// Record the live HAP service shape in NVS WITHOUT bumping the config
/// number. Use after a runtime mutation whose SDK call already requested c#
/// (hap_add_bridged_accessory does). This does not acknowledge temperature
/// metadata: that requires a successful enqueue observed by reconciliation.
void homekit_record_service_shape(void);

#ifdef __cplusplus
}
#endif
