#include "homekit_services.h"
#include "logging.h"
#include "esp_utils.h"

extern "C" {
#include <hap.h>
#include <hap_apple_chars.h>
}

static const char *TAG = "hk_power";

// ═══════════════════════════════════════════════════════════════════════════
// Power Meter
// ═══════════════════════════════════════════════════════════════════════════
//
// HAP defines no power or energy characteristic, so this service carries two
// widely supported vendor characteristics: instantaneous power (W) and total
// energy (kWh). HomeKit apps and controllers that know them show both; Apple's
// Home app ignores the service and the characteristics, so it shows nothing
// new and the thermostat is unaffected.
//
// The service type is a private UUID: no Apple service fits, and borrowing
// Outlet would put a fake plug in the Home app.

#define POWER_METER_SERV_UUID  "ABA0B072-3597-4B13-82E2-EFB290DEE6D4"
#define POWER_CHAR_UUID_WATT   "E863F10D-079E-48FF-8F27-9C2605A29F52"
#define POWER_CHAR_UUID_KWH    "E863F10C-079E-48FF-8F27-9C2605A29F52"

static hap_char_t *s_watt = nullptr;
static hap_char_t *s_kwh  = nullptr;
static uint32_t    s_lastSync = 0;

hap_serv_t *homekit_create_power_meter(hap_acc_t *acc)
{
    hap_serv_t *serv = hap_serv_create(const_cast<char*>(POWER_METER_SERV_UUID));
    if (!serv) {
        LOG_ERROR("[HK:Power] Failed to create service");
        return nullptr;
    }

    // Order matters: HK_SLOT_SIZE[HK_SLOT_POWER] counts these three.
    s_watt = hap_char_float_create(const_cast<char*>(POWER_CHAR_UUID_WATT),
                                   HAP_CHAR_PERM_PR | HAP_CHAR_PERM_EV, 0.0f);
    s_kwh  = hap_char_float_create(const_cast<char*>(POWER_CHAR_UUID_KWH),
                                   HAP_CHAR_PERM_PR | HAP_CHAR_PERM_EV, 0.0f);
    if (!s_watt || !s_kwh) {
        LOG_ERROR("[HK:Power] Failed to create characteristics");
        if (s_watt) hap_char_delete(s_watt);
        if (s_kwh) hap_char_delete(s_kwh);
        s_watt = s_kwh = nullptr;
        hap_serv_delete(serv);
        return nullptr;
    }
    // Ranges match the 16-bit fields in the CN105 0x06 reply.
    hap_char_float_set_constraints(s_watt, 0.0f, 65535.0f, 1.0f);
    hap_char_float_set_constraints(s_kwh,  0.0f, 6553.5f, 0.1f);
    hap_serv_add_char(serv, s_watt);
    hap_serv_add_char(serv, s_kwh);
    hap_serv_add_char(serv, hap_char_name_create(const_cast<char*>("Power Meter")));

    hap_acc_add_serv(acc, serv);
    LOG_INFO("[HK:Power] Service created (power W, energy kWh)");
    return serv;
}

void homekit_sync_power(CN105Controller &cn105)
{
    if (!s_watt) return;   // not built this boot (hkHidden)
    uint32_t now = uptime_ms();
    if (now - s_lastSync < 2000) return;
    s_lastSync = now;

    // Hold the last reading while the link is down rather than report 0 W:
    // a drop to zero would read as the unit switching off.
    if (!cn105.isHealthy()) return;

    const CN105State st = cn105.getState();
    if (!st.energyValid) return;   // unit does not meter; both stay 0

    // hap_char_update_val() only notifies controllers when the value changed.
    hap_val_t w; w.f = (float)st.inputPowerW;
    hap_char_update_val(s_watt, &w);
    hap_val_t k; k.f = st.energyKwh;
    hap_char_update_val(s_kwh, &k);
}
