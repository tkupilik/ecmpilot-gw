// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Bounded, caller-owned JSON output. No allocation or shared mutable state.
typedef struct { char *data; size_t capacity, used; bool failed; } gw_json_writer_t;
void gw_json_init(gw_json_writer_t *w, char *out, size_t capacity);
void gw_json_raw(gw_json_writer_t *w, const char *text);
void gw_json_string(gw_json_writer_t *w, const char *text);
void gw_json_key(gw_json_writer_t *w, const char *key);
void gw_json_scaled(gw_json_writer_t *w, int64_t value, unsigned divisor);
void gw_json_string_field(gw_json_writer_t *w, const char *key, const char *value);
void gw_json_integer_field(gw_json_writer_t *w, const char *key, int64_t value);
void gw_json_bool_field(gw_json_writer_t *w, const char *key, bool value);
// A failed output is cleared, so a caller cannot publish truncated JSON.
size_t gw_json_finish(gw_json_writer_t *w);
