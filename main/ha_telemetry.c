// SPDX-License-Identifier: BSD-2-Clause
#include "process_data.h"
#include <stdio.h>
#include <string.h>
#include "ha_telemetry.h"
#include "udp_protocol.h"
#include "json_writer.h"

typedef enum { NUMBER, BOOLEAN, ENUMERATION, LOCAL_TIME, AGE_SECONDS, PROGRAM, REFRESH_BUTTON } field_kind_t;
typedef struct {
    uint32_t var;
    const char *key, *name, *unit, *device_class;
    unsigned divisor;
    int32_t lo, hi;
    field_kind_t kind;
    const char *const *options;
} field_t;

static const char *const climate_options[] = {"off", "on"};
static const char *const charge_options[] = {"disconnected", "waiting", "charging", "complete", "fault"};
static const char *const mode_options[] = {"immediate", "delayed"};
static const char *const bsi_options[] = {"standby", "normal", "going_to_sleep", "waking", "communication_off"};
static const char *const lock_options[] = {"invalid", "locked", "superlocked", "unlocked", "driver_unlocked", "cab_unlocked", "load_area_unlocked"};
static const char *const limit_options[] = {"disabled", "monitoring", "waiting_data", "busy", "requesting", "limit_reached", "retry", "unavailable", "low_aux_battery"};
static const field_t fields[] = {
    {GW_VAR_CHARGE_LIMIT_ENABLED,"charge_limit_enabled","Charge limit enabled",NULL,NULL,1,0,1,BOOLEAN,NULL},
    {GW_VAR_CHARGE_LIMIT_SOC_PCT_X10,"charge_limit_soc_pct","Charge limit target","%",NULL,10,10,1000,NUMBER,NULL},
    {GW_VAR_CHARGE_LIMIT_STATE,"charge_limit_state","Charge limit state",NULL,"enum",1,0,8,ENUMERATION,limit_options},
    {GW_VAR_BSI_AUX_BATTERY_SOC_PCT_X10,"aux_battery_soc_pct","12V battery state of charge","%","battery",10,0,1000,NUMBER,NULL},
    {GW_VAR_BSI_AUX_BATTERY_VOLTAGE_MV,"aux_battery_voltage_v","12V battery voltage","V","voltage",1000,0,32000,NUMBER,NULL},
    {GW_VAR_CLIMATE_LEFT_SETPOINT_MC,"climate_left_setpoint_c","Front left setpoint","°C","temperature",1000,0,60000,NUMBER,NULL},
    {GW_VAR_CLIMATE_RIGHT_SETPOINT_MC,"climate_right_setpoint_c","Front right setpoint","°C","temperature",1000,0,60000,NUMBER,NULL},
    {GW_VAR_ICSV_EVAPORATOR_MC,"evaporator_c","Evaporator temperature","°C","temperature",1000,-40000,85000,NUMBER,NULL},

    {GW_VAR_SOC_PCT_X10,"soc_pct","Battery state of charge","%","battery",10,0,1000,NUMBER,NULL},
    {GW_VAR_RANGE_KM_X10,"range_km","Estimated range","km","distance",10,0,20000,NUMBER,NULL},
    {GW_VAR_OUTSIDE_MC,"outside_c","Outside temperature","°C","temperature",1000,-60000,100000,NUMBER,NULL},
    {GW_VAR_ODOMETER_KM,"odometer_km","Odometer","km","distance",1,0,10000000,NUMBER,NULL},
    {GW_VAR_VEHICLE_AWAKE,"awake","Vehicle awake",NULL,NULL,1,0,1,BOOLEAN,NULL},
    {GW_VAR_VEHICLE_PARKED,"parked","Vehicle parked",NULL,NULL,1,0,1,BOOLEAN,NULL},
    {GW_VAR_CLIMATE_STATE,"climate_state","Reported preconditioning state",NULL,"enum",1,0,1,ENUMERATION,climate_options},
    {GW_VAR_CHARGE_STATE,"charge_state","Charging state",NULL,"enum",1,0,4,ENUMERATION,charge_options},
    {GW_VAR_CHARGE_MODE,"charge_mode","Charging mode",NULL,"enum",1,0,1,ENUMERATION,mode_options},
    {GW_VAR_CHARGE_CONNECTED,"charge_connected","Charging cable",NULL,"plug",1,0,1,BOOLEAN,NULL},
    {GW_VAR_CHARGE_START_MINUTE,"charge_start_local","Delayed charging start",NULL,NULL,1,0,1439,LOCAL_TIME,NULL},
    {GW_VAR_BSI_POWER_MANAGEMENT,"bsi_state","BSI state",NULL,"enum",1,0,4,ENUMERATION,bsi_options},
    {GW_VAR_SOC_PCT_X10,"vehicle_data_age_s","Battery data age","s","duration",1,0,1000,AGE_SECONDS,NULL},
    {GW_VAR_BSI_CHARGE_SCHEDULE_AVAILABLE,"charge_schedule_available","Charging schedule available",NULL,NULL,1,0,1,BOOLEAN,NULL},
    {GW_VAR_BSI_PRECOND_AVAILABLE,"preconditioning_available","Preconditioning available",NULL,NULL,1,0,1,BOOLEAN,NULL},
    {GW_VAR_BSI_PRECOND_ASAP,"preconditioning_requested","Immediate preconditioning accepted",NULL,NULL,1,0,1,BOOLEAN,NULL},
    {GW_VAR_BSI_DOOR_DRIVER_OPEN,"door_driver_open","Driver door",NULL,"door",1,0,1,BOOLEAN,NULL},
    {GW_VAR_BSI_DOOR_PASSENGER_OPEN,"door_passenger_open","Passenger door",NULL,"door",1,0,1,BOOLEAN,NULL},
    {GW_VAR_BSI_DOOR_REAR_LEFT_OPEN,"door_rear_left_open","Rear left door",NULL,"door",1,0,1,BOOLEAN,NULL},
    {GW_VAR_BSI_DOOR_REAR_RIGHT_OPEN,"door_rear_right_open","Rear right door",NULL,"door",1,0,1,BOOLEAN,NULL},
    {GW_VAR_BSI_TRUNK_OPEN,"trunk_open","Boot",NULL,"door",1,0,1,BOOLEAN,NULL},
    {GW_VAR_BSI_LOCKING_STATE,"locking_state","Vehicle locking state",NULL,"enum",1,1,6,ENUMERATION,lock_options},
    {GW_VAR_BSI_TRIP1_AVERAGE_X10,"trip1_average","Trip 1 average consumption","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_TRIP2_AVERAGE_X10,"trip2_average","Trip 2 average consumption","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_TRIP_INSTANT_X10,"trip_instant","Instant consumption","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_TRIP1_DISTANCE_KM,"trip1_distance_km","Trip 1 distance","km","distance",1,0,65534,NUMBER,NULL},
    {GW_VAR_BSI_TRIP2_DISTANCE_KM,"trip2_distance_km","Trip 2 distance","km","distance",1,0,65534,NUMBER,NULL},
    {GW_VAR_BSI_TRIP1_SPEED_KMH,"trip1_speed_kmh","Trip 1 average speed","km/h","speed",1,0,254,NUMBER,NULL},
    {GW_VAR_BSI_TRIP2_SPEED_KMH,"trip2_speed_kmh","Trip 2 average speed","km/h","speed",1,0,254,NUMBER,NULL},
    {GW_VAR_BSI_CONSUMPTION_HISTORY1_X10,"consumption_history1","Consumption history 1","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_CONSUMPTION_HISTORY2_X10,"consumption_history2","Consumption history 2","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_CONSUMPTION_HISTORY3_X10,"consumption_history3","Consumption history 3","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_CONSUMPTION_HISTORY4_X10,"consumption_history4","Consumption history 4","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_CONSUMPTION_HISTORY5_X10,"consumption_history5","Consumption history 5","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_CONSUMPTION_HISTORY6_X10,"consumption_history6","Consumption history 6","kWh/100km",NULL,10,0,500,NUMBER,NULL},
    {GW_VAR_BSI_PRECOND_PROGRAMS12_HI24,"preconditioning_program1","Preconditioning program 1",NULL,NULL,1,0,0xFFFFFF,PROGRAM,NULL},
    {GW_VAR_BSI_PRECOND_PROGRAMS12_LO24,"preconditioning_program2","Preconditioning program 2",NULL,NULL,1,0,0xFFFFFF,PROGRAM,NULL},
    {GW_VAR_BSI_PRECOND_PROGRAMS34_HI24,"preconditioning_program3","Preconditioning program 3",NULL,NULL,1,0,0xFFFFFF,PROGRAM,NULL},
    {GW_VAR_BSI_PRECOND_PROGRAMS34_LO24,"preconditioning_program4","Preconditioning program 4",NULL,NULL,1,0,0xFFFFFF,PROGRAM,NULL},
    // Separate, vehicle-validated OBD observations; retain source-specific ages.
    {GW_VAR_OBD_ENERGY_REMAINING_WH,"obd_energy_remaining_kwh","Battery remaining energy","kWh","energy",1000,0,65440,NUMBER,NULL},
    {GW_VAR_OBD_ENERGY_TOTAL_WH,"obd_energy_total_kwh","Battery total energy","kWh","energy",1000,32,65440,NUMBER,NULL},
    {GW_VAR_OBD_BATTERY_MIN_MC,"obd_battery_min_c","Battery minimum temperature","°C","temperature",1000,-40000,210000,NUMBER,NULL},
    {GW_VAR_OBD_BATTERY_AVERAGE_MC,"obd_battery_average_c","Battery average temperature","°C","temperature",1000,-40000,210000,NUMBER,NULL},
    {GW_VAR_OBD_DCDC_MC,"obd_dcdc_c","DC/DC temperature","°C","temperature",1000,-40000,214000,NUMBER,NULL},
    {GW_VAR_OBD_SOC_PCT_X10,"obd_soc_pct","OBD battery state of charge","%","battery",10,0,1000,NUMBER,NULL},
    {GW_VAR_OBD_VOLTAGE_MV,"obd_voltage_v","HV battery voltage","V","voltage",1000,200000,500000,NUMBER,NULL},
    {GW_VAR_OBD_CURRENT_MA,"obd_current_a","HV battery current","A","current",1000,-409600,409200,NUMBER,NULL},
    {GW_VAR_OBD_CELL_MIN_MV,"obd_cell_min_v","Minimum cell voltage","V","voltage",1000,1000,5000,NUMBER,NULL},
    {GW_VAR_OBD_CELL_MAX_MV,"obd_cell_max_v","Maximum cell voltage","V","voltage",1000,1000,5000,NUMBER,NULL},
    {GW_VAR_OBD_CELL_SPREAD_MV,"obd_cell_spread_mv","Cell voltage spread","mV","voltage",1,0,4000,NUMBER,NULL},
    {GW_VAR_OBD_INSULATION_KOHM,"obd_insulation_kohm","Battery insulation resistance","kΩ",NULL,1,0,60000,NUMBER,NULL},
    {GW_VAR_OBD_SOH_CAPACITY_PCT,"obd_soh_capacity_pct","Battery capacity SOH","%",NULL,1,0,100,NUMBER,NULL},
    {GW_VAR_OBD_SOH_RESISTANCE_PCT,"obd_soh_resistance_pct","Battery resistance SOH","%",NULL,1,0,100,NUMBER,NULL},
    {GW_VAR_OBD_HVAC_UPSTREAM_MC,"obd_hvac_upstream_c","Upstream air temperature","°C","temperature",1000,-40000,80000,NUMBER,NULL},
    {GW_VAR_OBD_HEATER_OUTLET_MC,"obd_heater_outlet_c","Heater outlet water temperature","°C","temperature",1000,-40000,80000,NUMBER,NULL},
    {GW_VAR_OBD_HEATER_SETPOINT_MC,"obd_heater_setpoint_c","Heater water setpoint","°C","temperature",1000,0,70000,NUMBER,NULL},
    {GW_VAR_OBD_EVAPORATOR_SETPOINT_MC,"obd_evaporator_setpoint_c","Evaporator setpoint","°C","temperature",1000,0,15000,NUMBER,NULL},
    {GW_VAR_OBD_EVAPORATOR_MC,"obd_evaporator_c","OBD evaporator temperature","°C","temperature",1000,-40000,85000,NUMBER,NULL},
    {GW_VAR_OBD_AIRFLOW_GPS_X10,"obd_airflow_gps","HVAC airflow","g/s",NULL,10,0,1700,NUMBER,NULL},
    {GW_VAR_OBD_COOLANT_MC,"obd_coolant_c","Battery coolant temperature","°C","temperature",1000,-40000,214000,NUMBER,NULL},
    {GW_VAR_OBD_SHORT_LOOP_MC,"obd_short_loop_c","Short-loop coolant temperature","°C","temperature",1000,-40000,200000,NUMBER,NULL},
    {GW_VAR_OBD_CHILLER_REQUEST,"obd_chiller_request","Chiller request",NULL,NULL,1,0,1,BOOLEAN,NULL},
    {GW_VAR_OBD_INVERTER_MC,"obd_inverter_c","Traction inverter temperature","°C","temperature",1000,-40000,214000,NUMBER,NULL},
    {GW_VAR_OBD_STATOR_MC,"obd_stator_c","Traction stator temperature","°C","temperature",1000,-40000,214000,NUMBER,NULL},
    {GW_VAR_OBD_COMPRESSOR_CURRENT_MA,"obd_compressor_current_a","Compressor current","A","current",1000,0,50000,NUMBER,NULL},
    {GW_VAR_OBD_CHARGE_REMAINING_MIN,"obd_charge_remaining_min","OBD remaining charging time","min","duration",1,0,4093,NUMBER,NULL},
    {0,"vehicle_refresh","Refresh vehicle",NULL,NULL,1,0,0,REFRESH_BUTTON,NULL},
};

// Retained discovery topics from older firmware must be deleted on reconnect.
static const struct { const char *component, *key; } retired[] = {
    {"binary_sensor", "demo"},
    {"sensor", "cabin_c"},
    {"sensor", "battery_min_c"},
    {"sensor", "battery_max_c"},
    {"sensor", "voltage_v"},
    {"sensor", "current_a"},
    {"sensor", "charge_power_kw"},
    {"sensor", "charge_remaining_min"},
};
size_t gw_ha_retired_count(void) { return sizeof(retired) / sizeof(retired[0]); }
const char *gw_ha_retired_key(size_t i) { return i < gw_ha_retired_count() ? retired[i].key : NULL; }
const char *gw_ha_retired_component(size_t i) { return i < gw_ha_retired_count() ? retired[i].component : NULL; }

size_t gw_ha_entity_count(void) { return (sizeof(fields) / sizeof(fields[0])); }
const char *gw_ha_entity_key(size_t i) { return i < (sizeof(fields) / sizeof(fields[0])) ? fields[i].key : NULL; }
const char *gw_ha_entity_component(size_t i)
{
    if (i >= (sizeof(fields) / sizeof(fields[0]))) return NULL;
    return fields[i].kind == REFRESH_BUTTON ? "button" : fields[i].kind == BOOLEAN ? "binary_sensor" : "sensor";
}


static varstore_snapshot_t sample_field(const field_t *f, bool *valid)
{
    varstore_snapshot_t s = varstore_inspect(f->var, 0);
    *valid = s.state != VARSTORE_INVALID && s.value >= f->lo && s.value <= f->hi;
    if (f->kind == LOCAL_TIME) *valid = *valid && varstore_check_valid(GW_VAR_CHARGE_MODE, 0);
    if (f->kind == PROGRAM) *valid = *valid && ((s.value & 2047) <= 1439 || (s.value & 2047) == 2047);
    return s;
}

static size_t telemetry_json(char *out, size_t capacity, bool diagnostics)
{
    gw_json_writer_t w;
    gw_json_init(&w, out, capacity);
    gw_json_raw(&w, "{");
    if (diagnostics) {
        gw_json_key(&w, "age_s"); gw_json_raw(&w, "{");
        for (size_t i = 0; i < gw_ha_entity_count(); ++i) {
            const field_t *f = &fields[i];
            if (f->kind == REFRESH_BUTTON) continue;
            bool valid;
            varstore_snapshot_t s = sample_field(f, &valid);
            gw_json_key(&w, f->key);
            if (valid) gw_json_scaled(&w, s.state == VARSTORE_FORCED ? 0 : s.age_ms, 1000);
            else gw_json_raw(&w, "null");
        }
        gw_json_raw(&w, "}");
    }
    for (size_t i = 0; i < gw_ha_entity_count(); ++i) {
        const field_t *f = &fields[i];
        if (f->kind == REFRESH_BUTTON || (diagnostics ? f->kind != AGE_SECONDS : f->kind == AGE_SECONDS)) continue;
        bool valid;
        varstore_snapshot_t s = sample_field(f, &valid);
        int32_t value = s.value;
        gw_json_key(&w, f->key);
        if (!valid) gw_json_raw(&w, "null");
        else if (f->kind == AGE_SECONDS) gw_json_scaled(&w, s.state == VARSTORE_FORCED ? 0 : s.age_ms, 1000);
        else if (f->kind == BOOLEAN) gw_json_raw(&w, value ? "true" : "false");
        else if (f->kind == ENUMERATION) gw_json_string(&w, f->options[value]);
        else if (f->kind == LOCAL_TIME) {
            unsigned minute = (unsigned)value;
            char time[6] = {(char)('0' + minute / 600), (char)('0' + minute / 60 % 10), ':',
                            (char)('0' + minute % 60 / 10), (char)('0' + minute % 10), 0};
            gw_json_string(&w, time);
        } else if (f->kind == PROGRAM) {
            char text[80];
            unsigned minute = value & 2047;
            if (minute == 2047) snprintf(text, sizeof(text), "Not configured");
            else {
                int length = snprintf(text, sizeof(text), "%02u:%02u %s", minute / 60, minute % 60, value & 0x800000 ? "on" : "off");
                static const char *const days[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
                for (unsigned d = 0; d < 7; ++d) if (value & (1U << (22 - d)))
                    length += snprintf(text + length, sizeof(text) - (size_t)length, " %s", days[d]);
            }
            gw_json_string(&w, text);
        } else gw_json_scaled(&w, value, f->divisor);
    }
    gw_json_raw(&w, "}");
    return gw_json_finish(&w);
}

size_t gw_ha_state_json(char *out, size_t capacity) { return telemetry_json(out, capacity, false); }
size_t gw_ha_diagnostics_json(char *out, size_t capacity) { return telemetry_json(out, capacity, true); }

bool gw_ha_diagnostics_due(uint64_t now_ms, uint64_t last_sent_ms, bool sent)
{
    // The commit marker advances for every structurally valid BSI 036 frame,
    // including unchanged/unknown power modes. Use real RX beneath Force;
    // a synthetic override or a cached standby value is not bus activity.
    varstore_snapshot_t bsi = varstore_inspect(GW_VAR_BSI_STATUS_RX_GENERATION, 0);
    bool active = bsi.raw_valid && bsi.raw_age_ms <= GW_HA_BSI_ACTIVE_MS;
    uint64_t period_ms = (active ? GW_HA_DIAGNOSTICS_ACTIVE_PERIOD_S
                                 : GW_HA_DIAGNOSTICS_PERIOD_S) * 1000U;
    // Recompute every publisher tick: new BSI RX must cut short an idle wait.
    return !sent || now_ms < last_sent_ms || now_ms - last_sent_ms >= period_ms;
}


// Preserve the legacy null placeholder (including age attributes) without
// growing it for new OBD entities, whose discovery templates guard absent keys.
static bool legacy_field(const field_t *f)
{
    return f->kind != REFRESH_BUTTON && f->var < GW_VAR_OBD_ENERGY_REMAINING_WH;
}
size_t gw_ha_unavailable_json(char *out, size_t capacity)
{
    gw_json_writer_t w;
    gw_json_init(&w,out,capacity);
    gw_json_raw(&w,"{");
    for (size_t i = 0; i < gw_ha_entity_count(); ++i) if (legacy_field(&fields[i])) {
        gw_json_key(&w,fields[i].key); gw_json_raw(&w,"null");
    }
    gw_json_key(&w,"age_s"); gw_json_raw(&w,"{");
    for (size_t i = 0; i < gw_ha_entity_count(); ++i) if (legacy_field(&fields[i])) {
        gw_json_key(&w,fields[i].key); gw_json_raw(&w,"null");
    }
    gw_json_raw(&w,"}}");
    return gw_json_finish(&w);
}

size_t gw_ha_discovery_json(char *out, size_t capacity, size_t i, const char *node,
                           const char *state_topic, const char *status_topic,
                           const char *version, const char *serial, unsigned expire_after_s)
{
    gw_json_writer_t w;
    gw_json_init(&w, out, capacity);
    if (i >= gw_ha_entity_count() || !node || !state_topic || !status_topic || !version || !serial) return 0;
    const field_t *f = &fields[i];
    bool diagnostics = f->kind == AGE_SECONDS, button = f->kind == REFRESH_BUTTON;
    char diagnostics_topic[192], unique[96], value_template[256], available_template[256];
    int n = snprintf(diagnostics_topic, sizeof(diagnostics_topic), "%s/diagnostics", state_topic);
    if (n < 0 || (size_t)n >= sizeof(diagnostics_topic)) return 0;
    const char *value_topic = diagnostics ? diagnostics_topic : state_topic;
    if (diagnostics && expire_after_s < GW_HA_DIAGNOSTICS_PERIOD_S * 3 + 15)
        expire_after_s = GW_HA_DIAGNOSTICS_PERIOD_S * 3 + 15;
    n = snprintf(unique, sizeof(unique), "%s_%s", node, f->key);
    if (n < 0 || (size_t)n >= sizeof(unique)) return 0;
    if (f->kind == BOOLEAN)
        n = snprintf(value_template, sizeof(value_template),
            "{%% set data = value_json | default(none) %%}{{ ('ON' if data['%s'] else 'OFF') if data is mapping and data.get('%s') is not none else 'None' }}", f->key, f->key);
    else
        n = snprintf(value_template, sizeof(value_template),
            "{%% set data = value_json | default(none) %%}{{ data.get('%s') if data is mapping else none }}", f->key);
    if (n < 0 || (size_t)n >= sizeof(value_template)) return 0;
    n = snprintf(available_template, sizeof(available_template),
        "{%% set data = value_json | default(none) %%}{{ 'online' if data is mapping and data.get('%s') is not none else 'offline' }}", f->key);
    if (n < 0 || (size_t)n >= sizeof(available_template)) return 0;
    gw_json_raw(&w, "{");
    gw_json_string_field(&w, "name", f->name);
    gw_json_string_field(&w, "unique_id", unique);
    gw_json_string_field(&w, "availability_mode", "all");
    if (button) {
        size_t length = strlen(state_topic);
        if (length < 6 || strcmp(state_topic + length - 6, "/state")) { w.failed = true; return gw_json_finish(&w); }
        char command_topic[192], command_template[400];
        n = snprintf(command_topic, sizeof(command_topic), "%.*s/command/request", (int)(length - 6), state_topic);
        int t = snprintf(command_template, sizeof(command_template),
            "{{ {'v':1, 'id':('%%024x%%04x%%04x' | format((as_timestamp(now()) * 1000000) | int, range(0, 65536) | random, range(0, 65536) | random)), 'boot':'%s', 'op':'vehicle.refresh', 'args':{}} | tojson }}",
            gw_udp_protocol_boot_id());
        if (n < 0 || (size_t)n >= sizeof(command_topic) || t < 0 || (size_t)t >= sizeof(command_template)) { w.failed = true; return gw_json_finish(&w); }
        gw_json_string_field(&w, "command_topic", command_topic);
        gw_json_string_field(&w, "command_template", command_template);
        gw_json_string_field(&w, "payload_press", "PRESS");
        gw_json_string_field(&w, "icon", "mdi:refresh");
        gw_json_integer_field(&w, "qos", 1);
        gw_json_bool_field(&w, "retain", false);
    } else {
        gw_json_string_field(&w, "state_topic", value_topic);
        gw_json_string_field(&w, "value_template", value_template);
        gw_json_bool_field(&w, "force_update", false);
        gw_json_integer_field(&w, "expire_after", expire_after_s);
    }
    if (f->var >= GW_VAR_OBD_ENERGY_REMAINING_WH && f->var <= GW_VAR_OBD_CURRENT_MA)
        gw_json_string_field(&w,"entity_category","diagnostic");
    if (diagnostics) {
        gw_json_string_field(&w, "entity_category", "diagnostic");
        gw_json_string_field(&w, "json_attributes_topic", value_topic);
        gw_json_string_field(&w, "json_attributes_template",
            "{% set data = value_json | default(none) %}{{ {'age_s': data.age_s, 'received_at': as_timestamp(now())} | tojson if data is mapping and data.get('age_s') is mapping else '{}' }}");
    }
    if (f->var == GW_VAR_BSI_AUX_BATTERY_VOLTAGE_MV) gw_json_integer_field(&w, "suggested_display_precision", 1);
    if (f->device_class && !strcmp(f->device_class,"temperature"))
        gw_json_integer_field(&w,"suggested_display_precision",1);
    if (f->var == GW_VAR_OBD_CELL_MIN_MV || f->var == GW_VAR_OBD_CELL_MAX_MV)
        gw_json_integer_field(&w,"suggested_display_precision",3);
    if (f->unit) gw_json_string_field(&w, "unit_of_measurement", f->unit);
    if (f->device_class) gw_json_string_field(&w, "device_class", f->device_class);
    if (f->kind == NUMBER) gw_json_string_field(&w, "state_class", f->var == GW_VAR_ODOMETER_KM ? "total_increasing" : "measurement");
    if (f->kind == BOOLEAN) {
        gw_json_string_field(&w, "payload_on", "ON"); gw_json_string_field(&w, "payload_off", "OFF");
    }
    gw_json_key(&w, "availability"); gw_json_raw(&w, "[{\"topic\":"); gw_json_string(&w, status_topic); gw_json_raw(&w, "}");
    if (!button) {
        gw_json_raw(&w, ",{\"topic\":"); gw_json_string(&w, value_topic);
        gw_json_string_field(&w, "value_template", available_template); gw_json_raw(&w, "}");
    }
    gw_json_raw(&w, "]");
    gw_json_key(&w, "device"); gw_json_raw(&w, "{");
    gw_json_key(&w, "identifiers"); gw_json_raw(&w, "["); gw_json_string(&w, node); gw_json_raw(&w, "]");
    gw_json_string_field(&w, "name", "eCMPilot gateway");
    gw_json_string_field(&w, "manufacturer", "Waveshare");
    gw_json_string_field(&w, "model", "ESP32-S3-RS485-CAN");
    gw_json_string_field(&w, "sw_version", version);
    gw_json_string_field(&w, "serial_number", serial);
    gw_json_raw(&w, "}");
    if (f->kind == ENUMERATION) {
        gw_json_key(&w, "options"); gw_json_raw(&w, "[");
        for (int option = f->lo; option <= f->hi; ++option) {
            if (option != f->lo) gw_json_raw(&w, ",");
            gw_json_string(&w, f->options[option]);
        }
        gw_json_raw(&w, "]");
    }
    gw_json_raw(&w, "}");
    return gw_json_finish(&w);
}
