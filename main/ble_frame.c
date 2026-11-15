// SPDX-License-Identifier: BSD-2-Clause
#include "ble_frame.h"
#include <string.h>

static uint16_t u16(const uint8_t *p) { return p[0] | (uint16_t)p[1] << 8; }
void gw_ble_frame_reset(gw_ble_frame_t *f)
{
    f->active = f->complete = false;
    f->used = f->total = 0;
}
bool gw_ble_frame_expire(gw_ble_frame_t *f, uint64_t now)
{
    if (!f->active || f->complete || now < f->touched ||
        now - f->touched <= GW_BLE_FRAME_TIMEOUT_MS) return false;
    gw_ble_frame_reset(f);
    return true;
}
bool gw_ble_frame_feed(gw_ble_frame_t *f, const uint8_t *p, size_t n, uint64_t now)
{
    if (f->complete) return false;
    if (n <= GW_BLE_HEADER || n > GW_BLE_FRAGMENT_MAX || p[0] != 1 || (p[1] & ~3)) goto bad;
    uint16_t token = u16(p + 2), total = u16(p + 4), offset = u16(p + 6);
    size_t count = n - GW_BLE_HEADER;
    if (!total || total > GW_BLE_MESSAGE_MAX || offset > total || count > (size_t)(total - offset) ||
        (!!(p[1] & 1) != (offset == 0)) || (!!(p[1] & 2) != (offset + count == total))) goto bad;
    if (p[1] & 1) {
        gw_ble_frame_reset(f);
        f->active = true; f->token = token; f->total = total;
    }
    if (!f->active || (now - f->touched > GW_BLE_FRAME_TIMEOUT_MS && offset != 0) ||
        f->token != token || f->total != total || f->used != offset) goto bad;
    memcpy(f->bytes + offset, p + GW_BLE_HEADER, count);
    f->used += count; f->touched = now;
    f->complete = (p[1] & 2) != 0;
    if (f->complete) f->bytes[f->used] = 0;
    return true;
bad:
    gw_ble_frame_reset(f);
    return false;
}
size_t gw_ble_frame_encode(uint8_t *out, size_t capacity, const char *message,
                           uint16_t total, uint16_t token, uint16_t offset)
{
    if (capacity <= GW_BLE_HEADER || !total || total > GW_BLE_MESSAGE_MAX || offset >= total) return 0;
    if (capacity > GW_BLE_FRAGMENT_MAX) capacity = GW_BLE_FRAGMENT_MAX;
    size_t count = total - offset;
    if (count > capacity - GW_BLE_HEADER) count = capacity - GW_BLE_HEADER;
    out[0] = 1; out[1] = (offset == 0 ? 1 : 0) | (offset + count == total ? 2 : 0);
    out[2] = token; out[3] = token >> 8;
    out[4] = total; out[5] = total >> 8;
    out[6] = offset; out[7] = offset >> 8;
    memcpy(out + GW_BLE_HEADER, message + offset, count);
    return count + GW_BLE_HEADER;
}
