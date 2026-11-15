// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define GW_DIAG_CAPACITY 4U
#define GW_DIAG_RESPONSE_MAX 64U
enum { GW_DIAG_FREE, GW_DIAG_QUEUED, GW_DIAG_RUNNING, GW_DIAG_DONE };
enum { GW_DIAG_ADMITTED, GW_DIAG_DUPLICATE, GW_DIAG_FULL, GW_DIAG_CONFLICT, GW_DIAG_STALE, GW_DIAG_INVALID };
typedef struct {
    uint32_t id, plan, timeout_ms;
    uint16_t tx_id, rx_id;
    uint8_t payload[7], length;
} gw_diag_request_t;
typedef struct {
    gw_diag_request_t request;
    uint64_t received_ms;
    uint8_t state, result, length, response[GW_DIAG_RESPONSE_MAX];
} gw_diag_slot_t;
typedef struct {
    gw_diag_slot_t slots[GW_DIAG_CAPACITY];
    uint32_t last_id, acknowledged;
} gw_diag_queue_t;
// Future diagnostics backend. No wire endpoint or automatic UDS producer is enabled.
// One session owner serializes these operations; reset only on a new logical session.
int gw_diag_enqueue(gw_diag_queue_t *q, const gw_diag_request_t *request);
gw_diag_slot_t *gw_diag_next(gw_diag_queue_t *q);
bool gw_diag_complete(gw_diag_queue_t *q, uint32_t id, uint8_t result,
    const uint8_t *payload, size_t length, uint64_t received_ms);
bool gw_diag_ack(gw_diag_queue_t *q, uint32_t through_id);
void gw_diag_cancel_plan(gw_diag_queue_t *q, uint32_t plan, uint8_t cancelled_result);
#ifdef __cplusplus
}
#endif
