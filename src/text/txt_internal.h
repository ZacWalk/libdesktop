// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the text layer's own internal helpers, shared by its sources and never included by a public header: the
// two-pass build of a bounded result, and the host's case-mapping exceptions.

#ifndef LIBDESKTOP_TEXT_INTERNAL_H
#define LIBDESKTOP_TEXT_INTERNAL_H

#include "libdesktop/text/strings.h"

/* Appends a result's text to out, which writes what fits and counts the rest. It runs once. A status other than DD_OK
   stops the build. */
typedef dd_status txt_build_fn(txt_str_out* out, const void* args);

/* Builds a result into out in one pass. *len is its length, or with DD_TOO_SMALL the length out needs; then, as when
   build fails, what it wrote is cleared to zeros, and a failure of build is the answer with *len untouched. */
dd_status txt_build(txt_build_fn* build, const void* args, dd_slice_u8 out, size_t* len);

/* Whether a Markdown line opens or closes a fenced block: "```" after any spaces or tabs. The parser and the
   highlighter both decide by it, in txt_markdown.c. */
bool txt_md_line_is_fence(dd_string text);

/* The table lookups of txt_case_table.c, for a code point of the Basic Multilingual Plane above ASCII. */
uint32_t txt_case_table_lower(uint32_t cp);
uint32_t txt_case_table_upper(uint32_t cp);

/* The spelling of numbers the JSON writer uses, in txt_json_dtoa.c. Each writes its spelling from the first byte of
   out, which must hold the most bytes such a number takes, and answers its length. */
size_t txt_json_format_double(double value, dd_slice_u8 out);
size_t txt_json_format_i64(int64_t value, dd_slice_u8 out);

/* Saves an arena's mark together with its prior failure flag so a local scratch scope never clears a caller's failed
   state when restored. */
typedef struct txt_arena_guard
{
	dd_arena_mark mark;
	bool failed;
} txt_arena_guard;

static inline txt_arena_guard txt_arena_save(dd_arena* arena)
{
	txt_arena_guard guard;
	guard.mark = dd_arena_save(arena);
	guard.failed = arena->failed;
	return guard;
}

static inline void txt_arena_restore(dd_arena* arena, const txt_arena_guard guard)
{
	dd_arena_restore(arena, guard.mark);
	arena->failed = guard.failed;
}

/* Shared arbitrary-precision rounding for IEEE-754 double parsing in txt_number.c and txt_date.c. */
enum
{
	TXT_NUMBER_KEPT_DIGITS = 800
};

typedef struct txt_number_digits
{
	uint8_t d[TXT_NUMBER_KEPT_DIGITS + 1];
	size_t n;
	int64_t dropped;
	bool sticky;
} txt_number_digits;

void txt_number_digits_add(txt_number_digits* g, uint8_t v, size_t keep);
uint64_t txt_number_decimal_bits(txt_number_digits* g, int64_t e10);
uint64_t txt_number_binary_bits(txt_number_digits* g, int64_t e2);

#endif
