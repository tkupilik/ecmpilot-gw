// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define GW_OBD_LEASE_MS 30000U
typedef struct {
    char client[33], session[33];
    uint32_t sequence;
    uint64_t expires;
    bool enabled;
} gw_obd_session_t;
// Caller serializes access. Repeated or delayed packets cannot resurrect a lease.
bool gw_obd_session_active(const gw_obd_session_t *s, uint64_t now);
const char *gw_obd_session_update(gw_obd_session_t *s, const char *client,
    const char *session, uint32_t sequence, bool enabled, uint64_t now);
#ifdef __cplusplus
}
#endif
