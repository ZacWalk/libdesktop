// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the pure helpers for text: trimming, prefixes and suffixes, the byte predicates, splitting, joining and
// quoting, replacing, hex, tokens, the counts and durations applications show, the month names, the links in text, and
// the user name a path carries. Results are views of the text given, or are written into the caller's slice after the
// same build has measured them; and the text builder that does it.

#include "libdesktop/text/strings.h"

#include "txt_internal.h"

#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/text/wildcard.h"

#include <string.h>

static const size_t txt_str_npos = SIZE_MAX;

static const txt_words txt_str_english_words = {
	.month_january = DD_STR("January"),
	.month_february = DD_STR("February"),
	.month_march = DD_STR("March"),
	.month_april = DD_STR("April"),
	.month_may = DD_STR("May"),
	.month_june = DD_STR("June"),
	.month_july = DD_STR("July"),
	.month_august = DD_STR("August"),
	.month_september = DD_STR("September"),
	.month_october = DD_STR("October"),
	.month_november = DD_STR("November"),
	.month_december = DD_STR("December"),
	.month_short_jan = DD_STR("jan"),
	.month_short_feb = DD_STR("feb"),
	.month_short_mar = DD_STR("mar"),
	.month_short_apr = DD_STR("apr"),
	.month_short_may = DD_STR("may"),
	.month_short_jun = DD_STR("jun"),
	.month_short_jul = DD_STR("jul"),
	.month_short_aug = DD_STR("aug"),
	.month_short_sep = DD_STR("sep"),
	.month_short_oct = DD_STR("oct"),
	.month_short_nov = DD_STR("nov"),
	.month_short_dec = DD_STR("dec"),
	.text_true = DD_STR("true"),
	.text_false = DD_STR("false"),
};

const txt_words* txt_words_english(void)
{
	return &txt_str_english_words;
}

static int32_t txt_str_clamp_month(const int32_t month)
{
	return month < 1 ? 1 : (month > 12 ? 12 : month);
}

static dd_string txt_str_translated_month(const txt_words* w, const int32_t month)
{
	const dd_string names[13] = {
		{NULL, 0},        w->month_january,  w->month_february, w->month_march,  w->month_april,
		w->month_may,     w->month_june,     w->month_july,     w->month_august, w->month_september,
		w->month_october, w->month_november, w->month_december,
	};
	return names[txt_str_clamp_month(month)];
}

static dd_string txt_str_translated_short_month(const txt_words* w, const int32_t month)
{
	const dd_string names[13] = {
		{NULL, 0},          w->month_short_jan, w->month_short_feb, w->month_short_mar, w->month_short_apr,
		w->month_short_may, w->month_short_jun, w->month_short_jul, w->month_short_aug, w->month_short_sep,
		w->month_short_oct, w->month_short_nov, w->month_short_dec,
	};
	return names[txt_str_clamp_month(month)];
}

dd_string txt_month_name(const txt_words* words, const int32_t month, const bool translate)
{
	const txt_words* const w = translate && words != NULL ? words : txt_words_english();
	return txt_str_translated_month(w, month);
}

dd_string txt_month_short_name(const txt_words* words, const int32_t month, const bool translate)
{
	const txt_words* const w = translate && words != NULL ? words : txt_words_english();
	return txt_str_translated_short_month(w, month);
}

int32_t txt_month_of(const txt_words* words, const dd_string text)
{
	const txt_words* const w = words != NULL ? words : txt_words_english();
	const txt_words* const english = txt_words_english();
	for (int32_t i = 1; i <= 12; ++i)
	{
		if (txt_icmp(txt_str_translated_month(english, i), text) == 0)
		{
			return i;
		}
	}
	for (int32_t i = 1; i <= 12; ++i)
	{
		if (txt_icmp(txt_str_translated_short_month(english, i), text) == 0)
		{
			return i;
		}
	}
	for (int32_t i = 1; i <= 12; ++i)
	{
		if (txt_icmp(txt_str_translated_month(w, i), text) == 0)
		{
			return i;
		}
	}
	for (int32_t i = 1; i <= 12; ++i)
	{
		if (txt_icmp(txt_str_translated_short_month(w, i), text) == 0)
		{
			return i;
		}
	}
	return 0;
}

/* The byte predicates, and the folding of a byte for the comparisons that are made byte for byte. */

static bool txt_str_is_digit(const uint8_t c)
{
	return c >= '0' && c <= '9';
}

static bool txt_str_is_quote(const uint8_t c)
{
	return c == '"' || c == '\'';
}

static bool txt_str_has_byte(const dd_string s, const uint8_t c)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		if (s.p[i] == c)
		{
			return true;
		}
	}
	return false;
}

bool txt_str_is_separator(const uint8_t c)
{
	return c == ';' || c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool txt_str_is_artist_separator(const uint8_t c)
{
	return c == ';' || c == ',' || c == '\t' || c == '\r' || c == '\n' || c == '\\' || c == '/';
}

bool txt_str_is_genre_separator(const uint8_t c)
{
	return c == ';' || c == '\t' || c == '\r' || c == '\n';
}

bool txt_str_is_white_space(const uint8_t c)
{
	return c == ' ' || c == '\t';
}

bool txt_str_is_slash(const uint8_t c)
{
	return c == '\\' || c == '/';
}

bool txt_str_is_exclude(const dd_string text)
{
	size_t p = 0;
	while (p < text.len && txt_str_is_white_space(text.p[p]))
	{
		++p;
	}
	return p < text.len && text.p[p] == '-';
}

bool txt_str_is_ascii(const dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] >= 0x80)
		{
			return false;
		}
	}
	return true;
}

bool txt_str_is_empty(const dd_string text)
{
	return text.len == 0 || text.p[0] == 0;
}

dd_string txt_str_unquote(const dd_string text)
{
	if (text.len > 1 && text.p[0] == '"' && text.p[text.len - 1] == '"')
	{
		return ld_string_sub(text, 1, text.len - 2);
	}
	if (text.len > 1 && text.p[0] == '\'' && text.p[text.len - 1] == '\'')
	{
		return ld_string_sub(text, 1, text.len - 2);
	}
	return text;
}

/* A byte folds for ends as a signed char folds, so ASCII letters alone change: a byte of a multi-byte sequence stands
   for itself. */
static uint32_t txt_str_fold_byte(const uint8_t c)
{
	return c < 0x80 ? txt_to_lower(c) : c;
}

static bool txt_str_is_trim_space(const uint8_t c)
{
	return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\v' || c == 0;
}

dd_string txt_str_trim(const dd_string s)
{
	size_t start = 0;
	while (start < s.len && txt_str_is_trim_space(s.p[start]))
	{
		++start;
	}
	if (start == s.len)
	{
		return (dd_string){NULL, 0};
	}
	size_t end = s.len;
	while (end > start && txt_str_is_trim_space(s.p[end - 1]))
	{
		--end;
	}
	return ld_string_make(s.p + start, end - start);
}

bool txt_str_is_num(const dd_string text)
{
	size_t digits = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (txt_str_is_digit(c))
		{
			++digits;
		}
		else if (c != '.' && c != ',')
		{
			return false;
		}
	}
	return digits > 0;
}

bool txt_str_is_probably_num(const dd_string text)
{
	size_t digits = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (!txt_str_is_digit(c) && c != '.' && c != ',' && c != '-')
		{
			break;
		}
		++digits;
	}
	return digits > 0;
}

bool txt_str_ends(const dd_string text, const dd_string suffix)
{
	size_t text_len = text.len;
	size_t sub_len = suffix.len;
	while (text_len > 0 && sub_len > 0 &&
	       txt_str_fold_byte(text.p[text_len - 1]) == txt_str_fold_byte(suffix.p[sub_len - 1]))
	{
		--text_len;
		--sub_len;
	}
	return sub_len == 0;
}

bool txt_str_starts(const dd_string text, const dd_string prefix)
{
	if (dd_string_eq(text, prefix))
	{
		return true;
	}
	if (text.len < prefix.len)
	{
		return false;
	}

	size_t text_p = 0;
	size_t prefix_p = 0;
	while (text_p < text.len && prefix_p < prefix.len)
	{
		const uint32_t text_char = txt_normalize_for_compare(txt_utf8_pop(text, &text_p));
		const uint32_t prefix_char = txt_normalize_for_compare(txt_utf8_pop(prefix, &prefix_p));
		if (text_char != prefix_char)
		{
			return false;
		}
	}
	/* Folded alike, a character of the text can be longer than the prefix's, so the text can run out first: then the
	   prefix was not all matched. */
	return prefix_p == prefix.len;
}

/* The text being built: every byte counted, and written while it fits. */

txt_str_out txt_str_out_make(const dd_slice_u8 storage)
{
	txt_str_out out;
	out.storage = storage;
	out.len = 0;
	return out;
}

void txt_str_out_add(txt_str_out* out, const dd_string s)
{
	LD_CHECK(s.p != NULL || s.len == 0);
	size_t end = 0;
	if (!dd_add_size(out->len, s.len, &end))
	{
		out->len = SIZE_MAX;
		return;
	}
	if (out->len < out->storage.len && s.len != 0)
	{
		const size_t room = out->storage.len - out->len;
		memmove(out->storage.p + out->len, s.p, s.len < room ? s.len : room);
	}
	out->len = end;
}

void txt_str_out_byte(txt_str_out* out, const uint8_t b)
{
	const uint8_t bytes[1] = {b};
	txt_str_out_add(out, ld_string_make(bytes, 1));
}

bool txt_str_out_fits(const txt_str_out* out)
{
	return out->len <= out->storage.len;
}

dd_string txt_str_out_text(const txt_str_out* out)
{
	return ld_string_make(out->storage.p, out->len <= out->storage.len ? out->len : out->storage.len);
}

dd_status txt_build(txt_build_fn* build, const void* args, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(build != NULL && len != NULL);
	txt_str_out write = txt_str_out_make(out);
	const dd_status st = build(&write, args);
	if (st == DD_OK && write.len == SIZE_MAX)
	{
		return DD_TOO_LARGE;
	}
	if (st == DD_OK && write.len <= out.len)
	{
		*len = write.len;
		return DD_OK;
	}
	// What was written is no result: a part, or the start of one that failed.
	const size_t written = write.len < out.len ? write.len : out.len;
	if (written != 0)
	{
		memset(out.p, 0, written);
	}
	if (st != DD_OK)
	{
		return st;
	}
	*len = write.len;
	return DD_TOO_SMALL;
}

void txt_str_join(txt_str_out* out, const dd_string s, const dd_string sep, const bool quote)
{
	if (s.len == 0)
	{
		return;
	}

	const bool with_sep = out->len != 0;
	uint8_t wrap = 0;
	if (quote && txt_str_need_quotes(s))
	{
		const bool no_dquote = !txt_str_has_byte(s, '"');
		const bool no_squote = !txt_str_has_byte(s, '\'');
		if (no_dquote)
		{
			wrap = '"';
		}
		else if (no_squote)
		{
			wrap = '\'';
		}
	}

	if (with_sep)
	{
		txt_str_out_add(out, sep);
	}
	if (wrap != 0)
	{
		txt_str_out_byte(out, wrap);
	}
	txt_str_out_add(out, s);
	if (wrap != 0)
	{
		txt_str_out_byte(out, wrap);
	}
}

typedef struct txt_str_combine_args
{
	dd_view_string parts;
	dd_string sep;
	bool quote;
} txt_str_combine_args;

static dd_status txt_str_combine_build(txt_str_out* out, const void* args)
{
	const txt_str_combine_args* a = (const txt_str_combine_args*)args;
	for (size_t i = 0; i < a->parts.len; ++i)
	{
		txt_str_join(out, a->parts.p[i], a->sep, a->quote);
	}
	return DD_OK;
}

dd_status txt_str_combine(const dd_view_string parts, const dd_string sep, const bool quote, const dd_slice_u8 out,
                          size_t* len)
{
	const txt_str_combine_args args = {parts, sep, quote};
	return txt_build(txt_str_combine_build, &args, out, len);
}

typedef struct txt_str_combine2_args
{
	dd_string s1;
	dd_string s2;
	dd_string sep;
} txt_str_combine2_args;

static dd_status txt_str_combine2_build(txt_str_out* out, const void* args)
{
	const txt_str_combine2_args* a = (const txt_str_combine2_args*)args;
	txt_str_out_add(out, a->s1);
	if (a->s1.len != 0 && !txt_str_ends(a->s1, a->sep))
	{
		txt_str_out_add(out, a->sep);
	}
	txt_str_out_add(out, a->s2);
	return DD_OK;
}

dd_status txt_str_combine2(const dd_string s1, const dd_string s2, const dd_string sep, const dd_slice_u8 out,
                           size_t* len)
{
	const txt_str_combine2_args args = {s1, s2, sep};
	return txt_build(txt_str_combine2_build, &args, out, len);
}

bool txt_str_need_quotes(const dd_string s)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		const uint8_t c = s.p[i];
		if (c == ':' || c == ' ' || c == '\t' || c == '\'' || c == '"')
		{
			return true;
		}
	}
	return false;
}

static dd_status txt_str_quote_build(txt_str_out* out, const void* args)
{
	const dd_string s = *(const dd_string*)args;
	if (txt_str_need_quotes(s))
	{
		const bool no_dquote = !txt_str_has_byte(s, '"');
		const bool no_squote = !txt_str_has_byte(s, '\'');
		if (no_dquote || no_squote)
		{
			const uint8_t quote = no_dquote ? '"' : '\'';
			txt_str_out_byte(out, quote);
			txt_str_out_add(out, s);
			txt_str_out_byte(out, quote);
			return DD_OK;
		}
	}
	txt_str_out_add(out, s);
	return DD_OK;
}

dd_status txt_str_quote_if_white_space(const dd_string s, const dd_slice_u8 out, size_t* len)
{
	return txt_build(txt_str_quote_build, &s, out, len);
}

/* The first place needle occurs in s at or after from, or txt_str_npos. needle is not empty. */
static size_t txt_str_find(const dd_string s, const dd_string needle, const size_t from)
{
	for (size_t i = from; i + needle.len <= s.len; ++i)
	{
		if (memcmp(s.p + i, needle.p, needle.len) == 0)
		{
			return i;
		}
	}
	return txt_str_npos;
}

static size_t txt_str_find_byte(const dd_string s, const size_t from, const uint8_t c)
{
	for (size_t i = from; i < s.len; ++i)
	{
		if (s.p[i] == c)
		{
			return i;
		}
	}
	return txt_str_npos;
}

typedef struct txt_str_replace_args
{
	dd_string s;
	dd_string find;
	dd_string replacement;
} txt_str_replace_args;

static dd_status txt_str_replace_build(txt_str_out* out, const void* args)
{
	const txt_str_replace_args* a = (const txt_str_replace_args*)args;
	if (a->find.len == 0)
	{
		txt_str_out_add(out, a->s);
		return DD_OK;
	}
	size_t pos = 0;
	size_t hit = txt_str_find(a->s, a->find, pos);
	while (hit != txt_str_npos)
	{
		txt_str_out_add(out, ld_string_sub(a->s, pos, hit - pos));
		txt_str_out_add(out, a->replacement);
		pos = hit + a->find.len;
		hit = txt_str_find(a->s, a->find, pos);
	}
	txt_str_out_add(out, ld_string_sub(a->s, pos, a->s.len - pos));
	return DD_OK;
}

dd_status txt_str_replace(const dd_string s, const dd_string find, const dd_string replacement, const dd_slice_u8 out,
                          size_t* len)
{
	const txt_str_replace_args args = {s, find, replacement};
	return txt_build(txt_str_replace_build, &args, out, len);
}

static const uint8_t txt_str_hex_digits[16] = {'0', '1', '2', '3', '4', '5', '6', '7',
                                               '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};

typedef struct txt_str_hex_args
{
	dd_view_u8 data;
	bool significance_order;
	bool remove_leading_zeros;
} txt_str_hex_args;

static dd_status txt_str_hex_build(txt_str_out* out, const void* args)
{
	const txt_str_hex_args* a = (const txt_str_hex_args*)args;
	bool remove = a->remove_leading_zeros;
	for (size_t i = 0; i < a->data.len; ++i)
	{
		const uint8_t byte = a->data.p[a->significance_order ? a->data.len - (i + 1) : i];
		const uint8_t high = (uint8_t)(byte >> 4);
		const uint8_t low = (uint8_t)(byte & 0x0F);
		if (!remove || high != 0)
		{
			txt_str_out_byte(out, txt_str_hex_digits[high]);
		}
		if (high != 0)
		{
			remove = false;
		}
		if (!remove || low != 0)
		{
			txt_str_out_byte(out, txt_str_hex_digits[low]);
		}
		if (low != 0)
		{
			remove = false;
		}
	}
	if (out->len == 0 && a->remove_leading_zeros)
	{
		txt_str_out_byte(out, '0');
	}
	return DD_OK;
}

dd_status txt_str_to_hex(const dd_view_u8 data, const bool significance_order, const bool remove_leading_zeros,
                         const dd_slice_u8 out, size_t* len)
{
	const txt_str_hex_args args = {data, significance_order, remove_leading_zeros};
	return txt_build(txt_str_hex_build, &args, out, len);
}

dd_status txt_str_to_hex_u32(const uint32_t value, const bool remove_leading_zeros, const dd_slice_u8 out, size_t* len)
{
	uint8_t bytes[4];
	for (size_t i = 0; i < sizeof bytes; ++i)
	{
		bytes[i] = (uint8_t)(value >> (8 * i));
	}
	return txt_str_to_hex(ld_view_u8_make(bytes, sizeof bytes), true, remove_leading_zeros, out, len);
}

dd_status txt_str_to_hex_u64(const uint64_t value, const bool remove_leading_zeros, const dd_slice_u8 out, size_t* len)
{
	uint8_t bytes[8];
	for (size_t i = 0; i < sizeof bytes; ++i)
	{
		bytes[i] = (uint8_t)(value >> (8 * i));
	}
	return txt_str_to_hex(ld_view_u8_make(bytes, sizeof bytes), true, remove_leading_zeros, out, len);
}

uint32_t txt_str_hex_to_num(const dd_string text)
{
	uint32_t result = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		uint32_t n = 0;
		if (c >= '0' && c <= '9')
		{
			n = (uint32_t)(c - '0');
		}
		else if (c >= 'A' && c <= 'F')
		{
			n = (uint32_t)(c - 'A' + 10);
		}
		else if (c >= 'a' && c <= 'f')
		{
			n = (uint32_t)(c - 'a' + 10);
		}
		else
		{
			break;
		}
		result = (result << 4) | n;
	}
	return result;
}

typedef struct txt_str_tokens_args
{
	dd_string text;
	txt_str_substitute_fn substitute;
	void* ctx;
} txt_str_tokens_args;

static dd_status txt_str_tokens_build(txt_str_out* out, const void* args)
{
	const txt_str_tokens_args* a = (const txt_str_tokens_args*)args;
	const dd_string text = a->text;
	size_t offset = 0;
	for (;;)
	{
		const size_t start = txt_str_find_byte(text, offset, '{');
		if (start == txt_str_npos)
		{
			txt_str_out_add(out, ld_string_sub(text, offset, text.len - offset));
			return DD_OK;
		}

		txt_str_out_add(out, ld_string_sub(text, offset, start - offset));

		const size_t end = txt_str_find_byte(text, start + 1, '}');
		if (end == txt_str_npos)
		{
			txt_str_out_add(out, ld_string_sub(text, start, text.len - start));
			return DD_OK;
		}

		const dd_status st = a->substitute(a->ctx, ld_string_sub(text, start + 1, end - start - 1), out);
		if (st != DD_OK)
		{
			return st;
		}
		offset = end + 1;
	}
}

dd_status txt_str_replace_tokens(const dd_string text, const txt_str_substitute_fn substitute, void* ctx,
                                 const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(substitute != NULL);
	const txt_str_tokens_args args = {text, substitute, ctx};
	return txt_build(txt_str_tokens_build, &args, out, len);
}

/* Appends the decimal text of value, which a buffer of TXT_NUMBER_INTEGER_TEXT_MAX bytes always holds. */
static void txt_str_add_int64(txt_str_out* out, const int64_t value)
{
	uint8_t buf[TXT_NUMBER_INTEGER_TEXT_MAX];
	dd_string text = {NULL, 0};
	const dd_status st = txt_number_int64_text(value, ld_slice_u8_make(buf, sizeof buf), &text);
	LD_CHECK(st == DD_OK);
	txt_str_out_add(out, text);
}

static void txt_str_add_uint64(txt_str_out* out, const uint64_t value)
{
	uint8_t buf[TXT_NUMBER_INTEGER_TEXT_MAX];
	dd_string text = {NULL, 0};
	const dd_status st = txt_number_uint64_text(value, ld_slice_u8_make(buf, sizeof buf), &text);
	LD_CHECK(st == DD_OK);
	txt_str_out_add(out, text);
}

typedef struct txt_str_count_args
{
	uint64_t total;
	bool show_zero;
} txt_str_count_args;

static dd_status txt_str_count_build(txt_str_out* out, const void* args)
{
	const txt_str_count_args* a = (const txt_str_count_args*)args;
	if (!a->show_zero && a->total == 0)
	{
		return DD_OK;
	}
	if (a->total > 900000)
	{
		const uint64_t q = a->total / UINT64_C(1000000);
		const uint64_t r = a->total % UINT64_C(1000000);
		txt_str_add_uint64(out, q + (r >= UINT64_C(500000) ? UINT64_C(1) : UINT64_C(0)));
		txt_str_out_byte(out, 'm');
	}
	else if (a->total >= 900)
	{
		const uint64_t q = a->total / UINT64_C(1000);
		const uint64_t r = a->total % UINT64_C(1000);
		txt_str_add_uint64(out, q + (r >= UINT64_C(500) ? UINT64_C(1) : UINT64_C(0)));
		txt_str_out_byte(out, 'k');
	}
	else
	{
		txt_str_add_uint64(out, a->total);
	}
	return DD_OK;
}

dd_status txt_str_format_count(const uint64_t total, const bool show_zero, const dd_slice_u8 out, size_t* len)
{
	const txt_str_count_args args = {total, show_zero};
	return txt_build(txt_str_count_build, &args, out, len);
}

/* Appends v padded to two digits: a non-negative value under ten gets a leading zero, and any other value is its plain
   text, which a negative one of one digit already fills to two bytes. */
static void txt_str_add_padded(txt_str_out* out, const int32_t v)
{
	if (v >= 0 && v < 10)
	{
		txt_str_out_byte(out, '0');
	}
	txt_str_add_int64(out, v);
}

static dd_status txt_str_seconds_build(txt_str_out* out, const void* args)
{
	const int32_t seconds = *(const int32_t*)args;
	const int32_t secs = seconds % 60;
	const int32_t mins = seconds / 60 % 60;
	const int32_t hours = seconds / (60 * 60);
	if (hours != 0)
	{
		txt_str_add_int64(out, hours);
		txt_str_out_byte(out, ':');
		txt_str_add_padded(out, mins);
		txt_str_out_byte(out, ':');
		txt_str_add_padded(out, secs);
	}
	else if (mins != 0)
	{
		txt_str_add_int64(out, mins);
		txt_str_out_byte(out, ':');
		txt_str_add_padded(out, secs);
	}
	else
	{
		txt_str_add_int64(out, seconds);
	}
	return DD_OK;
}

dd_status txt_str_format_seconds(const int32_t seconds, const dd_slice_u8 out, size_t* len)
{
	return txt_build(txt_str_seconds_build, &seconds, out, len);
}

/* The split. Its state is what the scan carries from one part to the next, so the parts come out one at a time, in
   source order. */
typedef struct txt_str_split_state
{
	dd_string text;
	bool detect_quotes;
	txt_str_separator_fn pred;
	size_t i;
	size_t split_start;
	size_t split_end;
	bool token_is_blank;
	size_t quote_close[2];
	size_t quote_no_close_from[2];
	size_t quote_stop[2];
	bool finished;
} txt_str_split_state;

static txt_str_split_state txt_str_split_begin(const dd_string text, const bool detect_quotes,
                                               const txt_str_separator_fn pred)
{
	txt_str_split_state s;
	s.text = text;
	s.detect_quotes = detect_quotes;
	s.pred = pred != NULL ? pred : txt_str_is_separator;
	s.i = 0;
	s.split_start = txt_str_npos;
	s.split_end = txt_str_npos;
	s.token_is_blank = false;
	for (size_t k = 0; k < 2; ++k)
	{
		s.quote_close[k] = txt_str_npos;
		s.quote_no_close_from[k] = txt_str_npos;
		s.quote_stop[k] = txt_str_npos;
	}
	s.finished = false;
	return s;
}

/* Whether the quote closed at close ends a token: nothing, or a separator, follows it, after any spaces and tabs. */
static bool txt_str_split_closes_at_boundary(const txt_str_split_state* s, const size_t close)
{
	size_t boundary = close + 1;
	if (boundary == s->text.len || s->pred(s->text.p[boundary]))
	{
		return true;
	}
	while (boundary < s->text.len && !s->pred(s->text.p[boundary]) && txt_str_is_white_space(s->text.p[boundary]))
	{
		++boundary;
	}
	return boundary == s->text.len || s->pred(s->text.p[boundary]);
}

/* The closing quote for the quote that opens at open, or txt_str_npos. The answers are cached per quote kind, as
   the scan caches them: a scan that stopped at a quote that cannot close answers the later opening quotes before that
   stop too. */
static size_t txt_str_split_find_close(txt_str_split_state* s, const size_t open, const uint8_t quote)
{
	const size_t index = quote == '"' ? 0 : 1;
	const size_t cached_close = s->quote_close[index];
	if (cached_close != txt_str_npos && open < cached_close)
	{
		return cached_close;
	}
	if (s->quote_stop[index] != txt_str_npos && open < s->quote_stop[index])
	{
		return txt_str_npos;
	}
	if (s->quote_no_close_from[index] != txt_str_npos && open > s->quote_no_close_from[index])
	{
		return txt_str_npos;
	}

	for (size_t close = open + 1; close < s->text.len; ++close)
	{
		if (s->text.p[close] != quote)
		{
			continue;
		}
		const bool closes_token = txt_str_split_closes_at_boundary(s, close);
		if (close > open + 1 && s->text.p[close - 1] == '\\' && !closes_token)
		{
			continue;
		}
		if (closes_token)
		{
			s->quote_close[index] = close;
			return close;
		}
		s->quote_stop[index] = close;
		return txt_str_npos;
	}

	s->quote_no_close_from[index] = open;
	return txt_str_npos;
}

/* The next part the scan emits, if any. */
static bool txt_str_split_next(txt_str_split_state* s, dd_string* part)
{
	while (s->i < s->text.len)
	{
		const uint8_t c = s->text.p[s->i];
		if (s->pred(c))
		{
			const bool emit = s->split_start != txt_str_npos && s->split_end > s->split_start;
			if (emit)
			{
				*part = ld_string_make(s->text.p + s->split_start, s->split_end - s->split_start);
			}
			s->split_start = txt_str_npos;
			s->split_end = txt_str_npos;
			s->token_is_blank = false;
			++s->i;
			if (emit)
			{
				return true;
			}
			continue;
		}

		const bool quote_at_token_boundary = s->split_start == txt_str_npos ||
		                                     (s->split_end == s->i && s->token_is_blank);
		if (s->detect_quotes && txt_str_is_quote(c) && quote_at_token_boundary)
		{
			const size_t close = txt_str_split_find_close(s, s->i, c);
			if (close < s->text.len)
			{
				size_t boundary = close + 1;
				const bool closes_at_boundary = boundary == s->text.len || s->pred(s->text.p[boundary]);
				while (!closes_at_boundary && boundary < s->text.len && !s->pred(s->text.p[boundary]) &&
				       txt_str_is_white_space(s->text.p[boundary]))
				{
					++boundary;
				}

				s->split_start = s->i + 1;
				s->split_end = close;
				s->i = boundary;
				continue;
			}

			if (s->split_start == txt_str_npos)
			{
				s->split_start = s->i;
			}
			s->split_end = s->i + 1;
			s->token_is_blank = false;
		}
		else if (s->split_start == txt_str_npos)
		{
			s->split_start = s->i;
			s->split_end = s->i + 1;
			s->token_is_blank = txt_str_is_white_space(c);
		}
		else
		{
			s->split_end = s->i + 1;
			if (!txt_str_is_white_space(c))
			{
				s->token_is_blank = false;
			}
		}
		++s->i;
	}

	if (s->finished)
	{
		return false;
	}
	s->finished = true;
	if (s->split_start != txt_str_npos && s->split_end > s->split_start)
	{
		*part = ld_string_make(s->text.p + s->split_start, s->split_end - s->split_start);
		return true;
	}
	return false;
}

size_t txt_str_split_count(const dd_string text, const bool detect_quotes, const txt_str_separator_fn pred)
{
	txt_str_split_state s = txt_str_split_begin(text, detect_quotes, pred);
	dd_string part;
	size_t count = 0;
	while (txt_str_split_next(&s, &part))
	{
		++count;
	}
	return count;
}

dd_status txt_str_split(const dd_string text, const bool detect_quotes, const txt_str_separator_fn pred,
                        const dd_slice_string parts, size_t* count)
{
	LD_CHECK(count != NULL);
	const size_t need = txt_str_split_count(text, detect_quotes, pred);
	if (need > parts.len)
	{
		*count = need;
		return DD_TOO_SMALL;
	}

	txt_str_split_state s = txt_str_split_begin(text, detect_quotes, pred);
	dd_string part;
	size_t n = 0;
	while (txt_str_split_next(&s, &part))
	{
		parts.p[n++] = part;
	}
	LD_CHECK(n == need);
	*count = need;
	return DD_OK;
}

/* The URLs in text. */

static bool txt_str_url_is_class(const uint8_t c)
{
	return !(c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r' || c == '"' || c == '\'');
}

static bool txt_str_url_ends_link(const uint8_t c)
{
	return c <= ' ' || c == '"' || c == '\'' || c == '<' || c == '>' || c == '`';
}

static bool txt_str_url_is_word(const uint8_t c)
{
	return txt_str_is_digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static bool txt_str_url_is_sentence_end(const uint8_t c)
{
	return c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?';
}

/* The index of c in set, which holds three brackets, or 3 when c is not one of them. */
static size_t txt_str_bracket_index(const uint8_t c, const char* set)
{
	for (size_t k = 0; k < 3; ++k)
	{
		if ((uint8_t)set[k] == c)
		{
			return k;
		}
	}
	return 3;
}

static bool txt_str_prefix_at(const dd_string text, const size_t at, const char* prefix, const size_t len)
{
	return text.len - at >= len && memcmp(text.p + at, prefix, len) == 0;
}

dd_string txt_str_url_extract(const dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		size_t prefix = 0;
		if (txt_str_prefix_at(text, i, "https://", 8))
		{
			prefix = 8;
		}
		else if (txt_str_prefix_at(text, i, "http://", 7))
		{
			prefix = 7;
		}
		else
		{
			continue;
		}

		const size_t first = i + prefix;
		if (first >= text.len || !txt_str_url_is_class(text.p[first]))
		{
			continue;
		}

		size_t end = first;
		while (end < text.len && txt_str_url_is_class(text.p[end]))
		{
			++end;
		}
		return ld_string_sub(text, i, end - i);
	}
	return (dd_string){NULL, 0};
}

static const dd_string txt_str_url_schemes[3] = {DD_STR("https://"), DD_STR("http://"), DD_STR("mailto:")};

/* The next link of text at or after *at: true with its range in *out and *at moved past it, or false when none is
   left. */
static bool txt_str_url_next(const dd_string text, size_t* at, txt_str_range* out)
{
	size_t i = *at;
	while (i < text.len)
	{
		size_t scheme = 0;
		const uint8_t first = text.p[i];
		if ((first == 'h' || first == 'H' || first == 'm' || first == 'M') &&
		    (i == 0 || !txt_str_url_is_word(text.p[i - 1])))
		{
			for (size_t k = 0; k < 3 && scheme == 0; ++k)
			{
				const dd_string s = txt_str_url_schemes[k];
				if (text.len - i >= s.len && txt_icmp(ld_string_sub(text, i, s.len), s) == 0)
				{
					scheme = s.len;
				}
			}
		}
		if (scheme == 0)
		{
			++i;
			continue;
		}

		size_t end = i + scheme;
		while (end < text.len && !txt_str_url_ends_link(text.p[end]))
		{
			++end;
		}

		/* A bracket the link did not open, and a sentence's punctuation, are not the link's: they are taken off the
		   end. */
		int64_t opened[3] = {0, 0, 0};
		int64_t closed[3] = {0, 0, 0};
		for (size_t k = i; k < end; ++k)
		{
			const size_t o = txt_str_bracket_index(text.p[k], "([{");
			if (o < 3)
			{
				++opened[o];
				continue;
			}
			const size_t c = txt_str_bracket_index(text.p[k], ")]}");
			if (c < 3)
			{
				++closed[c];
			}
		}
		while (end > i + scheme)
		{
			const uint8_t last = text.p[end - 1];
			const size_t k = txt_str_bracket_index(last, ")]}");
			if (!txt_str_url_is_sentence_end(last) && !(k < 3 && closed[k] > opened[k]))
			{
				break;
			}
			if (k < 3)
			{
				--closed[k];
			}
			--end;
		}

		const size_t start = i;
		i = end;
		if (end > start + scheme)
		{
			out->start = start;
			out->end = end;
			*at = i;
			return true;
		}
	}
	*at = i;
	return false;
}

/* The number of links in text. */
static size_t txt_str_url_count(const dd_string text)
{
	size_t at = 0;
	size_t count = 0;
	txt_str_range range;
	while (txt_str_url_next(text, &at, &range))
	{
		++count;
	}
	return count;
}

dd_status txt_str_url_ranges(const dd_string text, const txt_str_range_slice ranges, size_t* count)
{
	LD_CHECK(count != NULL);
	const size_t need = txt_str_url_count(text);
	if (need > ranges.len)
	{
		*count = need;
		return DD_TOO_SMALL;
	}
	size_t at = 0;
	size_t n = 0;
	txt_str_range range;
	while (txt_str_url_next(text, &at, &range))
	{
		ranges.p[n++] = range;
	}
	LD_CHECK(n == need);
	*count = n;
	return DD_OK;
}

// Byte order, then place in the text: a total order on the links of one text, so the sort need not be stable.
static int txt_str_link_by_text(const dd_string a, const dd_string b)
{
	const size_t common = a.len < b.len ? a.len : b.len;
	const int c = common == 0 ? 0 : memcmp(a.p, b.p, common);
	if (c != 0)
	{
		return c;
	}
	if (a.len != b.len)
	{
		return a.len < b.len ? -1 : 1;
	}
	return a.p == b.p ? 0 : (a.p < b.p ? -1 : 1);
}

// Place in the text, dropped (empty) links last.
static int txt_str_link_by_place(const dd_string a, const dd_string b)
{
	if (a.p == NULL || b.p == NULL)
	{
		return (a.p == NULL) - (b.p == NULL);
	}
	return a.p == b.p ? 0 : (a.p < b.p ? -1 : 1);
}

typedef int txt_str_link_order(dd_string a, dd_string b);

static void txt_str_link_sift(dd_string* links, size_t root, const size_t n, txt_str_link_order* order)
{
	for (;;)
	{
		size_t child = 2 * root + 1;
		if (child >= n)
		{
			return;
		}
		if (child + 1 < n && order(links[child], links[child + 1]) < 0)
		{
			++child;
		}
		if (order(links[root], links[child]) >= 0)
		{
			return;
		}
		const dd_string swap = links[root];
		links[root] = links[child];
		links[child] = swap;
		root = child;
	}
}

// Heapsort: in place, O(n log n), and no memory beyond links.
static void txt_str_link_sort(dd_string* links, const size_t n, txt_str_link_order* order)
{
	for (size_t i = n / 2; i-- > 0;)
	{
		txt_str_link_sift(links, i, n, order);
	}
	for (size_t end = n; end > 1;)
	{
		--end;
		const dd_string swap = links[0];
		links[0] = links[end];
		links[end] = swap;
		txt_str_link_sift(links, 0, end, order);
	}
}

dd_status txt_str_url_extract_all(const dd_string text, const dd_slice_string links, size_t* count)
{
	LD_CHECK(count != NULL && (text.p != NULL || text.len == 0));
	const size_t need = txt_str_url_count(text);
	if (need > links.len)
	{
		*count = need;
		return DD_TOO_SMALL;
	}
	size_t at = 0;
	size_t n = 0;
	txt_str_range range;
	while (txt_str_url_next(text, &at, &range))
	{
		links.p[n++] = ld_string_sub(text, range.start, range.end - range.start);
	}
	LD_CHECK(n == need);

	// Sorted by text then place, the first of each run of equal links is the one read first; the rest are dropped, and
	// sorting by place again restores reading order with the dropped links, now empty, after the kept ones.
	txt_str_link_sort(links.p, n, txt_str_link_by_text);
	for (size_t i = 1, first = 0; i < n; ++i)
	{
		if (dd_string_eq(links.p[i], links.p[first]))
		{
			links.p[i] = (dd_string){NULL, 0};
		}
		else
		{
			first = i;
		}
	}
	txt_str_link_sort(links.p, n, txt_str_link_by_place);
	size_t kept = 0;
	while (kept < n && links.p[kept].p != NULL)
	{
		++kept;
	}
	*count = kept;
	return DD_OK;
}

static bool txt_str_url_unreserved(const uint8_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '~' || c == '-' ||
	       c == '_' || c == '.';
}

static dd_status txt_str_url_encode_build(txt_str_out* out, const void* args)
{
	static const uint8_t hex[] = "0123456789ABCDEF";
	const dd_string url = *(const dd_string*)args;
	for (size_t i = 0; i < url.len; ++i)
	{
		const uint8_t c = url.p[i];
		if (txt_str_url_unreserved(c))
		{
			txt_str_out_byte(out, c);
			continue;
		}
		txt_str_out_byte(out, '%');
		txt_str_out_byte(out, hex[(c & 0xF0) >> 4]);
		txt_str_out_byte(out, hex[c & 0x0F]);
	}
	return DD_OK;
}

dd_status txt_str_url_encode(const dd_string url, const dd_slice_u8 out, size_t* len)
{
	return txt_build(txt_str_url_encode_build, &url, out, len);
}

/* Single-pass scrub: each name after \users\, /users/, or /home/, up to the next slash, becomes %user%. A search
   resumes after the replacement, advancing past the actual matched UTF-8 byte length. Each pattern's next hit is kept
   and searched for again only once the scan has passed it, so a pattern found rarely or never is not searched for
   at every hit of another. The scan only stops on code point boundaries, so a hit found from an earlier place is the
   first from the later one too. */
static size_t txt_str_scrub_find(const dd_string in, const size_t at, const dd_string pattern)
{
	size_t found = 0;
	return txt_ifind(ld_string_sub(in, at, in.len - at), pattern, &found) ? at + found : txt_str_npos;
}

static dd_status txt_str_scrub_build(txt_str_out* out, const void* args)
{
	static const uint8_t token_bytes[] = "%user%";
	static const dd_string patterns[3] = {
		DD_STR("\\users\\"),
		DD_STR("/users/"),
		DD_STR("/home/"),
	};
	const dd_string token = {token_bytes, sizeof token_bytes - 1};
	const dd_string in = *(const dd_string*)args;

	size_t next[3];
	for (size_t k = 0; k < 3; ++k)
	{
		next[k] = txt_str_scrub_find(in, 0, patterns[k]);
	}

	size_t copied = 0;
	size_t at = 0;
	while (at < in.len)
	{
		size_t match_start = txt_str_npos;
		size_t best_pattern = 0;
		for (size_t k = 0; k < 3; ++k)
		{
			if (next[k] != txt_str_npos && next[k] < at)
			{
				next[k] = txt_str_scrub_find(in, at, patterns[k]);
			}
			if (next[k] < match_start)
			{
				match_start = next[k];
				best_pattern = k;
			}
		}
		if (match_start == txt_str_npos)
		{
			break;
		}

		const size_t matched_len = txt_matched_text_byte_length(in, match_start, patterns[best_pattern]);
		const size_t name = match_start + matched_len;
		size_t end = name;
		while (end < in.len && !txt_str_is_slash(in.p[end]))
		{
			++end;
		}
		if (end == name)
		{
			at = name;
			continue;
		}

		txt_str_out_add(out, ld_string_sub(in, copied, name - copied));
		txt_str_out_add(out, token);
		copied = end;
		at = end;
	}
	txt_str_out_add(out, ld_string_sub(in, copied, in.len - copied));
	return DD_OK;
}

dd_status txt_str_scrub_user_identity(const dd_string message, dd_arena* scratch, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(scratch != NULL && len != NULL);
	const txt_arena_guard guard = txt_arena_save(scratch);
	const dd_status st = txt_build(txt_str_scrub_build, &message, out, len);
	txt_arena_restore(scratch, guard);
	return st;
}
