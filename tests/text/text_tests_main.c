// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the text suites share - the corpus generator, the disagreement tally and the golden-file reader - and
// the program that runs every suite. It links libdesktop::text alone, which proves the layer stands on base by itself.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

uint32_t txt_rng_next(txt_rng* rng)
{
	rng->state = rng->state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
	return (uint32_t)(rng->state >> 33);
}

uint32_t txt_rng_below(txt_rng* rng, const uint32_t n)
{
	return txt_rng_next(rng) % n;
}

void txt_diff_note(txt_diff* d, const char* what)
{
	if (d->count == 0)
	{
		(void)snprintf(d->first, sizeof d->first, "%s", what);
	}
	d->count += 1;
}

bool txt_diff_none(dd_test* t, const txt_diff* d)
{
	if (DD_EXPECT_EQ_U64(t, 0, d->count))
	{
		return true;
	}
	dd_test_note(t, d->first);
	return false;
}

txt_hex_text txt_hex_of(const dd_view_u8 bytes)
{
	static const char digits[] = "0123456789abcdef";
	txt_hex_text h;
	size_t at = 0;
	for (size_t i = 0; i < bytes.len && at + 3 < sizeof h.text; ++i)
	{
		h.text[at++] = digits[bytes.p[i] >> 4];
		h.text[at++] = digits[bytes.p[i] & 0x0F];
	}
	h.text[at] = '\0';
	return h;
}

bool txt_golden_open(dd_test* t, const char* name, txt_golden* g)
{
	char path[256];
	(void)snprintf(path, sizeof path, "golden/%s", name);
	g->bytes = dd_test_fixture(t, path);
	g->pos = 0;
	g->records = 0;
	return g->bytes.len != 0;
}

bool txt_golden_next(txt_golden* g, dd_string* record)
{
	while (g->pos < g->bytes.len)
	{
		const size_t start = g->pos;
		size_t end = start;
		while (end < g->bytes.len && g->bytes.p[end] != '\n')
		{
			++end;
		}
		g->pos = end < g->bytes.len ? end + 1 : end;
		size_t stop = end;
		if (stop > start && g->bytes.p[stop - 1] == '\r')
		{
			--stop;
		}
		if (stop == start || g->bytes.p[start] == '#')
		{
			continue;
		}
		*record = dd_string_make(g->bytes.p + start, stop - start);
		g->records += 1;
		return true;
	}
	return false;
}

dd_string txt_golden_field(dd_string* record)
{
	size_t i = 0;
	while (i < record->len && record->p[i] == ' ')
	{
		++i;
	}
	size_t end = i;
	while (end < record->len && record->p[end] != ' ')
	{
		++end;
	}
	const dd_string field = dd_string_make(record->p + i, end - i);
	*record = dd_string_make(record->p + end, record->len - end);
	return field;
}

bool txt_golden_is(const dd_string field, const char* tag)
{
	return dd_string_eq(field, dd_string_cstr(tag));
}

static int32_t txt_golden_digit(const uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

bool txt_golden_hex(const dd_string field, const dd_slice_u8 out, size_t* len)
{
	if (field.len == 1 && field.p[0] == '-')
	{
		*len = 0;
		return true;
	}
	if (field.len % 2 != 0 || field.len / 2 > out.len)
	{
		return false;
	}
	for (size_t i = 0; i < field.len / 2; ++i)
	{
		const int32_t hi = txt_golden_digit(field.p[2 * i]);
		const int32_t lo = txt_golden_digit(field.p[2 * i + 1]);
		if (hi < 0 || lo < 0)
		{
			return false;
		}
		out.p[i] = (uint8_t)(hi * 16 + lo);
	}
	*len = field.len / 2;
	return true;
}

bool txt_golden_units(const dd_string field, const dd_slice_u16 out, size_t* len)
{
	if (field.len == 1 && field.p[0] == '-')
	{
		*len = 0;
		return true;
	}
	if (field.len % 4 != 0 || field.len / 4 > out.len)
	{
		return false;
	}
	for (size_t i = 0; i < field.len / 4; ++i)
	{
		uint32_t unit = 0;
		for (size_t k = 0; k < 4; ++k)
		{
			const int32_t d = txt_golden_digit(field.p[4 * i + k]);
			if (d < 0)
			{
				return false;
			}
			unit = unit * 16 + (uint32_t)d;
		}
		out.p[i] = (uint16_t)unit;
	}
	*len = field.len / 4;
	return true;
}

uint64_t txt_golden_u64(const dd_string field)
{
	uint64_t v = 0;
	for (size_t i = 0; i < field.len && field.p[i] >= '0' && field.p[i] <= '9'; ++i)
	{
		v = v * 10 + (uint64_t)(field.p[i] - '0');
	}
	return v;
}

int64_t txt_golden_i64(const dd_string field)
{
	if (field.len != 0 && field.p[0] == '-')
	{
		const uint64_t magnitude = txt_golden_u64(dd_string_make(field.p + 1, field.len - 1));
		return magnitude == UINT64_C(0x8000000000000000) ? INT64_MIN : -(int64_t)magnitude;
	}
	return (int64_t)txt_golden_u64(field);
}

uint64_t txt_golden_x64(const dd_string field)
{
	uint64_t v = 0;
	for (size_t i = 0; i < field.len; ++i)
	{
		const int32_t d = txt_golden_digit(field.p[i]);
		if (d < 0)
		{
			break;
		}
		v = v * 16 + (uint64_t)d;
	}
	return v;
}

bool txt_golden_read_some(dd_test* t, const txt_golden* g)
{
	return DD_EXPECT(t, g->records > 0);
}

/* ---- Golden digests ----------------------------------------------------------------------------------------- */

static void txt_line_put(txt_line* l, const char* s, const size_t n)
{
	if (l->overflow || n > sizeof l->text - 1 - l->len)
	{
		l->overflow = true;
		return;
	}
	memcpy(l->text + l->len, s, n);
	l->len += n;
	l->text[l->len] = '\0';
}

void txt_line_start(txt_line* l, const char* tag)
{
	l->len = 0;
	l->overflow = false;
	l->text[0] = '\0';
	txt_line_put(l, tag, strlen(tag));
}

void txt_line_hex(txt_line* l, const dd_view_u8 bytes)
{
	static const char digits[] = "0123456789abcdef";
	if (bytes.len == 0)
	{
		txt_line_put(l, " -", 2);
		return;
	}
	txt_line_put(l, " ", 1);
	for (size_t i = 0; i < bytes.len; ++i)
	{
		const char pair[2] = {digits[bytes.p[i] >> 4], digits[bytes.p[i] & 0x0F]};
		txt_line_put(l, pair, 2);
	}
}

void txt_line_units(txt_line* l, const dd_view_u16 units)
{
	static const char digits[] = "0123456789abcdef";
	if (units.len == 0)
	{
		txt_line_put(l, " -", 2);
		return;
	}
	txt_line_put(l, " ", 1);
	for (size_t i = 0; i < units.len; ++i)
	{
		const uint16_t u = units.p[i];
		const char quad[4] = {digits[(u >> 12) & 0x0F], digits[(u >> 8) & 0x0F], digits[(u >> 4) & 0x0F],
		                      digits[u & 0x0F]};
		txt_line_put(l, quad, 4);
	}
}

void txt_line_u64(txt_line* l, const uint64_t v)
{
	char text[24];
	const int n = snprintf(text, sizeof text, " %" PRIu64, v);
	txt_line_put(l, text, n > 0 ? (size_t)n : 0);
}

void txt_line_i64(txt_line* l, const int64_t v)
{
	char text[24];
	const int n = snprintf(text, sizeof text, " %" PRId64, v);
	txt_line_put(l, text, n > 0 ? (size_t)n : 0);
}

void txt_line_x64(txt_line* l, const uint64_t v)
{
	char text[24];
	const int n = snprintf(text, sizeof text, " %" PRIx64, v);
	txt_line_put(l, text, n > 0 ? (size_t)n : 0);
}

void txt_line_word(txt_line* l, const char* word)
{
	txt_line_put(l, " ", 1);
	txt_line_put(l, word, strlen(word));
}

/* The records of one pass over a corpus: hashed and held to the digest on the first, written to a file on the
   second. */
struct txt_digest
{
	dd_test* t;
	txt_golden expected;
	FILE* out;
	bool comparing;
	const char* section;
	uint64_t index;
	uint64_t chunk_first;
	uint64_t chunk_count;
	uint64_t hash;
	char first[120];
	uint64_t records;
	uint64_t differing;
	txt_diff diff;
};

static const uint64_t txt_digest_basis = UINT64_C(0xcbf29ce484222325);
static const uint64_t txt_digest_prime = UINT64_C(0x100000001b3);

dd_test* txt_digest_test(const txt_digest* d)
{
	return d->t;
}

void txt_digest_note(txt_digest* d, const char* what)
{
	if (d->comparing)
	{
		txt_diff_note(&d->diff, what);
	}
}

static void txt_digest_differs(txt_digest* d, const char* what)
{
	// The first few are printed, so a run shows where the differences start and how they spread.
	if (d->differing < 8)
	{
		dd_test_note(d->t, what);
	}
	d->differing += 1;
}

/* Holds the chunk made so far to the digest's next line. */
static void txt_digest_flush(txt_digest* d)
{
	if (d->chunk_count == 0 || !d->comparing)
	{
		d->chunk_count = 0;
		return;
	}
	char what[400];
	dd_string want;
	if (!txt_golden_next(&d->expected, &want))
	{
		(void)snprintf(what, sizeof what, "%s records %" PRIu64 " to %" PRIu64 ", from '%s', are past the digest's end",
		               d->section, d->chunk_first, d->chunk_first + d->chunk_count - 1, d->first);
		txt_digest_differs(d, what);
	}
	else
	{
		dd_string rest = want;
		const dd_string section = txt_golden_field(&rest);
		const uint64_t first = txt_golden_u64(txt_golden_field(&rest));
		const uint64_t count = txt_golden_u64(txt_golden_field(&rest));
		const uint64_t hash = txt_golden_x64(txt_golden_field(&rest));
		if (!txt_golden_is(section, d->section) || first != d->chunk_first || count != d->chunk_count ||
		    hash != d->hash)
		{
			(void)snprintf(what, sizeof what,
			               "%s records %" PRIu64 " to %" PRIu64 ", from '%s', differ: %016" PRIx64
			               ", the digest's %.*s",
			               d->section, d->chunk_first, d->chunk_first + d->chunk_count - 1, d->first, d->hash,
			               (int)(want.len < 100 ? want.len : 100), (const char*)want.p);
			txt_digest_differs(d, what);
		}
	}
	d->chunk_count = 0;
}

void txt_digest_section(txt_digest* d, const char* section)
{
	txt_digest_flush(d);
	d->section = section;
	d->index = 0;
}

void txt_digest_record(txt_digest* d, const txt_line* line)
{
	if (line->overflow)
	{
		txt_digest_note(d, "a record too long for its line");
	}
	if (d->out != NULL)
	{
		(void)fwrite(line->text, 1, line->len, d->out);
		(void)fputc('\n', d->out);
	}
	if (d->chunk_count == 0)
	{
		d->chunk_first = d->index;
		d->hash = txt_digest_basis;
		(void)snprintf(d->first, sizeof d->first, "%.*s", (int)(line->len < 100 ? line->len : 100), line->text);
	}
	for (size_t i = 0; i < line->len; ++i)
	{
		d->hash ^= (uint8_t)line->text[i];
		d->hash *= txt_digest_prime;
	}
	d->hash ^= (uint8_t)'\n';
	d->hash *= txt_digest_prime;
	d->chunk_count += 1;
	d->index += 1;
	d->records += 1;
	if (d->chunk_count == TXT_DIGEST_CHUNK)
	{
		txt_digest_flush(d);
	}
}

/* With --out, makes the corpus again and writes its records there, for a person to compare with the golden file. */
static void txt_digest_write(dd_test* t, const char* name, txt_digest_fn* generate)
{
	char path[4096];
	char what[4200];
	if (t->out_dir == NULL)
	{
		dd_test_note(t, "run with --out to have the records written for comparison");
		return;
	}
	(void)snprintf(path, sizeof path, "%s/%s.txt", t->out_dir, name);
	txt_digest w;
	memset(&w, 0, sizeof w);
	w.t = t;
	w.section = "";
	w.out = dd_test_open(path, "wb");
	if (w.out == NULL)
	{
		(void)snprintf(what, sizeof what, "cannot write %s", path);
		dd_test_note(t, what);
		return;
	}
	generate(&w);
	(void)fclose(w.out);
	(void)snprintf(what, sizeof what, "the records are in %s", path);
	dd_test_note(t, what);
}

bool txt_digest_check(dd_test* t, const char* name, txt_digest_fn* generate)
{
	char file[128];
	(void)snprintf(file, sizeof file, "%s.digest", name);
	txt_digest d;
	memset(&d, 0, sizeof d);
	d.t = t;
	d.comparing = true;
	d.section = "";
	if (!txt_golden_open(t, file, &d.expected))
	{
		return false;
	}
	generate(&d);
	txt_digest_flush(&d);
	dd_string extra;
	if (txt_golden_next(&d.expected, &extra))
	{
		char what[300];
		(void)snprintf(what, sizeof what, "the corpus ends before the digest's %.*s",
		               (int)(extra.len < 200 ? extra.len : 200), (const char*)extra.p);
		txt_digest_differs(&d, what);
	}
	if (d.differing != 0)
	{
		txt_digest_write(t, name, generate);
	}
	(void)DD_EXPECT(t, d.records > 0);
	const bool same = DD_EXPECT_EQ_U64(t, 0, d.differing);
	return txt_diff_none(t, &d.diff) && same;
}

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {
		&txt_utf_suite,    &txt_case_suite,   &txt_wildcard_suite,   &txt_fuzzy_suite,  &txt_date_suite,
		&txt_base64_suite, &txt_json_suite,   &txt_json_write_suite, &txt_number_suite, &txt_strings_suite,
		&txt_buffer_suite, &txt_syntax_suite, &txt_markdown_suite,   &txt_table_suite,  &txt_lines_suite,
	};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
