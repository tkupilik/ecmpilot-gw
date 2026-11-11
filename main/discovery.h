// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t gw_discovery_start(void);
esp_err_t gw_discovery_update_hostname(void);
#ifdef __cplusplus
}
#endif
