// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint16_t id; uint8_t dlc; } gw_obd_target_t;
#define GW_OBD_TARGET_COUNT 12U
#define GW_OBD_RECEIVE_MS 2000U
const gw_obd_target_t *gw_obd_target(size_t index);
typedef struct { uint16_t filter, mask, slots; } gw_obd_window_t;
typedef struct { uint16_t seen, usable; } gw_obd_capture_t;
#define GW_OBD_WINDOW_COUNT 6U
const gw_obd_window_t *gw_obd_window(size_t index);
// First matching frame completes its slot even if its source values are unavailable.
// Returns newly seen slot bits. Unrelated IDs and repeated frames do not publish.
uint16_t gw_obd_capture(const gw_obd_window_t *window, gw_obd_capture_t *capture,
                        uint16_t id, const uint8_t *data, size_t dlc);
// Publish only usable observations. Missing/default frames never renew old data.
// Returns true when at least one selected source field was observed.
bool gw_obd_publish(uint16_t id, const uint8_t *data, size_t dlc);
#ifdef __cplusplus
}
#endif
