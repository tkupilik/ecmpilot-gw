// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GW_BLE_HEADER 8
#define GW_BLE_MESSAGE_MAX 1024
#define GW_BLE_FRAGMENT_MAX 180
#define GW_BLE_FRAME_TIMEOUT_MS 3000

typedef struct {
    uint16_t token, total, used;
    uint64_t touched;
    bool active, complete;
    char bytes[GW_BLE_MESSAGE_MAX + 1];
} gw_ble_frame_t;

#ifdef __cplusplus
extern "C" {
#endif
void gw_ble_frame_reset(gw_ble_frame_t *frame);
// The owner tick may predate a fragment received by the BLE host task.
bool gw_ble_frame_expire(gw_ble_frame_t *frame, uint64_t now);
// Version, START/END flags, token, total length, offset; all integers little endian.
// A fresh START replaces only an incomplete message. Invalid fragments clear it.
bool gw_ble_frame_feed(gw_ble_frame_t *frame, const uint8_t *data, size_t length, uint64_t now);
size_t gw_ble_frame_encode(uint8_t *out, size_t capacity, const char *message,
                           uint16_t total, uint16_t token, uint16_t offset);
#ifdef __cplusplus
}
#endif
