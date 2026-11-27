idf_component_register(SRCS "main.cpp" "console.cpp" "settings.c" "network.cpp" "web.c" "process_data.c" "udp.c" "udp_protocol.c" "log_buffer.c" "log_capture.c" "task_stats.c" "task_can.cpp" "can_rx_data.c" "can_decode.c" "can_hs1_decode.c" "can_info_decode.c" "can_wake.c" "vehicle_data.c" "vehicle_control.c" "ha_telemetry.c" "ha_bridge.c" "gvret.c" "gvret_protocol.c" "vars_http.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES runtime protothreads varstore console esp_wifi esp_netif esp_event
        nvs_flash esp_http_server app_update json mqtt esp_app_format esp_system lwip driver esp_pm esp_hw_support espressif__mdns bt
    EMBED_TXTFILES "web/index.html" "web/qrcodegen.js")
target_sources(${COMPONENT_LIB} PRIVATE "power.cpp" "power_policy.c" "low_power.c" "retained_log.c" "auto_refresh.c" "ha_settings.c" "discovery.c" "vehicle_clock.c" "charge_schedule.c")
target_sources(${COMPONENT_LIB} PRIVATE "elm327.c" "elm327.cpp" "elm_protocol.c" "obd_snapshot.c" "obd_session.c" "diagnostic_queue.c")
target_sources(${COMPONENT_LIB} PRIVATE "obd_energy.c")
target_sources(${COMPONENT_LIB} PRIVATE "json_writer.c" "mqtt_fixed_outbox.c")
# ESP-MQTT's documented custom-outbox hook uses this versioned private interface.
target_include_directories(${COMPONENT_LIB} PRIVATE "$ENV{IDF_PATH}/components/mqtt/esp-mqtt/lib/include")

target_sources(${COMPONENT_LIB} PRIVATE "ble_frame.c" "ble_gateway.cpp")
