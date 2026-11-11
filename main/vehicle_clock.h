// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
// Vehicle wall-clock fields are treated as GMT, never converted to a real zone.
bool gw_vehicle_clock_receive(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute);
bool gw_vehicle_clock_read(uint32_t *minute, uint32_t *second, uint32_t *age_ms);
bool gw_vehicle_clock_format(uint32_t minute, char output[17]);
unsigned gw_vehicle_clock_weekday(uint32_t minute); // Monday=0.
cJSON *gw_vehicle_clock_json(void);
