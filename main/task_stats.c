// SPDX-License-Identifier: BSD-2-Clause
#include "task_stats.h"
#include "log_buffer.h"
#include "json_writer.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_private/freertos_idf_additions_priv.h"

#if !CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS || !CONFIG_FREERTOS_USE_TRACE_FACILITY || \
    !CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID || !CONFIG_FREERTOS_RUN_TIME_COUNTER_TYPE_U64 || \
    !CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER || CONFIG_FREERTOS_SMP || CONFIG_FREERTOS_UNICORE
#error "Task diagnostics require ESP-IDF dual-core FreeRTOS with trace, core IDs and 64-bit ESP timer stats"
#endif

#define TASK_CAPACITY 64
typedef struct {
    char name[configMAX_TASK_NAME_LEN];
    UBaseType_t id, priority, base_priority;
    eTaskState state;
    BaseType_t core, idle_core;
    uint64_t runtime_us;
    size_t stack_min_free_bytes;
    uintptr_t stack_base;
} task_row_t;

// Owned by the single HTTP server task; never allocated on its stack.
static TaskStatus_t snapshot[TASK_CAPACITY];
static task_row_t rows[TASK_CAPACITY];
static char output[1024];

static const uint32_t heap_caps[] = {
    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
    MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT,
    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
};
static const char *const heap_names[] = {"Internal RAM", "Internal DMA RAM", "PSRAM"};
#define HEAP_COUNT (sizeof(heap_caps) / sizeof(heap_caps[0]))

static esp_err_t flush(httpd_req_t *request, gw_json_writer_t *writer)
{
    if (writer->failed) return ESP_FAIL;
    const size_t length = gw_json_finish(writer);
    const esp_err_t result = length ? httpd_resp_send_chunk(request, output, (int)length) : ESP_OK;
    gw_json_init(writer, output, sizeof(output));
    return result;
}

static esp_err_t reserve_row(httpd_req_t *request, gw_json_writer_t *writer)
{
    // One escaped task name plus all scalar fields fits within this bound.
    // Flush only between objects; the client receives one continuous JSON document.
    const size_t reserve = 512 + 6 * configMAX_TASK_NAME_LEN;
    _Static_assert(512 + 6 * configMAX_TASK_NAME_LEN < sizeof(output), "Task row must fit the fixed JSON buffer");
    return writer->capacity - writer->used <= reserve ? flush(request, writer) : ESP_OK;
}

static const char *state_name(eTaskState state)
{
    switch (state) {
    case eRunning: return "running";
    case eReady: return "ready";
    case eBlocked: return "blocked";
    case eSuspended: return "suspended";
    case eDeleted: return "deleted";
    default: return "unknown";
    }
}

static esp_err_t error(httpd_req_t *request, const char *status, const char *text)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/plain");
    return httpd_resp_sendstr(request, text);
}

esp_err_t gw_tasks_get(httpd_req_t *request)
{
    configRUN_TIME_COUNTER_TYPE sampled_us = 0;
    TaskHandle_t idle[2] = {xTaskGetIdleTaskHandleForCore(0), xTaskGetIdleTaskHandleForCore(1)};
    // ESP-IDF 5.3 private kernel-lock wrappers keep task names alive until
    // copied. uxTaskGetSystemState re-enters this recursive lock internally.
    // No allocation/JSON/network/formatting inside the lock. Stack watermark
    // scanning is performed by the RTOS snapshot API itself.
    prvTakeKernelLock();
    UBaseType_t count = uxTaskGetSystemState(snapshot, TASK_CAPACITY, &sampled_us);
    TaskHandle_t running[2] = {xTaskGetCurrentTaskHandleForCore(0), xTaskGetCurrentTaskHandleForCore(1)};
    for (UBaseType_t i = 0; i < count; ++i) {
        const TaskStatus_t *s = &snapshot[i];
        task_row_t *row = &rows[i];
        memcpy(row->name, s->pcTaskName, sizeof(row->name));
        row->name[sizeof(row->name) - 1] = 0;
        row->id = s->xTaskNumber;
        row->priority = s->uxCurrentPriority;
        row->base_priority = s->uxBasePriority;
        // The SDK snapshot marks only its caller as running. Correct the
        // other core's current task while the same kernel lock is held.
        row->state = s->xHandle == running[0] || s->xHandle == running[1] ? eRunning : s->eCurrentState;
        row->core = s->xCoreID;
        row->idle_core = s->xHandle == idle[0] ? 0 : s->xHandle == idle[1] ? 1 : -1;
        row->runtime_us = s->ulRunTimeCounter;
        row->stack_min_free_bytes = (size_t)s->usStackHighWaterMark * sizeof(StackType_t);
        row->stack_base = (uintptr_t)s->pxStackBase;
    }
    prvReleaseKernelLock();
    if (!count) return error(request, "503 Service Unavailable", "Task snapshot capacity exceeded (64 tasks)");

    // No kernel lock here. Serialization and HTTP use fixed storage only.
    // These capability views overlap: internal DMA is a subset of internal RAM.
    multi_heap_info_t heaps[HEAP_COUNT];
    for (size_t i = 0; i < HEAP_COUNT; ++i) heap_caps_get_info(&heaps[i], heap_caps[i]);

    esp_err_t result = httpd_resp_set_type(request, "application/json");
    if (result != ESP_OK) return result;
    result = httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    if (result != ESP_OK) return result;
    gw_json_writer_t writer;
    gw_json_init(&writer, output, sizeof(output));
    gw_json_raw(&writer, "{");
    gw_json_string_field(&writer, "boot", gw_log_boot_id());
    gw_json_integer_field(&writer, "sampled_us", sampled_us);
    gw_json_integer_field(&writer, "cores", 2);
    gw_json_integer_field(&writer, "capacity", TASK_CAPACITY);
    gw_json_raw(&writer, ",\"heap\":[");
    for (size_t i = 0; i < HEAP_COUNT; ++i) {
        result = reserve_row(request, &writer);
        if (result != ESP_OK) return result;
        const multi_heap_info_t *info = &heaps[i];
        gw_json_raw(&writer, i ? ",{": "{");
        gw_json_string_field(&writer, "name", heap_names[i]);
        gw_json_integer_field(&writer, "total_bytes", info->total_free_bytes + info->total_allocated_bytes);
        gw_json_integer_field(&writer, "allocated_bytes", info->total_allocated_bytes);
        gw_json_integer_field(&writer, "free_bytes", info->total_free_bytes);
        gw_json_integer_field(&writer, "minimum_free_bytes", info->minimum_free_bytes);
        gw_json_integer_field(&writer, "largest_free_block_bytes", info->largest_free_block);
        gw_json_integer_field(&writer, "free_blocks", info->free_blocks);
        gw_json_raw(&writer, "}");
    }
    gw_json_raw(&writer, "],\"tasks\":[");
    for (UBaseType_t i = 0; i < count; ++i) {
        result = reserve_row(request, &writer);
        if (result != ESP_OK) return result;
        const task_row_t *row = &rows[i];
        char address[2 + sizeof(uintptr_t) * 2 + 1];
        snprintf(address, sizeof(address), "0x%08lx", (unsigned long)row->stack_base);
        gw_json_raw(&writer, i ? ",{": "{");
        gw_json_integer_field(&writer, "id", row->id);
        gw_json_string_field(&writer, "name", row->name);
        gw_json_string_field(&writer, "state", state_name(row->state));
        gw_json_integer_field(&writer, "priority", row->priority);
        gw_json_integer_field(&writer, "base_priority", row->base_priority);
        gw_json_key(&writer, "core");
        if (row->core == tskNO_AFFINITY) gw_json_raw(&writer, "null");
        else gw_json_scaled(&writer, row->core, 1);
        gw_json_key(&writer, "idle_core");
        if (row->idle_core < 0) gw_json_raw(&writer, "null");
        else gw_json_scaled(&writer, row->idle_core, 1);
        gw_json_integer_field(&writer, "runtime_us", row->runtime_us);
        gw_json_integer_field(&writer, "stack_min_free_bytes", row->stack_min_free_bytes);
        gw_json_string_field(&writer, "stack_base", address);
        gw_json_raw(&writer, "}");
    }
    gw_json_raw(&writer, "]}");
    result = flush(request, &writer);
    if (result != ESP_OK) return result;
    return httpd_resp_send_chunk(request, NULL, 0);
}
