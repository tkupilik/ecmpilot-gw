// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint16_t id; uint8_t dlc; } gw_obd_target_t;
#define GW_OBD_TARGET_COUNT 10U
#define GW_OBD_RECEIVE_MS 2000U
const gw_obd_target_t *gw_obd_target(size_t index);
// Publish only usable observations. Missing/default frames never renew old data.
// Returns true when at least one selected source field was observed.
bool gw_obd_publish(uint16_t id, const uint8_t *data, size_t dlc);
#ifdef __cplusplus
}
#endif
