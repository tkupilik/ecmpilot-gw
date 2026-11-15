// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t gw_ble_start(void);
bool gw_ble_ready(void);
// ELM owns only its central connection, never the shared host/controller.
void gw_elm_ble_reset(int reason);
// Only the shared protocol owner calls these; callbacks merely assemble bytes.
bool gw_ble_take(char *request, size_t *length, uint32_t *epoch, uint16_t *token);
void gw_ble_reply(const char *reply, size_t length, uint32_t epoch, uint16_t token);
void gw_ble_poll(uint64_t now);
#ifdef __cplusplus
}
#endif
