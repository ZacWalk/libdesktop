// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_TRANSCRIPT, a conversation's turns: each record a turn - its speaker by its title or group field, its
// time, its message in Markdown (UI_USE_BODY), drawn by the Markdown helpers (ui_md_*). The user's turns - a group of
// 0, or of the text "user" - lie at the right in the accent's tint, the others at the left on the raised ground. A
// flow walks the turns, each as tall as its Markdown asks at the width; the newest stays in view as turns are added
// until the user scrolls up, and comes back into view when they scroll to the end. A link is followed with a press;
// turns are selected, opened and copied as records are (items.c).

#include "items.h"

#include <math.h>
#include <string.h>

enum
{
	TURN_TEXT = 512,   /* the bytes of a field formatted for a turn: its speaker, its time */
	COPY_ROOM = 262144 /* the most text the transcript copies */
};

static const float own_share = 0.85f; /* the widest a turn of the user's lies, as a share of the width */

/* Where a turn's parts lie within its block, in the content's dips. */
typedef struct turn_geo
{
	ld_rectf speaker;
	ld_rectf bubble;
	ld_rectf body;
	bool own;
} turn_geo;

typedef struct turn_lines
{
	ui_ctx* c;
	const ui_binding* binding;
	const ui_field* body;
	const ui_field* speaker; /* its title, else its group */
	const ui_field* group;
	const ui_field* time;
	float width; /* the content's */
	float pad;   /* inside a turn's bubble */
	float gap;   /* above each turn */
	float speaker_height;
	uint32_t cached_pos; /* 1-entry layout cache to avoid double ui_md_measure within one call */
	float cached_height;
	turn_geo cached_geo;
} turn_lines;

typedef struct transcript_call
{
	ui_items_call k;
	turn_lines lines;
	ui_transcript_state* state;
} transcript_call;

static bool text_type(const ui_field* f)
{
	return f->type == UI_TYPE_REF || f->type == UI_TYPE_STRING || f->type == UI_TYPE_CHARS ||
	       f->type == UI_TYPE_TEXT_ID;
}

static dd_string turn_field(const turn_lines* L, const ui_field* f, const uint8_t* record, ld_string_buf* room)
{
	if (f == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	if (text_type(f))
	{
		return ui_field_string(L->c, L->binding, f, record);
	}
	ui_field_format(L->c, L->binding, f, record, ui_record_key(L->binding, record), room);
	return ld_string_buf_text(room);
}

/* Whether a turn is the user's: its group is 0, or the word user. */
static bool turn_own(const turn_lines* L, const uint8_t* record)
{
	static const dd_string user = DD_STR("user");
	const ui_field* g = L->group;
	if (g == NULL)
	{
		return false;
	}
	if (text_type(g))
	{
		const dd_string text = ui_field_string(L->c, L->binding, g, record);
		size_t i;
		if (text.len != user.len)
		{
			return false;
		}
		for (i = 0; i < text.len; ++i)
		{
			const uint8_t a = (uint8_t)(text.p[i] >= 'A' && text.p[i] <= 'Z' ? text.p[i] + 32u : text.p[i]);
			if (a != user.p[i])
			{
				return false;
			}
		}
		return true;
	}
	return ui_field_u64(g, record) == 0;
}

/* A turn laid out in a block whose top is y; its block's height. */
static float turn_layout(const turn_lines* L, const uint8_t* record, float y, turn_geo* out)
{
	uint8_t store[TURN_TEXT];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	const dd_string body = turn_field(L, L->body, record, &room);
	const float inner = ui_maxf(1.0f, L->width - 2.0f * L->pad);
	float width = inner;
	ld_sizef asked;
	out->own = turn_own(L, record);
	if (out->own)
	{
		const float most = ui_maxf(1.0f, inner * own_share);
		asked = ui_md_measure(L->c, body, ui_maxf(1.0f, most - 2.0f * L->pad));
		width = ui_minf(most, asked.width + 2.0f * L->pad);
		width = ui_maxf(width, ui_minf(most, 4.0f * L->pad));
	}
	else
	{
		asked = ui_md_measure(L->c, body, ui_maxf(1.0f, width - 2.0f * L->pad));
	}
	out->speaker = ui_rectf(L->pad, y + L->gap, inner, L->speaker_height);
	out->bubble = ui_rectf(out->own ? L->width - L->pad - width : L->pad, y + L->gap + L->speaker_height, width,
	                       ceilf(asked.height) + 2.0f * L->pad);
	out->body = ui_rectf(out->bubble.x + L->pad, out->bubble.y + L->pad, ui_maxf(0.0f, width - 2.0f * L->pad),
	                     ceilf(asked.height));
	return L->gap + L->speaker_height + out->bubble.height;
}

static void turn_line(void* ctx, uint32_t position, uint32_t* walk, ui_items_line* out)
{
	turn_lines* L = (turn_lines*)ctx;
	(void)walk;
	out->heading = 0.0f;
	out->group = UINT32_MAX;
	out->depth = 0;
	if (L->cached_pos == position)
	{
		out->height = L->cached_height;
		return;
	}
	L->cached_height = turn_layout(L, ui_items_record(L->binding, position), 0.0f, &L->cached_geo);
	L->cached_pos = position;
	out->height = L->cached_height;
}

static void transcript_call_make(ui_ctx* c, ui_input_ctx* input, const ui_def* d, ui_transcript_state* s,
                                 transcript_call* tc)
{
	ui_items_call* k = &tc->k;
	const ui_binding* b = &s->items.binding;
	const ui_metrics* m = &c->theme->metrics;
	memset(tc, 0, sizeof *tc);
	k->c = c;
	k->input = input;
	k->d = d;
	k->control = &s->control;
	k->items = &s->items;
	k->kind = UI_TRANSCRIPT;
	k->role = UI_ROLE_LIST_ITEM;
	k->self = tc;
	tc->state = s;
	memset(&k->geo, 0, sizeof k->geo);
	k->geo.binding = b;
	k->geo.items = &s->items;
	k->geo.mode = UI_ITEMS_FLOW;
	k->geo.area = s->control.bounds;
	k->geo.width = ui_maxf(0.0f, k->geo.area.width - (float)m->scroll_bar);
	k->geo.pad = (float)m->unit * 2.0f;
	k->geo.offset = ui_scroller_offset(&s->items.scroll);
	k->geo.line = turn_line;
	k->geo.line_ctx = &tc->lines;
	tc->lines.c = c;
	tc->lines.binding = b;
	tc->lines.body = ui_binding_field(b, UI_USE_BODY, 0);
	tc->lines.speaker = ui_binding_field(b, UI_USE_TITLE, 0);
	tc->lines.group = ui_binding_field(b, UI_USE_GROUP, 0);
	tc->lines.time = ui_binding_field(b, UI_USE_TIME, 0);
	if (tc->lines.speaker == NULL)
	{
		tc->lines.speaker = tc->lines.group;
	}
	tc->lines.width = k->geo.width;
	tc->lines.pad = (float)m->pad_x;
	tc->lines.gap = (float)m->unit * 2.0f;
	tc->lines.speaker_height = tc->lines.speaker != NULL || tc->lines.time != NULL
	                               ? ui_text_line_height(c, UI_FACE_SMALL) + 2.0f
	                               : 0.0f;
	tc->lines.cached_pos = UINT32_MAX;
}

/* Where a turn's parts lie in the view's dips, its block's rect given in the content's. */
static turn_geo turn_in_view(const transcript_call* tc, uint32_t position, ld_rectf block)
{
	const ui_items_geo* g = &tc->k.geo;
	turn_geo geo;
	if (tc->lines.cached_pos == position)
	{
		geo = tc->lines.cached_geo;
		geo.speaker.y += block.y;
		geo.bubble.y += block.y;
		geo.body.y += block.y;
	}
	else
	{
		(void)turn_layout(&tc->lines, ui_items_record(g->binding, position), block.y, &geo);
	}
	geo.speaker = ui_items_to_view(g, geo.speaker);
	geo.bubble = ui_items_to_view(g, geo.bubble);
	geo.body = ui_items_to_view(g, geo.body);
	return geo;
}

/* Whether the newest turn shows: the content scrolled to its end. */
static bool at_end(const ui_items* it)
{
	return it->scroll.offset.y + (double)it->scroll.viewport.height >= it->scroll.content.height - 1.0;
}

static void follow_end(ui_items* it)
{
	(void)ui_scroller_by(&it->scroll, ui_pointf(0.0f, (float)it->scroll.content.height));
}

/* ---- The operations ------------------------------------------------------------------------------------------- */

static const char* transcript_check(const ui_check* k)
{
	if (k->in_template)
	{
		return "UI_TRANSCRIPT cannot be a template's row";
	}
	return NULL;
}

static void transcript_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	transcript_call tc;
	transcript_call_make(c, NULL, d, s, &tc);
	ui_items_init(&tc.k);
	s->follow = 1;
	s->hot_link = 0;
	s->tail_only = 0;
}

static void transcript_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	(void)d;
	s->items.stale = 1;
	ui_items_flow_reset(&s->items);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void transcript_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	(void)d;
	(void)state;
	out->width = isinf(avail.width) ? 480.0f : avail.width;
	out->height = isinf(avail.height) ? (float)c->theme->metrics.row * 12.0f : avail.height;
}

/* The content's height: walked whole where the width or the turns changed; the last turn alone measured again where it
   alone changed - a reply as it streams in. */
static void transcript_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	ui_items* it = &s->items;
	transcript_call tc;
	const bool following = s->follow != 0;
	const uint32_t n = it->binding.records != NULL ? ui_binding_count(&it->binding) : 0;
	float extent = (float)it->scroll.content.height;
	(void)bounds;
	transcript_call_make(ui_layout_base(l), NULL, d, s, &tc);
	tc.k.layout = l;
	if (it->stale != 0 || it->scroll.content.width != (double)tc.k.geo.width || n == 0)
	{
		ui_items_flow_reset(it);
		extent = ui_items_extent(&tc.k.geo);
		if (n != 0)
		{
			ui_items_line line;
			uint32_t walk = 0;
			turn_line(&tc.lines, n - 1, &walk, &line);
			s->tail = line.height;
		}
	}
	else if (s->tail_only != 0)
	{
		ui_items_line line;
		uint32_t walk = 0;
		turn_line(&tc.lines, n - 1, &walk, &line);
		extent += line.height - s->tail;
		s->tail = line.height;
	}
	s->tail_only = 0;
	it->stale = 0;
	ui_scroller_set(&it->scroll, ui_sizef(tc.k.geo.width, extent), ui_sizef(tc.k.geo.area.width, tc.k.geo.area.height),
	                UI_AXIS_Y);
	if (following)
	{
		follow_end(it);
	}
	tc.k.geo.offset = ui_scroller_offset(&it->scroll);
	s->height = extent;
	ui_items_range(&tc.k);
}

typedef struct turn_walk
{
	ui_paint* p;
	transcript_call* tc;
} turn_walk;

static bool turn_visit(void* ctx, const ui_items_spot* spot)
{
	turn_walk* w = (turn_walk*)ctx;
	transcript_call* tc = w->tc;
	ui_items_call* k = &tc->k;
	const ui_binding* b = &k->items->binding;
	const ui_theme* t = k->c->theme;
	const uint8_t* record;
	uint64_t key;
	uint8_t state;
	ui_items_look look;
	turn_geo geo;
	uint8_t store[TURN_TEXT];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	dd_string text;
	if (spot->kind != UI_ITEMS_SPOT_RECORD)
	{
		return true;
	}
	record = ui_items_record(b, spot->position);
	key = ui_record_key(b, record);
	state = ui_record_state(b, record);
	look = ui_items_look_of(k, state, key);
	geo = turn_in_view(tc, spot->position, spot->rect);
	ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_RECORD, key), ui_items_to_view(&k->geo, spot->rect));
	text = turn_field(&tc->lines, tc->lines.speaker, record, &room);
	if (text.len != 0)
	{
		ui_items_paint_line(w->p, geo.speaker, UI_FACE_SMALL, text, t->text_muted,
		                    geo.own ? UI_JUSTIFY_END : UI_JUSTIFY_START);
	}
	if (tc->lines.time != NULL)
	{
		uint8_t when_store[64];
		ld_string_buf when = ld_string_buf_make(dd_slice_u8_make(when_store, sizeof when_store));
		const dd_string at = turn_field(&tc->lines, tc->lines.time, record, &when);
		const float w_at = ui_text_size(k->c, UI_FACE_SMALL, at, INFINITY, false).width;
		const float x = geo.own ? geo.speaker.x : geo.speaker.x + geo.speaker.width - w_at;
		ui_items_paint_line(w->p, ui_rectf(x, geo.speaker.y, w_at, geo.speaker.height), UI_FACE_SMALL, at,
		                    ui_items_fade(t->text_muted, 0.8f), UI_JUSTIFY_START);
	}
	ui_paint_round(w->p, geo.bubble, (float)t->metrics.radius * 2.0f,
	               geo.own ? ui_items_fade(t->accent, 0.22f) : t->raised);
	if (look.selected || look.border != 0)
	{
		ui_paint_border(w->p, geo.bubble, 2.0f, (float)t->metrics.radius * 2.0f,
		                look.border != 0 ? look.border : (look.focused ? t->selection : t->selection_inactive));
	}
	if (look.focused)
	{
		ui_paint_focus_ring(w->p, geo.bubble, (float)t->metrics.radius * 2.0f);
	}
	room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	text = turn_field(&tc->lines, tc->lines.body, record, &room);
	ui_md_paint(w->p, text, geo.body, key == k->items->hot ? tc->state->hot_link : 0, 0, 0);
	return true;
}

static void transcript_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	transcript_call tc;
	turn_walk w;
	bool clipped;
	transcript_call_make(ui_paint_base(p), NULL, d, s, &tc);
	ui_items_check_base(&s->items.binding);
	w.p = p;
	w.tc = &tc;
	clipped = ui_paint_clip_push(p, tc.k.geo.area);
	ui_items_visit(&tc.k.geo, ui_rectf(tc.k.geo.offset.x, tc.k.geo.offset.y, tc.k.geo.area.width, tc.k.geo.area.height),
	               turn_visit, &w);
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
	ui_paint_part(p, ui_items_part(UI_ITEMS_PART_BAR, 0), tc.k.geo.area);
	ui_scroller_paint(p, &s->items.scroll, tc.k.geo.area);
}

/* The link under a point of the view in the turn under it: its number + 1, and its target; 0 for none. */
static uint32_t link_at(transcript_call* tc, ld_pointf at, uint64_t* key, dd_string* target)
{
	ui_items_call* k = &tc->k;
	const ui_items_spot spot = ui_items_hit(&k->geo, ui_items_to_content(&k->geo, at));
	uint8_t store[TURN_TEXT];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	turn_geo geo;
	uint32_t link = 0;
	*key = 0;
	*target = dd_string_make(NULL, 0);
	if (spot.kind != UI_ITEMS_SPOT_RECORD || tc->lines.body == NULL)
	{
		return 0;
	}
	geo = turn_in_view(tc, spot.position, spot.rect);
	*key = ui_items_key(&k->items->binding, spot.position);
	if (!ld_rectf_contains(geo.body, at))
	{
		return 0;
	}
	(void)ui_md_hit(k->c,
	                turn_field(&tc->lines, tc->lines.body, ui_items_record(&k->items->binding, spot.position), &room),
	                geo.body, at, &link, target);
	return link;
}

static bool transcript_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_transcript_state* s = (ui_transcript_state*)state;
	transcript_call tc;
	bool taken;
	transcript_call_make(c, ic, d, s, &tc);
	if (s->items.drag == UI_DRAG_NONE && s->items.scroll.dragging == 0 &&
	    (in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_DOWN) && ld_rectf_contains(tc.k.geo.area, in->at))
	{
		uint64_t key;
		dd_string target;
		const uint32_t link = link_at(&tc, in->at, &key, &target);
		if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT && link != 0 && in->clicks <= 1)
		{
			ui_input_focus(ic);
			(void)ui_emit_text(ic, UI_EV_LINK, key, target);
			return true;
		}
		if (in->kind == UI_IN_POINTER_MOVE)
		{
			ui_input_cursor(ic, link != 0 ? UI_CURSOR_LINK : UI_CURSOR_ARROW);
			if (link != s->hot_link)
			{
				s->hot_link = link;
				ui_ctx_dirty(c);
			}
		}
	}
	taken = ui_items_input(&tc.k, in);
	if (taken && (in->kind == UI_IN_WHEEL || in->kind == UI_IN_KEY_DOWN || in->kind == UI_IN_POINTER_MOVE ||
	              in->kind == UI_IN_POINTER_DOWN || in->kind == UI_IN_POINTER_UP))
	{
		s->follow = (uint8_t)(at_end(&s->items) ? 1 : 0);
	}
	return taken;
}

typedef struct copy_walk
{
	transcript_call* tc;
	ld_string_buf* out;
} copy_walk;

static bool copy_visit(void* ctx, const ui_items_spot* spot)
{
	copy_walk* w = (copy_walk*)ctx;
	transcript_call* tc = w->tc;
	ui_items* it = tc->k.items;
	const ui_binding* b = &it->binding;
	const uint8_t* record = ui_items_record(b, spot->position);
	uint8_t store[TURN_TEXT];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	const bool wanted = it->selected != 0 ? ui_items_selected(it, b, spot->position)
	                                      : ui_record_key(b, record) == it->focus;
	if (!wanted)
	{
		return true;
	}
	if (w->out->len != 0)
	{
		ld_string_buf_add(w->out, dd_string_cstr("\n\n"));
	}
	ld_string_buf_add(w->out, turn_field(&tc->lines, tc->lines.body, record, &room));
	return !w->out->truncated;
}

static bool transcript_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	transcript_call tc;
	transcript_call_make(ui_input_base(ic), ic, d, s, &tc);
	if (command == UI_CMD_COPY && s->items.renaming == 0)
	{
		const uint32_t n = s->items.binding.records != NULL ? ui_binding_count(&s->items.binding) : 0;
		dd_slice_u8 room;
		ld_string_buf out;
		copy_walk w;
		if (n == 0 || tc.lines.body == NULL || (s->items.selected == 0 && s->items.focus == 0))
		{
			return false;
		}
		if (!run)
		{
			return true;
		}
		room = dd_arena_bytes(tc.k.c->scratch, COPY_ROOM);
		if (room.len == 0)
		{
			return true;
		}
		out = ld_string_buf_make(room);
		w.tc = &tc;
		w.out = &out;
		ui_items_each(&tc.k.geo, 0, n - 1, copy_visit, &w);
		ui_input_clipboard_set(ic, ld_string_buf_text(&out));
		return true;
	}
	return ui_items_command(&tc.k, command, run);
}

static bool transcript_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	transcript_call tc;
	transcript_call_make(c, NULL, d, (ui_transcript_state*)state, &tc);
	return ui_items_tick(&tc.k, now);
}

static dd_status transcript_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	dd_status status;
	(void)d;
	if (bound->kind == UI_BOUND_RECORDS && ui_binding_field(&bound->as.records, UI_USE_BODY, 0) == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	status = ui_items_bind(c, &s->items, false, bound);
	if (status == DD_OK)
	{
		s->hot_link = 0;
		s->tail_only = 0;
	}
	return status;
}

/* A turn changed: the last alone - a reply streaming in - is measured again alone; any other, every turn. */
static void transcript_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	const ui_binding* b = &s->items.binding;
	const uint32_t n = b->records != NULL ? ui_binding_count(b) : 0;
	(void)d;
	if (key != 0 && n != 0 && s->items.stale == 0 && ui_items_key(b, n - 1) == key)
	{
		s->tail_only = 1;
	}
	else
	{
		s->items.stale = 1;
		ui_items_flow_reset(&s->items);
	}
	if (key == 0)
	{
		ui_items_forget(&s->items);
		ui_items_sync_selection(&s->items);
	}
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void transcript_selection(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	ui_items_sync_selection(&((ui_transcript_state*)state)->items);
	ui_ctx_dirty(c);
}

static void transcript_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)c;
	(void)d;
	ui_items_close(&((ui_transcript_state*)state)->items);
}

static void transcript_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	transcript_call tc;
	transcript_call_make(c, NULL, d, s, &tc);
	ui_items_reveal(&tc.k, key);
	s->follow = (uint8_t)(at_end(&s->items) ? 1 : 0);
}

static void transcript_entry(const ui_items_call* k, uint32_t position, ui_snapshot_entry* e)
{
	const transcript_call* tc = (const transcript_call*)k->self;
	const ui_binding* b = &k->items->binding;
	const uint8_t* record = ui_items_record(b, position);
	if (tc->lines.speaker != NULL && text_type(tc->lines.speaker))
	{
		e->name = ui_field_string(k->c, b, tc->lines.speaker, record);
	}
	if (tc->lines.body != NULL && text_type(tc->lines.body))
	{
		e->text = ui_field_string(k->c, b, tc->lines.body, record);
	}
}

static void transcript_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	transcript_call tc;
	transcript_call_make(ui_snapshot_base(sc), NULL, d, (ui_transcript_state*)state, &tc);
	tc.k.entry = transcript_entry;
	ui_items_snapshot(&tc.k, sc, node);
}

static dd_status transcript_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_transcript_state* s = (ui_transcript_state*)state;
	transcript_call tc;
	dd_status status;
	transcript_call_make(ui_input_base(ic), ic, d, s, &tc);
	status = ui_items_act(&tc.k, action);
	if (action->kind == UI_DO_SCROLL)
	{
		s->follow = (uint8_t)(at_end(&s->items) ? 1 : 0);
	}
	return status;
}

const ui_kind_ops* ui_ops_transcript(void)
{
	static const ui_kind_ops ops = {
		.kind = UI_TRANSCRIPT,
		.state_size = sizeof(ui_transcript_state),
		.state_align = _Alignof(ui_transcript_state),
		.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_WHEEL | UI_KIND_BINDS,
		.role = UI_ROLE_LIST,
		.check = transcript_check,
		.init = transcript_init,
		.update = transcript_update,
		.measure = transcript_measure,
		.arrange = transcript_arrange,
		.paint = transcript_paint,
		.input = transcript_input,
		.command = transcript_command,
		.tick = transcript_tick,
		.bind = transcript_bind,
		.changed = transcript_changed,
		.selection = transcript_selection,
		.close = transcript_close,
		.reveal = transcript_reveal,
		.snapshot = transcript_snapshot,
		.act = transcript_act,
	};
	return &ops;
}
