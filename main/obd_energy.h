// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Extend every usable sample from the previous one; no age/power cutoff.
void gw_obd_energy_init(void);
bool gw_obd_energy_publish(const uint8_t *data, size_t dlc);
struct cJSON *gw_obd_energy_json(void);
#ifdef __cplusplus
}
#endif
