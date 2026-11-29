// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "cJSON.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { GW_CHARGE_SCHEDULE_SLOTS = 8 };
esp_err_t gw_charge_schedule_init(void);
void gw_charge_schedule_tick(void);
cJSON *gw_charge_schedule_json(void);
esp_err_t gw_charge_schedule_save(const cJSON *args, const char **reason);
void gw_charge_schedule_completed(bool pause, int result, bool mode_submitted);
bool gw_charge_schedule_permitted(bool pause);
bool gw_charge_schedule_blocks_sleep(void);
bool gw_charge_schedule_can_pause(void);
bool gw_charge_schedule_claim_pause(uint16_t mode);
bool gw_charge_schedule_resume_current(void);
void gw_charge_schedule_manual_override(void);
#ifdef __cplusplus
}
#endif
