// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_CODE, Rethinkify's editor: a text buffer the application owns (ui_bind_document), edited in place through
// the buffer's grouped undo - or, with no buffer bound, huge virtual text of the state's virtual_lines, each line asked
// for by UI_Q_LINE (item the line's index) as it shows. Lines are set in the code face on a grid of cells, coloured by
// the built-in highlighters, wrapped at the view's width where the document says so, beside a gutter of line numbers
// and marks, with annotations above their lines. The bound ranges are drawn as find matches, squiggles, tints and
// links; a minimap, a find bar (its text in the definition's buffer) and completions by query complete it. Nothing is
// allocated: what a row needs is in the scratch arena, and the highlighter's state is kept by a checkpoint.
//
// What the view hears:
//   UI_EV_CHANGE      item 0: the find bar's text changed, in.text the text; item n: the document was edited from line
//                     n - 1 on, by typing, a paste, a cut, undo or redo
//   UI_EV_SELECT      the caret or the selection moved: item the caret's line + 1, in.selection's focus and anchor the
//                     caret's and the anchor's places, each its line << 32 | its byte, count 1 where text is selected
//   UI_EV_COMMIT      the keyboard left it with the document changed since it last committed
//   UI_EV_LINK        a UI_RANGE_LINK followed - clicked with Ctrl, or at all in a UI_DOC_NAVIGATE document, or Enter
//                     on it there: item its value, in.text its text. A queried link has item 0 and puts the caret on it
//   UI_EV_PRESS       a gutter mark or an annotation pressed: item its value
//   UI_EV_OPEN        virtual text's line opened, by Enter or a double click: item the line + 1
//   UI_EV_CONTEXT     the secondary button or the menu key: item the line + 1, in.point where
//   UI_EV_VIEW        the lines shown or the zoom changed: item the first line shown + 1
//   UI_Q_COMPLETIONS  Ctrl+Space, and typing while its list is open: in.text the word before the caret, item its
//                     line + 1
//   UI_Q_TOOLTIP      a range under the pointer - a squiggle, a link, a review's tint: item its value
//   UI_Q_LINE         virtual text: the text of line item

#include "controls_internal.h"

#include "libdesktop/text/syntax.h"

#include <math.h>
#include <string.h>

enum
{
	CODE_RUNS = 1024,   /* the styled runs a line is drawn with: a longer line's styling stops there */
	CODE_LIGHTS = 2304, /* the colours a row's text takes: the selection's, links', the runs' */
	CODE_ZOOM_MIN = 25,
	CODE_ZOOM_MAX = 500,
	CODE_ZOOM_STEP = 10,
	CODE_MAP_COLUMNS = 120,    /* the columns the minimap's width stands for */
	CODE_CHECKPOINT = 512,     /* the highlighter's checkpoints are kept on the lines that are multiples of this */
	CODE_MAP_BUDGET = 65536,   /* the lines the minimap highlights past the checkpoints in a paint */
	CODE_SQUIGGLE = 256,       /* the most segments a squiggle on one row takes */
	CODE_FIND_EDIT = 320,      /* the find bar's edit, in dips */
	CODE_SNAPSHOT_TEXT = 16384 /* the text of the lines shown a snapshot takes */
};

static const uint64_t code_part_map = UINT64_MAX - 1;
static const uint64_t code_part_bars = UINT64_MAX - 2;
static const uint64_t code_part_find = UINT64_MAX - 3;
static const uint64_t code_part_map_view = UINT64_MAX - 4;
static const uint64_t code_part_map_ticks = UINT64_MAX - 5;

/* Where an editor's parts lie, and the grid its lines are set on. */
typedef struct code_geo
{
	ld_rectf bounds;
	ld_rectf find;   /* the find bar; empty while it is closed */
	ld_rectf gutter; /* marks, then numbers */
	ld_rectf text;   /* the viewport the lines show in */
	ld_rectf bars;   /* the viewport with the scroll bars' room */
	ld_rectf map;    /* the minimap; empty where there is none */
	float cw;        /* a column, in dips */
	float rh;        /* a row */
	float marks;     /* the marks' column */
	float numbers;   /* the numbers' column */
	float pad;       /* room before a line's first column */
	uint32_t wrap;   /* the columns a row holds; 0: lines do not wrap */
	uint32_t zoom;
	uint32_t lines; /* the document's */
	uint32_t reserved;
	uint64_t rows; /* the content's visual rows */
	draw_font font;
} code_geo;

/* What a row needs while it is drawn, made once for a call. */
typedef struct code_work
{
	uint8_t* text;               /* the row's cells' text: cap bytes */
	uint32_t* map;               /* for each byte of the line the row shows, from its first: its offset in text */
	uint32_t* cols;              /* and its column, from the row's first */
	txt_block* runs;             /* CODE_RUNS */
	draw_text_highlight* lights; /* CODE_LIGHTS */
	size_t cap;
} code_work;

/* A row, expanded: the bytes of its line it shows, and their text. */
typedef struct code_row
{
	dd_string text;
	uint32_t first; /* the line's bytes it shows: [first, last) */
	uint32_t last;
	uint32_t col0; /* the column it begins at */
	uint32_t cols; /* the columns from col0 its bytes take */
	uint32_t eol;  /* the column from col0 of the cell after the line's end, where the row shows it; else UINT32_MAX */
	uint32_t reserved;
} code_row;

/* ---- Small things --------------------------------------------------------------------------------------------- */

static float code_scale(const ui_ctx* c)
{
	return c->scale > 0.0f ? c->scale : 1.0f;
}

static txt_location code_loc(int32_t x, int32_t y)
{
	txt_location l;
	l.x = x;
	l.y = y;
	return l;
}

static bool code_loc_less(txt_location a, txt_location b)
{
	return a.y < b.y || (a.y == b.y && a.x < b.x);
}

/* A place as events carry it: its line above its byte. */
static uint64_t code_pack(txt_location at)
{
	return ((uint64_t)(uint32_t)at.y << 32) | (uint64_t)(uint32_t)at.x;
}

static bool code_word_byte(uint8_t b)
{
	return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '_' || b >= 0x80;
}

static uint8_t code_lower(uint8_t b)
{
	return b >= 'A' && b <= 'Z' ? (uint8_t)(b - 'A' + 'a') : b;
}

/* Whether the cached (first_line, first_row) anchor matches the current buffer revision and wrap width. */
static bool code_wrap_anchor_valid(const ui_code_state* st, const code_geo* g)
{
	if (g->wrap == 0 || st->document.buffer == NULL || st->rows == 0 || st->wrap_columns != g->wrap)
	{
		return false;
	}
	return st->revision == txt_buffer_revision(st->document.buffer) && st->first_line < g->lines;
}

static uint32_t code_fnv1a_32(dd_string text)
{
	uint32_t h = 2166136261u;
	size_t i;
	for (i = 0; i < text.len; ++i)
	{
		h ^= text.p[i];
		h *= 16777619u;
	}
	return h;
}

static void code_find_sync_hash(ui_code_state* st, dd_slice_u8 buffer)
{
	st->find_hash = code_fnv1a_32(ui_line_text(&st->find, buffer));
	st->find_known = 1;
}

static bool code_find_hash_matches(const ui_code_state* st, dd_string text)
{
	return st->find_known != 0 && st->find_hash == code_fnv1a_32(text);
}

static uint64_t code_fnv1a_64_bytes(uint64_t h, const uint8_t* p, size_t n)
{
	size_t i;
	for (i = 0; i < n; ++i)
	{
		h ^= (uint64_t)p[i];
		h *= UINT64_C(1099511628211);
	}
	return h;
}

/* What a count of matches holds for: the buffer, its revision and the query - not the selection, which find-next
   moves. */
static uint64_t code_match_cache_key(const txt_buffer* b, dd_string query)
{
	const uint64_t rev = txt_buffer_revision(b);
	const uintptr_t ptr = (uintptr_t)b;
	const uint64_t qlen = (uint64_t)query.len;
	uint64_t h = UINT64_C(14695981039346656037);
	h = code_fnv1a_64_bytes(h, (const uint8_t*)&ptr, sizeof ptr);
	h = code_fnv1a_64_bytes(h, (const uint8_t*)&rev, sizeof rev);
	h = code_fnv1a_64_bytes(h, (const uint8_t*)&qlen, sizeof qlen);
	return code_fnv1a_64_bytes(h, query.p, query.len);
}

static void code_match_cache_clear(ui_code_state* st)
{
	st->match_known = 0;
}
static txt_language code_language(const ui_code_state* st)
{
	return st->document.language < (uint32_t)TXT_LANG_COUNT ? (txt_language)st->document.language : TXT_LANG_PLAIN;
}

static uint32_t code_line_count(const ui_code_state* st)
{
	if (st->document.buffer != NULL)
	{
		const size_t n = txt_buffer_line_count(st->document.buffer);
		return n > (size_t)INT32_MAX ? (uint32_t)INT32_MAX : (uint32_t)n;
	}
	return st->virtual_lines > (uint64_t)INT32_MAX ? (uint32_t)INT32_MAX : (uint32_t)st->virtual_lines;
}

static bool code_editable(const ui_ctx* c, const ui_code_state* st)
{
	const ui_control* control = ui_ctx_control(c);
	return st->document.buffer != NULL && !txt_buffer_is_read_only(st->document.buffer) &&
	       (control->flags & UI_READ_ONLY) == 0 && (st->document.flags & UI_DOC_NAVIGATE) == 0;
}

static uint32_t code_zoom(const ui_code_state* st)
{
	const float z = st->zoom > 0.0f ? st->zoom : 100.0f;
	if (z <= (float)CODE_ZOOM_MIN)
	{
		return CODE_ZOOM_MIN;
	}
	if (z >= (float)CODE_ZOOM_MAX)
	{
		return CODE_ZOOM_MAX;
	}
	return (uint32_t)(z + 0.5f);
}

/* ---- Annotations, rows and lines ------------------------------------------------------------------------------ */

/* The annotations of the lines before line: the first index whose line is at or after it. */
static uint32_t code_ann_before(const ui_code_state* st, uint32_t line)
{
	uint32_t lo = 0;
	uint32_t hi = st->document.annotations != NULL ? st->document.annotation_count : 0;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2;
		if (st->document.annotations[mid].line < line)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

static uint32_t code_ann_at(const ui_code_state* st, uint32_t line)
{
	return code_ann_before(st, line + 1) - code_ann_before(st, line);
}

static uint32_t code_tab(const ui_code_state* st);

/* One visual row of a line: its columns, those the line's own rows after the first are set in by, and whether white
   space ends it. The line's last row runs on to the wrap's edge. */
typedef struct code_wrap_row
{
	uint32_t index;
	uint32_t col0;
	uint32_t col1;
	uint32_t indent;
	bool last;
	bool white;
} code_wrap_row;

enum
{
	CODE_WRAP_COLUMNS = 8192, /* the longest line that wraps by words: a longer one breaks at the edge alone */
};

/* The row of line that is its sub-th or holds column col, whichever comes first, else its last. A row breaks after white
   space, else after punctuation before a word, else at the edge, and the rows after the first keep the line's indent.
   One white character may stand past the edge, so no row begins with the space between two words. */
static code_wrap_row code_wrap_find(const ui_code_state* st, const code_geo* g, uint32_t line, uint32_t sub,
                                    uint32_t col)
{
	const uint32_t wrap = g->wrap;
	code_wrap_row row = {.col1 = wrap, .last = true};
	if (wrap == 0 || st->document.buffer == NULL || line >= g->lines)
	{
		return row;
	}
	const int32_t len = txt_buffer_expanded_line_length(st->document.buffer, line);
	const uint32_t cols = len > 0 ? (uint32_t)len : 0;
	if (cols <= wrap)
	{
		return row;
	}
	if (cols > CODE_WRAP_COLUMNS)
	{
		const uint32_t end = (cols - 1) / wrap;
		row.index = sub < end ? sub : end;
		row.index = col / wrap < row.index ? col / wrap : row.index;
		row.col0 = row.index * wrap;
		row.col1 = row.col0 + wrap;
		row.last = row.index == end;
		return row;
	}

	const dd_string text = txt_buffer_line(st->document.buffer, line);
	const uint32_t tab = code_tab(st);
	uint32_t lead = 0;
	size_t b = 0;
	while (b < text.len && (text.p[b] == ' ' || text.p[b] == '\t'))
	{
		lead += text.p[b] == '\t' ? ui_ctrl_tab_advance(lead, tab) : 1u;
		b += 1;
	}
	const uint32_t indent = lead < wrap / 2 ? lead : wrap / 2;
	uint32_t at = 0;
	uint32_t white = 0; /* the last places the row may break, and their bytes */
	uint32_t other = 0;
	size_t white_b = 0;
	size_t other_b = 0;
	b = 0;
	while (b < text.len)
	{
		const uint32_t room = wrap - row.indent;
		const bool space = text.p[b] == ' ' || text.p[b] == '\t';
		const uint32_t next = at + (text.p[b] == '\t' ? ui_ctrl_tab_advance(at, tab) : 1u);
		const size_t next_b = txt_utf8_step(text, b);
		if (next - row.col0 <= room)
		{
			if (space && at >= lead)
			{
				white = next;
				white_b = next_b;
			}
			else if (!space && !code_word_byte(text.p[b]) && next_b < text.len && code_word_byte(text.p[next_b]))
			{
				other = next;
				other_b = next_b;
			}
			at = next;
			b = next_b;
			continue;
		}
		/* A space in the row's second half is a better end than any punctuation; one before it, only than an earlier. */
		row.white = space || (white > row.col0 && (white - row.col0 >= room / 2 || white >= other));
		if (space)
		{
			at = next;
			b = next_b;
		}
		else if (row.white)
		{
			at = white;
			b = white_b;
		}
		else if (other > row.col0)
		{
			at = other;
			b = other_b;
		}
		row.col1 = at;
		row.last = false;
		if (row.index == sub || col < row.col1)
		{
			return row;
		}
		row.index += 1;
		row.col0 = at;
		row.indent = indent;
	}
	row.col1 = row.col0 + wrap - row.indent;
	row.last = true;
	row.white = false;
	return row;
}

/* The rows line wraps to: one but where the document wraps. */
static uint32_t code_line_rows(const ui_code_state* st, const code_geo* g, uint32_t line)
{
	return code_wrap_find(st, g, line, UINT32_MAX, UINT32_MAX).index + 1;
}

/* ---- The kind's block: the highlighter's checkpoints and the wrapped rows ----------------------------------------- */

/* Kept from the context's allocator for a bound buffer, freed as the view closes; where the allocator refuses, the
   view does without: one checkpoint, and rows counted from the anchor. */
struct ui_code_cache
{
	const dd_allocator* alloc;
	const txt_buffer* buffer; /* what it describes, at revision, with lines lines */
	uint64_t revision;
	uint32_t lines;
	uint32_t language;
	/* cookies[i] begins line i * CODE_CHECKPOINT. Those below cookies_known hold; those from it to cookies_kept held
	   before an edit within one line above them, and hold again from the first the highlighter reaches unchanged. */
	uint64_t* cookies;
	uint32_t cookies_cap;
	uint32_t cookies_known;
	uint32_t cookies_kept;
	/* With wrap on: block_rows[i] is the rows lines [i, i + 1) * CODE_ROW_BLOCK wrap to, before[i] those of the
	   lines before them. Those below rows_known hold, but for blocks dirty_lo to dirty_hi, edited within a line. */
	uint64_t* before;
	uint32_t* block_rows;
	uint32_t rows_cap;
	uint32_t rows_known;
	uint32_t rows_wrap;
	uint32_t rows_tab;
	uint32_t dirty_lo; /* UINT32_MAX: none */
	uint32_t dirty_hi;
	bool compose_one_line; /* the IME's provisional text holds no line break */
};

enum
{
	CODE_ROW_BLOCK = 64, /* the lines a block of the wrapped rows' prefix sums */
};

static void code_cache_reset(ui_code_cache* m, const ui_code_state* st)
{
	m->buffer = st->document.buffer;
	m->revision = st->document.buffer != NULL ? txt_buffer_revision(st->document.buffer) : 0;
	m->lines = code_line_count(st);
	m->language = (uint32_t)code_language(st);
	m->cookies_known = 0;
	m->cookies_kept = 0;
	m->rows_known = 0;
	m->dirty_lo = UINT32_MAX;
	m->dirty_hi = 0;
}

static void code_cache_open(ui_ctx* c, ui_code_state* st)
{
	const dd_allocator* a = c->scratch != NULL ? c->scratch->alloc : NULL;
	ui_code_cache* m;
	if (st->cache != NULL || a == NULL || st->document.buffer == NULL)
	{
		return;
	}
	m = (ui_code_cache*)a->alloc(a->ctx, sizeof *m);
	if (m != NULL)
	{
		memset(m, 0, sizeof *m);
		m->alloc = a;
		code_cache_reset(m, st);
	}
	st->cache = m;
}

static void code_cache_close(ui_code_state* st)
{
	ui_code_cache* m = st->cache;
	if (m == NULL)
	{
		return;
	}
	if (m->cookies != NULL)
	{
		m->alloc->free(m->alloc->ctx, m->cookies, (size_t)m->cookies_cap * sizeof *m->cookies);
	}
	if (m->before != NULL)
	{
		m->alloc->free(m->alloc->ctx, m->before, (size_t)m->rows_cap * sizeof *m->before);
		m->alloc->free(m->alloc->ctx, m->block_rows, (size_t)m->rows_cap * sizeof *m->block_rows);
	}
	st->cache = NULL;
	m->alloc->free(m->alloc->ctx, m, sizeof *m);
}

/* The block for st's buffer as it is now: one that describes another buffer, revision or language starts over. */
static ui_code_cache* code_cache_of(const ui_code_state* st)
{
	ui_code_cache* m = st->cache;
	if (m == NULL || st->document.buffer == NULL)
	{
		return NULL;
	}
	if (m->buffer != st->document.buffer || m->revision != txt_buffer_revision(st->document.buffer) ||
	    m->language != (uint32_t)code_language(st) || m->lines != code_line_count(st))
	{
		code_cache_reset(m, st);
	}
	return m;
}

static uint32_t code_cache_room(uint32_t cap, uint32_t need)
{
	uint32_t room = cap != 0 ? cap : 64u;
	while (room < need && room < UINT32_MAX / 2)
	{
		room *= 2;
	}
	return room < need ? need : room;
}

/* The buffer was edited from line from on, from revision before to its revision now; one_line: the edit put in no
   line break, so where the buffer's lines number as before, it changed line from alone. A block that does not
   describe revision before missed an edit it cannot place, and starts over. */
static void code_cache_edit(ui_code_state* st, uint64_t before, uint32_t from, bool one_line)
{
	ui_code_cache* m = st->cache;
	const uint32_t lines = code_line_count(st);
	const uint32_t cookie_at = from / CODE_CHECKPOINT + 1;
	const uint32_t block = from / CODE_ROW_BLOCK;
	if (m == NULL || st->document.buffer == NULL)
	{
		return;
	}
	if (m->buffer != st->document.buffer || m->revision != before || m->language != (uint32_t)code_language(st))
	{
		code_cache_reset(m, st);
		return;
	}
	one_line = one_line && lines == m->lines;
	if (one_line && cookie_at <= m->cookies_known)
	{
		m->cookies_kept = m->cookies_known;
		m->cookies_known = cookie_at;
	}
	else if (one_line)
	{
		m->cookies_kept = m->cookies_kept < cookie_at ? m->cookies_kept : cookie_at;
	}
	else
	{
		m->cookies_known = m->cookies_known < cookie_at ? m->cookies_known : cookie_at;
		m->cookies_kept = m->cookies_known;
	}
	if (one_line && block < m->rows_known)
	{
		m->dirty_lo = m->dirty_lo < block ? m->dirty_lo : block;
		m->dirty_hi = m->dirty_hi > block ? m->dirty_hi : block;
	}
	else if (!one_line)
	{
		m->rows_known = m->rows_known < block ? m->rows_known : block;
		if (m->dirty_lo >= m->rows_known)
		{
			m->dirty_lo = UINT32_MAX;
			m->dirty_hi = 0;
		}
		else if (m->dirty_hi >= m->rows_known)
		{
			m->dirty_hi = m->rows_known - 1;
		}
	}
	m->lines = lines;
	m->revision = txt_buffer_revision(st->document.buffer);
}

/* Checkpoint index begins with cookie: kept, or where it matches the one it held before an edit above it, every
   later one held is good again. */
static void code_cookie_keep(ui_code_cache* m, uint32_t index, uint64_t cookie)
{
	if (index != m->cookies_known)
	{
		return;
	}
	if (index < m->cookies_kept && m->cookies[index] == cookie)
	{
		m->cookies_known = m->cookies_kept;
		return;
	}
	if (index >= m->cookies_cap)
	{
		const uint32_t room = code_cache_room(m->cookies_cap, index + 1);
		uint64_t* wider = (uint64_t*)m->alloc->alloc(m->alloc->ctx, (size_t)room * sizeof *wider);
		if (wider == NULL)
		{
			return;
		}
		if (m->cookies != NULL)
		{
			memcpy(wider, m->cookies, (size_t)m->cookies_cap * sizeof *wider);
			m->alloc->free(m->alloc->ctx, m->cookies, (size_t)m->cookies_cap * sizeof *wider);
		}
		m->cookies = wider;
		m->cookies_cap = room;
	}
	m->cookies[index] = cookie;
	m->cookies_known = index + 1;
	if (m->cookies_kept < m->cookies_known)
	{
		m->cookies_kept = m->cookies_known;
	}
}

/* The wrapped rows can be counted from the block: wrap is on, and it is st's. */
static ui_code_cache* code_rows_cache(const ui_code_state* st, const code_geo* g)
{
	ui_code_cache* m = g->wrap != 0 ? code_cache_of(st) : NULL;
	const uint32_t tab = st->document.buffer != NULL ? (uint32_t)txt_buffer_tab_size(st->document.buffer) : 0;
	if (m == NULL)
	{
		return NULL;
	}
	if (m->rows_wrap != g->wrap || m->rows_tab != tab)
	{
		m->rows_wrap = g->wrap;
		m->rows_tab = tab;
		m->rows_known = 0;
		m->dirty_lo = UINT32_MAX;
		m->dirty_hi = 0;
	}
	return m;
}

static uint32_t code_block_rows(const ui_code_state* st, const code_geo* g, uint32_t block)
{
	const uint32_t first = block * CODE_ROW_BLOCK;
	const uint32_t end = g->lines - first < CODE_ROW_BLOCK ? g->lines : first + CODE_ROW_BLOCK;
	uint32_t rows = 0;
	uint32_t l;
	for (l = first; l < end; ++l)
	{
		rows += code_line_rows(st, g, l);
	}
	return rows;
}

/* Brings the block's prefix sums up to date through block upto; false where the allocator refuses. */
static bool code_rows_through(ui_code_cache* m, const ui_code_state* st, const code_geo* g, uint32_t upto)
{
	uint32_t b;
	if (m->dirty_lo != UINT32_MAX)
	{
		for (b = m->dirty_lo; b <= m->dirty_hi && b < m->rows_known; ++b)
		{
			m->block_rows[b] = code_block_rows(st, g, b);
		}
		for (b = m->dirty_lo + 1; b < m->rows_known; ++b)
		{
			m->before[b] = m->before[b - 1] + m->block_rows[b - 1];
		}
		m->dirty_lo = UINT32_MAX;
		m->dirty_hi = 0;
	}
	if (upto < m->rows_known)
	{
		return true;
	}
	if (upto >= m->rows_cap)
	{
		const uint32_t room = code_cache_room(m->rows_cap, upto + 1);
		uint64_t* before = (uint64_t*)m->alloc->alloc(m->alloc->ctx, (size_t)room * sizeof *before);
		uint32_t* block_rows = (uint32_t*)m->alloc->alloc(m->alloc->ctx, (size_t)room * sizeof *block_rows);
		if (before == NULL || block_rows == NULL)
		{
			if (before != NULL)
			{
				m->alloc->free(m->alloc->ctx, before, (size_t)room * sizeof *before);
			}
			if (block_rows != NULL)
			{
				m->alloc->free(m->alloc->ctx, block_rows, (size_t)room * sizeof *block_rows);
			}
			return false;
		}
		if (m->before != NULL)
		{
			memcpy(before, m->before, (size_t)m->rows_known * sizeof *before);
			memcpy(block_rows, m->block_rows, (size_t)m->rows_known * sizeof *block_rows);
			m->alloc->free(m->alloc->ctx, m->before, (size_t)m->rows_cap * sizeof *m->before);
			m->alloc->free(m->alloc->ctx, m->block_rows, (size_t)m->rows_cap * sizeof *m->block_rows);
		}
		m->before = before;
		m->block_rows = block_rows;
		m->rows_cap = room;
	}
	for (b = m->rows_known; b <= upto; ++b)
	{
		m->before[b] = b != 0 ? m->before[b - 1] + m->block_rows[b - 1] : 0;
		m->block_rows[b] = code_block_rows(st, g, b);
	}
	m->rows_known = upto + 1;
	return true;
}

/* The wrapped rows of the lines before line, from the block; UINT64_MAX where it cannot say. */
static uint64_t code_rows_before(const ui_code_state* st, const code_geo* g, uint32_t line)
{
	ui_code_cache* m = code_rows_cache(st, g);
	const uint32_t block = line / CODE_ROW_BLOCK;
	uint64_t rows;
	uint32_t l;
	if (m == NULL || !code_rows_through(m, st, g, block))
	{
		return UINT64_MAX;
	}
	rows = m->before[block];
	for (l = block * CODE_ROW_BLOCK; l < line; ++l)
	{
		rows += code_line_rows(st, g, l);
	}
	return rows;
}

/* The visual row line's block - its annotations, then its rows - begins at. */
static uint64_t code_block_start(const ui_code_state* st, const code_geo* g, uint32_t line)
{
	uint64_t row;
	uint32_t l;
	if (g->wrap == 0)
	{
		return (uint64_t)line + code_ann_before(st, line);
	}
	row = code_rows_before(st, g, line);
	if (row != UINT64_MAX)
	{
		return row + code_ann_before(st, line);
	}
	if (code_wrap_anchor_valid(st, g))
	{
		if (line >= st->first_line)
		{
			row = st->first_row + (uint64_t)(code_ann_before(st, line) - code_ann_before(st, st->first_line));
			for (l = st->first_line; l < line; ++l)
			{
				row += code_line_rows(st, g, l);
			}
			return row;
		}
		if (st->first_line - line < line)
		{
			row = st->first_row - (uint64_t)(code_ann_before(st, st->first_line) - code_ann_before(st, line));
			for (l = line; l < st->first_line; ++l)
			{
				row -= code_line_rows(st, g, l);
			}
			return row;
		}
	}
	row = code_ann_before(st, line);
	for (l = 0; l < line; ++l)
	{
		row += code_line_rows(st, g, l);
	}
	return row;
}

/* The line whose block holds visual row row, and the row its block begins at; past the end, the last line. */
static uint32_t code_line_at_row(const ui_code_state* st, const code_geo* g, uint64_t row, uint64_t* start)
{
	*start = 0;
	if (g->lines == 0)
	{
		return 0;
	}
	if (g->wrap == 0)
	{
		uint32_t lo = 0;
		uint32_t hi = g->lines - 1;
		while (lo < hi)
		{
			const uint32_t mid = lo + (hi - lo + 1) / 2;
			if (code_block_start(st, g, mid) <= row)
			{
				lo = mid;
			}
			else
			{
				hi = mid - 1;
			}
		}
		*start = code_block_start(st, g, lo);
		return lo;
	}
	{
		const ui_annotation* a = st->document.annotations;
		const uint32_t n = a != NULL ? st->document.annotation_count : 0;
		ui_code_cache* m = code_rows_cache(st, g);
		const uint32_t last = (g->lines - 1) / CODE_ROW_BLOCK;
		uint32_t k = 0;
		uint64_t at = 0;
		uint32_t l = 0;
		if (m != NULL && code_rows_through(m, st, g, last))
		{
			uint32_t lo = 0;
			uint32_t hi = last;
			while (lo < hi)
			{
				const uint32_t mid = lo + (hi - lo + 1) / 2;
				if (m->before[mid] + code_ann_before(st, mid * CODE_ROW_BLOCK) <= row)
				{
					lo = mid;
				}
				else
				{
					hi = mid - 1;
				}
			}
			l = lo * CODE_ROW_BLOCK;
			k = code_ann_before(st, l);
			at = m->before[lo] + k;
		}
		else if (code_wrap_anchor_valid(st, g) && row >= st->first_row)
		{
			l = st->first_line;
			at = st->first_row;
			k = code_ann_before(st, l);
		}
		for (; l < g->lines; ++l)
		{
			uint64_t rows = code_line_rows(st, g, l);
			while (k < n && a[k].line <= l)
			{
				rows += a[k].line == l ? 1u : 0u;
				++k;
			}
			if (row < at + rows || l + 1 == g->lines)
			{
				*start = at;
				return l;
			}
			at += rows;
		}
	}
	return 0;
}

static uint64_t code_total_rows(const ui_code_state* st, const code_geo* g)
{
	uint32_t last;
	if (g->lines == 0)
	{
		return 0;
	}
	last = g->lines - 1;
	return code_block_start(st, g, last) + code_ann_at(st, last) + code_line_rows(st, g, last);
}

/* Line l's text: the buffer's, valid until it changes, or the view's answer to UI_Q_LINE, valid to the next query. */
static dd_string code_line_text(ui_ctx* c, const ui_code_state* st, uint32_t line)
{
	dd_string text = dd_string_make(NULL, 0);
	if (st->document.buffer != NULL)
	{
		return (size_t)line < txt_buffer_line_count(st->document.buffer) ? txt_buffer_line(st->document.buffer, line)
		                                                                 : text;
	}
	(void)ui_query_text(c, (uint16_t)UI_Q_LINE, line, 0, &text);
	return text;
}

/* The columns before a line's first byte that is neither a space nor a tab. */
static uint32_t code_indent(dd_string text, uint32_t tab)
{
	uint32_t col = 0;
	size_t i;
	for (i = 0; i < text.len; ++i)
	{
		if (text.p[i] == ' ')
		{
			col += 1;
		}
		else if (text.p[i] == '\t')
		{
			col += ui_ctrl_tab_advance(col, tab);
		}
		else
		{
			break;
		}
	}
	return col;
}

static uint32_t code_tab(const ui_code_state* st)
{
	const int32_t tab = st->document.buffer != NULL ? txt_buffer_tab_size(st->document.buffer) : 4;
	return tab > 0 ? (uint32_t)tab : 4u;
}

/* The column of byte x of line y. */
static uint32_t code_col_of(const ui_code_state* st, txt_location at)
{
	const int32_t col = st->document.buffer != NULL ? txt_buffer_calc_offset(st->document.buffer, at.y, at.x) : 0;
	return col > 0 ? (uint32_t)col : 0;
}

/* The visual row at the viewport's top. */
static uint64_t code_top_row(const ui_code_state* st, const code_geo* g)
{
	return g->rh > 0.0f && st->scroll.offset.y > 0.0 ? (uint64_t)((double)st->scroll.offset.y / (double)g->rh) : 0;
}

/* The view-space y coordinate of visual row, computed relative to the top visible row to avoid float cancellation. */
static float code_row_view_y(const ui_code_state* st, const code_geo* g, uint64_t row)
{
	const uint64_t top = code_top_row(st, g);
	const double top_sub = (double)st->scroll.offset.y - (double)top * (double)g->rh;
	const double delta = row >= top ? (double)(row - top) : -(double)(top - row);
	return (float)((double)g->text.y + delta * (double)g->rh - top_sub);
}

/* ---- The grid and the geometry -------------------------------------------------------------------------------- */

/* The code face at zoom: its font, a column's width - a glyph's advance, which every one has - and a row's height. */
static void code_metrics(ui_ctx* c, uint32_t zoom, draw_font* font, float* cw, float* rh)
{
	ui_cell_metrics cell;
	*font = ui_font_zoomed(c, UI_FACE_CODE, zoom);
	*cw = 8.0f * (float)zoom / 100.0f;
	*rh = 16.0f * (float)zoom / 100.0f;
	if (ui_text_cell_metrics(c, UI_FACE_CODE, zoom, &cell) && cell.width > 0.0f && cell.height > 0.0f)
	{
		*cw = cell.width;
		*rh = cell.height;
	}
}

/* The editor's parts within bounds. With set, the state takes what was laid out: the scroller's content and viewport,
   the rows, the lines that show. */
static void code_geometry(ui_ctx* c, const ui_def* d, ui_code_state* st, ld_rectf bounds, bool set, code_geo* g)
{
	const ui_metrics* m = &c->theme->metrics;
	const float bar = (float)m->scroll_bar;
	const uint32_t flags = st->document.flags;
	float top = bounds.y;
	float text_w;
	float text_h;
	float content_w;
	bool vbar;
	bool hbar;
	uint64_t revision;
	bool rows_cached;
	memset(g, 0, sizeof *g);
	code_cache_open(c, st);
	g->bounds = bounds;
	g->zoom = code_zoom(st);
	code_metrics(c, g->zoom, &g->font, &g->cw, &g->rh);
	g->lines = code_line_count(st);
	g->pad = floorf(g->cw * 0.5f);
	if (st->find_open != 0 && d->buffer != 0)
	{
		g->find = ui_rectf(bounds.x, bounds.y, bounds.width, ui_minf(bounds.height, (float)m->control + 8.0f));
		top += g->find.height;
	}
	if ((flags & UI_DOC_NUMBERS) != 0)
	{
		const uint32_t digits = ui_ctrl_u64_digits((uint64_t)g->lines);
		g->numbers = (float)(digits < 2 ? 2 : digits) * g->cw + g->cw;
	}
	if (g->numbers > 0.0f || st->document.mark_count != 0)
	{
		g->marks = (float)m->gutter;
	}
	g->gutter = ui_rectf(bounds.x, top, ui_minf(bounds.width, g->marks + g->numbers),
	                     ui_maxf(0.0f, bounds.y + bounds.height - top));
	if ((flags & UI_DOC_MINIMAP) != 0)
	{
		const float w = ui_ctrl_document_map(c->theme, bounds.width);
		g->map = ui_rectf(bounds.x + bounds.width - w, top, w, g->gutter.height);
	}
	text_w = ui_maxf(0.0f, bounds.width - g->gutter.width - g->map.width);
	text_h = g->gutter.height;
	if ((flags & UI_DOC_WRAP) != 0 && st->document.buffer != NULL)
	{
		const float room = text_w - bar - 2.0f * g->pad;
		g->wrap = room > g->cw ? (uint32_t)(room / g->cw) : 1u;
	}
	revision = st->document.buffer != NULL ? txt_buffer_revision(st->document.buffer) : st->virtual_lines;
	rows_cached = st->revision == revision && st->wrap_columns == g->wrap && st->rows != 0;
	if (rows_cached)
	{
		g->rows = st->rows;
	}
	else
	{
		g->rows = code_total_rows(st, g);
	}
	vbar = g->wrap != 0 || (double)g->rows * (double)g->rh > (double)text_h;
	content_w = 0.0f;
	hbar = false;
	if (g->wrap == 0)
	{
		const int32_t widest = st->document.buffer != NULL ? txt_buffer_max_line_length(st->document.buffer)
		                                                   : (int32_t)st->columns;
		content_w = 2.0f * g->pad + (float)(widest > 0 ? widest + 1 : 1) * g->cw;
		hbar = content_w > text_w - (vbar ? bar : 0.0f);
		if (hbar && !vbar)
		{
			vbar = (double)g->rows * (double)g->rh > (double)(text_h - bar);
		}
	}
	g->bars = ui_rectf(bounds.x + g->gutter.width, top, text_w, text_h);
	g->text = ui_rectf(g->bars.x, top, ui_maxf(0.0f, text_w - (vbar ? bar : 0.0f)),
	                   ui_maxf(0.0f, text_h - (hbar ? bar : 0.0f)));
	if (g->wrap != 0)
	{
		content_w = g->text.width;
	}
	if (set)
	{
		uint64_t start = 0;
		const float viewport_rows = g->rh > 0.0f ? g->text.height / g->rh : 0.0f;
		ui_scroller_extend(&st->scroll, (ui_scroll_size){(double)content_w, (double)g->rows * (double)g->rh},
		                   ui_sizef(g->text.width, g->text.height), (uint8_t)(UI_AXIS_X | UI_AXIS_Y));
		if (!rows_cached)
		{
			st->first_line = 0;
			st->first_row = 0;
		}
		st->rows = g->rows;
		st->wrap_columns = g->wrap;
		st->revision = revision;
		st->cell_width = g->cw;
		st->row_height = g->rh;
		st->gutter = g->gutter.width;
		st->numbers = g->numbers;
		st->find_height = g->find.height;
		st->map_width = g->map.width;
		if (st->document.buffer != NULL)
		{
			const int32_t widest = txt_buffer_max_line_length(st->document.buffer);
			st->columns = widest > 0 ? (uint32_t)widest : 0;
		}
		st->first_line = code_line_at_row(st, g, code_top_row(st, g), &start);
		st->first_row = start;
		st->lines_shown = (uint32_t)ceilf(viewport_rows);
	}
}

/* ---- Highlighting --------------------------------------------------------------------------------------------- */

/* The highlighter's cookie line starts with, from the checkpoint where it holds, else from the first line; the
   checkpoint then moves to the last multiple of CODE_CHECKPOINT on the way. */

/* The cookie line starts with, from the block's checkpoints, walking at most *budget lines where budget is not NULL:
   past it, 0. The checkpoints passed on the way are kept. */
static uint64_t code_cookie_from(ui_code_state* st, ui_code_cache* m, uint32_t line, uint32_t* budget)
{
	txt_buffer* b = st->document.buffer;
	const txt_language lang = code_language(st);
	const txt_block_slice none = {NULL, 0};
	const uint32_t lines = code_line_count(st);
	uint32_t index = line / CODE_CHECKPOINT;
	uint64_t cookie;
	uint32_t l;
	size_t count = 0;
	if (m->cookies_known == 0)
	{
		code_cookie_keep(m, 0, 0);
	}
	if (index >= m->cookies_known)
	{
		index = m->cookies_known != 0 ? m->cookies_known - 1 : 0;
	}
	cookie = index < m->cookies_known ? m->cookies[index] : 0;
	for (l = index * CODE_CHECKPOINT; l < line && l < lines; ++l)
	{
		if (l % CODE_CHECKPOINT == 0)
		{
			const uint32_t at = l / CODE_CHECKPOINT;
			code_cookie_keep(m, at, cookie);
			if (m->cookies_known > at + 1 && line / CODE_CHECKPOINT > at)
			{
				/* The checkpoints after this one held: go on from the last before line. */
				const uint32_t next = line / CODE_CHECKPOINT < m->cookies_known ? line / CODE_CHECKPOINT
				                                                                : m->cookies_known - 1;
				l = next * CODE_CHECKPOINT;
				cookie = m->cookies[next];
				if (l >= line)
				{
					break;
				}
			}
		}
		if (budget != NULL)
		{
			if (*budget == 0)
			{
				return 0;
			}
			*budget -= 1;
		}
		cookie = txt_highlight_line(lang, cookie, txt_buffer_line(b, l), none, &count);
	}
	if (line % CODE_CHECKPOINT == 0 && line < lines)
	{
		code_cookie_keep(m, line / CODE_CHECKPOINT, cookie);
	}
	return cookie;
}

/* Where a walk down the lines has got to: the state line begins with. No line yet: UINT32_MAX. */
typedef struct code_cookie_walk
{
	uint32_t line;
	uint64_t cookie;
} code_cookie_walk;

/* code_cookie_from for lines asked for in order: it goes on from the walk where that is nearer than the checkpoint, so
   a sample of the lines highlights each line once. The walk is good for as long as the document is not edited. */
static uint64_t code_cookie_on(ui_code_state* st, ui_code_cache* m, code_cookie_walk* walk, uint32_t line,
                               uint32_t* budget)
{
	const txt_language lang = code_language(st);
	const txt_block_slice none = {NULL, 0};
	const uint32_t block = line / CODE_CHECKPOINT;
	const uint32_t known = m->cookies_known != 0 ? m->cookies_known - 1 : 0;
	const uint32_t nearest = (block < known ? block : known) * CODE_CHECKPOINT;
	if (walk->line > line || walk->line < nearest)
	{
		const uint64_t cookie = code_cookie_from(st, m, line, budget);
		walk->line = *budget != 0 ? line : UINT32_MAX;
		walk->cookie = cookie;
		return cookie;
	}
	for (; walk->line < line; walk->line += 1)
	{
		size_t count = 0;
		if (walk->line % CODE_CHECKPOINT == 0)
		{
			code_cookie_keep(m, walk->line / CODE_CHECKPOINT, walk->cookie);
		}
		if (*budget == 0)
		{
			return 0;
		}
		*budget -= 1;
		walk->cookie = txt_highlight_line(lang, walk->cookie, txt_buffer_line(st->document.buffer, walk->line), none,
		                                  &count);
	}
	if (line % CODE_CHECKPOINT == 0)
	{
		code_cookie_keep(m, block, walk->cookie);
	}
	return walk->cookie;
}

static uint64_t code_cookie_at(ui_code_state* st, uint32_t line)
{
	txt_buffer* b = st->document.buffer;
	const txt_language lang = code_language(st);
	ui_code_cache* m = code_cache_of(st);
	txt_block_slice none;
	uint64_t revision;
	uint64_t cookie;
	uint32_t l;
	size_t count = 0;
	if (b == NULL)
	{
		return 0;
	}
	if (m != NULL)
	{
		return code_cookie_from(st, m, line, NULL);
	}
	none.p = NULL;
	none.len = 0;
	revision = txt_buffer_revision(b);
	if (st->cookie_revision != revision || st->cookie_line > line)
	{
		st->cookie_line = 0;
		st->cookie = 0;
		st->cookie_revision = revision;
	}
	cookie = st->cookie;
	for (l = st->cookie_line; l < line && (size_t)l < txt_buffer_line_count(b); ++l)
	{
		if (l % CODE_CHECKPOINT == 0 && l != st->cookie_line)
		{
			st->cookie_line = l;
			st->cookie = cookie;
		}
		cookie = txt_highlight_line(lang, cookie, txt_buffer_line(b, l), none, &count);
	}
	if (line % CODE_CHECKPOINT == 0)
	{
		st->cookie_line = line;
		st->cookie = cookie;
	}
	return cookie;
}

/* The document was edited from line on, from revision before: the checkpoints hold for the lines before it, and for
   the new revision; one_line: the edit put in no line break. */
static void code_checkpoint_edit(ui_code_state* st, uint64_t before, uint32_t line, bool one_line)
{
	if (st->document.buffer == NULL)
	{
		return;
	}
	code_cache_edit(st, before, line, one_line);
	if (line < st->cookie_line)
	{
		st->cookie_line = 0;
		st->cookie = 0;
	}
	st->cookie_revision = txt_buffer_revision(st->document.buffer);
}

/* The work a call's rows take: their cells' text, its maps, the runs and the colours, for rows of up to cols
   columns. False where the scratch refused. */
static bool code_work_make(ui_ctx* c, uint32_t cols, code_work* k)
{
	size_t cap = 0;
	memset(k, 0, sizeof *k);
	if (!dd_mul_size((size_t)cols + 4, 4, &cap))
	{
		return false;
	}
	k->cap = cap;
	k->text = (uint8_t*)dd_arena_alloc_uninit(c->scratch, cap, 1);
	k->map = (uint32_t*)dd_arena_array(c->scratch, cap + 1, sizeof(uint32_t), _Alignof(uint32_t));
	k->cols = (uint32_t*)dd_arena_array(c->scratch, cap + 1, sizeof(uint32_t), _Alignof(uint32_t));
	k->runs = (txt_block*)dd_arena_array(c->scratch, CODE_RUNS, sizeof(txt_block), _Alignof(txt_block));
	k->lights = (draw_text_highlight*)dd_arena_array(c->scratch, CODE_LIGHTS, sizeof(draw_text_highlight),
	                                                 _Alignof(draw_text_highlight));
	return k->text != NULL && k->map != NULL && k->cols != NULL && k->runs != NULL && k->lights != NULL;
}

/* The bytes of line that show from column col0 up to col1, tabs written as the spaces they stand for, into the work's
   text, with where each byte of them lands. */
static code_row code_expand(code_work* k, dd_string line, uint32_t tab, uint32_t col0, uint32_t col1)
{
	code_row r;
	size_t i = 0;
	size_t out = 0;
	uint32_t col = 0;
	bool first = true;
	memset(&r, 0, sizeof r);
	r.col0 = col0;
	while (i < line.len && col < col1)
	{
		const size_t next = txt_utf8_step(line, i);
		const uint32_t width = line.p[i] == '\t' ? ui_ctrl_tab_advance(col, tab) : 1u;
		size_t j;
		if (col + width <= col0)
		{
			col += width;
			i = next;
			continue;
		}
		if (first)
		{
			r.first = (uint32_t)i;
			first = false;
		}
		for (j = i; j < next; ++j)
		{
			if (j - r.first <= k->cap)
			{
				k->map[j - r.first] = (uint32_t)out;
				k->cols[j - r.first] = col > col0 ? col - col0 : 0;
			}
		}
		if (line.p[i] == '\t')
		{
			const uint32_t from = col > col0 ? col : col0;
			const uint32_t to = col + width < col1 ? col + width : col1;
			uint32_t s;
			for (s = from; s < to && out < k->cap; ++s)
			{
				k->text[out] = ' ';
				out += 1;
			}
		}
		else if (out + (next - i) <= k->cap)
		{
			memcpy(k->text + out, line.p + i, next - i);
			out += next - i;
		}
		col += width;
		i = next;
	}
	if (first)
	{
		r.first = (uint32_t)i;
	}
	r.last = (uint32_t)i;
	r.cols = col > col0 ? (col < col1 ? col : col1) - col0 : 0;
	r.eol = i >= line.len && col >= col0 && col < col1 ? col - col0 : UINT32_MAX;
	if (r.last - r.first <= k->cap)
	{
		k->map[r.last - r.first] = (uint32_t)out;
		k->cols[r.last - r.first] = r.cols;
	}
	r.text = dd_string_make(k->text, out);
	return r;
}

/* Where byte b of the line lands in a row's text, and in its columns: its first for a byte before the row, its end
   for one after it. */
static uint32_t code_text_at(const code_work* k, const code_row* r, uint32_t b)
{
	if (b <= r->first)
	{
		return 0;
	}
	if (b >= r->last || b - r->first > k->cap)
	{
		return (uint32_t)r->text.len;
	}
	return k->map[b - r->first];
}

static uint32_t code_cols_at(const code_work* k, const code_row* r, uint32_t b)
{
	if (b < r->first)
	{
		return 0;
	}
	if (b >= r->last || b - r->first > k->cap)
	{
		return r->cols;
	}
	return k->cols[b - r->first];
}

/* The row's window of columns: the line's row sub where lines wrap, else the columns the viewport shows. */
static void code_window(const code_geo* g, const ui_code_state* st, uint32_t line, uint32_t sub, uint32_t* col0,
                        uint32_t* col1, float* x)
{
	if (g->wrap != 0)
	{
		const code_wrap_row row = code_wrap_find(st, g, line, sub, UINT32_MAX);
		*col0 = row.col0;
		*col1 = row.col1;
		*x = g->text.x + g->pad + (float)row.indent * g->cw;
		return;
	}
	{
		const float first = g->cw > 0.0f ? floorf((float)st->scroll.offset.x / g->cw) : 0.0f;
		const float shown = g->cw > 0.0f ? ceilf(g->text.width / g->cw) + 2.0f : 0.0f;
		*col0 = first > 0.0f ? (uint32_t)first : 0;
		*col1 = *col0 + (shown > 0.0f ? (uint32_t)shown : 0);
		*x = g->text.x + g->pad + (float)*col0 * g->cw - (float)st->scroll.offset.x;
	}
}

/* The columns a row of the viewport holds at most. */
static uint32_t code_row_columns(const ui_code_state* st, const code_geo* g)
{
	if (g->wrap != 0)
	{
		/* A space or a tab may stand past the edge. */
		return g->wrap + code_tab(st);
	}
	return g->cw > 0.0f ? (uint32_t)ceilf(g->text.width / g->cw) + 2 : 2;
}

/* ---- Painting ------------------------------------------------------------------------------------------------- */

/* What the rows of one paint share. */
typedef struct code_painter
{
	ui_paint* p;
	ui_ctx* c;
	const ui_def* d;
	ui_code_state* st;
	const code_geo* g;
	code_work* k;
	const ui_theme* th;
	const uint32_t* shown; /* the ranges that touch the lines shown, by index */
	uint32_t shown_count;
	uint32_t first_line; /* the lines shown */
	uint32_t last_line;
	uint32_t reserved;
	txt_selection sel; /* the buffer's, ordered */
	txt_location caret;
	dd_string query; /* the find bar's text, where the editor finds it itself */
	bool has_sel;
	bool caret_on; /* the caret shows in this frame */
	bool focused;
	bool own_matches; /* no UI_RANGE_MATCH is bound: the find bar's matches are found here */
} code_painter;

static ui_color code_tint(ui_color color, uint32_t alpha)
{
	return (color & 0x00FFFFFFu) | (alpha << 24);
}

static ui_color code_style_color(const ui_theme* th, uint32_t style)
{
	return style < (uint32_t)UI_CODE_STYLES ? th->code[style] : th->code[TXT_STYLE_NORMAL_TEXT];
}

/* The bytes [a, z) of a line - z past its length taking the cell after its end - as they show on a row, in dips.
   False where they show nothing there. */
static bool code_span_rect(const code_painter* cp, const code_row* r, dd_string line, float x0, float y, uint32_t a,
                           uint32_t z, ld_rectf* out)
{
	const uint32_t len = line.len > UINT32_MAX ? UINT32_MAX : (uint32_t)line.len;
	uint32_t ca;
	uint32_t cz;
	if (z <= a)
	{
		return false;
	}
	if (a >= len)
	{
		if (z <= len || r->eol == UINT32_MAX)
		{
			return false;
		}
		ca = r->eol;
		cz = r->eol + 1;
	}
	else
	{
		if (a >= r->last || z <= r->first)
		{
			return false;
		}
		ca = code_cols_at(cp->k, r, a);
		cz = z > len ? (r->eol != UINT32_MAX ? r->eol + 1 : r->cols) : code_cols_at(cp->k, r, z);
	}
	if (cz <= ca)
	{
		return false;
	}
	*out = ui_rectf(x0 + (float)ca * cp->g->cw, y, (float)(cz - ca) * cp->g->cw, cp->g->rh);
	return true;
}

/* A range's bytes on line: from its start, or the line's, to its end, or past the line's. False where it misses it. */
static bool code_range_on(const ui_text_range* rg, uint32_t line, uint32_t len, uint32_t* a, uint32_t* z)
{
	const int32_t l = (int32_t)line;
	if (rg->to.y < l || rg->from.y > l)
	{
		return false;
	}
	*a = rg->from.y == l ? (rg->from.x > 0 ? (uint32_t)rg->from.x : 0) : 0;
	*z = rg->to.y == l ? (rg->to.x > 0 ? (uint32_t)rg->to.x : 0) : len + 1;
	if (*a > len)
	{
		*a = len;
	}
	if (*z > len + 1)
	{
		*z = len + 1;
	}
	return true;
}

/* A highlight of the row's text for the bytes [a, z) of its line, where there is room. */
static void code_light(const code_painter* cp, const code_row* r, uint32_t a, uint32_t z, ui_color color, size_t* n)
{
	const uint32_t from = code_text_at(cp->k, r, a);
	const uint32_t to = code_text_at(cp->k, r, z);
	if (to <= from || *n >= CODE_LIGHTS)
	{
		return;
	}
	cp->k->lights[*n].offset = from;
	cp->k->lights[*n].length = to - from;
	cp->k->lights[*n].colour = ui_color_draw(color);
	*n += 1;
}

static void code_squiggle(ui_paint* p, ld_rectf r, ui_color color)
{
	const float y = r.y + r.height - 1.0f;
	float x = r.x;
	bool up = false;
	uint32_t n = 0;
	while (x < r.x + r.width && n < CODE_SQUIGGLE)
	{
		const float next = ui_minf(x + 2.0f, r.x + r.width);
		ui_paint_line(p, ui_pointf(x, up ? y - 2.0f : y), ui_pointf(next, up ? y : y - 2.0f), 1.0f, color);
		x = next;
		up = !up;
		n += 1;
	}
}

static bool code_spellable(uint32_t style)
{
	return style == (uint32_t)TXT_STYLE_NORMAL_TEXT || style == (uint32_t)TXT_STYLE_CODE_COMMENT ||
	       style == (uint32_t)TXT_STYLE_CODE_STRING || style == (uint32_t)TXT_STYLE_MD_BOLD ||
	       style == (uint32_t)TXT_STYLE_MD_ITALIC || style == (uint32_t)TXT_STYLE_MD_LINK_TEXT ||
	       (style >= (uint32_t)TXT_STYLE_MD_HEADING1 && style <= (uint32_t)TXT_STYLE_MD_HEADING3);
}

/* The style of byte b of a line, as its runs say. */
static uint32_t code_style_at(txt_block_slice runs, size_t b, size_t* hint)
{
	size_t i = *hint;
	if (runs.len == 0 || runs.p[0].pos > b)
	{
		return (uint32_t)TXT_STYLE_NORMAL_TEXT;
	}
	if (i >= runs.len || runs.p[i].pos > b)
	{
		i = 0;
	}
	while (i + 1 < runs.len && runs.p[i + 1].pos <= b)
	{
		i += 1;
	}
	*hint = i;
	return (uint32_t)runs.p[i].style;
}

/* Words the host does not know, underlined. */
static void code_paint_spelling(const code_painter* cp, const code_row* r, dd_string text, size_t run_count, float x0,
                                float y)
{
	const ui_host* host = cp->c->host;
	size_t i = r->first;
	size_t hint = 0;
	if ((cp->st->document.flags & UI_DOC_SPELL) == 0 || host == NULL || host->spelled == NULL)
	{
		return;
	}
	while (i < r->last)
	{
		size_t start = i;
		size_t end = i;
		bool letter = false;
		size_t j;
		if (!code_word_byte(text.p[i]))
		{
			i += 1;
			continue;
		}
		while (start > 0 && code_word_byte(text.p[start - 1]))
		{
			start -= 1;
		}
		while (end < text.len && code_word_byte(text.p[end]))
		{
			end += 1;
		}
		for (j = start; j < end && !letter; ++j)
		{
			letter = !(text.p[j] >= '0' && text.p[j] <= '9') && text.p[j] != '_';
		}
		if (letter && code_spellable(code_style_at((txt_block_slice){cp->k->runs, run_count}, start, &hint)) &&
		    !host->spelled(host->ctx, ld_string_sub(text, start, end - start)))
		{
			ld_rectf box;
			if (code_span_rect(cp, r, text, x0, y, (uint32_t)start, (uint32_t)end, &box))
			{
				code_squiggle(cp->p, box, cp->th->error);
			}
		}
		i = end;
	}
}

/* The next occurrence of query in text at or after from, ASCII case folded; false where none. */
static bool code_find_in(dd_string text, dd_string query, size_t from, size_t* at)
{
	size_t i;
	if (query.len == 0 || query.len > text.len)
	{
		return false;
	}
	for (i = from; i + query.len <= text.len; ++i)
	{
		size_t j = 0;
		while (j < query.len && code_lower(text.p[i + j]) == code_lower(query.p[j]))
		{
			j += 1;
		}
		if (j == query.len)
		{
			*at = i;
			return true;
		}
	}
	return false;
}

static void code_paint_row(code_painter* cp, uint32_t line, dd_string text, size_t run_count, uint32_t sub, float y)
{
	ui_paint* p = cp->p;
	ui_ctx* c = cp->c;
	const code_geo* g = cp->g;
	const ui_theme* th = cp->th;
	ui_code_state* st = cp->st;
	code_work* k = cp->k;
	const uint32_t len = text.len > UINT32_MAX ? UINT32_MAX : (uint32_t)text.len;
	const bool virtual_text = st->document.buffer == NULL;
	uint32_t col0 = 0;
	uint32_t col1 = 0;
	float x0 = 0.0f;
	code_row r;
	size_t lights = 0;
	size_t i;
	ld_rectf box;
	uint32_t a = 0;
	uint32_t z = 0;
	code_window(g, st, line, sub, &col0, &col1, &x0);
	r = code_expand(k, text, code_tab(st), col0, col1);

	/* Grounds: the caret's line, the ranges, the matches, the selection. */
	if (virtual_text ? (uint64_t)line == st->virtual_line
	                 : ((st->document.flags & UI_DOC_CURRENT) != 0 && cp->focused && (int32_t)line == cp->caret.y))
	{
		const ui_color band = virtual_text ? (cp->focused ? th->code[TXT_STYLE_SEL_BKGND] : th->selection_inactive)
		                                   : th->current_line;
		ui_paint_rect(p, ui_rectf(g->text.x, y, g->text.width, g->rh), band);
	}
	for (i = 0; i < cp->shown_count; ++i)
	{
		const ui_text_range* rg = &st->document.ranges[cp->shown[i]];
		ui_color row_band = 0;
		if (rg->kind == (uint32_t)UI_RANGE_ADDED)
		{
			row_band = th->added;
		}
		else if (rg->kind == (uint32_t)UI_RANGE_REMOVED)
		{
			row_band = th->removed;
		}
		else if (rg->kind == (uint32_t)UI_RANGE_HUNK)
		{
			row_band = code_tint(th->accent, 0x26u);
		}
		if (row_band != 0 && rg->from.y <= (int32_t)line && rg->to.y >= (int32_t)line)
		{
			ui_paint_rect(p, ui_rectf(g->text.x, y, g->text.width, g->rh), row_band);
			continue;
		}
		ui_color ground = 0;
		if (rg->kind == (uint32_t)UI_RANGE_MATCH)
		{
			ground = th->find;
		}
		else if (rg->kind == (uint32_t)UI_RANGE_REVIEW)
		{
			ground = code_tint(th->info, 0x40u);
		}
		else if (rg->kind == (uint32_t)UI_RANGE_CHANGED)
		{
			ground = code_tint(th->changed, 0x40u);
		}
		if (ground != 0 && code_range_on(rg, line, len, &a, &z) && code_span_rect(cp, &r, text, x0, y, a, z, &box))
		{
			ui_paint_rect(p, box, ground);
		}
	}
	ld_rectf link_box = {0};
	const txt_selection link = st->queried_link;
	const bool hot_link = st->link_passive == 0 && link.start.y == (int32_t)line && link.end.x > link.start.x &&
	                      code_span_rect(cp, &r, text, x0, y, (uint32_t)link.start.x, (uint32_t)link.end.x, &link_box);
	if (hot_link)
	{
		ui_paint_rect(p, link_box, code_tint(th->link, 0x30u));
	}
	if (cp->own_matches)
	{
		size_t from = r.first > cp->query.len ? r.first - cp->query.len : 0;
		size_t at = 0;
		while (from <= r.last && code_find_in(text, cp->query, from, &at) && at < r.last)
		{
			if (code_span_rect(cp, &r, text, x0, y, (uint32_t)at, (uint32_t)(at + cp->query.len), &box))
			{
				ui_paint_rect(p, box, th->find);
			}
			from = at + cp->query.len;
		}
	}
	if (cp->has_sel && (int32_t)line >= cp->sel.start.y && (int32_t)line <= cp->sel.end.y)
	{
		a = (int32_t)line == cp->sel.start.y ? (uint32_t)cp->sel.start.x : 0;
		z = (int32_t)line == cp->sel.end.y ? (uint32_t)cp->sel.end.x : len + 1;
		if (code_span_rect(cp, &r, text, x0, y, a, z, &box))
		{
			ui_paint_rect(p, box, th->code[TXT_STYLE_SEL_BKGND]);
		}
		code_light(cp, &r, a, z > len ? len : z, th->code[TXT_STYLE_SEL_TEXT], &lights);
	}

	/* The text, in its runs' colours, links in the link colour. */
	bool hunk_line = false;
	for (i = 0; i < cp->shown_count; ++i)
	{
		const ui_text_range* rg = &st->document.ranges[cp->shown[i]];
		if (rg->kind == (uint32_t)UI_RANGE_LINK && code_range_on(rg, line, len, &a, &z))
		{
			code_light(cp, &r, a, z > len ? len : z, th->link, &lights);
		}
		else if (rg->kind == (uint32_t)UI_RANGE_HUNK && rg->from.y <= (int32_t)line && rg->to.y >= (int32_t)line)
		{
			hunk_line = true;
			code_light(cp, &r, 0, len, th->accent, &lights);
		}
	}
	for (i = 0; !hunk_line && i < run_count; ++i)
	{
		const size_t from = k->runs[i].pos;
		const size_t to = i + 1 < run_count ? k->runs[i + 1].pos : text.len;
		if (to > r.first && from < r.last)
		{
			code_light(cp, &r, (uint32_t)from, (uint32_t)to, code_style_color(th, (uint32_t)k->runs[i].style), &lights);
		}
	}
	if (r.text.len != 0 && g->font != 0 && c->host != NULL && c->host->text != NULL)
	{
		const draw_text_layout* layout = NULL;
		if (draw_text_layout_build(c->host->text, c->scratch, g->font, DRAW_TEXT_SINGLE_LINE, r.text, INT32_MAX, 0,
		                           &layout) == DD_OK &&
		    layout != NULL)
		{
			draw_highlight_view view;
			view.p = k->lights;
			view.len = lights;
			ui_paint_layout(p, layout, ui_pointf(x0, y), th->code[TXT_STYLE_NORMAL_TEXT], view);
		}
	}

	/* What is drawn over the text: squiggles, misspellings, the link under the pointer, the IME's composition. */
	if (hot_link)
	{
		ui_paint_rect(p, ui_rectf(link_box.x, link_box.y + link_box.height - 1.0f, link_box.width, 1.0f), th->link);
	}
	for (i = 0; i < cp->shown_count; ++i)
	{
		const uint32_t index = cp->shown[i];
		const ui_text_range* rg = &st->document.ranges[index];
		ui_color ink = 0;
		if (rg->kind == (uint32_t)UI_RANGE_ERROR)
		{
			ink = th->error;
		}
		else if (rg->kind == (uint32_t)UI_RANGE_WARNING)
		{
			ink = th->warning;
		}
		else if (rg->kind == (uint32_t)UI_RANGE_INFO)
		{
			ink = th->info;
		}
		if (!code_range_on(rg, line, len, &a, &z) || !code_span_rect(cp, &r, text, x0, y, a, z > len ? len : z, &box))
		{
			continue;
		}
		if (ink != 0)
		{
			code_squiggle(p, box, ink);
		}
		else if (rg->kind == (uint32_t)UI_RANGE_LINK && st->hot_range == index + 1)
		{
			ui_paint_rect(p, ui_rectf(box.x, box.y + box.height - 1.0f, box.width, 1.0f), th->link);
		}
	}
	code_paint_spelling(cp, &r, text, run_count, x0, y);
	if (st->composing != 0 && st->compose_at.y == (int32_t)line && st->compose_at.x >= 0 &&
	    code_span_rect(cp, &r, text, x0, y, (uint32_t)st->compose_at.x, (uint32_t)st->compose_at.x + st->compose_len,
	                   &box))
	{
		ui_paint_rect(p, ui_rectf(box.x, box.y + box.height - 2.0f, box.width, 2.0f), th->text);
	}

	/* The caret. */
	if (cp->caret_on && cp->caret.y == (int32_t)line)
	{
		const uint32_t col = code_col_of(st, cp->caret);
		const uint32_t caret_sub = code_wrap_find(st, g, line, UINT32_MAX, col).index;
		if (caret_sub == sub && col >= col0)
		{
			const float w = ui_maxf(1.0f, (float)th->metrics.caret);
			ui_paint_rect(p, ui_rectf(x0 + (float)(col - col0) * g->cw, y, w, g->rh), th->caret);
		}
	}
}

/* A text in the code face, its right edge at x + width where right says, else from x. */
static void code_paint_face(code_painter* cp, dd_string text, float x, float y, float width, bool right, ui_color color)
{
	ui_ctx* c = cp->c;
	const draw_text_layout* layout = NULL;
	const int32_t px = (int32_t)(width * code_scale(c));
	const draw_text_style style = right ? DRAW_TEXT_SINGLE_LINE_FAR : DRAW_TEXT_SINGLE_LINE;
	draw_highlight_view none;
	if (text.len == 0 || cp->g->font == 0 || c->host == NULL || c->host->text == NULL)
	{
		return;
	}
	if (draw_text_layout_build(c->host->text, c->scratch, cp->g->font, style, text, right ? px : INT32_MAX, 0,
	                           &layout) != DD_OK ||
	    layout == NULL)
	{
		return;
	}
	none.p = NULL;
	none.len = 0;
	ui_paint_layout(cp->p, layout, ui_pointf(x, y), color, none);
}

/* The first mark at or after line. */
static uint32_t code_mark_from(const ui_code_state* st, uint32_t line)
{
	uint32_t lo = 0;
	uint32_t hi = st->document.marks != NULL ? st->document.mark_count : 0;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2;
		if (st->document.marks[mid].line < line)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

static void code_paint_gutter(code_painter* cp, uint32_t line, float y, uint32_t rows)
{
	ui_paint* p = cp->p;
	const code_geo* g = cp->g;
	const ui_theme* th = cp->th;
	const ui_code_state* st = cp->st;
	uint32_t i;
	if (g->gutter.width <= 0.0f)
	{
		return;
	}
	if (g->numbers > 0.0f)
	{
		uint8_t digits[24];
		ld_string_buf number = ld_string_buf_make(dd_slice_u8_make(digits, sizeof digits));
		const bool current = st->document.buffer != NULL ? cp->caret.y == (int32_t)line
		                                                 : st->virtual_line == (uint64_t)line;
		ld_string_buf_add_u64(&number, (uint64_t)line + 1);
		code_paint_face(cp, ld_string_buf_text(&number), g->gutter.x + g->marks, y, g->numbers - g->cw * 0.5f, true,
		                current ? th->text : th->gutter_text);
	}
	for (i = code_mark_from(st, line); i < st->document.mark_count && st->document.marks[i].line == line; ++i)
	{
		const ui_gutter_mark* mark = &st->document.marks[i];
		const ld_rectf box = ui_rectf(g->gutter.x, y, g->marks, g->rh);
		const ui_color color = mark->color != 0 ? mark->color : th->text;
		if (mark->icon != 0)
		{
			ui_paint_icon(p, box, mark->icon, UI_FACE_SMALL_ICONS, color);
		}
		else
		{
			const float r = ui_minf(3.0f, g->marks * 0.25f);
			const float cx = box.x + box.width * 0.5f;
			const float cy = box.y + box.height * 0.5f;
			ui_paint_ellipse(p, ui_rectf(cx - r, cy - r, 2.0f * r, 2.0f * r), color);
		}
	}
	ui_color bar = 0;
	for (i = 0; i < cp->shown_count && bar == 0; ++i)
	{
		const ui_text_range* rg = &st->document.ranges[cp->shown[i]];
		if (rg->from.y > (int32_t)line || rg->to.y < (int32_t)line)
		{
			continue;
		}
		if (rg->kind == (uint32_t)UI_RANGE_CHANGED)
		{
			bar = th->changed;
		}
		else if (rg->kind == (uint32_t)UI_RANGE_ADDED)
		{
			bar = th->success;
		}
		else if (rg->kind == (uint32_t)UI_RANGE_REMOVED)
		{
			bar = th->error;
		}
		else if (rg->kind == (uint32_t)UI_RANGE_HUNK)
		{
			bar = th->accent;
		}
	}
	if (bar != 0)
	{
		ui_paint_rect(p, ui_rectf(g->gutter.x + g->gutter.width - 3.0f, y, 3.0f, (float)rows * g->rh), bar);
	}
}

static void code_paint_annotations(code_painter* cp, uint32_t line, uint32_t first, uint32_t count, float y)
{
	ui_paint* p = cp->p;
	ui_ctx* c = cp->c;
	const code_geo* g = cp->g;
	const ui_theme* th = cp->th;
	const ui_code_state* st = cp->st;
	const uint32_t indent = st->document.buffer != NULL ? code_indent(code_line_text(c, st, line), code_tab(st)) : 0;
	float x = g->text.x + g->pad + (float)indent * g->cw - (g->wrap != 0 ? 0.0f : (float)st->scroll.offset.x);
	uint32_t i;
	x = ui_maxf(x, g->text.x + g->pad + 3.0f);
	for (i = 0; i < count; ++i)
	{
		const ui_annotation* a = &st->document.annotations[first + i];
		const float ay = y + (float)i * g->rh;
		ui_paint_rect(p, ui_rectf(g->text.x, ay, g->text.width, g->rh), th->panel);
		ui_paint_rect(p, ui_rectf(g->text.x, ay, 3.0f, g->rh), a->color != 0 ? a->color : th->info);
		(void)ui_paint_text(p, ui_rectf(x, ay, ui_maxf(0.0f, g->text.x + g->text.width - x), g->rh), UI_FACE_SMALL,
		                    a->text, th->text_muted, (uint32_t)UI_JUSTIFY_START, false);
	}
}

/* The lines that show: from the first whose block reaches the viewport to the last that does. */
static void code_shown_lines(const ui_code_state* st, const code_geo* g, uint32_t* first, uint32_t* last)
{
	uint64_t start = 0;
	const uint64_t top = code_top_row(st, g);
	const uint64_t span = g->rh > 0.0f ? (uint64_t)ceilf(g->text.height / g->rh) + 1 : 1;
	uint32_t line = code_line_at_row(st, g, top, &start);
	*first = line;
	while (line + 1 < g->lines)
	{
		start += (uint64_t)code_ann_at(st, line) + code_line_rows(st, g, line);
		if (start > top + span)
		{
			break;
		}
		line += 1;
	}
	*last = line;
}

static void code_painter_begin(code_painter* cp, ui_paint* p, ui_ctx* c, const ui_def* d, ui_code_state* st,
                               const code_geo* g, code_work* k)
{
	const ui_theme* th = c->theme;
	txt_buffer* b = st->document.buffer;
	uint32_t i;
	memset(cp, 0, sizeof *cp);
	cp->p = p;
	cp->c = c;
	cp->d = d;
	cp->st = st;
	cp->g = g;
	cp->k = k;
	cp->th = th;
	cp->focused = ui_ctx_focused(c) && ui_ctx_window_active(c);
	if (b != NULL)
	{
		cp->sel = txt_buffer_selection(b);
		cp->caret = txt_buffer_cursor(b);
		cp->has_sel = txt_buffer_has_selection(b);
	}
	if (cp->focused && b != NULL && st->find_open != 2)
	{
		double next_at = 0.0;
		cp->caret_on = ui_ctrl_caret_blink(c, st->blink, &next_at);
		if (next_at > 0.0)
		{
			ui_paint_want(p, next_at);
		}
	}
	code_shown_lines(st, g, &cp->first_line, &cp->last_line);
	if (st->document.ranges != NULL && st->document.range_count != 0)
	{
		uint32_t* shown = (uint32_t*)dd_arena_array(c->scratch, st->document.range_count, sizeof(uint32_t),
		                                            _Alignof(uint32_t));
		bool matches = false;
		for (i = 0; i < st->document.range_count; ++i)
		{
			const ui_text_range* rg = &st->document.ranges[i];
			matches = matches || rg->kind == (uint32_t)UI_RANGE_MATCH;
			if (shown != NULL && rg->to.y >= (int32_t)cp->first_line && rg->from.y <= (int32_t)cp->last_line)
			{
				shown[cp->shown_count] = i;
				cp->shown_count += 1;
			}
		}
		cp->shown = shown;
		cp->own_matches = !matches;
	}
	else
	{
		cp->own_matches = true;
	}
	cp->query = st->find_open != 0 && d->buffer != 0 ? ui_line_text(&st->find, ui_def_buffer(c, d))
	                                                 : dd_string_make(NULL, 0);
	cp->own_matches = cp->own_matches && cp->query.len != 0 && b != NULL;
}

static void code_paint_lines(code_painter* cp)
{
	ui_paint* p = cp->p;
	ui_ctx* c = cp->c;
	const code_geo* g = cp->g;
	ui_code_state* st = cp->st;
	const double bottom = (double)g->text.y + (double)g->text.height;
	const txt_language lang = code_language(st);
	uint64_t start = 0;
	uint64_t top;
	uint32_t line;
	double y_d;
	uint64_t cookie;
	if (g->lines == 0 || g->rh <= 0.0f)
	{
		return;
	}
	top = code_top_row(st, g);
	line = code_line_at_row(st, g, top, &start);
	if (code_wrap_anchor_valid(st, g))
	{
		st->first_line = line;
		st->first_row = start;
	}
	{
		const double top_sub = (double)st->scroll.offset.y - (double)top * (double)g->rh;
		y_d = (double)g->text.y - ((double)(top - start) * (double)g->rh + top_sub);
	}
	cookie = code_cookie_at(st, line);
	while (line < g->lines && y_d < bottom)
	{
		const uint32_t ann = code_ann_at(st, line);
		const uint32_t rows = code_line_rows(st, g, line);
		txt_block_slice runs;
		size_t run_count = 0;
		dd_string text;
		uint64_t next;
		uint32_t sub;
		if (ann != 0)
		{
			const float ay = (float)y_d;
			ui_paint_part(p, (uint64_t)line * 2 + 2, ui_rectf(g->bounds.x, ay, g->bounds.width, (float)ann * g->rh));
			if (ui_paint_clip_push(p, g->text))
			{
				code_paint_annotations(cp, line, code_ann_before(st, line), ann, ay);
				ui_paint_clip_pop(p);
			}
			y_d += (double)ann * (double)g->rh;
		}
		text = code_line_text(c, st, line);
		runs.p = cp->k->runs;
		runs.len = CODE_RUNS;
		next = txt_highlight_line(lang, st->document.buffer != NULL ? cookie : 0, text, runs, &run_count);
		{
			const float ly = (float)y_d;
			ui_paint_part(p, (uint64_t)line * 2 + 1, ui_rectf(g->bounds.x, ly, g->bounds.width, (float)rows * g->rh));
			if (ui_paint_clip_push(p, g->text))
			{
				for (sub = 0; sub < rows; ++sub)
				{
					const float ry = (float)(y_d + (double)sub * (double)g->rh);
					if (ry < g->text.y + g->text.height && ry + g->rh > g->text.y)
					{
						code_paint_row(cp, line, text, run_count, sub, ry);
					}
				}
				ui_paint_clip_pop(p);
			}
			code_paint_gutter(cp, line, ly, rows);
		}
		if (st->document.buffer == NULL && text.len > st->columns)
		{
			/* Virtual text's widest line is only known as its lines show: the content grows to it. */
			st->columns = text.len > UINT32_MAX ? UINT32_MAX : (uint32_t)text.len;
			ui_ctx_relayout(c);
		}
		y_d += (double)rows * (double)g->rh;
		cookie = next;
		line += 1;
	}
}

/* The minimap: a sample of the rows at a pixel or two each, the band of what shows, and ticks for ranges and marks. */
static void code_paint_map(code_painter* cp)
{
	ui_paint* p = cp->p;
	ui_ctx* c = cp->c;
	const code_geo* g = cp->g;
	ui_code_state* st = cp->st;
	const ui_theme* th = cp->th;
	const ld_rectf map = g->map;
	const txt_language lang = code_language(st);
	const float per_row = g->rows != 0 ? ui_minf(2.0f, map.height / (float)g->rows) : 2.0f;
	const float step = ui_maxf(per_row, 1.0f / code_scale(c));
	const float col_w = ui_maxf(0.0f, map.width - 4.0f) / (float)CODE_MAP_COLUMNS;
	const float used = (float)g->rows * per_row;
	const uint32_t tab = code_tab(st);
	ui_code_cache* cookies = code_cache_of(st);
	const bool rows_known = g->wrap != 0 && code_rows_cache(st, g) != NULL;
	uint32_t budget = CODE_MAP_BUDGET;
	code_cookie_walk walk = {UINT32_MAX, 0};
	uint32_t walk_line = 0;
	uint64_t walk_start = 0;
	/* The line the runs are of, and where its last row began: a long line's rows go on from there. */
	uint32_t read_line = UINT32_MAX;
	size_t run_count = 0;
	size_t from_b = 0;
	uint32_t from_col = 0;
	float y;
	uint32_t i;
	ui_paint_rect(p, map, th->minimap);
	if (g->rows == 0 || g->lines == 0 || !(per_row > 0.0f) || !(map.height > 0.0f))
	{
		return;
	}
	for (y = 0.0f; y < ui_minf(used, map.height); y += step)
	{
		const uint64_t row = (uint64_t)((y + step * 0.5f) / per_row);
		const float ink_h = ui_maxf(step * 0.75f, 1.0f / code_scale(c));
		uint64_t start = 0;
		uint32_t line;
		uint32_t ann;
		uint32_t sub;
		dd_string text;
		size_t b;
		uint32_t col;
		size_t hint = 0;
		uint32_t first;
		uint32_t end_col;
		uint32_t ink_from = 0;
		uint32_t ink_style = 0;
		bool inked = false;
		if (row >= g->rows)
		{
			break;
		}
		if (g->wrap == 0 || rows_known)
		{
			line = code_line_at_row(st, g, row, &start);
		}
		else
		{
			while (walk_line + 1 < g->lines &&
			       row >= walk_start + code_ann_at(st, walk_line) + code_line_rows(st, g, walk_line))
			{
				walk_start += (uint64_t)code_ann_at(st, walk_line) + code_line_rows(st, g, walk_line);
				walk_line += 1;
			}
			line = walk_line;
			start = walk_start;
		}
		ann = code_ann_at(st, line);
		if (row < start + ann)
		{
			continue;
		}
		sub = (uint32_t)(row - start - ann);
		text = code_line_text(c, st, line);
		if (line != read_line)
		{
			/* A line within a comment or a string that began above it is coloured as such where the checkpoints
			   reach. */
			const uint64_t cookie = cookies != NULL ? code_cookie_on(st, cookies, &walk, line, &budget) : 0;
			(void)txt_highlight_line(lang, cookie, text, (txt_block_slice){cp->k->runs, CODE_RUNS}, &run_count);
			read_line = line;
			from_b = 0;
			from_col = 0;
		}
		const code_wrap_row wrapped = code_wrap_find(st, g, line, sub, UINT32_MAX);
		first = wrapped.col0;
		end_col = g->wrap != 0 ? wrapped.col1 : CODE_MAP_COLUMNS;
		while (from_b < text.len)
		{
			const uint32_t width = text.p[from_b] == '\t' ? ui_ctrl_tab_advance(from_col, tab) : 1u;
			if (from_col + width > first)
			{
				break;
			}
			from_col += width;
			from_b = txt_utf8_step(text, from_b);
		}
		col = from_col;
		/* Each run of ink - bytes that are not white, in one style - is one stroke of the map. */
		for (b = from_b; b <= text.len && col <= end_col;)
		{
			const bool more = b < text.len && col < end_col;
			const bool ink = more && text.p[b] != ' ' && text.p[b] != '\t' && col >= first;
			const uint32_t style = ink ? code_style_at((txt_block_slice){cp->k->runs, run_count}, b, &hint) : 0;
			if (inked && (!ink || style != ink_style))
			{
				const float x = map.x + 2.0f + (float)(wrapped.indent + ink_from - first) * col_w;
				const float w = ui_minf((float)(col - ink_from) * col_w, map.x + map.width - 2.0f - x);
				const ui_color ink_color = code_tint(code_style_color(th, ink_style), 0xB0u);
				if (w > 0.0f)
				{
					ui_paint_rect(p, ui_rectf(x, map.y + y, w, ink_h), ink_color);
				}
				inked = false;
			}
			if (!more)
			{
				break;
			}
			if (ink && !inked)
			{
				ink_from = col;
				ink_style = style;
				inked = true;
			}
			col += text.p[b] == '\t' ? ui_ctrl_tab_advance(col, tab) : 1u;
			b = txt_utf8_step(text, b);
		}
	}
	if (g->rh > 0.0f)
	{
		const float band_y = map.y + (float)((double)st->scroll.offset.y / (double)g->rh * (double)per_row);
		const float band_h = ui_maxf(2.0f, g->text.height / g->rh * per_row);
		ui_paint_part(p, code_part_map_view, map);
		ui_paint_rect(p, ui_rectf(map.x, band_y, map.width, band_h), th->minimap_view);
	}
	if ((st->document.ranges != NULL && st->document.range_count != 0) ||
	    (st->document.marks != NULL && st->document.mark_count != 0))
	{
		ui_paint_part(p, code_part_map_ticks, map);
		for (i = 0; st->document.ranges != NULL && i < st->document.range_count; ++i)
		{
			const ui_text_range* rg = &st->document.ranges[i];
			ui_color ink = 0;
			float ty;
			if (rg->kind == (uint32_t)UI_RANGE_ERROR)
			{
				ink = th->error;
			}
			else if (rg->kind == (uint32_t)UI_RANGE_WARNING)
			{
				ink = th->warning;
			}
			else if (rg->kind == (uint32_t)UI_RANGE_MATCH)
			{
				ink = th->find;
			}
			else if (rg->kind == (uint32_t)UI_RANGE_CHANGED)
			{
				ink = th->changed;
			}
			else if (rg->kind == (uint32_t)UI_RANGE_ADDED)
			{
				ink = th->success;
			}
			else if (rg->kind == (uint32_t)UI_RANGE_REMOVED)
			{
				ink = th->error;
			}
			else if (rg->kind == (uint32_t)UI_RANGE_HUNK)
			{
				ink = th->accent;
			}
			if (ink == 0)
			{
				continue;
			}
			ty = map.y +
			     ((float)(rg->from.y > 0 ? rg->from.y : 0) + 0.5f) / (float)g->lines * ui_minf(used, map.height);
			ui_paint_rect(p, ui_rectf(map.x + map.width - 4.0f, ty - 1.0f, 4.0f, 2.0f), ink);
		}
		for (i = 0; st->document.marks != NULL && i < st->document.mark_count; ++i)
		{
			const ui_gutter_mark* mark = &st->document.marks[i];
			const float ty = map.y + ((float)mark->line + 0.5f) / (float)g->lines * ui_minf(used, map.height);
			ui_paint_rect(p, ui_rectf(map.x, ty - 1.0f, 4.0f, 2.0f), mark->color != 0 ? mark->color : th->text);
		}
	}
}

/* The find bar's edit, within the bar. */
static ld_rectf code_find_edit(const code_geo* g)
{
	const ld_rectf f = g->find;
	const float width = ui_maxf(0.0f, ui_minf((float)CODE_FIND_EDIT, f.width - 120.0f));
	return ui_rectf(f.x + 8.0f, f.y + 4.0f, width, ui_maxf(0.0f, f.height - 9.0f));
}

/* Where the find bar's text lies in its edit. */
static ld_rectf code_find_text_box(const ui_ctx* c, const code_geo* g)
{
	const ld_rectf edit = code_find_edit(g);
	const float px = (float)c->theme->metrics.pad_x;
	return ui_rectf(edit.x + px, edit.y, ui_maxf(0.0f, edit.width - 2.0f * px), edit.height);
}

static bool code_location_before(txt_location a, txt_location b)
{
	return a.y < b.y || (a.y == b.y && a.x < b.x);
}

/* The matches of query that begin at or after from and before to, up to cap. Each line is scanned from its start, as
   the whole count scans it, so that the two agree where matches could overlap. */
static uint32_t code_count_matches(const txt_buffer* b, dd_string query, txt_location from, txt_location to,
                                   uint32_t cap)
{
	const size_t lines = txt_buffer_line_count(b);
	uint32_t total = 0;
	size_t l = from.y > 0 ? (size_t)from.y : 0;
	for (; l < lines && (to.y < 0 || l <= (size_t)to.y) && total < cap; ++l)
	{
		const dd_string text = txt_buffer_line(b, l);
		size_t from_x = 0;
		size_t at = 0;
		while (total < cap && code_find_in(text, query, from_x, &at))
		{
			const txt_location here = {(int32_t)at, (int32_t)l};
			if (code_location_before(here, to) || to.y < 0)
			{
				if (!code_location_before(here, from))
				{
					total += 1;
				}
			}
			else
			{
				break;
			}
			from_x = at + query.len;
		}
	}
	return total;
}

/* The matches the find bar has, and the current one's number among them (0: none is current). The total is counted
   once per buffer revision and query; the current one's number moves with the selection by counting the matches
   between where it was and where it is. */
static uint32_t code_match_count(ui_code_state* st, dd_string query, uint32_t* current)
{
	enum
	{
		MOST = 100000
	};
	uint32_t total = 0;
	uint32_t i;
	bool bound = false;
	*current = 0;
	for (i = 0; st->document.ranges != NULL && i < st->document.range_count; ++i)
	{
		if (st->document.ranges[i].kind == (uint32_t)UI_RANGE_MATCH)
		{
			bound = true;
			total += 1;
			if (st->match == i + 1)
			{
				*current = total;
			}
		}
	}
	if (!bound && st->document.buffer != NULL && query.len != 0)
	{
		const txt_buffer* b = st->document.buffer;
		const txt_selection sel = txt_buffer_selection(b);
		const uint64_t key = code_match_cache_key(b, query);
		const txt_location end = {0, -1};
		const txt_location at = sel.start;
		if (st->match_known == 0 || st->match_key != key)
		{
			st->match_total = code_count_matches(b, query, (txt_location){0, 0}, end, MOST);
			st->match_before = 0;
			st->match_at = (txt_location){0, 0};
			st->match_key = key;
			st->match_known = 1;
		}
		if (code_location_before(at, st->match_at))
		{
			const uint32_t back = code_count_matches(b, query, at, st->match_at, MOST);
			st->match_before = back < st->match_before ? st->match_before - back : 0;
		}
		else
		{
			st->match_before += code_count_matches(b, query, st->match_at, at, MOST);
		}
		st->match_at = at;
		total = st->match_total;
		if (sel.start.y == sel.end.y && sel.end.x >= sel.start.x && (size_t)(sel.end.x - sel.start.x) == query.len &&
		    code_count_matches(b, query, at, (txt_location){at.x + 1, at.y}, 1) == 1 && st->match_before < total)
		{
			*current = st->match_before + 1;
		}
	}
	return total;
}
static void code_paint_find(code_painter* cp)
{
	ui_paint* p = cp->p;
	ui_ctx* c = cp->c;
	const code_geo* g = cp->g;
	const ui_theme* th = cp->th;
	ui_code_state* st = cp->st;
	const dd_slice_u8 buffer = ui_def_buffer(c, cp->d);
	const ld_rectf f = g->find;
	const ld_rectf edit = code_find_edit(g);
	const ld_rectf box = code_find_text_box(c, g);
	const bool keys = st->find_open == 2 && ui_ctx_focused(c);
	const dd_string text = ui_line_text(&st->find, buffer);
	static const uint8_t cue[] = {'F', 'i', 'n', 'd'};
	uint8_t words[48];
	ld_string_buf count = ld_string_buf_make(dd_slice_u8_make(words, sizeof words));
	uint32_t current = 0;
	uint32_t total;
	ui_paint_rect(p, f, th->panel);
	ui_paint_rect(p, ui_rectf(f.x, f.y + f.height - 1.0f, f.width, 1.0f), th->divider);
	ui_paint_round(p, edit, 0.0f, th->edit);
	ui_paint_border(p, edit, (float)th->metrics.border, 0.0f, keys ? th->accent : th->border);
	if (keys)
	{
		ui_line_paint(p, &st->find, buffer, box, UI_FACE_BODY, 0, th->edit_text, dd_string_make(cue, sizeof cue));
	}
	else
	{
		(void)ui_paint_text(p, box, UI_FACE_BODY, text.len != 0 ? text : dd_string_make(cue, sizeof cue),
		                    text.len != 0 ? th->edit_text : th->placeholder, (uint32_t)UI_JUSTIFY_START, false);
	}
	if (text.len == 0)
	{
		return;
	}
	total = code_match_count(st, text, &current);
	if (total == 0)
	{
		ld_string_buf_add(&count, dd_string_cstr("No results"));
	}
	else
	{
		if (current != 0)
		{
			ld_string_buf_add_u64(&count, current);
			ld_string_buf_add(&count, dd_string_cstr(" of "));
		}
		ld_string_buf_add_u64(&count, total);
		if (current == 0)
		{
			ld_string_buf_add(&count, dd_string_cstr(total == 1 ? " match" : " matches"));
		}
	}
	{
		const float x = edit.x + edit.width + 8.0f;
		(void)ui_paint_text(p, ui_rectf(x, f.y, ui_maxf(0.0f, f.x + f.width - x - 8.0f), f.height), UI_FACE_SMALL,
		                    ld_string_buf_text(&count), th->text_muted, (uint32_t)UI_JUSTIFY_START, false);
	}
}

static void code_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_code_state* st = (ui_code_state*)state;
	const ui_theme* th = c->theme;
	code_geo g;
	code_work k;
	code_painter cp;
	bool work;
	code_geometry(c, d, st, st->control.bounds, false, &g);
	ui_paint_rect(p, g.bars, th->code[TXT_STYLE_NORMAL_BKGND]);
	if (g.gutter.width > 0.0f)
	{
		ui_paint_rect(p, g.gutter, th->gutter);
	}
	work = code_work_make(c, code_row_columns(st, &g), &k);
	code_painter_begin(&cp, p, c, d, st, &g, &k);
	if (work)
	{
		code_paint_lines(&cp);
		if (g.map.width > 0.0f)
		{
			ui_paint_part(p, code_part_map, g.map);
			code_paint_map(&cp);
		}
	}
	ui_paint_part(p, code_part_bars, g.bars);
	ui_scroller_paint(p, &st->scroll, g.bars);
	if (g.find.height > 0.0f)
	{
		ui_paint_part(p, code_part_find, g.find);
		code_paint_find(&cp);
	}
}

/* ---- Places --------------------------------------------------------------------------------------------------- */

typedef enum code_hit_kind
{
	CODE_HIT_NONE = 0,
	CODE_HIT_TEXT,
	CODE_HIT_GUTTER,
	CODE_HIT_ANNOTATION,
	CODE_HIT_MAP,
	CODE_HIT_FIND,
	CODE_HIT_BARS
} code_hit_kind;

/* What lies at a point of the view. */
typedef struct code_hit
{
	code_hit_kind kind;
	uint32_t line;
	uint32_t index;     /* an annotation's, among the document's */
	txt_location at;    /* the place in the text nearest the point, on the row it is level with */
	txt_location glyph; /* the cell under the pointer, rather than the nearest caret stop */
} code_hit;

static txt_location code_place_at(const ui_code_state* st, const code_geo* g, uint32_t line, uint32_t sub, float x,
                                  bool nearest)
{
	const float fx = g->cw > 0.0f
	                     ? (x - g->text.x - g->pad + (g->wrap != 0 ? 0.0f : (float)st->scroll.offset.x)) / g->cw
	                     : 0.0f;
	const code_wrap_row row = code_wrap_find(st, g, line, sub, UINT32_MAX);
	if (!nearest && (fx < (float)row.indent || (g->wrap != 0 && fx >= (float)(row.indent + row.col1 - row.col0))))
	{
		return code_loc(-1, (int32_t)line);
	}
	uint32_t col = fx > 0.0f ? (uint32_t)(fx + (nearest ? 0.5f : 0.0f)) : 0;
	if (g->wrap != 0)
	{
		/* Past a row that white space ends lies the place before it: the one after is the next row's first. */
		const uint32_t end = row.white ? row.col1 - 1 : row.col1;
		col = row.col0 + (col > row.indent ? col - row.indent : 0);
		col = col < end ? col : end;
	}
	if (st->document.buffer == NULL)
	{
		return code_loc(0, (int32_t)line);
	}
	return code_loc(txt_buffer_calc_offset_approx(st->document.buffer, (int32_t)line,
	                                              col > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)col),
	                (int32_t)line);
}

/* What lies at pt. With clamp, a point outside the text is taken to its nearest row: a drag's. */
static code_hit code_hit_test(const ui_code_state* st, const code_geo* g, ld_pointf pt, bool clamp)
{
	code_hit h;
	uint64_t row;
	uint64_t start = 0;
	uint32_t ann;
	uint64_t within;
	uint32_t rows;
	memset(&h, 0, sizeof h);
	h.glyph = code_loc(-1, -1);
	if (!clamp)
	{
		if (g->find.height > 0.0f && ld_rectf_contains(g->find, pt))
		{
			h.kind = CODE_HIT_FIND;
			return h;
		}
		if (g->map.width > 0.0f && ld_rectf_contains(g->map, pt))
		{
			h.kind = CODE_HIT_MAP;
			return h;
		}
		if (ld_rectf_contains(g->bars, pt) && !ld_rectf_contains(g->text, pt))
		{
			h.kind = CODE_HIT_BARS;
			return h;
		}
		if (pt.y < g->text.y)
		{
			return h;
		}
	}
	h.kind = !clamp && pt.x < g->text.x ? CODE_HIT_GUTTER : CODE_HIT_TEXT;
	if (g->lines == 0 || g->rh <= 0.0f)
	{
		return h;
	}
	{
		const double dy = (double)pt.y - (double)g->text.y + (double)st->scroll.offset.y;
		row = dy > 0.0 ? (uint64_t)(dy / (double)g->rh) : 0;
	}
	if (row >= g->rows)
	{
		const uint32_t last = g->lines - 1;
		h.line = last;
		h.at = code_loc(st->document.buffer != NULL ? (int32_t)txt_buffer_line(st->document.buffer, last).len : 0,
		                (int32_t)last);
		return h;
	}
	h.line = code_line_at_row(st, g, row, &start);
	ann = code_ann_at(st, h.line);
	within = row - start;
	if (within < ann)
	{
		if (!clamp)
		{
			h.kind = CODE_HIT_ANNOTATION;
			h.index = code_ann_before(st, h.line) + (uint32_t)within;
			return h;
		}
		within = ann;
	}
	rows = code_line_rows(st, g, h.line);
	const uint32_t sub = within - ann < rows ? (uint32_t)(within - ann) : rows - 1;
	h.at = code_place_at(st, g, h.line, sub, pt.x, true);
	if (!clamp && h.kind == CODE_HIT_TEXT && (st->document.flags & UI_DOC_QUERY_LINKS) != 0)
	{
		h.glyph = code_place_at(st, g, h.line, sub, pt.x, false);
	}
	return h;
}

/* The caret's cell at a place, in the view's dips, using row-relative y math. */
static ld_rectf code_caret_view(const ui_code_state* st, const code_geo* g, txt_location at)
{
	const uint32_t line = at.y > 0 ? (uint32_t)at.y : 0;
	const uint32_t col = code_col_of(st, at);
	const code_wrap_row wrapped = code_wrap_find(st, g, line, UINT32_MAX, col);
	const uint32_t x_col = wrapped.indent + col - wrapped.col0;
	const uint64_t row = code_block_start(st, g, line) + code_ann_at(st, line) + wrapped.index;
	return ui_rectf(g->text.x + g->pad + (float)x_col * g->cw - (g->wrap != 0 ? 0.0f : (float)st->scroll.offset.x),
	                code_row_view_y(st, g, row), g->cw, g->rh);
}

/* The caret's cell - or virtual text's line - in the view's dips. */
static ld_rectf code_cursor_view(const ui_code_state* st, const code_geo* g)
{
	if (st->document.buffer == NULL)
	{
		const uint32_t line = st->virtual_line < g->lines ? (uint32_t)st->virtual_line : 0;
		const uint64_t row = code_block_start(st, g, line) + code_ann_at(st, line);
		return ui_rectf(g->text.x - (g->wrap != 0 ? 0.0f : (float)st->scroll.offset.x), code_row_view_y(st, g, row),
		                g->cw, g->rh);
	}
	return code_caret_view(st, g, txt_buffer_cursor(st->document.buffer));
}

/* The caret's cell at a place, in the content's dips: its top in *top, which a float cannot hold precisely. */
static ld_rectf code_caret_content(const ui_code_state* st, const code_geo* g, txt_location at, double* top)
{
	const uint32_t line = at.y > 0 ? (uint32_t)at.y : 0;
	const uint32_t col = code_col_of(st, at);
	const code_wrap_row wrapped = code_wrap_find(st, g, line, UINT32_MAX, col);
	const uint32_t x_col = wrapped.indent + col - wrapped.col0;
	const uint64_t row = code_block_start(st, g, line) + code_ann_at(st, line) + wrapped.index;
	*top = (double)row * (double)g->rh;
	return ui_rectf(g->pad + (float)x_col * g->cw, 0.0f, g->cw, g->rh);
}

/* The caret's cell - or virtual text's line - in the content's dips, its top in *top. */
static ld_rectf code_cursor_content(const ui_code_state* st, const code_geo* g, double* top)
{
	if (st->document.buffer == NULL)
	{
		const uint32_t line = st->virtual_line < g->lines ? (uint32_t)st->virtual_line : 0;
		const uint64_t row = code_block_start(st, g, line) + code_ann_at(st, line);
		*top = (double)row * (double)g->rh;
		return ui_rectf(0.0f, 0.0f, g->cw, g->rh);
	}
	return code_caret_content(st, g, txt_buffer_cursor(st->document.buffer), top);
}

static void code_reveal_cursor(ui_ctx* c, ui_code_state* st, const code_geo* g)
{
	double top = 0.0;
	ld_rectf r = code_cursor_content(st, g, &top);
	r.x = ui_maxf(0.0f, r.x - 2.0f * g->cw);
	r.width += 4.0f * g->cw;
	if (ui_scroller_reveal_at(&st->scroll, (ui_scroll_point){(double)r.x, top}, ui_sizef(r.width, r.height)))
	{
		ui_ctx_dirty(c);
	}
}

/* The first line that shows. */
static uint32_t code_first_shown(const ui_code_state* st, const code_geo* g)
{
	uint64_t start = 0;
	return code_line_at_row(st, g, code_top_row(st, g), &start);
}

/* The view hears UI_EV_VIEW where the first line that shows is no longer before. */
static void code_view_moved(ui_input_ctx* ic, ui_code_state* st, const code_geo* g, uint32_t before)
{
	uint64_t start = 0;
	const uint32_t now = code_line_at_row(st, g, code_top_row(st, g), &start);
	ui_ctx_dirty(ui_input_base(ic));
	if (now != before)
	{
		st->first_line = now;
		st->first_row = start;
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, (uint64_t)now + 1);
	}
	else if (code_wrap_anchor_valid(st, g))
	{
		st->first_row = start;
	}
}

/* The range of a kind at a place, by index, or UINT32_MAX. */
static uint32_t code_range_at(const ui_code_state* st, txt_location at, uint32_t kind)
{
	uint32_t i;
	for (i = 0; st->document.ranges != NULL && i < st->document.range_count; ++i)
	{
		const ui_text_range* rg = &st->document.ranges[i];
		if (code_loc_less(at, rg->from))
		{
			break;
		}
		if ((kind == 0 ? rg->kind != (uint32_t)UI_RANGE_MATCH : rg->kind == kind) && code_loc_less(at, rg->to))
		{
			return i;
		}
	}
	return UINT32_MAX;
}

/* ---- What the view hears -------------------------------------------------------------------------------------- */

static void code_emit_select(ui_input_ctx* ic, const ui_code_state* st)
{
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_SELECT;
	if (st->document.buffer != NULL)
	{
		const txt_location caret = txt_buffer_cursor(st->document.buffer);
		e.item = (uint64_t)(caret.y > 0 ? caret.y : 0) + 1;
		e.in.selection.focus = code_pack(caret);
		e.in.selection.anchor = code_pack(txt_buffer_anchor(st->document.buffer));
		e.in.selection.count = txt_buffer_has_selection(st->document.buffer) ? 1u : 0u;
	}
	else
	{
		e.item = st->virtual_line + 1;
		e.in.selection.focus = st->virtual_line << 32;
		e.in.selection.anchor = e.in.selection.focus;
	}
	(void)ui_emit_event(ic, &e);
}

static void code_emit_context(ui_input_ctx* ic, const ui_code_state* st, uint64_t line, ld_pointf at)
{
	ui_event e;
	(void)st;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_CONTEXT;
	e.item = line + 1;
	e.in.point = at;
	(void)ui_emit_event(ic, &e);
}

/* A link range followed: the view hears its value, and its text where it lies on one line. */
static void code_follow(ui_input_ctx* ic, const ui_code_state* st, uint32_t index)
{
	const ui_text_range* rg = &st->document.ranges[index];
	dd_string text = dd_string_make(NULL, 0);
	if (st->document.buffer != NULL && rg->from.y == rg->to.y && rg->from.y >= 0 &&
	    (size_t)rg->from.y < txt_buffer_line_count(st->document.buffer))
	{
		const dd_string line = txt_buffer_line(st->document.buffer, (size_t)rg->from.y);
		const size_t from = rg->from.x > 0 ? (size_t)rg->from.x : 0;
		const size_t to = rg->to.x > 0 ? (size_t)rg->to.x : 0;
		if (from <= to && to <= line.len)
		{
			text = ld_string_sub(line, from, to - from);
		}
	}
	(void)ui_emit_text(ic, (uint16_t)UI_EV_LINK, rg->value, text);
}

static bool code_link_at(ui_ctx* c, ui_code_state* st, txt_location at, txt_selection* span, bool* passive)
{
	const uint32_t flags = UI_DOC_NAVIGATE | UI_DOC_QUERY_LINKS;
	txt_buffer* b = st->document.buffer;
	if (passive != NULL)
	{
		*passive = false;
	}
	if ((st->document.flags & flags) != flags || b == NULL || at.y < 0 || at.x < 0 ||
	    (size_t)at.y >= txt_buffer_line_count(b))
	{
		return false;
	}
	const dd_string line = txt_buffer_line(b, (size_t)at.y);
	if ((size_t)at.x >= line.len)
	{
		return false;
	}
	const dd_arena_mark mark = dd_arena_save(c->scratch);
	const size_t needed = txt_blocks_for_line(line.len);
	const size_t capacity = needed < CODE_RUNS ? needed : CODE_RUNS;
	txt_block* runs = dd_arena_array(c->scratch, capacity, sizeof *runs, _Alignof(txt_block));
	if (runs == NULL)
	{
		dd_arena_restore(c->scratch, mark);
		return false;
	}
	size_t count = 0;
	uint32_t style = TXT_STYLE_NORMAL_TEXT;
	(void)txt_highlight_line(code_language(st), code_cookie_at(st, (uint32_t)at.y), line,
	                         (txt_block_slice){runs, capacity}, &count);
	/* An unrecorded run could change the syntax style past the last stored run. */
	const bool styled = capacity == needed || count < capacity || (size_t)at.x <= runs[count - 1].pos;
	for (size_t i = 0; i < count && runs[i].pos <= (size_t)at.x; ++i)
	{
		style = (uint32_t)runs[i].style;
	}
	dd_arena_restore(c->scratch, mark);
	return styled && ui_query_code_link(c, at, style, span, passive) && span->start.y == at.y && span->end.y == at.y &&
	       span->start.x >= 0 && span->start.x <= at.x && span->end.x > at.x && (size_t)span->end.x <= line.len;
}

static void code_link_hover(ui_input_ctx* ic, ui_code_state* st, txt_selection link, bool passive)
{
	const txt_selection old = st->queried_link;
	const uint8_t old_passive = st->link_passive;
	const uint8_t next_passive = link.end.x > link.start.x && passive ? 1u : 0u;
	if (old.start.x != link.start.x || old.start.y != link.start.y || old.end.x != link.end.x ||
	    old.end.y != link.end.y || old_passive != next_passive)
	{
		const bool was_lit = old.end.x > old.start.x && old_passive == 0;
		const bool now_lit = link.end.x > link.start.x && next_passive == 0;
		st->queried_link = link;
		st->link_passive = next_passive;
		if (was_lit || now_lit)
		{
			ui_ctx_dirty(ui_input_base(ic));
		}
		(void)ui_emit_value(ic, UI_EV_CODE_LINK_HOVER, 0, link.end.x > link.start.x ? 1 : 0);
	}
}

static bool code_follow_queried(ui_input_ctx* ic, ui_code_state* st, txt_location at)
{
	txt_selection span;
	if (!code_link_at(ui_input_base(ic), st, at, &span, NULL))
	{
		return false;
	}
	txt_buffer* b = st->document.buffer;
	const dd_string line = txt_buffer_line(b, (size_t)at.y);
	txt_buffer_set_cursor(b, at);
	(void)ui_emit_text(ic, UI_EV_LINK, 0,
	                   ld_string_sub(line, (size_t)span.start.x, (size_t)(span.end.x - span.start.x)));
	code_link_hover(ic, st, (txt_selection){0}, false);
	return true;
}

/* Where the IME composes: the caret's cell. */
static void code_place_ime(ui_input_ctx* ic, const ui_code_state* st, const code_geo* g)
{
	if (st->document.buffer != NULL)
	{
		ui_input_ime(ic, code_cursor_view(st, g));
	}
}

/* The caret or the selection moved: it shows, steadily, and the view hears it. */
static void code_moved(ui_input_ctx* ic, ui_code_state* st, const code_geo* g, bool vertical)
{
	ui_ctx* c = ui_input_base(ic);
	if (!vertical)
	{
		st->preferred_x = 0.0f;
	}
	st->blink = c->now;
	code_reveal_cursor(c, st, g);
	code_place_ime(ic, st, g);
	ui_ctx_dirty(c);
	code_emit_select(ic, st);
}

/* The document was edited from line from on, from revision before; one_line: the edit put in no line break. */
static void code_edited(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, uint64_t before, uint32_t from,
                        bool one_line)
{
	ui_ctx* c = ui_input_base(ic);
	code_geo g;
	code_checkpoint_edit(st, before, from, one_line);
	code_geometry(c, d, st, st->control.bounds, true, &g);
	st->preferred_x = 0.0f;
	st->blink = c->now;
	code_reveal_cursor(c, st, &g);
	code_place_ime(ic, st, &g);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	(void)ui_emit_text(ic, (uint16_t)UI_EV_CHANGE, (uint64_t)from + 1, dd_string_make(NULL, 0));
	code_emit_select(ic, st);
}

/* The line an edit of the selection, or at the caret, begins on. */
static uint32_t code_edit_line(const txt_buffer* b, bool back)
{
	const txt_selection sel = txt_buffer_selection(b);
	const txt_location caret = txt_buffer_cursor(b);
	int32_t y = sel.start.y < caret.y ? sel.start.y : caret.y;
	if (back && !txt_buffer_has_selection(b) && caret.x == 0 && y > 0)
	{
		y -= 1;
	}
	return y > 0 ? (uint32_t)y : 0;
}

/* text without the carriage returns a line break may carry, in the scratch arena: what goes into the buffer. */
static dd_string code_without_cr(ui_ctx* c, dd_string text)
{
	size_t n = 0;
	size_t i;
	uint8_t* out;
	for (i = 0; i < text.len; ++i)
	{
		n += text.p[i] != '\r' ? 1u : 0u;
	}
	if (n == text.len)
	{
		return text;
	}
	out = (uint8_t*)dd_arena_alloc_uninit(c->scratch, n != 0 ? n : 1, 1);
	if (out == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	n = 0;
	for (i = 0; i < text.len; ++i)
	{
		if (text.p[i] != '\r')
		{
			out[n] = text.p[i];
			n += 1;
		}
	}
	return dd_string_make(out, n);
}

/* Replaces the selection with text, as one step of the undo history. */
static void code_insert(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, dd_string text)
{
	txt_buffer* b = st->document.buffer;
	const dd_string clean = code_without_cr(ui_input_base(ic), text);
	const uint32_t from = code_edit_line(b, false);
	const uint64_t before = txt_buffer_revision(b);
	if (clean.len != 0 && txt_buffer_edit_paste(b, clean) == DD_OK)
	{
		code_edited(ic, d, st, before, from, memchr(clean.p, '\n', clean.len) == NULL);
	}
}

/* ---- The IME -------------------------------------------------------------------------------------------------- */

/* Takes the IME's provisional text out again - the history's last step, where nothing has edited since. */
static void code_compose_drop(ui_code_state* st)
{
	txt_buffer* b = st->document.buffer;
	if (st->composing != 0 && b != NULL && txt_buffer_revision(b) == st->compose_revision && txt_buffer_can_undo(b))
	{
		const uint64_t before = txt_buffer_revision(b);
		txt_location end = st->compose_at;
		if (txt_buffer_undo(b, &end) == DD_OK)
		{
			txt_selection restored;
			restored.start = st->compose_at;
			restored.end = end;
			txt_buffer_select(b, restored);
			code_checkpoint_edit(st, before, st->compose_at.y > 0 ? (uint32_t)st->compose_at.y : 0u,
			                     st->cache != NULL && st->cache->compose_one_line);
		}
	}
	st->composing = 0;
	st->compose_len = 0;
}

static bool code_compose(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, const code_geo* g, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	txt_group group;
	txt_selection sel;
	txt_selection replaced;
	txt_location at;
	dd_string text;
	uint64_t before;
	(void)d;
	if (!code_editable(c, st))
	{
		return false;
	}
	code_compose_drop(st);
	if (in->text.len == 0)
	{
		ui_ctx_dirty(c);
		return true;
	}
	text = code_without_cr(c, in->text);
	before = txt_buffer_revision(b);
	sel = txt_buffer_selection(b);
	at = sel.start;
	replaced = sel;
	if (text.len == 0 || txt_group_begin(b, &group) != DD_OK)
	{
		return true;
	}
	if (txt_buffer_replace_text(&group, sel, text, &replaced) != DD_OK)
	{
		txt_group_end(&group);
		return true;
	}
	txt_group_end(&group);
	{
		const size_t raw_caret = in->value >= 0 && (uint64_t)in->value <= (uint64_t)in->text.len ? (size_t)in->value
		                                                                                         : in->text.len;
		size_t mapped = 0;
		size_t i;
		txt_location caret_loc = at;
		for (i = 0; i < raw_caret; ++i)
		{
			if (in->text.p[i] != '\r')
			{
				mapped += 1;
			}
		}
		if (mapped > text.len)
		{
			mapped = text.len;
		}
		for (i = 0; i < mapped; ++i)
		{
			if (text.p[i] == '\n')
			{
				caret_loc.y += 1;
				caret_loc.x = 0;
			}
			else
			{
				caret_loc.x += 1;
			}
		}
		txt_buffer_move_to(b, caret_loc, false);
	}
	{
		const bool one_line = text.len == 0 || memchr(text.p, '\n', text.len) == NULL;
		code_checkpoint_edit(st, before, at.y > 0 ? (uint32_t)at.y : 0u, one_line);
		if (st->cache != NULL)
		{
			st->cache->compose_one_line = one_line;
		}
	}
	st->composing = 1;
	st->compose_at = at;
	st->compose_len = text.len > UINT32_MAX ? UINT32_MAX : (uint32_t)text.len;
	st->compose_revision = txt_buffer_revision(b);
	code_place_ime(ic, st, g);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	return true;
}

/* ---- Find ----------------------------------------------------------------------------------------------------- */

/* The last occurrence of query in text that starts before limit; false where none. */
static bool code_find_last(dd_string text, dd_string query, size_t limit, size_t* at)
{
	size_t from = 0;
	size_t found = 0;
	bool any = false;
	while (code_find_in(text, query, from, &found) && found < limit)
	{
		*at = found;
		any = true;
		from = found + 1;
	}
	return any;
}

/* The next occurrence of query from a place, forwards or backwards, wrapping round the document. */
static bool code_search(const txt_buffer* b, dd_string query, txt_location from, bool backwards, txt_selection* out)
{
	const size_t lines = txt_buffer_line_count(b);
	size_t n;
	if (lines == 0 || query.len == 0)
	{
		return false;
	}
	for (n = 0; n <= lines; ++n)
	{
		const size_t y = backwards ? ((size_t)from.y + lines * 2 - n) % lines : ((size_t)from.y + n) % lines;
		const dd_string text = txt_buffer_line(b, y);
		size_t at = 0;
		bool found;
		if (!backwards)
		{
			found = code_find_in(text, query, n == 0 ? (size_t)from.x : 0, &at) && (n != lines || at < (size_t)from.x);
		}
		else
		{
			found = code_find_last(text, query, n == 0 ? (size_t)from.x : text.len + 1, &at) &&
			        (n != lines || at >= (size_t)from.x);
		}
		if (found)
		{
			out->start = code_loc((int32_t)at, (int32_t)y);
			out->end = code_loc((int32_t)(at + query.len), (int32_t)y);
			return true;
		}
	}
	return false;
}

static bool code_has_matches(const ui_code_state* st)
{
	uint32_t i;
	for (i = 0; st->document.ranges != NULL && i < st->document.range_count; ++i)
	{
		if (st->document.ranges[i].kind == (uint32_t)UI_RANGE_MATCH)
		{
			return true;
		}
	}
	return false;
}

/* Moves to the find's next match - or its previous one, or the first at or after the caret where from_start says - as
   the bound matches have them, or as the editor finds the find bar's text itself. */
static void code_find_step(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, bool backwards, bool from_start)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	code_geo g;
	txt_location from;
	bool found = false;
	if (b == NULL)
	{
		return;
	}
	{
		const txt_selection sel = txt_buffer_selection(b);
		from = backwards || from_start ? sel.start : sel.end;
	}
	if (code_has_matches(st))
	{
		const uint32_t n = st->document.range_count;
		uint32_t pick = UINT32_MAX;
		uint32_t i;
		for (i = 0; i < n; ++i)
		{
			const uint32_t at = backwards ? n - 1 - i : i;
			const ui_text_range* rg = &st->document.ranges[at];
			if (rg->kind != (uint32_t)UI_RANGE_MATCH)
			{
				continue;
			}
			if (backwards ? code_loc_less(rg->from, from) : !code_loc_less(rg->from, from))
			{
				pick = at;
				break;
			}
		}
		for (i = 0; pick == UINT32_MAX && i < n; ++i)
		{
			const uint32_t at = backwards ? n - 1 - i : i;
			if (st->document.ranges[at].kind == (uint32_t)UI_RANGE_MATCH)
			{
				pick = at;
			}
		}
		if (pick != UINT32_MAX)
		{
			txt_selection sel;
			sel.start = st->document.ranges[pick].from;
			sel.end = st->document.ranges[pick].to;
			txt_buffer_select(b, sel);
			st->match = pick + 1;
			found = true;
		}
	}
	else if (d->buffer != 0)
	{
		txt_selection sel;
		const dd_string query = ui_line_text(&st->find, ui_def_buffer(c, d));
		if (code_search(b, query, from, backwards, &sel))
		{
			txt_buffer_select(b, sel);
			st->match = 0;
			found = true;
		}
	}
	if (found)
	{
		code_geometry(c, d, st, st->control.bounds, true, &g);
		code_moved(ic, st, &g, false);
	}
	ui_ctx_dirty(c);
}

/* Opens the find bar with the keyboard, its text all selected - the selection's, where it is on one line. */
static void code_find_open(ui_input_ctx* ic, const ui_def* d, ui_code_state* st)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	const dd_slice_u8 buffer = ui_def_buffer(c, d);
	if (b != NULL && txt_buffer_has_selection(b))
	{
		const txt_selection sel = txt_buffer_selection(b);
		if (sel.start.y == sel.end.y)
		{
			const dd_string line = txt_buffer_line(b, (size_t)sel.start.y);
			const dd_string seed = ld_string_sub(line, (size_t)sel.start.x, (size_t)(sel.end.x - sel.start.x));
			const dd_string copy = dd_arena_string(c->scratch, seed);
			if (copy.len == seed.len)
			{
				ui_line_set(&st->find, buffer, dd_slice_u8_make(NULL, 0), copy);
				code_find_sync_hash(st, buffer);
				(void)ui_emit_text(ic, (uint16_t)UI_EV_CHANGE, 0, ui_line_text(&st->find, buffer));
			}
		}
	}
	st->find_open = 2;
	st->find.anchor = 0;
	st->find.caret = st->find.len;
	st->find.blink = c->now;
	ui_input_focus(ic);
	{
		code_geo g;
		code_geometry(c, d, st, st->control.bounds, true, &g);
		ui_line_ime(ic, &st->find, buffer, code_find_text_box(c, &g), UI_FACE_BODY, 0);
	}
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

/* What the find bar's editor did. */
static bool code_find_after(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, uint32_t did)
{
	ui_ctx* c = ui_input_base(ic);
	if ((did & (uint32_t)UI_LINE_CHANGED) != 0)
	{
		const dd_slice_u8 buffer = ui_def_buffer(c, d);
		const dd_string text = ui_line_text(&st->find, buffer);
		code_find_sync_hash(st, buffer);
		st->match = 0;
		(void)ui_emit_text(ic, (uint16_t)UI_EV_CHANGE, 0, text);
		if (text.len != 0)
		{
			code_find_step(ic, d, st, false, true);
		}
	}
	if ((did & ((uint32_t)UI_LINE_CHANGED | (uint32_t)UI_LINE_MOVED)) != 0)
	{
		st->find.blink = c->now;
		ui_ctx_dirty(c);
	}
	if ((did & (uint32_t)UI_LINE_CANCEL) != 0)
	{
		st->find_open = 0;
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
	}
	return (did & (uint32_t)UI_LINE_TAKEN) != 0;
}

/* ---- Completion ----------------------------------------------------------------------------------------------- */

/* Where the word before the caret begins. */
static int32_t code_word_start(const txt_buffer* b)
{
	const txt_location caret = txt_buffer_cursor(b);
	const dd_string line = txt_buffer_line(b, (size_t)caret.y);
	size_t x = (size_t)caret.x < line.len ? (size_t)caret.x : line.len;
	while (x > 0 && code_word_byte(line.p[x - 1]))
	{
		x -= 1;
	}
	return (int32_t)x;
}

static void code_completion_close(ui_ctx* c, ui_code_state* st)
{
	if (st->completion != 0)
	{
		st->completion = 0;
		if (ui_popup_is_open(c))
		{
			ui_popup_close(c);
		}
	}
}

/* Asks what the word before the caret may complete to, and lists the answer below the caret. */
static void code_complete(ui_input_ctx* ic, ui_code_state* st, const code_geo* g)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	const txt_location caret = txt_buffer_cursor(b);
	const int32_t start = code_word_start(b);
	const dd_string line = txt_buffer_line(b, (size_t)caret.y);
	ui_event q;
	const ui_reply* answer = NULL;
	size_t count;
	size_t i;
	ld_rectf anchor;
	memset(&q, 0, sizeof q);
	q.type = (uint16_t)UI_Q_COMPLETIONS;
	q.item = (uint64_t)caret.y + 1;
	q.in.text = ld_string_sub(line, (size_t)start, (size_t)(caret.x - start));
	if (ui_popup_is_open(c))
	{
		ui_popup_close(c);
	}
	st->completion = 0;
	if (ui_query(c, &q, &answer) != UI_ANSWERED || answer == NULL)
	{
		return;
	}
	count = ui_answer_choices(answer);
	if (count == 0)
	{
		return;
	}
	anchor = code_caret_view(st, g, code_loc(start, caret.y));
	if (ui_popup_list(ic, anchor, 1) != DD_OK)
	{
		return;
	}
	for (i = 0; i < count; ++i)
	{
		const ui_choice choice = ui_answer_choice(answer, i);
		if (ui_popup_add(ic, &choice) != DD_OK)
		{
			break;
		}
	}
	st->completion = 1;
}

static void code_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                       const ui_choice* choice)
{
	ui_ctx* c = ui_input_base(ic);
	ui_code_state* st = (ui_code_state*)state;
	txt_buffer* b = st->document.buffer;
	if (news == (uint32_t)UI_POPUP_HOT)
	{
		st->completion = row + 1;
		return;
	}
	st->completion = 0;
	if (news != (uint32_t)UI_POPUP_CHOSEN || choice == NULL || b == NULL || !code_editable(c, st))
	{
		return;
	}
	{
		const txt_location caret = txt_buffer_cursor(b);
		txt_selection word;
		word.start = code_loc(code_word_start(b), caret.y);
		word.end = caret;
		txt_buffer_select(b, word);
		code_insert(ic, d, st, choice->text);
	}
}

/* ---- Keys ----------------------------------------------------------------------------------------------------- */

/* The caret moved by rows down (up where negative): by visual rows where lines wrap, keeping its column. */
static void code_move_rows(ui_code_state* st, const code_geo* g, int32_t rows, bool selecting)
{
	txt_buffer* b = st->document.buffer;
	if (g->wrap == 0)
	{
		txt_buffer_move_lines(b, rows, selecting);
		return;
	}
	{
		const txt_location caret = txt_buffer_cursor(b);
		uint32_t line = (uint32_t)caret.y;
		const uint32_t col = code_col_of(st, caret);
		code_wrap_row row = code_wrap_find(st, g, line, UINT32_MAX, col);
		const float x_col = (float)(row.indent + col - row.col0);
		int64_t target = (int64_t)row.index + rows;
		uint32_t line_rows;
		uint32_t want;
		if (st->preferred_x <= 0.0f)
		{
			st->preferred_x = x_col + 1.0f;
		}
		while (target < 0 && line > 0)
		{
			line -= 1;
			target += (int64_t)code_line_rows(st, g, line);
		}
		if (target < 0)
		{
			target = 0;
		}
		line_rows = code_line_rows(st, g, line);
		while (target >= (int64_t)line_rows && line + 1 < g->lines)
		{
			target -= (int64_t)line_rows;
			line += 1;
			line_rows = code_line_rows(st, g, line);
		}
		if (target >= (int64_t)line_rows)
		{
			target = (int64_t)line_rows - 1;
		}
		row = code_wrap_find(st, g, line, (uint32_t)target, UINT32_MAX);
		want = (uint32_t)(st->preferred_x - 1.0f);
		want = row.col0 + (want > row.indent ? want - row.indent : 0);
		if (!row.last && want >= row.col1)
		{
			want = row.col1 - 1; /* the column after is the next row's */
		}
		txt_buffer_move_to(b, code_loc(txt_buffer_calc_offset_approx(b, (int32_t)line, (int32_t)want), (int32_t)line),
		                   selecting);
	}
}

/* Copies the selection - or virtual text's line - to the clipboard; false where there is nothing to copy. */
static bool code_copy(ui_input_ctx* ic, ui_code_state* st)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	size_t len = 0;
	dd_slice_u8 out;
	if (b == NULL)
	{
		dd_string text;
		if (st->virtual_lines == 0)
		{
			return false;
		}
		text = code_line_text(c, st, (uint32_t)st->virtual_line);
		ui_input_clipboard_set(ic, text);
		return true;
	}
	if (!txt_buffer_has_selection(b))
	{
		return false;
	}
	(void)txt_buffer_copy(b, dd_slice_u8_make(NULL, 0), &len); /* measures: DD_TOO_SMALL with the length */
	out = dd_arena_bytes(c->scratch, len != 0 ? len : 1);
	if (out.p != NULL && txt_buffer_copy(b, out, &len) == DD_OK)
	{
		ui_input_clipboard_set(ic, dd_string_make(out.p, len));
	}
	return true;
}

static bool code_cut(ui_input_ctx* ic, const ui_def* d, ui_code_state* st)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	const uint32_t from = code_edit_line(b, false);
	const uint64_t before = txt_buffer_revision(b);
	size_t len = 0;
	dd_slice_u8 out;
	if (!txt_buffer_has_selection(b))
	{
		return false;
	}
	(void)txt_buffer_copy(b, dd_slice_u8_make(NULL, 0), &len); /* measures what the cut writes */
	out = dd_arena_bytes(c->scratch, len != 0 ? len : 1);
	if (out.p == NULL || txt_buffer_edit_cut(b, out, &len) != DD_OK)
	{
		return true;
	}
	ui_input_clipboard_set(ic, dd_string_make(out.p, len));
	code_edited(ic, d, st, before, from, true);
	return true;
}

static void code_paste(ui_input_ctx* ic, const ui_def* d, ui_code_state* st)
{
	const dd_string text = ui_input_clipboard(ic);
	if (text.len != 0)
	{
		code_insert(ic, d, st, text);
	}
}

/* Undoes or redoes a step: the checkpoint cannot say where, so it starts over. */
static void code_undo(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, bool redo)
{
	txt_buffer* b = st->document.buffer;
	uint64_t before;
	if (redo ? !txt_buffer_can_redo(b) : !txt_buffer_can_undo(b))
	{
		return;
	}
	before = txt_buffer_revision(b);
	if ((redo ? txt_buffer_edit_redo(b) : txt_buffer_edit_undo(b)) == DD_OK)
	{
		code_edited(ic, d, st, before, 0, false);
	}
}

/* A new line, indented as the caret's line is. */
static void code_newline(ui_input_ctx* ic, const ui_def* d, ui_code_state* st)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	const txt_selection sel = txt_buffer_selection(b);
	const dd_string line = txt_buffer_line(b, (size_t)sel.start.y);
	size_t indent = 0;
	uint8_t* text;
	while (indent < line.len && indent < (size_t)sel.start.x && (line.p[indent] == ' ' || line.p[indent] == '\t'))
	{
		indent += 1;
	}
	text = (uint8_t*)dd_arena_alloc_uninit(c->scratch, indent + 1, 1);
	if (text == NULL)
	{
		return;
	}
	text[0] = '\n';
	if (indent != 0)
	{
		memcpy(text + 1, line.p, indent);
	}
	code_insert(ic, d, st, dd_string_make(text, indent + 1));
}

static void code_delete(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, bool back, bool word)
{
	txt_buffer* b = st->document.buffer;
	const uint32_t from = code_edit_line(b, back);
	const uint64_t before = txt_buffer_revision(b);
	dd_status status;
	if (word && !txt_buffer_has_selection(b))
	{
		if (back)
		{
			txt_buffer_move_word_left(b, true);
		}
		else
		{
			txt_buffer_move_word_right(b, true);
		}
		/* At the document's end there is no word that way: the letter the other side of the caret stays. */
		if (!txt_buffer_has_selection(b))
		{
			return;
		}
	}
	status = back && !word ? txt_buffer_edit_delete_back(b) : txt_buffer_edit_delete(b);
	if (status == DD_OK)
	{
		code_edited(ic, d, st, before, word && back ? code_edit_line(b, false) : from, true);
	}
}

static void code_set_zoom(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, float zoom)
{
	ui_ctx* c = ui_input_base(ic);
	code_geo g;
	uint32_t first;
	const float z = ui_clampf(zoom, (float)CODE_ZOOM_MIN, (float)CODE_ZOOM_MAX);
	if (z == (st->zoom > 0.0f ? st->zoom : 100.0f))
	{
		return;
	}
	code_geometry(c, d, st, st->control.bounds, true, &g);
	first = code_first_shown(st, &g);
	st->zoom = z;
	code_geometry(c, d, st, st->control.bounds, true, &g);
	{
		const double top = (double)code_block_start(st, &g, first) * (double)g.rh;
		uint64_t start = 0;
		(void)ui_scroller_to(&st->scroll, (ui_scroll_point){st->scroll.offset.x, top});
		st->first_line = code_line_at_row(st, &g, code_top_row(st, &g), &start);
		st->first_row = start;
	}
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, (uint64_t)st->first_line + 1);
}

/* Moves through virtual text, a line at a time. */
static bool code_virtual_key(ui_input_ctx* ic, ui_code_state* st, const code_geo* g, const ui_input* in)
{
	const int64_t lines = (int64_t)g->lines;
	const int64_t page = st->lines_shown > 1 ? (int64_t)st->lines_shown - 1 : 1;
	int64_t line = (int64_t)st->virtual_line;
	if (lines == 0)
	{
		return false;
	}
	if (!ui_key_plain(in))
	{
		if (ui_ctrl_chord(in, 'C', (uint16_t)UI_MOD_CTRL))
		{
			return code_copy(ic, st);
		}
		if (ui_ctrl_chord(in, (uint16_t)UI_KEY_HOME, (uint16_t)UI_MOD_CTRL))
		{
			line = 0;
		}
		else if (ui_ctrl_chord(in, (uint16_t)UI_KEY_END, (uint16_t)UI_MOD_CTRL))
		{
			line = lines - 1;
		}
		else
		{
			return false;
		}
	}
	else
	{
		switch (in->key)
		{
		case UI_KEY_UP: line -= 1; break;
		case UI_KEY_DOWN: line += 1; break;
		case UI_KEY_PAGE_UP: line -= page; break;
		case UI_KEY_PAGE_DOWN: line += page; break;
		case UI_KEY_HOME: line = 0; break;
		case UI_KEY_END: line = lines - 1; break;
		case UI_KEY_ENTER: (void)ui_emit(ic, (uint16_t)UI_EV_OPEN, st->virtual_line + 1); return true;
		default: return false;
		}
	}
	if (line < 0)
	{
		line = 0;
	}
	if (line >= lines)
	{
		line = lines - 1;
	}
	st->virtual_line = (uint64_t)line;
	code_moved(ic, st, g, false);
	return true;
}

/* A key while the find bar has the keyboard. */
static bool code_find_key(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, const code_geo* g, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	if (in->key == (uint16_t)UI_KEY_ESCAPE && mods == 0)
	{
		st->find_open = 0;
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		return true;
	}
	if (in->key == (uint16_t)UI_KEY_ENTER && (mods == 0 || mods == (uint16_t)UI_MOD_SHIFT))
	{
		code_find_step(ic, d, st, mods == (uint16_t)UI_MOD_SHIFT, false);
		return true;
	}
	if ((in->key == (uint16_t)UI_KEY_TAB && mods == 0) || (in->key == (uint16_t)UI_KEY_DOWN && mods == 0))
	{
		st->find_open = 1;
		st->blink = c->now;
		ui_ctx_dirty(c);
		return true;
	}
	return code_find_after(ic, d, st,
	                       ui_line_input(ic, &st->find, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0),
	                                     code_find_text_box(c, g), UI_FACE_BODY, 0, in));
}

/* A key while the text has the keyboard. */
static bool code_text_key(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, const code_geo* g, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	const bool ctrl = (mods & (UI_MOD_CTRL | UI_MOD_META)) != 0;
	const bool editable = code_editable(c, st);
	const int32_t page = st->lines_shown > 1 ? (int32_t)st->lines_shown - 1 : 1;
	if ((mods & UI_MOD_ALT) != 0)
	{
		return false;
	}
	switch (in->key)
	{
	case UI_KEY_LEFT:
		if (ctrl)
		{
			txt_buffer_move_word_left(b, shift);
		}
		else
		{
			txt_buffer_move_char_left(b, shift);
		}
		code_moved(ic, st, g, false);
		return true;
	case UI_KEY_RIGHT:
		if (ctrl)
		{
			txt_buffer_move_word_right(b, shift);
		}
		else
		{
			txt_buffer_move_char_right(b, shift);
		}
		code_moved(ic, st, g, false);
		return true;
	case UI_KEY_UP:
	case UI_KEY_DOWN:
	{
		const int32_t way = in->key == (uint16_t)UI_KEY_UP ? -1 : 1;
		if (ctrl && !shift)
		{
			const uint32_t before = code_first_shown(st, g);
			(void)ui_scroller_by(&st->scroll, ui_pointf(0.0f, (float)way * g->rh));
			code_view_moved(ic, st, g, before);
			return true;
		}
		code_move_rows(st, g, way, shift);
		code_moved(ic, st, g, true);
		return true;
	}
	case UI_KEY_PAGE_UP:
	case UI_KEY_PAGE_DOWN:
	{
		const int32_t way = in->key == (uint16_t)UI_KEY_PAGE_UP ? -1 : 1;
		const uint32_t before = code_first_shown(st, g);
		(void)ui_scroller_by(&st->scroll, ui_pointf(0.0f, (float)(way * page) * g->rh));
		code_move_rows(st, g, way * page, shift);
		code_moved(ic, st, g, true);
		code_view_moved(ic, st, g, before);
		return true;
	}
	case UI_KEY_HOME:
		if (ctrl)
		{
			txt_buffer_move_doc_home(b, shift);
		}
		else
		{
			txt_buffer_move_line_home(b, shift);
		}
		code_moved(ic, st, g, false);
		return true;
	case UI_KEY_END:
		if (ctrl)
		{
			txt_buffer_move_doc_end(b, shift);
		}
		else
		{
			txt_buffer_move_line_end(b, shift);
		}
		code_moved(ic, st, g, false);
		return true;
	case UI_KEY_BACKSPACE:
		if (editable)
		{
			code_delete(ic, d, st, true, ctrl);
		}
		return editable;
	case UI_KEY_DELETE:
		if (!editable)
		{
			return false;
		}
		if (shift && !ctrl)
		{
			return code_cut(ic, d, st);
		}
		code_delete(ic, d, st, false, ctrl);
		return true;
	case UI_KEY_ENTER:
		if ((st->document.flags & UI_DOC_NAVIGATE) != 0 && mods == 0)
		{
			const uint32_t link = code_range_at(st, txt_buffer_cursor(b), (uint32_t)UI_RANGE_LINK);
			if (link != UINT32_MAX)
			{
				code_follow(ic, st, link);
				return true;
			}
			return code_follow_queried(ic, st, txt_buffer_cursor(b));
		}
		if (!editable || ctrl)
		{
			return false;
		}
		code_newline(ic, d, st);
		return true;
	case UI_KEY_TAB:
		if (!editable || ctrl)
		{
			return false;
		}
		{
			const uint32_t from = code_edit_line(b, false);
			const bool one_line = !txt_buffer_has_selection(b);
			const uint64_t before = txt_buffer_revision(b);
			if ((shift ? txt_buffer_edit_untab(b) : txt_buffer_edit_tab(b)) == DD_OK)
			{
				code_edited(ic, d, st, before, from, one_line);
			}
		}
		return true;
	case UI_KEY_ESCAPE:
		if (st->find_open != 0 && mods == 0)
		{
			st->find_open = 0;
			ui_ctx_relayout(c);
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	case UI_KEY_INSERT:
		if (ctrl && !shift)
		{
			return code_copy(ic, st);
		}
		if (shift && !ctrl && editable)
		{
			code_paste(ic, d, st);
			return true;
		}
		return false;
	case UI_KEY_SPACE:
		if (ctrl && !shift && editable)
		{
			code_complete(ic, st, g);
			return true;
		}
		return false;
	case UI_KEY_APPS:
	{
		const ld_rectf caret = code_cursor_view(st, g);
		code_emit_context(ic, st, (uint64_t)txt_buffer_cursor(b).y, ui_pointf(caret.x, caret.y + caret.height));
		return true;
	}
	default: break;
	}
	if (ui_ctrl_chord(in, 'A', (uint16_t)UI_MOD_CTRL))
	{
		txt_buffer_select(b, txt_buffer_all(b));
		code_moved(ic, st, g, false);
		return true;
	}
	if (ui_ctrl_chord(in, 'C', (uint16_t)UI_MOD_CTRL))
	{
		return code_copy(ic, st);
	}
	if (ui_ctrl_chord(in, 'X', (uint16_t)UI_MOD_CTRL))
	{
		return editable && code_cut(ic, d, st);
	}
	if (ui_ctrl_chord(in, 'V', (uint16_t)UI_MOD_CTRL))
	{
		if (editable)
		{
			code_paste(ic, d, st);
		}
		return editable;
	}
	if (ui_ctrl_chord(in, 'Z', (uint16_t)UI_MOD_CTRL))
	{
		if (editable)
		{
			code_undo(ic, d, st, false);
		}
		return editable;
	}
	if (ui_ctrl_chord(in, 'Y', (uint16_t)UI_MOD_CTRL) || ui_ctrl_chord(in, 'Z', (uint16_t)(UI_MOD_CTRL | UI_MOD_SHIFT)))
	{
		if (editable)
		{
			code_undo(ic, d, st, true);
		}
		return editable;
	}
	if (ui_ctrl_chord(in, (uint16_t)(UI_KEY_F1 + 9), (uint16_t)UI_MOD_SHIFT))
	{
		const ld_rectf caret = code_cursor_view(st, g);
		code_emit_context(ic, st, (uint64_t)txt_buffer_cursor(b).y, ui_pointf(caret.x, caret.y + caret.height));
		return true;
	}
	return false;
}

static bool code_key_down(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, const code_geo* g, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	if (st->completion != 0 && ui_popup_is_open(c))
	{
		if (mods == 0 && (in->key == (uint16_t)UI_KEY_UP || in->key == (uint16_t)UI_KEY_DOWN))
		{
			(void)ui_popup_step(ic, in->key == (uint16_t)UI_KEY_UP ? -1 : 1);
			return true;
		}
		if (mods == 0 && (in->key == (uint16_t)UI_KEY_PAGE_UP || in->key == (uint16_t)UI_KEY_PAGE_DOWN))
		{
			(void)ui_popup_step(ic, in->key == (uint16_t)UI_KEY_PAGE_UP ? -8 : 8);
			return true;
		}
		if (mods == 0 && (in->key == (uint16_t)UI_KEY_ENTER || in->key == (uint16_t)UI_KEY_TAB))
		{
			(void)ui_popup_choose(ic);
			return true;
		}
		if (mods == 0 && in->key == (uint16_t)UI_KEY_ESCAPE)
		{
			code_completion_close(c, st);
			return true;
		}
	}
	if (st->find_open == 2 && d->buffer != 0)
	{
		return code_find_key(ic, d, st, g, in);
	}
	if (st->document.buffer == NULL)
	{
		return code_virtual_key(ic, st, g, in);
	}
	return code_text_key(ic, d, st, g, in);
}

static bool code_text(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, const code_geo* g, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	if (st->find_open == 2 && d->buffer != 0)
	{
		return code_find_after(ic, d, st,
		                       ui_line_input(ic, &st->find, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0),
		                                     code_find_text_box(c, g), UI_FACE_BODY, 0, in));
	}
	if (!code_editable(c, st))
	{
		return false;
	}
	{
		/* Typed text is what prints: a key's control character - a tab, a carriage return - is its key's to do. */
		size_t n = 0;
		size_t i;
		uint8_t* out = (uint8_t*)dd_arena_alloc_uninit(c->scratch, in->text.len != 0 ? in->text.len : 1, 1);
		if (out == NULL)
		{
			return true;
		}
		for (i = 0; i < in->text.len; ++i)
		{
			if (in->text.p[i] >= 0x20 && in->text.p[i] != 0x7F)
			{
				out[n] = in->text.p[i];
				n += 1;
			}
		}
		if (n == 0)
		{
			return false;
		}
		code_compose_drop(st);
		code_insert(ic, d, st, dd_string_make(out, n));
	}
	if (st->completion != 0)
	{
		const uint8_t last = in->text.len != 0 ? in->text.p[in->text.len - 1] : 0;
		if (code_word_byte(last))
		{
			code_geo now;
			code_geometry(c, d, st, st->control.bounds, true, &now);
			code_complete(ic, st, &now);
		}
		else
		{
			code_completion_close(c, st);
		}
	}
	return true;
}

/* ---- The pointer ---------------------------------------------------------------------------------------------- */

/* Scrolls so that the minimap's row under the pointer shows in the middle of the viewport. */
static void code_map_scroll(ui_input_ctx* ic, ui_code_state* st, const code_geo* g, ld_pointf at)
{
	const float per_row = g->rows != 0 ? ui_minf(2.0f, g->map.height / (float)g->rows) : 2.0f;
	const float row = per_row > 0.0f ? (at.y - g->map.y) / per_row : 0.0f;
	const double target = (double)row * (double)g->rh - (double)g->text.height * 0.5;
	const uint32_t before = code_first_shown(st, g);
	(void)ui_scroller_to(&st->scroll, (ui_scroll_point){st->scroll.offset.x, target});
	code_view_moved(ic, st, g, before);
}

static bool code_pointer_down(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, const code_geo* g,
                              const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	const code_hit h = code_hit_test(st, g, in->at, false);
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	if (in->button == (uint16_t)UI_POINTER_RIGHT)
	{
		ui_input_focus(ic);
		code_emit_context(ic, st, h.line, in->at);
		return true;
	}
	if (in->button != (uint16_t)UI_POINTER_LEFT)
	{
		return false;
	}
	switch (h.kind)
	{
	case CODE_HIT_NONE: return false;
	case CODE_HIT_FIND:
		ui_input_focus(ic);
		st->find_open = 2;
		st->selecting = 3;
		ui_input_capture(ic);
		(void)code_find_after(ic, d, st,
		                      ui_line_input(ic, &st->find, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0),
		                                    code_find_text_box(c, g), UI_FACE_BODY, 0, in));
		ui_ctx_dirty(c);
		return true;
	case CODE_HIT_MAP:
		st->minimap_drag = 1;
		ui_input_capture(ic);
		code_map_scroll(ic, st, g, in->at);
		return true;
	case CODE_HIT_BARS:
	{
		const uint32_t before = code_first_shown(st, g);
		if (ui_scroller_input(ic, &st->scroll, g->bars, in))
		{
			code_view_moved(ic, st, g, before);
		}
		return true;
	}
	case CODE_HIT_ANNOTATION:
		ui_input_focus(ic);
		(void)ui_emit(ic, (uint16_t)UI_EV_PRESS, st->document.annotations[h.index].value);
		return true;
	case CODE_HIT_GUTTER:
	{
		const uint32_t mark = code_mark_from(st, h.line);
		ui_input_focus(ic);
		if (st->document.marks != NULL && mark < st->document.mark_count && st->document.marks[mark].line == h.line)
		{
			(void)ui_emit(ic, (uint16_t)UI_EV_PRESS, st->document.marks[mark].value);
			return true;
		}
		if (b == NULL)
		{
			st->virtual_line = h.line;
			code_moved(ic, st, g, false);
			return true;
		}
		{
			/* From the line's start to the next line's, as the caret's end. */
			txt_selection whole;
			whole.start = code_loc(0, (int32_t)h.line);
			whole.end = h.line + 1 < g->lines ? code_loc(0, (int32_t)h.line + 1)
			                                  : code_loc((int32_t)txt_buffer_line(b, h.line).len, (int32_t)h.line);
			txt_buffer_select(b, whole);
		}
		code_moved(ic, st, g, false);
		return true;
	}
	case CODE_HIT_TEXT: break;
	}
	ui_input_focus(ic);
	if (st->find_open == 2)
	{
		st->find_open = 1;
	}
	code_completion_close(c, st);
	if (b == NULL)
	{
		st->virtual_line = h.line;
		if (in->clicks >= 2)
		{
			(void)ui_emit(ic, (uint16_t)UI_EV_OPEN, (uint64_t)h.line + 1);
		}
		code_moved(ic, st, g, false);
		return true;
	}
	{
		const uint32_t link = code_range_at(st, h.at, (uint32_t)UI_RANGE_LINK);
		const bool follow = (mods & (UI_MOD_CTRL | UI_MOD_META)) != 0 ||
		                    ((st->document.flags & UI_DOC_NAVIGATE) != 0 && mods == 0);
		if (link != UINT32_MAX && follow && in->clicks < 2)
		{
			code_follow(ic, st, link);
			return true;
		}
		if (mods == 0 && in->clicks < 2)
		{
			txt_selection span;
			bool passive = false;
			if (code_link_at(c, st, h.glyph, &span, &passive))
			{
				if (!passive)
				{
					const dd_string line = txt_buffer_line(b, (size_t)h.glyph.y);
					txt_buffer_set_cursor(b, h.glyph);
					(void)ui_emit_text(ic, UI_EV_LINK, 0,
					                   ld_string_sub(line, (size_t)span.start.x, (size_t)(span.end.x - span.start.x)));
					code_link_hover(ic, st, (txt_selection){0}, false);
					return true;
				}
				code_link_hover(ic, st, (txt_selection){0}, false);
				if (st->composing != 0)
				{
					code_compose_drop(st);
				}
				txt_buffer_move_to(b, h.at, false);
				st->selecting = 4;
				ui_input_capture(ic);
				code_moved(ic, st, g, false);
				return true;
			}
		}
	}
	code_link_hover(ic, st, (txt_selection){0}, false);
	if (st->composing != 0)
	{
		code_compose_drop(st);
	}
	if (in->clicks >= 2)
	{
		txt_buffer_select(b, txt_buffer_word_selection(b, h.at, false));
		st->selecting = 2;
	}
	else
	{
		txt_buffer_move_to(b, h.at, (mods & UI_MOD_SHIFT) != 0);
		st->selecting = 1;
	}
	ui_input_capture(ic);
	code_moved(ic, st, g, false);
	return true;
}

static bool code_pointer_move(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, const code_geo* g,
                              const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	txt_buffer* b = st->document.buffer;
	if (st->selecting == 3)
	{
		(void)code_find_after(ic, d, st,
		                      ui_line_input(ic, &st->find, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0),
		                                    code_find_text_box(c, g), UI_FACE_BODY, 0, in));
		return true;
	}
	if (st->minimap_drag != 0)
	{
		code_map_scroll(ic, st, g, in->at);
		return true;
	}
	if (st->scroll.dragging != 0)
	{
		const uint32_t before = code_first_shown(st, g);
		(void)ui_scroller_input(ic, &st->scroll, g->bars, in);
		code_view_moved(ic, st, g, before);
		return true;
	}
	if (st->selecting == 4 && b != NULL)
	{
		const code_hit h = code_hit_test(st, g,
		                                 ui_pointf(in->at.x,
		                                           ui_clampf(in->at.y, g->text.y, g->text.y + g->text.height - 1.0f)),
		                                 true);
		const txt_location at = txt_buffer_cursor(b);
		if (h.at.x == at.x && h.at.y == at.y)
		{
			return true;
		}
		st->selecting = 1;
	}
	if (st->selecting != 0 && b != NULL)
	{
		code_hit h;
		const uint32_t before = code_first_shown(st, g);
		float dy = 0.0f;
		if (in->at.y < g->text.y)
		{
			dy = -g->rh;
		}
		else if (in->at.y >= g->text.y + g->text.height)
		{
			dy = g->rh;
		}
		if (dy != 0.0f && ui_scroller_by(&st->scroll, ui_pointf(0.0f, dy)))
		{
			code_view_moved(ic, st, g, before);
		}
		h = code_hit_test(st, g, ui_pointf(in->at.x, ui_clampf(in->at.y, g->text.y, g->text.y + g->text.height - 1.0f)),
		                  true);
		if (st->selecting == 2)
		{
			txt_buffer_select(b, txt_buffer_word_selection(b, h.at, true));
		}
		else
		{
			txt_buffer_move_to(b, h.at, true);
		}
		st->blink = c->now;
		code_reveal_cursor(c, st, g);
		ui_ctx_dirty(c);
		return true;
	}
	{
		const code_hit h = code_hit_test(st, g, in->at, false);
		uint32_t hot = 0;
		bool link = false;
		bool passive = false;
		txt_selection queried = {0};
		if (h.kind == CODE_HIT_TEXT && b != NULL)
		{
			const uint32_t range = code_range_at(st, h.at, 0);
			if (range != UINT32_MAX)
			{
				hot = range + 1;
				link = st->document.ranges[range].kind == (uint32_t)UI_RANGE_LINK;
			}
			if (!link)
			{
				link = code_link_at(c, st, h.glyph, &queried, &passive);
			}
		}
		code_link_hover(ic, st, link ? queried : (txt_selection){0}, passive);
		if (hot != st->hot_range)
		{
			if (hot == 0)
			{
				/* off the ranges: their tooltip comes down */
				ui_input_tooltip(ic, 0, ui_rectf(0.0f, 0.0f, 0.0f, 0.0f));
			}
			st->hot_range = hot;
			ui_ctx_dirty(c);
		}
		if (hot != 0)
		{
			/* a range's tooltip is asked of its value, and holds while the pointer stays on the text */
			ui_input_tooltip(ic, (uint64_t)st->document.ranges[hot - 1].value, g->text);
		}
		if (h.kind == CODE_HIT_BARS)
		{
			(void)ui_scroller_input(ic, &st->scroll, g->bars, in);
		}
		ui_input_cursor(ic, h.kind == CODE_HIT_TEXT ? (link && !passive ? UI_CURSOR_LINK : UI_CURSOR_TEXT)
		                                            : UI_CURSOR_ARROW);
		return h.kind != CODE_HIT_NONE;
	}
}

static bool code_pointer_up(ui_input_ctx* ic, const ui_def* d, ui_code_state* st, const code_geo* g, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	if (st->selecting == 3)
	{
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return true;
		}
		(void)code_find_after(ic, d, st,
		                      ui_line_input(ic, &st->find, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0),
		                                    code_find_text_box(c, g), UI_FACE_BODY, 0, in));
		st->selecting = 0;
		ui_input_release(ic);
		return true;
	}
	if (st->minimap_drag != 0)
	{
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return true;
		}
		st->minimap_drag = 0;
		ui_input_release(ic);
		return true;
	}
	if (st->scroll.dragging != 0)
	{
		const uint32_t before = code_first_shown(st, g);
		(void)ui_scroller_input(ic, &st->scroll, g->bars, in);
		code_view_moved(ic, st, g, before);
		return true;
	}
	if (st->selecting != 0)
	{
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return true;
		}
		const bool passive_click = st->selecting == 4;
		st->selecting = 0;
		ui_input_release(ic);
		code_emit_select(ic, st);
		if (passive_click && st->document.buffer != NULL && !txt_buffer_has_selection(st->document.buffer))
		{
			const code_hit h = code_hit_test(st, g, in->at, false);
			if (h.kind == CODE_HIT_TEXT)
			{
				(void)code_follow_queried(ic, st, h.glyph);
			}
		}
		return true;
	}
	return false;
}

static bool code_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_code_state* st = (ui_code_state*)state;
	txt_buffer* b = st->document.buffer;
	code_geo g;
	const bool set = (in->kind != UI_IN_POINTER_MOVE && in->kind != UI_IN_POINTER_LEAVE &&
	                  in->kind != UI_IN_CAPTURE_LOST) ||
	                 st->revision == UINT64_MAX;
	code_geometry(c, d, st, st->control.bounds, set, &g);
	switch (in->kind)
	{
	case UI_IN_WHEEL:
		code_link_hover(ic, st, (txt_selection){0}, false);
		if ((in->mods & (UI_MOD_CTRL | UI_MOD_META)) != 0)
		{
			const float z = st->zoom > 0.0f ? st->zoom : 100.0f;
			if (in->delta.y != 0.0f)
			{
				code_set_zoom(ic, d, st, z + (in->delta.y < 0.0f ? (float)CODE_ZOOM_STEP : -(float)CODE_ZOOM_STEP));
			}
			return true;
		}
		{
			const uint32_t before = code_first_shown(st, &g);
			if (ui_scroller_input(ic, &st->scroll, g.bars, in))
			{
				code_view_moved(ic, st, &g, before);
				return true;
			}
		}
		return false;
	case UI_IN_POINTER_DOWN: return code_pointer_down(ic, d, st, &g, in);
	case UI_IN_POINTER_MOVE: return code_pointer_move(ic, d, st, &g, in);
	case UI_IN_POINTER_UP: return code_pointer_up(ic, d, st, &g, in);
	case UI_IN_POINTER_LEAVE:
		code_link_hover(ic, st, (txt_selection){0}, false);
		if (st->hot_range != 0)
		{
			st->hot_range = 0;
			st->queried_link = (txt_selection){0};
			st->link_passive = 0;
			ui_ctx_dirty(c);
		}
		return false;
	case UI_IN_CAPTURE_LOST:
		st->selecting = 0;
		st->minimap_drag = 0;
		(void)ui_scroller_input(ic, &st->scroll, g.bars, in);
		return true;
	case UI_IN_KEY_DOWN: return code_key_down(ic, d, st, &g, in);
	case UI_IN_TEXT: return code_text(ic, d, st, &g, in);
	case UI_IN_COMPOSE:
		if (st->find_open == 2 && d->buffer != 0)
		{
			return code_find_after(ic, d, st,
			                       ui_line_input(ic, &st->find, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0),
			                                     code_find_text_box(c, &g), UI_FACE_BODY, 0, in));
		}
		return code_compose(ic, d, st, &g, in);
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			code_compose_drop(st);
			code_completion_close(c, st);
			if (b != NULL && txt_buffer_revision(b) != st->committed)
			{
				st->committed = txt_buffer_revision(b);
				(void)ui_emit(ic, (uint16_t)UI_EV_COMMIT, 0);
			}
		}
		else
		{
			st->blink = c->now;
			code_place_ime(ic, st, &g);
		}
		ui_ctx_dirty(c);
		return false;
	default: return false;
	}
}

/* ---- Commands ------------------------------------------------------------------------------------------------- */

static bool code_line_command(uint32_t command)
{
	return command == (uint32_t)UI_CMD_CUT || command == (uint32_t)UI_CMD_COPY || command == (uint32_t)UI_CMD_PASTE ||
	       command == (uint32_t)UI_CMD_DELETE || command == (uint32_t)UI_CMD_SELECT_ALL ||
	       command == (uint32_t)UI_CMD_UNDO || command == (uint32_t)UI_CMD_REDO;
}

static bool code_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_code_state* st = (ui_code_state*)state;
	txt_buffer* b = st->document.buffer;
	const bool editable = code_editable(c, st);
	code_geo g;
	if (st->find_open == 2 && d->buffer != 0 && code_line_command(command))
	{
		const uint32_t did = ui_line_command(ic, &st->find, ui_def_buffer(c, d), dd_slice_u8_make(NULL, 0), 0, command,
		                                     run);
		if (run)
		{
			(void)code_find_after(ic, d, st, did);
		}
		return did != 0;
	}
	code_geometry(c, d, st, st->control.bounds, true, &g);
	switch (command)
	{
	case UI_CMD_COPY:
		if (b == NULL ? st->virtual_lines == 0 : !txt_buffer_has_selection(b))
		{
			return false;
		}
		return !run || code_copy(ic, st);
	case UI_CMD_CUT:
		if (!editable || !txt_buffer_has_selection(b))
		{
			return false;
		}
		return !run || code_cut(ic, d, st);
	case UI_CMD_PASTE:
		if (!editable)
		{
			return false;
		}
		if (run)
		{
			code_paste(ic, d, st);
		}
		return true;
	case UI_CMD_DELETE:
		if (!editable || !txt_buffer_has_selection(b))
		{
			return false;
		}
		if (run)
		{
			code_delete(ic, d, st, false, false);
		}
		return true;
	case UI_CMD_SELECT_ALL:
		if (b == NULL)
		{
			return false;
		}
		if (run)
		{
			txt_buffer_select(b, txt_buffer_all(b));
			code_moved(ic, st, &g, false);
		}
		return true;
	case UI_CMD_UNDO:
	case UI_CMD_REDO:
	{
		const bool redo = command == (uint32_t)UI_CMD_REDO;
		if (!editable || (redo ? !txt_buffer_can_redo(b) : !txt_buffer_can_undo(b)))
		{
			return false;
		}
		if (run)
		{
			code_undo(ic, d, st, redo);
		}
		return true;
	}
	case UI_CMD_FIND:
		if (d->buffer == 0)
		{
			return false;
		}
		if (run)
		{
			code_find_open(ic, d, st);
		}
		return true;
	case UI_CMD_FIND_NEXT:
	case UI_CMD_FIND_PREVIOUS:
	{
		const bool any = code_has_matches(st) || (d->buffer != 0 && st->find.len != 0);
		if (b == NULL || !any)
		{
			return false;
		}
		if (run)
		{
			code_find_step(ic, d, st, command == (uint32_t)UI_CMD_FIND_PREVIOUS, false);
		}
		return true;
	}
	case UI_CMD_ZOOM_IN:
	case UI_CMD_ZOOM_OUT:
	case UI_CMD_ZOOM_RESET:
		if (run)
		{
			const float z = st->zoom > 0.0f ? st->zoom : 100.0f;
			code_set_zoom(ic, d, st,
			              command == (uint32_t)UI_CMD_ZOOM_RESET
			                  ? 100.0f
			                  : z + (command == (uint32_t)UI_CMD_ZOOM_IN ? (float)CODE_ZOOM_STEP
			                                                             : -(float)CODE_ZOOM_STEP));
		}
		return true;
	case UI_CMD_CONTEXT_MENU:
		if (run)
		{
			const ld_rectf caret = code_cursor_view(st, &g);
			code_emit_context(ic, st, b != NULL ? (uint64_t)txt_buffer_cursor(b).y : st->virtual_line,
			                  ui_pointf(caret.x, caret.y + caret.height));
		}
		return true;
	default: return false;
	}
}

/* ---- The kind ------------------------------------------------------------------------------------------------- */

static const char* code_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->buffer != 0 && d->capacity < 2)
	{
		return "a code view's buffer is its find bar's text and a zero after it: two bytes at least";
	}
	return NULL;
}

static void code_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_code_state* st = (ui_code_state*)state;
	if (d->buffer != 0)
	{
		const dd_slice_u8 buffer = ui_def_buffer(c, d);
		ui_line_reset(&st->find, buffer);
		code_find_sync_hash(st, buffer);
	}
	if (st->document.buffer != NULL)
	{
		st->committed = txt_buffer_revision(st->document.buffer);
	}
	st->revision = UINT64_MAX;
	st->first_line = 0;
	st->first_row = 0;
	st->composing = 0;
	st->selecting = 0;
	st->minimap_drag = 0;
	st->completion = 0;
	code_match_cache_clear(st);
}

static void code_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_code_state* st = (ui_code_state*)state;
	if (d->buffer != 0)
	{
		const dd_slice_u8 buffer = ui_def_buffer(c, d);
		const dd_string written = ui_def_text(c, d);
		if (written.len != st->find.len || !code_find_hash_matches(st, written))
		{
			ui_line_reset(&st->find, buffer);
			code_find_sync_hash(st, buffer);
		}
	}
	if (st->document.buffer == NULL && st->virtual_line >= st->virtual_lines)
	{
		st->virtual_line = st->virtual_lines != 0 ? st->virtual_lines - 1 : 0;
	}
	/* What shows stays what shows until layout says otherwise; no measure uses it as an anchor at another revision. */
	st->revision = UINT64_MAX;
	code_match_cache_clear(st);
	ui_ctx_relayout(c);
}

static void code_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	ui_code_state* st = (ui_code_state*)state;
	code_geo g;
	float width;
	float height;
	code_geometry(c, d, st, ui_rectf(0.0f, 0.0f, 80.0f * 16.0f, 25.0f * 32.0f), false, &g);
	width = g.gutter.width + 2.0f * g.pad + 80.0f * g.cw + (float)c->theme->metrics.scroll_bar + g.map.width;
	height = g.find.height + ui_minf((float)(g.rows != 0 ? g.rows : 1), 25.0f) * g.rh +
	         (float)c->theme->metrics.scroll_bar;
	*out = ui_sizef(isfinite(avail.width) ? ui_minf(width, avail.width) : width,
	                isfinite(avail.height) ? ui_minf(height, avail.height) : height);
}

static void code_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	code_geo g;
	code_geometry(ui_layout_base(l), d, (ui_code_state*)state, bounds, true, &g);
}

static void code_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_code_state* st = (ui_code_state*)state;
	code_geo g;
	code_geometry(c, d, st, st->control.bounds, true, &g);
	if (key == 0 || g.lines == 0)
	{
		code_reveal_cursor(c, st, &g);
	}
	else
	{
		const uint32_t line = key - 1 < (uint64_t)g.lines ? (uint32_t)(key - 1) : g.lines - 1;
		const uint64_t row = code_block_start(st, &g, line);
		const uint64_t rows = (uint64_t)code_ann_at(st, line) + code_line_rows(st, &g, line);
		const double height = (double)st->scroll.viewport.height;
		ui_scroll_point to = {st->scroll.offset.x, (double)row * (double)g.rh};
		double tall = (double)rows * (double)g.rh;
		float width = 0.0f;
		if (st->document.buffer != NULL && txt_buffer_cursor(st->document.buffer).y == (int32_t)line)
		{
			double top = 0.0;
			const ld_rectf caret = code_cursor_content(st, &g, &top);
			width = caret.x + 3.0f * g.cw;
			if (tall > height)
			{
				to.y = top;
				tall = (double)g.rh;
			}
		}
		/* From the line's start where that shows the caret too, else only as far along as the caret. */
		bool moved = width > st->scroll.viewport.width
		                 ? ui_scroller_reveal_at(&st->scroll,
		                                         (ui_scroll_point){(double)(width - 5.0f * g.cw), st->scroll.offset.y},
		                                         ui_sizef(5.0f * g.cw, 0.0f))
		                 : ui_scroller_to(&st->scroll, (ui_scroll_point){0.0, st->scroll.offset.y});
		/* A line out of view lands a third of the way down, with what leads to it above. */
		if (to.y < st->scroll.offset.y || to.y + tall > st->scroll.offset.y + height)
		{
			to.x = st->scroll.offset.x;
			to.y -= floor(height / 3.0 / (double)g.rh) * (double)g.rh;
			moved = ui_scroller_to(&st->scroll, to) || moved;
		}
		if (moved)
		{
			ui_ctx_dirty(c);
		}
	}
	/* What shows now, which layout would otherwise say only when the view is laid out again. */
	{
		uint64_t start = 0;
		st->first_line = code_line_at_row(st, &g, code_top_row(st, &g), &start);
		st->first_row = start;
	}
}

static bool code_document_sorted(const ui_document* doc)
{
	uint32_t i;
	if ((doc->range_count != 0 && doc->ranges == NULL) || (doc->mark_count != 0 && doc->marks == NULL) ||
	    (doc->annotation_count != 0 && doc->annotations == NULL))
	{
		return false;
	}
	for (i = 0; i < doc->range_count; ++i)
	{
		if (code_loc_less(doc->ranges[i].to, doc->ranges[i].from) ||
		    (i != 0 && code_loc_less(doc->ranges[i].from, doc->ranges[i - 1].from)))
		{
			return false;
		}
	}
	for (i = 1; i < doc->mark_count; ++i)
	{
		if (doc->marks[i].line < doc->marks[i - 1].line)
		{
			return false;
		}
	}
	for (i = 1; i < doc->annotation_count; ++i)
	{
		if (doc->annotations[i].line < doc->annotations[i - 1].line)
		{
			return false;
		}
	}
	return doc->language < (uint32_t)TXT_LANG_COUNT;
}

static dd_status code_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_code_state* st = (ui_code_state*)state;
	(void)d;
	if (bound->kind == UI_BOUND_NONE)
	{
		memset(&st->document, 0, sizeof st->document);
	}
	else if (bound->kind == UI_BOUND_DOCUMENT)
	{
		const ui_document* doc = &bound->as.document;
		const bool same = st->document.buffer == doc->buffer && st->document.language == doc->language &&
		                  st->document.generation == doc->generation;
		if (!code_document_sorted(doc))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (!same)
		{
			st->scroll.offset = (ui_scroll_point){0.0, 0.0};
			st->first_line = 0;
			st->first_row = 0;
			st->committed = doc->buffer != NULL ? txt_buffer_revision(doc->buffer) : 0;
			st->cookie_line = 0;
			st->cookie = 0;
			st->cookie_revision = doc->buffer != NULL ? txt_buffer_revision(doc->buffer) : 0;
		}
		st->document = *doc;
		if (!same && st->cache != NULL)
		{
			code_cache_reset(st->cache, st);
		}
		code_cache_open(c, st);
	}
	else
	{
		return DD_INVALID_ARGUMENT;
	}
	if (st->document.buffer == NULL)
	{
		st->cookie_line = 0;
		st->cookie = 0;
	}
	code_completion_close(c, st);
	if (st->selecting != 0 || st->minimap_drag != 0 || st->scroll.dragging != 0)
	{
		ui_ctx_release_capture(c);
	}
	st->selecting = 0;
	st->minimap_drag = 0;
	st->scroll.dragging = 0;
	st->queried_link = (txt_selection){0};
	st->link_passive = 0;
	st->revision = UINT64_MAX;
	st->match = 0;
	st->hot_range = 0;
	st->composing = 0;
	code_match_cache_clear(st);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	return DD_OK;
}

/* The lines that show, joined by line feeds, as the snapshot's text; and the annotations among them, as its nodes. */
static void code_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(s);
	ui_code_state* st = (ui_code_state*)state;
	code_geo g;
	uint32_t first = 0;
	uint32_t last = 0;
	uint32_t line;
	const dd_slice_u8 storage = dd_arena_bytes(c->scratch, CODE_SNAPSHOT_TEXT);
	ld_string_buf text = ld_string_buf_make(storage);
	code_geometry(c, d, st, st->control.bounds, false, &g);
	if (g.lines != 0)
	{
		code_shown_lines(st, &g, &first, &last);
		for (line = first; line <= last && line < g.lines; ++line)
		{
			if (line != first)
			{
				ld_string_buf_add(&text, dd_string_cstr("\n"));
			}
			ld_string_buf_add(&text, code_line_text(c, st, line));
		}
	}
	node->text = ld_string_buf_text(&text);
	node->value = st->document.buffer != NULL ? (double)txt_buffer_cursor(st->document.buffer).y + 1.0
	                                          : (double)st->virtual_line + 1.0;
	node->state |= (uint64_t)UI_STATE_MULTILINE;
	node->actions |= (uint64_t)(UI_CAN_FOCUS | UI_CAN_SCROLL | UI_CAN_SELECT | UI_CAN_CONTEXT);
	if (!code_editable(c, st))
	{
		node->state |= (uint64_t)UI_STATE_READ_ONLY;
	}
	else
	{
		node->actions |= (uint64_t)UI_CAN_SET_TEXT;
	}
	if ((double)g.rows * (double)g.rh > (double)g.text.height)
	{
		node->state |= (uint64_t)UI_STATE_SCROLLABLE;
	}
	if (st->find_open != 0 && d->buffer != 0)
	{
		node->hint = ui_line_text(&st->find, ui_def_buffer(c, d));
	}
	if (g.lines != 0 && st->document.annotations != NULL)
	{
		const ui_annotation* all = st->document.annotations;
		uint32_t i;
		for (i = code_ann_before(st, first); i < st->document.annotation_count && all[i].line <= last; ++i)
		{
			const ui_annotation* a = &all[i];
			const uint64_t row = code_block_start(st, &g, a->line) + (uint64_t)(i - code_ann_before(st, a->line));
			ui_snapshot_entry entry;
			memset(&entry, 0, sizeof entry);
			entry.key = a->value;
			entry.role = (uint32_t)UI_ROLE_TEXT;
			entry.name = a->text;
			entry.value = (double)a->line + 1.0;
			entry.actions = (uint64_t)UI_CAN_PRESS;
			entry.bounds = ui_rectf(g.text.x - (g.wrap != 0 ? 0.0f : (float)st->scroll.offset.x),
			                        code_row_view_y(st, &g, row), g.text.width, g.rh);
			(void)ui_snapshot_add(s, &entry);
		}
	}
}

static dd_status code_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_code_state* st = (ui_code_state*)state;
	txt_buffer* b = st->document.buffer;
	code_geo g;
	code_geometry(c, d, st, st->control.bounds, true, &g);
	switch (action->kind)
	{
	case UI_DO_FOCUS: ui_input_focus(ic); return DD_OK;
	case UI_DO_SCROLL:
	{
		const uint32_t before = code_first_shown(st, &g);
		if (action->key != 0)
		{
			if (action->key > (uint64_t)g.lines)
			{
				return DD_NOT_FOUND;
			}
			code_reveal(c, d, st, action->key);
		}
		else
		{
			(void)ui_scroller_by(&st->scroll, action->delta);
		}
		code_view_moved(ic, st, &g, before);
		return DD_OK;
	}
	case UI_DO_SELECT:
	{
		const uint64_t line = action->key != 0 ? action->key - 1 : 0;
		if (line >= (uint64_t)g.lines)
		{
			return DD_NOT_FOUND;
		}
		if (b == NULL)
		{
			st->virtual_line = line;
		}
		else
		{
			const int32_t col = action->number > 0.0 ? (int32_t)ui_clampd(action->number, 0.0, 2147483647.0) : 0;
			const int32_t x = txt_buffer_calc_offset_approx(b, (int32_t)line, col);
			txt_buffer_move_to(b, code_loc(x, (int32_t)line), action->extend != 0);
		}
		code_moved(ic, st, &g, false);
		return DD_OK;
	}
	case UI_DO_SET_TEXT:
	{
		const dd_string text = code_without_cr(c, action->text);
		if (!code_editable(c, st))
		{
			return DD_ACCESS_DENIED;
		}
		if (!txt_utf8_valid(text))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (text.p == NULL && action->text.len != 0)
		{
			return DD_NO_MEMORY;
		}
		const uint64_t before = txt_buffer_revision(b);
		const txt_selection sel = txt_buffer_selection(b);
		txt_buffer_select(b, txt_buffer_all(b));
		if (text.len != 0 || txt_buffer_has_selection(b))
		{
			const dd_status status = text.len != 0 ? txt_buffer_edit_paste(b, text) : txt_buffer_edit_delete(b);
			if (status != DD_OK)
			{
				/* An edit refused leaves the text as it was, so the selection goes back too. */
				txt_buffer_select(b, sel);
				return status;
			}
			code_edited(ic, d, st, before, 0, false);
		}
		st->committed = txt_buffer_revision(b);
		(void)ui_emit(ic, (uint16_t)UI_EV_COMMIT, 0);
		return DD_OK;
	}
	case UI_DO_PRESS:
	{
		uint32_t i;
		for (i = 0; st->document.ranges != NULL && i < st->document.range_count; ++i)
		{
			const ui_text_range* rg = &st->document.ranges[i];
			if (rg->kind == (uint32_t)UI_RANGE_LINK && (uint64_t)rg->value == action->key)
			{
				code_follow(ic, st, i);
				return DD_OK;
			}
		}
		for (i = 0; st->document.annotations != NULL && i < st->document.annotation_count; ++i)
		{
			const ui_annotation* a = &st->document.annotations[i];
			if (action->key != 0 && (uint64_t)a->value == action->key)
			{
				(void)ui_emit(ic, (uint16_t)UI_EV_PRESS, a->value);
				return DD_OK;
			}
		}
		return action->key == 0 ? DD_UNSUPPORTED : DD_NOT_FOUND;
	}
	case UI_DO_CONTEXT:
	{
		const ld_rectf caret = code_cursor_view(st, &g);
		code_emit_context(ic, st, b != NULL ? (uint64_t)txt_buffer_cursor(b).y : st->virtual_line,
		                  ui_pointf(caret.x, caret.y + caret.height));
		return DD_OK;
	}
	default: return DD_UNSUPPORTED;
	}
}

static void code_close(ui_ctx* c, const ui_def* d, void* state)
{
	ui_code_state* st = (ui_code_state*)state;
	(void)d;
	code_completion_close(c, st);
	code_cache_close(st);
	st->composing = 0;
	st->selecting = 0;
	st->minimap_drag = 0;
}

static const ui_kind_ops code_ops = {
	.kind = (uint32_t)UI_CODE,
	.state_size = (uint32_t)sizeof(ui_code_state),
	.state_align = (uint32_t)_Alignof(ui_code_state),
	.flags = (uint32_t)(UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_WHEEL | UI_KIND_BINDS |
                        UI_KIND_TEXT_INPUT),
	.role = (uint32_t)UI_ROLE_DOCUMENT,
	.check = code_check,
	.init = code_init,
	.update = code_update,
	.measure = code_measure,
	.arrange = code_arrange,
	.paint = code_paint,
	.input = code_input,
	.command = code_command,
	.popup = code_popup,
	.bind = code_bind,
	.reveal = code_reveal,
	.snapshot = code_snapshot,
	.act = code_act,
	.close = code_close,
};

const ui_kind_ops* ui_ops_code(void)
{
	return &code_ops;
}
