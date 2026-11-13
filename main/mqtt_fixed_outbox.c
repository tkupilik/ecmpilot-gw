// SPDX-License-Identifier: BSD-2-Clause
// ESP-MQTT custom outbox, pinned to the ESP-IDF 5.3.x internal interface.
// All item operations run under the client's existing API mutex. Only size /
// diagnostics are read without that lock. Exactly one MQTT client is supported.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include "mqtt_outbox.h"
#include "mqtt_fixed_outbox.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#if !CONFIG_MQTT_CUSTOM_OUTBOX
#error "Enable CONFIG_MQTT_CUSTOM_OUTBOX for the fixed gateway outbox"
#endif
#endif

struct outbox_item {
    uint8_t *buffer;
    int len, msg_id, msg_type, qos;
    outbox_tick_t tick;
    pending_state_t pending;
    struct outbox_item *next;
    bool used;
};
struct outbox_t {
    struct outbox_item items[GW_MQTT_LARGE_SLOTS + GW_MQTT_SMALL_SLOTS];
    struct outbox_item *first, *last;
    _Atomic uint64_t size;
};
static struct outbox_t box;
static uint8_t large[GW_MQTT_LARGE_SLOTS][GW_MQTT_LARGE_BYTES];
static uint8_t small[GW_MQTT_SMALL_SLOTS][GW_MQTT_SMALL_BYTES];
static atomic_bool claimed;
static _Atomic uint32_t full_count;

size_t gw_mqtt_outbox_reserved_bytes(void) { return sizeof(box) + sizeof(large) + sizeof(small) + sizeof(claimed) + sizeof(full_count); }
uint32_t gw_mqtt_outbox_full_count(void) { return atomic_load(&full_count); }

bool gw_mqtt_publication_fits(size_t topic_bytes, size_t payload_bytes, int qos)
{
    if (!topic_bytes || topic_bytes > 65535 || qos < 0 || qos > 2) return false;
    // Conservative bound: max fixed header, topic length and QoS packet ID.
    // Check before invoking the SDK encoder, including on a full outbox.
    size_t overhead = 5U + 2U + (qos ? 2U : 0U);
    return topic_bytes <= GW_MQTT_LARGE_BYTES - overhead &&
        payload_bytes <= GW_MQTT_LARGE_BYTES - overhead - topic_bytes;
}

outbox_handle_t outbox_init(void)
{
    if (atomic_exchange(&claimed, true)) return NULL;
    memset(box.items, 0, sizeof(box.items));
    box.first = box.last = NULL;
    atomic_store(&box.size, 0);
    atomic_store(&full_count, 0);
    return &box;
}

outbox_item_handle_t outbox_enqueue(outbox_handle_t outbox, outbox_message_handle_t message, outbox_tick_t tick)
{
    if (outbox != &box || !message || message->len < 0 || message->remaining_len < 0 ||
        (message->len && !message->data) || (message->remaining_len && !message->remaining_data)) return NULL;
    size_t length = (size_t)message->len + (size_t)message->remaining_len;
    if (!length || length > GW_MQTT_LARGE_BYTES) return NULL;
    // Keep the large slots reserved for JSON/discovery/command publications.
    // Small MQTT control packets cannot starve them or fragment their storage.
    size_t begin = length <= GW_MQTT_SMALL_BYTES ? GW_MQTT_LARGE_SLOTS : 0;
    size_t end = length <= GW_MQTT_SMALL_BYTES ? GW_MQTT_LARGE_SLOTS + GW_MQTT_SMALL_SLOTS : GW_MQTT_LARGE_SLOTS;
    for (size_t i = begin; i < end; ++i) {
        struct outbox_item *item = &box.items[i];
        if (item->used) continue;
        item->buffer = i < GW_MQTT_LARGE_SLOTS ? large[i] : small[i - GW_MQTT_LARGE_SLOTS];
        item->len = (int)length;
        item->msg_id = message->msg_id;
        item->msg_type = message->msg_type;
        item->qos = message->msg_qos;
        item->tick = tick;
        item->pending = QUEUED;
        item->next = NULL;
        if (message->len) memcpy(item->buffer, message->data, (size_t)message->len);
        if (message->remaining_len) memcpy(item->buffer + message->len, message->remaining_data, (size_t)message->remaining_len);
        item->used = true;
        if (box.last) box.last->next = item; else box.first = item;
        box.last = item;
        atomic_fetch_add(&box.size, length);
        return item;
    }
    atomic_fetch_add(&full_count, 1);
    return NULL;
}

outbox_item_handle_t outbox_get(outbox_handle_t outbox, int msg_id)
{
    if (outbox != &box) return NULL;
    for (struct outbox_item *item = box.first; item; item = item->next)
        if (item->msg_id == msg_id) return item;
    return NULL;
}

outbox_item_handle_t outbox_dequeue(outbox_handle_t outbox, pending_state_t pending, outbox_tick_t *tick)
{
    if (outbox != &box) return NULL;
    for (struct outbox_item *item = box.first; item; item = item->next) if (item->pending == pending) {
        if (tick) *tick = item->tick;
        return item;
    }
    return NULL;
}

esp_err_t outbox_delete_item(outbox_handle_t outbox, outbox_item_handle_t target)
{
    if (outbox != &box || !target) return ESP_FAIL;
    struct outbox_item *previous = NULL;
    for (struct outbox_item *item = box.first; item; previous = item, item = item->next) if (item == target) {
        if (previous) previous->next = item->next; else box.first = item->next;
        if (box.last == item) box.last = previous;
        atomic_fetch_sub(&box.size, (uint64_t)item->len);
        item->used = false;
        item->next = NULL;
        return ESP_OK;
    }
    return ESP_FAIL;
}

uint8_t *outbox_item_get_data(outbox_item_handle_t item, size_t *len, uint16_t *msg_id, int *msg_type, int *qos)
{
    if (!item || !item->used) return NULL;
    if (len) *len = (size_t)item->len;
    if (msg_id) *msg_id = (uint16_t)item->msg_id;
    if (msg_type) *msg_type = item->msg_type;
    if (qos) *qos = item->qos;
    return item->buffer;
}

esp_err_t outbox_delete(outbox_handle_t outbox, int msg_id, int msg_type)
{
    if (outbox != &box) return ESP_FAIL;
    for (struct outbox_item *item = box.first; item; item = item->next)
        if (item->msg_id == msg_id && (item->msg_type & 0xff) == msg_type) return outbox_delete_item(outbox, item);
    return ESP_FAIL;
}

esp_err_t outbox_set_pending(outbox_handle_t outbox, int msg_id, pending_state_t pending)
{
    struct outbox_item *item = outbox_get(outbox, msg_id);
    if (!item) return ESP_FAIL;
    item->pending = pending;
    return ESP_OK;
}
pending_state_t outbox_item_get_pending(outbox_item_handle_t item) { return item && item->used ? item->pending : QUEUED; }
esp_err_t outbox_set_tick(outbox_handle_t outbox, int msg_id, outbox_tick_t tick)
{
    struct outbox_item *item = outbox_get(outbox, msg_id);
    if (!item) return ESP_FAIL;
    item->tick = tick;
    return ESP_OK;
}
int outbox_delete_single_expired(outbox_handle_t outbox, outbox_tick_t now, outbox_tick_t timeout)
{
    if (outbox != &box) return -1;
    for (struct outbox_item *item = box.first; item; item = item->next)
        if (now >= item->tick && now - item->tick > timeout) {
            int id = item->msg_id;
            outbox_delete_item(outbox, item);
            return id;
        }
    return -1;
}
int outbox_delete_expired(outbox_handle_t outbox, outbox_tick_t now, outbox_tick_t timeout)
{
    if (outbox != &box) return 0;
    int count = 0;
    for (struct outbox_item *item = box.first, *next; item; item = next) {
        next = item->next;
        if (now >= item->tick && now - item->tick > timeout) { outbox_delete_item(outbox, item); ++count; }
    }
    return count;
}
uint64_t outbox_get_size(outbox_handle_t outbox) { return outbox == &box ? atomic_load(&box.size) : 0; }
void outbox_delete_all_items(outbox_handle_t outbox)
{
    if (outbox != &box) return;
    memset(box.items, 0, sizeof(box.items));
    box.first = box.last = NULL;
    atomic_store(&box.size, 0);
}
void outbox_destroy(outbox_handle_t outbox)
{
    if (outbox != &box) return;
    outbox_delete_all_items(outbox);
    atomic_store(&claimed, false);
}
