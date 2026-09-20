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

/* Appends a result's text to out. It runs twice over the same arguments - measuring into empty storage, then writing
   into the caller's slice - and must append the same bytes both times. A status other than DD_OK stops the build. */
typedef dd_status txt_build_fn(txt_str_out* out, const void* args);

/* Builds a result into out: measures it, then writes it once it is known to fit. *len is its length, or with
   DD_TOO_SMALL the length out needs, with nothing written; a failure of build is the answer, with *len untouched. */
dd_status txt_build(txt_build_fn* build, const void* args, dd_slice_u8 out, size_t* len);

/* The code points the host's C runtime keeps unchanged where the Unicode simple case mapping changes them, ascending:
   applications compare text as the system they run on does. Each host's lists are in a file of their own,
   txt_case_kept_<backend>.c, which CMake chooses. */
typedef struct txt_case_kept
{
	const uint32_t* cps;
	size_t count;
} txt_case_kept;

extern const txt_case_kept txt_case_kept_lower;
extern const txt_case_kept txt_case_kept_upper;

/* The table lookups of txt_case_table.c, for a code point of the Basic Multilingual Plane above ASCII. */
uint32_t txt_case_table_lower(uint32_t cp);
uint32_t txt_case_table_upper(uint32_t cp);

/* The spelling of numbers the JSON writer uses, in txt_json_dtoa.c. Each writes its spelling from the first byte of
   out, which must hold the most bytes such a number takes, and answers its length. */
size_t txt_json_format_double(double value, dd_slice_u8 out);
size_t txt_json_format_i64(int64_t value, dd_slice_u8 out);

#endif
