// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_TEXT_AREA - lines of text the user types, a message or a note. The text is the definition's buffer, its
// undo the extra buffer, and the core's line editor (ui_line_*) does the editing with Enter a new line: the pointer,
// the keys, the IME, the clipboard and undo. The text wraps at the area's width and scrolls down its viewport, the
// caret kept in view. The view hears UI_EV_CHANGE with the text as it is typed, UI_EV_COMMIT with it on Ctrl+Enter and
// as the keyboard leaves it changed, and UI_EV_CANCEL on Escape.

#include "ui_internal.h"

#include <math.h>
#include <string.h>

/* Where an area's parts lie. */
typedef struct ta_geo
{
	ld_rectf viewport; /* where the text shows */
	ld_rectf box;      /* where the text lies, scrolled: as wide as the viewport, as tall as the text */
	float content;     /* the text's height, in dips */
} ta_geo;

static uint32_t ta_flags(const ui_ctx* c)
{
	const ui_control* control = ui_ctx_control(c);
	uint32_t flags = (uint32_t)UI_LINE_MULTILINE;
	if ((control->flags & UI_READ_ONLY) != 0)
	{
		flags |= (uint32_t)UI_LINE_READ_ONLY;
	}
	return flags;
}

static float ta_pad_x(const ui_ctx* c, const ui_def* d)
{
	return (float)c->theme->metrics.pad_x + (float)d->pad + (float)d->pad_x;
}

static float ta_pad_y(const ui_ctx* c, const ui_def* d)
{
	return (float)c->theme->metrics.pad_y + (float)d->pad + (float)d->pad_y;
}

static uint64_t ta_hash(dd_string text)
{
	return ui_hash_bytes(0, dd_string_bytes(text));
}

/* The area's parts within bounds; with set, its scroller is given the text's height, its offset held to it. */
static ta_geo ta_geometry(ui_ctx* c, const ui_def* d, ui_text_area_state* st, ld_rectf bounds, bool set)
{
	const dd_slice_u8 buffer = ui_def_buffer(c, d);
	const uint32_t flags = ta_flags(c);
	const float px = ta_pad_x(c, d);
	const float py = ta_pad_y(c, d);
	const float line = ui_text_line_height(c, UI_FACE_BODY);
	float width = ui_maxf(1.0f, bounds.width - 2.0f * px);
	const float height = ui_maxf(0.0f, bounds.height - 2.0f * py);
	const float bar = (float)c->theme->metrics.scroll_bar;
	ld_sizef content;
	ta_geo g;
	/* Measured again only where the text, its revision, the room or the face changed: not for a pointer's move. */
	uint64_t key = ui_hash_bytes(st->text_hash, dd_view_of(&width, sizeof width));
	key = ui_hash_bytes(key, dd_view_of(&height, sizeof height));
	key = ui_hash_bytes(key, dd_view_of(&bar, sizeof bar));
	{
		const uint64_t more[4] = {st->line.revision, st->line.len, ui_font(c, UI_FACE_BODY), flags};
		key = ui_hash_bytes(key, dd_view_of(more, sizeof more)) | 1u;
	}
	if (st->laid_key == key)
	{
		width = st->laid_width;
		content = ui_sizef(width, st->laid_content);
	}
	else
	{
		content = ui_line_measure(c, &st->line, buffer, UI_FACE_BODY, flags, width);
		if (content.height > height)
		{
			width = ui_maxf(1.0f, width - bar);
			content = ui_line_measure(c, &st->line, buffer, UI_FACE_BODY, flags, width);
		}
		st->laid_key = key;
		st->laid_width = width;
		st->laid_content = content.height;
	}
	g.viewport = ui_rectf(bounds.x + px, bounds.y + py, width, height);
	g.content = content.height;
	if (set)
	{
		ui_scroller_set(&st->scroll, ui_sizef(width, content.height), ui_sizef(width, height), (uint8_t)UI_AXIS_Y);
		st->lines = line > 0.0f ? (uint32_t)(content.height / line + 0.5f) : 0;
	}
	g.box = ui_rectf(g.viewport.x, g.viewport.y - (float)st->scroll.offset.y, width, ui_maxf(content.height, height));
	return g;
}

/* Where the caret is in the text as laid out at width, in dips from the text's top-left corner. */
static ld_rectf ta_caret(ui_ctx* c, const ui_text_area_state* st, dd_slice_u8 buffer, float width, float content)
{
	const dd_string text = ui_line_text(&st->line, buffer);
	const float line = ui_text_line_height(c, UI_FACE_BODY);
	const float scale = c->scale > 0.0f ? c->scale : 1.0f;
	const bool after_break = st->line.caret == text.len && text.len != 0 && text.p[text.len - 1] == '\n';
	if (text.len != 0 && !after_break)
	{
		const draw_text_layout* layout = ui_text_layout(c, UI_FACE_BODY, text, width, 0.0f, (uint32_t)UI_JUSTIFY_START,
		                                                true);
		float x = 0.0f;
		float top = 0.0f;
		float height = 0.0f;
		if (layout != NULL && ui_text_caret(layout, st->line.caret, &x, &top, &height))
		{
			return ui_rectf(x / scale, top / scale, 1.0f, height / scale);
		}
	}
	return ui_rectf(0.0f, ui_maxf(0.0f, (text.len != 0 ? content : line) - line), 1.0f, line);
}

static bool ta_reveal_caret(ui_ctx* c, const ui_def* d, ui_text_area_state* st)
{
	const ta_geo g = ta_geometry(c, d, st, st->control.bounds, true);
	const ld_rectf caret = ta_caret(c, st, ui_def_buffer(c, d), g.viewport.width, g.content);
	if (ui_scroller_reveal(&st->scroll, caret))
	{
		ui_ctx_dirty(c);
		return true;
	}
	return false;
}

static void ta_commit(ui_input_ctx* ic, const ui_def* d, ui_text_area_state* st)
{
	const dd_string text = ui_line_text(&st->line, ui_def_buffer(ui_input_base(ic), d));
	st->line.modified = 0;
	(void)ui_emit_text(ic, (uint16_t)UI_EV_COMMIT, 0, text);
}

/* What the line editor did: told to the view, and the caret kept in view. Whether it took the input. */
static bool ta_after(ui_input_ctx* ic, const ui_def* d, ui_text_area_state* st, uint32_t did)
{
	ui_ctx* c = ui_input_base(ic);
	if ((did & (uint32_t)UI_LINE_CHANGED) != 0)
	{
		const dd_string text = ui_line_text(&st->line, ui_def_buffer(c, d));
		st->text_hash = ta_hash(text);
		st->line.modified = 1;
		ui_ctx_relayout(c);
		(void)ui_emit_text(ic, (uint16_t)UI_EV_CHANGE, 0, text);
	}
	if ((did & ((uint32_t)UI_LINE_CHANGED | (uint32_t)UI_LINE_MOVED)) != 0)
	{
		st->line.blink = c->now;
		if (ta_reveal_caret(c, d, st) && (ta_flags(c) & (uint32_t)UI_LINE_READ_ONLY) == 0)
		{
			const ta_geo g = ta_geometry(c, d, st, st->control.bounds, false);
			ui_line_ime(ic, &st->line, ui_def_buffer(c, d), g.box, UI_FACE_BODY, ta_flags(c));
		}
		ui_ctx_dirty(c);
	}
	if ((did & (uint32_t)UI_LINE_COMMIT) != 0)
	{
		ta_commit(ic, d, st);
	}
	if ((did & (uint32_t)UI_LINE_CANCEL) != 0)
	{
		(void)ui_emit(ic, (uint16_t)UI_EV_CANCEL, 0);
	}
	return (did & (uint32_t)UI_LINE_TAKEN) != 0;
}

/* ---- The kind ------------------------------------------------------------------------------------------------- */

static const char* ta_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->capacity < 2)
	{
		return "a text area's buffer holds its text and a zero after it: two bytes at least";
	}
	return NULL;
}

static void ta_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_text_area_state* st = (ui_text_area_state*)state;
	const dd_slice_u8 buffer = ui_def_buffer(c, d);
	ui_line_reset(&st->line, buffer);
	st->text_hash = ta_hash(ui_line_text(&st->line, buffer));
}

static void ta_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_text_area_state* st = (ui_text_area_state*)state;
	const dd_string written = ui_def_text(c, d);
	if (written.len != st->line.len || ta_hash(written) != st->text_hash)
	{
		ta_init(c, d, state);
		ui_ctx_relayout(c);
	}
}

static void ta_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_text_area_state* st = (const ui_text_area_state*)state;
	const float px = ta_pad_x(c, d);
	const float py = ta_pad_y(c, d);
	const float line = ui_text_line_height(c, UI_FACE_BODY);
	const float width = isfinite(avail.width) ? ui_maxf(1.0f, avail.width - 2.0f * px) : 20.0f * line;
	const ld_sizef content = ui_line_measure(c, &st->line, ui_def_buffer(c, d), UI_FACE_BODY, ta_flags(c), width);
	*out = ui_sizef(width + 2.0f * px, ui_maxf(content.height, 3.0f * line) + 2.0f * py);
}

static void ta_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	(void)ta_geometry(ui_layout_base(l), d, (ui_text_area_state*)state, bounds, true);
}

static void ta_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_text_area_state* st = (ui_text_area_state*)state;
	const ui_theme* th = c->theme;
	const ld_rectf bounds = st->control.bounds;
	const ta_geo g = ta_geometry(c, d, st, bounds, false);
	const bool disabled = ui_ctx_disabled(c);
	const ui_color border = ui_ctx_focused(c) ? th->accent : (ui_ctx_hot(c) ? th->border_hover : th->border);
	ui_paint_round(p, bounds, 0.0f, th->edit);
	ui_paint_border(p, bounds, (float)th->metrics.border, 0.0f, border);
	if (ui_paint_clip_push(p, g.viewport))
	{
		/* The area scrolls by its scroller; the line editor's own scroll is for one line. */
		st->line.scroll = 0.0f;
		ui_line_paint(p, &st->line, ui_def_buffer(c, d), g.box, UI_FACE_BODY, ta_flags(c),
		              disabled ? th->text_disabled : th->edit_text, ui_def_label(c, d));
		ui_paint_clip_pop(p);
	}
	ui_scroller_paint(p, &st->scroll, ui_rectf_inset(bounds, (float)th->metrics.border));
	ui_paint_focus_ring(p, bounds, 0.0f);
}

static bool ta_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_text_area_state* st = (ui_text_area_state*)state;
	const ld_rectf bars = ui_rectf_inset(st->control.bounds, (float)c->theme->metrics.border);
	const ta_geo g = ta_geometry(c, d, st, st->control.bounds, true);
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	uint32_t did;
	switch (in->kind)
	{
	case UI_IN_WHEEL:
	case UI_IN_POINTER_DOWN:
	case UI_IN_POINTER_MOVE:
	case UI_IN_POINTER_UP:
		if (ui_scroller_input(ic, &st->scroll, bars, in))
		{
			ui_ctx_dirty(c);
			return true;
		}
		if (in->kind == (uint16_t)UI_IN_WHEEL)
		{
			return false;
		}
		if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
		{
			ui_input_cursor(ic, UI_CURSOR_TEXT);
		}
		if (in->kind == (uint16_t)UI_IN_POINTER_DOWN)
		{
			ui_input_focus(ic);
		}
		break;
	case UI_IN_CAPTURE_LOST:
		if (ui_scroller_input(ic, &st->scroll, bars, in))
		{
			ui_ctx_dirty(c);
		}
		break;
	case UI_IN_FOCUS:
		if (in->value == 0 && st->line.modified != 0)
		{
			ta_commit(ic, d, st);
		}
		if (in->value != 0)
		{
			(void)ta_reveal_caret(c, d, st);
			if ((ta_flags(c) & (uint32_t)UI_LINE_READ_ONLY) == 0)
			{
				const ta_geo revealed = ta_geometry(c, d, st, st->control.bounds, false);
				ui_line_ime(ic, &st->line, ui_def_buffer(c, d), revealed.box, UI_FACE_BODY, ta_flags(c));
			}
		}
		st->line.blink = c->now;
		ui_ctx_dirty(c);
		return false;
	case UI_IN_KEY_DOWN:
		if (in->key == (uint16_t)UI_KEY_ENTER && (mods == (uint16_t)UI_MOD_CTRL || mods == (uint16_t)UI_MOD_META))
		{
			ta_commit(ic, d, st);
			return true;
		}
		break;
	default: break;
	}
	did = ui_line_input(ic, &st->line, ui_def_buffer(c, d), ui_def_extra(c, d), g.box, UI_FACE_BODY, ta_flags(c), in);
	if (ta_after(ic, d, st, did))
	{
		return true;
	}
	if (in->kind == (uint16_t)UI_IN_KEY_DOWN &&
	    (in->key == (uint16_t)UI_KEY_PAGE_UP || in->key == (uint16_t)UI_KEY_PAGE_DOWN) && ui_key_plain(in) &&
	    ui_scroller_input(ic, &st->scroll, bars, in))
	{
		ui_ctx_dirty(c);
		return true;
	}
	return false;
}

static bool ta_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_text_area_state* st = (ui_text_area_state*)state;
	const uint32_t did = ui_line_command(ic, &st->line, ui_def_buffer(c, d), ui_def_extra(c, d), ta_flags(c), command,
	                                     run);
	if (!run)
	{
		return did != 0;
	}
	return ta_after(ic, d, st, did | (did != 0 ? (uint32_t)UI_LINE_TAKEN : 0u));
}

static void ta_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_text_area_state* st = (ui_text_area_state*)state;
	(void)key;
	(void)ta_reveal_caret(c, d, st);
}

static void ta_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(s);
	const ui_text_area_state* st = (const ui_text_area_state*)state;
	const bool read_only = (ta_flags(c) & (uint32_t)UI_LINE_READ_ONLY) != 0;
	node->text = ui_line_text(&st->line, ui_def_buffer(c, d));
	node->state |= (uint64_t)UI_STATE_MULTILINE;
	if (read_only)
	{
		node->state |= (uint64_t)UI_STATE_READ_ONLY;
	}
	if ((st->control.flags & UI_REQUIRED) != 0)
	{
		node->state |= (uint64_t)UI_STATE_REQUIRED;
	}
	if (st->scroll.content.height > (double)st->scroll.viewport.height)
	{
		node->state |= (uint64_t)UI_STATE_SCROLLABLE;
		node->actions |= (uint64_t)UI_CAN_SCROLL;
	}
	node->actions |= (uint64_t)UI_CAN_FOCUS;
	if (!read_only)
	{
		node->actions |= (uint64_t)UI_CAN_SET_TEXT;
	}
}

static dd_status ta_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_text_area_state* st = (ui_text_area_state*)state;
	if (action->kind == (uint32_t)UI_DO_FOCUS)
	{
		ui_input_focus(ic);
		return DD_OK;
	}
	if (action->kind == (uint32_t)UI_DO_SCROLL)
	{
		(void)ta_geometry(c, d, st, st->control.bounds, true);
		if (ui_scroller_by(&st->scroll, action->delta))
		{
			ui_ctx_dirty(c);
		}
		return DD_OK;
	}
	if (action->kind == (uint32_t)UI_DO_SET_TEXT)
	{
		const dd_slice_u8 buffer = ui_def_buffer(c, d);
		dd_string text;
		if ((ta_flags(c) & (uint32_t)UI_LINE_READ_ONLY) != 0)
		{
			return DD_ACCESS_DENIED;
		}
		if (!txt_utf8_valid(action->text))
		{
			return DD_INVALID_ARGUMENT;
		}
		ui_line_set(&st->line, buffer, ui_def_extra(c, d), action->text);
		text = ui_line_text(&st->line, buffer);
		st->text_hash = ta_hash(text);
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		(void)ui_emit_text(ic, (uint16_t)UI_EV_CHANGE, 0, text);
		ta_commit(ic, d, st);
		return DD_OK;
	}
	return DD_UNSUPPORTED;
}

static const ui_kind_ops text_area_ops = {
	.kind = (uint32_t)UI_TEXT_AREA,
	.state_size = (uint32_t)sizeof(ui_text_area_state),
	.state_align = (uint32_t)_Alignof(ui_text_area_state),
	.flags = (uint32_t)(UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_BUFFER | UI_KIND_HOVER | UI_KIND_WHEEL |
                        UI_KIND_TEXT_INPUT),
	.role = (uint32_t)UI_ROLE_EDIT,
	.check = ta_check,
	.init = ta_init,
	.update = ta_update,
	.measure = ta_measure,
	.arrange = ta_arrange,
	.paint = ta_paint,
	.input = ta_input,
	.command = ta_command,
	.reveal = ta_reveal,
	.snapshot = ta_snapshot,
	.act = ta_act,
};

const ui_kind_ops* ui_ops_text_area(void)
{
	return &text_area_ops;
}
