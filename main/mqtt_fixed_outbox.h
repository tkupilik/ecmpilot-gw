// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GW_MQTT_LARGE_SLOTS 2U
#define GW_MQTT_LARGE_BYTES 3072U
// Keep every admitted packet unfragmented in ESP-MQTT. The encoder reserves
// five fixed-header bytes before compacting the actual MQTT header.
#define GW_MQTT_OUTPUT_BYTES (GW_MQTT_LARGE_BYTES + 5U)
#define GW_MQTT_SMALL_SLOTS 8U
#define GW_MQTT_SMALL_BYTES 256U
#define GW_MQTT_OUTBOX_BYTES (GW_MQTT_LARGE_SLOTS * GW_MQTT_LARGE_BYTES + GW_MQTT_SMALL_SLOTS * GW_MQTT_SMALL_BYTES)
size_t gw_mqtt_outbox_reserved_bytes(void);
uint32_t gw_mqtt_outbox_full_count(void);
bool gw_mqtt_publication_fits(size_t topic_bytes, size_t payload_bytes, int qos);
