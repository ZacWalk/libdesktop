// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_DIFF - two text buffers and the hunks between them (ui_bind_diff), side by side - the left's lines beside
// the right's, a changed run's lines paired and the shorter side filled - or unified, one column with removed lines
// above the added ones. Lines are set in the code face, coloured by the built-in highlighters, the changed part of a
// changed pair tinted again; a hunk's rows are tinted by what it is. The keyboard moves a caret row and selects rows
// of one side, which copy; F7 and Shift+F7 (and Find Next and Previous) move between changes; the bar between the
// sides is dragged.
//
// What the view hears:
//   UI_EV_SELECT   the caret row or the current hunk moved: item the current hunk + 1 (0: none), in.selection's focus
//                  and anchor the caret's and the anchor's rows, count the rows selected (0: the caret's row alone)
//   UI_EV_OPEN     a row opened - a double click, Enter: item its line + 1 on its side, in.value the side, 0 the left
//   UI_EV_CONTEXT  the secondary button: item the line + 1, in.point where
//   UI_EV_VIEW     the rows shown changed: item the first row shown + 1

#include "controls_internal.h"

#include "libdesktop/text/syntax.h"

#include <math.h>
#include <string.h>

enum
{
	DIFF_RUNS = 1024, /* the styled runs a line is drawn with */
	DIFF_LIGHTS = 2048,
	DIFF_COOKIE_REACH = 2000,   /* the lines above the first shown the highlighter starts from */
	DIFF_SNAPSHOT_TEXT = 16384, /* the text of the rows shown a snapshot takes */
	DIFF_MAP_BUDGET = 65536,    /* the lines the minimap highlights between its samples in a paint */
	DIFF_MAP_COLUMNS = 120,     /* the columns a side's width in the minimap stands for */
	DIFF_DIVIDER = 4            /* the bar between the sides, in dips */
};

enum
{
	DIFF_LEFT = 0,
	DIFF_RIGHT = 1
};

/* Where a diff's parts lie. */
typedef struct diff_geo
{
	ld_rectf bounds;
	ld_rectf text; /* both sides, the viewport the rows show in */
	ld_rectf bars; /* with the scroll bars' room */
	ld_rectf map;
	float map_row;
	float cw;
	float rh;
	float numbers; /* one side's line numbers' column */
	float pad;
	float side_x[2]; /* where each side's text begins, before scrolling */
	float side_w[2]; /* and its width */
	float divider;   /* side by side: the bar's left edge */
	uint32_t rows;
	uint32_t reserved;
	draw_font font;
	bool unified;
} diff_geo;

/* A row: the hunk it is in, and the line it shows of each side, or none (UINT32_MAX). */
typedef struct diff_row
{
	uint32_t hunk;
	uint32_t offset;
	uint32_t line[2];
	uint32_t kind; /* UI_HUNK_* */
	uint32_t side; /* unified: the side its one line is of */
} diff_row;

/* What a row needs while it is drawn. */
typedef struct diff_work
{
	uint8_t* text;
	uint32_t* map;
	uint32_t* cols;
	txt_block* runs;
	draw_text_highlight* lights;
	size_t cap;
} diff_work;

/* ---- Rows ----------------------------------------------------------------------------------------------------- */

static float diff_scale(const ui_ctx* c)
{
	return c->scale > 0.0f ? c->scale : 1.0f;
}

static uint64_t diff_hunk_rows(const ui_hunk* h, bool unified)
{
	if (unified)
	{
		return h->kind == (uint32_t)UI_HUNK_SAME ? (uint64_t)h->left_count
		                                         : (uint64_t)h->left_count + (uint64_t)h->right_count;
	}
	return h->left_count > h->right_count ? (uint64_t)h->left_count : (uint64_t)h->right_count;
}

static uint32_t diff_total_rows(const ui_diff_state* st, bool unified)
{
	uint64_t rows = 0;
	uint32_t i;
	for (i = 0; st->diff.hunks != NULL && i < st->diff.hunk_count; ++i)
	{
		rows += diff_hunk_rows(&st->diff.hunks[i], unified);
	}
	return rows > (uint64_t)INT32_MAX ? (uint32_t)INT32_MAX : (uint32_t)rows;
}

typedef struct diff_cursor
{
	uint32_t hunk;
	uint64_t hunk_start;
} diff_cursor;

static void diff_row_fill(const ui_hunk* h, uint32_t hunk_index, bool unified, uint64_t k64, diff_row* out)
{
	const uint32_t k = k64 > UINT32_MAX ? UINT32_MAX : (uint32_t)k64;
	out->hunk = hunk_index;
	out->offset = k;
	out->kind = h->kind;
	out->line[DIFF_LEFT] = UINT32_MAX;
	out->line[DIFF_RIGHT] = UINT32_MAX;
	out->side = DIFF_LEFT;
	if (!unified)
	{
		if (k < h->left_count)
		{
			out->line[DIFF_LEFT] = h->left_first + k;
		}
		if (k < h->right_count)
		{
			out->line[DIFF_RIGHT] = h->right_first + k;
		}
	}
	else if (h->kind == (uint32_t)UI_HUNK_SAME)
	{
		out->line[DIFF_LEFT] = h->left_first + k;
		out->line[DIFF_RIGHT] = k < h->right_count ? h->right_first + k : UINT32_MAX;
	}
	else if (k < h->left_count)
	{
		out->line[DIFF_LEFT] = h->left_first + k;
	}
	else
	{
		out->line[DIFF_RIGHT] = h->right_first + (k - h->left_count);
		out->side = DIFF_RIGHT;
	}
}

/* Advances cur from its current hunk to row (row must be >= cur->hunk_start); false past the last. */
static bool diff_cursor_next(const ui_diff_state* st, bool unified, uint32_t row, diff_cursor* cur, diff_row* out)
{
	while (st->diff.hunks != NULL && cur->hunk < st->diff.hunk_count)
	{
		const ui_hunk* h = &st->diff.hunks[cur->hunk];
		const uint64_t rows = diff_hunk_rows(h, unified);
		if ((uint64_t)row < cur->hunk_start + rows)
		{
			diff_row_fill(h, cur->hunk, unified, (uint64_t)row - cur->hunk_start, out);
			return true;
		}
		cur->hunk_start += rows;
		cur->hunk += 1;
	}
	return false;
}

static bool diff_cursor_seek(const ui_diff_state* st, bool unified, uint32_t row, diff_cursor* cur, diff_row* out)
{
	cur->hunk = 0;
	cur->hunk_start = 0;
	return diff_cursor_next(st, unified, row, cur, out);
}

/* What row shows; false past the last. */
static bool diff_row_at(const ui_diff_state* st, bool unified, uint32_t row, diff_row* out)
{
	diff_cursor cur;
	return diff_cursor_seek(st, unified, row, &cur, out);
}

/* The first row of hunk index. */
static uint32_t diff_hunk_start(const ui_diff_state* st, bool unified, uint32_t index)
{
	uint64_t at = 0;
	uint32_t i;
	for (i = 0; st->diff.hunks != NULL && i < index && i < st->diff.hunk_count; ++i)
	{
		at += diff_hunk_rows(&st->diff.hunks[i], unified);
	}
	return at > (uint64_t)INT32_MAX ? (uint32_t)INT32_MAX : (uint32_t)at;
}

static const txt_buffer* diff_buffer(const ui_diff_state* st, uint32_t side)
{
	return side == DIFF_LEFT ? st->diff.left : st->diff.right;
}

static dd_string diff_line(const ui_diff_state* st, uint32_t side, uint32_t line)
{
	const txt_buffer* b = diff_buffer(st, side);
	if (b == NULL || line == UINT32_MAX || (size_t)line >= txt_buffer_line_count(b))
	{
		return dd_string_make(NULL, 0);
	}
	return txt_buffer_line(b, line);
}

static txt_language diff_language(const ui_diff_state* st)
{
	return st->diff.language < (uint32_t)TXT_LANG_COUNT ? (txt_language)st->diff.language : TXT_LANG_PLAIN;
}

static uint32_t diff_tab(const ui_diff_state* st)
{
	const txt_buffer* b = st->diff.left != NULL ? st->diff.left : st->diff.right;
	const int32_t tab = b != NULL ? txt_buffer_tab_size(b) : 4;
	return tab > 0 ? (uint32_t)tab : 4u;
}

static uint32_t diff_digits(const ui_diff_state* st)
{
	size_t lines = 0;
	if (st->diff.left != NULL)
	{
		lines = txt_buffer_line_count(st->diff.left);
	}
	if (st->diff.right != NULL && txt_buffer_line_count(st->diff.right) > lines)
	{
		lines = txt_buffer_line_count(st->diff.right);
	}
	const uint32_t digits = ui_ctrl_u64_digits((uint64_t)lines);
	return digits < 3u ? 3u : digits;
}

/* ---- The geometry --------------------------------------------------------------------------------------------- */

/* The code face: its font, a column's width and a row's height. */
static void diff_metrics(ui_ctx* c, draw_font* font, float* cw, float* rh)
{
	ui_cell_metrics cell;
	*font = ui_font(c, UI_FACE_CODE);
	*cw = 8.0f;
	*rh = 16.0f;
	if (ui_text_cell_metrics(c, UI_FACE_CODE, 100, &cell) && cell.width > 0.0f && cell.height > 0.0f)
	{
		*cw = cell.width;
		*rh = cell.height;
	}
}

/* The widest line of either side, in columns: what the content's width is from, found as the diff is bound. */
static uint32_t diff_widest(const ui_diff_state* st)
{
	uint32_t widest = 0;
	uint32_t side;
	for (side = 0; side < 2; ++side)
	{
		const txt_buffer* b = diff_buffer(st, side);
		const size_t lines = b != NULL ? txt_buffer_line_count(b) : 0;
		size_t l;
		for (l = 0; l < lines && l <= (size_t)INT32_MAX; ++l)
		{
			const dd_string text = txt_buffer_line(b, l);
			const int32_t bytes = text.len > (size_t)INT32_MAX ? INT32_MAX : (int32_t)text.len;
			const int32_t cols = txt_buffer_calc_offset(b, (int32_t)l, bytes);
			if (cols > 0 && (uint32_t)cols > widest)
			{
				widest = (uint32_t)cols;
			}
		}
	}
	return widest;
}

static void diff_sides(const ui_diff_state* st, float text_w, diff_geo* g)
{
	const ld_rectf bounds = g->bounds;
	if (g->unified)
	{
		g->side_x[DIFF_LEFT] = bounds.x + 2.0f * g->numbers + 2.0f * g->cw;
		g->side_w[DIFF_LEFT] = ui_maxf(0.0f, bounds.x + text_w - g->side_x[DIFF_LEFT]);
		g->side_x[DIFF_RIGHT] = g->side_x[DIFF_LEFT];
		g->side_w[DIFF_RIGHT] = g->side_w[DIFF_LEFT];
	}
	else
	{
		const float share = st->split > 0.05f && st->split < 0.95f ? st->split : 0.5f;
		const float half = floorf(text_w * share);
		g->divider = bounds.x + half - (float)DIFF_DIVIDER * 0.5f;
		g->side_x[DIFF_LEFT] = bounds.x + g->numbers;
		g->side_w[DIFF_LEFT] = ui_maxf(0.0f, g->divider - g->side_x[DIFF_LEFT]);
		g->side_x[DIFF_RIGHT] = g->divider + (float)DIFF_DIVIDER + g->numbers;
		g->side_w[DIFF_RIGHT] = ui_maxf(0.0f, bounds.x + text_w - g->side_x[DIFF_RIGHT]);
	}
}

static void diff_geometry(ui_ctx* c, ui_diff_state* st, ld_rectf bounds, bool set, diff_geo* g)
{
	const float bar = (float)c->theme->metrics.scroll_bar;
	memset(g, 0, sizeof *g);
	g->unified = st->unified != 0;
	diff_metrics(c, &g->font, &g->cw, &g->rh);
	g->pad = floorf(g->cw * 0.5f);
	g->numbers = (float)(diff_digits(st) + 1) * g->cw;
	g->rows = diff_total_rows(st, g->unified);
	if (st->minimap != 0)
	{
		const float width = ui_ctrl_document_map(c->theme, bounds.width);
		bounds.width -= width;
		g->map = ui_rectf(bounds.x + bounds.width, bounds.y, width, bounds.height);
		g->map_row = g->rows != 0 ? ui_minf(2.0f, bounds.height / (float)g->rows) : 0.0f;
	}
	g->bounds = bounds;
	const float content_w = 2.0f * g->pad + (float)(st->columns + 1) * g->cw;
	const double content_h = (double)g->rows * (double)g->rh;
	const bool vbar = content_h > (double)bounds.height;
	float text_w = ui_maxf(0.0f, bounds.width - (vbar ? bar : 0.0f));
	diff_sides(st, text_w, g);
	const bool hbar = content_w > ui_minf(g->side_w[DIFF_LEFT], g->side_w[DIFF_RIGHT]);
	const float text_h = ui_maxf(0.0f, bounds.height - (hbar ? bar : 0.0f));
	if (!vbar && content_h > (double)text_h)
	{
		text_w = ui_maxf(0.0f, bounds.width - bar);
		diff_sides(st, text_w, g);
	}
	g->bars = bounds;
	g->text = ui_rectf(bounds.x, bounds.y, text_w, text_h);
	if (set)
	{
		const float viewport = ui_minf(g->side_w[DIFF_LEFT], g->side_w[DIFF_RIGHT]);
		ui_scroller_extend(&st->scroll, (ui_scroll_size){(double)content_w, content_h},
		                   ui_sizef(viewport, g->text.height), (uint8_t)(UI_AXIS_X | UI_AXIS_Y));
		st->rows = g->rows;
		st->cell_width = g->cw;
		st->row_height = g->rh;
		st->numbers = g->numbers;
		st->first_row = g->rh > 0.0f && st->scroll.offset.y > 0.0 ? (uint32_t)(st->scroll.offset.y / (double)g->rh) : 0;
	}
}

static uint32_t diff_top_row(const ui_diff_state* st, const diff_geo* g)
{
	return g->rh > 0.0f && st->scroll.offset.y > 0.0 ? (uint32_t)(st->scroll.offset.y / (double)g->rh) : 0;
}

/* ---- Expanding a line ----------------------------------------------------------------------------------------- */

static bool diff_work_make(ui_ctx* c, uint32_t cols, diff_work* k)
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
	k->runs = (txt_block*)dd_arena_array(c->scratch, DIFF_RUNS, sizeof(txt_block), _Alignof(txt_block));
	k->lights = (draw_text_highlight*)dd_arena_array(c->scratch, DIFF_LIGHTS, sizeof(draw_text_highlight),
	                                                 _Alignof(draw_text_highlight));
	return k->text != NULL && k->map != NULL && k->cols != NULL && k->runs != NULL && k->lights != NULL;
}

/* The bytes of line that show from column col0 to col1, tabs as spaces, into the work's text, with where each lands;
   their range in *first and *last, and the columns they take in *cols. */
static dd_string diff_expand(diff_work* k, dd_string line, uint32_t tab, uint32_t col0, uint32_t col1, uint32_t* first,
                             uint32_t* last, uint32_t* cols)
{
	size_t i = 0;
	size_t out = 0;
	uint32_t col = 0;
	bool started = false;
	*first = 0;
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
		if (!started)
		{
			*first = (uint32_t)i;
			started = true;
		}
		for (j = i; j < next; ++j)
		{
			if (j - *first <= k->cap)
			{
				k->map[j - *first] = (uint32_t)out;
				k->cols[j - *first] = col > col0 ? col - col0 : 0;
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
	if (!started)
	{
		*first = (uint32_t)i;
	}
	*last = (uint32_t)i;
	*cols = col > col0 ? (col < col1 ? col : col1) - col0 : 0;
	if (*last - *first <= k->cap)
	{
		k->map[*last - *first] = (uint32_t)out;
		k->cols[*last - *first] = *cols;
	}
	return dd_string_make(k->text, out);
}

static uint32_t diff_text_at(const diff_work* k, uint32_t first, uint32_t last, size_t len, uint32_t b)
{
	if (b <= first)
	{
		return 0;
	}
	if (b >= last || b - first > k->cap)
	{
		return (uint32_t)len;
	}
	return k->map[b - first];
}

static uint32_t diff_cols_at(const diff_work* k, uint32_t first, uint32_t last, uint32_t cols, uint32_t b)
{
	if (b < first)
	{
		return 0;
	}
	if (b >= last || b - first > k->cap)
	{
		return cols;
	}
	return k->cols[b - first];
}

/* The bytes two lines share at their start and at their end, the start's first. */
static void diff_common(dd_string a, dd_string b, size_t* prefix, size_t* suffix)
{
	size_t p = 0;
	size_t s = 0;
	while (p < a.len && p < b.len && a.p[p] == b.p[p])
	{
		p += 1;
	}
	while (p > 0 && p < a.len && txt_utf8_is_continuation(a.p[p]))
	{
		p -= 1;
	}
	while (s < a.len - p && s < b.len - p && a.p[a.len - 1 - s] == b.p[b.len - 1 - s])
	{
		s += 1;
	}
	while (s > 0 && txt_utf8_is_continuation(a.p[a.len - s]))
	{
		s -= 1;
	}
	*prefix = p;
	*suffix = s;
}

/* ---- Painting ------------------------------------------------------------------------------------------------- */

/* The highlighter's cookie line of side starts with, from DIFF_COOKIE_REACH lines above it. */
static uint64_t diff_cookie(const ui_diff_state* st, uint32_t side, uint32_t line)
{
	const txt_buffer* b = diff_buffer(st, side);
	const txt_language lang = diff_language(st);
	const size_t lines = b != NULL ? txt_buffer_line_count(b) : 0;
	txt_block_slice none;
	uint64_t cookie = 0;
	uint32_t l;
	size_t count = 0;
	none.p = NULL;
	none.len = 0;
	if (b == NULL || line == UINT32_MAX)
	{
		return 0;
	}
	for (l = line > DIFF_COOKIE_REACH ? line - DIFF_COOKIE_REACH : 0; l < line && (size_t)l < lines; ++l)
	{
		cookie = txt_highlight_line(lang, cookie, txt_buffer_line(b, l), none, &count);
	}
	return cookie;
}

/* What a row of a side draws: its ground, its text in its colours, the changed part of a pair tinted. */
typedef struct diff_cell
{
	dd_string text;
	uint32_t line;
	uint64_t cookie;
	ui_color ground;
	ui_color tint;      /* the changed part's */
	size_t change_from; /* its bytes */
	size_t change_to;
	bool selected;
} diff_cell;

static void diff_paint_text(ui_paint* p, diff_work* k, const diff_geo* g, const ui_diff_state* st,
                            const diff_cell* cell, float x, float width, float y, uint64_t* cookie)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* th = c->theme;
	const txt_language lang = diff_language(st);
	const float first_col = g->cw > 0.0f ? floorf((float)st->scroll.offset.x / g->cw) : 0.0f;
	const uint32_t col0 = first_col > 0.0f ? (uint32_t)first_col : 0;
	const uint32_t col1 = col0 + (g->cw > 0.0f ? (uint32_t)ceilf(width / g->cw) + 2 : 2);
	const float x0 = x + g->pad + (float)col0 * g->cw - (float)st->scroll.offset.x;
	txt_block_slice runs;
	size_t run_count = 0;
	size_t lights = 0;
	size_t i;
	uint32_t first = 0;
	uint32_t last = 0;
	uint32_t cols = 0;
	dd_string shown;
	runs.p = k->runs;
	runs.len = DIFF_RUNS;
	*cookie = txt_highlight_line(lang, *cookie, cell->text, runs, &run_count);
	shown = diff_expand(k, cell->text, diff_tab(st), col0, col1, &first, &last, &cols);
	if (cell->change_to > cell->change_from)
	{
		const uint32_t a = diff_cols_at(k, first, last, cols, (uint32_t)cell->change_from);
		const uint32_t z = diff_cols_at(k, first, last, cols, (uint32_t)cell->change_to);
		if (z > a)
		{
			ui_paint_rect(p, ui_rectf(x0 + (float)a * g->cw, y, (float)(z - a) * g->cw, g->rh), cell->tint);
		}
	}
	if (cell->selected && lights < DIFF_LIGHTS && shown.len != 0)
	{
		k->lights[lights].offset = 0;
		k->lights[lights].length = (uint32_t)shown.len;
		k->lights[lights].colour = ui_color_draw(th->code[TXT_STYLE_SEL_TEXT]);
		lights += 1;
	}
	for (i = 0; i < run_count && lights < DIFF_LIGHTS; ++i)
	{
		const size_t from = k->runs[i].pos;
		const size_t to = i + 1 < run_count ? k->runs[i + 1].pos : cell->text.len;
		const uint32_t a = diff_text_at(k, first, last, shown.len, (uint32_t)from);
		const uint32_t z = diff_text_at(k, first, last, shown.len, (uint32_t)to);
		const uint32_t style = (uint32_t)k->runs[i].style;
		if (z > a)
		{
			k->lights[lights].offset = a;
			k->lights[lights].length = z - a;
			k->lights[lights].colour = ui_color_draw(
				style < (uint32_t)UI_CODE_STYLES ? th->code[style] : th->code[TXT_STYLE_NORMAL_TEXT]);
			lights += 1;
		}
	}
	if (shown.len != 0 && g->font != 0 && c->host != NULL && c->host->text != NULL)
	{
		const draw_text_layout* layout = NULL;
		if (draw_text_layout_build(c->host->text, c->scratch, g->font, DRAW_TEXT_SINGLE_LINE, shown, INT32_MAX, 0,
		                           &layout) == DD_OK &&
		    layout != NULL)
		{
			draw_highlight_view view;
			view.p = k->lights;
			view.len = lights;
			ui_paint_layout(p, layout, ui_pointf(x0, y), th->code[TXT_STYLE_NORMAL_TEXT], view);
		}
	}
}

/* A line's number, right-aligned in a column of width ending at x + width. */
static void diff_paint_number(ui_paint* p, const diff_geo* g, uint32_t line, float x, float width, float y,
                              ui_color color)
{
	ui_ctx* c = ui_paint_base(p);
	uint8_t digits[24];
	ld_string_buf number = ld_string_buf_make(dd_slice_u8_make(digits, sizeof digits));
	const draw_text_layout* layout = NULL;
	draw_highlight_view none;
	if (line == UINT32_MAX || g->font == 0 || c->host == NULL || c->host->text == NULL)
	{
		return;
	}
	ld_string_buf_add_u64(&number, (uint64_t)line + 1);
	if (draw_text_layout_build(c->host->text, c->scratch, g->font, DRAW_TEXT_SINGLE_LINE_FAR,
	                           ld_string_buf_text(&number), (int32_t)(width * diff_scale(c)), 0, &layout) != DD_OK ||
	    layout == NULL)
	{
		return;
	}
	none.p = NULL;
	none.len = 0;
	ui_paint_layout(p, layout, ui_pointf(x, y), color, none);
}

/* Whether row is among those selected: the rows from the anchor's to the caret's, when they are not the same row. */
static bool diff_row_selected(const ui_diff_state* st, uint32_t row)
{
	const uint32_t a = st->anchor_row < st->caret_row ? st->anchor_row : st->caret_row;
	const uint32_t z = st->anchor_row < st->caret_row ? st->caret_row : st->anchor_row;
	return a != z && row >= a && row <= z;
}

/* Where the minimap's highlighter has got to down a side: the state line begins with. */
typedef struct diff_walk
{
	uint32_t line;
	uint64_t cookie;
} diff_walk;

/* The styled runs of a line, in the work's runs. Lines asked for in order are each highlighted once; past the budget
   a line is coloured as if nothing above it were open. */
static size_t diff_map_runs(const ui_diff_state* st, uint32_t side, uint32_t line, diff_work* k, diff_walk* walk,
                            uint32_t* budget)
{
	const txt_language lang = diff_language(st);
	size_t count = 0;
	for (; walk->line < line && *budget != 0; walk->line += 1, *budget -= 1)
	{
		walk->cookie = txt_highlight_line(lang, walk->cookie, diff_line(st, side, walk->line),
		                                  (txt_block_slice){NULL, 0}, &count);
	}
	if (walk->line != line) walk->cookie = 0;
	walk->cookie = txt_highlight_line(lang, walk->cookie, diff_line(st, side, line),
	                                  (txt_block_slice){k->runs, DIFF_RUNS}, &count);
	walk->line = line + 1;
	return count;
}

/* A line's row of the minimap: each run of bytes that are not white, in one style, is a stroke. */
static void diff_paint_map_line(ui_paint* p, const ui_theme* th, dd_string line, txt_block_slice runs, uint32_t tab,
                                ld_rectf row)
{
	const float col_w = row.width / (float)DIFF_MAP_COLUMNS;
	uint32_t col = 0;
	uint32_t from = 0;
	uint32_t style = UINT32_MAX; /* the stroke's; UINT32_MAX: none */
	size_t run = 0;
	for (size_t b = 0;;)
	{
		const bool more = b < line.len && col < (uint32_t)DIFF_MAP_COLUMNS;
		uint32_t here = UINT32_MAX;
		if (more && line.p[b] != ' ' && line.p[b] != '\t')
		{
			while (run + 1 < runs.len && runs.p[run + 1].pos <= b) ++run;
			here = run < runs.len && runs.p[run].pos <= b && (uint32_t)runs.p[run].style < (uint32_t)UI_CODE_STYLES
			           ? (uint32_t)runs.p[run].style
			           : (uint32_t)TXT_STYLE_NORMAL_TEXT;
		}
		if (here != style)
		{
			if (style != UINT32_MAX)
			{
				ui_paint_rect(p, ui_rectf(row.x + (float)from * col_w, row.y, (float)(col - from) * col_w, row.height),
				              ui_ctrl_color_fade(th->code[style], 0.7f));
			}
			from = col;
			style = here;
		}
		if (!more) break;
		col += line.p[b] == '\t' ? ui_ctrl_tab_advance(col, tab) : 1u;
		b = txt_utf8_step(line, b);
	}
}

/* The minimap: a sample of the rows in their colours, the changes, and the band of what shows. k: NULL for no text. */
static void diff_paint_map(ui_paint* p, const ui_diff_state* st, const diff_geo* g, diff_work* k)
{
	const ui_ctx* c = ui_paint_base(p);
	const ui_theme* th = c->theme;
	const ld_rectf map = g->map;
	if (map.width <= 0.0f || !ui_paint_clip_push(p, map)) return;
	ui_paint_part(p, UINT64_MAX - 2, map);
	ui_paint_rect(p, map, th->minimap);
	if (g->map_row > 0.0f && g->rh > 0.0f)
	{
		const float pixel = 1.0f / diff_scale(c);
		const float step = ui_maxf(pixel, g->map_row);
		const float width = g->unified ? map.width : map.width * 0.5f;
		const uint32_t tab = diff_tab(st);
		uint32_t budget = DIFF_MAP_BUDGET;
		diff_walk walk[2] = {{0, 0}, {0, 0}};
		diff_cursor cur = {0};
		/* Sample text at screen resolution, but keep even a single changed line between samples. */
		for (float y = 0; k != NULL && y < (float)g->rows * g->map_row; y += step)
		{
			diff_row r;
			if (!diff_cursor_next(st, g->unified, (uint32_t)(y / g->map_row), &cur, &r)) break;
			for (uint32_t side = 0; side < 2; ++side)
			{
				if (g->unified && side != r.side) continue;
				const dd_string line = diff_line(st, side, r.line[side]);
				if (line.len == 0) continue;
				const float x = map.x + (g->unified ? 0.0f : (float)side * width);
				const size_t runs = diff_map_runs(st, side, r.line[side], k, &walk[side], &budget);
				diff_paint_map_line(p, th, line, (txt_block_slice){k->runs, runs}, tab,
				                    ui_rectf(x, map.y + y, width, pixel));
			}
		}
		uint64_t row = 0;
		float last[2] = {-1.0f, -1.0f};
		for (uint32_t i = 0; i < st->diff.hunk_count && row < g->rows; ++i)
		{
			const ui_hunk* h = &st->diff.hunks[i];
			if (h->kind != UI_HUNK_SAME)
			{
				for (uint32_t side = 0; side < 2; ++side)
				{
					const uint32_t count = side == DIFF_LEFT ? h->left_count : h->right_count;
					if (count == 0) continue;
					const uint64_t start = row + (g->unified && side == DIFF_RIGHT ? h->left_count : 0);
					const float y = floorf((float)start * g->map_row / pixel) * pixel;
					const float end = ceilf((float)(start + count) * g->map_row / pixel) * pixel;
					const float top = ui_maxf(y, last[side]);
					if (end <= top) continue;
					const float x = map.x + (g->unified ? 0.0f : (float)side * width);
					ui_paint_rect(p, ui_rectf(x, map.y + top, width, end - top),
					              side == DIFF_LEFT ? th->removed : th->added);
					last[side] = end;
				}
			}
			row += diff_hunk_rows(h, g->unified);
		}
		const float band = ui_minf(map.height, ui_maxf(2.0f, g->text.height / g->rh * g->map_row));
		const float top = (float)(st->scroll.offset.y / (double)g->rh * (double)g->map_row);
		ui_paint_part(p, UINT64_MAX - 3, map);
		ui_paint_rect(p, ui_rectf(map.x, map.y + ui_minf(top, map.height - band), map.width, band), th->minimap_view);
	}
	ui_paint_clip_pop(p);
}

static void diff_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_diff_state* st = (ui_diff_state*)state;
	const ui_theme* th = c->theme;
	const bool focused = ui_ctx_focused(c) && ui_ctx_window_active(c);
	diff_geo g;
	diff_work k;
	uint32_t row;
	uint64_t cookie[2] = {0, 0};
	uint32_t next_line[2] = {UINT32_MAX, UINT32_MAX};
	float y;
	(void)d;
	diff_geometry(c, st, st->control.bounds, false, &g);
	ui_paint_rect(p, g.bars, th->code[TXT_STYLE_NORMAL_BKGND]);
	if (!g.unified)
	{
		ui_paint_rect(p, ui_rectf(g.bounds.x, g.text.y, g.numbers, g.text.height), th->gutter);
		ui_paint_rect(p, ui_rectf(g.divider + (float)DIFF_DIVIDER, g.text.y, g.numbers, g.text.height), th->gutter);
		const ld_rectf bar = ui_rectf(g.divider, g.text.y, (float)DIFF_DIVIDER, g.text.height);
		ui_core_paint_rail(p, bar, bar, false, st->split_drag != 0 || ui_ctx_cursor_is(c, UI_CURSOR_SIZE_H));
	}
	else
	{
		ui_paint_rect(p, ui_rectf(g.bounds.x, g.text.y, 2.0f * g.numbers, g.text.height), th->gutter);
	}
	if (g.rows == 0 || g.rh <= 0.0f || !diff_work_make(c, (uint32_t)(g.bounds.width / ui_maxf(g.cw, 1.0f)) + 4, &k))
	{
		ui_scroller_paint(p, &st->scroll, g.bars);
		diff_paint_map(p, st, &g, NULL);
		return;
	}
	diff_cursor cur;
	cur.hunk = 0;
	cur.hunk_start = 0;
	row = diff_top_row(st, &g);
	y = g.text.y + (float)((double)row * (double)g.rh - st->scroll.offset.y);
	{
		diff_row first;
		if (diff_cursor_seek(st, g.unified, row, &cur, &first))
		{
			const ui_hunk* h = &st->diff.hunks[first.hunk];
			const uint32_t lk = first.offset < h->left_count ? first.offset : h->left_count;
			const uint32_t rk = g.unified ? (first.offset > h->left_count ? first.offset - h->left_count : 0)
			                              : (first.offset < h->right_count ? first.offset : h->right_count);
			next_line[DIFF_LEFT] = h->left_first + lk;
			next_line[DIFF_RIGHT] = h->right_first + (h->kind == (uint32_t)UI_HUNK_SAME && g.unified ? lk : rk);
			cookie[DIFF_LEFT] = diff_cookie(st, DIFF_LEFT, next_line[DIFF_LEFT]);
			cookie[DIFF_RIGHT] = diff_cookie(st, DIFF_RIGHT, next_line[DIFF_RIGHT]);
		}
	}
	if (ui_paint_clip_push(p, g.text))
	{
		for (; row < g.rows && y < g.text.y + g.text.height; ++row, y += g.rh)
		{
			diff_row r;
			uint32_t side;
			dd_string text[2];
			size_t prefix = 0;
			size_t suffix = 0;
			const bool selected = diff_row_selected(st, row);
			bool current;
			if (!diff_cursor_next(st, g.unified, row, &cur, &r))
			{
				break;
			}
			current = st->hunk == r.hunk + 1 && r.kind != (uint32_t)UI_HUNK_SAME;
			ui_paint_part(p, (uint64_t)row + 1, ui_rectf(g.bounds.x, y, g.bounds.width, g.rh));
			text[DIFF_LEFT] = diff_line(st, DIFF_LEFT, r.line[DIFF_LEFT]);
			text[DIFF_RIGHT] = diff_line(st, DIFF_RIGHT, r.line[DIFF_RIGHT]);
			if (r.kind == (uint32_t)UI_HUNK_CHANGED && r.line[DIFF_LEFT] != UINT32_MAX &&
			    r.line[DIFF_RIGHT] != UINT32_MAX && !g.unified)
			{
				diff_common(text[DIFF_LEFT], text[DIFF_RIGHT], &prefix, &suffix);
			}
			if (row == st->caret_row && focused)
			{
				ui_paint_rect(p, ui_rectf(g.bounds.x, y, g.text.width, g.rh), th->current_line);
			}
			for (side = 0; side < 2; ++side)
			{
				const bool shows = g.unified ? (r.kind == (uint32_t)UI_HUNK_SAME ? side == DIFF_LEFT : side == r.side)
				                             : true;
				const float x = g.side_x[side];
				const float w = g.side_w[side];
				diff_cell cell;
				if (!shows)
				{
					if (g.unified && r.line[side] != UINT32_MAX && next_line[side] == r.line[side])
					{
						/* A line both sides share shows once, the left's: the right's highlighter keeps pace. */
						txt_block_slice none;
						size_t count = 0;
						none.p = NULL;
						none.len = 0;
						cookie[side] = txt_highlight_line(diff_language(st), cookie[side], text[side], none, &count);
						next_line[side] = r.line[side] + 1;
					}
					continue;
				}
				memset(&cell, 0, sizeof cell);
				cell.line = r.line[side];
				cell.text = text[side];
				if (cell.line == UINT32_MAX)
				{
					ui_paint_rect(p, ui_rectf(x - g.numbers, y, w + g.numbers, g.rh), th->panel);
					continue;
				}
				if (r.kind != (uint32_t)UI_HUNK_SAME)
				{
					cell.ground = side == DIFF_LEFT ? th->removed : th->added;
				}
				cell.tint = cell.ground;
				if (prefix + suffix < cell.text.len && r.kind == (uint32_t)UI_HUNK_CHANGED && !g.unified)
				{
					cell.change_from = prefix;
					cell.change_to = cell.text.len - suffix;
				}
				cell.selected = selected && (g.unified || side == st->side);
				if (cell.ground != 0)
				{
					ui_paint_rect(p,
					              ui_rectf(g.unified ? g.bounds.x : x - g.numbers, y,
					                       g.unified ? g.text.width : w + g.numbers, g.rh),
					              cell.ground);
				}
				if (cell.selected)
				{
					ui_paint_rect(p, ui_rectf(x, y, w, g.rh), th->code[TXT_STYLE_SEL_BKGND]);
				}
				if (ui_paint_clip_push(p, ui_rectf(x, y, w, g.rh)))
				{
					uint64_t* ck = &cookie[side];
					if (next_line[side] != cell.line)
					{
						*ck = diff_cookie(st, side, cell.line);
					}
					diff_paint_text(p, &k, &g, st, &cell, x, w, y, ck);
					next_line[side] = cell.line + 1;
					ui_paint_clip_pop(p);
				}
				if (g.unified)
				{
					static const uint8_t plus[] = {'+'};
					static const uint8_t minus[] = {'-'};
					const float number_w = g.numbers - g.cw * 0.5f;
					const ld_rectf sign = ui_rectf(g.bounds.x + 2.0f * g.numbers, y, 2.0f * g.cw, g.rh);
					diff_paint_number(p, &g, r.line[DIFF_LEFT], g.bounds.x, number_w, y, th->gutter_text);
					diff_paint_number(p, &g, r.line[DIFF_RIGHT], g.bounds.x + g.numbers, number_w, y, th->gutter_text);
					if (r.kind != (uint32_t)UI_HUNK_SAME)
					{
						(void)ui_paint_text(p, sign, UI_FACE_CODE,
						                    side == DIFF_LEFT ? dd_string_make(minus, 1) : dd_string_make(plus, 1),
						                    th->text_muted, (uint32_t)UI_JUSTIFY_CENTRE, false);
					}
				}
				else
				{
					diff_paint_number(p, &g, cell.line, x - g.numbers, g.numbers - g.cw * 0.5f, y, th->gutter_text);
				}
			}
			if (current)
			{
				ui_paint_rect(p, ui_rectf(g.bounds.x, y, 3.0f, g.rh), th->accent);
			}
		}
		ui_paint_clip_pop(p);
	}
	ui_paint_part(p, UINT64_MAX - 1, g.bars);
	ui_scroller_paint(p, &st->scroll, g.bars);
	diff_paint_map(p, st, &g, &k);
}

/* ---- Moving and selecting ------------------------------------------------------------------------------------- */

static void diff_emit_select(ui_input_ctx* ic, const ui_diff_state* st)
{
	ui_event e;
	const uint32_t a = st->anchor_row < st->caret_row ? st->anchor_row : st->caret_row;
	const uint32_t z = st->anchor_row < st->caret_row ? st->caret_row : st->anchor_row;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_SELECT;
	e.item = st->hunk;
	e.in.selection.focus = st->caret_row;
	e.in.selection.anchor = st->anchor_row;
	e.in.selection.count = st->rows != 0 && a != z ? z - a + 1 : 0;
	(void)ui_emit_event(ic, &e);
}

/* The caret row moved to row: the hunk it is in becomes the current one, the row shows, and the view hears it. */
static void diff_move(ui_input_ctx* ic, ui_diff_state* st, const diff_geo* g, int64_t row, bool extend)
{
	ui_ctx* c = ui_input_base(ic);
	diff_row r;
	if (g->rows == 0)
	{
		return;
	}
	if (row < 0)
	{
		row = 0;
	}
	if (row >= (int64_t)g->rows)
	{
		row = (int64_t)g->rows - 1;
	}
	st->caret_row = (uint32_t)row;
	if (!extend)
	{
		st->anchor_row = st->caret_row;
	}
	if (diff_row_at(st, g->unified, st->caret_row, &r))
	{
		st->hunk = r.hunk + 1;
		if (g->unified && r.kind != (uint32_t)UI_HUNK_SAME)
		{
			st->side = (uint8_t)r.side;
		}
	}
	if (ui_scroller_reveal_at(&st->scroll,
	                          (ui_scroll_point){st->scroll.offset.x, (double)st->caret_row * (double)g->rh},
	                          ui_sizef(1.0f, g->rh)))
	{
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, (uint64_t)diff_top_row(st, g) + 1);
	}
	ui_ctx_dirty(c);
	diff_emit_select(ic, st);
}

/* To the next change - a hunk that is not the same on both sides - after the current one, or the previous before it. */
static bool diff_step(ui_input_ctx* ic, ui_diff_state* st, const diff_geo* g, bool backwards)
{
	const uint32_t n = st->diff.hunks != NULL ? st->diff.hunk_count : 0;
	diff_row here;
	uint32_t from = 0;
	uint32_t i;
	if (diff_row_at(st, g->unified, st->caret_row, &here))
	{
		from = here.hunk;
	}
	for (i = 1; i <= n; ++i)
	{
		const uint32_t h = backwards ? (from + n - (i % n)) % n : (from + i) % n;
		if (st->diff.hunks[h].kind != (uint32_t)UI_HUNK_SAME && diff_hunk_rows(&st->diff.hunks[h], g->unified) != 0)
		{
			const uint32_t start = diff_hunk_start(st, g->unified, h);
			st->hunk = h + 1;
			diff_move(ic, st, g, start, false);
			(void)ui_scroller_reveal_at(&st->scroll,
			                            (ui_scroll_point){st->scroll.offset.x, (double)start * (double)g->rh},
			                            ui_sizef(1.0f, (float)diff_hunk_rows(&st->diff.hunks[h], g->unified) * g->rh));
			return true;
		}
	}
	return false;
}

/* The rows selected, on the side they are of, joined by line breaks, to the clipboard. */
static bool diff_copy(ui_input_ctx* ic, ui_diff_state* st, const diff_geo* g)
{
	ui_ctx* c = ui_input_base(ic);
	const uint32_t a = st->anchor_row < st->caret_row ? st->anchor_row : st->caret_row;
	const uint32_t z = st->anchor_row < st->caret_row ? st->caret_row : st->anchor_row;
	size_t need = 0;
	uint32_t row;
	uint8_t* out;
	size_t n = 0;
	bool any = false;
	diff_cursor cur;
	if (g->rows == 0)
	{
		return false;
	}
	cur.hunk = 0;
	cur.hunk_start = 0;
	for (row = a; row <= z && row < g->rows; ++row)
	{
		diff_row r;
		const uint32_t side = g->unified ? (uint32_t)DIFF_LEFT : (uint32_t)st->side;
		if (diff_cursor_next(st, g->unified, row, &cur, &r))
		{
			const uint32_t s = g->unified && r.line[DIFF_LEFT] == UINT32_MAX ? DIFF_RIGHT : side;
			need += diff_line(st, s, r.line[s]).len + 2;
		}
	}
	out = (uint8_t*)dd_arena_alloc_uninit(c->scratch, need != 0 ? need : 1, 1);
	if (out == NULL)
	{
		return true;
	}
	cur.hunk = 0;
	cur.hunk_start = 0;
	for (row = a; row <= z && row < g->rows; ++row)
	{
		diff_row r;
		const uint32_t side = g->unified ? (uint32_t)DIFF_LEFT : (uint32_t)st->side;
		if (diff_cursor_next(st, g->unified, row, &cur, &r))
		{
			const uint32_t s = g->unified && r.line[DIFF_LEFT] == UINT32_MAX ? DIFF_RIGHT : side;
			const dd_string line = diff_line(st, s, r.line[s]);
			if (r.line[s] == UINT32_MAX)
			{
				continue;
			}
			if (any && n + 2 <= need)
			{
				out[n] = '\r';
				out[n + 1] = '\n';
				n += 2;
			}
			if (line.len != 0 && n + line.len <= need)
			{
				memcpy(out + n, line.p, line.len);
				n += line.len;
			}
			any = true;
		}
	}
	ui_input_clipboard_set(ic, dd_string_make(out, n));
	return true;
}

/* The row and side at a point of the view. */
static uint32_t diff_row_of(const ui_diff_state* st, const diff_geo* g, ld_pointf at, uint8_t* side)
{
	const double dy = (double)at.y - (double)g->text.y + st->scroll.offset.y;
	const uint32_t row = dy > 0.0 && g->rh > 0.0f ? (uint32_t)(dy / (double)g->rh) : 0;
	*side = !g->unified && at.x >= g->divider + (float)DIFF_DIVIDER * 0.5f ? (uint8_t)DIFF_RIGHT : (uint8_t)DIFF_LEFT;
	return g->rows != 0 && row >= g->rows ? g->rows - 1 : row;
}

static bool diff_on_divider(const diff_geo* g, ld_pointf at)
{
	return !g->unified && at.x >= g->divider - 2.0f && at.x < g->divider + (float)DIFF_DIVIDER + 2.0f &&
	       at.y >= g->text.y && at.y < g->text.y + g->text.height;
}

static void diff_open(ui_input_ctx* ic, const ui_diff_state* st, const diff_geo* g, uint32_t row)
{
	diff_row r;
	if (diff_row_at(st, g->unified, row, &r))
	{
		const uint32_t shown = r.line[DIFF_LEFT] != UINT32_MAX ? (uint32_t)DIFF_LEFT : (uint32_t)DIFF_RIGHT;
		const uint32_t side = g->unified ? shown : (uint32_t)st->side;
		if (r.line[side] != UINT32_MAX)
		{
			(void)ui_emit_value(ic, (uint16_t)UI_EV_OPEN, (uint64_t)r.line[side] + 1, (int64_t)side);
		}
	}
}

/* Tells the view where the rows now start, where that is not before. */
static void diff_scrolled(ui_input_ctx* ic, const ui_diff_state* st, const diff_geo* g, uint32_t before)
{
	const uint32_t top = diff_top_row(st, g);
	if (top != before)
	{
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, (uint64_t)top + 1);
	}
}

static void diff_map_scroll(ui_input_ctx* ic, ui_diff_state* st, const diff_geo* g, ld_pointf at)
{
	if (g->map_row <= 0.0f) return;
	const double row = (double)(at.y - g->map.y) / (double)g->map_row;
	const double target = row * (double)g->rh - (double)g->text.height * 0.5;
	const uint32_t before = diff_top_row(st, g);
	if (ui_scroller_to(&st->scroll, (ui_scroll_point){st->scroll.offset.x, target}))
	{
		st->first_row = diff_top_row(st, g);
		if (before != st->first_row) (void)ui_emit(ic, (uint16_t)UI_EV_VIEW, (uint64_t)st->first_row + 1);
		ui_ctx_dirty(ui_input_base(ic));
	}
}

static bool diff_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_diff_state* st = (ui_diff_state*)state;
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	diff_geo g;
	(void)d;
	diff_geometry(c, st, st->control.bounds, true, &g);
	const uint32_t before = diff_top_row(st, &g);
	switch (in->kind)
	{
	case UI_IN_WHEEL:
		if (ui_scroller_input(ic, &st->scroll, g.bars, in))
		{
			diff_scrolled(ic, st, &g, before);
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	case UI_IN_POINTER_DOWN:
	{
		uint8_t side = 0;
		uint32_t row;
		if (ld_rectf_contains(g.map, in->at))
		{
			if (in->button != (uint16_t)UI_POINTER_LEFT) return false;
			ui_input_focus(ic);
			st->minimap_drag = 1;
			ui_input_capture(ic);
			diff_map_scroll(ic, st, &g, in->at);
			return true;
		}
		if (in->button == (uint16_t)UI_POINTER_LEFT && diff_on_divider(&g, in->at))
		{
			st->split_drag = 1;
			ui_ctx_dirty(c);
			ui_input_capture(ic);
			return true;
		}
		if (ui_scroller_input(ic, &st->scroll, g.bars, in))
		{
			diff_scrolled(ic, st, &g, before);
			ui_ctx_dirty(c);
			return true;
		}
		ui_input_focus(ic);
		row = diff_row_of(st, &g, in->at, &side);
		if (in->button == (uint16_t)UI_POINTER_RIGHT)
		{
			diff_row r;
			ui_event e;
			memset(&e, 0, sizeof e);
			e.type = (uint16_t)UI_EV_CONTEXT;
			e.in.point = in->at;
			if (diff_row_at(st, g.unified, row, &r) && r.line[side] != UINT32_MAX)
			{
				e.item = (uint64_t)r.line[side] + 1;
			}
			(void)ui_emit_event(ic, &e);
			return true;
		}
		if (in->button != (uint16_t)UI_POINTER_LEFT || g.rows == 0)
		{
			return in->button == (uint16_t)UI_POINTER_LEFT;
		}
		st->side = side;
		diff_move(ic, st, &g, row, shift);
		if (in->clicks >= 2)
		{
			diff_open(ic, st, &g, row);
		}
		else
		{
			st->selecting = 1;
			ui_input_capture(ic);
		}
		return true;
	}
	case UI_IN_POINTER_MOVE:
	{
		if (st->minimap_drag != 0)
		{
			diff_map_scroll(ic, st, &g, in->at);
			return true;
		}
		if (st->split_drag != 0)
		{
			ui_input_cursor(ic, UI_CURSOR_SIZE_H);
			if (g.text.width > 0.0f)
			{
				st->split = ui_clampf((in->at.x - g.bounds.x) / g.text.width, 0.1f, 0.9f);
				ui_ctx_dirty(c);
			}
			return true;
		}
		if (st->scroll.dragging != 0 && ui_scroller_input(ic, &st->scroll, g.bars, in))
		{
			diff_scrolled(ic, st, &g, before);
			ui_ctx_dirty(c);
			return true;
		}
		if (st->selecting != 0)
		{
			uint8_t side = 0;
			const uint32_t row = diff_row_of(st, &g, in->at, &side);
			if (in->at.y < g.text.y)
			{
				(void)ui_scroller_by(&st->scroll, ui_pointf(0.0f, -g.rh));
			}
			else if (in->at.y >= g.text.y + g.text.height)
			{
				(void)ui_scroller_by(&st->scroll, ui_pointf(0.0f, g.rh));
			}
			if (row != st->caret_row)
			{
				st->caret_row = row;
				ui_ctx_dirty(c);
			}
			diff_scrolled(ic, st, &g, before);
			return true;
		}
		const bool over = diff_on_divider(&g, in->at);
		if (over != ui_ctx_cursor_is(c, UI_CURSOR_SIZE_H))
		{
			ui_ctx_dirty(c);
		}
		ui_input_cursor(ic, over ? UI_CURSOR_SIZE_H : UI_CURSOR_ARROW);
		(void)ui_scroller_input(ic, &st->scroll, g.bars, in);
		return true;
	}
	case UI_IN_POINTER_UP:
		if (in->button == (uint16_t)UI_POINTER_LEFT && st->minimap_drag != 0)
		{
			st->minimap_drag = 0;
			ui_input_release(ic);
			return true;
		}
		if (in->button == (uint16_t)UI_POINTER_LEFT && st->split_drag != 0)
		{
			st->split_drag = 0;
			ui_ctx_dirty(c);
			ui_input_release(ic);
			return true;
		}
		if (st->scroll.dragging != 0 && ui_scroller_input(ic, &st->scroll, g.bars, in))
		{
			ui_ctx_dirty(c);
			return true;
		}
		if (in->button == (uint16_t)UI_POINTER_LEFT && st->selecting != 0)
		{
			st->selecting = 0;
			ui_input_release(ic);
			diff_emit_select(ic, st);
			return true;
		}
		return false;
	case UI_IN_CAPTURE_LOST:
		st->minimap_drag = 0;
		st->selecting = 0;
		if (ui_scroller_input(ic, &st->scroll, g.bars, in) || st->split_drag != 0)
		{
			st->split_drag = 0;
			ui_ctx_dirty(c);
		}
		return true;
	case UI_IN_KEY_DOWN:
	{
		const int64_t page = g.rh > 0.0f ? (int64_t)(g.text.height / g.rh) - 1 : 1;
		const int64_t row = (int64_t)st->caret_row;
		if (mods == (uint16_t)UI_MOD_ALT && (in->key == (uint16_t)UI_KEY_DOWN || in->key == (uint16_t)UI_KEY_UP))
		{
			return diff_step(ic, st, &g, in->key == (uint16_t)UI_KEY_UP);
		}
		if (in->key == (uint16_t)(UI_KEY_F1 + 6) && (mods == 0 || mods == (uint16_t)UI_MOD_SHIFT))
		{
			return diff_step(ic, st, &g, shift);
		}
		if ((mods == (uint16_t)UI_MOD_CTRL || mods == (uint16_t)UI_MOD_META) && in->key == 'C')
		{
			return diff_copy(ic, st, &g);
		}
		if ((mods == (uint16_t)UI_MOD_CTRL || mods == (uint16_t)UI_MOD_META) && in->key == 'A' && g.rows != 0)
		{
			st->anchor_row = 0;
			st->caret_row = g.rows - 1;
			ui_ctx_dirty(c);
			diff_emit_select(ic, st);
			return true;
		}
		if ((mods & ~UI_MOD_SHIFT) != 0)
		{
			if ((ui_ctrl_chord(in, (uint16_t)UI_KEY_HOME, (uint16_t)UI_MOD_CTRL) ||
			     ui_ctrl_chord(in, (uint16_t)UI_KEY_HOME, (uint16_t)(UI_MOD_CTRL | UI_MOD_SHIFT)) ||
			     ui_ctrl_chord(in, (uint16_t)UI_KEY_END, (uint16_t)UI_MOD_CTRL) ||
			     ui_ctrl_chord(in, (uint16_t)UI_KEY_END, (uint16_t)(UI_MOD_CTRL | UI_MOD_SHIFT))))
			{
				diff_move(ic, st, &g, in->key == (uint16_t)UI_KEY_HOME ? 0 : (int64_t)g.rows - 1, shift);
				return true;
			}
			return false;
		}
		switch (in->key)
		{
		case UI_KEY_UP: diff_move(ic, st, &g, row - 1, shift); return true;
		case UI_KEY_DOWN: diff_move(ic, st, &g, row + 1, shift); return true;
		case UI_KEY_PAGE_UP: diff_move(ic, st, &g, row - (page > 1 ? page : 1), shift); return true;
		case UI_KEY_PAGE_DOWN: diff_move(ic, st, &g, row + (page > 1 ? page : 1), shift); return true;
		case UI_KEY_HOME: diff_move(ic, st, &g, 0, shift); return true;
		case UI_KEY_END: diff_move(ic, st, &g, (int64_t)g.rows - 1, shift); return true;
		case UI_KEY_LEFT:
		case UI_KEY_RIGHT:
			if (ui_scroller_by(&st->scroll, ui_pointf((in->key == (uint16_t)UI_KEY_LEFT ? -4.0f : 4.0f) * g.cw, 0.0f)))
			{
				ui_ctx_dirty(c);
			}
			return true;
		case UI_KEY_TAB:
			if (g.unified || shift)
			{
				return false;
			}
			st->side = st->side == DIFF_LEFT ? (uint8_t)DIFF_RIGHT : (uint8_t)DIFF_LEFT;
			ui_ctx_dirty(c);
			return true;
		case UI_KEY_ENTER: diff_open(ic, st, &g, st->caret_row); return true;
		default: return false;
		}
	}
	default: return false;
	}
}

static bool diff_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_diff_state* st = (ui_diff_state*)state;
	diff_geo g;
	(void)d;
	diff_geometry(c, st, st->control.bounds, true, &g);
	if (command == (uint32_t)UI_CMD_COPY)
	{
		return g.rows != 0 && (!run || diff_copy(ic, st, &g));
	}
	if (command == (uint32_t)UI_CMD_SELECT_ALL)
	{
		if (g.rows == 0)
		{
			return false;
		}
		if (run)
		{
			st->anchor_row = 0;
			st->caret_row = g.rows - 1;
			ui_ctx_dirty(c);
			diff_emit_select(ic, st);
		}
		return true;
	}
	if (command == (uint32_t)UI_CMD_FIND_NEXT || command == (uint32_t)UI_CMD_FIND_PREVIOUS)
	{
		uint32_t i;
		bool any = false;
		for (i = 0; st->diff.hunks != NULL && i < st->diff.hunk_count && !any; ++i)
		{
			any = st->diff.hunks[i].kind != (uint32_t)UI_HUNK_SAME;
		}
		if (!any)
		{
			return false;
		}
		return !run || diff_step(ic, st, &g, command == (uint32_t)UI_CMD_FIND_PREVIOUS);
	}
	return false;
}

/* ---- The kind ------------------------------------------------------------------------------------------------- */

static void diff_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	ui_diff_state* st = (ui_diff_state*)state;
	diff_geo g;
	float width;
	float height;
	(void)d;
	diff_geometry(c, st, ui_rectf(0.0f, 0.0f, 1280.0f, 800.0f), false, &g);
	width = 2.0f * (g.numbers + 80.0f * g.cw) + (float)DIFF_DIVIDER + (float)c->theme->metrics.scroll_bar;
	width += g.map.width;
	height = ui_minf((float)(g.rows != 0 ? g.rows : 1), 25.0f) * g.rh + (float)c->theme->metrics.scroll_bar;
	*out = ui_sizef(isfinite(avail.width) ? ui_minf(width, avail.width) : width,
	                isfinite(avail.height) ? ui_minf(height, avail.height) : height);
}

static void diff_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	diff_geo g;
	(void)d;
	diff_geometry(ui_layout_base(l), (ui_diff_state*)state, bounds, true, &g);
}

static void diff_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_diff_state* st = (ui_diff_state*)state;
	(void)d;
	st->rows = diff_total_rows(st, st->unified != 0);
	if (st->caret_row >= st->rows || st->anchor_row >= st->rows)
	{
		st->caret_row = st->rows != 0 ? st->rows - 1 : 0;
		st->anchor_row = st->caret_row;
	}
	ui_ctx_relayout(c);
}

/* The application changed the bound buffers' text in place: their widest line is found again. */
static void diff_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_diff_state* st = (ui_diff_state*)state;
	(void)d;
	(void)key;
	st->columns = diff_widest(st);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

/* Whether the hunks cover both sides in order, each beginning where the one before it ended. */
static bool diff_valid(const ui_diff* diff)
{
	uint64_t left = 0;
	uint64_t right = 0;
	uint32_t i;
	if (diff->hunk_count != 0 && diff->hunks == NULL)
	{
		return false;
	}
	if (diff->language >= (uint32_t)TXT_LANG_COUNT)
	{
		return false;
	}
	for (i = 0; i < diff->hunk_count; ++i)
	{
		const ui_hunk* h = &diff->hunks[i];
		if (h->left_first != left || h->right_first != right || h->kind > (uint32_t)UI_HUNK_CHANGED)
		{
			return false;
		}
		left += h->left_count;
		right += h->right_count;
	}
	return (diff->left == NULL || left <= txt_buffer_line_count(diff->left)) &&
	       (diff->right == NULL || right <= txt_buffer_line_count(diff->right));
}

static dd_status diff_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_diff_state* st = (ui_diff_state*)state;
	(void)d;
	if (bound->kind == UI_BOUND_NONE)
	{
		memset(&st->diff, 0, sizeof st->diff);
		st->columns = 0;
	}
	else if (bound->kind == UI_BOUND_DIFF)
	{
		if (!diff_valid(&bound->as.diff))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (st->diff.left != bound->as.diff.left || st->diff.right != bound->as.diff.right ||
		    st->diff.generation != bound->as.diff.generation)
		{
			st->scroll.offset = (ui_scroll_point){0.0, 0.0};
			st->caret_row = 0;
			st->anchor_row = 0;
			st->hunk = 0;
		}
		st->diff = bound->as.diff;
		st->columns = diff_widest(st);
	}
	else
	{
		return DD_INVALID_ARGUMENT;
	}
	st->rows = diff_total_rows(st, st->unified != 0);
	if (st->caret_row >= st->rows)
	{
		st->caret_row = st->rows != 0 ? st->rows - 1 : 0;
	}
	if (st->anchor_row >= st->rows)
	{
		st->anchor_row = st->rows != 0 ? st->rows - 1 : 0;
	}
	if (st->hunk > st->diff.hunk_count)
	{
		st->hunk = 0;
	}
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	return DD_OK;
}

static void diff_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_diff_state* st = (ui_diff_state*)state;
	diff_geo g;
	uint32_t row;
	(void)d;
	diff_geometry(c, st, st->control.bounds, true, &g);
	if (key == 0)
	{
		row = st->caret_row;
	}
	else
	{
		/* key is a line of the right side, from 1: the row that shows it, or the row where it would be. */
		const uint64_t line = key - 1;
		uint64_t at = 0;
		uint32_t i;
		row = g.rows != 0 ? g.rows - 1 : 0;
		for (i = 0; st->diff.hunks != NULL && i < st->diff.hunk_count; ++i)
		{
			const ui_hunk* h = &st->diff.hunks[i];
			if (line < (uint64_t)h->right_first + h->right_count)
			{
				const uint64_t k = line > h->right_first ? line - h->right_first : 0;
				row = (uint32_t)(at + (g.unified && h->kind != (uint32_t)UI_HUNK_SAME ? h->left_count + k : k));
				break;
			}
			at += diff_hunk_rows(h, g.unified);
		}
	}
	if (ui_scroller_reveal_at(&st->scroll, (ui_scroll_point){st->scroll.offset.x, (double)row * (double)g.rh},
	                          ui_sizef(1.0f, g.rh)))
	{
		ui_ctx_dirty(c);
	}
}

/* The rows that show as the snapshot's text, and each change as a node the agent can select. */
static void diff_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(s);
	ui_diff_state* st = (ui_diff_state*)state;
	const dd_slice_u8 storage = dd_arena_bytes(c->scratch, DIFF_SNAPSHOT_TEXT);
	ld_string_buf text = ld_string_buf_make(storage);
	diff_geo g;
	uint32_t row;
	uint32_t shown;
	uint32_t i;
	diff_cursor cur;
	uint64_t hunk_at = 0;
	uint32_t top_row;
	uint32_t end_row;
	(void)d;
	diff_geometry(c, st, st->control.bounds, false, &g);
	shown = g.rh > 0.0f ? (uint32_t)ceilf(g.text.height / g.rh) : 0;
	top_row = diff_top_row(st, &g);
	end_row = top_row + (shown < g.rows - top_row ? shown : g.rows - top_row);
	cur.hunk = 0;
	cur.hunk_start = 0;
	for (row = top_row; row < end_row; ++row)
	{
		diff_row r;
		if (!diff_cursor_next(st, g.unified, row, &cur, &r))
		{
			break;
		}
		if (text.len != 0)
		{
			ld_string_buf_add(&text, dd_string_cstr("\n"));
		}
		if (g.unified)
		{
			const uint32_t side = r.line[DIFF_LEFT] != UINT32_MAX ? DIFF_LEFT : DIFF_RIGHT;
			const char* mark = r.kind == (uint32_t)UI_HUNK_SAME ? "  " : (side == DIFF_LEFT ? "- " : "+ ");
			ld_string_buf_add(&text, dd_string_cstr(mark));
			ld_string_buf_add(&text, diff_line(st, side, r.line[side]));
		}
		else
		{
			ld_string_buf_add(&text, diff_line(st, DIFF_LEFT, r.line[DIFF_LEFT]));
			ld_string_buf_add(&text, dd_string_cstr(" | "));
			ld_string_buf_add(&text, diff_line(st, DIFF_RIGHT, r.line[DIFF_RIGHT]));
		}
		if (text.truncated)
		{
			break;
		}
	}
	node->text = ld_string_buf_text(&text);
	node->value = (double)st->hunk;
	node->state |= (uint64_t)(UI_STATE_READ_ONLY | UI_STATE_MULTILINE);
	node->actions |= (uint64_t)(UI_CAN_FOCUS | UI_CAN_SCROLL | UI_CAN_SELECT);
	if ((float)g.rows * g.rh > g.text.height)
	{
		node->state |= (uint64_t)UI_STATE_SCROLLABLE;
	}
	for (i = 0; st->diff.hunks != NULL && i < st->diff.hunk_count; ++i)
	{
		const ui_hunk* h = &st->diff.hunks[i];
		const uint64_t hrows = diff_hunk_rows(h, g.unified);
		const uint64_t start = hunk_at;
		hunk_at += hrows;
		if (h->kind == (uint32_t)UI_HUNK_SAME)
		{
			continue;
		}
		if (shown != 0 && hrows != 0 && (start >= (uint64_t)end_row || start + hrows <= (uint64_t)top_row) &&
		    st->hunk != i + 1)
		{
			continue;
		}
		{
			uint8_t words[96];
			ld_string_buf name = ld_string_buf_make(dd_slice_u8_make(words, sizeof words));
			ui_snapshot_entry entry;
			ld_string_buf_add(&name, dd_string_cstr(h->kind == (uint32_t)UI_HUNK_ADDED     ? "added "
			                                        : h->kind == (uint32_t)UI_HUNK_REMOVED ? "removed "
			                                                                               : "changed "));
			ld_string_buf_add(&name, dd_string_cstr("-"));
			ld_string_buf_add_u64(&name, (uint64_t)h->left_first + 1);
			ld_string_buf_add(&name, dd_string_cstr(","));
			ld_string_buf_add_u64(&name, h->left_count);
			ld_string_buf_add(&name, dd_string_cstr(" +"));
			ld_string_buf_add_u64(&name, (uint64_t)h->right_first + 1);
			ld_string_buf_add(&name, dd_string_cstr(","));
			ld_string_buf_add_u64(&name, h->right_count);
			memset(&entry, 0, sizeof entry);
			entry.key = (uint64_t)i + 1;
			entry.role = (uint32_t)UI_ROLE_LIST_ITEM;
			entry.name = ld_string_buf_text(&name);
			entry.actions = (uint64_t)UI_CAN_SELECT;
			if (st->hunk == i + 1)
			{
				entry.state |= (uint64_t)UI_STATE_SELECTED;
			}
			entry.bounds = ui_rectf(g.bounds.x,
			                        g.text.y + (float)((double)start * (double)g.rh - (double)st->scroll.offset.y),
			                        g.text.width, (float)hrows * g.rh);
			if (!ui_snapshot_add(s, &entry))
			{
				break;
			}
		}
	}
}

static dd_status diff_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_diff_state* st = (ui_diff_state*)state;
	diff_geo g;
	diff_geometry(c, st, st->control.bounds, true, &g);
	switch (action->kind)
	{
	case UI_DO_FOCUS: ui_input_focus(ic); return DD_OK;
	case UI_DO_SELECT:
		if (action->key == 0 || action->key > (uint64_t)(st->diff.hunks != NULL ? st->diff.hunk_count : 0))
		{
			return DD_NOT_FOUND;
		}
		st->hunk = (uint32_t)action->key;
		diff_move(ic, st, &g, diff_hunk_start(st, g.unified, (uint32_t)action->key - 1), action->extend != 0);
		return DD_OK;
	case UI_DO_SCROLL:
		if (action->key != 0)
		{
			diff_reveal(c, d, st, action->key);
		}
		else if (ui_scroller_by(&st->scroll, action->delta))
		{
			ui_ctx_dirty(c);
		}
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, (uint64_t)diff_top_row(st, &g) + 1);
		return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

static const ui_kind_ops diff_ops = {
	.kind = (uint32_t)UI_DIFF,
	.state_size = (uint32_t)sizeof(ui_diff_state),
	.state_align = (uint32_t)_Alignof(ui_diff_state),
	.flags = (uint32_t)(UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_WHEEL | UI_KIND_BINDS | UI_KIND_HOVER),
	.role = (uint32_t)UI_ROLE_DOCUMENT,
	.update = diff_update,
	.measure = diff_measure,
	.arrange = diff_arrange,
	.paint = diff_paint,
	.input = diff_input,
	.command = diff_command,
	.bind = diff_bind,
	.changed = diff_changed,
	.reveal = diff_reveal,
	.snapshot = diff_snapshot,
	.act = diff_act,
};

const ui_kind_ops* ui_ops_diff(void)
{
	return &diff_ops;
}
