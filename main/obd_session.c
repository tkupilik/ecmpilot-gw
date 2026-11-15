// SPDX-License-Identifier: BSD-2-Clause
#include "obd_session.h"
#include <string.h>

bool gw_obd_session_active(const gw_obd_session_t *s, uint64_t now)
{ return s->enabled && now < s->expires; }

const char *gw_obd_session_update(gw_obd_session_t *s, const char *client,
    const char *session, uint32_t sequence, bool enabled, uint64_t now)
{
    if (!client || !session || strlen(client) != 32 || strlen(session) != 32 || !sequence)
        return "invalid_argument";
    bool same = !strcmp(s->client, client) && !strcmp(s->session, session);
    if (same) {
        if (sequence < s->sequence) return "stale_session";
        if (sequence == s->sequence)
            return enabled == s->enabled ? NULL : "id_conflict";
    } else {
        if (gw_obd_session_active(s, now)) return "session_busy";
        // Only a renew/open can establish a new session; an old close cannot own it.
        if (!enabled) return "stale_session";
        memcpy(s->client, client, 33); memcpy(s->session, session, 33);
    }
    s->sequence = sequence;
    s->enabled = enabled;
    s->expires = enabled ? now + GW_OBD_LEASE_MS : now;
    return NULL;
}
