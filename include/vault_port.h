#pragma once

// =============================================================================
//  vault_port.h — CSV / JSON import and export for the vault
//
//  Plain C on purpose (vault.h has no Arduino dependencies), so the parsers can
//  be exercised on the host with the sanitizers before they ever see a card.
//
//  CSV: a header row plus  name,username,password,note  per line.
//       RFC 4180 quoting is honoured ("" escape, commas and newlines inside
//       quotes), CRLF is accepted, blank lines and extra columns are ignored.
//  JSON: an array of objects. Recognised keys (case-insensitive):
//       name|title|account, username|user|login|email, password|pass,
//       note|notes|comment.
//
//  Both writers escape for their own format; both readers clamp each field to
//  the width of vault_entry_t instead of overflowing it.
// =============================================================================

#include <stddef.h>
#include <stdbool.h>

#include "vault.h"

#ifdef __cplusplus
extern "C" {
#endif

// Parse `text` into `out` (capacity `max`). Returns the number of entries read,
// or -1 when the input is not recognisable as that format at all.
int vport_parse_csv(const char* text, vault_entry_t* out, int max);
int vport_parse_json(const char* text, vault_entry_t* out, int max);

// Build an LVGL "recolor" string for a password: every run of digits is wrapped
// in #RRGGBB ...# so numbers cannot be mistaken for letters, and a literal '#'
// is doubled (LVGL's escape for its own command character).
// Returns the number of bytes written, or -1 when the buffer is too small.
int vport_recolor_digits(const char* in, const char* rgb, char* out, size_t out_size);

// Case-insensitive substring test used by the on-device entry search
// (ASCII folding only: non-ASCII bytes must match exactly). An empty needle matches.
bool vport_contains_ci(const char* hay, const char* needle);

// Does this look like JSON rather than CSV?
bool vport_looks_like_json(const char* text);

// Format `n` entries. Returns the number of bytes written (excluding the NUL),
// or -1 if the buffer is too small.
// One row/object without the surrounding header, delimiter or newline, so an
// export can be streamed to the socket in small pieces.
int vport_format_csv_row(const vault_entry_t* e, char* out, size_t out_size);
int vport_format_json_row(const vault_entry_t* e, char* out, size_t out_size);

int vport_format_csv(const vault_entry_t* in, int n, char* out, size_t out_size);
int vport_format_json(const vault_entry_t* in, int n, char* out, size_t out_size);

#ifdef __cplusplus
}
#endif
