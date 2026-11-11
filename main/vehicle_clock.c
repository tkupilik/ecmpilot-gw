// SPDX-License-Identifier: BSD-2-Clause
#include "vehicle_clock.h"
#include "process_data.h"
#include <stdio.h>

static bool leap(unsigned y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }
static unsigned days_in(unsigned y, unsigned m)
{
    static const unsigned days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return days[m - 1] + (m == 2 && leap(y));
}

bool gw_vehicle_clock_receive(unsigned y, unsigned m, unsigned d, unsigned h, unsigned min)
{
    uint32_t generation=(uint32_t)varstore_read(GW_VAR_BSI_CLOCK_RX_GENERATION,0,0);
    varstore_invalidate(GW_VAR_BSI_CLOCK_RX_GENERATION);
    if (y < 2000 || y > 2125 || m < 1 || m > 12 || d < 1 || d > days_in(y,m) || h > 23 || min > 59) {
        varstore_invalidate(GW_VAR_BSI_CLOCK_MINUTE);
        return false;
    }
    uint32_t days = d - 1;
    for (unsigned a = 2000; a < y; ++a) days += leap(a) ? 366 : 365;
    for (unsigned a = 1; a < m; ++a) days += days_in(y,a);
    uint32_t value = days * 1440U + h * 60U + min;
    varstore_snapshot_t old = varstore_inspect(GW_VAR_BSI_CLOCK_MINUTE,0);
    // Preserve the minute edge while repeated one-second CAN frames arrive.
    if (!old.raw_valid || (uint32_t)old.raw_value != value || old.raw_age_ms >= 120000)
        varstore_write(GW_VAR_BSI_CLOCK_MINUTE,(int32_t)value);
    varstore_write(GW_VAR_BSI_CLOCK_RX_GENERATION,generation>=INT32_MAX ? 1 : (int32_t)generation+1);
    return true;
}

bool gw_vehicle_clock_read(uint32_t *minute, uint32_t *second, uint32_t *age_ms)
{
    varstore_snapshot_t rx = varstore_inspect(GW_VAR_BSI_CLOCK_RX_GENERATION,0);
    varstore_snapshot_t anchor = varstore_inspect(GW_VAR_BSI_CLOCK_MINUTE,0);
    varstore_snapshot_t after = varstore_inspect(GW_VAR_BSI_CLOCK_RX_GENERATION,0);
    if (!rx.raw_valid || !after.raw_valid || rx.raw_value != after.raw_value || !anchor.raw_valid ||
        anchor.raw_value < 0 || anchor.raw_age_ms == UINT32_MAX) return false;
    *minute = (uint32_t)anchor.raw_value + anchor.raw_age_ms / 60000U;
    *second = anchor.raw_age_ms / 1000U % 60U;
    *age_ms = rx.raw_age_ms;
    return true;
}

unsigned gw_vehicle_clock_weekday(uint32_t minute) { return (minute / 1440U + 5) % 7; }

bool gw_vehicle_clock_format(uint32_t minute, char output[17])
{
    unsigned days = minute / 1440U, y = 2000, m = 1;
    while (y <= 2125 && days >= (leap(y) ? 366U : 365U)) { days -= leap(y) ? 366 : 365; ++y; }
    if (y > 2125) return false;
    while (days >= days_in(y,m)) { days -= days_in(y,m); ++m; }
    snprintf(output,17,"%04u-%02u-%02uT%02u:%02u",y%10000,m%13,(days+1)%32,
        (unsigned)(minute%1440/60),(unsigned)(minute%60));
    return true;
}

cJSON *gw_vehicle_clock_json(void)
{
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    uint32_t minute, second, age; char text[17];
    if (gw_vehicle_clock_read(&minute,&second,&age) && gw_vehicle_clock_format(minute,text)) {
        cJSON_AddStringToObject(j,"local",text);
        cJSON_AddNumberToObject(j,"second",second);
        cJSON_AddNumberToObject(j,"age_ms",age);
    } else cJSON_AddNullToObject(j,"local");
    return j;
}
