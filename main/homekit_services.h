#pragma once

// ════════════════════════════════════════════════════════════════════════════
// HomeKit service creation and sync — esp-homekit-sdk backend
// ════════════════════════════════════════════════════════════════════════════

#include "cn105_protocol.h"

extern "C" {
#include <hap.h>
}

// ── Service creation (called from homekit_setup during init) ────────────────

/// Create all HomeKit services (thermostat, fan, switches, power meter) and add to accessory.
void homekit_services_create_all(hap_acc_t *acc);

// ── Sync functions (called from main loop every ~2s) ────────────────────────

/// Push CN105 thermostat state to HomeKit characteristics.
void homekit_sync_thermostat(CN105Controller &cn105);

/// Queue coherent thermostat metadata/value publication in the HAP HTTP context.
void homekit_reconcile_temperature_metadata(CN105Controller& cn105);

/// Push CN105 fan state to HomeKit characteristics.
void homekit_sync_fan(CN105Controller &cn105);

/// Push CN105 mode switch states to HomeKit characteristics.
void homekit_sync_switches(CN105Controller &cn105);

/// Push CN105 input power and energy to the Power Meter service.
void homekit_sync_power_meter(CN105Controller &cn105);

// ── Per-service creation (internal, called from create_all) ─────────────────

// The optional services return the added service, or nullptr on failure, so
// create_all can pin its IIDs to a fixed slot (hk_service_slots.h).
void homekit_create_thermostat(hap_acc_t *acc);
hap_serv_t *homekit_create_fan(hap_acc_t *acc);
hap_serv_t *homekit_create_fan_auto_switch(hap_acc_t *acc);
hap_serv_t *homekit_create_fan_mode_switch(hap_acc_t *acc);
hap_serv_t *homekit_create_dry_mode_switch(hap_acc_t *acc);
hap_serv_t *homekit_create_vane_switch(hap_acc_t *acc);
hap_serv_t *homekit_create_power_meter(hap_acc_t *acc);

// ── CN105 controller reference (set during init, used by callbacks) ─────────
/// Must be set before any write callbacks fire.
void homekit_services_set_controller(CN105Controller *ctrl);
