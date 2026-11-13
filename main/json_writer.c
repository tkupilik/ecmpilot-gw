// SPDX-License-Identifier: BSD-2-Clause
#include "json_writer.h"
#include <string.h>

void gw_json_init(gw_json_writer_t *w, char *out, size_t capacity)
{
    *w = (gw_json_writer_t){out, capacity, 0, !out || !capacity};
    if (out && capacity) out[0] = 0;
}

static void append(gw_json_writer_t *w, const char *data, size_t length)
{
    if (w->failed) return;
    if (length >= w->capacity - w->used) { w->failed = true; return; }
    memcpy(w->data + w->used, data, length);
    w->used += length;
    w->data[w->used] = 0;
}

void gw_json_raw(gw_json_writer_t *w, const char *text)
{
    if (!text) { w->failed = true; return; }
    append(w, text, strlen(text));
}

void gw_json_string(gw_json_writer_t *w, const char *text)
{
    if (!text) { w->failed = true; return; }
    append(w, "\"", 1);
    for (const unsigned char *p = (const unsigned char *)text; *p && !w->failed; ++p) {
        if (*p == '"' || *p == '\\') { append(w, "\\", 1); append(w, (const char *)p, 1); }
        else if (*p < 32) {
            static const char hex[] = "0123456789abcdef";
            char escaped[] = {'\\', 'u', '0', '0', hex[*p >> 4], hex[*p & 15]};
            append(w, escaped, sizeof(escaped));
        } else append(w, (const char *)p, 1);
    }
    append(w, "\"", 1);
}

void gw_json_key(gw_json_writer_t *w, const char *key)
{
    if (!w->failed && w->used && w->data[w->used - 1] != '{') append(w, ",", 1);
    gw_json_string(w, key);
    append(w, ":", 1);
}

void gw_json_scaled(gw_json_writer_t *w, int64_t value, unsigned divisor)
{
    if (divisor != 1 && divisor != 10 && divisor != 1000) { w->failed = true; return; }
    uint64_t magnitude = value < 0 ? (uint64_t)(-(value + 1)) + 1 : (uint64_t)value;
    if (value < 0) append(w, "-", 1);
    uint64_t whole = magnitude / divisor;
    char digits[20];
    size_t count = 0;
    do { digits[count++] = (char)('0' + whole % 10); whole /= 10; } while (whole);
    while (count) append(w, &digits[--count], 1);
    unsigned fraction = (unsigned)(magnitude % divisor);
    if (fraction) {
        append(w, ".", 1);
        for (unsigned place = divisor / 10; place; place /= 10) {
            char digit = (char)('0' + fraction / place);
            append(w, &digit, 1);
            fraction %= place;
        }
    }
}

void gw_json_string_field(gw_json_writer_t *w, const char *key, const char *value)
{ gw_json_key(w, key); gw_json_string(w, value); }
void gw_json_integer_field(gw_json_writer_t *w, const char *key, int64_t value)
{ gw_json_key(w, key); gw_json_scaled(w, value, 1); }
void gw_json_bool_field(gw_json_writer_t *w, const char *key, bool value)
{ gw_json_key(w, key); gw_json_raw(w, value ? "true" : "false"); }

size_t gw_json_finish(gw_json_writer_t *w)
{
    if (!w->failed) return w->used;
    if (w->data && w->capacity) w->data[0] = 0;
    return 0;
}
