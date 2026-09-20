// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the text buffer - a document of UTF-8 lines with its caret and selection, movement, grouped undo and redo,
// and a log of what its edits changed, for a view to repaint by. A buffer is an instance (dd's docs/memory.md): one
// block of txt_buffer_size bytes, the caller's or from create. What it grows - the document's text, one block holding
// its line index and its bytes, and its undo history, an arena compacted by copying its live entries to a fresh one -
// grows through the allocator its config names, in a few large pieces and never one per line or per edit. Text taken
// out of it goes into the caller's slice, measured first: a slice too short is DD_TOO_SMALL with nothing written and
// the length needed in *len. Nothing here draws, reads a file or makes a system call.

#ifndef LIBDESKTOP_TEXT_BUFFER_H
#define LIBDESKTOP_TEXT_BUFFER_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A position. x is a byte offset into line y, so it moves by whole UTF-8 sequences; y is the line's index. */
typedef struct txt_location
{
	int32_t x;
	int32_t y;
} txt_location;

/* A range between two positions. end may precede start while a drag runs backwards: txt_buffer_selection orders it. */
typedef struct txt_selection
{
	txt_location start;
	txt_location end;
} txt_selection;

/* What a view must do about a change, in the order the buffer makes the requests. */
typedef enum txt_event_kind
{
	/* first to last must be repainted; their text is unchanged. */
	TXT_EVENT_INVALIDATE_LINES,
	/* first to last changed: their layout and highlighting must be redone. */
	TXT_EVENT_LINES_CHANGED,
	/* Lines were inserted after first (last is the count, above 0) or erased from first + 1 (last is below 0), and
	   first changed as well. line_count is the number of lines the buffer has once the change is made. */
	TXT_EVENT_LINE_COUNT_CHANGED,
	/* at must be on screen. */
	TXT_EVENT_ENSURE_VISIBLE,
	TXT_EVENT_INVALIDATE_VIEW,
	TXT_EVENT_INVALIDATE_LAYOUT,
	TXT_EVENT_INVALIDATE_CARET,
	TXT_EVENT_INVALIDATE_SCROLLBAR,
	TXT_EVENT_INVALIDATE_STATUS,
} txt_event_kind;

/* One request. Only the fields named for its kind are meaningful. */
typedef struct txt_event
{
	txt_event_kind kind;
	txt_location at; /* ENSURE_VISIBLE: the position to show */
	int32_t first;   /* INVALIDATE_LINES, LINES_CHANGED: the first line; LINE_COUNT_CHANGED: the line it happened at */
	int32_t last;    /* INVALIDATE_LINES, LINES_CHANGED: the last line; LINE_COUNT_CHANGED: the change in lines */
	size_t line_count; /* LINE_COUNT_CHANGED: the number of lines once the change is made */
} txt_event;

/* A document. Opaque: made by txt_buffer_init in a block of the caller's or by txt_buffer_create. Used by one thread at
   a time. */
typedef struct txt_buffer txt_buffer;

/* What a buffer is made with. */
typedef struct txt_buffer_config
{
	/* What the document's text and its undo history grow through; it must outlive the buffer. */
	const dd_allocator* alloc;
	/* Bytes of undo history to keep: when a group ends past it, the oldest groups are dropped, but never the newest.
	   0: no limit. */
	size_t undo_limit;
} txt_buffer_config;

/* An undo group: the edits made between txt_group_begin and txt_group_end form one step of the history. The caller
   holds it, usually on the stack, and must end every group it begins. The fields belong to the buffer. */
typedef struct txt_group
{
	txt_buffer* buffer;
	size_t first_step;
	bool open;
} txt_group;

/* ---- Making and freeing ---------------------------------------------------------------------------------------- */

/* The bytes of a buffer's block. Reads config. */
size_t txt_buffer_size(const txt_buffer_config* config);
/* A new document of one empty line, with no undo history, in block, which must be aligned to 8, hold txt_buffer_size
   bytes and outlive the buffer: DD_TOO_SMALL when it is shorter, DD_INVALID_ARGUMENT when it is not aligned or config
   names no allocator. The empty document's text is the first growth: DD_NO_MEMORY when the allocator refuses it. On
   failure nothing is held and *out is untouched. */
dd_status txt_buffer_init(dd_slice_u8 block, const txt_buffer_config* config, txt_buffer** out);
/* The same in a block from alloc, which goes back with txt_buffer_destroy. */
dd_status txt_buffer_create(const txt_buffer_config* config, const dd_allocator* alloc, txt_buffer** out);
/* Gives back what the document grew - its text and its history - to its config's allocator; the block stays the
   caller's. The buffer may not be used after. Null is ignored. */
void txt_buffer_fini(txt_buffer* buffer);
/* txt_buffer_fini, then gives the block back to alloc, the allocator create took it from. Null is ignored. */
void txt_buffer_destroy(txt_buffer* buffer, const dd_allocator* alloc);

/* Replaces the whole document with text, split into lines at each LF, with a CR before an LF dropped. Clears the undo
   history and the modified state is left as it was. Positions are clamped into the new text. No change is reported.
   text is read, not kept, and must not lie in the buffer's own text. */
dd_status txt_buffer_set_text(txt_buffer* buffer, dd_string text);
/* Replaces the whole document with bytes cut into lines of up to per_line bytes, the last one shorter. No byte ends a
   line, so an LF or CR in bytes is content; empty bytes give one empty line, as an empty document has. Clears the undo
   history; the modified and read-only states are left as they were; positions are clamped into the new text; no change
   is reported. per_line of 0 is DD_INVALID_ARGUMENT, and one above INT32_MAX is taken as INT32_MAX. The text forms
   (txt_buffer_text, txt_buffer_document and txt_buffer_copy) join lines with a separator, so an LF or CR in a line
   shows as a break in their output. DD_LIMIT when the block the lines and their bytes need would exceed 4 GB. No undo
   group may be open. bytes is read, not kept, and must not lie in the buffer's own text. */
dd_status txt_buffer_set_byte_lines(txt_buffer* buffer, dd_string bytes, size_t per_line);
/* Appends one line with no line break in it; the text is read, not kept, and must not lie in the buffer's own text. It
   drops the undone steps, since a redo would replay recorded edits over text that has changed since they were made. */
dd_status txt_buffer_append_line(txt_buffer* buffer, dd_string text);
/* Empties the document to one empty line, clears the history, makes it editable, and resets the caret and selection. */
dd_status txt_buffer_clear(txt_buffer* buffer);
/* Resets the caret, anchor, selection, tab size and line-length range, as a new document has them. No change is
   reported. */
void txt_buffer_reset(txt_buffer* buffer);

/* ---- The document --------------------------------------------------------------------------------------------- */

size_t txt_buffer_line_count(const txt_buffer* buffer);
/* Changes when document text is replaced or edited, not when the caret, flags or change log change. */
uint64_t txt_buffer_revision(const txt_buffer* buffer);
bool txt_buffer_is_empty(const txt_buffer* buffer);
/* The bytes of line index, without its line break. The view is valid until the next change to the buffer. index must be
   below txt_buffer_line_count. */
dd_string txt_buffer_line(const txt_buffer* buffer, size_t index);
/* The position after the last byte of the last line. */
txt_location txt_buffer_end(const txt_buffer* buffer);
/* The whole document, from its start to its end. */
txt_selection txt_buffer_all(const txt_buffer* buffer);
/* The text sel covers, with its lines joined by separator, written to the start of out with its length in *len. An
   empty selection gives empty text. DD_TOO_SMALL, writing nothing to out, when out is shorter: *len is then the length
   needed, so an empty out measures. out must not lie in the buffer's own text. */
dd_status txt_buffer_text(const txt_buffer* buffer, txt_selection sel, dd_string separator, dd_slice_u8 out,
                          size_t* len);
/* The selection's text joined with CR LF, as a clipboard takes it: empty when there is no selection. Into out as for
   txt_buffer_text. */
dd_status txt_buffer_copy(const txt_buffer* buffer, dd_slice_u8 out, size_t* len);
/* The whole document joined with LF, into out as for txt_buffer_text. */
dd_status txt_buffer_document(const txt_buffer* buffer, dd_slice_u8 out, size_t* len);
/* The bytes of text from offset, count bytes long, with each tab written as the spaces it stands for at the buffer's
   tab stops, into out as for txt_buffer_text. Empty when the range is outside text. text is read, not kept. */
dd_status txt_buffer_expand(const txt_buffer* buffer, dd_string text, size_t offset, size_t count, dd_slice_u8 out,
                            size_t* len);

/* ---- Caret and selection
   ------------------------------------------------------------------------------------------ */

txt_location txt_buffer_cursor(const txt_buffer* buffer);
txt_location txt_buffer_anchor(const txt_buffer* buffer);
/* The selection, ordered so that start is not after end. */
txt_selection txt_buffer_selection(const txt_buffer* buffer);
bool txt_buffer_has_selection(const txt_buffer* buffer);
/* Sets the anchor, or the caret, without moving the selection. Reports a caret change when the caret moves. Like every
   position the buffer is given, at is clamped to the document and moved back to the start of the character it is
   inside. */
void txt_buffer_set_anchor(txt_buffer* buffer, txt_location at);
void txt_buffer_set_cursor(txt_buffer* buffer, txt_location at);
/* Makes sel, clamped as above, the selection, with its end as the caret. Reports what changed. */
void txt_buffer_select(txt_buffer* buffer, txt_selection sel);
/* Moves the caret to at, clamped as above, and selects from the anchor to it unless selecting is false. */
void txt_buffer_move_to(txt_buffer* buffer, txt_location at, bool selecting);
void txt_buffer_move_char_left(txt_buffer* buffer, bool selecting);
void txt_buffer_move_char_right(txt_buffer* buffer, bool selecting);
void txt_buffer_move_word_left(txt_buffer* buffer, bool selecting);
void txt_buffer_move_word_right(txt_buffer* buffer, bool selecting);
void txt_buffer_move_line_home(txt_buffer* buffer, bool selecting);
void txt_buffer_move_line_end(txt_buffer* buffer, bool selecting);
void txt_buffer_move_doc_home(txt_buffer* buffer, bool selecting);
void txt_buffer_move_doc_end(txt_buffer* buffer, bool selecting);
/* Moves the caret lines lines up or down, keeping its column in display cells where the line has them. */
void txt_buffer_move_lines(txt_buffer* buffer, int32_t lines, bool selecting);
/* The word or run of spaces or punctuation at pos, or from the anchor to pos. */
txt_selection txt_buffer_word_selection(const txt_buffer* buffer, txt_location pos, bool from_anchor);
/* The words between the anchor and the caret, widened to whole words. */
txt_selection txt_buffer_word_selection_at_caret(const txt_buffer* buffer);
/* The line of pos, or the lines from the anchor to it. */
txt_selection txt_buffer_line_selection(const txt_buffer* buffer, txt_location pos, bool from_anchor);
/* From pos, or from the anchor to pos. */
txt_selection txt_buffer_pos_selection(const txt_buffer* buffer, txt_location pos, bool from_anchor);
txt_location txt_buffer_word_to_left(const txt_buffer* buffer, txt_location at);
txt_location txt_buffer_word_to_right(const txt_buffer* buffer, txt_location at);
bool txt_buffer_is_inside_selection(const txt_buffer* buffer, txt_location at);

/* ---- Display columns
   ---------------------------------------------------------------------------------------------- */

/* The display column of byte offset x on line y, with tabs at the buffer's tab stops; 0 for a line outside the
   buffer. */
int32_t txt_buffer_calc_offset(const txt_buffer* buffer, int32_t line, int32_t x);
/* The byte offset on line y nearest display column offset. */
int32_t txt_buffer_calc_offset_approx(const txt_buffer* buffer, int32_t line, int32_t offset);
/* The display width of line index, computed once and kept until the line changes. */
int32_t txt_buffer_expanded_line_length(txt_buffer* buffer, size_t index);
/* The widest line in display columns. Recomputed when a change may have shortened the widest line. */
int32_t txt_buffer_max_line_length(txt_buffer* buffer);
int32_t txt_buffer_tab_size(const txt_buffer* buffer);

/* ---- Editing with undo ----------------------------------------------------------------------------------------- */

/* Begins an undo group on buffer. A group may not be begun while another is open. Fails only when the history cannot
   grow, and then the group is not open. */
dd_status txt_group_begin(txt_buffer* buffer, txt_group* group);
/* Ends a group: the edits it made become one undo step, unless it made none. Edits after an undo drop what was
   undone. */
void txt_group_end(txt_group* group);

/* Inserts text at at inside group. end is where the inserted text ends. Empty text changes nothing. text is read, not
   kept, and must not lie in the buffer's own text. */
dd_status txt_buffer_insert_text(txt_group* group, txt_location at, dd_string text, txt_location* end);
/* Inserts one byte at at inside group. A CR is ignored; an LF splits the line. */
dd_status txt_buffer_insert_char(txt_group* group, txt_location at, uint8_t c, txt_location* end);
/* Deletes sel inside group and gives the position it leaves the caret at. An empty selection deletes nothing. */
dd_status txt_buffer_delete_selection(txt_group* group, txt_selection sel, txt_location* start);
/* Deletes the code point before at, or the line break before it when at is at the start of a line. */
dd_status txt_buffer_delete_before(txt_group* group, txt_location at, txt_location* result);
/* Replaces sel with text inside group. Nothing changes in a read-only document. */
dd_status txt_buffer_replace_text(txt_group* group, txt_selection sel, dd_string text, txt_selection* result);

/* Whether the history has an edit to undo or redo. */
bool txt_buffer_can_undo(const txt_buffer* buffer);
bool txt_buffer_can_redo(const txt_buffer* buffer);
/* Undoes or redoes the last step, and gives where the change left the caret. Requires can_undo or can_redo. Fails with
   DD_NO_MEMORY, or DD_LIMIT when the grown size would overflow, with nothing changed, when the document cannot grow to
   hold the step. */
dd_status txt_buffer_undo(txt_buffer* buffer, txt_location* at);
dd_status txt_buffer_redo(txt_buffer* buffer, txt_location* at);

/* The editing commands a user runs. Each is one undo step, and reports what it changed as the other calls do. A cut
   writes the text it removes into out as txt_buffer_copy does, and removes nothing when out is too short for it:
   DD_TOO_SMALL, with *len the length needed. */
dd_status txt_buffer_edit_cut(txt_buffer* buffer, dd_slice_u8 out, size_t* len);
dd_status txt_buffer_edit_paste(txt_buffer* buffer, dd_string text);
dd_status txt_buffer_edit_delete(txt_buffer* buffer);
dd_status txt_buffer_edit_delete_back(txt_buffer* buffer);
dd_status txt_buffer_edit_tab(txt_buffer* buffer);
dd_status txt_buffer_edit_untab(txt_buffer* buffer);
dd_status txt_buffer_edit_undo(txt_buffer* buffer);
dd_status txt_buffer_edit_redo(txt_buffer* buffer);

/* ---- Flags ----------------------------------------------------------------------------------------------------- */

bool txt_buffer_is_modified(const txt_buffer* buffer);
void txt_buffer_set_modified(txt_buffer* buffer, bool modified);
/* After a successful save, outside an edit group, clear modified and remember this position for undo and redo. */
void txt_buffer_mark_saved(txt_buffer* buffer);
bool txt_buffer_is_read_only(const txt_buffer* buffer);
void txt_buffer_set_read_only(txt_buffer* buffer, bool read_only);
bool txt_buffer_query_editable(const txt_buffer* buffer);
bool txt_buffer_spell_check(const txt_buffer* buffer);
void txt_buffer_set_spell_check(txt_buffer* buffer, bool enabled);
void txt_buffer_toggle_spell_check(txt_buffer* buffer);

/* ---- The change log -------------------------------------------------------------------------------------------- */

/* The requests made since the log was last cleared, in order: a view of the buffer's log, valid until the next call
   that changes the buffer or clears the log. */
typedef struct txt_event_list
{
	const txt_event* p;
	size_t len;
	bool overflow; /* more requests were made than the log holds: the view must assume everything changed */
} txt_event_list;

txt_event_list txt_buffer_events(const txt_buffer* buffer);
void txt_buffer_clear_events(txt_buffer* buffer);
/* Reports that line index changed without a text edit: its layout must be redone. Index must be below the line
   count. */
void txt_buffer_invalidate_line(txt_buffer* buffer, size_t index);

#ifdef __cplusplus
}
#endif

#endif
