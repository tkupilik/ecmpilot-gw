// SPDX-License-Identifier: BSD-2-Clause
#include "ble_gateway.h"
#include "ble_frame.h"
#include "gateway.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include <atomic>
#include <cstring>
#include <cstdio>

namespace {
// 8b17e6b0-7d63-4e5a-9b6f-30c6ec004b00 (RX ...01, TX ...02).
const ble_uuid128_t service_uuid = BLE_UUID128_INIT(0x00,0x4b,0x00,0xec,0xc6,0x30,0x6f,0x9b,0x5a,0x4e,0x63,0x7d,0xb0,0xe6,0x17,0x8b);
const ble_uuid128_t rx_uuid = BLE_UUID128_INIT(0x01,0x4b,0x00,0xec,0xc6,0x30,0x6f,0x9b,0x5a,0x4e,0x63,0x7d,0xb0,0xe6,0x17,0x8b);
const ble_uuid128_t tx_uuid = BLE_UUID128_INIT(0x02,0x4b,0x00,0xec,0xc6,0x30,0x6f,0x9b,0x5a,0x4e,0x63,0x7d,0xb0,0xe6,0x17,0x8b);
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
gw_ble_frame_t input;
char output[GW_BLE_MESSAGE_MAX + 1];
uint16_t phone = BLE_HS_CONN_HANDLE_NONE, tx_handle, out_length, out_offset, out_token;
uint32_t epoch;
bool subscribed, processing;
uint64_t out_deadline, next_notify;
uint64_t next_advertise_warning;
bool advertising_announced;
std::atomic<bool> ready, advertise_needed;
uint8_t own_type, manufacturer[8] = {0xff,0xff};
StaticTask_t host_storage;
StackType_t host_stack[4096 / sizeof(StackType_t)];

void clear_link()
{
    ++epoch;
    gw_ble_frame_reset(&input);
    out_length = out_offset = 0;
    processing = subscribed = false;
}

int access(uint16_t connection, uint16_t, ble_gatt_access_ctxt *ctxt, void *)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_READ_NOT_PERMITTED;
    uint8_t packet[GW_BLE_FRAGMENT_MAX];
    size_t length = OS_MBUF_PKTLEN(ctxt->om);
    if (length > sizeof(packet) || os_mbuf_copydata(ctxt->om, 0, length, packet)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    portENTER_CRITICAL(&lock);
    bool allowed = ready && connection == phone && subscribed && !processing && !out_length;
    const char *reason = !ready ? "host not ready" : connection != phone ? "wrong connection" :
        !subscribed ? "notifications disabled" : processing ? "request processing" :
        out_length ? "reply pending" : input.complete ? "request pending" : "invalid fragment";
    bool accepted = allowed && gw_ble_frame_feed(&input, packet, length, esp_timer_get_time() / 1000);
    portEXIT_CRITICAL(&lock);
    if (!accepted) ESP_LOGW("ble", "Phone write rejected: %s (ATT 14)", reason);
    return accepted ? 0 : BLE_ATT_ERR_UNLIKELY;
}

const ble_gatt_chr_def characteristics[] = {
    {.uuid=&rx_uuid.u, .access_cb=access, .arg=nullptr, .descriptors=nullptr,
     .flags=BLE_GATT_CHR_F_WRITE, .min_key_size=0, .val_handle=nullptr, .cpfd=nullptr},
    {.uuid=&tx_uuid.u, .access_cb=access, .arg=nullptr, .descriptors=nullptr,
     .flags=BLE_GATT_CHR_F_NOTIFY, .min_key_size=0, .val_handle=&tx_handle, .cpfd=nullptr},
    {}
};
const ble_gatt_svc_def services[] = {
    {.type=BLE_GATT_SVC_TYPE_PRIMARY, .uuid=&service_uuid.u, .includes=nullptr,
     .characteristics=characteristics}, {}
};

int gap(ble_gap_event *event, void *)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (!event->connect.status) {
            portENTER_CRITICAL(&lock);
            clear_link(); phone = event->connect.conn_handle;
            portEXIT_CRITICAL(&lock);
            ESP_LOGI("ble", "Phone connected");
        } else advertise_needed = true;
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        portENTER_CRITICAL(&lock);
        clear_link(); phone = BLE_HS_CONN_HANDLE_NONE;
        portEXIT_CRITICAL(&lock);
        advertise_needed = true;
        ESP_LOGI("ble", "Phone disconnected, reason=%d", event->disconnect.reason);
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        portENTER_CRITICAL(&lock);
        if (event->subscribe.conn_handle == phone && event->subscribe.attr_handle == tx_handle) {
            subscribed = event->subscribe.cur_notify;
            if (!subscribed) { gw_ble_frame_reset(&input); out_length = 0; processing = false; }
        }
        portEXIT_CRITICAL(&lock);
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE: advertise_needed = true; break;
    default: break;
    }
    return 0;
}

void synced()
{
    int error = ble_hs_util_ensure_addr(0);
    if (!error) error = ble_hs_id_infer_auto(0, &own_type);
    if (error) { ESP_LOGE("ble", "Address initialization failed: %d", error); return; }
    ready = true;
    advertise_needed = true;
}
void reset(int reason)
{
    ready = false;
    portENTER_CRITICAL(&lock);
    clear_link(); phone = BLE_HS_CONN_HANDLE_NONE;
    portEXIT_CRITICAL(&lock);
    gw_elm_ble_reset(reason);
    ESP_LOGE("ble", "Host reset: %d", reason);
}
void run(void *) { nimble_port_run(); vTaskSuspend(nullptr); }
}

extern "C" esp_err_t gw_ble_start(void)
{
    // Initialized once for both roles; application buffers and task stack are static.
    esp_log_level_set("NimBLE", ESP_LOG_ERROR);
    esp_log_level_set("BLE_INIT", ESP_LOG_ERROR);
    esp_err_t error = esp_read_mac(manufacturer + 2, ESP_MAC_WIFI_STA);
    if (error != ESP_OK) return error;
    error = nimble_port_init();
    if (error != ESP_OK) return error;
    ble_hs_cfg.sync_cb = synced;
    ble_hs_cfg.reset_cb = reset;
    ble_svc_gap_init(); ble_svc_gatt_init();
    char name[25];
    snprintf(name, sizeof(name), "eCMPilot GW %02X%02X%02X",manufacturer[5],manufacturer[6],manufacturer[7]);
    int status = ble_svc_gap_device_name_set(name);
    if (!status) status = ble_gatts_count_cfg(services);
    if (!status) status = ble_gatts_add_svcs(services);
    if (status) { nimble_port_deinit(); return ESP_FAIL; }
    if (!xTaskCreateStaticPinnedToCore(run,"ble_host",sizeof(host_stack),nullptr,
            configMAX_PRIORITIES-4,host_stack,&host_storage,GW_NETWORK_CORE)) {
        nimble_port_deinit(); return ESP_ERR_NO_MEM;
    }
    ESP_LOGI("ble", "Phone transport activated; ELM central shares the host");
    return ESP_OK;
}
extern "C" bool gw_ble_ready(void) { return ready; }

extern "C" bool gw_ble_take(char *request, size_t *length, uint32_t *generation, uint16_t *token)
{
    portENTER_CRITICAL(&lock);
    bool available = ready && subscribed && input.complete && !processing && !out_length;
    if (available) {
        *length = input.used; *generation = epoch; *token = input.token;
        memcpy(request, input.bytes, input.used + 1);
        gw_ble_frame_reset(&input);
        processing = true;
    }
    portEXIT_CRITICAL(&lock);
    return available;
}
extern "C" void gw_ble_reply(const char *reply, size_t length, uint32_t generation, uint16_t token)
{
    portENTER_CRITICAL(&lock);
    if (ready && subscribed && processing && epoch == generation) {
        if (length && length <= GW_BLE_MESSAGE_MAX) {
            memcpy(output, reply, length);
            out_length = length; out_offset = 0; out_token = token;
            out_deadline = esp_timer_get_time() / 1000 + 5000;
        }
        processing = false;
    }
    portEXIT_CRITICAL(&lock);
}
extern "C" void gw_ble_poll(uint64_t now)
{
    if (!ready) return;
    portENTER_CRITICAL(&lock);
    bool occupied = phone != BLE_HS_CONN_HANDLE_NONE;
    portEXIT_CRITICAL(&lock);
    if (advertise_needed.exchange(false) && !occupied) {
        ble_hs_adv_fields fields{};
        fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
        fields.uuids128 = const_cast<ble_uuid128_t *>(&service_uuid);
        fields.num_uuids128 = 1; fields.uuids128_is_complete = 1;
        fields.mfg_data = manufacturer; fields.mfg_data_len = sizeof(manufacturer);
        ble_hs_adv_fields response{};
        response.name = (const uint8_t *)ble_svc_gap_device_name();
        response.name_len = strlen((const char *)response.name); response.name_is_complete = 1;
        ble_gap_adv_params params{};
        params.conn_mode = BLE_GAP_CONN_MODE_UND; params.disc_mode = BLE_GAP_DISC_MODE_GEN;
        params.itvl_min = 800; params.itvl_max = 1200;
        int error = ble_gap_adv_set_fields(&fields);
        if (!error) error = ble_gap_adv_rsp_set_fields(&response);
        if (!error) error = ble_gap_adv_start(own_type,nullptr,BLE_HS_FOREVER,&params,gap,nullptr);
        if (error) {
            advertise_needed = true;
            if (now >= next_advertise_warning) {
                ESP_LOGW("ble", "Phone advertising failed: %d; retrying", error);
                next_advertise_warning = now + 10000;
            }
        } else if (!advertising_announced || next_advertise_warning) {
            ESP_LOGI("ble", "Phone advertising ready");
            advertising_announced = true;
            next_advertise_warning = 0;
        }
    }
    uint8_t packet[GW_BLE_FRAGMENT_MAX];
    uint16_t connection, offset;
    uint32_t generation;
    portENTER_CRITICAL(&lock);
    connection = phone; offset = out_offset; generation = epoch;
    if (out_length && now >= out_deadline) out_length = 0;
    bool expired = gw_ble_frame_expire(&input, now);
    portEXIT_CRITICAL(&lock);
    if (expired) ESP_LOGW("ble", "Incomplete phone request timed out");
    if (connection == BLE_HS_CONN_HANDLE_NONE || now < next_notify) return;
    uint16_t mtu = ble_att_mtu(connection);
    portENTER_CRITICAL(&lock);
    size_t count = epoch == generation && subscribed && out_length ?
        gw_ble_frame_encode(packet, mtu > 3 ? mtu - 3 : 20, output,out_length,out_token,offset) : 0;
    portEXIT_CRITICAL(&lock);
    if (!count) return;
    os_mbuf *buffer = ble_hs_mbuf_from_flat(packet,count);
    if (!buffer) return; // Fixed NimBLE pool backpressure; retry this fragment next tick.
    int error = ble_gatts_notify_custom(connection,tx_handle,buffer);
    next_notify = now + 10; // Also bound TX rate when UDP traffic keeps the owner runnable.
    portENTER_CRITICAL(&lock);
    if (!error && epoch == generation && out_length && out_offset == offset) {
        out_offset += count - GW_BLE_HEADER;
        if (out_offset == out_length) out_length = 0;
    }
    portEXIT_CRITICAL(&lock);
}
