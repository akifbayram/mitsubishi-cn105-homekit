#include "homekit_services.h"
#include "logging.h"
#include "esp_utils.h"

extern "C" {
#include <hap.h>
#include <hap_apple_chars.h>
}

static const char *TAG = "hk_meter";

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
//
// Controllers that record energy treat the total as a counter that only
// rises, so a 0 served before the unit's first reading would read as a meter
// reset and add the whole lifetime total again. Until the first reading of a
// boot both reads fail with "unable to communicate" instead of answering 0.

#define POWER_METER_SERV_UUID  "ABA0B072-3597-4B13-82E2-EFB290DEE6D4"
#define POWER_METER_UUID_WATT  "E863F10D-079E-48FF-8F27-9C2605A29F52"
#define POWER_METER_UUID_KWH   "E863F10C-079E-48FF-8F27-9C2605A29F52"

static hap_char_t *s_watt = nullptr;
static hap_char_t *s_kwh  = nullptr;
static hap_char_t *s_statusActive = nullptr;
static bool        s_haveReading = false;   // a reading reached the characteristics this boot
static uint32_t    s_lastSync = 0;

// Runs on the HAP task; s_haveReading is a one-way latch set by the main loop.
static int power_meter_read_cb(hap_char_t *hc, hap_status_t *status_code, void *, void *)
{
    if ((hc == s_watt || hc == s_kwh) && !s_haveReading) {
        *status_code = HAP_STATUS_COMM_ERR;
        return HAP_FAIL;
    }
    *status_code = HAP_STATUS_SUCCESS;
    return HAP_SUCCESS;
}

hap_serv_t *homekit_create_power_meter(hap_acc_t *acc)
{
    hap_serv_t *serv = hap_serv_create(const_cast<char*>(POWER_METER_SERV_UUID));
    if (!serv) {
        LOG_ERROR("[HK:Meter] Failed to create service");
        return nullptr;
    }

    // Order matters: HK_SLOT_SIZE[HK_SLOT_POWER_METER] counts these four.
    s_watt = hap_char_float_create(const_cast<char*>(POWER_METER_UUID_WATT),
                                   HAP_CHAR_PERM_PR | HAP_CHAR_PERM_EV, 0.0f);
    s_kwh  = hap_char_float_create(const_cast<char*>(POWER_METER_UUID_KWH),
                                   HAP_CHAR_PERM_PR | HAP_CHAR_PERM_EV, 0.0f);
    s_statusActive = hap_char_status_active_create(false);
    hap_char_t *name = hap_char_name_create(const_cast<char*>("Power Meter"));
    if (!s_watt || !s_kwh || !s_statusActive || !name) {
        LOG_ERROR("[HK:Meter] Failed to create characteristics");
        if (s_watt) hap_char_delete(s_watt);
        if (s_kwh) hap_char_delete(s_kwh);
        if (s_statusActive) hap_char_delete(s_statusActive);
        if (name) hap_char_delete(name);
        s_watt = s_kwh = s_statusActive = nullptr;
        hap_serv_delete(serv);
        return nullptr;
    }
    // Ranges match the 16-bit fields in the CN105 0x06 reply.
    hap_char_float_set_constraints(s_watt, 0.0f, 65535.0f, 1.0f);
    hap_char_float_set_constraints(s_kwh,  0.0f, 6553.5f, 0.1f);
    hap_serv_add_char(serv, s_watt);
    hap_serv_add_char(serv, s_kwh);
    hap_serv_add_char(serv, s_statusActive);
    hap_serv_add_char(serv, name);
    hap_serv_set_read_cb(serv, power_meter_read_cb);

    hap_acc_add_serv(acc, serv);
    LOG_INFO("[HK:Meter] Service created (power W, energy kWh)");
    return serv;
}

static void set_status_active(bool active)
{
    const hap_val_t *cur = hap_char_get_val(s_statusActive);
    if (cur && cur->b == active) return;
    hap_val_t v; v.b = active;
    hap_char_update_val(s_statusActive, &v);
}

void homekit_sync_power_meter(CN105Controller &cn105)
{
    if (!s_watt) return;   // not built this boot (powerMeter setting off)
    uint32_t now = uptime_ms();
    if (now - s_lastSync < 2000) return;
    s_lastSync = now;

    // While the link is down the last reading stays (a drop to 0 W would read
    // as the unit switching off) and StatusActive says it is stale.
    const CN105State st = cn105.getEffectiveState();
    if (!cn105.isHealthy() || !st.meterValid) {
        set_status_active(false);
        return;
    }

    // hap_char_update_val() only notifies controllers when the value changed,
    // so the first sync after a link recovery needs no forcing.
    hap_val_t w; w.f = (float)st.inputPowerW;
    hap_char_update_val(s_watt, &w);
    hap_val_t k; k.f = st.energyKwh;
    hap_char_update_val(s_kwh, &k);
    s_haveReading = true;
    set_status_active(true);
}
