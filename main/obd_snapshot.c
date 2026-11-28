// SPDX-License-Identifier: BSD-2-Clause
#include "obd_snapshot.h"
#include "elm_protocol.h"
#include "process_data.h"
#include "can_config.h"
#include "obd_energy.h"

// Factual layouts from dbc/opel_corsa_e_hscan1.dbc; independent decoder.
// Source confidence and Apache-2.0 definition attribution: dbc/README.md.
static const gw_obd_target_t targets[GW_OBD_TARGET_COUNT] = {
    {0x543,4}, {0x583,7}, {0x522,8}, {0x5C3,8}, {0x5A3,8}, {0x3A8,6},
    {0x454,8}, {0x3CE,8}, {0x5A2,7}, {0x5C1,8}, {0x56E,6}, {0x3A8,6},
};
const gw_obd_target_t *gw_obd_target(size_t index)
{
    return index < GW_OBD_TARGET_COUNT ? &targets[index] : NULL;
}

// Logical slot bits retain their existing phone/varstore meanings. Seven slow
// battery/thermal IDs share a low-traffic mask; 0x3A8 is sampled twice per round.
static const gw_obd_window_t windows[GW_OBD_WINDOW_COUNT] = {
    {0x500,0x71c,0x31f},
    {0x3a8,0x7ff,1U<<5},
    {0x454,0x7ff,1U<<6},
    {0x3ce,0x7ff,1U<<7},
    {0x56e,0x7ff,1U<<10},
    {0x3a8,0x7ff,1U<<11},
};

const gw_obd_window_t *gw_obd_window(size_t index)
{
    return index < GW_OBD_WINDOW_COUNT ? &windows[index] : NULL;
}

uint16_t gw_obd_capture(const gw_obd_window_t *window, gw_obd_capture_t *capture,
                        uint16_t id, const uint8_t *data, size_t dlc)
{
    if (!window || !capture || !data || (id & window->mask) != window->filter) return 0;
    for (size_t i=0; i<GW_OBD_TARGET_COUNT; ++i) {
        uint16_t bit = (uint16_t)(1U<<i);
        if (!(window->slots & bit) || (capture->seen & bit) || targets[i].id != id) continue;
        capture->seen |= bit;
        if (gw_obd_publish(id,data,dlc)) capture->usable |= bit;
        return bit;
    }
    return 0;
}

static unsigned motorola(const uint8_t *data, unsigned bit, unsigned length)
{
    unsigned value = 0;
    for (unsigned i = 0; i < length; ++i) {
        value = (value << 1) | ((data[bit / 8] >> (bit % 8)) & 1);
        bit = bit % 8 ? bit - 1 : bit + 15;
    }
    return value;
}
static bool put(size_t id, int32_t value, int32_t lo, int32_t hi)
{
    if (value < lo || value > hi) return false;
    varstore_write(id, value);
    return true;
}
static bool temp(size_t id, unsigned raw, unsigned hi)
{
    return raw <= hi && put(id, ((int32_t)raw - 40) * 1000, -40000, 214000);
}

bool gw_obd_publish(uint16_t id, const uint8_t *d, size_t dlc)
{
    const gw_obd_target_t *target = NULL;
    for (size_t i = 0; i < GW_OBD_TARGET_COUNT; ++i)
        if (targets[i].id == id) { target = &targets[i]; break; }
    if (!target || !d || dlc != target->dlc) return false;
    if (id==0x3A8) return gw_obd_energy_publish(d,dlc);
    unsigned any = 0, all = 255;
    for (size_t i = 0; i < dlc; ++i) { any |= d[i]; all &= d[i]; }
    if (!any || all == 255) return false;
    bool observed = false;
    switch (id) {
    case 0x543: {
        unsigned remaining = motorola(d,7,11), total = motorola(d,23,11);
        if (!total || total > 2045 || remaining > total) break;
        // Vehicle-specific scale selected from the PSA extended-energy layout.
        // Apply 43 Wh/raw to this DLC4 variant regardless of its flag bit.
        varstore_write(GW_VAR_OBD_ENERGY_REMAINING_WH, (int32_t)remaining * 43);
        varstore_write(GW_VAR_OBD_ENERGY_TOTAL_WH, (int32_t)total * 43);
        observed = true;
        break;
    }
    case 0x583: {
        int32_t value;
        if (!gw_elm_hscan_temperature(d,&value)) break;
        varstore_write(GW_VAR_OBD_BATTERY_MIN_MC,value);
        // Existing phone telemetry uses the transport-independent temperature.
        // Preserve the separate OBD observation and its original age.
        varstore_write(GW_VAR_BATTERY_MIN_MC,value);
        observed = true;
        break;
    }
    case 0x522:
        observed |= temp(GW_VAR_OBD_BATTERY_AVERAGE_MC,d[4],250);
        observed |= temp(GW_VAR_OBD_DCDC_MC,d[0],254);
        observed |= put(GW_VAR_OBD_CHARGE_REMAINING_MIN,(int32_t)motorola(d,51,12),0,4093);
        break;
    case 0x5C3: {
        unsigned voltage = motorola(d,7,11), soc = motorola(d,17,10);
        if (voltage < 800 || voltage > 2000) break;
        varstore_write(GW_VAR_OBD_VOLTAGE_MV,(int32_t)voltage * 250);
        // Charging crosses zero through the 11-bit two's-complement boundary.
        // BMS UDS D816 comparisons support 0.4 A/raw.
        int32_t current = (int32_t)motorola(d,12,11);
        if (current & 0x400) current -= 0x800;
        varstore_write(GW_VAR_OBD_CURRENT_MA,current*400);
#if GW_CAN_IS_INFO
        varstore_write(GW_VAR_VOLTAGE_MV,(int32_t)voltage * 250);
#endif
        // INFO CAN owns canonical SOC, RX generations and charge-limit input.
        (void)put(GW_VAR_OBD_SOC_PCT_X10,(int32_t)soc,0,1000);
        observed = true;
        break;
    }
    case 0x5A3: {
        unsigned min = motorola(d,55,14), max = motorola(d,31,14);
        if (min >= 1000 && max <= 5000 && min <= max) {
            varstore_write(GW_VAR_OBD_CELL_MIN_MV,(int32_t)min);
            varstore_write(GW_VAR_OBD_CELL_MAX_MV,(int32_t)max);
            varstore_write(GW_VAR_OBD_CELL_SPREAD_MV,(int32_t)(max-min));
            observed = true;
        }
        observed |= put(GW_VAR_OBD_INSULATION_KOHM,(int32_t)motorola(d,7,16),0,60000);
        break;
    }
    case 0x454:
        observed |= put(GW_VAR_OBD_SOH_CAPACITY_PCT,(int32_t)motorola(d,19,7),0,100);
        observed |= put(GW_VAR_OBD_SOH_RESISTANCE_PCT,(int32_t)motorola(d,28,7),0,100);
        break;
    case 0x3CE:
        observed |= put(GW_VAR_OBD_HVAC_UPSTREAM_MC,(int32_t)d[1]*500-40000,-40000,80000);
        observed |= put(GW_VAR_OBD_HEATER_OUTLET_MC,(int32_t)d[2]*500-40000,-40000,80000);
        observed |= put(GW_VAR_OBD_HEATER_SETPOINT_MC,(int32_t)d[3]*500,0,70000);
        observed |= put(GW_VAR_OBD_EVAPORATOR_SETPOINT_MC,(int32_t)motorola(d,39,5)*500,0,15000);
        observed |= put(GW_VAR_OBD_EVAPORATOR_MC,(int32_t)motorola(d,34,11)*100-40000,-40000,85000);
        observed |= put(GW_VAR_OBD_AIRFLOW_GPS_X10,(int32_t)motorola(d,55,9)*5,0,1700);
        break;
    case 0x5A2:
        observed |= temp(GW_VAR_OBD_COOLANT_MC,d[0],254);
        observed |= temp(GW_VAR_OBD_SHORT_LOOP_MC,d[1],240);
        varstore_write(GW_VAR_OBD_CHILLER_REQUEST,(d[2] >> 7) & 1);
        observed = true;
        break;
    case 0x5C1:
        observed |= temp(GW_VAR_OBD_INVERTER_MC,d[5],254);
        observed |= temp(GW_VAR_OBD_STATOR_MC,d[6],254);
        break;
    case 0x56E:
        observed |= put(GW_VAR_OBD_COMPRESSOR_CURRENT_MA,(int32_t)motorola(d,8,9)*100,0,50000);
        break;
    default: break;
    }
    return observed;
}
