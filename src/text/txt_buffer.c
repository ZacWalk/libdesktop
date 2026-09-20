// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the text buffer - its lines in one growable block, the caret and selection, movement, grouped undo and redo,
// and the change log its edits make.

#include "libdesktop/text/buffer.h"
#include "libdesktop/text/utf.h"

#include <string.h>

// The document is one block: its line index first, one record per line, then the pool of line bytes. A record refers to
// its bytes by an offset into the block, so the block can move. An edit that puts new bytes in a line appends the whole
// new line to the pool; a deletion closes the gap in place. When the pool has no room, the live lines are copied to a
// fresh block, which reclaims what edits left behind. Each edit reserves the room it needs before it changes anything,
// so a failed edit leaves the document as it was.
//
// The undo history lives in an arena: its steps and items are arrays in it, and its text is copied into it. A group
// records its steps as it makes them, and the arena is compacted by copying the live entries to a fresh arena when it
// holds much more than they need.

// Positions and lengths are int32; a line of more than INT32_MAX bytes is refused.
enum
{
	TXT_EVENT_SLOTS = 32,
	TXT_UNDO_COMPACT_FLOOR = 65536,
	TXT_POOL_FLOOR = 1024,
	TXT_LINES_FLOOR = 16,
};

typedef struct txt_line_rec
{
	uint32_t off;  /* the line's bytes, an offset into the block */
	uint32_t len;  /* their number */
	int32_t width; /* its display width once tabs are expanded: -1 until it is computed */
} txt_line_rec;

_Static_assert(sizeof(txt_line_rec) == 12, "a line record is 12 bytes");

typedef struct txt_step
{
	txt_selection selection;
	bool insert; /* insert, or erase */
	dd_string text;
} txt_step;

typedef struct txt_item
{
	size_t first; /* the first step of the item in the step array */
	size_t count;
} txt_item;

struct txt_buffer
{
	const dd_allocator* alloc; /* the config's: what the document and its history grow through */
	size_t self_size;          /* the bytes of the buffer's own block */
	uint8_t* block;
	size_t block_cap;
	size_t line_cap;
	size_t line_count;
	size_t pool_end; /* the first free byte of the pool: an offset into block */
	size_t longest;  /* an upper bound on the longest line: a line only grows where note_length is called */
	uint64_t revision;

	txt_location cursor;
	txt_location anchor;
	txt_selection selection;
	int32_t ideal_char_pos;
	int32_t tab_size;
	int32_t max_line_len; /* -1: recompute */
	bool read_only;
	bool spell_check;
	bool modified;
	bool group_open;

	size_t undo_pos;
	size_t saved_undo_pos;
	dd_arena undo_arena;
	size_t undo_alloc; /* bytes handed out of the arena since it was made or compacted */
	size_t undo_live;  /* bytes of the entries the history still holds */
	size_t undo_limit; /* the config's: bytes of history kept, past the newest group; 0: no limit */
	txt_step* steps;
	size_t step_count;
	size_t step_cap;
	txt_item* items;
	size_t item_count;
	size_t item_cap;

	txt_event events[TXT_EVENT_SLOTS];
	size_t event_count;
	bool event_overflow;
};

// ---- Small helpers -------------------------------------------------------------------------------------------------

static bool loc_eq(const txt_location a, const txt_location b)
{
	return a.x == b.x && a.y == b.y;
}

// The order of positions: by line, then by byte offset.
static bool loc_less(const txt_location a, const txt_location b)
{
	if (a.y != b.y)
	{
		return a.y < b.y;
	}
	return a.x < b.x;
}

static bool sel_eq(const txt_selection a, const txt_selection b)
{
	return loc_eq(a.start, b.start) && loc_eq(a.end, b.end);
}

static bool sel_empty(const txt_selection s)
{
	return loc_eq(s.start, s.end);
}

static bool sel_valid(const txt_selection s)
{
	return s.start.x >= 0 && s.start.y >= 0 && s.end.x >= 0 && s.end.y >= 0;
}

static txt_selection sel_normalize(const txt_selection s)
{
	txt_selection r;
	if (loc_less(s.start, s.end))
	{
		r.start = s.start;
		r.end = s.end;
	}
	else
	{
		r.start = s.end;
		r.end = s.start;
	}
	return r;
}

static txt_selection sel_make(const txt_location start, const txt_location end)
{
	const txt_selection s = {start, end};
	return s;
}

static txt_location loc_make(const int32_t x, const int32_t y)
{
	const txt_location at = {x, y};
	return at;
}

static int32_t i32_clamp(const int32_t v, const int32_t lo, const int32_t hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static bool is_word_byte(const uint8_t c)
{
	return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool is_space_byte(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static void copy_bytes(uint8_t* dst, const uint8_t* src, const size_t n)
{
	if (n != 0)
	{
		memcpy(dst, src, n);
	}
}

// Whether s lies inside the buffer's own block, which an edit must not read from while it moves that block.
static bool inside_block(const txt_buffer* b, const dd_string s)
{
	if (s.len == 0 || b->block == NULL)
	{
		return false;
	}
	const uintptr_t at = (uintptr_t)s.p;
	const uintptr_t lo = (uintptr_t)b->block;
	return at >= lo && at < lo + b->block_cap;
}

// ---- Lines ---------------------------------------------------------------------------------------------------------

static txt_line_rec* index_of(txt_buffer* b)
{
	return (txt_line_rec*)b->block;
}

static const txt_line_rec* index_of_c(const txt_buffer* b)
{
	return (const txt_line_rec*)b->block;
}

static txt_line_rec* line_rec(txt_buffer* b, const size_t i)
{
	LD_CHECK(i < b->line_count);
	return &index_of(b)[i];
}

static const txt_line_rec* line_rec_c(const txt_buffer* b, const size_t i)
{
	LD_CHECK(i < b->line_count);
	return &index_of_c(b)[i];
}

static dd_string line_bytes(const txt_buffer* b, const size_t i)
{
	const txt_line_rec* rec = line_rec_c(b, i);
	const dd_string text = {b->block + rec->off, rec->len};
	return text;
}

static int32_t line_len(const txt_buffer* b, const size_t i)
{
	return (int32_t)line_rec_c(b, i)->len;
}

// Makes a block of the given line capacity and pool capacity, copies the live lines into it in order, and frees the
// old block. On failure the buffer is unchanged.
static dd_status doc_relocate(txt_buffer* b, const size_t new_line_cap, const size_t new_pool_cap)
{
	size_t index_bytes = 0;
	size_t total = 0;
	if (!dd_mul_size(new_line_cap, sizeof(txt_line_rec), &index_bytes) ||
	    !dd_add_size(index_bytes, new_pool_cap, &total))
	{
		return DD_LIMIT;
	}
	if (total > UINT32_MAX)
	{
		return DD_LIMIT;
	}

	uint8_t* block = (uint8_t*)dd_alloc(b->alloc, total);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}

	txt_line_rec* index = (txt_line_rec*)block;
	size_t used = index_bytes;
	for (size_t i = 0; i < b->line_count; ++i)
	{
		const txt_line_rec* old = line_rec_c(b, i);
		copy_bytes(block + used, b->block + old->off, old->len);
		index[i].off = (uint32_t)used;
		index[i].len = old->len;
		index[i].width = old->width;
		used += old->len;
	}

	dd_free(b->alloc, b->block, b->block_cap);
	b->block = block;
	b->block_cap = total;
	b->line_cap = new_line_cap;
	b->pool_end = used;
	return DD_OK;
}

// Room for lines more lines and bytes more bytes of line text, beyond what the document holds.
static dd_status doc_reserve(txt_buffer* b, const size_t lines, const size_t bytes)
{
	size_t need_lines = 0;
	if (!dd_add_size(b->line_count, lines, &need_lines))
	{
		return DD_LIMIT;
	}

	size_t end = 0;
	if (need_lines <= b->line_cap && dd_add_size(b->pool_end, bytes, &end) && end <= b->block_cap)
	{
		return DD_OK;
	}

	size_t live = 0;
	for (size_t i = 0; i < b->line_count; ++i)
	{
		live += line_rec_c(b, i)->len;
	}

	size_t cap_lines = b->line_cap != 0 ? b->line_cap : TXT_LINES_FLOOR;
	while (cap_lines < need_lines)
	{
		if (cap_lines > SIZE_MAX / 2)
		{
			return DD_LIMIT;
		}
		cap_lines *= 2;
	}

	size_t pool_need = 0;
	if (!dd_add_size(live, bytes, &pool_need))
	{
		return DD_LIMIT;
	}
	size_t pool_cap = pool_need > SIZE_MAX / 2 ? SIZE_MAX : pool_need * 2;
	if (pool_cap < TXT_POOL_FLOOR)
	{
		pool_cap = TXT_POOL_FLOOR;
	}
	return doc_relocate(b, cap_lines, pool_cap);
}

// Writes a fresh record for a new line whose bytes are already in the pool at off.
static void set_rec(txt_line_rec* rec, const size_t off, const size_t len)
{
	rec->off = (uint32_t)off;
	rec->len = (uint32_t)len;
	rec->width = -1;
}

// Records that a line of len bytes now exists: the longest line is never longer than the bound says.
static void note_length(txt_buffer* b, const size_t len)
{
	if (len > b->longest)
	{
		b->longest = len;
	}
}

// Makes `at` a position in the document: its line exists, and its byte offset is within the line.
static txt_location clamp_to_line(const txt_buffer* b, txt_location at)
{
	const int32_t last = (int32_t)b->line_count - 1;
	at.y = i32_clamp(at.y, 0, last);
	at.x = i32_clamp(at.x, 0, line_len(b, (size_t)at.y));
	return at;
}

// Makes `at` a position in the document at the start of a character, so an edit there never splits one.
static txt_location clamp_to_doc(const txt_buffer* b, txt_location at)
{
	at = clamp_to_line(b, at);
	at.x = (int32_t)txt_utf8_floor(line_bytes(b, (size_t)at.y), (size_t)at.x);
	return at;
}

// ---- Change log ----------------------------------------------------------------------------------------------------

static void emit(txt_buffer* b, const txt_event event)
{
	if (b->event_count == TXT_EVENT_SLOTS)
	{
		b->event_overflow = true;
		return;
	}
	b->events[b->event_count++] = event;
}

static void report_lines(txt_buffer* b, const txt_event_kind kind, const int32_t first, const int32_t last)
{
	if (kind == TXT_EVENT_LINES_CHANGED)
	{
		++b->revision;
	}
	const txt_event e = {kind, loc_make(0, 0), first, last, 0};
	emit(b, e);
}

static void report_flag(txt_buffer* b, const txt_event_kind kind)
{
	const txt_event e = {kind, loc_make(0, 0), 0, 0, 0};
	emit(b, e);
}

static void report_line_count(txt_buffer* b, const int32_t at, const int32_t delta)
{
	++b->revision;
	const txt_event e = {TXT_EVENT_LINE_COUNT_CHANGED, loc_make(0, 0), at, delta, b->line_count};
	emit(b, e);
}

static void report_ensure_visible(txt_buffer* b, const txt_location at)
{
	const txt_event e = {TXT_EVENT_ENSURE_VISIBLE, at, 0, 0, 0};
	emit(b, e);
}

// ---- Display columns -----------------------------------------------------------------------------------------------

// The column after the character of text at pos, which starts at column: a tab runs to the next tab stop, and any
// other character, each byte of malformed text among them, is one column.
static int32_t column_after(const txt_buffer* b, const dd_string text, const size_t pos, const int32_t column)
{
	return text.p[pos] == '\t' ? column + b->tab_size - column % b->tab_size : column + 1;
}

static int32_t expanded_line_length(txt_buffer* b, const size_t i)
{
	txt_line_rec* rec = line_rec(b, i);
	if (rec->width == -1)
	{
		int32_t expanded = 0;
		const dd_string text = line_bytes(b, i);
		for (size_t k = 0; k < text.len; k = txt_utf8_step(text, k))
		{
			expanded = column_after(b, text, k, expanded);
		}
		rec->width = expanded;
	}
	return rec->width;
}

static int32_t calc_offset(const txt_buffer* b, const int32_t line, const int32_t x)
{
	int32_t result = 0;
	if (line < 0 || (size_t)line >= b->line_count)
	{
		return result;
	}

	const dd_string text = line_bytes(b, (size_t)line);
	const size_t limit = x < 0 ? 0 : (size_t)x < text.len ? (size_t)x : text.len;
	for (size_t i = 0; i < limit; i = txt_utf8_step(text, i))
	{
		result = column_after(b, text, i, result);
	}
	return result;
}

static int32_t calc_offset_approx(const txt_buffer* b, const int32_t line, const int32_t offset)
{
	if (offset <= 0)
	{
		return 0;
	}
	if (line < 0 || (size_t)line >= b->line_count)
	{
		return 0;
	}

	// The character that reaches the column: the caret goes before it when the column is in its first half, else after
	// it, past all of its bytes.
	const dd_string text = line_bytes(b, (size_t)line);
	int32_t current = 0;
	for (size_t i = 0; i < text.len;)
	{
		const size_t next = txt_utf8_step(text, i);
		current = column_after(b, text, i, current);
		if (current >= offset)
		{
			if (offset <= current - b->tab_size / 2)
			{
				return (int32_t)i;
			}
			return (int32_t)next;
		}
		i = next;
	}
	return (int32_t)text.len;
}

// ---- Splitting text into lines --------------------------------------------------------------------------------------

// The lines text is made of: at each LF a line ends, and one CR before the LF is dropped with it. The last line is what
// follows the last LF, the whole text when there is none, and it drops a CR too.
typedef struct split_state
{
	dd_string text;
	size_t pos;
	bool done;
	size_t width; /* 0: split at each LF; else the bytes are cut into pieces of width bytes */
} split_state;

static bool split_next(split_state* s, dd_string* piece)
{
	if (s->done)
	{
		return false;
	}
	if (s->width != 0)
	{
		// Empty text is one empty piece, as an empty document is one empty line.
		const size_t left = s->text.len - s->pos;
		const size_t take = left < s->width ? left : s->width;
		piece->p = s->text.p != NULL ? s->text.p + s->pos : NULL;
		piece->len = take;
		s->pos += take;
		if (s->pos == s->text.len)
		{
			s->done = true;
		}
		return true;
	}
	const size_t start = s->pos;
	size_t end = start;
	while (end < s->text.len && s->text.p[end] != '\n')
	{
		++end;
	}
	const bool more = end < s->text.len;
	size_t kept = end;
	if (kept > start && s->text.p[kept - 1] == '\r')
	{
		kept--;
	}
	// Empty text may have no bytes at all, and C defines no arithmetic on a null pointer.
	piece->p = s->text.p != NULL ? s->text.p + start : NULL;
	piece->len = kept - start;
	if (more)
	{
		s->pos = end + 1;
	}
	else
	{
		s->done = true;
	}
	return true;
}

static size_t count_line_feeds(const dd_string text)
{
	size_t n = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\n')
		{
			++n;
		}
	}
	return n;
}

// ---- Primitive edits: they change the document, and report what they changed ---------------------------------------

static void invalidate_line(txt_buffer* b, const size_t index)
{
	txt_line_rec* rec = line_rec(b, index);
	const int32_t old_len = rec->width;
	rec->width = -1;

	report_lines(b, TXT_EVENT_LINES_CHANGED, (int32_t)index, (int32_t)index);

	// Until a caller asks for the maximum, leave the edited line's width lazy too.
	if (b->max_line_len >= 0)
	{
		const int32_t new_len = expanded_line_length(b, index);
		if (new_len >= b->max_line_len)
		{
			b->max_line_len = new_len;
		}
		else if (old_len == b->max_line_len)
		{
			b->max_line_len = -1;
		}
	}

	report_flag(b, TXT_EVENT_INVALIDATE_SCROLLBAR);
}

// Keeps the caret, anchor and selection inside the document after text is deleted. Like an insertion, a deletion does
// not move them through the text, so they are only kept on their lines: the view places them from the edit's result,
// and every position the buffer is given is clamped to a character start before it is used.
static void clamp_locations(txt_buffer* b)
{
	b->cursor = clamp_to_line(b, b->cursor);
	b->anchor = clamp_to_line(b, b->anchor);
	b->selection.start = clamp_to_line(b, b->selection.start);
	b->selection.end = clamp_to_line(b, b->selection.end);
}

// The line at y, with `ins` put in at byte x. ins is not empty and does not lie in the block.
static dd_status line_insert(txt_buffer* b, const size_t y, const size_t x, const dd_string ins)
{
	const size_t old_len = line_rec_c(b, y)->len;
	size_t new_len = 0;
	if (!dd_add_size(old_len, ins.len, &new_len) || new_len > INT32_MAX)
	{
		return DD_LIMIT;
	}

	// The line last in the pool grows where it is, so typing into a long line moves its tail, not the whole line.
	txt_line_rec* last = line_rec(b, y);
	if (last->off + old_len == b->pool_end && b->block_cap - b->pool_end >= ins.len)
	{
		uint8_t* p = b->block + last->off;
		memmove(p + x + ins.len, p + x, old_len - x);
		copy_bytes(p + x, ins.p, ins.len);
		last->len = (uint32_t)new_len;
		last->width = -1;
		note_length(b, new_len);
		b->pool_end += ins.len;
		return DD_OK;
	}

	const dd_status status = doc_reserve(b, 0, new_len);
	if (status != DD_OK)
	{
		return status;
	}

	const txt_line_rec* rec = line_rec_c(b, y);
	const uint8_t* src = b->block + rec->off;
	uint8_t* dst = b->block + b->pool_end;
	copy_bytes(dst, src, x);
	copy_bytes(dst + x, ins.p, ins.len);
	copy_bytes(dst + x + ins.len, src + x, old_len - x);
	set_rec(line_rec(b, y), b->pool_end, new_len);
	note_length(b, new_len);
	b->pool_end += new_len;
	return DD_OK;
}

// Removes bytes [sx, ex) of line y in place: the line keeps its place in the pool.
static void line_delete_in_place(txt_buffer* b, const size_t y, const size_t sx, const size_t ex)
{
	txt_line_rec* rec = line_rec(b, y);
	uint8_t* p = b->block + rec->off;
	memmove(p + sx, p + ex, rec->len - ex);
	if (rec->off + rec->len == b->pool_end)
	{
		b->pool_end -= ex - sx;
	}
	rec->len -= (uint32_t)(ex - sx);
	rec->width = -1;
}

// Joins line sy up to sx with line ey from ex on, and drops the lines between them.
static dd_status lines_delete_range(txt_buffer* b, const size_t sy, const size_t sx, const size_t ey, const size_t ex)
{
	const size_t end_len = line_rec_c(b, ey)->len;
	size_t new_len = 0;
	if (!dd_add_size(sx, end_len - ex, &new_len) || new_len > (size_t)INT32_MAX)
	{
		return DD_LIMIT;
	}
	const dd_status status = doc_reserve(b, 0, new_len);
	if (status != DD_OK)
	{
		return status;
	}

	const uint8_t* start_src = b->block + line_rec_c(b, sy)->off;
	const uint8_t* end_src = b->block + line_rec_c(b, ey)->off;
	uint8_t* dst = b->block + b->pool_end;
	copy_bytes(dst, start_src, sx);
	copy_bytes(dst + sx, end_src + ex, end_len - ex);
	set_rec(line_rec(b, sy), b->pool_end, new_len);
	note_length(b, new_len);
	b->pool_end += new_len;

	txt_line_rec* index = index_of(b);
	memmove(index + sy + 1, index + ey + 1, (b->line_count - ey - 1) * sizeof(txt_line_rec));
	b->line_count -= ey - sy;
	return DD_OK;
}

// Inserts text at at, which the buffer does not read from: a single line changes in place, and text with line feeds
// splits the line. text is not empty.
static dd_status prim_insert_text(txt_buffer* b, txt_location at, const dd_string text, txt_location* result)
{
	/* A recorded position can lie past its line once a history is replayed over text that has changed: it is clamped,
	   as every position the buffer is given is. */
	at = clamp_to_doc(b, at);
	const size_t y = (size_t)at.y;
	const size_t x = (size_t)at.x;
	const size_t feeds = count_line_feeds(text);

	if (feeds == 0)
	{
		dd_string piece = text;
		if (piece.len != 0 && piece.p[piece.len - 1] == '\r')
		{
			piece.len--;
		}

		if (piece.len != 0)
		{
			const dd_status status = line_insert(b, y, x, piece);
			if (status != DD_OK)
			{
				return status;
			}
		}
		else
		{
			// An empty insertion still replaces the line's text, so its width is recomputed.
			line_rec(b, y)->width = -1;
		}
		invalidate_line(b, y);
		*result = loc_make(at.x + (int32_t)piece.len, at.y);
		return DD_OK;
	}

	// The first piece joins the line before at, the middle pieces are lines of their own, and the last piece joins the
	// tail of the line after at.
	split_state split = {text, 0, false, 0};
	dd_string first = {NULL, 0};
	dd_string last = {NULL, 0};
	size_t middle_bytes = 0;
	split_next(&split, &first);
	for (size_t k = 1; k <= feeds; ++k)
	{
		dd_string piece = {NULL, 0};
		split_next(&split, &piece);
		if (k < feeds)
		{
			middle_bytes += piece.len;
		}
		else
		{
			last = piece;
		}
	}

	const size_t old_len = line_rec_c(b, y)->len;
	size_t total = 0;
	const size_t tail = old_len - x;
	if (!dd_add_size(x, first.len, &total) || !dd_add_size(total, middle_bytes, &total) ||
	    !dd_add_size(total, last.len, &total) || !dd_add_size(total, tail, &total) || total > (size_t)INT32_MAX)
	{
		return DD_LIMIT;
	}

	const dd_status status = doc_reserve(b, feeds, total);
	if (status != DD_OK)
	{
		return status;
	}

	// The old line is read after the reserve, which may have moved the block.
	const uint8_t* src = b->block + line_rec_c(b, y)->off;
	const size_t line_count_before = b->line_count;
	txt_line_rec* index = index_of(b);
	memmove(index + y + 1 + feeds, index + y + 1, (line_count_before - y - 1) * sizeof(txt_line_rec));
	b->line_count = line_count_before + feeds;

	uint8_t* dst = b->block + b->pool_end;
	copy_bytes(dst, src, x);
	copy_bytes(dst + x, first.p, first.len);
	set_rec(&index[y], b->pool_end, x + first.len);
	note_length(b, x + first.len);
	b->pool_end += x + first.len;

	split = (split_state){text, 0, false, 0};
	split_next(&split, &first);
	for (size_t k = 1; k <= feeds; ++k)
	{
		dd_string piece = {NULL, 0};
		split_next(&split, &piece);
		uint8_t* out = b->block + b->pool_end;
		copy_bytes(out, piece.p, piece.len);
		if (k < feeds)
		{
			set_rec(&index[y + k], b->pool_end, piece.len);
			note_length(b, piece.len);
			b->pool_end += piece.len;
		}
		else
		{
			copy_bytes(out + piece.len, src + x, tail);
			set_rec(&index[y + k], b->pool_end, piece.len + tail);
			note_length(b, piece.len + tail);
			b->pool_end += piece.len + tail;
		}
	}

	b->max_line_len = -1;
	report_line_count(b, at.y, (int32_t)feeds);
	*result = loc_make((int32_t)last.len, (int32_t)(y + feeds));
	return DD_OK;
}

// Deletes the range sel, which is ordered and not empty, and reports the caret's place: its start.
static dd_status prim_delete_range(txt_buffer* b, txt_selection sel, txt_location* result)
{
	sel = sel_normalize(sel_make(clamp_to_doc(b, sel.start), clamp_to_doc(b, sel.end)));
	const size_t sy = (size_t)sel.start.y;
	const size_t ey = (size_t)sel.end.y;
	if (sy == ey)
	{
		line_delete_in_place(b, sy, (size_t)sel.start.x, (size_t)sel.end.x);
		clamp_locations(b);
		invalidate_line(b, sy);
	}
	else
	{
		const dd_status status = lines_delete_range(b, sy, (size_t)sel.start.x, ey, (size_t)sel.end.x);
		if (status != DD_OK)
		{
			return status;
		}
		clamp_locations(b);
		b->max_line_len = -1;
		report_line_count(b, sel.start.y, sel.start.y - sel.end.y);
	}
	*result = sel.start;
	return DD_OK;
}

// Deletes the code point before at, or the line break before it when at starts a line, and reports where that leaves
// the caret.
static dd_status prim_delete_before(txt_buffer* b, txt_location at, txt_location* result)
{
	at = clamp_to_doc(b, at);
	if (at.x == 0)
	{
		if (at.y > 0)
		{
			const txt_location prev_end = loc_make(line_len(b, (size_t)at.y - 1), at.y - 1);
			const txt_selection join = sel_make(prev_end, loc_make(0, at.y));
			return prim_delete_range(b, join, result);
		}
		*result = at;
		clamp_locations(b);
		return DD_OK;
	}

	const dd_string text = line_bytes(b, (size_t)at.y);
	const size_t start_x = txt_utf8_prev(text, (size_t)at.x);
	line_delete_in_place(b, (size_t)at.y, start_x, (size_t)at.x);
	*result = loc_make((int32_t)start_x, at.y);
	invalidate_line(b, (size_t)at.y);
	clamp_locations(b);
	return DD_OK;
}

// ---- Caret and selection --------------------------------------------------------------------------------------------

static void set_cursor(txt_buffer* b, const txt_location at)
{
	if (!loc_eq(b->cursor, at))
	{
		b->cursor = at;
		b->ideal_char_pos = calc_offset(b, b->cursor.y, b->cursor.x);
		report_flag(b, TXT_EVENT_INVALIDATE_CARET);
	}
}

static void select_range(txt_buffer* b, const txt_selection sel)
{
	if (sel_eq(b->selection, sel))
	{
		return;
	}

	LD_CHECK(sel_valid(sel));
	b->anchor = sel.start;
	set_cursor(b, sel.end);
	report_ensure_visible(b, sel.end);
	report_flag(b, TXT_EVENT_INVALIDATE_CARET);
	report_lines(b, TXT_EVENT_INVALIDATE_LINES, sel.start.y, sel.end.y);
	report_lines(b, TXT_EVENT_INVALIDATE_LINES, b->selection.start.y, b->selection.end.y);
	b->selection = sel;
}

static void finalize_move(txt_buffer* b, const bool selecting)
{
	b->ideal_char_pos = calc_offset(b, b->cursor.y, b->cursor.x);
	report_ensure_visible(b, b->cursor);
	if (!selecting)
	{
		b->anchor = b->cursor;
	}
	select_range(b, sel_make(b->anchor, b->cursor));
}

// ---- Document lifecycle ---------------------------------------------------------------------------------------------

static void undo_free(txt_buffer* b)
{
	dd_arena_free(&b->undo_arena);
	dd_arena_init_growable(&b->undo_arena, b->alloc, 0);
	b->undo_alloc = 0;
	b->undo_live = 0;
	b->steps = NULL;
	b->step_count = 0;
	b->step_cap = 0;
	b->items = NULL;
	b->item_count = 0;
	b->item_cap = 0;
}

void txt_buffer_reset(txt_buffer* b)
{
	b->tab_size = 4;
	b->max_line_len = -1;
	b->ideal_char_pos = -1;
	b->anchor = loc_make(0, 0);
	for (size_t i = 0; i < b->line_count; ++i)
	{
		line_rec(b, i)->width = -1;
	}
	b->cursor = loc_make(0, 0);
	b->selection = sel_make(b->cursor, b->cursor);
}

// Replaces every line with the lines of text, cut at each LF or, when width is set, into pieces of width bytes; in one
// new block. On failure the document is unchanged.
static dd_status doc_replace(txt_buffer* b, const dd_string text, const size_t width)
{
	size_t lines = 0;
	size_t bytes = 0;
	split_state split = {text, 0, false, width};
	dd_string piece = {NULL, 0};
	while (split_next(&split, &piece))
	{
		if (piece.len > (size_t)INT32_MAX || !dd_add_size(lines, 1, &lines) || lines > (size_t)INT32_MAX ||
		    !dd_add_size(bytes, piece.len, &bytes))
		{
			return DD_LIMIT;
		}
	}
	if (bytes > UINT32_MAX)
	{
		return DD_LIMIT;
	}

	size_t cap_lines = TXT_LINES_FLOOR;
	while (cap_lines < lines)
	{
		if (cap_lines > SIZE_MAX / 2)
		{
			return DD_LIMIT;
		}
		cap_lines *= 2;
	}
	size_t index_bytes = 0;
	if (!dd_mul_size(cap_lines, sizeof(txt_line_rec), &index_bytes))
	{
		return DD_LIMIT;
	}
	size_t pool = TXT_POOL_FLOOR;
	if (bytes >= TXT_POOL_FLOOR)
	{
		if (!dd_add_size(bytes, bytes / 2, &pool))
		{
			pool = bytes;
		}
	}

	size_t total = 0;
	if (!dd_add_size(index_bytes, pool, &total) || total > UINT32_MAX)
	{
		pool = bytes;
		if (!dd_add_size(index_bytes, pool, &total) || total > UINT32_MAX)
		{
			return DD_LIMIT;
		}
	}
	uint8_t* block = (uint8_t*)dd_alloc(b->alloc, total);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}

	txt_line_rec* index = (txt_line_rec*)block;
	size_t used = index_bytes;
	split = (split_state){text, 0, false, width};
	size_t n = 0;
	while (split_next(&split, &piece))
	{
		copy_bytes(block + used, piece.p, piece.len);
		set_rec(&index[n], used, piece.len);
		used += piece.len;
		++n;
	}

	dd_free(b->alloc, b->block, b->block_cap);
	b->block = block;
	b->block_cap = total;
	b->line_cap = cap_lines;
	b->line_count = n;
	b->pool_end = used;
	b->longest = 0;
	++b->revision;
	for (size_t i = 0; i < n; ++i)
	{
		note_length(b, index[i].len);
	}
	return DD_OK;
}

size_t txt_buffer_size(const txt_buffer_config* config)
{
	LD_CHECK(config != NULL);
	return sizeof(txt_buffer);
}

dd_status txt_buffer_init(const dd_slice_u8 block, const txt_buffer_config* config, txt_buffer** out)
{
	LD_CHECK(config != NULL && out != NULL);
	if (config->alloc == NULL || ((uintptr_t)block.p & 7u) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (block.len < sizeof(txt_buffer))
	{
		return DD_TOO_SMALL;
	}

	txt_buffer* b = (txt_buffer*)block.p;
	memset(b, 0, sizeof *b);
	b->alloc = config->alloc;
	b->undo_limit = config->undo_limit;
	b->self_size = sizeof *b;
	dd_arena_init_growable(&b->undo_arena, b->alloc, 0);
	b->tab_size = 4;
	b->max_line_len = -1;
	b->ideal_char_pos = -1;
	b->selection = sel_make(loc_make(0, 0), loc_make(0, 0));

	const dd_status status = doc_replace(b, (dd_string){NULL, 0}, 0);
	if (status != DD_OK)
	{
		return status;
	}
	*out = b;
	return DD_OK;
}

dd_status txt_buffer_create(const txt_buffer_config* config, const dd_allocator* alloc, txt_buffer** out)
{
	LD_CHECK(config != NULL && alloc != NULL && out != NULL);
	const size_t size = txt_buffer_size(config);
	uint8_t* block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	const dd_status status = txt_buffer_init(dd_slice_u8_make(block, size), config, out);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
	}
	return status;
}

void txt_buffer_fini(txt_buffer* b)
{
	if (b == NULL)
	{
		return;
	}
	dd_arena_free(&b->undo_arena);
	dd_free(b->alloc, b->block, b->block_cap);
	b->block = NULL;
	b->block_cap = 0;
	b->line_count = 0;
}

void txt_buffer_destroy(txt_buffer* b, const dd_allocator* alloc)
{
	if (b == NULL)
	{
		return;
	}
	LD_CHECK(alloc != NULL);
	const size_t size = b->self_size;
	txt_buffer_fini(b);
	dd_free(alloc, b, size);
}

// What replacing the whole document leaves to do: its history is gone, its locations are made valid, and its widest
// line is found again.
static void finish_replace(txt_buffer* b)
{
	undo_free(b);
	b->undo_pos = 0;
	b->saved_undo_pos = 0;
	b->max_line_len = -1;
	clamp_locations(b);
	b->ideal_char_pos = -1;
}

dd_status txt_buffer_set_text(txt_buffer* b, const dd_string text)
{
	LD_CHECK(!inside_block(b, text));
	LD_CHECK(!b->group_open);
	const dd_status status = doc_replace(b, text, 0);
	if (status != DD_OK)
	{
		return status;
	}
	finish_replace(b);
	return DD_OK;
}

dd_status txt_buffer_set_byte_lines(txt_buffer* b, const dd_string bytes, size_t per_line)
{
	LD_CHECK(!inside_block(b, bytes));
	LD_CHECK(!b->group_open);
	if (per_line == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (per_line > (size_t)INT32_MAX)
	{
		per_line = (size_t)INT32_MAX;
	}
	const dd_status status = doc_replace(b, bytes, per_line);
	if (status != DD_OK)
	{
		return status;
	}
	finish_replace(b);
	return DD_OK;
}

static void drop_redo(txt_buffer* b);

dd_status txt_buffer_append_line(txt_buffer* b, const dd_string text)
{
	LD_CHECK(!inside_block(b, text));
	if (text.len > (size_t)INT32_MAX || b->line_count >= (size_t)INT32_MAX)
	{
		return DD_LIMIT;
	}
	const dd_status status = doc_reserve(b, 1, text.len);
	if (status != DD_OK)
	{
		return status;
	}
	drop_redo(b);

	copy_bytes(b->block + b->pool_end, text.p, text.len);
	set_rec(&index_of(b)[b->line_count], b->pool_end, text.len);
	note_length(b, text.len);
	b->pool_end += text.len;
	b->line_count++;
	++b->revision;
	return DD_OK;
}

dd_status txt_buffer_clear(txt_buffer* b)
{
	LD_CHECK(!b->group_open);
	const dd_status status = doc_replace(b, (dd_string){NULL, 0}, 0);
	if (status != DD_OK)
	{
		return status;
	}

	undo_free(b);
	b->undo_pos = 0;
	b->saved_undo_pos = 0;
	b->read_only = false;
	txt_buffer_reset(b);
	return DD_OK;
}

// ---- Undo history --------------------------------------------------------------------------------------------------

static void* undo_alloc(txt_buffer* b, const size_t count, const size_t size, const size_t align)
{
	size_t bytes = 0;
	if (!dd_mul_size(count, size, &bytes) || bytes == 0)
	{
		return NULL;
	}
	void* p = dd_arena_alloc_uninit(&b->undo_arena, bytes, align);
	if (p == NULL)
	{
		b->undo_arena.failed = false;
		return NULL;
	}
	b->undo_alloc += bytes;
	return p;
}

// Room for n more steps in the step array.
static dd_status undo_reserve_steps(txt_buffer* b, const size_t n)
{
	size_t need = 0;
	if (!dd_add_size(b->step_count, n, &need))
	{
		return DD_LIMIT;
	}
	if (need <= b->step_cap)
	{
		return DD_OK;
	}

	size_t cap = b->step_cap * 2;
	if (cap < need)
	{
		cap = need;
	}
	if (cap < 16)
	{
		cap = 16;
	}
	txt_step* steps = undo_alloc(b, cap, sizeof(txt_step), _Alignof(txt_step));
	if (steps == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (b->step_count != 0)
	{
		memcpy(steps, b->steps, b->step_count * sizeof(txt_step));
	}
	b->steps = steps;
	b->step_cap = cap;
	return DD_OK;
}

// Room for n more items in the item array.
static dd_status undo_reserve_items(txt_buffer* b, const size_t n)
{
	size_t need = 0;
	if (!dd_add_size(b->item_count, n, &need))
	{
		return DD_LIMIT;
	}
	if (need <= b->item_cap)
	{
		return DD_OK;
	}

	size_t cap = b->item_cap * 2;
	if (cap < need)
	{
		cap = need;
	}
	if (cap < 16)
	{
		cap = 16;
	}
	txt_item* items = undo_alloc(b, cap, sizeof(txt_item), _Alignof(txt_item));
	if (items == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (b->item_count != 0)
	{
		memcpy(items, b->items, b->item_count * sizeof(txt_item));
	}
	b->items = items;
	b->item_cap = cap;
	return DD_OK;
}

// Allocates uninitialised bytes in the undo arena, leaving it usable on failure.
static dd_status undo_alloc_bytes(txt_buffer* b, const size_t bytes, uint8_t** out)
{
	if (bytes == 0)
	{
		*out = NULL;
		return DD_OK;
	}
	uint8_t* p = dd_arena_alloc_uninit(&b->undo_arena, bytes, 1);
	if (p == NULL)
	{
		b->undo_arena.failed = false;
		return DD_NO_MEMORY;
	}
	b->undo_alloc += bytes;
	*out = p;
	return DD_OK;
}

// A copy of text in the arena. Empty text needs no copy.
static dd_status undo_copy(txt_buffer* b, const dd_string text, dd_string* out)
{
	if (text.len == 0)
	{
		*out = (dd_string){NULL, 0};
		return DD_OK;
	}
	uint8_t* p = NULL;
	const dd_status status = undo_alloc_bytes(b, text.len, &p);
	if (status != DD_OK)
	{
		return status;
	}
	memcpy(p, text.p, text.len);
	const dd_string copy = {p, text.len};
	*out = copy;
	return DD_OK;
}

static size_t step_bytes(const txt_step* step)
{
	return sizeof(txt_step) + step->text.len;
}

// Forgets the steps that were undone. An edit after an undo drops them, and so does an append: a redo would replay them
// over text that the append has changed, so the buffer does not keep them.
static void drop_redo(txt_buffer* b)
{
	if (b->undo_pos >= b->item_count)
	{
		return;
	}
	const size_t keep = b->items[b->undo_pos].first;
	if (b->saved_undo_pos > b->undo_pos) b->saved_undo_pos = SIZE_MAX;
	for (size_t i = keep; i < b->step_count; ++i)
	{
		b->undo_live -= step_bytes(&b->steps[i]);
	}
	for (size_t i = b->undo_pos; i < b->item_count; ++i)
	{
		b->undo_live -= sizeof(txt_item);
	}
	b->step_count = keep;
	b->item_count = b->undo_pos;
}

// Appends a step the caller has room for: undo_reserve_steps has been called.
static void push_step(txt_buffer* b, const bool insert, const txt_selection sel, const dd_string text)
{
	LD_CHECK(b->step_count < b->step_cap);
	txt_step* step = &b->steps[b->step_count++];
	step->selection = sel;
	step->insert = insert;
	step->text = text;
	b->undo_live += step_bytes(step);
}

// Drops the oldest groups while the history holds more than its limit, but never the newest: a group larger than the
// limit can still be undone, until the next one. The saved position moves with them, and is lost once it is dropped.
static void undo_trim(txt_buffer* b)
{
	if (b->undo_limit == 0)
	{
		return;
	}
	size_t drop = 0;
	size_t live = b->undo_live;
	while (drop + 1 < b->item_count && live > b->undo_limit)
	{
		const txt_item* item = &b->items[drop];
		for (size_t i = 0; i < item->count; ++i)
		{
			live -= step_bytes(&b->steps[item->first + i]);
		}
		live -= sizeof(txt_item);
		++drop;
	}
	if (drop == 0)
	{
		return;
	}

	const size_t first = b->items[drop].first;
	memmove(b->steps, b->steps + first, (b->step_count - first) * sizeof(txt_step));
	b->step_count -= first;
	memmove(b->items, b->items + drop, (b->item_count - drop) * sizeof(txt_item));
	b->item_count -= drop;
	for (size_t i = 0; i < b->item_count; ++i)
	{
		b->items[i].first -= first;
	}
	b->undo_pos -= drop;
	if (b->saved_undo_pos != SIZE_MAX)
		b->saved_undo_pos = b->saved_undo_pos >= drop ? b->saved_undo_pos - drop : SIZE_MAX;
	b->undo_live = live;
}

// Gives the history a compact arena when it holds much more than its live entries need. The step and item arrays grow
// by doubling, so a history of small edits holds about twice its live size with nothing dead: compaction waits until
// the arena is four times that, which keeps it amortised linear. The copy is abandoned, and the old arena kept, when
// the fresh one cannot be made.
static void undo_compact(txt_buffer* b)
{
	if (b->undo_alloc <= b->undo_live * 4 + TXT_UNDO_COMPACT_FLOOR)
	{
		return;
	}

	dd_arena fresh;
	dd_arena_init_growable(&fresh, b->alloc, 0);
	txt_item* items = dd_arena_array(&fresh, b->item_count != 0 ? b->item_count : 1, sizeof(txt_item),
	                                 _Alignof(txt_item));
	txt_step* steps = dd_arena_array(&fresh, b->step_count != 0 ? b->step_count : 1, sizeof(txt_step),
	                                 _Alignof(txt_step));
	if (items == NULL || steps == NULL)
	{
		dd_arena_free(&fresh);
		return;
	}

	size_t allocated = (b->item_count != 0 ? b->item_count : 1) * sizeof(txt_item) +
	                   (b->step_count != 0 ? b->step_count : 1) * sizeof(txt_step);
	if (b->item_count != 0)
	{
		memcpy(items, b->items, b->item_count * sizeof(txt_item));
	}
	for (size_t i = 0; i < b->step_count; ++i)
	{
		steps[i] = b->steps[i];
		if (steps[i].text.len == 0)
		{
			continue;
		}
		uint8_t* p = dd_arena_alloc_uninit(&fresh, steps[i].text.len, 1);
		if (p == NULL)
		{
			dd_arena_free(&fresh);
			return;
		}
		memcpy(p, steps[i].text.p, steps[i].text.len);
		steps[i].text = (dd_string){p, steps[i].text.len};
		allocated += steps[i].text.len;
	}

	dd_arena_free(&b->undo_arena);
	b->undo_arena = fresh;
	b->items = items;
	b->item_cap = b->item_count != 0 ? b->item_count : 1;
	b->steps = steps;
	b->step_cap = b->step_count != 0 ? b->step_count : 1;
	b->undo_alloc = allocated;
}

// ---- Undo groups ----------------------------------------------------------------------------------------------------

static txt_buffer* group_buffer(txt_group* g)
{
	LD_CHECK(g != NULL && g->open && g->buffer != NULL);
	return g->buffer;
}

dd_status txt_group_begin(txt_buffer* b, txt_group* g)
{
	LD_CHECK(b != NULL && g != NULL);
	LD_CHECK(!b->group_open);
	const dd_status status = undo_reserve_items(b, 1);
	if (status != DD_OK)
	{
		return status;
	}

	g->buffer = b;
	g->first_step = b->step_count;
	g->open = true;
	b->group_open = true;
	return DD_OK;
}

void txt_group_end(txt_group* g)
{
	txt_buffer* b = group_buffer(g);
	g->open = false;
	b->group_open = false;

	const size_t made = b->step_count - g->first_step;
	if (made == 0)
	{
		return;
	}

	// Edits after an undo drop the steps that were undone: the new steps move down over them.
	if (b->saved_undo_pos > b->undo_pos) b->saved_undo_pos = SIZE_MAX;
	const size_t keep = b->undo_pos < b->item_count ? b->items[b->undo_pos].first : g->first_step;
	for (size_t i = keep; i < g->first_step; ++i)
	{
		b->undo_live -= step_bytes(&b->steps[i]);
	}
	for (size_t i = b->undo_pos; i < b->item_count; ++i)
	{
		b->undo_live -= sizeof(txt_item);
	}
	memmove(b->steps + keep, b->steps + g->first_step, made * sizeof(txt_step));
	b->step_count = keep + made;

	b->item_count = b->undo_pos;
	b->items[b->item_count].first = keep;
	b->items[b->item_count].count = made;
	b->item_count++;
	b->undo_live += sizeof(txt_item);
	b->undo_pos = b->item_count;

	undo_trim(b);
	undo_compact(b);
}

// ---- Grouped edits --------------------------------------------------------------------------------------------------

dd_status txt_buffer_insert_text(txt_group* g, txt_location at, const dd_string text, txt_location* end)
{
	txt_buffer* b = group_buffer(g);
	LD_CHECK(end != NULL && !inside_block(b, text));
	at = clamp_to_doc(b, at);
	if (text.len == 0)
	{
		*end = at;
		return DD_OK;
	}

	dd_status status = undo_reserve_steps(b, 1);
	if (status != DD_OK)
	{
		return status;
	}
	dd_string copy = {NULL, 0};
	status = undo_copy(b, text, &copy);
	if (status != DD_OK)
	{
		return status;
	}

	txt_location result = at;
	status = prim_insert_text(b, at, text, &result);
	if (status != DD_OK)
	{
		return status;
	}

	push_step(b, true, sel_make(at, result), copy);
	b->modified = true;
	*end = result;
	return DD_OK;
}

dd_status txt_buffer_insert_char(txt_group* g, txt_location at, const uint8_t c, txt_location* end)
{
	txt_buffer* b = group_buffer(g);
	LD_CHECK(end != NULL);
	at = clamp_to_doc(b, at);
	if (c == '\r')
	{
		*end = at;
		return DD_OK;
	}

	dd_status status = undo_reserve_steps(b, 1);
	if (status != DD_OK)
	{
		return status;
	}
	const dd_string one = {&c, 1};
	dd_string copy = {NULL, 0};
	status = undo_copy(b, one, &copy);
	if (status != DD_OK)
	{
		return status;
	}

	txt_location result = at;
	status = prim_insert_text(b, at, one, &result);
	if (status != DD_OK)
	{
		return status;
	}

	push_step(b, true, sel_make(at, result), copy);
	b->modified = true;
	*end = result;
	return DD_OK;
}

// The text of range sel with its lines joined by sep, in the undo arena.
static dd_status undo_range_text(txt_buffer* b, const txt_selection sel, const dd_string sep, dd_string* out);

dd_status txt_buffer_delete_selection(txt_group* g, txt_selection sel, txt_location* start)
{
	txt_buffer* b = group_buffer(g);
	LD_CHECK(start != NULL);
	sel = sel_normalize(sel_make(clamp_to_doc(b, sel.start), clamp_to_doc(b, sel.end)));
	if (sel_empty(sel))
	{
		*start = sel.start;
		return DD_OK;
	}

	dd_status status = undo_reserve_steps(b, 1);
	if (status != DD_OK)
	{
		return status;
	}
	dd_string copy = {NULL, 0};
	status = undo_range_text(b, sel, (dd_string){(const uint8_t*)"\n", 1}, &copy);
	if (status != DD_OK)
	{
		return status;
	}

	txt_location result = sel.start;
	status = prim_delete_range(b, sel, &result);
	if (status != DD_OK)
	{
		return status;
	}

	push_step(b, false, sel, copy);
	b->modified = true;
	*start = result;
	return DD_OK;
}

dd_status txt_buffer_delete_before(txt_group* g, txt_location at, txt_location* result)
{
	txt_buffer* b = group_buffer(g);
	LD_CHECK(result != NULL);
	at = clamp_to_doc(b, at);

	// What the step records is decided first, so its text can be copied before the document moves.
	bool record = false;
	txt_selection rec_sel = sel_make(at, at);
	dd_string rec_text = {NULL, 0};
	dd_string piece = {NULL, 0};
	if (at.x == 0)
	{
		if (at.y > 0)
		{
			record = true;
			rec_sel = sel_make(loc_make(line_len(b, (size_t)at.y - 1), at.y - 1), loc_make(0, at.y));
			piece = (dd_string){(const uint8_t*)"\n", 1};
		}
	}
	else
	{
		const dd_string text = line_bytes(b, (size_t)at.y);
		const size_t start_x = txt_utf8_prev(text, (size_t)at.x);
		record = true;
		rec_sel = sel_make(loc_make((int32_t)start_x, at.y), at);
		piece = (dd_string){text.p + start_x, (size_t)at.x - start_x};
	}

	dd_status status = DD_OK;
	if (record)
	{
		status = undo_reserve_steps(b, 1);
		if (status != DD_OK)
		{
			return status;
		}
		status = undo_copy(b, piece, &rec_text);
		if (status != DD_OK)
		{
			return status;
		}
	}

	txt_location where = at;
	status = prim_delete_before(b, at, &where);
	if (status != DD_OK)
	{
		return status;
	}

	if (record)
	{
		push_step(b, false, rec_sel, rec_text);
	}
	b->modified = true;
	*result = where;
	return DD_OK;
}

// Replaces sel_in with text atomically: checks limits and reserves all document and undo storage before mutating.
static dd_status replace_range_atomic(txt_group* g, const txt_selection sel_in, const dd_string text,
                                      txt_selection* result)
{
	txt_buffer* b = group_buffer(g);
	LD_CHECK(result != NULL && !inside_block(b, text));
	const txt_selection sel = sel_normalize(sel_make(clamp_to_doc(b, sel_in.start), clamp_to_doc(b, sel_in.end)));
	const bool has_del = !sel_empty(sel);
	const bool has_ins = text.len != 0;
	if (!has_del && !has_ins)
	{
		*result = sel;
		return DD_OK;
	}

	const size_t sy = (size_t)sel.start.y;
	const size_t ey = (size_t)sel.end.y;
	const size_t sx = (size_t)sel.start.x;
	const size_t ex = (size_t)sel.end.x;
	size_t del_pool_bytes = 0;
	size_t after_del_len = line_rec_c(b, sy)->len;
	if (has_del)
	{
		if (sy == ey)
		{
			after_del_len -= ex - sx;
		}
		else
		{
			const size_t end_len = line_rec_c(b, ey)->len;
			if (!dd_add_size(sx, end_len - ex, &after_del_len) || after_del_len > (size_t)INT32_MAX)
			{
				return DD_LIMIT;
			}
			del_pool_bytes = after_del_len;
		}
	}

	size_t ins_feeds = 0;
	size_t ins_pool_bytes = 0;
	if (has_ins)
	{
		ins_feeds = count_line_feeds(text);
		if (ins_feeds == 0)
		{
			dd_string piece = text;
			if (piece.len != 0 && piece.p[piece.len - 1] == '\r')
			{
				piece.len--;
			}
			if (piece.len != 0)
			{
				if (!dd_add_size(after_del_len, piece.len, &ins_pool_bytes) || ins_pool_bytes > (size_t)INT32_MAX)
				{
					return DD_LIMIT;
				}
			}
		}
		else
		{
			split_state split = {text, 0, false, 0};
			dd_string first = {NULL, 0};
			dd_string last = {NULL, 0};
			size_t middle_bytes = 0;
			split_next(&split, &first);
			for (size_t k = 1; k <= ins_feeds; ++k)
			{
				dd_string piece = {NULL, 0};
				split_next(&split, &piece);
				if (k < ins_feeds)
				{
					if (!dd_add_size(middle_bytes, piece.len, &middle_bytes))
					{
						return DD_LIMIT;
					}
				}
				else
				{
					last = piece;
				}
			}
			const size_t tail = after_del_len - sx;
			if (!dd_add_size(sx, first.len, &ins_pool_bytes) ||
			    !dd_add_size(ins_pool_bytes, middle_bytes, &ins_pool_bytes) ||
			    !dd_add_size(ins_pool_bytes, last.len, &ins_pool_bytes) ||
			    !dd_add_size(ins_pool_bytes, tail, &ins_pool_bytes) || ins_pool_bytes > (size_t)INT32_MAX)
			{
				return DD_LIMIT;
			}
			size_t final_lines = 0;
			if (!dd_add_size(b->line_count - (ey - sy), ins_feeds, &final_lines) || final_lines > (size_t)INT32_MAX)
			{
				return DD_LIMIT;
			}
		}
	}

	size_t total_pool_bytes = 0;
	if (!dd_add_size(del_pool_bytes, ins_pool_bytes, &total_pool_bytes))
	{
		return DD_LIMIT;
	}

	const size_t steps_needed = (has_del ? 1u : 0u) + (has_ins ? 1u : 0u);
	dd_status status = undo_reserve_steps(b, steps_needed);
	if (status != DD_OK)
	{
		return status;
	}
	dd_string del_copy = {NULL, 0};
	if (has_del)
	{
		status = undo_range_text(b, sel, (dd_string){(const uint8_t*)"\n", 1}, &del_copy);
		if (status != DD_OK)
		{
			return status;
		}
	}
	dd_string ins_copy = {NULL, 0};
	if (has_ins)
	{
		status = undo_copy(b, text, &ins_copy);
		if (status != DD_OK)
		{
			return status;
		}
	}
	status = doc_reserve(b, ins_feeds, total_pool_bytes);
	if (status != DD_OK)
	{
		return status;
	}

	txt_location start = sel.start;
	if (has_del)
	{
		status = prim_delete_range(b, sel, &start);
		LD_CHECK(status == DD_OK);
		push_step(b, false, sel, del_copy);
		b->modified = true;
	}
	txt_location end = start;
	if (has_ins)
	{
		status = prim_insert_text(b, start, text, &end);
		LD_CHECK(status == DD_OK);
		push_step(b, true, sel_make(start, end), ins_copy);
		b->modified = true;
	}
	*result = sel_make(start, end);
	return DD_OK;
}

dd_status txt_buffer_replace_text(txt_group* g, txt_selection sel, const dd_string text, txt_selection* result)
{
	txt_buffer* b = group_buffer(g);
	LD_CHECK(result != NULL);
	if (!txt_buffer_query_editable(b))
	{
		*result = sel;
		return DD_OK;
	}
	return replace_range_atomic(g, sel, text, result);
}

static dd_status undo_range_text(txt_buffer* b, const txt_selection sel, const dd_string sep, dd_string* out)
{
	size_t total = 0;
	const size_t sy = (size_t)sel.start.y;
	const size_t ey = (size_t)sel.end.y;
	for (size_t y = sy; y <= ey; ++y)
	{
		const dd_string text = line_bytes(b, y);
		size_t from = 0;
		size_t to = text.len;
		if (y == sy)
		{
			from = (size_t)i32_clamp(sel.start.x, 0, (int32_t)text.len);
		}
		if (y == ey)
		{
			to = (size_t)i32_clamp(sel.end.x, 0, (int32_t)text.len);
		}
		if (y == sy && y == ey)
		{
			to = (size_t)i32_clamp(sel.end.x, (int32_t)from, (int32_t)text.len);
		}
		const size_t piece = to >= from ? to - from : 0;
		if (!dd_add_size(total, piece, &total))
		{
			return DD_LIMIT;
		}
		if (y != ey && !dd_add_size(total, sep.len, &total))
		{
			return DD_LIMIT;
		}
	}

	uint8_t* p = NULL;
	const dd_status status = undo_alloc_bytes(b, total, &p);
	if (status != DD_OK)
	{
		return status;
	}

	size_t at = 0;
	for (size_t y = sy; y <= ey; ++y)
	{
		const dd_string text = line_bytes(b, y);
		size_t from = 0;
		size_t to = text.len;
		if (y == sy)
		{
			from = (size_t)i32_clamp(sel.start.x, 0, (int32_t)text.len);
		}
		if (y == ey)
		{
			to = (size_t)i32_clamp(sel.end.x, 0, (int32_t)text.len);
		}
		if (y == sy && y == ey)
		{
			to = (size_t)i32_clamp(sel.end.x, (int32_t)from, (int32_t)text.len);
		}
		if (to > from)
		{
			memcpy(p + at, text.p + from, to - from);
			at += to - from;
		}
		if (y != ey)
		{
			copy_bytes(p + at, sep.p, sep.len);
			at += sep.len;
		}
	}
	*out = (dd_string){p, total};
	return DD_OK;
}

dd_status txt_buffer_text(const txt_buffer* b, const txt_selection sel_in, const dd_string separator,
                          const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(len != NULL);
	const txt_selection sel = sel_normalize(sel_make(clamp_to_doc(b, sel_in.start), clamp_to_doc(b, sel_in.end)));
	if (sel_empty(sel))
	{
		*len = 0;
		return DD_OK;
	}

	size_t total = 0;
	size_t pieces = 0;
	const size_t sy = (size_t)sel.start.y;
	const size_t ey = (size_t)sel.end.y;
	for (size_t y = sy; y <= ey; ++y)
	{
		const dd_string text = line_bytes(b, y);
		size_t from = 0;
		size_t to = text.len;
		if (y == sy)
		{
			from = (size_t)i32_clamp(sel.start.x, 0, (int32_t)text.len);
		}
		if (y == ey)
		{
			to = (size_t)i32_clamp(sel.end.x, 0, (int32_t)text.len);
		}
		if (sy == ey)
		{
			to = (size_t)i32_clamp(sel.end.x, (int32_t)from, (int32_t)text.len);
		}
		if (!dd_add_size(total, to - from, &total))
		{
			return DD_LIMIT;
		}
		++pieces;
	}
	if (pieces > 1)
	{
		size_t sep_bytes = 0;
		if (!dd_mul_size(pieces - 1, separator.len, &sep_bytes) || !dd_add_size(total, sep_bytes, &total))
		{
			return DD_LIMIT;
		}
	}

	*len = total;
	if (total > out.len)
	{
		return DD_TOO_SMALL;
	}
	LD_CHECK(!inside_block(b, dd_string_of_bytes(dd_slice_u8_view(out))));
	uint8_t* p = out.p;

	size_t at = 0;
	for (size_t y = sy; y <= ey; ++y)
	{
		const dd_string text = line_bytes(b, y);
		size_t from = 0;
		size_t to = text.len;
		if (y == sy)
		{
			from = (size_t)i32_clamp(sel.start.x, 0, (int32_t)text.len);
		}
		if (y == ey)
		{
			to = (size_t)i32_clamp(sel.end.x, 0, (int32_t)text.len);
		}
		if (sy == ey)
		{
			to = (size_t)i32_clamp(sel.end.x, (int32_t)from, (int32_t)text.len);
		}
		if (to > from)
		{
			memcpy(p + at, text.p + from, to - from);
			at += to - from;
		}
		if (y != ey)
		{
			copy_bytes(p + at, separator.p, separator.len);
			at += separator.len;
		}
	}
	LD_CHECK(at == total);
	return DD_OK;
}

// ---- Undo and redo --------------------------------------------------------------------------------------------------

static bool single_char(const txt_step* step)
{
	return step->text.len == 1;
}

static txt_location char_end(const txt_step* step)
{
	if (step->text.p[0] == '\n')
	{
		return loc_make(0, step->selection.start.y + 1);
	}
	return loc_make(step->selection.start.x + 1, step->selection.start.y);
}

static dd_status apply_undo_step(txt_buffer* b, const txt_step* step, txt_location* at)
{
	if (step->insert)
	{
		if (single_char(step))
		{
			return prim_delete_before(b, char_end(step), at);
		}
		return prim_delete_range(b, step->selection, at);
	}
	return prim_insert_text(b, step->selection.start, step->text, at);
}

static dd_status apply_redo_step(txt_buffer* b, const txt_step* step, txt_location* at)
{
	if (step->insert)
	{
		return prim_insert_text(b, step->selection.start, step->text, at);
	}
	if (single_char(step))
	{
		return prim_delete_before(b, char_end(step), at);
	}
	return prim_delete_range(b, step->selection, at);
}

// What an item's steps append to the pool when applied in the given direction with no relocation between them: an edit
// that lengthens the line last in the pool grows it where it is, and any other that lengthens a line, or joins lines,
// appends a copy of the result. A line's length is known while the steps have not touched it or moved the lines; after
// that it is bounded by the line last in the pool, by what the steps have inserted, or by the live bytes.
typedef struct reserve_model
{
	size_t live;     /* the live bytes, never lowered by a deletion */
	size_t inserted; /* the bytes the steps so far inserted */
	size_t lo;       /* the lines the steps so far lengthened, before any moved */
	size_t hi;
	bool shifted;   /* a step changed the line count */
	bool have_tail; /* tail is the line last in the pool, of tail_len bytes at most */
	size_t tail;
	size_t tail_len;
} reserve_model;

static size_t model_line_len(const txt_buffer* b, const reserve_model* m, const size_t y)
{
	if (m->have_tail && y == m->tail)
	{
		return m->tail_len;
	}
	if (m->shifted)
	{
		return m->live;
	}
	const size_t len = line_rec_c(b, y)->len;
	return y < m->lo || y > m->hi ? len : len + m->inserted;
}

static dd_status reserve_for_item(txt_buffer* b, const txt_item* item, const bool undo)
{
	if (item->count == 0 || b->line_count == 0)
	{
		return DD_OK;
	}

	const int32_t last_doc_line = (int32_t)b->line_count - 1;
	reserve_model m = {0, 0, SIZE_MAX, 0, false, false, 0, 0};
	for (size_t i = 0; i < b->line_count; ++i)
	{
		m.live += line_rec_c(b, i)->len;
	}

	size_t feeds_total = 0;
	size_t total = 0;
	for (size_t k = 0; k < item->count; ++k)
	{
		const size_t idx = undo ? item->first + item->count - 1 - k : item->first + k;
		const txt_step* step = &b->steps[idx];
		const bool is_insert = undo ? !step->insert : step->insert;
		const txt_selection norm = sel_normalize(step->selection);
		const size_t sy = (size_t)i32_clamp(norm.start.y, 0, last_doc_line);
		const size_t ey = (size_t)i32_clamp(norm.end.y, 0, last_doc_line);

		size_t appended = 0;
		if (is_insert && step->text.len == 1 && step->text.p[0] == '\r')
		{
			// A lone CR is dropped: the line does not change.
		}
		else if (is_insert)
		{
			const size_t feeds = count_line_feeds(step->text);
			const bool grows_in_place = feeds == 0 && m.have_tail && sy == m.tail;
			if (!grows_in_place && !dd_add_size(model_line_len(b, &m, sy), step->text.len, &appended))
			{
				return DD_LIMIT;
			}
			if (grows_in_place)
			{
				appended = step->text.len;
			}
			if (!dd_add_size(feeds_total, feeds, &feeds_total) || !dd_add_size(m.live, step->text.len, &m.live) ||
			    !dd_add_size(m.inserted, step->text.len, &m.inserted) ||
			    !dd_add_size(grows_in_place ? m.tail_len : 0, appended, &m.tail_len))
			{
				return DD_LIMIT;
			}
			if (feeds == 0)
			{
				m.have_tail = true;
				m.tail = sy;
				m.lo = sy < m.lo ? sy : m.lo;
				m.hi = sy > m.hi ? sy : m.hi;
			}
			else
			{
				m.shifted = true;
				m.have_tail = false;
			}
		}
		else if (norm.start.y != norm.end.y)
		{
			if (!dd_add_size(model_line_len(b, &m, sy), model_line_len(b, &m, ey), &appended))
			{
				return DD_LIMIT;
			}
			appended = appended < m.live ? appended : m.live;
			m.shifted = true;
			m.have_tail = true;
			m.tail = sy;
			m.tail_len = appended;
		}
		if (!dd_add_size(total, appended, &total))
		{
			return DD_LIMIT;
		}
	}

	return total == 0 && feeds_total == 0 ? DD_OK : doc_reserve(b, feeds_total, total);
}

static dd_status apply_item(txt_buffer* b, const txt_item* item, const bool undo, txt_location* at)
{
	dd_status status = DD_OK;
	if (undo)
	{
		for (size_t i = item->first + item->count; i-- > item->first;)
		{
			status = apply_undo_step(b, &b->steps[i], at);
			if (status != DD_OK)
			{
				return status;
			}
		}
		return DD_OK;
	}
	for (size_t i = item->first; i < item->first + item->count; ++i)
	{
		status = apply_redo_step(b, &b->steps[i], at);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return DD_OK;
}

bool txt_buffer_can_undo(const txt_buffer* b)
{
	return b->undo_pos > 0;
}

bool txt_buffer_can_redo(const txt_buffer* b)
{
	return b->undo_pos < b->item_count;
}

dd_status txt_buffer_undo(txt_buffer* b, txt_location* at)
{
	LD_CHECK(txt_buffer_can_undo(b) && at != NULL && !b->group_open);
	const txt_item item = b->items[b->undo_pos - 1];
	const dd_status reserved = reserve_for_item(b, &item, true);
	if (reserved != DD_OK)
	{
		return reserved;
	}

	b->undo_pos--;
	txt_location where = loc_make(0, 0);
	const dd_status status = apply_item(b, &item, true, &where);
	LD_CHECK(status == DD_OK);
	b->modified = b->undo_pos != b->saved_undo_pos;
	*at = where;
	return DD_OK;
}

dd_status txt_buffer_redo(txt_buffer* b, txt_location* at)
{
	LD_CHECK(txt_buffer_can_redo(b) && at != NULL && !b->group_open);
	const txt_item item = b->items[b->undo_pos];
	const dd_status reserved = reserve_for_item(b, &item, false);
	if (reserved != DD_OK)
	{
		return reserved;
	}

	b->modified = true;
	txt_location where = loc_make(0, 0);
	const dd_status status = apply_item(b, &item, false, &where);
	LD_CHECK(status == DD_OK);
	b->undo_pos++;
	b->modified = b->undo_pos != b->saved_undo_pos;
	*at = where;
	return DD_OK;
}

// ---- Edit commands --------------------------------------------------------------------------------------------------

bool txt_buffer_query_editable(const txt_buffer* b)
{
	return !b->read_only;
}

dd_status txt_buffer_edit_paste(txt_buffer* b, const dd_string text)
{
	if (!txt_buffer_query_editable(b) || text.len == 0)
	{
		return DD_OK;
	}
	LD_CHECK(!inside_block(b, text));

	txt_group g;
	dd_status status = txt_group_begin(b, &g);
	if (status != DD_OK)
	{
		return status;
	}

	txt_selection replaced = sel_normalize(b->selection);
	status = replace_range_atomic(&g, replaced, text, &replaced);
	if (status == DD_OK)
	{
		select_range(b, sel_make(replaced.end, replaced.end));
	}
	txt_group_end(&g);
	return status;
}

dd_status txt_buffer_edit_cut(txt_buffer* b, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(len != NULL);
	if (!txt_buffer_query_editable(b) || sel_empty(b->selection))
	{
		*len = 0;
		return DD_OK;
	}

	const txt_selection sel = sel_normalize(b->selection);
	const dd_status copied = txt_buffer_text(b, sel, (dd_string){(const uint8_t*)"\r\n", 2}, out, len);
	if (copied != DD_OK)
	{
		return copied;
	}

	txt_group g;
	dd_status status = txt_group_begin(b, &g);
	if (status != DD_OK)
	{
		return status;
	}
	txt_location start = sel.start;
	status = txt_buffer_delete_selection(&g, sel, &start);
	if (status == DD_OK)
	{
		select_range(b, sel_make(start, start));
	}
	txt_group_end(&g);
	return status;
}

dd_status txt_buffer_edit_delete(txt_buffer* b)
{
	if (!txt_buffer_query_editable(b))
	{
		return DD_OK;
	}

	txt_selection sel = sel_normalize(b->selection);
	if (sel_empty(sel))
	{
		if (sel.end.x == line_len(b, (size_t)sel.end.y))
		{
			if (sel.end.y == (int32_t)b->line_count - 1)
			{
				return DD_OK;
			}
			sel.end.y++;
			sel.end.x = 0;
		}
		else
		{
			// Advance past the whole code point.
			const dd_string text = line_bytes(b, (size_t)sel.end.y);
			sel.end.x = (int32_t)txt_utf8_next(text, (size_t)sel.end.x);
		}
	}

	txt_group g;
	dd_status status = txt_group_begin(b, &g);
	if (status != DD_OK)
	{
		return status;
	}
	txt_location start = sel.start;
	status = txt_buffer_delete_selection(&g, sel, &start);
	if (status == DD_OK)
	{
		select_range(b, sel_make(start, start));
	}
	txt_group_end(&g);
	return status;
}

dd_status txt_buffer_edit_delete_back(txt_buffer* b)
{
	if (!txt_buffer_query_editable(b))
	{
		return DD_OK;
	}
	if (txt_buffer_has_selection(b))
	{
		return txt_buffer_edit_delete(b);
	}

	txt_group g;
	dd_status status = txt_group_begin(b, &g);
	if (status != DD_OK)
	{
		return status;
	}
	txt_location where = b->cursor;
	status = txt_buffer_delete_before(&g, b->cursor, &where);
	if (status == DD_OK)
	{
		select_range(b, sel_make(where, where));
	}
	txt_group_end(&g);
	return status;
}

// Selects the lines a block edit covers and moves the caret to the end of the block, as prepare_block_selection did.
static void prepare_block(txt_buffer* b, txt_selection* sel, int32_t* first_line, int32_t* last_line)
{
	*first_line = sel->start.y;
	*last_line = sel->end.y;
	sel->start.x = 0;

	if (sel->end.x > 0)
	{
		if (sel->end.y == (int32_t)b->line_count - 1)
		{
			sel->end.x = line_len(b, (size_t)sel->end.y);
		}
		else
		{
			sel->end.x = 0;
			sel->end.y++;
		}
	}
	else
	{
		(*last_line)--;
	}

	select_range(b, *sel);
	set_cursor(b, sel->end);
	report_ensure_visible(b, sel->end);
}

dd_status txt_buffer_edit_tab(txt_buffer* b)
{
	if (!txt_buffer_query_editable(b))
	{
		return DD_OK;
	}

	static const uint8_t tab[] = {'\t'};
	const dd_string tab_str = {tab, 1};
	txt_selection sel = sel_normalize(b->selection);
	if (sel.end.y > sel.start.y)
	{
		const int32_t plan_first = sel.start.y;
		const int32_t plan_last = sel.end.x > 0 ? sel.end.y : sel.end.y - 1;
		const size_t line_n = plan_last >= plan_first ? (size_t)(plan_last - plan_first + 1) : 0;
		size_t pool_bytes = 0;
		for (int32_t i = plan_first; i <= plan_last; ++i)
		{
			size_t next_len = 0;
			if (!dd_add_size(line_rec_c(b, (size_t)i)->len, 1, &next_len) || next_len > (size_t)INT32_MAX ||
			    !dd_add_size(pool_bytes, next_len, &pool_bytes))
			{
				return DD_LIMIT;
			}
		}

		txt_group g;
		dd_status status = txt_group_begin(b, &g);
		if (status != DD_OK)
		{
			return status;
		}
		status = undo_reserve_steps(b, line_n);
		uint8_t* tab_buf = NULL;
		if (status == DD_OK)
		{
			status = undo_alloc_bytes(b, line_n, &tab_buf);
		}
		if (status == DD_OK)
		{
			status = doc_reserve(b, 0, pool_bytes);
		}
		if (status != DD_OK)
		{
			txt_group_end(&g);
			return status;
		}
		if (line_n != 0)
		{
			memset(tab_buf, '\t', line_n);
		}

		int32_t first = 0;
		int32_t last = 0;
		prepare_block(b, &sel, &first, &last);
		size_t step_idx = 0;
		for (int32_t i = first; i <= last; ++i)
		{
			const txt_location at = loc_make(0, i);
			txt_location end = at;
			status = prim_insert_text(b, at, tab_str, &end);
			LD_CHECK(status == DD_OK);
			push_step(b, true, sel_make(at, end), (dd_string){tab_buf + step_idx, 1});
			++step_idx;
			b->modified = true;
		}
		report_flag(b, TXT_EVENT_INVALIDATE_SCROLLBAR);
		txt_group_end(&g);
		return DD_OK;
	}

	txt_group g;
	dd_status status = txt_group_begin(b, &g);
	if (status != DD_OK)
	{
		return status;
	}
	txt_selection replaced = sel;
	status = replace_range_atomic(&g, sel, tab_str, &replaced);
	if (status == DD_OK)
	{
		select_range(b, sel_make(replaced.end, replaced.end));
	}
	txt_group_end(&g);
	return status;
}

static size_t untab_prefix_len(const dd_string text, const int32_t tab_size)
{
	size_t pos = 0;
	int32_t offset = 0;
	while (pos < text.len)
	{
		if (text.p[pos] == ' ')
		{
			pos++;
			if (++offset >= tab_size)
			{
				break;
			}
		}
		else
		{
			if (text.p[pos] == '\t')
			{
				pos++;
			}
			break;
		}
	}
	return pos;
}

dd_status txt_buffer_edit_untab(txt_buffer* b)
{
	if (!txt_buffer_query_editable(b))
	{
		return DD_OK;
	}

	txt_selection sel = sel_normalize(b->selection);
	if (sel.end.y > sel.start.y)
	{
		const int32_t plan_first = sel.start.y;
		const int32_t plan_last = sel.end.x > 0 ? sel.end.y : sel.end.y - 1;
		size_t del_steps = 0;
		size_t del_bytes = 0;
		for (int32_t i = plan_first; i <= plan_last; ++i)
		{
			const size_t pos = untab_prefix_len(line_bytes(b, (size_t)i), b->tab_size);
			if (pos > 0)
			{
				del_steps++;
				if (!dd_add_size(del_bytes, pos, &del_bytes))
				{
					return DD_LIMIT;
				}
			}
		}

		txt_group g;
		dd_status status = txt_group_begin(b, &g);
		if (status != DD_OK)
		{
			return status;
		}
		status = undo_reserve_steps(b, del_steps);
		uint8_t* del_buf = NULL;
		if (status == DD_OK)
		{
			status = undo_alloc_bytes(b, del_bytes, &del_buf);
		}
		if (status != DD_OK)
		{
			txt_group_end(&g);
			return status;
		}

		int32_t first = 0;
		int32_t last = 0;
		prepare_block(b, &sel, &first, &last);
		size_t copied = 0;
		for (int32_t i = first; i <= last; ++i)
		{
			const dd_string text = line_bytes(b, (size_t)i);
			const size_t pos = untab_prefix_len(text, b->tab_size);
			if (pos > 0)
			{
				memcpy(del_buf + copied, text.p, pos);
				const dd_string copy = {del_buf + copied, pos};
				copied += pos;
				const txt_selection cut = sel_make(loc_make(0, i), loc_make((int32_t)pos, i));
				txt_location where = cut.start;
				status = prim_delete_range(b, cut, &where);
				LD_CHECK(status == DD_OK);
				push_step(b, false, cut, copy);
				b->modified = true;
			}
		}
		report_flag(b, TXT_EVENT_INVALIDATE_SCROLLBAR);
		txt_group_end(&g);
		return DD_OK;
	}

	txt_location at = b->cursor;
	if (at.x > 0)
	{
		const int32_t tab_size = b->tab_size;
		if (tab_size == 0)
		{
			return DD_OK;
		}
		const int32_t offset = calc_offset(b, at.y, at.x);
		int32_t new_offset = offset / tab_size * tab_size;
		if (offset == new_offset && new_offset > 0)
		{
			new_offset -= tab_size;
		}

		const dd_string text = line_bytes(b, (size_t)at.y);
		int32_t current = 0;
		size_t i = 0;
		while (current < new_offset && i < text.len)
		{
			if (text.p[i] == '\t')
			{
				current = current / tab_size * tab_size + tab_size;
			}
			else
			{
				current++;
			}
			i++;
		}

		at.x = (int32_t)i;
		select_range(b, sel_make(at, at));
	}
	return DD_OK;
}

dd_status txt_buffer_edit_undo(txt_buffer* b)
{
	if (!txt_buffer_can_undo(b))
	{
		return DD_OK;
	}
	txt_location where = loc_make(0, 0);
	const dd_status status = txt_buffer_undo(b, &where);
	if (status == DD_OK)
	{
		select_range(b, sel_make(where, where));
	}
	return status;
}

dd_status txt_buffer_edit_redo(txt_buffer* b)
{
	if (!txt_buffer_can_redo(b))
	{
		return DD_OK;
	}
	txt_location where = loc_make(0, 0);
	const dd_status status = txt_buffer_redo(b, &where);
	if (status == DD_OK)
	{
		select_range(b, sel_make(where, where));
	}
	return status;
}

// ---- Queries --------------------------------------------------------------------------------------------------------

size_t txt_buffer_line_count(const txt_buffer* b)
{
	return b->line_count;
}

uint64_t txt_buffer_revision(const txt_buffer* b)
{
	return b->revision;
}

bool txt_buffer_is_empty(const txt_buffer* b)
{
	return b->line_count == 0 || (b->line_count == 1 && line_len(b, 0) == 0);
}

dd_string txt_buffer_line(const txt_buffer* b, const size_t index)
{
	return line_bytes(b, index);
}

txt_location txt_buffer_end(const txt_buffer* b)
{
	const size_t last = b->line_count - 1;
	return loc_make(line_len(b, last), (int32_t)last);
}

txt_selection txt_buffer_all(const txt_buffer* b)
{
	return sel_make(loc_make(0, 0), txt_buffer_end(b));
}

dd_status txt_buffer_copy(const txt_buffer* b, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(len != NULL);
	if (sel_empty(b->selection))
	{
		*len = 0;
		return DD_OK;
	}
	return txt_buffer_text(b, b->selection, (dd_string){(const uint8_t*)"\r\n", 2}, out, len);
}

dd_status txt_buffer_document(const txt_buffer* b, const dd_slice_u8 out, size_t* len)
{
	return txt_buffer_text(b, txt_buffer_all(b), (dd_string){(const uint8_t*)"\n", 1}, out, len);
}

dd_status txt_buffer_expand(const txt_buffer* b, const dd_string text, const size_t offset, const size_t count,
                            const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(len != NULL);
	if (count == 0 || offset > text.len || count > text.len - offset)
	{
		*len = 0;
		return DD_OK;
	}

	const uint8_t* chars = text.p + offset;
	if (memchr(chars, '\t', count) == NULL)
	{
		*len = count;
		if (count > out.len)
		{
			return DD_TOO_SMALL;
		}
		memcpy(out.p, chars, count);
		return DD_OK;
	}

	// The column the chars start at, counted from the start of the text, and the first character that starts among them:
	// the bytes before it end a character the column already counts.
	const size_t end = offset + count;
	int32_t start = 0;
	size_t first = 0;
	while (first < offset)
	{
		start = column_after(b, text, first, start);
		first = txt_utf8_step(text, first);
	}
	first = first < end ? first : end;

	size_t total = first - offset;
	int32_t column = start;
	for (size_t i = first; i < end;)
	{
		const size_t next = txt_utf8_step(text, i);
		const int32_t after = column_after(b, text, i, column);
		total += text.p[i] == '\t' ? (size_t)(after - column) : (next < end ? next : end) - i;
		column = after;
		i = next;
	}

	*len = total;
	if (total > out.len)
	{
		return DD_TOO_SMALL;
	}
	uint8_t* p = out.p;
	memcpy(p, chars, first - offset);
	size_t at = first - offset;
	column = start;
	for (size_t i = first; i < end;)
	{
		const size_t next = txt_utf8_step(text, i);
		const int32_t after = column_after(b, text, i, column);
		if (text.p[i] == '\t')
		{
			memset(p + at, ' ', (size_t)(after - column));
			at += (size_t)(after - column);
		}
		else
		{
			const size_t stop = next < end ? next : end;
			memcpy(p + at, text.p + i, stop - i);
			at += stop - i;
		}
		column = after;
		i = next;
	}
	LD_CHECK(at == total);
	return DD_OK;
}

txt_location txt_buffer_cursor(const txt_buffer* b)
{
	return b->cursor;
}

txt_location txt_buffer_anchor(const txt_buffer* b)
{
	return b->anchor;
}

txt_selection txt_buffer_selection(const txt_buffer* b)
{
	return sel_normalize(b->selection);
}

bool txt_buffer_has_selection(const txt_buffer* b)
{
	return !sel_empty(b->selection);
}

void txt_buffer_set_anchor(txt_buffer* b, const txt_location at)
{
	b->anchor = clamp_to_doc(b, at);
}

void txt_buffer_set_cursor(txt_buffer* b, const txt_location at)
{
	set_cursor(b, clamp_to_doc(b, at));
}

void txt_buffer_select(txt_buffer* b, const txt_selection sel)
{
	select_range(b, sel_make(clamp_to_doc(b, sel.start), clamp_to_doc(b, sel.end)));
}

// ---- Movement -------------------------------------------------------------------------------------------------------

void txt_buffer_move_to(txt_buffer* b, txt_location at, const bool selecting)
{
	at = clamp_to_doc(b, at);
	b->cursor = at;
	if (!selecting)
	{
		b->anchor = b->cursor;
	}
	select_range(b, sel_make(b->anchor, b->cursor));
}

void txt_buffer_move_char_left(txt_buffer* b, const bool selecting)
{
	const txt_selection sel = sel_normalize(b->selection);
	if (!sel_empty(sel) && !selecting)
	{
		b->cursor = sel.start;
	}
	else if (b->cursor.x == 0)
	{
		if (b->cursor.y > 0)
		{
			b->cursor.y--;
			b->cursor.x = line_len(b, (size_t)b->cursor.y);
		}
	}
	else
	{
		const dd_string text = line_bytes(b, (size_t)b->cursor.y);
		b->cursor.x = (int32_t)txt_utf8_prev(text, (size_t)b->cursor.x);
	}
	finalize_move(b, selecting);
}

void txt_buffer_move_char_right(txt_buffer* b, const bool selecting)
{
	const txt_selection sel = sel_normalize(b->selection);
	if (!sel_empty(sel) && !selecting)
	{
		b->cursor = sel.end;
	}
	else if (b->cursor.x == line_len(b, (size_t)b->cursor.y))
	{
		if ((size_t)b->cursor.y < b->line_count - 1)
		{
			b->cursor.y++;
			b->cursor.x = 0;
		}
	}
	else
	{
		const dd_string text = line_bytes(b, (size_t)b->cursor.y);
		b->cursor.x = (int32_t)txt_utf8_next(text, (size_t)b->cursor.x);
	}
	finalize_move(b, selecting);
}

void txt_buffer_move_word_left(txt_buffer* b, const bool selecting)
{
	const txt_selection sel = sel_normalize(b->selection);
	if (!sel_empty(sel) && !selecting)
	{
		txt_buffer_move_char_left(b, selecting);
		return;
	}

	if (b->cursor.x == 0)
	{
		if (b->cursor.y == 0)
		{
			return;
		}
		b->cursor.y--;
		b->cursor.x = line_len(b, (size_t)b->cursor.y);
	}

	const dd_string text = line_bytes(b, (size_t)b->cursor.y);
	size_t pos = (size_t)b->cursor.x;
	while (pos > 0 && is_space_byte(text.p[pos - 1]))
	{
		pos--;
	}

	if (pos > 0)
	{
		pos--;
		if (is_word_byte(text.p[pos]))
		{
			while (pos > 0 && is_word_byte(text.p[pos - 1]))
			{
				pos--;
			}
		}
		else
		{
			while (pos > 0 && !is_word_byte(text.p[pos - 1]) && !is_space_byte(text.p[pos - 1]))
			{
				pos--;
			}
		}
	}

	b->cursor.x = (int32_t)pos;
	finalize_move(b, selecting);
}

void txt_buffer_move_word_right(txt_buffer* b, const bool selecting)
{
	const txt_selection sel = sel_normalize(b->selection);
	if (!sel_empty(sel) && !selecting)
	{
		txt_buffer_move_char_right(b, selecting);
		return;
	}

	const int32_t line_length = line_len(b, (size_t)b->cursor.y);
	if (b->cursor.x == line_length)
	{
		if ((size_t)b->cursor.y == b->line_count - 1)
		{
			return;
		}
		b->cursor.y++;
		b->cursor.x = 0;
	}

	const int32_t length = line_len(b, (size_t)b->cursor.y);
	if (b->cursor.x == length)
	{
		txt_buffer_move_char_right(b, selecting);
		return;
	}

	const dd_string text = line_bytes(b, (size_t)b->cursor.y);
	size_t pos = (size_t)b->cursor.x;
	const size_t n = (size_t)length;
	if (is_word_byte(text.p[pos]))
	{
		while (pos < n && is_word_byte(text.p[pos]))
		{
			pos++;
		}
	}
	else
	{
		while (pos < n && !is_word_byte(text.p[pos]) && !is_space_byte(text.p[pos]))
		{
			pos++;
		}
	}
	while (pos < n && is_space_byte(text.p[pos]))
	{
		pos++;
	}

	b->cursor.x = (int32_t)pos;
	finalize_move(b, selecting);
}

void txt_buffer_move_line_home(txt_buffer* b, const bool selecting)
{
	const dd_string text = line_bytes(b, (size_t)b->cursor.y);
	size_t home = 0;
	while (home < text.len && is_space_byte(text.p[home]))
	{
		home++;
	}
	if (home == text.len || b->cursor.x == (int32_t)home)
	{
		b->cursor.x = 0;
	}
	else
	{
		b->cursor.x = (int32_t)home;
	}
	finalize_move(b, selecting);
}

void txt_buffer_move_line_end(txt_buffer* b, const bool selecting)
{
	b->cursor.x = line_len(b, (size_t)b->cursor.y);
	finalize_move(b, selecting);
}

void txt_buffer_move_doc_home(txt_buffer* b, const bool selecting)
{
	b->cursor.x = 0;
	b->cursor.y = 0;
	finalize_move(b, selecting);
}

void txt_buffer_move_doc_end(txt_buffer* b, const bool selecting)
{
	b->cursor.y = (int32_t)b->line_count - 1;
	b->cursor.x = line_len(b, (size_t)b->cursor.y);
	finalize_move(b, selecting);
}

void txt_buffer_move_lines(txt_buffer* b, const int32_t lines, const bool selecting)
{
	const txt_selection sel = sel_normalize(b->selection);
	const int32_t count = (int32_t)b->line_count;

	if (!sel_empty(sel) && !selecting)
	{
		b->cursor = lines > 0 ? sel.end : sel.start;
	}

	int32_t y = b->cursor.y + lines;
	if (y < 0)
	{
		y = 0;
	}
	if (y >= count)
	{
		y = count - 1;
	}

	if (y != b->cursor.y)
	{
		if (b->ideal_char_pos == -1)
		{
			b->ideal_char_pos = calc_offset(b, b->cursor.y, b->cursor.x);
		}

		b->cursor.y = y;
		b->cursor.x = calc_offset_approx(b, b->cursor.y, b->ideal_char_pos);

		const int32_t size = line_len(b, (size_t)b->cursor.y);
		if (b->cursor.x > size)
		{
			b->cursor.x = size;
		}
	}
	report_ensure_visible(b, b->cursor);
	if (!selecting)
	{
		b->anchor = b->cursor;
	}
	select_range(b, sel_make(b->anchor, b->cursor));
}

// ---- Words and ranges -----------------------------------------------------------------------------------------------

txt_location txt_buffer_word_to_right(const txt_buffer* b, txt_location at)
{
	const dd_string text = line_bytes(b, (size_t)at.y);
	size_t x = (size_t)i32_clamp(at.x, 0, (int32_t)text.len);
	while (x < text.len && is_word_byte(text.p[x]))
	{
		x++;
	}
	return loc_make((int32_t)x, at.y);
}

txt_location txt_buffer_word_to_left(const txt_buffer* b, txt_location at)
{
	const dd_string text = line_bytes(b, (size_t)at.y);
	size_t x = (size_t)i32_clamp(at.x, 0, (int32_t)text.len);
	while (x > 0 && is_word_byte(text.p[x - 1]))
	{
		x--;
	}
	return loc_make((int32_t)x, at.y);
}

txt_selection txt_buffer_word_selection(const txt_buffer* b, const txt_location pos, const bool from_anchor)
{
	const txt_location start = from_anchor ? b->anchor : pos;
	const txt_location end = pos;
	if (loc_less(start, end) || loc_eq(start, end))
	{
		return sel_make(txt_buffer_word_to_left(b, start), txt_buffer_word_to_right(b, end));
	}
	return sel_make(txt_buffer_word_to_right(b, start), txt_buffer_word_to_left(b, end));
}

txt_selection txt_buffer_word_selection_at_caret(const txt_buffer* b)
{
	if (loc_less(b->cursor, b->anchor))
	{
		return sel_make(txt_buffer_word_to_left(b, b->cursor), txt_buffer_word_to_right(b, b->anchor));
	}
	return sel_make(txt_buffer_word_to_left(b, b->anchor), txt_buffer_word_to_right(b, b->cursor));
}

txt_selection txt_buffer_line_selection(const txt_buffer* b, const txt_location pos, const bool from_anchor)
{
	txt_location start = from_anchor ? b->anchor : pos;
	txt_location end = pos;
	end.x = 0;

	const int32_t count = (int32_t)b->line_count;
	if (start.y < count)
	{
		start.x = line_len(b, (size_t)start.y);
	}
	else
	{
		start.y = count - 1;
		start.x = line_len(b, (size_t)start.y);
	}
	return sel_make(start, end);
}

txt_selection txt_buffer_pos_selection(const txt_buffer* b, const txt_location pos, const bool from_anchor)
{
	return sel_make(from_anchor ? b->anchor : pos, pos);
}

bool txt_buffer_is_inside_selection(const txt_buffer* b, const txt_location at)
{
	const txt_selection sel = sel_normalize(b->selection);
	if (at.y < sel.start.y)
	{
		return false;
	}
	if (at.y > sel.end.y)
	{
		return false;
	}
	if (at.y < sel.end.y && at.y > sel.start.y)
	{
		return true;
	}
	if (sel.start.y < sel.end.y)
	{
		if (at.y == sel.end.y)
		{
			return at.x < sel.end.x;
		}
		return at.x >= sel.start.x;
	}
	return at.x >= sel.start.x && at.x < sel.end.x;
}

int32_t txt_buffer_calc_offset(const txt_buffer* b, const int32_t line, const int32_t x)
{
	return calc_offset(b, line, x);
}

int32_t txt_buffer_calc_offset_approx(const txt_buffer* b, const int32_t line, const int32_t offset)
{
	return calc_offset_approx(b, line, offset);
}

int32_t txt_buffer_expanded_line_length(txt_buffer* b, const size_t index)
{
	return expanded_line_length(b, index);
}

int32_t txt_buffer_max_line_length(txt_buffer* b)
{
	if (b->max_line_len == -1)
	{
		b->max_line_len = 0;
		for (size_t i = 0; i < b->line_count; ++i)
		{
			const int32_t len = expanded_line_length(b, i);
			if (b->max_line_len < len)
			{
				b->max_line_len = len;
			}
		}
	}
	return b->max_line_len;
}

int32_t txt_buffer_tab_size(const txt_buffer* b)
{
	return b->tab_size;
}

void txt_buffer_invalidate_line(txt_buffer* b, const size_t index)
{
	(void)line_rec(b, index);
	invalidate_line(b, index);
}

// ---- Flags ----------------------------------------------------------------------------------------------------------

bool txt_buffer_is_modified(const txt_buffer* b)
{
	return b->modified;
}

void txt_buffer_set_modified(txt_buffer* b, const bool modified)
{
	b->modified = modified;
}

void txt_buffer_mark_saved(txt_buffer* b)
{
	LD_CHECK(!b->group_open);
	b->saved_undo_pos = b->undo_pos;
	b->modified = false;
}

bool txt_buffer_is_read_only(const txt_buffer* b)
{
	return b->read_only;
}

void txt_buffer_set_read_only(txt_buffer* b, const bool read_only)
{
	b->read_only = read_only;
}

bool txt_buffer_spell_check(const txt_buffer* b)
{
	return b->spell_check;
}

void txt_buffer_set_spell_check(txt_buffer* b, const bool enabled)
{
	if (b->spell_check == enabled)
	{
		return;
	}
	b->spell_check = enabled;
	report_flag(b, TXT_EVENT_INVALIDATE_VIEW);
}

void txt_buffer_toggle_spell_check(txt_buffer* b)
{
	txt_buffer_set_spell_check(b, !b->spell_check);
}

txt_event_list txt_buffer_events(const txt_buffer* b)
{
	txt_event_list list;
	list.p = b->event_count != 0 ? b->events : NULL;
	list.len = b->event_count;
	list.overflow = b->event_overflow;
	return list;
}

void txt_buffer_clear_events(txt_buffer* b)
{
	b->event_count = 0;
	b->event_overflow = false;
}
