// SPDX-License-Identifier: BSD-2-Clause
#include "obd_energy.h"
#include "cJSON.h"
#include "process_data.h"
#include "esp_timer.h"
#include <limits.h>
#include <string.h>

// Single writer: existing ELM owner. No task, allocation or persistent writes.
static struct {
    uint64_t used, recovered;
    int64_t balance;
    uint32_t epoch, sequence;
    uint8_t previous[3];
    bool baseline;
} meter;

void gw_obd_energy_init(void) { memset(&meter, 0, sizeof(meter)); }

static void write64(size_t lo, uint64_t value, uint64_t now)
{
    varstore_write_at(lo, (int32_t)(uint32_t)value, now);
    varstore_write_at(lo+1, (int32_t)(uint32_t)(value >> 32), now);
}

bool gw_obd_energy_publish(const uint8_t *d, size_t dlc)
{
    if (!d || dlc != 6) return false;
    unsigned any=0, all=255;
    for (size_t i=0;i<dlc;++i) { any|=d[i]; all&=d[i]; }
    if (!any || all==255) return false;
    uint64_t now=(uint64_t)esp_timer_get_time()/1000;
    uint8_t net=d[0]>>1, used=d[1]>>1, recovered=d[2]>>1;
    unsigned du=((unsigned)used+128-meter.previous[1])&127U;
    unsigned dr=((unsigned)meter.previous[2]+128-recovered)&127U;
    int db=(int)(((unsigned)net+192-meter.previous[0])&127U)-64;
    // Always extend from the previous usable frame, independent of timing,
    // inferred power or ELM connection lifetime.
    bool continuous=meter.baseline;
    if (continuous) {
        meter.used+=(uint64_t)du*2;
        meter.recovered+=(uint64_t)dr*2;
        meter.balance+=(int64_t)db*2;
    } else {
        ++meter.epoch;
    }
    meter.previous[0]=net; meter.previous[1]=used; meter.previous[2]=recovered;
    meter.baseline=true;
    // Odd revision marks the multi-field VS publication in progress.
    meter.sequence=(meter.sequence+2)&INT32_MAX;
    if (!meter.sequence) { meter.sequence=2; ++meter.epoch; }
    varstore_write_at(GW_VAR_ENERGY_SEQUENCE,(int32_t)meter.sequence-1,now);
    write64(GW_VAR_ENERGY_USED_LO,meter.used,now);
    write64(GW_VAR_ENERGY_RECOVERED_LO,meter.recovered,now);
    write64(GW_VAR_ENERGY_BALANCE_LO,(uint64_t)meter.balance,now);
    varstore_write_at(GW_VAR_ENERGY_EPOCH,(int32_t)meter.epoch,now);
    varstore_write_at(GW_VAR_ENERGY_CONTINUOUS,continuous,now);
    // Raw fields retain CAN byte order (legacy wire names), independently of totals.
    varstore_write_at(GW_VAR_ENERGY_RAW_USED,net,now);
    varstore_write_at(GW_VAR_ENERGY_RAW_BALANCE,used,now);
    varstore_write_at(GW_VAR_ENERGY_RAW_RECOVERED,recovered,now);
    varstore_write_at(GW_VAR_ENERGY_RAW_BYTE4,d[3],now);
    varstore_write_at(GW_VAR_ENERGY_RAW_SOE,((unsigned)d[4]<<2)|(d[5]>>6),now);
    varstore_write_at(GW_VAR_ENERGY_SEQUENCE,(int32_t)meter.sequence,now);
    return true;
}

static uint64_t read64(size_t lo)
{
    return (uint32_t)varstore_inspect(lo,0).value |
        ((uint64_t)(uint32_t)varstore_inspect(lo+1,0).value<<32);
}
cJSON *gw_obd_energy_json(void)
{
    varstore_snapshot_t before=varstore_inspect(GW_VAR_ENERGY_SEQUENCE,0);
    cJSON *j=cJSON_CreateObject();
    if (!before.has_value || (before.value&1)) return j;
    cJSON_AddNumberToObject(j,"sequence",before.value);
    cJSON_AddNumberToObject(j,"epoch",varstore_inspect(GW_VAR_ENERGY_EPOCH,0).value);
    cJSON_AddNumberToObject(j,"age_ms",before.age_ms);
    cJSON_AddBoolToObject(j,"continuous",varstore_inspect(GW_VAR_ENERGY_CONTINUOUS,0).value!=0);
    cJSON_AddNumberToObject(j,"used_wh",(double)read64(GW_VAR_ENERGY_USED_LO));
    cJSON_AddNumberToObject(j,"recovered_wh",(double)read64(GW_VAR_ENERGY_RECOVERED_LO));
    cJSON_AddNumberToObject(j,"balance_wh",(double)(int64_t)read64(GW_VAR_ENERGY_BALANCE_LO));
    cJSON *raw=cJSON_AddArrayToObject(j,"raw");
    for (size_t i=GW_VAR_ENERGY_RAW_USED;i<=GW_VAR_ENERGY_RAW_SOE;++i)
        cJSON_AddItemToArray(raw,cJSON_CreateNumber(varstore_inspect(i,0).value));
    varstore_snapshot_t odo=varstore_inspect(GW_VAR_ODOMETER_KM_X10,0);
    if (odo.has_value && odo.raw_valid) {
        cJSON_AddNumberToObject(j,"odometer_km",odo.value/10.0);
        cJSON_AddNumberToObject(j,"odometer_age_ms",odo.age_ms);
    }
    varstore_snapshot_t after=varstore_inspect(GW_VAR_ENERGY_SEQUENCE,0);
    if (after.value!=before.value) {
        cJSON_Delete(j); return cJSON_CreateObject();
    }
    return j;
}
