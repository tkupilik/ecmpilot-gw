// SPDX-License-Identifier: BSD-2-Clause
// One owner for the BLE UART. NimBLE callbacks only copy bounded events.
#include "elm327.h"
#include "ble_gateway.h"
#include "obd_snapshot.h"
#include "gateway.h"
#include "process_data.h"
#include "runtime.h"
#include "pt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include <atomic>
#include <climits>
#include <cstring>
#include <cstdio>

namespace {
constexpr char TAG[] = "elm327";
enum EventKind { FAILURE, ADVERTISEMENT, SCAN_DONE, CONNECTED, DISCONNECTED,
                 SERVICE, SERVICE_DONE, CHARACTERISTIC, CHARS_DONE, DESCRIPTOR,
                 DESCRIPTORS_DONE, WRITTEN, UART };
struct Event {
    EventKind kind;
    int status;
    uint16_t a, b, uuid;
    uint8_t properties, size;
    ble_addr_t address;
    int8_t rssi;
    uint8_t bytes[32];
};
StaticQueue_t event_queue_storage;
alignas(4) uint8_t event_queue_bytes[16 * sizeof(Event)];
QueueHandle_t events;
std::atomic<bool> event_overflow;

int32_t raw(size_t id)
{
    const auto s = varstore_inspect(id, 0);
    return s.raw_valid ? s.raw_value : 0;
}

bool post(const Event &event)
{
    if (xQueueSend(events, &event, 0) == pdTRUE) return true;
    if (!event_overflow.exchange(true)) ESP_LOGE(TAG, "BLE event queue full (16 events), kind=%d", event.kind);
    return false;
}

int gap_event(ble_gap_event *gap, void *)
{
    Event event{};
    switch (gap->type) {
    case BLE_GAP_EVENT_DISC: {
        ble_hs_adv_fields fields{};
        if (ble_hs_adv_parse_fields(&fields, gap->disc.data, gap->disc.length_data)) break;
        bool compatible = false;
        for (unsigned i = 0; i < fields.num_uuids16; ++i)
            if (fields.uuids16[i].value == 0xfff0) compatible = true;
        if (!compatible) break;
        event.kind = ADVERTISEMENT;
        event.address = gap->disc.addr;
        event.rssi = gap->disc.rssi;
        post(event);
        break;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE:
        event.kind = SCAN_DONE;
        post(event);
        break;
    case BLE_GAP_EVENT_CONNECT:
        event.kind = CONNECTED;
        event.status = gap->connect.status;
        event.a = gap->connect.conn_handle;
        post(event);
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        event.kind = DISCONNECTED;
        event.status = gap->disconnect.reason;
        post(event);
        break;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        event.kind = UART;
        event.a = gap->notify_rx.attr_handle;
        unsigned length = OS_MBUF_PKTLEN(gap->notify_rx.om);
        // A notification is a byte-stream fragment, not an ELM response.
        // Slice it into bounded queue entries even if a peer uses a larger MTU.
        for (unsigned offset = 0; offset < length; offset += event.size) {
            event.size = length - offset < sizeof(event.bytes) ? length - offset : sizeof(event.bytes);
            if (os_mbuf_copydata(gap->notify_rx.om, offset, event.size, event.bytes)) {
                event_overflow = true;
                ESP_LOGE(TAG, "BLE notification copy failed: length=%u offset=%u", length, offset);
                break;
            }
            if (!post(event)) break;
        }
        break;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        event.kind = FAILURE;
        event.status = BLE_HS_EAUTHEN;
        post(event);
        break;
    default: break;
    }
    return 0;
}

int service_found(uint16_t, const ble_gatt_error *error, const ble_gatt_svc *service, void *)
{
    Event event{};
    event.kind = error->status ? SERVICE_DONE : SERVICE;
    event.status = error->status == BLE_HS_EDONE ? 0 : error->status;
    if (service && !error->status) { event.a = service->start_handle; event.b = service->end_handle; }
    post(event);
    return 0;
}

int characteristic_found(uint16_t, const ble_gatt_error *error, const ble_gatt_chr *chr, void *)
{
    Event event{};
    event.kind = error->status ? CHARS_DONE : CHARACTERISTIC;
    event.status = error->status == BLE_HS_EDONE ? 0 : error->status;
    if (chr && !error->status) {
        event.a = chr->def_handle;
        event.b = chr->val_handle;
        event.uuid = ble_uuid_u16(&chr->uuid.u);
        event.properties = chr->properties;
    }
    post(event);
    return 0;
}

int descriptor_found(uint16_t, const ble_gatt_error *error, uint16_t,
                     const ble_gatt_dsc *descriptor, void *)
{
    Event event{};
    event.kind = error->status ? DESCRIPTORS_DONE : DESCRIPTOR;
    event.status = error->status == BLE_HS_EDONE ? 0 : error->status;
    if (descriptor && !error->status) {
        event.a = descriptor->handle;
        event.uuid = ble_uuid_u16(&descriptor->uuid.u);
    }
    post(event);
    return 0;
}

int written(uint16_t, const ble_gatt_error *error, ble_gatt_attr *, void *)
{
    Event event{};
    event.kind = WRITTEN;
    event.status = error->status;
    post(event);
    return 0;
}

const char *const init_commands[] = {
    "ATI", "ATE0", "ATL0", "ATS1", "ATH1", "ATD0", "ATPC", "ATSP6"
};
const char *const uds_commands[] = {
    "ATCAF1", "ATCFC1",
    "ATSH6B4", "ATCRA694", "ATFCSH6B4", "ATFCSD300000", "ATFCSM1", "ATST64", "ATAT1"
};
const char *const monitor_commands[] = {"ATCAF0", "ATCFC0", "ATCSM1"};

class ElmProcess final : public Rntm::Process {
    Rntm::Timer timer{this};
    bool ble_acquired = false;
    uint32_t tx_count = 0, rx_bytes = 0;
    uint64_t previous_ms = 0;
    bool running = false;
    uint64_t live_retry_after = 0;
    uint32_t live_backoff_ms = 2000;
    struct {
        struct pt pt, session_pt, initialize_pt, filter_pt, sample_pt, stop_pt;
        uint32_t tmr;
        int32_t generation;
        int operation, error, step;
        gw_elm_result_t result;
        uint8_t own_address_type;
        ble_addr_t target;
        uint16_t connection, service_first, service_last, rx, rx_end, tx, cccd;
        bool failed, complete, write_done, accepting_uart, cleanup, monitoring, monitor_counting;
        unsigned command, sample_index, filter_phase, received_mask;
        unsigned rejected_warned, missing_warned;
        gw_obd_capture_t capture;
        uint32_t can_frames;
        bool session_ready, captured;
        char filter_command[9];
        uint64_t operation_started;
        const char *active_command;
        gw_elm_response_t response;
        gw_elm_monitor_t monitor;
        uint64_t monitor_started;
        int32_t temperature;
        uint8_t nrc;
    } c{};

    bool sampling() const { return c.operation == GW_ELM_SNAPSHOT || c.operation == GW_ELM_LIVE; }

    void state(int value) { varstore_write(GW_VAR_ELM_STATE, value); }

    void fail(gw_elm_result_t result, int error = 0)
    {
        if (c.failed) return;
        c.failed = true;
        c.result = result;
        c.error = error;
        const char *command = c.active_command ? c.active_command : "none";
        ESP_LOGE(TAG,"OBD failure: operation=%d stage=%s command=%s result=%d error=%d elapsed=%llu ms write_done=%d reply_bytes=%u prompt=%d",
            c.operation,gw_elm_step_name(c.step),!strcmp(command," ") ? "stop" : command,result,error,
            (unsigned long long)((uint64_t)esp_timer_get_time()/1000-c.operation_started),c.write_done,
            (unsigned)c.response.used,c.response.ready);
        gw_elm_fault_report(c.operation,result,error,c.step,c.active_command);
    }

    void step(int value) { c.step = value; c.active_command = nullptr; }

    bool checked(int error)
    {
        if (error) {
            fail(error == BLE_HS_EAUTHEN || error == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_AUTHEN) ||
                 error == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_ENC) ?
                 GW_ELM_SECURITY_REQUIRED : GW_ELM_BLE_ERROR, error);
            return false;
        }
        return true;
    }

    bool expired()
    {
        if (!c.tmr && !c.failed) fail(GW_ELM_TIMEOUT, ESP_ERR_TIMEOUT);
        return c.failed;
    }

    void scan_result(const Event &event)
    {
        uint32_t hi = (uint32_t)event.address.val[5] * 256 + event.address.val[4];
        uint32_t lo = (uint32_t)event.address.val[3] << 24 | (uint32_t)event.address.val[2] << 16 |
                      (uint32_t)event.address.val[1] << 8 | event.address.val[0];
        int count = raw(GW_VAR_ELM_SCAN_COUNT), index = count;
        for (int i = 0; i < count; ++i) {
            size_t id = GW_VAR_ELM_SCAN1_HI16 + 4 * i;
            if ((uint32_t)raw(id) == hi && (uint32_t)raw(id + 1) == lo && raw(id + 2) == event.address.type) {
                index = i;
                break;
            }
        }
        if (index >= GW_ELM_SCAN_CAPACITY) return;
        size_t id = GW_VAR_ELM_SCAN1_HI16 + 4 * index;
        varstore_write(id, hi);
        varstore_write(id + 1, (int32_t)lo);
        varstore_write(id + 2, event.address.type);
        varstore_write(id + 3, event.rssi);
        if (index == count) varstore_write(GW_VAR_ELM_SCAN_COUNT, count + 1);
    }

    void receive(const Event &event)
    {
        if (event.status && event.kind != DISCONNECTED) checked(event.status);
        switch (event.kind) {
        case FAILURE: checked(event.status ? event.status : ESP_FAIL); break;
        case ADVERTISEMENT:
            if (c.operation == GW_ELM_SCAN && !c.cleanup) scan_result(event);
            break;
        case CONNECTED:
            if (!event.status) {
                c.connection = event.a;
                int8_t rssi;
                if (!ble_gap_conn_rssi(c.connection, &rssi)) varstore_write(GW_VAR_ELM_RSSI, rssi);
            }
            c.complete = true;
            break;
        case DISCONNECTED:
            c.connection = BLE_HS_CONN_HANDLE_NONE;
            if (!c.cleanup) fail(GW_ELM_BLE_ERROR, event.status);
            break;
        case SERVICE: c.service_first = event.a; c.service_last = event.b; break;
        case CHARACTERISTIC:
            if (c.rx && event.a > c.rx && c.rx_end == c.service_last) c.rx_end = event.a - 1;
            if (event.uuid == 0xfff1 && (event.properties & BLE_GATT_CHR_PROP_NOTIFY)) {
                c.rx = event.b;
                c.rx_end = c.service_last;
            }
            if (event.uuid == 0xfff2 && (event.properties & BLE_GATT_CHR_PROP_WRITE)) c.tx = event.b;
            break;
        case DESCRIPTOR:
            if (event.uuid == BLE_GATT_DSC_CLT_CFG_UUID16) c.cccd = event.a;
            break;
        case WRITTEN: c.write_done = true; break;
        case SCAN_DONE: case SERVICE_DONE: case CHARS_DONE: case DESCRIPTORS_DONE:
            c.complete = true;
            break;
        case UART:
            if (event.a != c.rx) break;
            rx_bytes = (rx_bytes + event.size) & INT32_MAX;
            varstore_write(GW_VAR_ELM_RX_BYTES, rx_bytes);
            if (c.monitoring) {
                // Process complete frames individually, even when one BLE
                // notification contains several IDs. Only the first frame of
                // each requested ID publishes in this receive window.
                for (unsigned i = 0; i < event.size; ++i) {
                    const uint32_t before = c.monitor.frames;
                    gw_elm_monitor_feed(&c.monitor, event.bytes + i, 1);
                    if (c.monitor_counting && c.monitor.frames != before) record_frame();
                }
                if (c.monitor.adapter_error) {
                    varstore_write(GW_VAR_ELM_ADAPTER_ERROR, c.monitor.adapter_error);
                    fail(GW_ELM_ADAPTER_ERROR);
                }
                if (c.monitor.invalid) {
                    ESP_LOGE(TAG, "HSCAN invalid monitor line/byte 0x%02X: %.63s", c.monitor.invalid_byte, c.monitor.line);
                    fail(GW_ELM_BAD_RESPONSE);
                }
                if (c.monitor.overflow) { ESP_LOGE(TAG, "HSCAN monitor line exceeds 63 bytes"); fail(GW_ELM_OVERFLOW); }
            } else if (c.accepting_uart) {
                gw_elm_response_feed(&c.response, event.bytes, event.size);
                if (!c.failed && c.response.overflow) {
                    ESP_LOGE(TAG, "ELM response exceeds %u bytes, command=%s", (unsigned)sizeof(c.response.text) - 1,
                             c.active_command ? c.active_command : "none");
                    fail(GW_ELM_OVERFLOW);
                }
                if (!c.failed && c.response.invalid) {
                    ESP_LOGE(TAG, "ELM non-ASCII byte 0x%02X at offset=%u, command=%s",
                             c.response.invalid_byte, (unsigned)c.response.used,
                             c.active_command ? c.active_command : "none");
                    reply_error();
                    fail(GW_ELM_BAD_RESPONSE);
                }
            }
            break;
        }
    }

    void record_frame()
    {
        const uint8_t *d = c.monitor.data;
        if (c.can_frames < INT32_MAX) ++c.can_frames;
        if (sampling()) {
            const auto *window = gw_obd_window(c.sample_index);
            const unsigned seen = gw_obd_capture(window,&c.capture,c.monitor.id,d,c.monitor.dlc);
            if (seen) {
                c.captured = (c.capture.seen & window->slots) == window->slots;
                c.received_mask |= c.capture.usable;
                varstore_write(GW_VAR_ELM_SNAPSHOT_MASK,c.received_mask);
                varstore_write(GW_VAR_ELM_SNAPSHOT_RECEIVED,__builtin_popcount(c.received_mask));
                c.missing_warned &= ~seen;
                if (seen & c.capture.usable) c.rejected_warned &= ~seen;
                else if (!(c.rejected_warned & seen)) {
                    char raw_data[25];
                    for (unsigned i=0; i<c.monitor.dlc; ++i)
                        snprintf(raw_data+3*i,sizeof(raw_data)-3*i,"%02X ",d[i]);
                    raw_data[3*c.monitor.dlc] = 0;
                    ESP_LOGW(TAG,"HSCAN 0x%03X received, no usable values: DLC%u [%s]; advancing",
                        c.monitor.id,c.monitor.dlc,raw_data);
                    c.rejected_warned |= seen;
                }
            }
            return;
        }
        varstore_write(GW_VAR_ELM_HSCAN_FRAMES,(int32_t)c.monitor.frames);
        varstore_write(GW_VAR_ELM_HSCAN_RAW_HI,(int32_t)((uint32_t)d[0]<<24 | (uint32_t)d[1]<<16 | (uint32_t)d[2]<<8 | d[3]));
        varstore_write(GW_VAR_ELM_HSCAN_RAW_LO,(uint32_t)d[4]<<16 | (uint32_t)d[5]<<8 | d[6]);
        int32_t temperature;
        if (gw_elm_hscan_temperature(d,&temperature))
            varstore_write(GW_VAR_ELM_HSCAN_TEMPERATURE_MC,temperature);
        // Unavailable startup frames cannot erase a latched good observation.
    }

    bool acquire_ble()
    {
        state(GW_ELM_STARTING);
        if (!gw_ble_ready()) { fail(GW_ELM_BLE_ERROR, ESP_ERR_INVALID_STATE); return false; }
        ble_acquired = true;
        varstore_write(GW_VAR_ELM_STACK_ACTIVE, 1);
        ESP_LOGI(TAG,"OBD connection activated: operation=%d",c.operation);
        return true;
    }

    void release_ble()
    {
        // Only the ELM operation is released. The phone GATT service stays alive.
        ble_acquired = false;
        varstore_write(GW_VAR_ELM_STACK_ACTIVE, 0);
    }

    bool start_scan()
    {
        state(GW_ELM_SCANNING);
        varstore_write(GW_VAR_ELM_SCAN_COUNT, 0);
        ble_gap_disc_params params{};
        params.passive = 0;
        params.filter_duplicates = 1;
        params.itvl = 160; // 100 ms interval, 30 ms window; leave airtime for Wi-Fi.
        params.window = 48;
        c.complete = false;
        return checked(ble_gap_disc(c.own_address_type, 8000, &params, gap_event, nullptr));
    }

    bool connect()
    {
        step(GW_ELM_STEP_CONNECT);
        state(GW_ELM_CONNECTING);
        uint32_t hi = (uint32_t)raw(GW_VAR_ELM_ADAPTER_HI16), lo = (uint32_t)raw(GW_VAR_ELM_ADAPTER_LO32);
        c.target.type = raw(GW_VAR_ELM_ADAPTER_TYPE);
        for (int i = 0; i < 4; ++i) c.target.val[i] = (lo >> (8 * i)) & 255;
        c.target.val[4] = hi & 255;
        c.target.val[5] = hi >> 8;
        c.complete = false;
        return checked(ble_gap_connect(c.own_address_type, &c.target, 10000, nullptr, gap_event, nullptr));
    }

    bool discover_service()
    {
        step(GW_ELM_STEP_SERVICE);
        state(GW_ELM_DISCOVERING);
        c.complete = false;
        const ble_uuid16_t uuid = BLE_UUID16_INIT(0xfff0);
        return checked(ble_gattc_disc_svc_by_uuid(c.connection, &uuid.u, service_found, nullptr));
    }

    bool subscribe()
    {
        step(GW_ELM_STEP_SUBSCRIBE);
        static const uint8_t notifications[] = {1, 0};
        c.write_done = false;
        return checked(ble_gattc_write_flat(c.connection, c.cccd, notifications,
                                           sizeof(notifications), written, nullptr));
    }

    const char *init_command()
    {
        const unsigned common = sizeof(init_commands) / sizeof(init_commands[0]);
        if (c.command < common) return init_commands[c.command];
        unsigned index = c.command - common;
        if (c.operation == GW_ELM_LISTEN_HSCAN || sampling())
            return index < sizeof(monitor_commands) / sizeof(monitor_commands[0]) ? monitor_commands[index] : nullptr;
        return index < sizeof(uds_commands) / sizeof(uds_commands[0]) ? uds_commands[index] : nullptr;
    }

    bool write_uart(const void *bytes, size_t size)
    {
        c.write_done = false;
        if (!checked(ble_gattc_write_flat(c.connection, c.tx, bytes, size, written, nullptr))) return false;
        tx_count = (tx_count + 1) & INT32_MAX;
        varstore_write(GW_VAR_ELM_TX_COUNT, tx_count);
        return true;
    }

    bool command(const char *text)
    {
        char bytes[20];
        size_t size = strlen(text);
        if (size + 1 > sizeof(bytes)) { fail(GW_ELM_BAD_RESPONSE); return false; }
        memcpy(bytes, text, size);
        bytes[size++] = '\r';
        gw_elm_response_reset(&c.response);
        c.active_command = text;
        c.accepting_uart = true;
        return write_uart(bytes, size);
    }

    void reply_error()
    {
        varstore_write(GW_VAR_ELM_ADAPTER_ERROR, gw_elm_adapter_error(c.response.text));
        char text[128];
        size_t i = 0;
        for (; i + 1 < sizeof(text) && c.response.text[i]; ++i)
            text[i] = c.response.text[i] == '\r' || c.response.text[i] == '\n' ? ' ' : c.response.text[i];
        text[i] = 0;
        ESP_LOGW(TAG, "Adapter reply: %s", text);
    }

    // Connection lifetime is independent from any ELM operation. Future app
    // leases retain this ready session across successive passive samples.
    PT_THREAD(OpenSession())
    {
        PT_BEGIN(&c.session_pt);
        (void)PT_YIELD_FLAG;
        step(GW_ELM_STEP_STACK);
        state(GW_ELM_STARTING);
        for (c.tmr = 5000; !gw_ble_ready() && !c.failed && c.tmr; ) { PT_YIELD(&c.session_pt); }
        if (expired()) PT_EXIT(&c.session_pt);
        if (!acquire_ble()) PT_EXIT(&c.session_pt);
        if (!checked(ble_hs_id_infer_auto(0,&c.own_address_type))) PT_EXIT(&c.session_pt);
        if (c.operation == GW_ELM_SCAN) { c.session_ready = true; PT_EXIT(&c.session_pt); }
        if (!connect()) PT_EXIT(&c.session_pt);
        for (c.tmr = 12000; !c.complete && !c.failed && c.tmr; ) { PT_YIELD(&c.session_pt); }
        if (expired()) PT_EXIT(&c.session_pt);
        if (!discover_service()) PT_EXIT(&c.session_pt);
        for (c.tmr = 5000; !c.complete && !c.failed && c.tmr; ) { PT_YIELD(&c.session_pt); }
        if (expired()) PT_EXIT(&c.session_pt);
        if (!c.service_first) { fail(GW_ELM_PROFILE_ERROR); PT_EXIT(&c.session_pt); }
        step(GW_ELM_STEP_CHARACTERISTICS);
        c.complete = false;
        if (!checked(ble_gattc_disc_all_chrs(c.connection,c.service_first,c.service_last,
                                            characteristic_found,nullptr))) PT_EXIT(&c.session_pt);
        for (c.tmr = 5000; !c.complete && !c.failed && c.tmr; ) { PT_YIELD(&c.session_pt); }
        if (expired()) PT_EXIT(&c.session_pt);
        if (!c.rx || !c.tx || c.rx_end <= c.rx) { fail(GW_ELM_PROFILE_ERROR); PT_EXIT(&c.session_pt); }
        step(GW_ELM_STEP_DESCRIPTORS);
        c.complete = false;
        if (!checked(ble_gattc_disc_all_dscs(c.connection,c.rx,c.rx_end,descriptor_found,nullptr))) PT_EXIT(&c.session_pt);
        for (c.tmr = 5000; !c.complete && !c.failed && c.tmr; ) { PT_YIELD(&c.session_pt); }
        if (expired()) PT_EXIT(&c.session_pt);
        if (!c.cccd) { fail(GW_ELM_PROFILE_ERROR); PT_EXIT(&c.session_pt); }
        if (!subscribe()) PT_EXIT(&c.session_pt);
        for (c.tmr = 3000; !c.write_done && !c.failed && c.tmr; ) { PT_YIELD(&c.session_pt); }
        if (!expired()) c.session_ready = true;
        PT_END(&c.session_pt);
    }

    PT_THREAD(InitializeElm())
    {
        PT_BEGIN(&c.initialize_pt);
        (void)PT_YIELD_FLAG;
        step(GW_ELM_STEP_INITIALIZE);
        state(GW_ELM_INITIALIZING);
        for (c.command = 0; init_command(); ++c.command) {
            if (!command(init_command())) PT_EXIT(&c.initialize_pt);
            for (c.tmr = 2000; !(c.write_done && c.response.ready) && !c.failed && c.tmr; ) { PT_YIELD(&c.initialize_pt); }
            if (expired()) PT_EXIT(&c.initialize_pt);
            c.accepting_uart = false;
            if (!c.command) {
                if (!gw_elm_response_identified(c.response.text)) { reply_error(); fail(GW_ELM_ADAPTER_ERROR); PT_EXIT(&c.initialize_pt); }
                varstore_write(GW_VAR_ELM_IDENTIFIED,1);
            } else if (!gw_elm_response_ok(c.response.text)) {
                if (c.operation != GW_ELM_READ_TEMPERATURE && !strcmp(init_command(),"ATCSM1") &&
                    gw_elm_adapter_error(c.response.text) == 6) {
                    varstore_write(GW_VAR_ELM_HSCAN_SILENT_MODE,2);
                    ESP_LOGD(TAG,"ATCSM1 unsupported; using standard ATMA default (no CAN requests)");
                    continue;
                }
                ESP_LOGW(TAG,"Adapter rejected initialization command %s",init_command());
                reply_error(); fail(GW_ELM_ADAPTER_ERROR); PT_EXIT(&c.initialize_pt);
            }
            if (c.operation != GW_ELM_READ_TEMPERATURE && !strcmp(init_command(),"ATCSM1"))
                varstore_write(GW_VAR_ELM_HSCAN_SILENT_MODE,1);
        }
        if (sampling()) gw_elm_fault_clear();
        PT_END(&c.initialize_pt);
    }

    void select_filter()
    {
        const auto *window = sampling() ? gw_obd_window(c.sample_index) : nullptr;
        if (window) {
            gw_elm_monitor_group_reset(&c.monitor,window->filter,window->mask);
            varstore_write(GW_VAR_ELM_SNAPSHOT_INDEX,__builtin_ctz((unsigned)window->slots)+1);
        } else gw_elm_monitor_reset(&c.monitor,0x583,7);
        c.capture = {};
        c.captured = false;
    }

    void filter_command()
    {
        const auto *window = sampling() ? gw_obd_window(c.sample_index) : nullptr;
        if (window && window->mask != 0x7ff)
            snprintf(c.filter_command,sizeof(c.filter_command),"%s%03X",
                c.filter_phase ? "ATCM" : "ATCF",c.filter_phase ? window->mask : window->filter);
        else snprintf(c.filter_command,sizeof(c.filter_command),"ATCRA%03X",window ? (unsigned)window->filter & 0x7ffU : 0x583U);
    }

    PT_THREAD(FilterCan())
    {
        PT_BEGIN(&c.filter_pt);
        (void)PT_YIELD_FLAG;
        step(GW_ELM_STEP_FILTER);
        for (c.filter_phase=0; c.filter_phase <
                (sampling() && gw_obd_window(c.sample_index)->mask != 0x7ff ? 2U : 1U); ++c.filter_phase) {
            filter_command();
            if (!command(c.filter_command)) PT_EXIT(&c.filter_pt);
            for (c.tmr=2000; !(c.write_done && c.response.ready) && !c.failed && c.tmr; ) { PT_YIELD(&c.filter_pt); }
            if (expired()) PT_EXIT(&c.filter_pt);
            c.accepting_uart = false;
            if (!gw_elm_response_ok(c.response.text)) {
                ESP_LOGW(TAG,"Adapter rejected HSCAN filter command %s",c.filter_command);
                reply_error(); fail(GW_ELM_ADAPTER_ERROR); PT_EXIT(&c.filter_pt);
            }
        }
        PT_END(&c.filter_pt);
    }

    void report_missing()
    {
        const auto *window = gw_obd_window(c.sample_index);
        unsigned missing = window->slots & ~c.capture.seen;
        unsigned newly_missing = missing & ~c.missing_warned;
        c.missing_warned = (c.missing_warned & ~window->slots) | missing;
        if (!newly_missing) return;
        char ids[GW_OBD_TARGET_COUNT*6+1] = {};
        unsigned count=0;
        for (unsigned i=0; i<GW_OBD_TARGET_COUNT; ++i)
            if (newly_missing & (1U<<i)) {
                snprintf(ids+6*count,sizeof(ids)-6*count,"0x%03X ",gw_obd_target(i)->id);
                ++count;
            }
        ESP_LOGW(TAG,"HSCAN receive window ended: missing %s",ids);
    }

    PT_THREAD(StopMonitor())
    {
        PT_BEGIN(&c.stop_pt);
        (void)PT_YIELD_FLAG;
        c.monitor_counting = false;
        c.accepting_uart = false;
        if (c.monitoring && !c.monitor.ready && c.connection != BLE_HS_CONN_HANDLE_NONE) {
            step(GW_ELM_STEP_STOP);
            c.active_command = " ";
            // Space stops monitoring without repeating the previous AT command.
            if (write_uart(" ",1)) {
                for (c.tmr = 2000; !(c.write_done && c.monitor.ready) && c.connection != BLE_HS_CONN_HANDLE_NONE && c.tmr; ) { PT_YIELD(&c.stop_pt); }
                if (!c.monitor.ready) {
                    fail(GW_ELM_TIMEOUT,ESP_ERR_TIMEOUT);
                    ESP_LOGW(TAG,"Monitor stop not confirmed; abandoning session");
                }
            }
        }
        c.monitoring = false;
        PT_END(&c.stop_pt);
    }

    PT_THREAD(SampleCan())
    {
        PT_BEGIN(&c.sample_pt);
        (void)PT_YIELD_FLAG;
        // One shared receive window for the slow battery IDs; the other IDs
        // retain exact filters, including two separate 0x3A8 windows.
        for (c.sample_index=0; c.sample_index<(sampling() ? GW_OBD_WINDOW_COUNT : 1U); ++c.sample_index) {
            if (c.operation == GW_ELM_LIVE && !gw_elm_live_active((uint64_t)esp_timer_get_time()/1000)) break;
            select_filter();
            PT_SPAWN(&c.sample_pt,&c.filter_pt,FilterCan());
            if (c.failed) PT_EXIT(&c.sample_pt);
            c.monitoring = true;
            c.monitor_counting = true;
            c.monitor_started = (uint64_t)esp_timer_get_time()/1000;
            step(GW_ELM_STEP_MONITOR);
            if (!command("ATMA")) PT_EXIT(&c.sample_pt);
            c.accepting_uart = false;
            for (c.tmr = GW_OBD_RECEIVE_MS; !c.monitor.ready && !c.failed && c.tmr &&
                    !(sampling() && c.captured) &&
                    (c.operation != GW_ELM_LIVE || gw_elm_live_active((uint64_t)esp_timer_get_time()/1000)); ) { PT_YIELD(&c.sample_pt); }
            c.monitor_counting = false;
            if (c.operation == GW_ELM_LISTEN_HSCAN)
                varstore_write(GW_VAR_ELM_HSCAN_DURATION_MS,(int32_t)((uint64_t)esp_timer_get_time()/1000-c.monitor_started));
            PT_SPAWN(&c.sample_pt,&c.stop_pt,StopMonitor());
            if (c.failed) PT_EXIT(&c.sample_pt);
            if (sampling() && (c.operation != GW_ELM_LIVE || gw_elm_live_active((uint64_t)esp_timer_get_time()/1000)))
                report_missing();
        }
        c.result = (sampling() ? c.received_mask != 0 : raw(GW_VAR_ELM_HSCAN_FRAMES) != 0) ? GW_ELM_OK : GW_ELM_NO_DATA;
        PT_END(&c.sample_pt);
    }

    PT_THREAD(operation())
    {
        PT_BEGIN(&c.pt);
        (void)PT_YIELD_FLAG;
        PT_SPAWN(&c.pt,&c.session_pt,OpenSession());
        if (!c.session_ready || c.failed) goto cleanup;
        if (c.operation == GW_ELM_SCAN) {
            if (!start_scan()) goto cleanup;
            for (c.tmr = 10000; !c.complete && !c.failed && c.tmr; ) { PT_YIELD(&c.pt); }
            if (!expired()) c.result = GW_ELM_OK;
            goto cleanup;
        }
        PT_SPAWN(&c.pt,&c.initialize_pt,InitializeElm());
        if (c.failed) goto cleanup;
        state(GW_ELM_READING);
        if (c.operation != GW_ELM_READ_TEMPERATURE) {
            do {
                PT_SPAWN(&c.pt,&c.sample_pt,SampleCan());
                if (c.failed) goto cleanup;
                // Keep the connected/initialized ELM session, not the operation's stack.
                if (c.operation != GW_ELM_LIVE) break;
                PT_YIELD(&c.pt);
            } while (gw_elm_live_active((uint64_t)esp_timer_get_time()/1000));
            goto cleanup;
        }
        step(GW_ELM_STEP_UDS);
        if (!command("22D87D")) goto cleanup;
        ESP_LOGD(TAG,"UDS read once: HSCAN 6B4/694, 22 D8 7D; no automatic wake or retry");
        for (c.tmr = 5000; !(c.write_done && c.response.ready) && !c.failed && c.tmr; ) { PT_YIELD(&c.pt); }
        if (expired()) goto cleanup;
        c.accepting_uart = false;
        c.result = gw_elm_temperature(c.response.text,&c.temperature,&c.nrc);
        if (c.result != GW_ELM_OK) reply_error();
        varstore_write(GW_VAR_ELM_NRC,c.nrc);
        if (c.result == GW_ELM_OK) {
            varstore_write(GW_VAR_ELM_TEMPERATURE_RAW,c.temperature/1000+40);
            varstore_write(GW_VAR_ELM_TEMPERATURE_MC,c.temperature);
            varstore_write(GW_VAR_BATTERY_MIN_MC,c.temperature);
        }
cleanup:
        c.cleanup = true;
        if (!ble_acquired) goto done;
        c.accepting_uart = false;
        state(GW_ELM_STOPPING);
        PT_SPAWN(&c.pt,&c.stop_pt,StopMonitor());
        if (ble_gap_disc_active()) ble_gap_disc_cancel();
        if (ble_gap_conn_active()) ble_gap_conn_cancel();
        if (c.connection != BLE_HS_CONN_HANDLE_NONE) {
            ble_gap_terminate(c.connection,BLE_ERR_REM_USER_CONN_TERM);
            for (c.tmr = 2000; c.connection != BLE_HS_CONN_HANDLE_NONE && c.tmr; ) { PT_YIELD(&c.pt); }
        }
        if (sampling())
            ESP_LOGI(TAG,"CAN snapshot: %lu frames received, %u/%u usable slots",(unsigned long)c.can_frames,
                (unsigned)__builtin_popcount(c.received_mask),(unsigned)GW_OBD_TARGET_COUNT);
        else if (c.operation == GW_ELM_LISTEN_HSCAN)
            ESP_LOGI(TAG,"CAN reception: %lu frames received",(unsigned long)c.can_frames);
        release_ble();
        if (!raw(GW_VAR_ELM_STACK_ACTIVE)) ESP_LOGI(TAG,"OBD connection deactivated");
done:
        if (sampling()) {
            varstore_write(GW_VAR_ELM_SNAPSHOT_INDEX,0);
            varstore_write(GW_VAR_ELM_SNAPSHOT_DURATION_MS,(int32_t)((uint64_t)esp_timer_get_time()/1000-c.operation_started));
        }
        varstore_write(GW_VAR_ELM_LAST_ERROR,c.error);
        varstore_write(GW_VAR_ELM_RESULT,c.result);
        state(c.result == GW_ELM_OK ? GW_ELM_DONE : GW_ELM_FAILED);
        if (c.result != GW_ELM_OK && c.result != GW_ELM_NO_DATA)
            ESP_LOGE(TAG,"Operation %d failed: result=%d error=%d NRC=0x%02X adapter_error=%ld",
                c.operation,c.result,c.error,c.nrc,(long)raw(GW_VAR_ELM_ADAPTER_ERROR));
        varstore_write(GW_VAR_ELM_COMPLETED,c.generation);
        if (c.operation == GW_ELM_LIVE) {
            live_retry_after = (uint64_t)esp_timer_get_time()/1000 + (c.failed ? live_backoff_ms : 0);
            live_backoff_ms = c.failed ? (live_backoff_ms < 15000 ? live_backoff_ms * 2 : 30000) : 2000;
        }
        running = false;
        PT_END(&c.pt);
    }

    int Init() override
    {
        timer.Set(SIG_USER, 20000);
        return 0;
    }

    int Main(int signal) override
    {
        if (signal != SIG_USER) return Process::Main(signal);
        timer.GetTicks();
        uint64_t now = (uint64_t)esp_timer_get_time() / 1000;
        uint64_t elapsed = previous_ms ? now - previous_ms : 0;
        previous_ms = now;
        if (now >= live_retry_after) gw_elm_live_poll(now);
        if (running && c.operation == GW_ELM_LIVE)
            varstore_write(GW_VAR_ELM_SNAPSHOT_CONSUMED,raw(GW_VAR_ELM_SNAPSHOT_REQUESTED));
        if (!running) gw_elm_refresh_poll();
        if (!running && !raw(GW_VAR_OTA_ACTIVE) &&
            raw(GW_VAR_REQUEST_ELM_GENERATION) != raw(GW_VAR_ELM_COMPLETED)) {
            c = {};
            c.generation = raw(GW_VAR_REQUEST_ELM_GENERATION);
            c.operation = raw(GW_VAR_REQUEST_ELM_OPERATION);
            c.connection = BLE_HS_CONN_HANDLE_NONE;
            c.result = GW_ELM_RUNNING;
            c.operation_started = now;
            PT_INIT(&c.pt);
            Event event;
            while (xQueueReceive(events, &event, 0) == pdTRUE) {}
            event_overflow = false;
            varstore_write(GW_VAR_ELM_RESULT, GW_ELM_RUNNING);
            varstore_write(GW_VAR_ELM_LAST_ERROR, 0);
            varstore_write(GW_VAR_ELM_NRC, 0);
            varstore_write(GW_VAR_ELM_ADAPTER_ERROR, 0);
            varstore_write(GW_VAR_ELM_IDENTIFIED, 0);
            if (c.operation == GW_ELM_LISTEN_HSCAN || sampling()) {
                varstore_write(GW_VAR_ELM_HSCAN_FRAMES, 0);
                varstore_write(GW_VAR_ELM_HSCAN_DURATION_MS, 0);
                varstore_write(GW_VAR_ELM_HSCAN_SILENT_MODE, 0);
            }
            if (sampling()) {
                varstore_write(GW_VAR_ELM_SNAPSHOT_RECEIVED,0);
                varstore_write(GW_VAR_ELM_SNAPSHOT_MASK,0);
                varstore_write(GW_VAR_ELM_SNAPSHOT_DURATION_MS,0);
            }
            running = true;
        }
        if (running) {
            c.tmr = elapsed >= c.tmr ? 0 : c.tmr - (uint32_t)elapsed;
            Event event;
            while (xQueueReceive(events, &event, 0) == pdTRUE) receive(event);
            if (event_overflow.exchange(false)) fail(GW_ELM_OVERFLOW);
            (void)PT_SCHEDULE(operation());
        }
        return 0;
    }
};

ElmProcess process;
StackType_t process_stack[4096 / sizeof(StackType_t)];
}

extern "C" esp_err_t gw_elm_start(void)
{
    // Apply once, before the first controller initialization. Suppress SDK
    // GATT/GAP fragments and repeated controller banners; retain errors.
    esp_log_level_set("NimBLE",ESP_LOG_ERROR);
    esp_log_level_set("BLE_INIT",ESP_LOG_ERROR);
    events = xQueueCreateStatic(16, sizeof(Event), event_queue_bytes, &event_queue_storage);
    if (!events) return ESP_ERR_NO_MEM;
    return process.Start("elm327", 4, process_stack, sizeof(process_stack), GW_NETWORK_CORE);
}

extern "C" void gw_elm_ble_reset(int reason)
{
    if (!events) return;
    Event event{};
    event.kind = FAILURE;
    event.status = reason;
    post(event);
}
