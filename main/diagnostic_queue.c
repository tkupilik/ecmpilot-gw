// SPDX-License-Identifier: BSD-2-Clause
#include "diagnostic_queue.h"
#include <string.h>

static bool same(const gw_diag_request_t *a, const gw_diag_request_t *b)
{
    return a->id == b->id && a->plan == b->plan && a->timeout_ms == b->timeout_ms &&
        a->tx_id == b->tx_id && a->rx_id == b->rx_id && a->length == b->length &&
        !memcmp(a->payload, b->payload, a->length);
}
int gw_diag_enqueue(gw_diag_queue_t *q, const gw_diag_request_t *r)
{
    if (!r || !r->id || r->length < 1 || r->length > 7 || !r->timeout_ms ||
        r->timeout_ms > 10000 || !r->tx_id || r->tx_id > 0x7ff || !r->rx_id ||
        r->rx_id > 0x7ff || r->tx_id == r->rx_id) return GW_DIAG_INVALID;
    gw_diag_slot_t *free_slot = NULL;
    for (unsigned i = 0; i < GW_DIAG_CAPACITY; ++i) {
        gw_diag_slot_t *s = &q->slots[i];
        if (s->state != GW_DIAG_FREE && s->request.id == r->id)
            return same(&s->request, r) ? GW_DIAG_DUPLICATE : GW_DIAG_CONFLICT;
        if (s->state == GW_DIAG_FREE) free_slot = s;
    }
    if (r->id <= q->last_id) return GW_DIAG_STALE;
    if (!free_slot) return GW_DIAG_FULL;
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->request = *r; free_slot->state = GW_DIAG_QUEUED;
    q->last_id = r->id;
    return GW_DIAG_ADMITTED;
}
gw_diag_slot_t *gw_diag_next(gw_diag_queue_t *q)
{
    gw_diag_slot_t *next = NULL;
    for (unsigned i = 0; i < GW_DIAG_CAPACITY; ++i) {
        gw_diag_slot_t *s = &q->slots[i];
        if (s->state == GW_DIAG_RUNNING) return NULL;
        if (s->state == GW_DIAG_QUEUED && (!next || s->request.id < next->request.id)) next = s;
    }
    if (next) next->state = GW_DIAG_RUNNING;
    return next;
}
bool gw_diag_complete(gw_diag_queue_t *q, uint32_t id, uint8_t result,
    const uint8_t *payload, size_t length, uint64_t received_ms)
{
    if (length > GW_DIAG_RESPONSE_MAX || (length && !payload)) return false;
    for (unsigned i = 0; i < GW_DIAG_CAPACITY; ++i) {
        gw_diag_slot_t *s = &q->slots[i];
        if (s->state == GW_DIAG_RUNNING && s->request.id == id) {
            if (length) memcpy(s->response, payload, length);
            s->length = (uint8_t)length; s->result = result; s->received_ms = received_ms;
            s->state = GW_DIAG_DONE;
            return true;
        }
    }
    return false;
}
bool gw_diag_ack(gw_diag_queue_t *q, uint32_t through_id)
{
    if (through_id > q->last_id) return false;
    if (through_id <= q->acknowledged) return true;
    for (unsigned i = 0; i < GW_DIAG_CAPACITY; ++i) {
        const gw_diag_slot_t *s = &q->slots[i];
        if (s->state != GW_DIAG_FREE && s->request.id <= through_id && s->state != GW_DIAG_DONE) return false;
    }
    for (unsigned i = 0; i < GW_DIAG_CAPACITY; ++i)
        if (q->slots[i].state == GW_DIAG_DONE && q->slots[i].request.id <= through_id)
            q->slots[i].state = GW_DIAG_FREE;
    q->acknowledged = through_id;
    return true;
}
void gw_diag_cancel_plan(gw_diag_queue_t *q, uint32_t plan, uint8_t cancelled_result)
{
    for (unsigned i = 0; i < GW_DIAG_CAPACITY; ++i) {
        gw_diag_slot_t *s = &q->slots[i];
        if (s->state == GW_DIAG_QUEUED && s->request.plan == plan) {
            s->state = GW_DIAG_DONE; s->result = cancelled_result;
        }
    }
}
