// SPDX-License-Identifier: BSD-2-Clause
#include "charge_schedule.h"
#include "vehicle_clock.h"
#include "vehicle_control.h"
#include "process_data.h"
#include "can_config.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "pt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { uint32_t enabled, days, from, to; } slot_t;
typedef struct { uint32_t version, revision, enabled, count; slot_t slots[GW_CHARGE_SCHEDULE_SLOTS]; } config_t;
// Journal before pause TX: a reset after vehicle acceptance must still undo it.
typedef struct { uint32_t version, pending, until, mode; } journal_t;
static config_t saved;
static journal_t journal;
static SemaphoreHandle_t lock;
enum { DISABLED, WAIT_CLOCK, IDLE, BLOCKED, SKIPPED, PAUSING, RESUMING, RETRY, BUSY, UNAVAILABLE, STORAGE_ERROR };
static struct {
    struct pt pt;
    uint64_t last_tick;
    uint32_t tmr, retry_tmr, revision, next, attempts;
    uint32_t storage_target, storage_until;
    bool storage_pending, cancelled;
    bool initialized, was_blocked, consumed, inflight, pausing;
    int state, result;
} c;

static bool capable(void) { return GW_CAN_ENABLED && GW_CAN_IS_INFO; }
static bool integer(const cJSON *v, int lo, int hi)
{ return cJSON_IsNumber(v) && isfinite(v->valuedouble) && floor(v->valuedouble)==v->valuedouble && v->valuedouble>=lo && v->valuedouble<=hi; }
static bool keys(const cJSON *o, const char *const *names, unsigned count)
{
    if (!cJSON_IsObject(o)) return false;
    uint32_t seen=0;
    for (const cJSON *p=o->child;p;p=p->next) {
        unsigned i=0; while (i<count && strcmp(p->string,names[i])) ++i;
        if (i==count || (seen & (1U<<i))) return false;
        seen |= 1U<<i;
    }
    return seen == (1U<<count)-1;
}
static bool time_value(const cJSON *v, uint32_t *out)
{
    if (!cJSON_IsString(v) || strlen(v->valuestring)!=5) return false;
    const char *s=v->valuestring;
    if (s[2]!=':' || s[0]<'0' || s[0]>'2' || s[1]<'0' || s[1]>'9' || s[3]<'0' || s[3]>'5' || s[4]<'0' || s[4]>'9') return false;
    *out=((s[0]-'0')*10+s[1]-'0')*60+(s[3]-'0')*10+s[4]-'0';
    return *out<1440;
}
static bool valid(const config_t *s)
{
    if (s->version!=1 || !s->revision || s->revision>INT32_MAX || s->enabled>1 || s->count>GW_CHARGE_SCHEDULE_SLOTS) return false;
    bool any=false;
    for (unsigned i=0;i<s->count;++i) {
        const slot_t *p=&s->slots[i];
        if (p->enabled>1 || !p->days || p->days>127 || p->from>1439 || p->to>1439 || p->from==p->to) return false;
        any |= p->enabled!=0;
    }
    return !s->enabled || any;
}
static void publish(void)
{
    varstore_invalidate(GW_VAR_CHARGE_PLAN_REVISION);
    varstore_write(GW_VAR_CHARGE_PLAN_ENABLED,saved.enabled);
    varstore_write(GW_VAR_CHARGE_PLAN_COUNT,saved.count);
    for (unsigned i=0;i<GW_CHARGE_SCHEDULE_SLOTS;++i) {
        size_t id=GW_VAR_CHARGE_PLAN_SLOT1_ENABLED+i*4;
        varstore_write(id,saved.slots[i].enabled); varstore_write(id+1,saved.slots[i].days);
        varstore_write(id+2,saved.slots[i].from); varstore_write(id+3,saved.slots[i].to);
    }
    varstore_write(GW_VAR_CHARGE_PLAN_REVISION,saved.revision);
}
static bool config(config_t *s)
{
    int rev=varstore_read(GW_VAR_CHARGE_PLAN_REVISION,0,0);
    *s=(config_t){.version=1,.revision=rev,.enabled=varstore_read(GW_VAR_CHARGE_PLAN_ENABLED,0,-1),.count=varstore_read(GW_VAR_CHARGE_PLAN_COUNT,0,-1)};
    if (s->count>GW_CHARGE_SCHEDULE_SLOTS) return false;
    for (unsigned i=0;i<s->count;++i) {
        size_t id=GW_VAR_CHARGE_PLAN_SLOT1_ENABLED+i*4;
        s->slots[i]=(slot_t){varstore_read(id,0,-1),varstore_read(id+1,0,-1),varstore_read(id+2,0,-1),varstore_read(id+3,0,-1)};
    }
    return rev==varstore_read(GW_VAR_CHARGE_PLAN_REVISION,0,0) && valid(s);
}
static bool blocked(const config_t *s, uint32_t minute)
{
    if (!s->enabled) return false;
    unsigned day=gw_vehicle_clock_weekday(minute), now=minute%1440;
    for (unsigned i=0;i<s->count;++i) {
        const slot_t *p=&s->slots[i]; if (!p->enabled) continue;
        bool today=(p->days & (1U<<(6-day)))!=0;
        bool yesterday=(p->days & (1U<<(6-(day+6)%7)))!=0;
        if (p->from<p->to ? today && now>=p->from && now<p->to :
            (today && now>=p->from) || (yesterday && now<p->to)) return true;
    }
    return false;
}
static uint32_t boundary(const config_t *s, uint32_t now)
{
    bool current=blocked(s,now); uint32_t best=UINT32_MAX;
    int64_t base=(int64_t)(now/1440)*1440;
    for (int d=-1;d<=8;++d) {
        int64_t start=base+d*1440; if (start<0) continue;
        unsigned day=gw_vehicle_clock_weekday((uint32_t)start);
        for (unsigned i=0;i<s->count;++i) {
            const slot_t *p=&s->slots[i]; if (!p->enabled || !(p->days & (1U<<(6-day)))) continue;
            uint32_t edges[2]={(uint32_t)start+p->from,(uint32_t)start+p->to+(p->to<p->from ? 1440 : 0)};
            for (unsigned a=0;a<2;++a)
                if (edges[a]>now && edges[a]<best && blocked(s,edges[a])!=current) best=edges[a];
        }
    }
    return best;
}
static bool connected(void)
{
    varstore_snapshot_t s=varstore_inspect(GW_VAR_CHARGE_CONNECTED,0);
    return s.raw_valid && s.raw_value==1;
}
bool gw_charge_schedule_can_pause(void)
{
    varstore_snapshot_t charge=varstore_inspect(GW_VAR_CHARGE_STATE,5000);
    varstore_snapshot_t hmi=varstore_inspect(GW_VAR_BSI_CHARGING_HMI_STATE,5000);
    varstore_snapshot_t mode=varstore_inspect(GW_VAR_BSI_CHARGE_SCHEDULE_RAW,5000);
    return connected() && charge.raw_valid && charge.raw_value==2 && hmi.raw_valid && hmi.raw_value==1 &&
        mode.raw_valid && (mode.raw_value & 0xC000)==0x8000 && (mode.raw_value & 0x7FF)<1440;
}
static bool persist(uint32_t pending, uint32_t until, uint32_t mode)
{
    journal_t next={2,pending,until,mode};
    if (!memcmp(&next,&journal,sizeof(next))) return true;
    nvs_handle_t h; xSemaphoreTake(lock,portMAX_DELAY);
    esp_err_t err=nvs_open("gateway",NVS_READWRITE,&h);
    if (err==ESP_OK) {
        err=nvs_set_blob(h,"charge_pause",&next,sizeof(next));
        if (err==ESP_OK) err=nvs_commit(h);
        nvs_close(h);
    }
    if (err==ESP_OK) journal=next;
    xSemaphoreGive(lock);
    varstore_write(GW_VAR_CHARGE_PLAN_PENDING,journal.pending);
    varstore_write(GW_VAR_CHARGE_PLAN_UNTIL_MINUTE,journal.until);
    return err==ESP_OK;
}

esp_err_t gw_charge_schedule_init(void)
{
    if (!lock) lock=xSemaphoreCreateMutex();
    if (!lock) return ESP_ERR_NO_MEM;
    saved=(config_t){.version=1,.revision=1}; journal=(journal_t){2,0,0,0};
    nvs_handle_t h; esp_err_t err=nvs_open("gateway",NVS_READONLY,&h);
    if (err!=ESP_OK && err!=ESP_ERR_NVS_NOT_FOUND) return err;
    if (err==ESP_OK) {
        size_t size=sizeof(saved); err=nvs_get_blob(h,"charge_plan",&saved,&size);
        if (err==ESP_OK && (size!=sizeof(saved) || !valid(&saved))) err=ESP_ERR_INVALID_STATE;
        if (err==ESP_ERR_NVS_NOT_FOUND) err=ESP_OK;
        if (err==ESP_OK) {
            size=sizeof(journal); err=nvs_get_blob(h,"charge_pause",&journal,&size);
            if (err==ESP_OK && journal.version==1 && size==3*sizeof(uint32_t)) {
                // Legacy ownership could have been acquired from a manual delay.
                journal=(journal_t){2,0,0,0};
                ESP_LOGI("charge_plan","Discarded legacy pause ownership; schedules preserved");
            } else if (err==ESP_OK && (size!=sizeof(journal) || journal.version!=2 || journal.pending>2 ||
                (journal.pending && ((journal.mode & 0xC000)!=0xC000 || (journal.mode & 0x7FF)>1439)))) err=ESP_ERR_INVALID_STATE;
            if (err==ESP_ERR_NVS_NOT_FOUND) err=ESP_OK;
        }
        nvs_close(h); if (err!=ESP_OK) return err;
    }
    memset(&c,0,sizeof(c)); PT_INIT(&c.pt); c.last_tick=(uint64_t)esp_timer_get_time()/1000;
    publish(); varstore_write(GW_VAR_CHARGE_PLAN_PENDING,journal.pending);
    varstore_write(GW_VAR_CHARGE_PLAN_UNTIL_MINUTE,journal.until);
    varstore_write(GW_VAR_CHARGE_PLAN_STATE,saved.enabled ? WAIT_CLOCK : DISABLED);
    varstore_write(GW_VAR_CHARGE_PLAN_LAST_RESULT,0);
    varstore_invalidate(GW_VAR_CHARGE_PLAN_REMAINING_S);
    varstore_invalidate(GW_VAR_CHARGE_PLAN_NEXT_MINUTE);
    return ESP_OK;
}

esp_err_t gw_charge_schedule_save(const cJSON *args, const char **reason)
{
    *reason="invalid_argument";
    static const char *const fields[]={"rev","enabled","blocked_intervals"};
    static const char *const slot_fields[]={"enabled","days","from","to"};
    if (!keys(args,fields,3)) return ESP_ERR_INVALID_ARG;
    const cJSON *rev=cJSON_GetObjectItemCaseSensitive(args,"rev"), *enabled=cJSON_GetObjectItemCaseSensitive(args,"enabled"),
        *slots=cJSON_GetObjectItemCaseSensitive(args,"blocked_intervals");
    if (!integer(rev,1,INT32_MAX) || !cJSON_IsBool(enabled) || !cJSON_IsArray(slots) || cJSON_GetArraySize(slots)>GW_CHARGE_SCHEDULE_SLOTS) return ESP_ERR_INVALID_ARG;
    config_t next={.version=1,.revision=1,.enabled=cJSON_IsTrue(enabled),.count=cJSON_GetArraySize(slots)};
    for (unsigned i=0;i<next.count;++i) {
        const cJSON *p=cJSON_GetArrayItem(slots,i), *e=cJSON_GetObjectItemCaseSensitive(p,"enabled"), *days=cJSON_GetObjectItemCaseSensitive(p,"days");
        if (!keys(p,slot_fields,4) || !cJSON_IsBool(e) || !integer(days,1,127) ||
            !time_value(cJSON_GetObjectItemCaseSensitive(p,"from"),&next.slots[i].from) ||
            !time_value(cJSON_GetObjectItemCaseSensitive(p,"to"),&next.slots[i].to)) return ESP_ERR_INVALID_ARG;
        next.slots[i].enabled=cJSON_IsTrue(e); next.slots[i].days=days->valueint;
    }
    if (!valid(&next)) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(lock,portMAX_DELAY);
    next.revision=saved.revision;
    if (!memcmp(&next,&saved,sizeof(next))) { xSemaphoreGive(lock); *reason=NULL; return ESP_OK; }
    if ((uint32_t)rev->valueint!=saved.revision) { xSemaphoreGive(lock); *reason="settings_conflict"; return ESP_ERR_INVALID_STATE; }
    next.revision=next.revision==INT32_MAX ? 1 : next.revision+1;
    nvs_handle_t h; esp_err_t err=nvs_open("gateway",NVS_READWRITE,&h);
    if (err==ESP_OK) {
        err=nvs_set_blob(h,"charge_plan",&next,sizeof(next)); if (err==ESP_OK) err=nvs_commit(h); nvs_close(h);
    }
    if (err==ESP_OK) { saved=next; publish(); }
    xSemaphoreGive(lock); *reason=err==ESP_OK ? NULL : "storage_error"; return err;
}

bool gw_charge_schedule_permitted(bool pause)
{
    config_t s; uint32_t minute,second,age;
    if (!pause) return !c.cancelled && varstore_read(GW_VAR_CHARGE_PLAN_PENDING,0,0)!=0;
    return !c.cancelled && config(&s) && gw_vehicle_clock_read(&minute,&second,&age) && blocked(&s,minute);
}
// Called by the serialized vehicle controller immediately before its first mode TX.
// Receiving the same delayed mode is not evidence that we paused charging.
bool gw_charge_schedule_claim_pause(uint16_t mode)
{
    if (!gw_charge_schedule_permitted(true) || !gw_charge_schedule_can_pause()) {
        c.consumed=true;
        ESP_LOGI("charge_plan","Pause skipped: charging stopped or delayed mode already active");
        return false;
    }
    if (!persist(1,c.next,mode & 0xC7FF)) {
        c.state=STORAGE_ERROR; c.retry_tmr=60000;
        return false;
    }
    ESP_LOGI("charge_plan","Own pause admitted: charging in progress, immediate -> delayed");
    return true;
}
void gw_charge_schedule_manual_override(void)
{
    c.consumed=true; c.cancelled=true;
    // Also replace a deferred storage update, which must not resurrect ownership.
    c.storage_pending=false;
    if (journal.pending && !persist(0,0,0)) {
        c.storage_pending=true; c.storage_target=0; c.storage_until=0;
        c.state=STORAGE_ERROR; c.retry_tmr=60000;
    }
    c.tmr=0;
    ESP_LOGI("charge_plan","Pause ownership released: charge mode/time changed outside scheduler");
}
bool gw_charge_schedule_resume_current(void)
{
    if (!gw_charge_schedule_permitted(false)) return false;
    varstore_snapshot_t mode=varstore_inspect(GW_VAR_BSI_CHARGE_SCHEDULE_RAW,1000);
    if (mode.raw_valid && (mode.raw_value & 0x8000) &&
        (mode.raw_value & 0xC7FF)!=(int32_t)journal.mode) {
        gw_charge_schedule_manual_override();
        return false;
    }
    return true;
}
bool gw_charge_schedule_blocks_sleep(void)
{
    return capable() && (varstore_read(GW_VAR_CHARGE_PLAN_PENDING,0,0)!=0 ||
        (varstore_read(GW_VAR_CHARGE_PLAN_ENABLED,0,0)==1 && connected()));
}
void gw_charge_schedule_completed(bool pause, int result, bool mode_submitted)
{
    c.inflight=false; c.result=result; varstore_write(GW_VAR_CHARGE_PLAN_LAST_RESULT,result);
    bool change=false; uint32_t target=journal.pending,until=journal.until;
    if (pause) {
        if (result==GW_CONTROL_RESULT_OK) {
            target=2;change=true;
            c.consumed=true;
        } else if (!mode_submitted) { target=until=0;change=true; }
    } else if (result==GW_CONTROL_RESULT_OK) {target=until=0;change=true;}
    if(change && !persist(target,until,target ? journal.mode : 0)) {
        c.storage_pending=true;c.storage_target=target;c.storage_until=until;
        c.state=STORAGE_ERROR;c.retry_tmr=60000;
    }
    if (result!=GW_CONTROL_RESULT_OK) c.retry_tmr=60000;
    c.tmr=0;
}

static PT_THREAD(Planner(void))
{
    PT_BEGIN(&c.pt);
    (void)PT_YIELD_FLAG;
    for (;;) {
        if (!c.tmr) {
            config_t s; uint32_t minute=0,second=0,age=0;
            bool configured=config(&s), have_clock=gw_vehicle_clock_read(&minute,&second,&age);
            bool active=configured && have_clock && blocked(&s,minute);
            if (configured && c.revision!=s.revision) { c.revision=s.revision; c.initialized=false; c.attempts=0; c.retry_tmr=0; }
            if (have_clock && (!c.initialized || active!=c.was_blocked)) {
                c.consumed=false; c.cancelled=false; c.attempts=0; c.retry_tmr=0; c.initialized=true; c.was_blocked=active;
            }
            c.next=configured && have_clock ? boundary(&s,minute) : UINT32_MAX;
            if (journal.pending==2 && !c.inflight && !c.storage_pending && !c.cancelled)
                (void)gw_charge_schedule_resume_current();
            bool resume=!c.cancelled && journal.pending && configured && (!s.enabled || (have_clock && !active));
            if(c.storage_pending && !c.retry_tmr) {
                if(persist(c.storage_target,c.storage_until,c.storage_target ? journal.mode : 0)) c.storage_pending=false;
                else c.retry_tmr=60000;
            }
            if (journal.pending && active && journal.until!=c.next && !persist(journal.pending,c.next,journal.mode)) c.state=STORAGE_ERROR;
            if (c.inflight) c.state=c.pausing ? PAUSING : RESUMING;
            else if(c.storage_pending) c.state=STORAGE_ERROR;
            else if (!configured) c.state=UNAVAILABLE;
            else if (!s.enabled && !journal.pending) c.state=DISABLED;
            else if (!have_clock && !resume) c.state=WAIT_CLOCK;
            else if (!gw_vehicle_control_available()) c.state=UNAVAILABLE;
            else if (c.retry_tmr || c.attempts>=3) c.state=c.state==STORAGE_ERROR ? STORAGE_ERROR : RETRY;
            else if (resume || (active && !c.consumed && journal.pending!=2)) {
                if (!resume && !gw_charge_schedule_can_pause()) {
                    c.consumed=true; c.state=SKIPPED;
                    ESP_LOGI("charge_plan","Period skipped: no current charging in immediate mode");
                }
                else if (!gw_vehicle_control_schedule_ready()) c.state=BUSY;
                else {
                    if (gw_vehicle_control_schedule(!resume)) {
                        ++c.attempts; c.inflight=true; c.pausing=!resume; c.state=resume ? RESUMING : PAUSING;
                    } else c.state=BUSY;
                }
            } else c.state=active ? (journal.pending ? BLOCKED : SKIPPED) : IDLE;
            varstore_write(GW_VAR_CHARGE_PLAN_STATE,c.state);
            if (c.next!=UINT32_MAX && have_clock) {
                varstore_write(GW_VAR_CHARGE_PLAN_NEXT_MINUTE,c.next);
                varstore_write(GW_VAR_CHARGE_PLAN_REMAINING_S,(c.next-minute)*60U-second);
            } else {
                varstore_invalidate(GW_VAR_CHARGE_PLAN_NEXT_MINUTE); varstore_invalidate(GW_VAR_CHARGE_PLAN_REMAINING_S);
            }
            c.tmr=1000;
        }
        PT_YIELD(&c.pt);
    }
    PT_END(&c.pt);
}
void gw_charge_schedule_tick(void)
{
    uint64_t now=(uint64_t)esp_timer_get_time()/1000, tick=now>=c.last_tick ? now-c.last_tick : 0; c.last_tick=now;
    c.tmr=c.tmr>tick ? c.tmr-(uint32_t)tick : 0;
    c.retry_tmr=c.retry_tmr>tick ? c.retry_tmr-(uint32_t)tick : 0;
    (void)PT_SCHEDULE(Planner());
}
cJSON *gw_charge_schedule_json(void)
{
    config_t s; if (!config(&s)) { xSemaphoreTake(lock,portMAX_DELAY); s=saved; xSemaphoreGive(lock); }
    cJSON *j=cJSON_CreateObject(); if (!j) return NULL;
    cJSON_AddNumberToObject(j,"rev",s.revision); cJSON_AddBoolToObject(j,"enabled",s.enabled!=0);
    cJSON *slots=cJSON_AddArrayToObject(j,"blocked_intervals");
    for (unsigned i=0;slots && i<s.count;++i) {
        cJSON *p=cJSON_CreateObject(); if (!p) { cJSON_Delete(j); return NULL; }
        char from[6],to[6]; snprintf(from,sizeof(from),"%02u:%02u",(unsigned)(s.slots[i].from/60%24),(unsigned)(s.slots[i].from%60));
        snprintf(to,sizeof(to),"%02u:%02u",(unsigned)(s.slots[i].to/60%24),(unsigned)(s.slots[i].to%60));
        cJSON_AddBoolToObject(p,"enabled",s.slots[i].enabled!=0); cJSON_AddNumberToObject(p,"days",s.slots[i].days);
        cJSON_AddStringToObject(p,"from",from); cJSON_AddStringToObject(p,"to",to); cJSON_AddItemToArray(slots,p);
    }
    static const char *const states[]={"disabled","waiting_clock","idle","blocked","skipped","pausing","resuming","retry","busy","unavailable","storage_error"};
    int state=varstore_read(GW_VAR_CHARGE_PLAN_STATE,0,DISABLED);
    cJSON_AddStringToObject(j,"state",state>=0 && state<=STORAGE_ERROR ? states[state] : "unavailable");
    cJSON_AddBoolToObject(j,"active",varstore_read(GW_VAR_CHARGE_PLAN_PENDING,0,0)==2);
    int next=varstore_read(GW_VAR_CHARGE_PLAN_NEXT_MINUTE,0,-1); char text[17];
    if (next>=0 && gw_vehicle_clock_format((uint32_t)next,text)) cJSON_AddStringToObject(j,"next_local",text); else cJSON_AddNullToObject(j,"next_local");
    cJSON_AddNumberToObject(j,"last_result",varstore_read(GW_VAR_CHARGE_PLAN_LAST_RESULT,0,0));
    cJSON_AddItemToObject(j,"clock",gw_vehicle_clock_json());
    return j;
}
