// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_CANVAS, the one low-level path, for what is the application's own content - a game, an emulator's
// screen, a web page, a drawing. The view records the canvas's commands into a recorder when it paints (UI_EV_PAINT);
// hears the raw pointer, keys and text its state's wants asks for, in the canvas's own dips; hears the window's fixed
// step; and describes what it shows, for the agent and a screen reader, by answering UI_Q_SNAPSHOT.

#include "ui_internal.h"

#include <math.h>

enum
{
	CANVAS_DEPTH = 8 /* how deep the parts a canvas describes nest */
};

/* An input passed on to the view: its point moved into the canvas's dips. The view's answer. */
static uint32_t canvas_emit(ui_input_ctx* ic, uint16_t type, const ui_input* in)
{
	const ui_control* control = ui_ctx_control(ui_input_base(ic));
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = type;
	e.in.input = *in;
	e.in.input.at = ui_pointf(in->at.x - control->bounds.x, in->at.y - control->bounds.y);
	return ui_emit_event(ic, &e);
}

static bool canvas_wants(const ui_canvas_state* s, uint32_t bits)
{
	return (s->wants & bits) != 0;
}

/* The pointer's shape over it, the application's. */
static void canvas_cursor(ui_input_ctx* ic, const ui_canvas_state* s)
{
	if (s->cursor < (uint32_t)UI_CURSOR_COUNT)
	{
		ui_input_cursor(ic, (ui_cursor)s->cursor);
	}
}

static void canvas_track(ui_ctx* c, ui_canvas_state* s, ld_pointf at)
{
	const ui_control* control = ui_ctx_control(c);
	s->pointer = ui_pointf(at.x - control->bounds.x, at.y - control->bounds.y);
	s->inside = (uint8_t)(ui_ctx_contains(c, at) ? 1 : 0);
}

static bool canvas_pointer(ui_input_ctx* ic, ui_ctx* c, ui_canvas_state* s, const ui_input* in)
{
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
		if (!canvas_wants(s, (uint32_t)UI_CANVAS_POINTER))
		{
			return false;
		}
		if (canvas_wants(s, (uint32_t)(UI_CANVAS_KEYS | UI_CANVAS_TEXT)) ||
		    (ui_ctx_control(c)->flags & UI_FOCUSABLE) != 0)
		{
			ui_input_focus(ic);
		}
		canvas_track(c, s, in->at);
		/* A right press the view leaves to its default goes on, so its release brings the context menu. */
		if (in->button == UI_POINTER_RIGHT)
		{
			if (canvas_emit(ic, (uint16_t)UI_EV_POINTER, in) != UI_DONE)
			{
				return false;
			}
			ui_input_capture(ic);
			s->captured = 1;
			s->button = (uint8_t)in->button;
			return true;
		}
		ui_input_capture(ic);
		s->captured = 1;
		s->button = (uint8_t)in->button;
		(void)canvas_emit(ic, (uint16_t)UI_EV_POINTER, in);
		return true;
	case UI_IN_POINTER_MOVE:
		canvas_track(c, s, in->at);
		if (s->inside != 0 || s->captured != 0)
		{
			canvas_cursor(ic, s);
		}
		if (s->captured != 0 ? !canvas_wants(s, (uint32_t)UI_CANVAS_POINTER)
		                     : !canvas_wants(s, (uint32_t)UI_CANVAS_HOVER))
		{
			return s->captured != 0;
		}
		(void)canvas_emit(ic, (uint16_t)UI_EV_POINTER, in);
		return true;
	case UI_IN_POINTER_UP:
		canvas_track(c, s, in->at);
		if (s->captured == 0 && !canvas_wants(s, (uint32_t)UI_CANVAS_POINTER))
		{
			return false;
		}
		if (s->captured != 0)
		{
			if (in->button == (uint16_t)s->button)
			{
				s->captured = 0;
				ui_input_release(ic);
			}
		}
		else if (in->button == UI_POINTER_RIGHT)
		{
			return canvas_emit(ic, (uint16_t)UI_EV_POINTER, in) == UI_DONE;
		}
		(void)canvas_emit(ic, (uint16_t)UI_EV_POINTER, in);
		return true;
	case UI_IN_CAPTURE_LOST:
		if (s->captured == 0)
		{
			return false;
		}
		s->captured = 0;
		if (canvas_wants(s, (uint32_t)UI_CANVAS_POINTER))
		{
			(void)canvas_emit(ic, (uint16_t)UI_EV_POINTER, in);
		}
		return true;
	case UI_IN_POINTER_LEAVE:
		s->inside = 0;
		if (!canvas_wants(s, (uint32_t)UI_CANVAS_HOVER))
		{
			return false;
		}
		(void)canvas_emit(ic, (uint16_t)UI_EV_POINTER, in);
		return true;
	default: return false;
	}
}

static bool canvas_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_canvas_state* s = state;
	(void)d;
	if (ui_ctx_disabled(c) && in->kind != UI_IN_CAPTURE_LOST)
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
	case UI_IN_POINTER_MOVE:
	case UI_IN_POINTER_UP:
	case UI_IN_CAPTURE_LOST:
	case UI_IN_POINTER_LEAVE: return canvas_pointer(ic, c, s, in);
	case UI_IN_WHEEL:
	case UI_IN_ZOOM:
		/* What the view leaves to its default goes on: a scroll that holds the canvas scrolls. */
		if (!canvas_wants(s, (uint32_t)UI_CANVAS_WHEEL))
		{
			return false;
		}
		return canvas_emit(ic, (uint16_t)UI_EV_POINTER, in) == UI_DONE;
	case UI_IN_KEY_DOWN:
	case UI_IN_KEY_UP:
		/* With UI_CANVAS_KEYS in its wants every key is the canvas's while it has the keyboard - Tab and F10 too -
		   and the core hands each one it leaves to its view as UI_EV_KEY, then a key down the view leaves to the
		   commands' keys: so it leaves them all, and the view hears each once. Without, a key goes the way of any
		   other. */
		return false;
	case UI_IN_TEXT:
	{
		ui_event e;
		if (!canvas_wants(s, (uint32_t)UI_CANVAS_TEXT))
		{
			return false;
		}
		memset(&e, 0, sizeof e);
		e.type = (uint16_t)UI_EV_TEXT;
		e.in.text = in->text;
		(void)ui_emit_event(ic, &e);
		return true;
	}
	default: return false;
	}
}

struct ui_canvas_parts
{
	ui_paint* paint;
	bool tracked;
};

void ui_canvas_part(const ui_paint_event* paint, uint64_t part, ld_rect pixels)
{
	if (paint->parts != NULL)
	{
		paint->parts->tracked = true;
		ui_paint_part_pixels(paint->parts->paint, part, ld_rect_intersect(pixels, paint->pixels));
	}
}

/* The view records the canvas's commands, in the layer's pixels, inside the clip the core pushed to its bounds. */
static void canvas_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_canvas_state* s = state;
	const ui_reply* answer = NULL;
	ui_event e;
	(void)d;
	struct ui_canvas_parts parts = {.paint = p};
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_PAINT;
	e.in.paint.parts = &parts;
	e.in.paint.rec = ui_paint_recorder(p);
	e.in.paint.pixels = ui_paint_bounds(p);
	e.in.paint.scale = c->scale;
	e.in.paint.now = c->now;
	e.in.paint.text = c->host != NULL ? c->host->text : NULL;
	e.in.paint.scratch = c->scratch;
	s->paints += 1;
	(void)ui_query(c, &e, &answer);
	if (!parts.tracked)
	{
		/* A texture replaced in place is not visible in the command hash. */
		ui_paint_salt(p, s->updates);
	}
}

static void canvas_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_canvas_state* s = state;
	(void)c;
	(void)d;
	s->captured = 0;
	s->inside = 0;
}

static void canvas_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	const ui_canvas_state* s = state;
	(void)l;
	(void)d;
	if (s->height_per_width > 0.0f && isfinite(avail.width) && avail.width > 0.0f)
	{
		*out = ui_sizef(avail.width, avail.width * s->height_per_width + s->height_extra);
	}
}

/* The application changed what it draws: the canvas paints again. */
static void canvas_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_canvas_state* s = state;
	(void)d;
	s->updates += 1;
	ui_ctx_dirty(c);
}

static void canvas_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	(void)key;
	canvas_update(c, d, state);
}

/* The parts the view describes, nested by their parents as they come - depth first - to CANVAS_DEPTH: a part whose
   parent is not open around it is put at the canvas's level. */
static void canvas_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_canvas_state* s = state;
	const ui_control* control = ui_ctx_control(c);
	const ui_reply* answer = NULL;
	uint32_t open[CANVAS_DEPTH];
	uint32_t depth = 0;
	size_t count;
	size_t i;
	ui_event q;
	(void)d;
	if (canvas_wants(s, (uint32_t)UI_CANVAS_POINTER))
	{
		node->actions |= (uint64_t)UI_CAN_PRESS;
	}
	if (canvas_wants(s, (uint32_t)UI_CANVAS_WHEEL))
	{
		node->actions |= (uint64_t)UI_CAN_SCROLL;
	}
	node->value = (double)s->paints;
	if (!canvas_wants(s, (uint32_t)UI_CANVAS_SNAPSHOT))
	{
		return;
	}
	memset(&q, 0, sizeof q);
	q.type = (uint16_t)UI_Q_SNAPSHOT;
	if (ui_query(c, &q, &answer) != UI_ANSWERED || answer == NULL)
	{
		return;
	}
	count = ui_answer_nodes(answer);
	for (i = 0; i < count; ++i)
	{
		const ui_access_node part = ui_answer_node(answer, i);
		ui_snapshot_entry entry;
		while (depth > 0 && open[depth - 1] != part.parent)
		{
			ui_snapshot_pop(sc);
			depth -= 1;
		}
		memset(&entry, 0, sizeof entry);
		entry.key = part.key;
		entry.state = part.state;
		entry.name = part.name;
		entry.text = part.value;
		entry.bounds = ld_rectf_offset(part.bounds, ui_pointf(control->bounds.x, control->bounds.y));
		entry.role = part.role;
		if (!ui_snapshot_add(sc, &entry))
		{
			break;
		}
		if (depth < (uint32_t)CANVAS_DEPTH && i < (size_t)UINT32_MAX)
		{
			ui_snapshot_push(sc);
			open[depth] = (uint32_t)i;
			depth += 1;
		}
	}
	while (depth > 0)
	{
		ui_snapshot_pop(sc);
		depth -= 1;
	}
}

/* Where the agent presses: the middle of the part of its key, or of the canvas for none. */
static dd_status canvas_target(ui_ctx* c, const ui_canvas_state* s, uint64_t key, ld_pointf* at)
{
	const ui_control* control = ui_ctx_control(c);
	const ui_reply* answer = NULL;
	ui_event q;
	size_t count;
	size_t i;
	*at = ui_pointf(control->bounds.x + control->bounds.width * 0.5f,
	                control->bounds.y + control->bounds.height * 0.5f);
	if (key == 0)
	{
		return DD_OK;
	}
	if (!canvas_wants(s, (uint32_t)UI_CANVAS_SNAPSHOT))
	{
		return DD_NOT_FOUND;
	}
	memset(&q, 0, sizeof q);
	q.type = (uint16_t)UI_Q_SNAPSHOT;
	if (ui_query(c, &q, &answer) != UI_ANSWERED || answer == NULL)
	{
		return DD_NOT_FOUND;
	}
	count = ui_answer_nodes(answer);
	for (i = 0; i < count; ++i)
	{
		const ui_access_node part = ui_answer_node(answer, i);
		if (part.key == key)
		{
			*at = ui_pointf(control->bounds.x + part.bounds.x + part.bounds.width * 0.5f,
			                control->bounds.y + part.bounds.y + part.bounds.height * 0.5f);
			return DD_OK;
		}
	}
	return DD_NOT_FOUND;
}

/* The agent's press and scroll are the same pointer the canvas hears from a person: a press and a release, the
   wheel. */
static dd_status canvas_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_canvas_state* s = state;
	ui_input in;
	ld_pointf at;
	dd_status status;
	(void)d;
	switch (action->kind)
	{
	case UI_DO_PRESS:
		if (!canvas_wants(s, (uint32_t)UI_CANVAS_POINTER))
		{
			return DD_UNSUPPORTED;
		}
		status = canvas_target(c, s, action->key, &at);
		if (status != DD_OK)
		{
			return status;
		}
		memset(&in, 0, sizeof in);
		in.via = (uint16_t)action->via;
		in.at = at;
		in.clicks = 1;
		in.button = (uint16_t)UI_POINTER_LEFT;
		in.kind = (uint16_t)UI_IN_POINTER_DOWN;
		(void)canvas_emit(ic, (uint16_t)UI_EV_POINTER, &in);
		in.kind = (uint16_t)UI_IN_POINTER_UP;
		(void)canvas_emit(ic, (uint16_t)UI_EV_POINTER, &in);
		return DD_OK;
	case UI_DO_SCROLL:
		if (!canvas_wants(s, (uint32_t)UI_CANVAS_WHEEL))
		{
			return DD_UNSUPPORTED;
		}
		status = canvas_target(c, s, action->key, &at);
		if (status != DD_OK)
		{
			return status;
		}
		memset(&in, 0, sizeof in);
		in.via = (uint16_t)action->via;
		in.kind = (uint16_t)UI_IN_WHEEL;
		in.at = at;
		/* In dips, as the core gives a person's wheel. */
		in.delta = action->delta;
		(void)canvas_emit(ic, (uint16_t)UI_EV_POINTER, &in);
		return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

static void canvas_close(ui_ctx* c, const ui_def* d, void* state)
{
	canvas_init(c, d, state);
}

static const ui_kind_ops canvas_ops = {
	.kind = (uint32_t)UI_CANVAS,
	.state_size = (uint32_t)sizeof(ui_canvas_state),
	.state_align = (uint32_t)_Alignof(ui_canvas_state),
	.flags = (uint32_t)(UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_WHEEL | UI_KIND_TEXT_INPUT),
	.role = (uint32_t)UI_ROLE_CANVAS,
	.init = canvas_init,
	.measure = canvas_measure,
	.update = canvas_update,
	.paint = canvas_paint,
	.input = canvas_input,
	.changed = canvas_changed,
	.snapshot = canvas_snapshot,
	.act = canvas_act,
	.close = canvas_close,
};

const ui_kind_ops* ui_ops_canvas(void)
{
	return &canvas_ops;
}
