// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_MARKDOWN, and the Markdown drawing UI_TRANSCRIPT and tooltips share (ui_md_* in ui_internal.h). Source
// is read a line at a time by text's parser and laid out as items: a paragraph, a heading in its face, a list's item
// beside its bullet or number, a quote beside its bar, a fenced block's lines on a panel in the code face, a rule, and
// a pipe table's rows as a grid whose columns share the room. Inline spans keep their meaning by colour - bold, italic,
// links - and code spans by the code face. Nothing is kept between calls: measure, paint and hit each lay the source
// out again in the scratch arena, so the three always agree, and the host's text cache keeps it cheap. A link is
// numbered by its place among the source's links, from 1: UI_EV_LINK's item as it is followed, and UI_Q_TOOLTIP's as
// the pointer rests on it.

#include "controls_internal.h"

#include "libdesktop/text/markdown.h"
#include "libdesktop/text/table.h"

#include <math.h>
#include <string.h>

enum
{
	MD_COLUMNS = 16,      /* the most columns a table lays out: cells past them are left out */
	MD_LEVELS = 6,        /* the deepest a list or a quote indents */
	MD_LONG_LINE = 32768, /* a line longer than this is shown as plain text, unparsed */
	MD_TAB = 4            /* the spaces a tab at a line's start indents by */
};

/* What a piece of a block's text means: its colour, and its face. */
typedef enum md_style
{
	MD_PLAIN = 0,
	MD_BOLD,
	MD_ITALIC,
	MD_CODE,
	MD_LINK
} md_style;

/* A run of a block's text, and where it came from in the source. */
typedef struct md_piece
{
	dd_string target; /* a link's target, a view of the source */
	uint32_t display; /* its first byte in the block's text */
	uint32_t source;  /* its first byte in the source */
	uint32_t len;
	uint32_t link; /* the link's number among the source's; 0: none */
	md_style style;
	uint32_t reserved;
} md_piece;

/* A paragraph laid out: its text in one layout at its place, and how its bytes map to the source's. */
typedef struct md_block
{
	const draw_text_layout* layout; /* in pixels, its origin at box's; null where it has no text */
	md_piece* pieces;
	size_t piece_count;
	dd_string text;
	ld_rectf box;         /* where its text lies, in dips */
	uint32_t source_from; /* the source it shows, for a point past its text */
	uint32_t source_to;
	ui_face face;
	ui_color color;
} md_block;

typedef enum md_item_kind
{
	MD_ITEM_TEXT = 1, /* one block: a paragraph, a heading, a list's item, a quote's line, a code line */
	MD_ITEM_RULE,
	MD_ITEM_GAP, /* room: a blank line, a fence */
	MD_ITEM_ROW  /* a table's row: a block for each cell */
} md_item_kind;

/* One thing the layout gives, in the order the source has it. */
typedef struct md_item
{
	md_item_kind kind;
	uint32_t count; /* the blocks it holds */
	ld_rectf box;   /* the room it takes, in dips, across the whole width */
	float used;     /* the width its content takes from the box's left */
	float marker_x; /* a list's marker, where marker is not empty */
	float quote_x;  /* a quote's bar; negative: none */
	dd_string marker;
	uint32_t source_from; /* its source line */
	uint32_t source_to;
	uint32_t columns; /* a row's */
	bool panel;       /* on a code block's panel */
	bool header;      /* a table's heading row */
	float column_x[MD_COLUMNS + 1];
	md_block blocks[MD_COLUMNS];
} md_item;

/* A walk through source, item by item. */
typedef struct md_walk
{
	ui_ctx* c;
	dd_string source;
	ld_rectf box;           /* its width may be INFINITY: nothing wraps */
	float y;                /* the next item's top */
	float line;             /* the body face's line height, in dips */
	size_t pos;             /* the next line's first byte */
	size_t table_end;       /* the byte after the table in hand's last line */
	uint32_t links;         /* the links met so far */
	uint32_t table_columns; /* 0: no table in hand */
	draw_font body;
	draw_font code;
	draw_font heads[3];
	bool in_fence;
	bool started;      /* an item has been given */
	bool after_gap;    /* the item given last was room */
	bool table_header; /* the table's next row is its heading */
	float table_x[MD_COLUMNS + 1];
} md_walk;

/* ---- The source, a line at a time ----------------------------------------------------------------------------- */

static size_t md_line_end(dd_string s, size_t from)
{
	size_t i = from;
	while (i < s.len && s.p[i] != '\n')
	{
		++i;
	}
	return i;
}

static dd_string md_trim_cr(dd_string line)
{
	if (line.len != 0 && line.p[line.len - 1] == '\r')
	{
		line.len -= 1;
	}
	return line;
}

/* The spaces before a line's first other byte, a tab counting MD_TAB. */
static uint32_t md_lead(dd_string line)
{
	uint32_t lead = 0;
	size_t i = 0;
	while (i < line.len && (line.p[i] == ' ' || line.p[i] == '\t'))
	{
		lead += line.p[i] == '\t' ? (uint32_t)MD_TAB : 1u;
		++i;
	}
	return lead;
}

static bool md_is_table_row(dd_string line)
{
	size_t i = 0;
	while (i < line.len && line.p[i] == ' ')
	{
		++i;
	}
	return i < line.len && line.p[i] == '|';
}

static bool md_is_separator(dd_string line)
{
	bool dash = false;
	bool pipe = false;
	size_t i;
	line = md_trim_cr(line);
	for (i = 0; i < line.len; ++i)
	{
		const uint8_t ch = line.p[i];
		if (ch == '-')
		{
			dash = true;
		}
		else if (ch == '|')
		{
			pipe = true;
		}
		else if (ch != ' ' && ch != ':')
		{
			return false;
		}
	}
	return dash && pipe;
}

static bool md_word_byte(uint8_t b)
{
	return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '_' || b >= 0x80;
}

/* The offset of a view inside the source, which it must lie in. */
static uint32_t md_offset(const md_walk* w, dd_string part)
{
	size_t off;
	if (part.p == NULL)
	{
		return 0;
	}
	LD_CHECK(part.p >= w->source.p && part.p <= w->source.p + w->source.len);
	off = (size_t)(part.p - w->source.p);
	return off > UINT32_MAX ? UINT32_MAX : (uint32_t)off;
}

/* ---- Laying a block out --------------------------------------------------------------------------------------- */

static float md_pixels_of(const ui_ctx* c, float dips)
{
	return dips * (c->scale > 0.0f ? c->scale : 1.0f);
}

static float md_dips_of(const ui_ctx* c, float pixels)
{
	return pixels / (c->scale > 0.0f ? c->scale : 1.0f);
}

static int32_t md_wrap_pixels(const ui_ctx* c, float width)
{
	float px;
	if (!isfinite(width))
	{
		return INT32_MAX;
	}
	px = floorf(md_pixels_of(c, width));
	if (px < 1.0f)
	{
		return 1;
	}
	return px >= 2147483520.0f ? INT32_MAX : (int32_t)px;
}

static md_style md_style_of(const txt_md_span* s)
{
	if (s->link.len != 0)
	{
		return MD_LINK;
	}
	if (s->code)
	{
		return MD_CODE;
	}
	if (s->bold)
	{
		return MD_BOLD;
	}
	return s->italic ? MD_ITALIC : MD_PLAIN;
}

/* Lays spans out as one block at x, y within width dips (INFINITY: unwrapped), in face's font and the code font for
   code: its text, its pieces and its layout, in the scratch arena. The links its spans hold are numbered on from the
   walk's count. False where the arena or the text cache refused. */
static bool md_lay_block(md_walk* w, txt_md_span_slice spans, ui_face face, draw_font font, ui_color color, float x,
                         float y, float width, md_block* out)
{
	ui_ctx* c = w->c;
	size_t total = 0;
	size_t i;
	size_t at = 0;
	bool mixed = false;
	uint8_t* bytes = NULL;
	dd_status status;
	const draw_text_layout* layout = NULL;
	memset(out, 0, sizeof *out);
	out->face = face;
	out->color = color;
	out->box = ui_rectf(x, y, 0.0f, ui_text_line_height(c, face));
	for (i = 0; i < spans.len; ++i)
	{
		if (!dd_add_size(total, spans.p[i].text.len, &total) || total > UINT32_MAX)
		{
			return false;
		}
	}
	out->pieces = (md_piece*)dd_arena_array(c->scratch, spans.len != 0 ? spans.len : 1, sizeof(md_piece),
	                                        _Alignof(md_piece));
	if (out->pieces == NULL)
	{
		return false;
	}
	if (total != 0)
	{
		bytes = (uint8_t*)dd_arena_alloc_uninit(c->scratch, total, 1);
		if (bytes == NULL)
		{
			return false;
		}
	}
	for (i = 0; i < spans.len; ++i)
	{
		md_piece* piece = &out->pieces[i];
		piece->display = (uint32_t)at;
		piece->source = md_offset(w, spans.p[i].text);
		piece->len = (uint32_t)spans.p[i].text.len;
		piece->style = md_style_of(&spans.p[i]);
		piece->target = spans.p[i].link;
		if (spans.p[i].link.len != 0)
		{
			w->links += 1;
			piece->link = w->links;
		}
		if (piece->style == MD_CODE && w->code != font)
		{
			mixed = true;
		}
		if (spans.p[i].text.len != 0)
		{
			memcpy(bytes + at, spans.p[i].text.p, spans.p[i].text.len);
		}
		at += spans.p[i].text.len;
	}
	out->piece_count = spans.len;
	out->text = dd_string_make(bytes, total);
	if (spans.len != 0)
	{
		out->source_from = out->pieces[0].source;
		out->source_to = out->pieces[spans.len - 1].source + out->pieces[spans.len - 1].len;
	}
	if (total == 0 || font == 0 || c->host == NULL || c->host->text == NULL)
	{
		return true;
	}
	if (mixed)
	{
		draw_text_run* runs = (draw_text_run*)dd_arena_array(c->scratch, spans.len, sizeof(draw_text_run),
		                                                     _Alignof(draw_text_run));
		size_t run_count = 0;
		draw_text_run_view view;
		if (runs == NULL)
		{
			return false;
		}
		for (i = 0; i < spans.len; ++i)
		{
			const md_piece* piece = &out->pieces[i];
			const draw_font f = piece->style == MD_CODE ? w->code : font;
			if (piece->len == 0)
			{
				continue;
			}
			if (run_count != 0 && runs[run_count - 1].font == f)
			{
				runs[run_count - 1].end = piece->display + piece->len;
			}
			else
			{
				runs[run_count].begin = piece->display;
				runs[run_count].end = piece->display + piece->len;
				runs[run_count].font = f;
				run_count += 1;
			}
		}
		view.p = runs;
		view.len = run_count;
		status = draw_text_layout_build_runs(c->host->text, c->scratch, view, DRAW_TEXT_MULTILINE, out->text,
		                                     md_wrap_pixels(c, width), 0, &layout);
	}
	else
	{
		status = draw_text_layout_build(c->host->text, c->scratch, font, DRAW_TEXT_MULTILINE, out->text,
		                                md_wrap_pixels(c, width), 0, &layout);
	}
	if (status != DD_OK || layout == NULL)
	{
		return status != DD_NO_MEMORY;
	}
	out->layout = layout;
	out->box.width = md_dips_of(c, (float)layout->extent.width);
	out->box.height = ui_maxf(out->box.height, md_dips_of(c, (float)layout->extent.height));
	return true;
}

/* The spans of a cell's or a line's inline Markdown, in the scratch arena; plain where it is too long to parse. */
static bool md_inline(md_walk* w, dd_string text, txt_md_span_slice* out)
{
	size_t room = txt_md_spans_for_line(text.len);
	txt_md_span_slice slice;
	size_t count = 0;
	slice.p = (txt_md_span*)dd_arena_array(w->c->scratch, room != 0 ? room : 1, sizeof(txt_md_span),
	                                       _Alignof(txt_md_span));
	slice.len = room;
	if (slice.p == NULL)
	{
		return false;
	}
	if (text.len > MD_LONG_LINE)
	{
		memset(slice.p, 0, sizeof(txt_md_span));
		slice.p[0].text = text;
		count = 1;
	}
	else if (text.len != 0 && txt_md_parse_inline(text, slice, &count) != DD_OK)
	{
		return false;
	}
	out->p = slice.p;
	out->len = count;
	return true;
}

/* ---- Walking -------------------------------------------------------------------------------------------------- */

static void md_walk_begin(md_walk* w, ui_ctx* c, dd_string source, ld_rectf box)
{
	uint32_t i;
	memset(w, 0, sizeof *w);
	w->c = c;
	w->source = source;
	w->box = box;
	w->y = box.y;
	w->body = ui_font(c, UI_FACE_BODY);
	w->code = ui_font(c, UI_FACE_CODE);
	if (w->code == 0)
	{
		w->code = w->body;
	}
	for (i = 0; i < 3; ++i)
	{
		w->heads[i] = ui_font(c, (ui_face)((uint32_t)UI_FACE_HEADING_1 + i));
		if (w->heads[i] == 0)
		{
			w->heads[i] = ui_font(c, UI_FACE_TITLE);
		}
		if (w->heads[i] == 0)
		{
			w->heads[i] = w->body;
		}
	}
	w->line = ui_text_line_height(c, UI_FACE_BODY);
	if (!(w->line > 0.0f))
	{
		w->line = 16.0f;
	}
}

static void md_item_begin(const md_walk* w, md_item* item, md_item_kind kind, size_t from, size_t to)
{
	item->kind = kind;
	item->count = 0;
	item->box = ui_rectf(w->box.x, w->y, w->box.width, 0.0f);
	item->used = 0.0f;
	item->marker_x = 0.0f;
	item->quote_x = -1.0f;
	item->marker = dd_string_make(NULL, 0);
	item->source_from = from > UINT32_MAX ? UINT32_MAX : (uint32_t)from;
	item->source_to = to > UINT32_MAX ? UINT32_MAX : (uint32_t)to;
	item->columns = 0;
	item->panel = false;
	item->header = false;
}

/* The block's right edge, from the box's left. */
static float md_used(const md_walk* w, const md_block* b)
{
	return b->box.x + b->box.width - w->box.x;
}

/* A table's natural widths and the room they are given: the walk's table_x, from the lines from start to its end. */
static bool md_table_begin(md_walk* w, size_t start)
{
	ui_ctx* c = w->c;
	float natural[MD_COLUMNS];
	float widths[MD_COLUMNS];
	bool fixed[MD_COLUMNS];
	const float pad = 6.0f;
	uint32_t columns = 0;
	uint32_t i;
	size_t pos = start;
	size_t row = 0;
	const uint32_t links = w->links;
	const dd_arena_mark mark = dd_arena_save(c->scratch);
	bool ok = true;
	for (i = 0; i < MD_COLUMNS; ++i)
	{
		natural[i] = 0.0f;
		widths[i] = 0.0f;
		fixed[i] = false;
	}
	while (pos < w->source.len && ok)
	{
		const size_t end = md_line_end(w->source, pos);
		const dd_string line = md_trim_cr(ld_string_sub(w->source, pos, end - pos));
		if (!md_is_table_row(line))
		{
			break;
		}
		if (row != 1)
		{
			dd_string* cells = (dd_string*)dd_arena_array(c->scratch, line.len + 1, sizeof(dd_string),
			                                              _Alignof(dd_string));
			size_t count = 0;
			dd_slice_string slice;
			slice.p = cells;
			slice.len = line.len + 1;
			ok = cells != NULL && txt_split_pipe_cells(line, slice, &count) == DD_OK;
			for (i = 0; ok && i < count && i < MD_COLUMNS; ++i)
			{
				txt_md_span_slice spans = {NULL, 0};
				md_block cell;
				const dd_string text = txt_trim_cell(cells[i]);
				memset(&cell, 0, sizeof cell);
				ok = md_inline(w, text, &spans) &&
				     md_lay_block(w, spans, UI_FACE_BODY, w->body, 0, 0.0f, 0.0f, INFINITY, &cell);
				if (ok)
				{
					natural[i] = ui_maxf(natural[i], cell.box.width + 2.0f * pad);
				}
			}
			if (count > columns)
			{
				columns = count > MD_COLUMNS ? (uint32_t)MD_COLUMNS : (uint32_t)count;
			}
		}
		row += 1;
		pos = end < w->source.len ? end + 1 : end;
	}
	dd_arena_restore(c->scratch, mark);
	w->links = links;
	if (!ok || columns == 0)
	{
		return false;
	}
	w->table_end = pos;
	w->table_columns = columns;
	w->table_header = true;
	{
		float room = w->box.width;
		float sum = 0.0f;
		for (i = 0; i < columns; ++i)
		{
			natural[i] = ui_maxf(natural[i], 3.0f * pad);
			sum += natural[i];
			widths[i] = natural[i];
		}
		if (isfinite(room) && sum > room)
		{
			/* What does not fit is shared: a column that asks less than its share keeps what it asks, and the rest
			   divide what is left. */
			uint32_t open = columns;
			bool settled = false;
			while (!settled && open != 0)
			{
				const float fair = room / (float)open;
				settled = true;
				for (i = 0; i < columns; ++i)
				{
					if (!fixed[i] && natural[i] <= fair)
					{
						widths[i] = natural[i];
						room -= natural[i];
						fixed[i] = true;
						open -= 1;
						settled = false;
					}
				}
			}
			for (i = 0; i < columns; ++i)
			{
				if (!fixed[i])
				{
					widths[i] = ui_maxf(open != 0 ? room / (float)open : 0.0f, 3.0f * pad);
				}
			}
		}
	}
	w->table_x[0] = w->box.x;
	for (i = 0; i < columns; ++i)
	{
		w->table_x[i + 1] = w->table_x[i] + widths[i];
	}
	return true;
}

/* A table's row: each cell laid out in its column. */
static bool md_table_row(md_walk* w, dd_string line, md_item* item)
{
	ui_ctx* c = w->c;
	const float pad_x = 6.0f;
	const float pad_y = 3.0f;
	dd_string* cells = (dd_string*)dd_arena_array(c->scratch, line.len + 1, sizeof(dd_string), _Alignof(dd_string));
	size_t count = 0;
	dd_slice_string slice;
	float height = w->line;
	uint32_t i;
	if (cells == NULL)
	{
		return false;
	}
	slice.p = cells;
	slice.len = line.len + 1;
	if (txt_split_pipe_cells(line, slice, &count) != DD_OK)
	{
		count = 0;
	}
	item->columns = w->table_columns;
	item->header = w->table_header;
	w->table_header = false;
	for (i = 0; i <= w->table_columns; ++i)
	{
		item->column_x[i] = w->table_x[i];
	}
	for (i = 0; i < w->table_columns; ++i)
	{
		txt_md_span_slice spans = {NULL, 0};
		const dd_string text = i < count ? txt_trim_cell(cells[i]) : dd_string_make(NULL, 0);
		const float x = w->table_x[i] + pad_x;
		const float width = ui_maxf(1.0f, w->table_x[i + 1] - w->table_x[i] - 2.0f * pad_x);
		md_block* b = &item->blocks[i];
		const ui_color color = item->header ? c->theme->header_text : c->theme->text;
		if (!md_inline(w, text, &spans) ||
		    !md_lay_block(w, spans, UI_FACE_BODY, w->body, color, x, w->y + pad_y, width, b))
		{
			return false;
		}
		if (spans.len == 0)
		{
			b->source_from = text.p != NULL ? md_offset(w, text) : item->source_from;
			b->source_to = b->source_from;
		}
		height = ui_maxf(height, b->box.height);
	}
	item->count = w->table_columns;
	item->box.height = height + 2.0f * pad_y;
	item->used = w->table_x[w->table_columns] - w->box.x;
	return true;
}

/* The next item of the walk, written into item; false at the source's end, or where the scratch refused. */
static bool md_next(md_walk* w, md_item* item)
{
	ui_ctx* c = w->c;
	const ui_theme* th = c->theme;
	for (;;)
	{
		size_t start;
		size_t end;
		dd_string line;
		txt_md_span* spans;
		size_t room;
		txt_md_span_slice slice;
		txt_md_source_line info;
		float x;
		float width;
		ui_face face = UI_FACE_BODY;
		draw_font font = w->body;
		ui_color color = th->text;
		float above = 0.0f;
		float below = 0.0f;
		uint32_t level;
		if (w->pos >= w->source.len || w->pos > UINT32_MAX)
		{
			return false;
		}
		start = w->pos;
		end = md_line_end(w->source, start);
		line = ld_string_sub(w->source, start, end - start);
		w->pos = end < w->source.len ? end + 1 : end;

		if (w->table_columns != 0)
		{
			if (start < w->table_end)
			{
				if (md_is_separator(line))
				{
					continue;
				}
				md_item_begin(w, item, MD_ITEM_ROW, start, end);
				if (!md_table_row(w, md_trim_cr(line), item))
				{
					return false;
				}
				w->y += item->box.height;
				w->started = true;
				w->after_gap = false;
				return true;
			}
			w->table_columns = 0;
		}
		if (!w->in_fence && md_is_table_row(line) && w->pos < w->source.len)
		{
			const size_t next_end = md_line_end(w->source, w->pos);
			const dd_string next = ld_string_sub(w->source, w->pos, next_end - w->pos);
			if (md_is_separator(next) && md_table_begin(w, start))
			{
				if (w->started)
				{
					w->y += 0.25f * w->line;
				}
				md_item_begin(w, item, MD_ITEM_ROW, start, end);
				if (!md_table_row(w, md_trim_cr(line), item))
				{
					return false;
				}
				w->y += item->box.height;
				w->started = true;
				w->after_gap = false;
				return true;
			}
		}

		room = txt_md_spans_for_line(line.len);
		spans = (txt_md_span*)dd_arena_array(c->scratch, room != 0 ? room : 1, sizeof(txt_md_span),
		                                     _Alignof(txt_md_span));
		if (spans == NULL)
		{
			return false;
		}
		if (line.len > MD_LONG_LINE)
		{
			memset(&info, 0, sizeof info);
			info.kind = w->in_fence ? TXT_MD_CODE : TXT_MD_PARAGRAPH;
			memset(spans, 0, sizeof(txt_md_span));
			spans[0].text = md_trim_cr(line);
			spans[0].code = w->in_fence;
			info.span_count = 1;
		}
		else
		{
			slice.p = spans;
			slice.len = room;
			if (txt_md_parse_source_line(line, &w->in_fence, slice, &info) != DD_OK)
			{
				return false;
			}
		}

		level = md_lead(line) / 2;
		if (level > MD_LEVELS)
		{
			level = MD_LEVELS;
		}
		x = w->box.x;
		width = w->box.width;
		switch (info.kind)
		{
		case TXT_MD_BLANK:
			if (!w->started || w->after_gap)
			{
				continue;
			}
			md_item_begin(w, item, MD_ITEM_GAP, start, end);
			item->box.height = 0.5f * w->line;
			w->y += item->box.height;
			w->after_gap = true;
			return true;
		case TXT_MD_RULE:
			md_item_begin(w, item, MD_ITEM_RULE, start, end);
			item->box.height = w->line;
			w->y += item->box.height;
			w->started = true;
			w->after_gap = false;
			return true;
		case TXT_MD_CODE:
			if (info.fence)
			{
				md_item_begin(w, item, MD_ITEM_GAP, start, end);
				item->box.height = 6.0f;
				item->panel = true;
				w->y += item->box.height;
				w->started = true;
				w->after_gap = false;
				return true;
			}
			face = UI_FACE_CODE;
			font = w->code;
			color = th->code[TXT_STYLE_MD_CODE];
			x = w->box.x + 8.0f;
			width = w->box.width - 16.0f;
			break;
		case TXT_MD_HEADING1:
		case TXT_MD_HEADING2:
		case TXT_MD_HEADING3:
		{
			const uint32_t n = info.kind == TXT_MD_HEADING1 ? 0u : (info.kind == TXT_MD_HEADING2 ? 1u : 2u);
			face = (ui_face)((uint32_t)UI_FACE_HEADING_1 + n);
			font = w->heads[n];
			above = w->started && !w->after_gap ? 0.5f * w->line : 0.0f;
			below = 0.25f * w->line;
			break;
		}
		case TXT_MD_QUOTE:
			x = w->box.x + (float)level * 16.0f + 12.0f;
			width = w->box.width - (x - w->box.x);
			color = th->text_muted;
			break;
		case TXT_MD_BULLET:
		case TXT_MD_NUMBERED:
			x = w->box.x + (float)level * 16.0f + 18.0f;
			width = w->box.width - (x - w->box.x);
			break;
		case TXT_MD_PARAGRAPH: break;
		}

		md_item_begin(w, item, MD_ITEM_TEXT, start, end);
		item->panel = info.kind == TXT_MD_CODE;
		if (info.kind == TXT_MD_QUOTE)
		{
			item->quote_x = w->box.x + (float)level * 16.0f;
		}
		if (info.kind == TXT_MD_BULLET)
		{
			static const uint8_t bullet[] = {0xE2, 0x80, 0xA2};
			item->marker = dd_string_make(bullet, sizeof bullet);
			item->marker_x = w->box.x + (float)level * 16.0f + 4.0f;
		}
		if (info.kind == TXT_MD_NUMBERED)
		{
			const dd_string trimmed = md_trim_cr(line);
			size_t first = 0;
			size_t last = info.content_start < trimmed.len ? info.content_start : trimmed.len;
			float marker_width;
			while (first < last && (trimmed.p[first] == ' ' || trimmed.p[first] == '\t'))
			{
				++first;
			}
			while (last > first && trimmed.p[last - 1] == ' ')
			{
				--last;
			}
			item->marker = ld_string_sub(trimmed, first, last - first);
			item->marker_x = w->box.x + (float)level * 16.0f;
			marker_width = ui_text_size(c, UI_FACE_BODY, item->marker, INFINITY, false).width;
			x = ui_maxf(x, item->marker_x + marker_width + 6.0f);
			width = w->box.width - (x - w->box.x);
		}
		if (!md_lay_block(w, (txt_md_span_slice){spans, info.span_count}, face, font, color, x, w->y + above,
		                  isfinite(width) ? ui_maxf(width, 1.0f) : width, &item->blocks[0]))
		{
			return false;
		}
		if (info.span_count == 0)
		{
			const size_t content = info.content_start < line.len ? info.content_start : line.len;
			item->blocks[0].source_from = (uint32_t)(start + content);
			item->blocks[0].source_to = item->blocks[0].source_from;
		}
		item->count = 1;
		item->box.height = above + item->blocks[0].box.height + below;
		item->used = md_used(w, &item->blocks[0]);
		w->y += item->box.height;
		w->started = true;
		w->after_gap = false;
		return true;
	}
}

/* ---- Places in a block ---------------------------------------------------------------------------------------- */

/* The x of offset on line li of a layout, in its pixels: the glyph there, or the line's end. */
static float md_x_of(const draw_text_layout* layout, size_t li, uint32_t offset)
{
	const draw_line* line = &layout->lines.p[li];
	float x = 0.0f;
	uint32_t g;
	for (g = 0; g < line->glyph_count; ++g)
	{
		const size_t gi = (size_t)line->glyph_first + g;
		const draw_glyph* glyph;
		if (gi >= layout->glyphs.len)
		{
			break;
		}
		glyph = &layout->glyphs.p[gi];
		if (glyph->cluster >= offset)
		{
			return glyph->x;
		}
		x = glyph->x + glyph->advance;
	}
	return x;
}

/* Fills or underlines the parts of [from, to) - bytes of a block's text - on each of its lines. */
static void md_paint_range(ui_paint* p, const md_block* b, uint32_t from, uint32_t to, ui_color color, bool underline)
{
	const ui_ctx* c = ui_paint_base(p);
	size_t li;
	if (b->layout == NULL || from >= to)
	{
		return;
	}
	for (li = 0; li < b->layout->lines.len; ++li)
	{
		const draw_line* line = &b->layout->lines.p[li];
		const uint32_t a = from > line->begin ? from : line->begin;
		const uint32_t z = to < line->end ? to : line->end;
		float x0;
		float x1;
		if (a >= z)
		{
			continue;
		}
		x0 = md_x_of(b->layout, li, a);
		x1 = md_x_of(b->layout, li, z);
		if (x1 <= x0)
		{
			continue;
		}
		if (underline)
		{
			const float y = b->box.y + md_dips_of(c, line->top + line->height) - 1.0f;
			ui_paint_rect(p, ui_rectf(b->box.x + md_dips_of(c, x0), y, md_dips_of(c, x1 - x0), 1.0f), color);
		}
		else
		{
			ui_paint_rect(p,
			              ui_rectf(b->box.x + md_dips_of(c, x0), b->box.y + md_dips_of(c, line->top),
			                       md_dips_of(c, x1 - x0), md_dips_of(c, line->height)),
			              color);
		}
	}
}

/* The display range of a piece that the selection [from, to) of the source covers; false where none. */
static bool md_selected(const md_piece* piece, uint32_t from, uint32_t to, uint32_t* a, uint32_t* z)
{
	const uint32_t s0 = from > piece->source ? from : piece->source;
	const uint32_t end = piece->source + piece->len;
	const uint32_t s1 = to < end ? to : end;
	if (s0 >= s1)
	{
		return false;
	}
	*a = piece->display + (s0 - piece->source);
	*z = piece->display + (s1 - piece->source);
	return true;
}

static ui_color md_piece_color(const ui_theme* th, const md_block* b, md_style style)
{
	switch (style)
	{
	case MD_PLAIN: return b->color;
	case MD_BOLD: return th->code[TXT_STYLE_MD_BOLD];
	case MD_ITALIC: return th->code[TXT_STYLE_MD_ITALIC];
	case MD_CODE: return th->code[TXT_STYLE_MD_CODE];
	case MD_LINK: return th->link;
	}
	return b->color;
}

static void md_paint_block(ui_paint* p, const md_block* b, uint32_t hot_link, uint32_t sel_from, uint32_t sel_to)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* th = c->theme;
	draw_text_highlight* lights;
	size_t count = 0;
	size_t i;
	draw_highlight_view view;
	if (b->layout == NULL)
	{
		return;
	}
	if (b->face != UI_FACE_CODE)
	{
		for (i = 0; i < b->piece_count; ++i)
		{
			const md_piece* piece = &b->pieces[i];
			if (piece->style == MD_CODE)
			{
				md_paint_range(p, b, piece->display, piece->display + piece->len, th->panel, false);
			}
		}
	}
	/* The selection's colour comes first: the first highlight that covers a glyph is the one it takes. */
	lights = (draw_text_highlight*)dd_arena_array(c->scratch, b->piece_count * 2 + 1, sizeof(draw_text_highlight),
	                                              _Alignof(draw_text_highlight));
	for (i = 0; i < b->piece_count; ++i)
	{
		uint32_t a = 0;
		uint32_t z = 0;
		if (md_selected(&b->pieces[i], sel_from, sel_to, &a, &z))
		{
			md_paint_range(p, b, a, z, th->selection, false);
			if (lights != NULL)
			{
				lights[count].offset = a;
				lights[count].length = z - a;
				lights[count].colour = ui_color_draw(th->selection_text);
				count += 1;
			}
		}
	}
	for (i = 0; lights != NULL && i < b->piece_count; ++i)
	{
		const md_piece* piece = &b->pieces[i];
		if (piece->style != MD_PLAIN && piece->len != 0)
		{
			lights[count].offset = piece->display;
			lights[count].length = piece->len;
			lights[count].colour = ui_color_draw(md_piece_color(th, b, piece->style));
			count += 1;
		}
	}
	view.p = lights;
	view.len = lights != NULL ? count : 0;
	ui_paint_layout(p, b->layout, ui_pointf(b->box.x, b->box.y), b->color, view);
	if (hot_link != 0)
	{
		for (i = 0; i < b->piece_count; ++i)
		{
			const md_piece* piece = &b->pieces[i];
			if (piece->link == hot_link)
			{
				md_paint_range(p, b, piece->display, piece->display + piece->len, th->link, true);
			}
		}
	}
}

static void md_paint_item(ui_paint* p, const md_item* item, uint32_t hot_link, uint32_t sel_from, uint32_t sel_to)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* th = c->theme;
	uint32_t i;
	switch (item->kind)
	{
	case MD_ITEM_GAP:
		if (item->panel)
		{
			ui_paint_rect(p, item->box, th->panel);
		}
		break;
	case MD_ITEM_RULE:
		ui_paint_rect(p, ui_rectf(item->box.x, item->box.y + floorf(item->box.height * 0.5f), item->box.width, 1.0f),
		              th->divider);
		break;
	case MD_ITEM_TEXT:
	{
		const md_block* b = &item->blocks[0];
		if (item->panel)
		{
			ui_paint_rect(p, item->box, th->panel);
		}
		if (item->quote_x >= 0.0f)
		{
			ui_paint_rect(p, ui_rectf(item->quote_x, item->box.y, 3.0f, item->box.height), th->divider);
		}
		if (item->marker.len != 0)
		{
			const float room = ui_maxf(0.0f, b->box.x - item->marker_x);
			(void)ui_paint_text(p, ui_rectf(item->marker_x, b->box.y, room, ui_text_line_height(c, UI_FACE_BODY)),
			                    UI_FACE_BODY, item->marker, b->color, (uint32_t)UI_JUSTIFY_START, false);
		}
		md_paint_block(p, b, hot_link, sel_from, sel_to);
		break;
	}
	case MD_ITEM_ROW:
	{
		const float left = item->column_x[0];
		const float right = item->column_x[item->columns];
		const float top = item->box.y;
		const float height = item->box.height;
		if (item->header)
		{
			ui_paint_rect(p, ui_rectf(left, top, right - left, height), th->header);
			ui_paint_rect(p, ui_rectf(left, top, right - left, 1.0f), th->divider);
		}
		ui_paint_rect(p, ui_rectf(left, top + height - 1.0f, right - left, 1.0f), th->divider);
		for (i = 0; i <= item->columns; ++i)
		{
			const float x = i == item->columns ? item->column_x[i] - 1.0f : item->column_x[i];
			ui_paint_rect(p, ui_rectf(x, top, 1.0f, height), th->divider);
		}
		for (i = 0; i < item->count; ++i)
		{
			md_paint_block(p, &item->blocks[i], hot_link, sel_from, sel_to);
		}
		break;
	}
	}
}

/* The piece of a block that holds display offset d - the one it falls in, or the last at the text's end - or null. */
static const md_piece* md_piece_at(const md_block* b, uint32_t d)
{
	size_t i;
	for (i = 0; i < b->piece_count; ++i)
	{
		const md_piece* piece = &b->pieces[i];
		if (d < piece->display + piece->len)
		{
			return piece;
		}
	}
	return b->piece_count != 0 ? &b->pieces[b->piece_count - 1] : NULL;
}

/* The source offset a point of a block lands on, and the link it is on, where it is. */
static uint32_t md_hit_block(const md_walk* w, const md_block* b, ld_pointf at, uint32_t* link, dd_string* target)
{
	const ui_ctx* c = w->c;
	ld_pointf px;
	uint32_t d;
	const md_piece* piece;
	size_t li;
	if (b->layout == NULL || b->piece_count == 0)
	{
		return b->source_from;
	}
	px = ui_pointf(md_pixels_of(c, at.x - b->box.x), md_pixels_of(c, at.y - b->box.y));
	d = ui_text_hit(b->layout, px);
	piece = md_piece_at(b, d);
	if (piece == NULL)
	{
		return b->source_from;
	}
	for (li = 0; li < b->layout->lines.len; ++li)
	{
		const draw_line* line = &b->layout->lines.p[li];
		size_t i;
		if (px.y < line->top || px.y >= line->top + line->height)
		{
			continue;
		}
		for (i = 0; i < b->piece_count; ++i)
		{
			const md_piece* lp = &b->pieces[i];
			const uint32_t a = lp->display > line->begin ? lp->display : line->begin;
			const uint32_t z = lp->display + lp->len < line->end ? lp->display + lp->len : line->end;
			if (lp->link == 0 || a >= z)
			{
				continue;
			}
			if (px.x >= md_x_of(b->layout, li, a) && px.x < md_x_of(b->layout, li, z))
			{
				*link = lp->link;
				*target = lp->target;
			}
		}
	}
	{
		const uint32_t into = d > piece->display ? d - piece->display : 0;
		return piece->source + (into < piece->len ? into : piece->len);
	}
}

static uint32_t md_hit_item(const md_walk* w, const md_item* item, ld_pointf at, uint32_t* link, dd_string* target)
{
	uint32_t i;
	switch (item->kind)
	{
	case MD_ITEM_TEXT: return md_hit_block(w, &item->blocks[0], at, link, target);
	case MD_ITEM_ROW:
		for (i = 0; i < item->count; ++i)
		{
			if (at.x < item->column_x[i + 1] || i + 1 == item->count)
			{
				return md_hit_block(w, &item->blocks[i], at, link, target);
			}
		}
		return item->source_from;
	case MD_ITEM_RULE:
	case MD_ITEM_GAP: return item->source_from;
	}
	return item->source_from;
}

/* ---- What the kinds call -------------------------------------------------------------------------------------- */

ld_sizef ui_md_measure(ui_ctx* c, dd_string source, float width)
{
	md_walk w;
	md_item item;
	float used = 0.0f;
	const dd_arena_mark mark = dd_arena_save(c->scratch);
	md_walk_begin(&w, c, source, ui_rectf(0.0f, 0.0f, width, 0.0f));
	while (md_next(&w, &item))
	{
		used = ui_maxf(used, item.used);
		dd_arena_restore(c->scratch, mark);
	}
	dd_arena_restore(c->scratch, mark);
	if (isfinite(width))
	{
		used = ui_minf(used, width);
	}
	return ui_sizef(ceilf(used), ceilf(w.y));
}

void ui_md_paint(ui_paint* p, dd_string source, ld_rectf box, uint32_t hot_link, uint32_t anchor, uint32_t caret)
{
	ui_ctx* c = ui_paint_base(p);
	md_walk w;
	md_item item;
	const uint32_t sel_from = anchor < caret ? anchor : caret;
	const uint32_t sel_to = anchor < caret ? caret : anchor;
	const bool has_port = c->view != NULL && c->view->bounds.height > 0.0f;
	const ld_rectf port = has_port ? ui_ctx_scrollport(c) : box;
	const float clip_top = has_port ? ui_maxf(box.y, port.y) : box.y;
	const float clip_bottom = box.height > 0.0f
	                              ? (has_port ? ui_minf(box.y + box.height, port.y + port.height) : box.y + box.height)
	                              : (has_port ? port.y + port.height : INFINITY);
	md_walk_begin(&w, c, source, box);
	for (;;)
	{
		const dd_arena_mark mark = dd_arena_save(c->scratch);
		if (!md_next(&w, &item))
		{
			dd_arena_restore(c->scratch, mark);
			break;
		}
		if (isfinite(clip_bottom) && item.box.y >= clip_bottom)
		{
			dd_arena_restore(c->scratch, mark);
			break;
		}
		if (item.box.y + item.box.height > clip_top)
		{
			md_paint_item(p, &item, hot_link, sel_from, sel_to);
		}
		else
		{
			dd_arena_restore(c->scratch, mark);
		}
	}
}

uint32_t ui_md_hit(ui_ctx* c, dd_string source, ld_rectf box, ld_pointf at, uint32_t* link, dd_string* target)
{
	md_walk w;
	md_item item;
	uint32_t result = source.len > UINT32_MAX ? UINT32_MAX : (uint32_t)source.len;
	const dd_arena_mark mark = dd_arena_save(c->scratch);
	*link = 0;
	*target = dd_string_make(NULL, 0);
	md_walk_begin(&w, c, source, box);
	while (md_next(&w, &item))
	{
		if (at.y < item.box.y)
		{
			result = item.source_from;
			break;
		}
		if (at.y < item.box.y + item.box.height)
		{
			result = md_hit_item(&w, &item, at, link, target);
			break;
		}
		dd_arena_restore(c->scratch, mark);
	}
	dd_arena_restore(c->scratch, mark);
	return result;
}

/* ---- UI_MARKDOWN ---------------------------------------------------------------------------------------------- */

static dd_string mdk_source(const ui_ctx* c, const ui_def* d, const ui_markdown_state* st)
{
	return ui_def_shown_text(c, d, st->bound);
}

static float mdk_pad_x(const ui_def* d)
{
	return (float)d->pad + (float)d->pad_x;
}

static float mdk_pad_y(const ui_def* d)
{
	return (float)d->pad + (float)d->pad_y;
}

static ld_rectf mdk_content(const ui_def* d, ld_rectf bounds)
{
	const float px = mdk_pad_x(d);
	const float py = mdk_pad_y(d);
	return ui_rectf(bounds.x + px, bounds.y + py, ui_maxf(0.0f, bounds.width - 2.0f * px),
	                ui_maxf(0.0f, bounds.height - 2.0f * py));
}

static uint32_t mdk_clamp(size_t value, size_t len)
{
	const size_t v = value < len ? value : len;
	return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
}

/* Whether a key is key with Ctrl, or Command where the platform calls it Meta, and nothing else. */
static bool mdk_chord(const ui_input* in, uint16_t key)
{
	return ui_ctrl_chord(in, key, (uint16_t)UI_MOD_CTRL);
}

static void mdk_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_markdown_state* st = (ui_markdown_state*)state;
	const dd_string source = mdk_source(c, d, st);
	st->anchor = mdk_clamp(st->anchor, source.len);
	st->caret = mdk_clamp(st->caret, source.len);
	st->hot_link = 0;
	st->pressed_link = 0;
}

static void mdk_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_markdown_state* st = (const ui_markdown_state*)state;
	const float px = mdk_pad_x(d);
	const float py = mdk_pad_y(d);
	const float width = isfinite(avail.width) ? ui_maxf(0.0f, avail.width - 2.0f * px) : INFINITY;
	const ld_sizef size = ui_md_measure(c, mdk_source(c, d, st), width);
	*out = ui_sizef(size.width + 2.0f * px, size.height + 2.0f * py);
}

static void mdk_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	ui_markdown_state* st = (ui_markdown_state*)state;
	const ld_rectf content = mdk_content(d, bounds);
	(void)l;
	st->width = content.width;
	st->height = content.height;
}

static void mdk_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_markdown_state* st = (const ui_markdown_state*)state;
	const ld_rectf bounds = st->control.bounds;
	ui_md_paint(p, mdk_source(c, d, st), mdk_content(d, bounds), ui_ctx_hot(c) ? st->hot_link : 0, st->anchor,
	            st->caret);
	if (ui_ctx_focused(c))
	{
		ui_paint_focus_ring(p, bounds, 0.0f);
	}
}

static bool mdk_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_markdown_state* st = (ui_markdown_state*)state;
	const dd_string source = mdk_source(c, d, st);
	const uint32_t from = mdk_clamp(st->anchor < st->caret ? st->anchor : st->caret, source.len);
	const uint32_t to = mdk_clamp(st->anchor < st->caret ? st->caret : st->anchor, source.len);
	if (command == (uint32_t)UI_CMD_COPY)
	{
		if (from >= to)
		{
			return false;
		}
		if (run)
		{
			ui_input_clipboard_set(ic, ld_string_sub(source, from, to - from));
		}
		return true;
	}
	if (command == (uint32_t)UI_CMD_SELECT_ALL)
	{
		if (source.len == 0)
		{
			return false;
		}
		if (run)
		{
			st->anchor = 0;
			st->caret = mdk_clamp(source.len, source.len);
			ui_ctx_dirty(c);
		}
		return true;
	}
	return false;
}

static void mdk_select_word(dd_string source, uint32_t at, ui_markdown_state* st)
{
	size_t a = at < source.len ? at : source.len;
	size_t z = a;
	while (a > 0 && md_word_byte(source.p[a - 1]))
	{
		--a;
	}
	while (z < source.len && md_word_byte(source.p[z]))
	{
		++z;
	}
	st->anchor = mdk_clamp(a, source.len);
	st->caret = mdk_clamp(z, source.len);
}

static bool mdk_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_markdown_state* st = (ui_markdown_state*)state;
	const dd_string source = mdk_source(c, d, st);
	const ld_rectf content = mdk_content(d, st->control.bounds);
	uint32_t link = 0;
	dd_string target = dd_string_make(NULL, 0);
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE:
	{
		const uint32_t at = ui_md_hit(c, source, content, in->at, &link, &target);
		if (st->selecting != 0 && at != st->caret)
		{
			st->caret = at;
			ui_ctx_dirty(c);
		}
		if (link != st->hot_link)
		{
			if (link == 0)
			{
				ui_input_tooltip(ic, 0, ui_rectf(0.0f, 0.0f, 0.0f, 0.0f));
			}
			st->hot_link = link;
			ui_ctx_dirty(c);
		}
		if (link != 0)
		{
			/* a link's tooltip is asked of its number, and holds while the pointer stays on the text */
			ui_input_tooltip(ic, link, content);
		}
		ui_input_cursor(ic, link != 0 ? UI_CURSOR_LINK : UI_CURSOR_TEXT);
		return true;
	}
	case UI_IN_POINTER_LEAVE:
		if (st->hot_link != 0)
		{
			st->hot_link = 0;
			ui_ctx_dirty(c);
		}
		return false;
	case UI_IN_POINTER_DOWN:
	{
		const uint32_t at = ui_md_hit(c, source, content, in->at, &link, &target);
		if (in->button == (uint16_t)UI_POINTER_RIGHT)
		{
			ui_event e;
			memset(&e, 0, sizeof e);
			e.type = (uint16_t)UI_EV_CONTEXT;
			e.item = link;
			e.in.point = in->at;
			(void)ui_emit_event(ic, &e);
			return true;
		}
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return false;
		}
		ui_input_focus(ic);
		st->pressed_link = link;
		st->press_at = in->at;
		if (in->clicks >= 2)
		{
			mdk_select_word(source, at, st);
			st->selecting = 0;
		}
		else
		{
			if ((in->mods & UI_MOD_SHIFT) == 0)
			{
				st->anchor = at;
			}
			st->caret = at;
			st->selecting = 1;
			ui_input_capture(ic);
		}
		ui_ctx_dirty(c);
		return true;
	}
	case UI_IN_POINTER_UP:
	{
		const bool dragged = ui_input_dragged(ic, st->press_at, in->at);
		const uint32_t pressed = st->pressed_link;
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return false;
		}
		if (st->selecting != 0)
		{
			st->selecting = 0;
			ui_input_release(ic);
		}
		st->pressed_link = 0;
		if (pressed != 0 && !dragged)
		{
			const uint32_t at = ui_md_hit(c, source, content, in->at, &link, &target);
			if (link == pressed)
			{
				st->anchor = at;
				st->caret = at;
				ui_ctx_dirty(c);
				(void)ui_emit_text(ic, (uint16_t)UI_EV_LINK, pressed, target);
			}
		}
		return true;
	}
	case UI_IN_CAPTURE_LOST:
		st->selecting = 0;
		st->pressed_link = 0;
		return true;
	case UI_IN_KEY_DOWN:
		if (mdk_chord(in, 'C') || mdk_chord(in, UI_KEY_INSERT))
		{
			return mdk_command(ic, d, state, (uint32_t)UI_CMD_COPY, true);
		}
		if (mdk_chord(in, 'A'))
		{
			return mdk_command(ic, d, state, (uint32_t)UI_CMD_SELECT_ALL, true);
		}
		return false;
	default: return false;
	}
}

static dd_status mdk_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_markdown_state* st = (ui_markdown_state*)state;
	(void)d;
	if (bound->kind == UI_BOUND_TEXT)
	{
		st->bound = bound->as.text;
		st->generation = bound->generation;
	}
	else if (bound->kind == UI_BOUND_NONE)
	{
		st->bound = dd_string_make(NULL, 0);
		st->generation = 0;
	}
	else
	{
		return DD_INVALID_ARGUMENT;
	}
	st->anchor = 0;
	st->caret = 0;
	st->hot_link = 0;
	st->pressed_link = 0;
	st->selecting = 0;
	ui_ctx_relayout(c);
	return DD_OK;
}

/* The links of source laid out in box: each as a node below the control's, numbered as a press names it. */
static void mdk_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	typedef struct mdk_snap_link
	{
		uint32_t key;
		dd_string target;
		ld_rectf bounds;
		size_t name_off;
		size_t name_len;
	} mdk_snap_link;
	ui_ctx* c = ui_snapshot_base(s);
	const ui_markdown_state* st = (const ui_markdown_state*)state;
	const dd_string source = mdk_source(c, d, st);
	const ld_rectf content = mdk_content(d, st->control.bounds);
	const bool has_port = c->view != NULL && c->view->bounds.height > 0.0f;
	const ld_rectf port = has_port ? ui_ctx_scrollport(c) : content;
	const float clip_top = has_port ? ui_maxf(content.y, port.y) : content.y;
	const float clip_bottom = content.height > 0.0f
	                              ? (has_port ? ui_minf(content.y + content.height, port.y + port.height)
	                                          : content.y + content.height)
	                              : (has_port ? port.y + port.height : INFINITY);
	md_walk w;
	md_item item;
	node->text = source;
	node->state |= (uint64_t)UI_STATE_READ_ONLY;
	md_walk_begin(&w, c, source, content);
	for (;;)
	{
		const dd_arena_mark mark = dd_arena_save(c->scratch);
		mdk_snap_link links[16];
		uint8_t names[1024];
		uint32_t link_count = 0;
		size_t name_used = 0;
		bool overflow = false;
		uint32_t b;
		if (!md_next(&w, &item))
		{
			dd_arena_restore(c->scratch, mark);
			break;
		}
		if (isfinite(clip_bottom) && item.box.y >= clip_bottom)
		{
			dd_arena_restore(c->scratch, mark);
			break;
		}
		if (item.box.y + item.box.height <= clip_top)
		{
			dd_arena_restore(c->scratch, mark);
			continue;
		}
		for (b = 0; b < item.count && !overflow; ++b)
		{
			const md_block* block = &item.blocks[b];
			size_t i;
			for (i = 0; i < block->piece_count; ++i)
			{
				const md_piece* piece = &block->pieces[i];
				if (piece->link == 0)
				{
					continue;
				}
				if (link_count >= 16u || piece->len > sizeof names - name_used)
				{
					overflow = true;
					break;
				}
				if (piece->len != 0)
				{
					memcpy(names + name_used, block->text.p + piece->display, piece->len);
				}
				links[link_count].key = piece->link;
				links[link_count].target = piece->target;
				links[link_count].bounds = block->box;
				links[link_count].name_off = name_used;
				links[link_count].name_len = piece->len;
				name_used += piece->len;
				link_count += 1u;
			}
		}
		if (!overflow)
		{
			uint32_t k;
			dd_arena_restore(c->scratch, mark);
			for (k = 0; k < link_count; ++k)
			{
				ui_snapshot_entry entry;
				memset(&entry, 0, sizeof entry);
				entry.key = links[k].key;
				entry.role = (uint32_t)UI_ROLE_LINK;
				entry.name = dd_string_make(names + links[k].name_off, links[k].name_len);
				entry.text = links[k].target;
				entry.actions = (uint64_t)UI_CAN_PRESS;
				entry.bounds = links[k].bounds;
				(void)ui_snapshot_add(s, &entry);
			}
		}
		else
		{
			for (b = 0; b < item.count; ++b)
			{
				const md_block* block = &item.blocks[b];
				size_t i;
				for (i = 0; i < block->piece_count; ++i)
				{
					const md_piece* piece = &block->pieces[i];
					ui_snapshot_entry entry;
					if (piece->link == 0)
					{
						continue;
					}
					memset(&entry, 0, sizeof entry);
					entry.key = piece->link;
					entry.role = (uint32_t)UI_ROLE_LINK;
					entry.name = ld_string_sub(block->text, piece->display, piece->len);
					entry.text = piece->target;
					entry.actions = (uint64_t)UI_CAN_PRESS;
					entry.bounds = block->box;
					(void)ui_snapshot_add(s, &entry);
				}
			}
		}
	}
}

/* The target of link number n of source, or false. */
static bool mdk_link(ui_ctx* c, dd_string source, ld_rectf box, uint32_t n, dd_string* target)
{
	md_walk w;
	md_item item;
	const dd_arena_mark mark = dd_arena_save(c->scratch);
	md_walk_begin(&w, c, source, box);
	while (md_next(&w, &item))
	{
		uint32_t b;
		for (b = 0; b < item.count; ++b)
		{
			const md_block* block = &item.blocks[b];
			size_t i;
			for (i = 0; i < block->piece_count; ++i)
			{
				if (block->pieces[i].link == n)
				{
					*target = block->pieces[i].target;
					dd_arena_restore(c->scratch, mark);
					return true;
				}
			}
		}
		dd_arena_restore(c->scratch, mark);
		if (w.links >= n)
		{
			return false;
		}
	}
	dd_arena_restore(c->scratch, mark);
	return false;
}

static dd_status mdk_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_markdown_state* st = (ui_markdown_state*)state;
	if (action->kind == (uint32_t)UI_DO_FOCUS)
	{
		ui_input_focus(ic);
		return DD_OK;
	}
	if (action->kind == (uint32_t)UI_DO_PRESS)
	{
		dd_string target = dd_string_make(NULL, 0);
		if (action->key == 0 || action->key > UINT32_MAX)
		{
			return action->key == 0 ? DD_UNSUPPORTED : DD_NOT_FOUND;
		}
		if (!mdk_link(c, mdk_source(c, d, st), mdk_content(d, st->control.bounds), (uint32_t)action->key, &target))
		{
			return DD_NOT_FOUND;
		}
		(void)ui_emit_text(ic, (uint16_t)UI_EV_LINK, action->key, target);
		return DD_OK;
	}
	return DD_UNSUPPORTED;
}

static const ui_kind_ops markdown_ops = {
	.kind = (uint32_t)UI_MARKDOWN,
	.state_size = (uint32_t)sizeof(ui_markdown_state),
	.state_align = (uint32_t)_Alignof(ui_markdown_state),
	.flags = (uint32_t)(UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_BINDS),
	.role = (uint32_t)UI_ROLE_DOCUMENT,
	.update = mdk_update,
	.measure = mdk_measure,
	.arrange = mdk_arrange,
	.paint = mdk_paint,
	.input = mdk_input,
	.command = mdk_command,
	.bind = mdk_bind,
	.snapshot = mdk_snapshot,
	.act = mdk_act,
};

const ui_kind_ops* ui_ops_markdown(void)
{
	return &markdown_ops;
}
