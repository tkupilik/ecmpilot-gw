// SPDX-License-Identifier: BSD-2-Clause
#include "elm_protocol.h"
#include <string.h>

static const char *const command_names[] = {
    "", "ATI", "ATE0", "ATL0", "ATS1", "ATH1", "ATD0", "ATPC", "ATSP6",
    "ATCAF0", "ATCFC0", "ATCSM1", "ATCAF1", "ATCFC1", "ATSH6B4",
    "ATCRA694", "ATFCSH6B4", "ATFCSD300000", "ATFCSM1", "ATST64", "ATAT1",
    "ATCF", "ATCM", "ATCRA", "ATMA", "stop", "22D87D"
};

const char *gw_elm_command_name(int code)
{
    return code >= 0 && (unsigned)code < sizeof(command_names)/sizeof(command_names[0]) ? command_names[code] : "";
}

int gw_elm_command_code(const char *command)
{
    if (!command) return 0;
    if (!strcmp(command," ")) return 25;
    for (unsigned i=1; i<sizeof(command_names)/sizeof(command_names[0]); ++i)
        if (!strcmp(command,command_names[i])) return (int)i;
    if (!strncmp(command,"ATCRA",5)) return 23;
    if (!strncmp(command,"ATCF",4)) return 21;
    if (!strncmp(command,"ATCM",4)) return 22;
    return 0;
}

void gw_elm_response_reset(gw_elm_response_t *r)
{
    memset(r, 0, sizeof(*r));
}

void gw_elm_response_feed(gw_elm_response_t *r, const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size && !r->overflow && !r->invalid && !r->ready; ++i) {
        uint8_t byte = data[i];
        // Some ELM clones emit NULs while restarting their UART interpreter.
        // Allow bounded reset padding only for ATZ; never sanitize ECU replies.
        if (!byte && r->reset_banner && r->reset_nuls < 16) {
            ++r->reset_nuls;
            continue;
        }
        if (byte != '\r' && byte != '\n' && byte != '\t' && (byte < 32 || byte > 126)) {
            r->invalid = true;
            r->invalid_byte = byte;
            break;
        }
        if (r->used + 1 >= sizeof(r->text)) { r->overflow = true; break; }
        r->text[r->used++] = (char)byte;
        r->text[r->used] = 0;
        if (byte == '>') r->ready = true;
    }
}

// Compare complete trimmed lines, never substrings such as NOT_OK.
static bool line_is(const char *text, const char *expected)
{
    size_t length = strlen(expected);
    while (*text) {
        while (*text == '\r' || *text == '\n' || *text == '>' || *text == ' ' || *text == '\t') ++text;
        const char *end = text;
        while (*end && *end != '\r' && *end != '\n' && *end != '>') ++end;
        const char *trim = end;
        while (trim > text && (trim[-1] == ' ' || trim[-1] == '\t')) --trim;
        if ((size_t)(trim - text) == length && !memcmp(text, expected, length)) return true;
        text = end;
    }
    return false;
}

bool gw_elm_response_ok(const char *text) { return text && line_is(text, "OK"); }

bool gw_elm_response_identified(const char *text)
{
    return text && strstr(text, "ELM327 v") != NULL;
}

static int hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int gw_elm_adapter_error(const char *text)
{
    if (!text) return 0;
    if (strstr(text, "CAN ERROR")) return 1;
    if (line_is(text, "BUS BUSY")) return 2;
    if (strstr(text, "BUFFER FULL")) return 3;
    if (line_is(text, "STOPPED")) return 4;
    if (strstr(text, "UNABLE TO CONNECT")) return 5;
    if (line_is(text, "?")) return 6;
    if (strstr(text, "DATA ERROR")) return 7;
    if (strstr(text, "BUS ERROR")) return 8;
    return 0;
}

gw_elm_result_t gw_elm_temperature(const char *text, int32_t *temperature_mc, uint8_t *nrc)
{
    if (!text || !temperature_mc || !nrc) return GW_ELM_BAD_RESPONSE;
    *nrc = 0;
    if (line_is(text, "?") || strstr(text, "ERROR") || strstr(text, "BUFFER FULL") ||
        strstr(text, "UNABLE TO CONNECT") || line_is(text, "STOPPED") || line_is(text, "BUS BUSY"))
        return GW_ELM_ADAPTER_ERROR;
    bool pending = false;
    while (*text) {
        while (*text == '\r' || *text == '\n' || *text == '>' || *text == ' ' || *text == '\t') ++text;
        char compact[40];
        size_t used = 0;
        bool too_long = false;
        while (*text && *text != '\r' && *text != '\n' && *text != '>') {
            char c = *text++;
            if (c == ' ' || c == '\t') continue;
            if (used + 1 < sizeof(compact)) compact[used++] = c;
            else too_long = true;
        }
        compact[used] = 0;
        if (used < 3 || memcmp(compact, "694", 3)) continue;
        if (too_long || used < 5 || (used - 3) % 2 || used > 19) return GW_ELM_BAD_RESPONSE;
        uint8_t bytes[8];
        size_t count = (used - 3) / 2;
        for (size_t i = 0; i < count; ++i) {
            int hi = hex(compact[3 + 2 * i]), lo = hex(compact[4 + 2 * i]);
            if (hi < 0 || lo < 0) return GW_ELM_BAD_RESPONSE;
            bytes[i] = (uint8_t)(hi * 16 + lo);
        }
        unsigned length = bytes[0] & 15;
        if (bytes[0] >> 4 || !length || length > 7 || count < length + 1) return GW_ELM_BAD_RESPONSE;
        if (length == 3 && bytes[1] == 0x7f && bytes[2] == 0x22) {
            *nrc = bytes[3];
            if (*nrc == 0x78) { pending = true; continue; }
            return GW_ELM_NEGATIVE;
        }
        if (length >= 3 && bytes[1] == 0x62 && bytes[2] == 0xd8 && bytes[3] == 0x7d) {
            if (length != 4 || bytes[4] == 0xff || bytes[4] > 165) return GW_ELM_BAD_RESPONSE;
            *temperature_mc = ((int32_t)bytes[4] - 40) * 1000;
            *nrc = 0;
            return GW_ELM_OK;
        }
    }
    if (pending) return GW_ELM_TIMEOUT;
    return GW_ELM_NO_DATA;
}

static void monitor_line(gw_elm_monitor_t *m)
{
    m->line[m->used] = 0;
    int error = gw_elm_adapter_error(m->line);
    // STOPPED is the expected answer to our explicit monitor-stop character.
    if (error && error != 4) m->adapter_error = (uint8_t)error;
    char compact[64];
    size_t used = 0;
    for (size_t i = 0; i < m->used; ++i)
        if (m->line[i] != ' ' && m->line[i] != '\t') compact[used++] = m->line[i];
    compact[used] = 0;
    const unsigned id = m->grouped ? m->filter : (m->filter ? m->filter : (m->id ? m->id : 0x583));
    const unsigned mask = m->grouped ? m->mask : 0x7ff;
    const unsigned dlc = m->dlc ? m->dlc : 7;
    int a = used >= 3 ? hex(compact[0]) : -1;
    int b = used >= 3 ? hex(compact[1]) : -1;
    int c = used >= 3 ? hex(compact[2]) : -1;
    const unsigned received_id = a >= 0 && b >= 0 && c >= 0 ? (unsigned)(a*256+b*16+c) : 0xffff;
    if (received_id <= 0x7ff && (received_id & mask) == id) {
        unsigned length = dlc;
        if (m->grouped) {
            if (used < 3 || (used-3)%2 || used > 19) { m->invalid = true; return; }
            length = (unsigned)(used-3)/2;
        }
        if (length > 8 || used != 3 + 2*length) { m->invalid = true; return; }
        uint8_t bytes[8] = {0};
        for (size_t i = 0; i < length; ++i) {
            int hi = hex(compact[3 + 2 * i]), lo = hex(compact[4 + 2 * i]);
            if (hi < 0 || lo < 0) { m->invalid = true; return; }
            bytes[i] = (uint8_t)(hi * 16 + lo);
        }
        memcpy(m->data, bytes, sizeof(bytes));
        m->id = (uint16_t)received_id;
        m->dlc = (uint8_t)length;
        if (m->frames < UINT32_MAX) ++m->frames;
    }
    m->used = 0;
}

void gw_elm_monitor_reset(gw_elm_monitor_t *m, uint16_t id, uint8_t dlc)
{
    memset(m, 0, sizeof(*m));
    m->id = id;
    m->dlc = dlc;
    m->filter = id ? id : 0x583;
    m->mask = 0x7ff;
}

void gw_elm_monitor_group_reset(gw_elm_monitor_t *m, uint16_t filter, uint16_t mask)
{
    memset(m, 0, sizeof(*m));
    m->filter = filter & mask & 0x7ff;
    m->mask = mask & 0x7ff;
    m->grouped = true;
}

void gw_elm_monitor_feed(gw_elm_monitor_t *m, const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size && !m->ready && !m->overflow && !m->invalid; ++i) {
        uint8_t byte = data[i];
        if (byte == '\r' || byte == '\n' || byte == '>') {
            monitor_line(m);
            if (byte == '>') m->ready = true;
        } else if (byte != '\t' && (byte < 32 || byte > 126)) {
            m->invalid_byte = byte;
            m->invalid = true;
        } else if (m->used + 1 >= sizeof(m->line)) m->overflow = true;
        else m->line[m->used++] = (char)byte;
    }
}

bool gw_elm_hscan_temperature(const uint8_t data[7], int32_t *temperature_mc)
{
    // Both probe counts must exist: suppress zero-filled startup/unavailable data.
    if (!data || !temperature_mc || !data[5] || data[5] > 250 ||
        !data[6] || data[6] > 250 || data[2] > 250) return false;
    *temperature_mc = ((int32_t)data[2] - 40) * 1000;
    return true;
}
