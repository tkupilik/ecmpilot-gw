// SPDX-License-Identifier: BSD-2-Clause
#include "elm327.h"
#include "obd_energy.h"
#include "obd_session.h"
#include "process_data.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t version, revision, address_hi16, address_lo32, address_type;
} config_t;
static config_t saved;
static SemaphoreHandle_t lock;
static gw_obd_session_t live;

static int32_t raw(size_t id)
{
    varstore_snapshot_t s = varstore_inspect(id, 0);
    return s.raw_valid ? s.raw_value : 0;
}

static bool configured(void) { return saved.address_hi16 || saved.address_lo32; }

const char *gw_elm_step_name(int step)
{
    static const char *const names[] = {"unknown", "stack", "connect", "service", "characteristics",
        "descriptors", "subscribe", "initialize", "filter", "monitor", "stop", "uds"};
    return step >= 0 && (unsigned)step < sizeof(names)/sizeof(names[0]) ? names[step] : "unknown";
}

void gw_elm_fault_clear(void)
{
    varstore_write(GW_VAR_ELM_FAULT_RESULT, 0);
}

void gw_elm_fault_report(int operation, int result, int error, int step, const char *command)
{
    if ((operation != GW_ELM_LIVE && operation != GW_ELM_SNAPSHOT) ||
        result < GW_ELM_TIMEOUT || result > GW_ELM_MEMORY_ERROR || result == GW_ELM_NEGATIVE) return;
    varstore_write(GW_VAR_ELM_FAULT_ERROR, error);
    varstore_write(GW_VAR_ELM_FAULT_STEP, step);
    varstore_write(GW_VAR_ELM_FAULT_COMMAND, gw_elm_command_code(command));
    varstore_write(GW_VAR_ELM_FAULT_RESULT, result);
}

static void fault_json(cJSON *j)
{
    int result = raw(GW_VAR_ELM_FAULT_RESULT);
    if (!result) { cJSON_AddNullToObject(j,"fault"); return; }
    cJSON *fault = cJSON_AddObjectToObject(j,"fault");
    if (!fault) return;
    cJSON_AddNumberToObject(fault,"result",result);
    cJSON_AddNumberToObject(fault,"error",raw(GW_VAR_ELM_FAULT_ERROR));
    cJSON_AddStringToObject(fault,"stage",gw_elm_step_name(raw(GW_VAR_ELM_FAULT_STEP)));
    cJSON_AddStringToObject(fault,"command",gw_elm_command_name(raw(GW_VAR_ELM_FAULT_COMMAND)));
}

static bool valid(const config_t *s)
{
    return s->version == 1 && s->revision >= 1 && s->revision <= INT32_MAX &&
        s->address_hi16 <= 65535 && s->address_type <= 1 &&
        !(s->address_hi16 == 65535 && s->address_lo32 == UINT32_MAX);
}

static void publish(void)
{
    varstore_write(GW_VAR_ELM_ADAPTER_CONFIGURED, 0);
    varstore_write(GW_VAR_ELM_ADAPTER_HI16, (int32_t)saved.address_hi16);
    varstore_write(GW_VAR_ELM_ADAPTER_LO32, (int32_t)saved.address_lo32);
    varstore_write(GW_VAR_ELM_ADAPTER_TYPE, (int32_t)saved.address_type);
    varstore_write(GW_VAR_ELM_CONFIG_REVISION, (int32_t)saved.revision);
    varstore_write(GW_VAR_ELM_ADAPTER_CONFIGURED, configured());
}

esp_err_t gw_elm_init(void)
{
    gw_obd_energy_init();
    if (!lock) lock = xSemaphoreCreateMutex();
    if (!lock) return ESP_ERR_NO_MEM;
    saved = (config_t){1, 1, 0, 0, 0};
    memset(&live, 0, sizeof(live));
    nvs_handle_t handle;
    esp_err_t error = nvs_open("elm327", NVS_READONLY, &handle);
    if (error == ESP_OK) {
        config_t candidate;
        size_t size = sizeof(candidate);
        error = nvs_get_blob(handle, "adapter", &candidate, &size);
        nvs_close(handle);
        if (error == ESP_OK) {
            if (size != sizeof(candidate) || !valid(&candidate)) return ESP_ERR_INVALID_STATE;
            saved = candidate;
        }
    }
    if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND) return error;
    publish();
    const size_t initial[] = {GW_VAR_REQUEST_ELM_OPERATION, GW_VAR_REQUEST_ELM_GENERATION,
        GW_VAR_ELM_COMPLETED, GW_VAR_ELM_STATE, GW_VAR_ELM_RESULT, GW_VAR_ELM_LAST_ERROR,
        GW_VAR_ELM_NRC, GW_VAR_ELM_ADAPTER_ERROR, GW_VAR_ELM_STACK_ACTIVE, GW_VAR_ELM_IDENTIFIED,
        GW_VAR_ELM_TX_COUNT, GW_VAR_ELM_RX_BYTES, GW_VAR_ELM_SCAN_COUNT,
        GW_VAR_ELM_HSCAN_FRAMES, GW_VAR_ELM_HSCAN_DURATION_MS, GW_VAR_ELM_HSCAN_SILENT_MODE,
        GW_VAR_ELM_SNAPSHOT_REQUESTED, GW_VAR_ELM_SNAPSHOT_CONSUMED, GW_VAR_ELM_SNAPSHOT_INDEX,
        GW_VAR_ELM_SNAPSHOT_RECEIVED, GW_VAR_ELM_SNAPSHOT_MASK, GW_VAR_ELM_SNAPSHOT_DURATION_MS};
    for (size_t i = 0; i < sizeof(initial) / sizeof(initial[0]); ++i) varstore_write(initial[i], 0);
    gw_elm_fault_clear();
    return ESP_OK;
}

static bool busy(void)
{
    return raw(GW_VAR_REQUEST_ELM_GENERATION) != raw(GW_VAR_ELM_COMPLETED) ||
        raw(GW_VAR_ELM_STACK_ACTIVE);
}

static bool address(const char *text, config_t *s)
{
    if (!text || strlen(text) != 17) return false;
    uint64_t value = 0;
    for (int i = 0; i < 17; ++i) {
        char c = text[i];
        if (i % 3 == 2) { if (c != ':') return false; continue; }
        unsigned nibble;
        if (c >= '0' && c <= '9') nibble = c - '0';
        else if (c >= 'a' && c <= 'f') nibble = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') nibble = c - 'A' + 10;
        else return false;
        value = (value << 4) | nibble;
    }
    if (!value || value == 0xffffffffffffULL) return false;
    s->address_hi16 = (uint32_t)(value >> 32);
    s->address_lo32 = (uint32_t)value;
    return true;
}

esp_err_t gw_elm_save(const cJSON *json, const char **reason)
{
    if (!reason) return ESP_ERR_INVALID_ARG;
    *reason = "invalid_adapter_settings";
    if (!cJSON_IsObject(json)) return ESP_ERR_INVALID_ARG;
    const cJSON *rev = cJSON_GetObjectItemCaseSensitive(json, "rev");
    const cJSON *addr = cJSON_GetObjectItemCaseSensitive(json, "address");
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(json, "address_type");
    config_t candidate = {1, 1, 0, 0, 0};
    if (!cJSON_IsNumber(rev) || rev->valuedouble < 1 || rev->valuedouble > INT32_MAX ||
        rev->valuedouble != rev->valueint || !cJSON_IsString(addr) ||
        !address(addr->valuestring, &candidate) || !cJSON_IsString(type)) return ESP_ERR_INVALID_ARG;
    if (!strcmp(type->valuestring, "random")) candidate.address_type = 1;
    else if (strcmp(type->valuestring, "public")) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if ((uint32_t)rev->valueint != saved.revision &&
        saved.revision == ((uint32_t)rev->valueint == INT32_MAX ? 1U : (uint32_t)rev->valueint + 1) &&
        candidate.address_hi16 == saved.address_hi16 && candidate.address_lo32 == saved.address_lo32 &&
        candidate.address_type == saved.address_type) { error = ESP_OK; *reason = NULL; }
    else if ((uint32_t)rev->valueint != saved.revision) *reason = "settings_conflict";
    else if (busy()) *reason = "elm_busy";
    else {
        candidate.revision = saved.revision == INT32_MAX ? 1 : saved.revision + 1;
        nvs_handle_t handle;
        error = nvs_open("elm327", NVS_READWRITE, &handle);
        if (error == ESP_OK) {
            error = nvs_set_blob(handle, "adapter", &candidate, sizeof(candidate));
            if (error == ESP_OK) error = nvs_commit(handle);
            nvs_close(handle);
        }
        if (error == ESP_OK) { saved = candidate; publish(); gw_elm_fault_clear(); *reason = NULL; }
        else *reason = "storage_error";
    }
    xSemaphoreGive(lock);
    return error;
}

static esp_err_t request_locked(int operation)
{
    if (operation != GW_ELM_SCAN && operation != GW_ELM_READ_TEMPERATURE && operation != GW_ELM_LISTEN_HSCAN && operation != GW_ELM_SNAPSHOT && operation != GW_ELM_LIVE) return ESP_ERR_INVALID_ARG;
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (!busy() && !raw(GW_VAR_OTA_ACTIVE) &&
        raw(GW_VAR_REQUEST_PWR_GENERATION) == raw(GW_VAR_PWR_COMPLETED) &&
        !raw(GW_VAR_REQUEST_NETWORK_SUSPEND) &&
        (operation == GW_ELM_SCAN || configured())) {
        int32_t generation = raw(GW_VAR_REQUEST_ELM_GENERATION);
        varstore_write(GW_VAR_REQUEST_ELM_OPERATION, operation);
        // Serialized manual and refresh admission publishes commands. Force is never a trigger.
        varstore_write(GW_VAR_REQUEST_ELM_GENERATION, generation == INT32_MAX ? 1 : generation + 1);
        error = ESP_OK;
    }
    return error;
}

esp_err_t gw_elm_request(int operation)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t error = request_locked(operation);
    xSemaphoreGive(lock);
    return error;
}

esp_err_t gw_elm_scan(uint32_t expected_generation)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    uint32_t current = (uint32_t)raw(GW_VAR_REQUEST_ELM_GENERATION);
    uint32_t next = expected_generation == INT32_MAX ? 1U : expected_generation + 1;
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (current == expected_generation) error = request_locked(GW_ELM_SCAN);
    else if (current == next && raw(GW_VAR_REQUEST_ELM_OPERATION) == GW_ELM_SCAN) error = ESP_OK;
    xSemaphoreGive(lock);
    return error;
}

void gw_elm_refresh_poll(void)
{
    // A single pending generation coalesces bursts while a manual operation or
    // snapshot owns the adapter. Transport failure is consumed, never retried.
    xSemaphoreTake(lock, portMAX_DELAY);
    int32_t event = raw(GW_VAR_ELM_SNAPSHOT_REQUESTED);
    bool pending = event != raw(GW_VAR_ELM_SNAPSHOT_CONSUMED);
    bool skip = pending && !configured();
    bool admit = pending && configured() && !busy() && !raw(GW_VAR_OTA_ACTIVE) &&
        raw(GW_VAR_REQUEST_PWR_GENERATION) == raw(GW_VAR_PWR_COMPLETED) &&
        !raw(GW_VAR_REQUEST_NETWORK_SUSPEND);
    if (admit) {
        int32_t generation = raw(GW_VAR_REQUEST_ELM_GENERATION);
        varstore_write(GW_VAR_REQUEST_ELM_OPERATION, GW_ELM_SNAPSHOT);
        varstore_write(GW_VAR_REQUEST_ELM_GENERATION, generation == INT32_MAX ? 1 : generation + 1);
    }
    if (skip || admit) varstore_write(GW_VAR_ELM_SNAPSHOT_CONSUMED, event);
    xSemaphoreGive(lock);
}

bool gw_elm_live_active(uint64_t now_ms)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool active = gw_obd_session_active(&live, now_ms) && configured() &&
        !raw(GW_VAR_OTA_ACTIVE) && !raw(GW_VAR_REQUEST_NETWORK_SUSPEND) &&
        raw(GW_VAR_REQUEST_PWR_GENERATION) == raw(GW_VAR_PWR_COMPLETED);
    xSemaphoreGive(lock);
    return active;
}

void gw_elm_live_poll(uint64_t now_ms)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool active = gw_obd_session_active(&live, now_ms);
    varstore_write(GW_VAR_ELM_LIVE_REQUESTED, active);
    varstore_write(GW_VAR_ELM_LIVE_REMAINING_MS, active ? (int32_t)(live.expires - now_ms) : 0);
    if (active) (void)request_locked(GW_ELM_LIVE);
    xSemaphoreGive(lock);
}

esp_err_t gw_elm_live_save(const cJSON *args, const char *client, uint64_t now_ms, const char **reason)
{
    const cJSON *session = cJSON_GetObjectItemCaseSensitive(args, "session");
    const cJSON *seq = cJSON_GetObjectItemCaseSensitive(args, "sequence");
    const cJSON *active = cJSON_GetObjectItemCaseSensitive(args, "active");
    *reason = "invalid_argument";
    if (!cJSON_IsString(session) || strlen(session->valuestring) != 32 ||
        !cJSON_IsNumber(seq) || seq->valuedouble < 1 || seq->valuedouble > UINT32_MAX ||
        seq->valuedouble != (double)(uint32_t)seq->valuedouble || !cJSON_IsBool(active)) return ESP_ERR_INVALID_ARG;
    for (unsigned i = 0; i < 32; ++i) {
        char ch = session->valuestring[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    *reason = cJSON_IsTrue(active) && !configured() ? "adapter_not_configured" :
        gw_obd_session_update(&live, client, session->valuestring, (uint32_t)seq->valuedouble, cJSON_IsTrue(active), now_ms);
    xSemaphoreGive(lock);
    return *reason ? ESP_ERR_INVALID_STATE : ESP_OK;
}

static void format_address(char text[18], uint32_t hi, uint32_t lo)
{
    snprintf(text, 18, "%02X:%02X:%02X:%02X:%02X:%02X", (unsigned)(hi >> 8) & 255,
        (unsigned)hi & 255, (unsigned)(lo >> 24), (unsigned)(lo >> 16) & 255,
        (unsigned)(lo >> 8) & 255, (unsigned)lo & 255);
}

cJSON *gw_elm_phone_json(void)
{
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    char text[18];
    xSemaphoreTake(lock, portMAX_DELAY);
    format_address(text, saved.address_hi16, saved.address_lo32);
    cJSON_AddStringToObject(j, "address", configured() ? text : "");
    cJSON_AddStringToObject(j, "address_type", saved.address_type ? "random" : "public");
    cJSON_AddNumberToObject(j, "rev", saved.revision);
    cJSON_AddBoolToObject(j, "busy", busy());
    cJSON_AddNumberToObject(j, "generation", raw(GW_VAR_REQUEST_ELM_GENERATION));
    cJSON_AddNumberToObject(j, "completed", raw(GW_VAR_ELM_COMPLETED));
    cJSON_AddNumberToObject(j, "operation", raw(GW_VAR_REQUEST_ELM_OPERATION));
    cJSON_AddNumberToObject(j, "result", raw(GW_VAR_ELM_RESULT));
    fault_json(j);
    xSemaphoreGive(lock);
    cJSON *scan = cJSON_AddArrayToObject(j, "scan");
    int count = raw(GW_VAR_ELM_SCAN_COUNT);
    for (int i = 0; scan && i < count && i < GW_ELM_SCAN_CAPACITY; ++i) {
        size_t id = GW_VAR_ELM_SCAN1_HI16 + 4 * i;
        format_address(text, (uint32_t)raw(id), (uint32_t)raw(id + 1));
        cJSON *entry = cJSON_CreateArray();
        if (!entry) break;
        cJSON_AddItemToArray(entry, cJSON_CreateString(text));
        cJSON_AddItemToArray(entry, cJSON_CreateNumber(raw(id + 2)));
        cJSON_AddItemToArray(entry, cJSON_CreateNumber(raw(id + 3)));
        cJSON_AddItemToArray(scan, entry);
    }
    return j;
}

cJSON *gw_elm_json(void)
{
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    char text[18];
    xSemaphoreTake(lock, portMAX_DELAY);
    format_address(text, saved.address_hi16, saved.address_lo32);
    cJSON_AddStringToObject(j, "address", configured() ? text : "");
    cJSON_AddStringToObject(j, "address_type", saved.address_type ? "random" : "public");
    cJSON_AddNumberToObject(j, "rev", saved.revision);
    xSemaphoreGive(lock);
    cJSON_AddBoolToObject(j, "busy", busy());
    const struct { const char *key; size_t id; } fields[] = {
        {"state", GW_VAR_ELM_STATE}, {"result", GW_VAR_ELM_RESULT},
        {"last_error", GW_VAR_ELM_LAST_ERROR}, {"nrc", GW_VAR_ELM_NRC}, {"adapter_error", GW_VAR_ELM_ADAPTER_ERROR},
        {"stack_active", GW_VAR_ELM_STACK_ACTIVE}, {"identified", GW_VAR_ELM_IDENTIFIED},
        {"request", GW_VAR_REQUEST_ELM_GENERATION}, {"completed", GW_VAR_ELM_COMPLETED},
        {"tx_count", GW_VAR_ELM_TX_COUNT}, {"rx_bytes", GW_VAR_ELM_RX_BYTES},
        {"operation", GW_VAR_REQUEST_ELM_OPERATION},
        {"hscan_frames", GW_VAR_ELM_HSCAN_FRAMES}, {"hscan_duration_ms", GW_VAR_ELM_HSCAN_DURATION_MS},
        {"hscan_silent_mode", GW_VAR_ELM_HSCAN_SILENT_MODE},
        {"snapshot_requested", GW_VAR_ELM_SNAPSHOT_REQUESTED}, {"snapshot_consumed", GW_VAR_ELM_SNAPSHOT_CONSUMED},
        {"snapshot_index", GW_VAR_ELM_SNAPSHOT_INDEX}, {"snapshot_received", GW_VAR_ELM_SNAPSHOT_RECEIVED},
        {"snapshot_mask", GW_VAR_ELM_SNAPSHOT_MASK}, {"snapshot_duration_ms", GW_VAR_ELM_SNAPSHOT_DURATION_MS},
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i)
        cJSON_AddNumberToObject(j, fields[i].key, raw(fields[i].id));
    fault_json(j);
    varstore_snapshot_t sample = varstore_inspect(GW_VAR_ELM_TEMPERATURE_MC, 0);
    if (sample.state != VARSTORE_INVALID) {
        cJSON_AddNumberToObject(j, "temperature_mc", sample.value);
        cJSON_AddNumberToObject(j, "temperature_age_ms", sample.age_ms);
    } else cJSON_AddNullToObject(j, "temperature_mc");
    sample = varstore_inspect(GW_VAR_ELM_HSCAN_TEMPERATURE_MC, 0);
    if (sample.state != VARSTORE_INVALID) {
        cJSON_AddNumberToObject(j, "hscan_temperature_mc", sample.value);
        cJSON_AddNumberToObject(j, "hscan_temperature_age_ms", sample.age_ms);
    } else cJSON_AddNullToObject(j, "hscan_temperature_mc");
    sample = varstore_inspect(GW_VAR_ELM_HSCAN_RAW_HI, 0);
    if (sample.state != VARSTORE_INVALID) {
        const uint32_t hi = (uint32_t)sample.value, lo = (uint32_t)raw(GW_VAR_ELM_HSCAN_RAW_LO);
        char frame[40];
        snprintf(frame, sizeof(frame), "583 [%02X %02X %02X %02X %02X %02X %02X]",
            (unsigned)(hi >> 24), (unsigned)(hi >> 16) & 255, (unsigned)(hi >> 8) & 255, (unsigned)hi & 255,
            (unsigned)(lo >> 16) & 255, (unsigned)(lo >> 8) & 255, (unsigned)lo & 255);
        cJSON_AddStringToObject(j, "hscan_frame", frame);
        cJSON_AddNumberToObject(j, "hscan_frame_age_ms", sample.age_ms);
    } else cJSON_AddNullToObject(j, "hscan_frame");
    cJSON *scan = cJSON_AddArrayToObject(j, "scan");
    int count = raw(GW_VAR_ELM_SCAN_COUNT);
    for (int i = 0; scan && i < count && i < GW_ELM_SCAN_CAPACITY; ++i) {
        size_t id = GW_VAR_ELM_SCAN1_HI16 + 4 * i;
        format_address(text, (uint32_t)raw(id), (uint32_t)raw(id + 1));
        cJSON *entry = cJSON_CreateObject();
        if (!entry) break;
        cJSON_AddStringToObject(entry, "address", text);
        cJSON_AddStringToObject(entry, "address_type", raw(id + 2) ? "random" : "public");
        cJSON_AddNumberToObject(entry, "rssi", raw(id + 3));
        cJSON_AddItemToArray(scan, entry);
    }
    return j;
}
