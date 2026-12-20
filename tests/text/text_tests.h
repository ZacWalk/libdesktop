// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the text suites, and what they share: a fixed pseudo-random generator for corpora, a tally of the
// disagreements a loop meets, the reader of the golden files under tests/data/golden/, which hold the answers an
// earlier implementation gave on corpora too large to write by hand, and the digests that stand for the largest of
// them.
//
// A golden file is UTF-8 text, one record a line: fields separated by one space, the first a tag naming what the record
// checks. Byte strings are lowercase hex with no separator, and "-" for none; units of UTF-16 four hex digits each;
// numbers decimal unless the record says hex. A line that is empty or begins with '#' is a comment.

#ifndef LIBDESKTOP_TESTS_TEXT_TESTS_H
#define LIBDESKTOP_TESTS_TEXT_TESTS_H

#include "dd_test.h"
#include "libdesktop/text.h"

extern const dd_test_suite txt_utf_suite;
extern const dd_test_suite txt_case_suite;
extern const dd_test_suite txt_wildcard_suite;
extern const dd_test_suite txt_fuzzy_suite;
extern const dd_test_suite txt_date_suite;
extern const dd_test_suite txt_base64_suite;
extern const dd_test_suite txt_json_suite;
extern const dd_test_suite txt_json_write_suite;
extern const dd_test_suite txt_number_suite;
extern const dd_test_suite txt_strings_suite;
extern const dd_test_suite txt_buffer_suite;
extern const dd_test_suite txt_syntax_suite;
extern const dd_test_suite txt_markdown_suite;
extern const dd_test_suite txt_table_suite;
extern const dd_test_suite txt_lines_suite;

/* ---- Corpora ------------------------------------------------------------------------------------------------ */

/* A fixed pseudo-random generator, so a corpus is the same on every run: a 64-bit LCG whose high bits are taken. */
typedef struct txt_rng
{
	uint64_t state;
} txt_rng;

uint32_t txt_rng_next(txt_rng* rng);

/* A value below n, n above 0. */
uint32_t txt_rng_below(txt_rng* rng, uint32_t n);

/* The first disagreement a loop meets, in words, and how many there are, so one check reports them all. */
typedef struct txt_diff
{
	uint64_t count;
	char first[600];
} txt_diff;

/* Notes a disagreement; what is kept only for the first. */
void txt_diff_note(txt_diff* d, const char* what);

/* Checks that d noted none, and prints the first when it did. */
bool txt_diff_none(dd_test* t, const txt_diff* d);

/* The hex of bytes, for a message: as much as text holds, NUL-terminated. */
typedef struct txt_hex_text
{
	char text[200];
} txt_hex_text;

txt_hex_text txt_hex_of(dd_view_u8 bytes);

/* ---- Golden files ------------------------------------------------------------------------------------------- */

typedef struct txt_golden
{
	dd_view_u8 bytes;
	size_t pos;
	uint64_t records;
} txt_golden;

/* Reads the golden file name in the data folder's golden/ folder; false, with the test failed, when it cannot be read.
   Its bytes live until the test ends. */
bool txt_golden_open(dd_test* t, const char* name, txt_golden* g);

/* The next record, without its line break; false at the end. */
bool txt_golden_next(txt_golden* g, dd_string* record);

/* Cuts the next field off the front of record. */
dd_string txt_golden_field(dd_string* record);

/* Whether field is tag. */
bool txt_golden_is(dd_string field, const char* tag);

/* The bytes a hex field holds, into out; "-" holds none. False when the field is not hex or out is too short. */
bool txt_golden_hex(dd_string field, dd_slice_u8 out, size_t* len);

/* The units a field of four hex digits a unit holds, into out; "-" holds none. */
bool txt_golden_units(dd_string field, dd_slice_u16 out, size_t* len);

/* A decimal number, which may carry a minus sign; a hex number. */
int64_t txt_golden_i64(dd_string field);
uint64_t txt_golden_u64(dd_string field);
uint64_t txt_golden_x64(dd_string field);

/* Checks that a golden loop met at least one record, since a file of comments alone checks nothing. */
bool txt_golden_read_some(dd_test* t, const txt_golden* g);

/* ---- Golden digests ----------------------------------------------------------------------------------------- */

/* A corpus whose golden file is too large to keep is held to its digest, golden/<name>.digest, instead. The suite makes
   the corpus with the generator the goldens were made with, and writes each answer as a record of that golden file; the
   records of each section are hashed TXT_DIGEST_CHUNK at a time with FNV-1a 64, each with its line feed. A digest line
   is "<section> <first record> <records> <hash, 16 hex digits>". A chunk that differs is named with its first record,
   and with --out the records are written there as <name>.txt, to compare with the golden file. */
enum
{
	TXT_DIGEST_CHUNK = 100
};

/* One record, built field by field: each field after the tag is written with a space before it. */
typedef struct txt_line
{
	char text[16384];
	size_t len;
	bool overflow;
} txt_line;

void txt_line_start(txt_line* l, const char* tag);

/* Bytes as lowercase hex, or "-" for none. */
void txt_line_hex(txt_line* l, dd_view_u8 bytes);

/* UTF-16 units, four lowercase hex digits each, or "-" for none. */
void txt_line_units(txt_line* l, dd_view_u16 units);

void txt_line_u64(txt_line* l, uint64_t v);
void txt_line_i64(txt_line* l, int64_t v);

/* A number in lowercase hex, without leading zeros. */
void txt_line_x64(txt_line* l, uint64_t v);

/* A field as it is. */
void txt_line_word(txt_line* l, const char* word);

typedef struct txt_digest txt_digest;

/* Makes the corpus, calling txt_digest_section and txt_digest_record in the golden file's order. */
typedef void txt_digest_fn(txt_digest* d);

/* The test the corpus is made for, for its allocator. */
dd_test* txt_digest_test(const txt_digest* d);

/* Starts the next section; its records are counted from 0. */
void txt_digest_section(txt_digest* d, const char* section);

void txt_digest_record(txt_digest* d, const txt_line* line);

/* A disagreement the digest cannot show, such as two answers that must agree. */
void txt_digest_note(txt_digest* d, const char* what);

/* Makes the corpus with generate and holds it to golden/<name>.digest. */
bool txt_digest_check(dd_test* t, const char* name, txt_digest_fn* generate);

/* The golden file of the host's case mappings, which differ by host: text_case_<backend>.txt, named by the file of
   text_case_host_<backend>.c that CMake builds. */
extern const char* const txt_test_case_golden;

#endif
