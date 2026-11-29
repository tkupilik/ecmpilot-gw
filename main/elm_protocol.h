// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char text[512];
    size_t used;
    bool ready, overflow, invalid, reset_banner;
    uint8_t invalid_byte;
    uint16_t reset_nuls;
} gw_elm_response_t;

typedef enum {
    GW_ELM_NONE, GW_ELM_RUNNING, GW_ELM_OK, GW_ELM_NO_DATA,
    GW_ELM_TIMEOUT, GW_ELM_BLE_ERROR, GW_ELM_PROFILE_ERROR,
    GW_ELM_ADAPTER_ERROR, GW_ELM_NEGATIVE, GW_ELM_BAD_RESPONSE,
    GW_ELM_OVERFLOW, GW_ELM_SECURITY_REQUIRED, GW_ELM_MEMORY_ERROR,
} gw_elm_result_t;

// Compact varstore representation; full filter arguments remain in the failure log.
int gw_elm_command_code(const char *command);
const char *gw_elm_command_name(int code);

void gw_elm_response_reset(gw_elm_response_t *response);
void gw_elm_response_feed(gw_elm_response_t *response, const uint8_t *data, size_t size);
bool gw_elm_response_ok(const char *text);
bool gw_elm_response_identified(const char *text);
int gw_elm_adapter_error(const char *text);
// H1/D0/CAF1: accept only 694 / ISO-TP single-frame 62 D8 7D / one data byte.
// A pending NRC is never a reason to retransmit the request.
gw_elm_result_t gw_elm_temperature(const char *text, int32_t *temperature_mc, uint8_t *nrc);

// Incremental H1/D0/CAF0 monitor. Zero target selects the legacy 0x583/DLC7 test.
typedef struct {
    char line[64];
    size_t used;
    uint32_t frames;
    uint8_t data[8], adapter_error, invalid_byte;
    bool ready, overflow, invalid;
    uint16_t id;
    uint8_t dlc;
    uint16_t filter, mask;
    bool grouped;
} gw_elm_monitor_t;
void gw_elm_monitor_reset(gw_elm_monitor_t *monitor, uint16_t id, uint8_t dlc);
// Group mode reports each matching 11-bit ID and its actual DLC independently.
void gw_elm_monitor_group_reset(gw_elm_monitor_t *monitor, uint16_t filter, uint16_t mask);
void gw_elm_monitor_feed(gw_elm_monitor_t *monitor, const uint8_t *data, size_t size);
// DBC candidate only: third byte minus 40 C, with basic availability checks.
bool gw_elm_hscan_temperature(const uint8_t data[7], int32_t *temperature_mc);
#ifdef __cplusplus
}
#endif
