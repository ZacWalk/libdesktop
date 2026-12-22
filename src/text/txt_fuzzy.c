// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: fuzzy matching. The scoring matrix a match fills, a character at a time over the
// text's decoded characters, and the tiers an item's name and folder are ranked in above it.

#include "libdesktop/text/fuzzy.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/utf.h"
#include "txt_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Beyond these the matrix would cost more than it tells, so a greedy match stands in.
enum
{
	TXT_FUZZY_MAX_TERM_LENGTH = 64,
	TXT_FUZZY_MAX_TEXT_LENGTH = 1024,
};

// The characters of a text as a scoring pass reads them: each decoded, the same folded, and where each one starts, with
// the text's length after the last.
typedef struct txt_fuzzy_text
{
	uint32_t* chars;
	uint32_t* lower;
	uint32_t* offsets;
	size_t n;
} txt_fuzzy_text;

// What a scoring pass found. The matched characters, ascending, are listed only when the positions were asked for.
typedef struct txt_fuzzy_match
{
	int32_t score;
	size_t chars;
	const uint32_t* offsets;
	const uint32_t* matched;
	size_t matched_count;
} txt_fuzzy_match;

typedef enum txt_fuzzy_prefilter
{
	TXT_FUZZY_PREFILTER_MATCH,
	TXT_FUZZY_PREFILTER_NO_MATCH,
	TXT_FUZZY_PREFILTER_UNSURE,
} txt_fuzzy_prefilter;

// ---- Scratch ------------------------------------------------------------------------------------------------------

// Zeroed 32-bit values from arena; null when there are none to take, or when the arena refuses them.
static uint32_t* txt_fuzzy_u32s(dd_arena* arena, const size_t count)
{
	return count == 0 ? NULL : dd_arena_array(arena, count, sizeof(uint32_t), _Alignof(uint32_t));
}

static int32_t txt_fuzzy_clamp_score(const int64_t value)
{
	return value > INT32_MAX ? INT32_MAX : (int32_t)value;
}

// ---- Characters ----------------------------------------------------------------------------------------------------

static uint32_t txt_fuzzy_fold(const uint32_t c)
{
	if (c < 0x80)
	{
		return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
	}
	return txt_to_lower(c);
}

static bool txt_fuzzy_is_separator(const uint32_t c)
{
	return c == '/' || c == '\\';
}

// A path separator matches either spelling of one.
static bool txt_fuzzy_same(const uint32_t lower_query, const uint32_t lower_text)
{
	return lower_query == lower_text || (txt_fuzzy_is_separator(lower_query) && txt_fuzzy_is_separator(lower_text));
}

static int32_t txt_fuzzy_separator_bonus(const uint32_t c)
{
	switch (c)
	{
	case '/':
	case '\\': return 5;
	case '_':
	case '-':
	case '.':
	case ' ':
	case '\'':
	case '"':
	case ':': return 4;
	default: return 0;
	}
}

static bool txt_fuzzy_blank(const uint8_t b)
{
	return b == ' ' || b == '\t';
}

// The number of code points in text, counted as they decode.
static size_t txt_fuzzy_count(const dd_string text)
{
	size_t pos = 0;
	size_t n = 0;
	while (pos < text.len)
	{
		(void)txt_utf8_pop(text, &pos);
		n += 1;
	}

	return n;
}

static void txt_fuzzy_decode(const dd_string text, const txt_fuzzy_text* s)
{
	size_t pos = 0;
	size_t k = 0;
	while (pos < text.len)
	{
		s->offsets[k] = (uint32_t)pos;
		const uint32_t c = txt_utf8_pop(text, &pos);
		s->chars[k] = c;
		s->lower[k] = txt_fuzzy_fold(c);
		k += 1;
	}

	LD_CHECK(k == s->n);
	s->offsets[k] = (uint32_t)text.len;
}

// ---- Scoring -------------------------------------------------------------------------------------------------------

// run is how many characters before this one matched consecutively.
static int32_t txt_fuzzy_char_score(const uint32_t query_char, const uint32_t lower_query, const txt_fuzzy_text* s,
                                    const size_t i, const int64_t run)
{
	if (!txt_fuzzy_same(lower_query, s->lower[i]))
	{
		return 0;
	}

	int64_t result = 1;
	if (run > 0)
	{
		result += run * 5;
	}
	if (query_char == s->chars[i])
	{
		result += 1;
	}

	if (i == 0)
	{
		result += 8;
	}
	else
	{
		const int32_t bonus = txt_fuzzy_separator_bonus(s->chars[i - 1]);
		if (bonus != 0)
		{
			result += bonus;
		}
		// A hump only counts where a run does not carry on through it: NPE finds NullPointerException, HTTP is not
		// rewarded four times over in HTTP.
		else if (s->chars[i] != s->lower[i] && run == 0)
		{
			result += 2;
		}
	}

	return txt_fuzzy_clamp_score(result);
}

// An ASCII term against the text's bytes, which decides for ASCII text without decoding it. In other text a character
// may fold to an ASCII one, so a miss there is not the last word.
static txt_fuzzy_prefilter txt_fuzzy_ascii_subsequence(const dd_string text, const dd_view_u32 lower)
{
	size_t matched = 0;
	bool other = false;

	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t b = text.p[i];
		if (b >= 0x80)
		{
			other = true;
			continue;
		}

		if (matched < lower.len && txt_fuzzy_same(lower.p[matched], txt_fuzzy_fold(b)))
		{
			matched += 1;
		}
		if (matched == lower.len)
		{
			return TXT_FUZZY_PREFILTER_MATCH;
		}
	}

	return other ? TXT_FUZZY_PREFILTER_UNSURE : TXT_FUZZY_PREFILTER_NO_MATCH;
}

static bool txt_fuzzy_is_subsequence(const dd_view_u32 lower_term, const txt_fuzzy_text* s)
{
	size_t matched = 0;
	for (size_t i = 0; i < s->n && matched < lower_term.len; ++i)
	{
		if (txt_fuzzy_same(lower_term.p[matched], s->lower[i]))
		{
			matched += 1;
		}
	}

	return matched == lower_term.len;
}

// The first place each character fits, for a term or text too long for the matrix.
static int32_t txt_fuzzy_greedy(const txt_fuzzy_term* t, const txt_fuzzy_text* s, uint32_t* matched,
                                size_t* matched_count)
{
	const size_t qn = t->lower.len;
	int64_t total = 0;
	int64_t run = 0;
	size_t q = 0;
	size_t m = 0;

	for (size_t i = 0; i < s->n && q < qn; ++i)
	{
		const int32_t value = txt_fuzzy_char_score(t->chars.p[q], t->lower.p[q], s, i, run);
		if (value == 0)
		{
			run = 0;
			continue;
		}

		total += value;
		if (total > INT32_MAX)
		{
			total = INT32_MAX;
		}
		run += 1;
		q += 1;
		if (matched != NULL)
		{
			matched[m] = (uint32_t)i;
		}
		m += 1;
	}

	if (q != qn)
	{
		*matched_count = 0;
		return 0;
	}

	*matched_count = m;
	return txt_fuzzy_clamp_score(total);
}

// Scores using two rolling rows when matched positions are not needed, keeping scratch to O(tn) instead of O(qn * tn).
static int32_t txt_fuzzy_matrix_score(const txt_fuzzy_term* t, const txt_fuzzy_text* s, int32_t* scores, uint16_t* runs)
{
	const size_t qn = t->lower.len;
	const size_t tn = s->n;

	for (size_t q = 0; q < qn; ++q)
	{
		const size_t cur_row = (q & 1u) * tn;
		const size_t prev_row = ((q ^ 1u) & 1u) * tn;

		for (size_t i = 0; i < tn; ++i)
		{
			const int32_t left = i > 0 ? scores[cur_row + i - 1] : 0;
			const int32_t diagonal = q > 0 && i > 0 ? scores[prev_row + i - 1] : 0;
			const int32_t run = q > 0 && i > 0 ? (int32_t)runs[prev_row + i - 1] : 0;

			const int32_t value = q > 0 && diagonal == 0
			                          ? 0
			                          : txt_fuzzy_char_score(t->chars.p[q], t->lower.p[q], s, i, run);

			if (value > 0 && diagonal + value >= left)
			{
				runs[cur_row + i] = (uint16_t)(run + 1);
				scores[cur_row + i] = diagonal + value;
			}
			else
			{
				runs[cur_row + i] = 0;
				scores[cur_row + i] = left;
			}
		}
	}

	return scores[((qn - 1) & 1u) * tn + (tn - 1)];
}

// Row q holds the best score for the term's first q + 1 characters within each prefix of the text, and how long the
// run of matches ending at that character is.
static int32_t txt_fuzzy_matrix(const txt_fuzzy_term* t, const txt_fuzzy_text* s, int32_t* scores, uint16_t* runs,
                                uint32_t* matched, size_t* matched_count)
{
	const size_t qn = t->lower.len;
	const size_t tn = s->n;

	for (size_t q = 0; q < qn; ++q)
	{
		const size_t row = q * tn;

		for (size_t i = 0; i < tn; ++i)
		{
			const size_t current = row + i;
			const int32_t left = i > 0 ? scores[current - 1] : 0;
			const int32_t diagonal = q > 0 && i > 0 ? scores[current - tn - 1] : 0;
			const int32_t run = q > 0 && i > 0 ? (int32_t)runs[current - tn - 1] : 0;

			// Past the first character a match carries on only from one the character before had, so the term is
			// matched in order.
			const int32_t value = q > 0 && diagonal == 0
			                          ? 0
			                          : txt_fuzzy_char_score(t->chars.p[q], t->lower.p[q], s, i, run);

			if (value > 0 && diagonal + value >= left)
			{
				runs[current] = (uint16_t)(run + 1);
				scores[current] = diagonal + value;
			}
			else
			{
				runs[current] = 0;
				scores[current] = left;
			}
		}
	}

	const int32_t result = scores[qn * tn - 1];
	*matched_count = 0;

	if (matched != NULL && result > 0)
	{
		// Walks back from the last cell, taking each character where its run ends; the walk finds them last first.
		ptrdiff_t q = (ptrdiff_t)qn - 1;
		ptrdiff_t i = (ptrdiff_t)tn - 1;
		size_t m = 0;
		while (q >= 0 && i >= 0)
		{
			if (runs[(size_t)q * tn + (size_t)i] == 0)
			{
				i -= 1;
				continue;
			}

			matched[m] = (uint32_t)i;
			m += 1;
			q -= 1;
			i -= 1;
		}

		for (size_t a = 0; a < m / 2; ++a)
		{
			const uint32_t swap = matched[a];
			matched[a] = matched[m - 1 - a];
			matched[m - 1 - a] = swap;
		}

		*matched_count = m;
	}

	return result;
}

// Decodes text into *s using scratch. Returns false when scratch cannot hold the decoded arrays.
static bool txt_fuzzy_decode_into(const dd_string text, dd_arena* scratch, txt_fuzzy_text* s)
{
	s->n = txt_fuzzy_count(text);
	s->chars = txt_fuzzy_u32s(scratch, s->n);
	s->lower = txt_fuzzy_u32s(scratch, s->n);
	s->offsets = txt_fuzzy_u32s(scratch, s->n + 1);
	if (s->chars == NULL || s->lower == NULL || s->offsets == NULL)
	{
		return false;
	}
	txt_fuzzy_decode(text, s);
	return true;
}

// Writes the bytes of every character matched, ascending, to out, and answers how many were written.
static size_t txt_fuzzy_write_positions(const txt_fuzzy_match* match, uint32_t* out)
{
	size_t n = 0;
	for (size_t k = 0; k < match->matched_count; ++k)
	{
		const uint32_t i = match->matched[k];
		for (uint32_t b = match->offsets[i]; b < match->offsets[i + 1]; ++b)
		{
			out[n++] = b;
		}
	}

	return n;
}

// Scores an already-decoded text against t, restoring its own DP scratch before returning.
static dd_status txt_fuzzy_score_decoded(const txt_fuzzy_text* s, const txt_fuzzy_term* t, dd_arena* scratch,
                                         uint32_t* positions, int32_t* score, size_t* count)
{
	*score = 0;
	*count = 0;

	const size_t qn = t->lower.len;
	if (qn == 0 || s->n < qn || !txt_fuzzy_is_subsequence(t->lower, s))
	{
		return DD_OK;
	}

	const bool want = positions != NULL;
	const txt_arena_guard guard = txt_arena_save(scratch);

	uint32_t* matched = NULL;
	if (want)
	{
		matched = txt_fuzzy_u32s(scratch, s->n);
		if (matched == NULL)
		{
			txt_arena_restore(scratch, guard);
			return DD_NO_MEMORY;
		}
	}

	size_t matched_count = 0;
	int32_t value = 0;
	if (qn > TXT_FUZZY_MAX_TERM_LENGTH || s->n > TXT_FUZZY_MAX_TEXT_LENGTH)
	{
		value = txt_fuzzy_greedy(t, s, matched, &matched_count);
	}
	else if (want)
	{
		int32_t* scores = dd_arena_array(scratch, qn * s->n, sizeof(int32_t), _Alignof(int32_t));
		uint16_t* runs = dd_arena_array(scratch, qn * s->n, sizeof(uint16_t), _Alignof(uint16_t));
		if (scores == NULL || runs == NULL)
		{
			txt_arena_restore(scratch, guard);
			return DD_NO_MEMORY;
		}
		value = txt_fuzzy_matrix(t, s, scores, runs, matched, &matched_count);
	}
	else
	{
		int32_t* scores = dd_arena_array(scratch, 2 * s->n, sizeof(int32_t), _Alignof(int32_t));
		uint16_t* runs = dd_arena_array(scratch, 2 * s->n, sizeof(uint16_t), _Alignof(uint16_t));
		if (scores == NULL || runs == NULL)
		{
			txt_arena_restore(scratch, guard);
			return DD_NO_MEMORY;
		}
		value = txt_fuzzy_matrix_score(t, s, scores, runs);
	}

	if (want && value > 0)
	{
		const txt_fuzzy_match match = {value, s->n, s->offsets, matched, matched_count};
		*count = txt_fuzzy_write_positions(&match, positions);
	}
	*score = value;

	txt_arena_restore(scratch, guard);
	return DD_OK;
}

// Scores text against t, writing its positions to positions when that is not null, which must hold text.len entries.
// Scratch is restored before it returns, so the caller keeps what it had.
static dd_status txt_fuzzy_score_into(const dd_string text, const txt_fuzzy_term* t, dd_arena* scratch,
                                      uint32_t* positions, int32_t* score, size_t* chars, size_t* count)
{
	*score = 0;
	*count = 0;
	if (chars != NULL)
	{
		*chars = 0;
	}

	const size_t qn = t->lower.len;
	if (qn == 0 || text.len < qn)
	{
		return DD_OK;
	}
	if (t->ascii && txt_fuzzy_ascii_subsequence(text, t->lower) == TXT_FUZZY_PREFILTER_NO_MATCH)
	{
		return DD_OK;
	}

	const txt_arena_guard guard = txt_arena_save(scratch);
	txt_fuzzy_text s;
	if (!txt_fuzzy_decode_into(text, scratch, &s))
	{
		txt_arena_restore(scratch, guard);
		return DD_NO_MEMORY;
	}
	if (chars != NULL)
	{
		*chars = s.n;
	}
	const dd_status status = txt_fuzzy_score_decoded(&s, t, scratch, positions, score, count);
	txt_arena_restore(scratch, guard);
	return status;
}

// Rounds halves away from zero, as lround does. For the 0 to 100 that a share becomes, truncation and a test
// of the fraction give the same answer, with no math library needed.
static int32_t txt_fuzzy_round(const double x)
{
	const int32_t whole = (int32_t)x;
	return x - (double)whole >= 0.5 ? whole + 1 : whole;
}

// Whether any part of the term names a folder: its separator is then matched across the path, not in the name alone.
static bool txt_fuzzy_names_folder(const txt_fuzzy_term* t)
{
	for (size_t i = 0; i < t->lower.len; ++i)
	{
		if (txt_fuzzy_is_separator(t->lower.p[i]))
		{
			return true;
		}
	}

	return false;
}

// The runs of set bytes in hits, written to out when that is not null. Answers their number.
static size_t txt_fuzzy_hit_runs(const uint8_t* hits, const size_t len, txt_fuzzy_span* out)
{
	size_t runs = 0;
	for (size_t i = 0; i < len; ++i)
	{
		if (hits[i] == 0)
		{
			continue;
		}

		if (i > 0 && hits[i - 1] != 0)
		{
			if (out != NULL)
			{
				out[runs - 1].length += 1;
			}
		}
		else
		{
			if (out != NULL)
			{
				out[runs].offset = (uint32_t)i;
				out[runs].length = 1;
			}
			runs += 1;
		}
	}

	return runs;
}

// ---- Public --------------------------------------------------------------------------------------------------------

// The next term of text from *i, its bytes in [*start, *end). False when no term is left.
static bool txt_fuzzy_next_term(const dd_string text, size_t* i, size_t* start, size_t* end)
{
	while (*i < text.len)
	{
		while (*i < text.len && txt_fuzzy_blank(text.p[*i]))
		{
			*i += 1;
		}

		*start = *i;
		while (*i < text.len && !txt_fuzzy_blank(text.p[*i]))
		{
			*i += 1;
		}
		*end = *i;

		if (*end > *start)
		{
			return true;
		}
	}

	return false;
}

// Where a query's parts lie in its storage: its terms first, then the characters and their folded forms, then the text.
typedef struct txt_fuzzy_layout
{
	size_t terms;
	size_t chars;
	size_t chars_at;
	size_t lower_at;
	size_t text_at;
	size_t total;
	bool fits;
} txt_fuzzy_layout;

static txt_fuzzy_layout txt_fuzzy_measure(const dd_string text)
{
	txt_fuzzy_layout l = {0, 0, 0, 0, 0, 0, false};
	size_t i = 0;
	size_t start = 0;
	size_t end = 0;
	while (txt_fuzzy_next_term(text, &i, &start, &end))
	{
		l.terms += 1;
		l.chars += txt_fuzzy_count(ld_string_sub(text, start, end - start));
	}

	size_t char_bytes = 0;
	l.fits = dd_mul_size(l.terms, sizeof(txt_fuzzy_term), &l.chars_at) &&
	         dd_mul_size(l.chars, sizeof(uint32_t), &char_bytes) && dd_add_size(l.chars_at, char_bytes, &l.lower_at) &&
	         dd_add_size(l.lower_at, char_bytes, &l.text_at) && dd_add_size(l.text_at, text.len, &l.total);
	return l;
}

size_t txt_fuzzy_query_size(const dd_string text)
{
	const txt_fuzzy_layout l = txt_fuzzy_measure(text);
	return l.fits ? l.total : SIZE_MAX;
}

dd_status txt_fuzzy_prepare(const dd_string text, const dd_slice_u8 storage, txt_fuzzy_query* out)
{
	LD_CHECK(out != NULL && (storage.p != NULL || storage.len == 0));
	_Static_assert(sizeof(txt_fuzzy_term) % _Alignof(uint32_t) == 0, "the characters after the terms stay aligned");

	const txt_fuzzy_layout l = txt_fuzzy_measure(text);
	if (!l.fits)
	{
		return DD_TOO_LARGE;
	}
	if (storage.len < l.total)
	{
		return DD_TOO_SMALL;
	}
	if (((uintptr_t)storage.p & 7u) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}

	txt_fuzzy_term* list = l.terms != 0 ? (txt_fuzzy_term*)storage.p : NULL;
	uint32_t* all_chars = l.chars != 0 ? (uint32_t*)(storage.p + l.chars_at) : NULL;
	uint32_t* all_lower = l.chars != 0 ? (uint32_t*)(storage.p + l.lower_at) : NULL;
	dd_string held = {NULL, 0};
	if (text.len != 0)
	{
		memcpy(storage.p + l.text_at, text.p, text.len);
		held = ld_string_make(storage.p + l.text_at, text.len);
	}

	size_t i = 0;
	size_t start = 0;
	size_t end = 0;
	size_t next_term = 0;
	size_t next_char = 0;
	while (txt_fuzzy_next_term(held, &i, &start, &end))
	{
		const dd_string typed = ld_string_sub(held, start, end - start);
		LD_CHECK(next_term < l.terms);
		txt_fuzzy_term* term = &list[next_term];
		next_term += 1;

		size_t pos = 0;
		size_t n = 0;
		bool ascii = true;
		while (pos < typed.len)
		{
			const uint32_t c = txt_utf8_pop(typed, &pos);
			LD_CHECK(next_char + n < l.chars);
			all_chars[next_char + n] = c;
			all_lower[next_char + n] = txt_fuzzy_fold(c);
			ascii = ascii && c < 0x80;
			n += 1;
		}

		term->text = typed;
		term->chars = ld_view_u32_make(all_chars + next_char, n);
		term->lower = ld_view_u32_make(all_lower + next_char, n);
		term->ascii = ascii;
		next_char += n;
	}
	LD_CHECK(next_term == l.terms && next_char == l.chars);

	out->text = held;
	out->terms.p = list;
	out->terms.len = l.terms;
	return DD_OK;
}

dd_status txt_fuzzy_score(const dd_string text, const txt_fuzzy_term* term, dd_arena* scratch, int32_t* score,
                          const dd_slice_u32 positions, size_t* count)
{
	LD_CHECK(term != NULL && scratch != NULL && score != NULL);
	LD_CHECK(term->lower.len == term->chars.len);
	const bool want = positions.len != 0;
	LD_CHECK(!want || count != NULL);
	if (text.len > UINT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}

	const txt_arena_guard guard = txt_arena_save(scratch);
	dd_status status = DD_OK;
	uint32_t* buffer = NULL;
	if (want && text.len != 0)
	{
		buffer = txt_fuzzy_u32s(scratch, text.len);
		if (buffer == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}

	int32_t value = 0;
	size_t n = 0;
	if (status == DD_OK)
	{
		status = txt_fuzzy_score_into(text, term, scratch, buffer, &value, NULL, &n);
	}
	if (status == DD_OK && want)
	{
		*count = n;
		if (n > positions.len)
		{
			status = DD_TOO_SMALL;
		}
		else if (n != 0)
		{
			memcpy(positions.p, buffer, n * sizeof(uint32_t));
		}
	}

	txt_arena_restore(scratch, guard);
	if (status == DD_OK)
	{
		*score = value;
	}
	return status;
}

// What scoring one item works in, in scratch: the positions of a term's match, the bytes of the label and description
// that any term matched, and lazily materialised/decoded label and joined path reused across all terms.
typedef struct txt_fuzzy_item_work
{
	uint32_t* positions;
	dd_slice_u8 label_hits;
	dd_slice_u8 description_hits;
	bool label_decoded;
	txt_fuzzy_text label_text;
	bool joined_ready;
	dd_slice_u8 joined;
	bool joined_decoded;
	txt_fuzzy_text joined_text;
	size_t joined_len;
	uint8_t separator;
} txt_fuzzy_item_work;

static bool txt_fuzzy_item_scratch(dd_arena* scratch, const dd_string label, const dd_string description,
                                   const uint8_t separator, const size_t joined_len, const bool want,
                                   txt_fuzzy_item_work* w)
{
	bool refused = false;
	w->positions = NULL;
	w->label_hits = dd_slice_u8_make(NULL, 0);
	w->description_hits = dd_slice_u8_make(NULL, 0);
	w->label_decoded = false;
	w->joined_ready = false;
	w->joined = dd_slice_u8_make(NULL, 0);
	w->joined_decoded = false;
	w->joined_len = joined_len;
	w->separator = separator;
	if (want)
	{
		w->positions = txt_fuzzy_u32s(scratch, description.len != 0 ? joined_len : label.len);
		w->label_hits = dd_arena_bytes(scratch, label.len);
		refused = w->positions == NULL || w->label_hits.p == NULL;
		if (description.len != 0)
		{
			w->description_hits = dd_arena_bytes(scratch, description.len);
			refused = refused || w->description_hits.p == NULL;
		}
	}
	return !refused;
}

// Scores one term against the item: in the label first, unless it names a folder, then across the description and the
// label. Writes the term's score, 0 when it matched nowhere, and marks the bytes it matched when spans are wanted.
static dd_status txt_fuzzy_item_term(const txt_fuzzy_term* t, const dd_string label, const dd_string description,
                                     dd_arena* scratch, txt_fuzzy_item_work* w, const bool want, int32_t* term_score)
{
	dd_status status = DD_OK;
	int32_t value = 0;
	size_t count = 0;
	*term_score = 0;

	if (!txt_fuzzy_names_folder(t) || description.len == 0)
	{
		const bool label_possible = t->lower.len != 0 && label.len >= t->lower.len &&
		                            (w->label_decoded || !t->ascii ||
		                             txt_fuzzy_ascii_subsequence(label, t->lower) != TXT_FUZZY_PREFILTER_NO_MATCH);
		if (label_possible)
		{
			if (!w->label_decoded)
			{
				if (!txt_fuzzy_decode_into(label, scratch, &w->label_text))
				{
					return DD_NO_MEMORY;
				}
				w->label_decoded = true;
			}
			status = txt_fuzzy_score_decoded(&w->label_text, t, scratch, want ? w->positions : NULL, &value, &count);
			if (status == DD_OK && value > 0)
			{
				// The shorter the name a prefix matches, the closer it is to what was typed: window.ts before
				// windowActions.ts.
				const bool prefix = txt_fuzzy_starts_with_folded(label, t->text);
				const size_t label_chars = w->label_text.n > 1 ? w->label_text.n : 1;
				const double share = (double)t->lower.len / (double)label_chars;
				const int32_t base = prefix ? TXT_FUZZY_LABEL_PREFIX_SCORE + txt_fuzzy_round(100.0 * share)
				                            : TXT_FUZZY_LABEL_SCORE;
				*term_score = txt_fuzzy_clamp_score((int64_t)base + value);
				if (want)
				{
					for (size_t p = 0; p < count; ++p)
					{
						w->label_hits.p[w->positions[p]] = 1;
					}
				}
			}
		}
	}

	if (status == DD_OK && *term_score == 0 && description.len != 0 && t->lower.len != 0 &&
	    w->joined_len >= t->lower.len)
	{
		if (!w->joined_ready)
		{
			w->joined = dd_arena_bytes(scratch, w->joined_len);
			if (w->joined.p == NULL)
			{
				return DD_NO_MEMORY;
			}
			memcpy(w->joined.p, description.p, description.len);
			w->joined.p[description.len] = w->separator;
			memcpy(w->joined.p + description.len + 1, label.p, label.len);
			w->joined_ready = true;
		}

		const dd_string text = ld_string_make(w->joined.p, w->joined.len);
		const bool joined_possible = w->joined_decoded || !t->ascii ||
		                             txt_fuzzy_ascii_subsequence(text, t->lower) != TXT_FUZZY_PREFILTER_NO_MATCH;
		if (joined_possible)
		{
			if (!w->joined_decoded)
			{
				if (!txt_fuzzy_decode_into(text, scratch, &w->joined_text))
				{
					return DD_NO_MEMORY;
				}
				w->joined_decoded = true;
			}
			status = txt_fuzzy_score_decoded(&w->joined_text, t, scratch, want ? w->positions : NULL, &value, &count);
			if (status == DD_OK && value > 0)
			{
				*term_score = value;
				if (want)
				{
					const size_t split = description.len;
					for (size_t p = 0; p < count; ++p)
					{
						if (w->positions[p] < split)
						{
							w->description_hits.p[w->positions[p]] = 1;
						}
						else if (w->positions[p] > split)
						{
							w->label_hits.p[w->positions[p] - split - 1] = 1;
						}
					}
				}
			}
		}
	}
	return status;
}

static void txt_fuzzy_no_spans(txt_fuzzy_item_spans* spans)
{
	if (spans != NULL)
	{
		spans->label_count = 0;
		spans->description_count = 0;
	}
}

// Writes the spans of what an item's terms matched, when they fit.
static dd_status txt_fuzzy_item_spans_out(const txt_fuzzy_item_work* w, const dd_string label,
                                          const dd_string description, txt_fuzzy_item_spans* spans)
{
	const size_t label_runs = txt_fuzzy_hit_runs(w->label_hits.p, label.len, NULL);
	const size_t description_runs = txt_fuzzy_hit_runs(w->description_hits.p, description.len, NULL);
	spans->label_count = label_runs;
	spans->description_count = description_runs;
	if (label_runs > spans->label.len || description_runs > spans->description.len)
	{
		return DD_TOO_SMALL;
	}
	(void)txt_fuzzy_hit_runs(w->label_hits.p, label.len, spans->label.p);
	(void)txt_fuzzy_hit_runs(w->description_hits.p, description.len, spans->description.p);
	return DD_OK;
}

dd_status txt_fuzzy_score_item(const txt_fuzzy_query* query, const dd_string label, const dd_string description,
                               const uint8_t separator, dd_arena* scratch, int32_t* score, txt_fuzzy_item_spans* spans)
{
	LD_CHECK(query != NULL && scratch != NULL && score != NULL);

	if (query->terms.len == 0 || label.len == 0)
	{
		*score = 0;
		txt_fuzzy_no_spans(spans);
		return DD_OK;
	}

	size_t joined_len = label.len;
	if (description.len != 0)
	{
		if (!dd_add_size(description.len, label.len, &joined_len) || !dd_add_size(joined_len, 1, &joined_len))
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	if (joined_len > UINT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}

	const bool want = spans != NULL;
	const txt_arena_guard guard = txt_arena_save(scratch);
	txt_fuzzy_item_work w;
	if (!txt_fuzzy_item_scratch(scratch, label, description, separator, joined_len, want, &w))
	{
		txt_arena_restore(scratch, guard);
		return DD_NO_MEMORY;
	}

	dd_status status = DD_OK;
	bool all_matched = true;
	int64_t total = 0;
	for (size_t k = 0; k < query->terms.len && all_matched && status == DD_OK; ++k)
	{
		int32_t term_score = 0;
		status = txt_fuzzy_item_term(&query->terms.p[k], label, description, scratch, &w, want, &term_score);
		if (status == DD_OK && term_score == 0)
		{
			all_matched = false;
		}
		total += term_score;
		if (total > INT32_MAX)
		{
			total = INT32_MAX;
		}
	}

	if (status == DD_OK && !all_matched)
	{
		total = 0;
		txt_fuzzy_no_spans(spans);
	}
	else if (status == DD_OK && want)
	{
		status = txt_fuzzy_item_spans_out(&w, label, description, spans);
	}

	txt_arena_restore(scratch, guard);
	if (status == DD_OK)
	{
		*score = txt_fuzzy_clamp_score(total);
	}
	return status;
}

// The runs of positions, merged: a position that continues the last span extends it, one past its end starts a new
// span, and one before its end is skipped. Writes them to out when that is not null.
static size_t txt_fuzzy_runs(const dd_view_u32 positions, txt_fuzzy_span* out)
{
	size_t n = 0;
	uint32_t back_offset = 0;
	uint32_t back_length = 0;

	for (size_t i = 0; i < positions.len; ++i)
	{
		const uint32_t p = positions.p[i];
		const uint32_t back_end = (uint32_t)(back_offset + back_length);

		if (n != 0 && back_end == p)
		{
			back_length += 1;
			if (out != NULL)
			{
				out[n - 1].length = back_length;
			}
		}
		else if (n == 0 || back_end < p)
		{
			back_offset = p;
			back_length = 1;
			if (out != NULL)
			{
				out[n].offset = p;
				out[n].length = 1;
			}
			n += 1;
		}
	}

	return n;
}

dd_status txt_fuzzy_to_spans(const dd_view_u32 positions, const txt_fuzzy_span_slice spans, size_t* count)
{
	LD_CHECK(count != NULL);
	const size_t need = txt_fuzzy_runs(positions, NULL);
	*count = need;
	if (need > spans.len)
	{
		return DD_TOO_SMALL;
	}
	const size_t written = txt_fuzzy_runs(positions, spans.p);
	LD_CHECK(written == need);
	return DD_OK;
}

bool txt_fuzzy_starts_with_folded(const dd_string text, const dd_string prefix)
{
	size_t t = 0;
	size_t p = 0;

	while (p < prefix.len)
	{
		if (t >= text.len)
		{
			return false;
		}

		const uint32_t pc = txt_fuzzy_fold(txt_utf8_pop(prefix, &p));
		const uint32_t tc = txt_fuzzy_fold(txt_utf8_pop(text, &t));
		if (!txt_fuzzy_same(pc, tc))
		{
			return false;
		}
	}

	return true;
}
