// SPDX-License-Identifier: BSD-2-Clause
// RTOS/HTTP boundary substitutes; the actual task_stats.c serializer is used.
#include "task_stats.h"
#include "esp_heap_caps.h"
#include "freertos/task.h"
#include <string.h>
static char body[32768], status[64], names[3][configMAX_TASK_NAME_LEN];
static int locked, errors, mode, result;
void gw_test_http_chunks_reset(int fail_chunk);
const char *gw_test_vars_body(void);
void gw_test_http_unlocked(void) { if (locked) ++errors; }
void prvTakeKernelLock(void) { if (locked) ++errors; locked = 1; }
void prvReleaseKernelLock(void)
{
    if (!locked) ++errors;
    locked = 0;
    // Model names becoming invalid as soon as the snapshot lock is released.
    memset(names, 'x', sizeof(names));
}
TaskHandle_t xTaskGetIdleTaskHandleForCore(BaseType_t core) { return (TaskHandle_t)(uintptr_t)(core + 1); }
TaskHandle_t xTaskGetCurrentTaskHandleForCore(BaseType_t core) { if (!locked) ++errors; return (TaskHandle_t)(uintptr_t)(core + 1); }
UBaseType_t uxTaskGetSystemState(TaskStatus_t *tasks, UBaseType_t capacity, configRUN_TIME_COUNTER_TYPE *time)
{
    if (!locked || capacity != 64) ++errors;
    if (mode == 1) return 0;
    *time = 6000000000ULL;
    strcpy(names[0], "IDLE0"); strcpy(names[1], "IDLE1"); strcpy(names[2], "worker");
    if (mode == 3) { memset(names[2], 1, sizeof(names[2]) - 1); names[2][sizeof(names[2]) - 1] = 0; }
    if (mode == 4) *time = 9007199254740993ULL;
    unsigned count = mode == 2 || mode == 3 ? 64 : 3;
    for (unsigned i = 0; i < count; ++i) tasks[i] = (TaskStatus_t){
        .xHandle=(TaskHandle_t)(uintptr_t)(i+1), .pcTaskName=names[i < 2 ? i : 2], .xTaskNumber=i+10,
        .eCurrentState=i==2?eBlocked:eReady, .uxCurrentPriority=4, .uxBasePriority=3,
        .ulRunTimeCounter=(mode == 4 ? 9007199254740993ULL : 5000000000ULL)+i, .pxStackBase=(StackType_t *)(uintptr_t)0x3fc90100,
        .usStackHighWaterMark=1536, .xCoreID=i==2?tskNO_AFFINITY:(BaseType_t)i};
    return count;
}
esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *text) { (void)r; if (locked) ++errors; strcpy(status, text); return ESP_OK; }
esp_err_t httpd_resp_set_type(httpd_req_t *r, const char *text) { (void)r; (void)text; if (locked) ++errors; return ESP_OK; }
esp_err_t httpd_resp_set_hdr(httpd_req_t *r, const char *key, const char *text) { (void)r; if (locked || strcmp(key,"Cache-Control") || strcmp(text,"no-store")) ++errors; return ESP_OK; }
esp_err_t httpd_resp_sendstr(httpd_req_t *r, const char *text) { (void)r; if (locked) ++errors; strcpy(body,text); return ESP_OK; }
const char *gw_test_tasks(int scenario)
{
    mode=scenario; errors=locked=0; strcpy(status,"200 OK"); body[0]=0;
    gw_test_http_chunks_reset(scenario == 5 ? 2 : 0);
    result = gw_tasks_get(0);
    return body[0] ? body : gw_test_vars_body();
}
const char *gw_test_tasks_status(void) { return status; }
int gw_test_tasks_errors(void) { return errors+locked; }
int gw_test_tasks_result(void) { return result; }

void heap_caps_get_info(multi_heap_info_t *info, uint32_t caps)
{
    if (locked) ++errors; // Heap collection must happen outside the kernel lock.
    *info = (multi_heap_info_t){0};
    if (caps & MALLOC_CAP_SPIRAM) return;
    *info = (multi_heap_info_t){.total_free_bytes=100000, .total_allocated_bytes=200000,
        .largest_free_block=64000, .minimum_free_bytes=90000, .free_blocks=7};
    if (caps & MALLOC_CAP_DMA) {
        info->total_free_bytes=50000; info->total_allocated_bytes=120000;
        info->largest_free_block=32000; info->minimum_free_bytes=40000;
    }
}
