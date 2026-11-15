// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "esp_err.h"
#include "cJSON.h"
#include "elm_protocol.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { GW_ELM_SCAN = 1, GW_ELM_READ_TEMPERATURE = 2, GW_ELM_LISTEN_HSCAN = 3, GW_ELM_SNAPSHOT = 4, GW_ELM_LIVE = 5, GW_ELM_SCAN_CAPACITY = 6 };
enum { GW_ELM_IDLE, GW_ELM_STARTING, GW_ELM_SCANNING, GW_ELM_CONNECTING,
       GW_ELM_DISCOVERING, GW_ELM_INITIALIZING, GW_ELM_READING, GW_ELM_STOPPING,
       GW_ELM_DONE, GW_ELM_FAILED };
esp_err_t gw_elm_init(void);
esp_err_t gw_elm_start(void);
esp_err_t gw_elm_save(const cJSON *json, const char **reason);
esp_err_t gw_elm_request(int operation);
// Compare-and-start scan: a repeated UDP request cannot start a second scan.
esp_err_t gw_elm_scan(uint32_t expected_generation);
cJSON *gw_elm_phone_json(void);
// CPU0 owner calls this to admit/coalesce refresh events through normal guards.
void gw_elm_refresh_poll(void);
bool gw_elm_live_active(uint64_t now_ms);
void gw_elm_live_poll(uint64_t now_ms);
esp_err_t gw_elm_live_save(const cJSON *args, const char *client, uint64_t now_ms, const char **reason);
cJSON *gw_elm_json(void);
#ifdef __cplusplus
}
#endif
