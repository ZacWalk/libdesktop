// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the fixture platform's suites share (platform_tests.h): the application whose functions are the test's, the
// test view and the canvas view every window shows, pumping the loop, input as a person gives it, and the files a named
// run leaves.

#include "platform_tests.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- The allocator ---------------------------------------------------------------------------------------------- */

static void* locked_alloc(void* ctx, size_t size)
{
	pt_locked* l = (pt_locked*)ctx;
	sys_mutex_lock_exclusive(&l->lock);
	void* p = l->inner->alloc(l->inner->ctx, size);
	sys_mutex_unlock_exclusive(&l->lock);
	return p;
}

static void locked_free(void* ctx, void* p, size_t size)
{
	pt_locked* l = (pt_locked*)ctx;
	sys_mutex_lock_exclusive(&l->lock);
	l->inner->free(l->inner->ctx, p, size);
	sys_mutex_unlock_exclusive(&l->lock);
}

void pt_locked_init(pt_locked* l, const dd_allocator* inner)
{
	memset(l, 0, sizeof *l);
	l->inner = inner;
	l->alloc.alloc = locked_alloc;
	l->alloc.free = locked_free;
	l->alloc.ctx = l;
}

/* ---- The views -------------------------------------------------------------------------------------------------- */

/* What a fixture records, for the one run a process has at a time. */
static struct
{
	pt_heard heard[PT_HEARD];
	pt_view views[PT_VIEWS];
	pt_canvas_view canvases[PT_VIEWS];
	pt_caption_view caption;
} pt_records;

static const ui_slot pt_slots[] = {{.slot = PT_SLOT, .dock = UI_FILL}};

static const ui_def pt_view_defs[] = {
	{.kind = UI_COLUMN, .children = 5, .pad = 8, .gap = 6},
	{.kind = UI_LABEL, .id = PT_ID_LABEL, .state = offsetof(pt_view, label), .text = DD_STR("A heading")},
	{.kind = UI_BUTTON,
     .id = PT_ID_BUTTON,
     .state = offsetof(pt_view, button),
     .align = UI_ALIGN_START,
     .text = DD_STR("Press")},
	{.kind = UI_CHECK,
     .id = PT_ID_CHECK,
     .state = offsetof(pt_view, check),
     .align = UI_ALIGN_START,
     .text = DD_STR("Check")},
	{.kind = UI_EDIT,
     .id = PT_ID_EDIT,
     .width = 200,
     .align = UI_ALIGN_START,
     .state = offsetof(pt_view, edit),
     .buffer = offsetof(pt_view, edit_text),
     .capacity = PT_EDIT_BYTES,
     .text = DD_STR("Name")},
	{.kind = UI_CANVAS,
     .id = PT_ID_CANVAS,
     .grow = 1,
     .min_height = 40,
     .align = UI_ALIGN_STRETCH,
     .state = offsetof(pt_view, canvas),
     .flags = UI_DROP | UI_FOCUSABLE},
};

static const ui_def pt_canvas_defs[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_CANVAS,
     .id = PT_ID_CANVAS,
     .grow = 1,
     .align = UI_ALIGN_STRETCH,
     .state = offsetof(pt_canvas_view, canvas)},
};

static void copy_text(pt_heard* h, dd_view_u8 bytes)
{
	const size_t n = bytes.len < PT_TEXT - 1 ? bytes.len : PT_TEXT - 1;
	if (n != 0)
	{
		memcpy(h->text, bytes.p, n);
	}
	h->text[n] = '\0';
	h->text_len = n;
}

static void record(pt_fixture* f, uint64_t window, const ui_event* e)
{
	if (e->type == UI_EV_PAINT)
	{
		return;
	}
	if (f->heard_count >= PT_HEARD)
	{
		++f->heard_dropped;
		return;
	}
	pt_heard* h = &f->heard[f->heard_count++];
	memset(h, 0, sizeof *h);
	h->window = window;
	h->type = e->type;
	h->via = e->via;
	h->id = e->id;
	h->item = e->item;
	if (e->type == UI_EV_POSTED)
	{
		h->token = e->in.posted.token;
		h->generation = e->in.posted.generation;
		h->value = (int64_t)e->in.posted.payload.len;
		copy_text(h, e->in.posted.payload);
	}
	else if (e->type == UI_EV_CHANGE || e->type == UI_EV_COMMIT || e->type == UI_EV_LINK)
	{
		copy_text(h, dd_view_u8_make(e->in.text.p, e->in.text.len));
	}
	else if (e->type == UI_EV_DROP)
	{
		h->value = (int64_t)e->in.drop.paths.len;
		h->number = (double)e->in.drop.effects;
		if (e->in.drop.paths.len != 0)
		{
			copy_text(h, dd_view_u8_make(e->in.drop.paths.p[0].p, e->in.drop.paths.p[0].len));
		}
		else
		{
			copy_text(h, dd_view_u8_make(e->in.drop.text.p, e->in.drop.text.len));
		}
	}
	else if (e->type == UI_EV_POINTER || e->type == UI_EV_KEY)
	{
		h->value = e->in.input.kind;
		h->number = e->in.input.kind == UI_IN_WHEEL ? (double)e->in.input.delta.y : (double)e->in.input.at.x;
		h->item = (uint64_t)e->in.input.key | (uint64_t)e->in.input.mods << 16 | (uint64_t)e->in.input.button << 32 |
		          (uint64_t)e->in.input.clicks << 40;
		copy_text(h, dd_view_u8_make(e->in.input.text.p, e->in.input.text.len));
	}
	else if (e->type == UI_EV_TEXT)
	{
		copy_text(h, dd_view_u8_make(e->in.text.p, e->in.text.len));
	}
	else if (e->type == UI_EV_SCALE)
	{
		h->number = e->in.number;
	}
	else if (e->type == UI_EV_RESIZED)
	{
		h->number = (double)e->in.size.width;
	}
	else if (e->type == UI_EV_STEP)
	{
		h->value = (int64_t)e->in.step.count;
	}
	else if (e->type == UI_EV_TOGGLE || e->type == UI_EV_SELECT || e->type == UI_EV_TIMER || e->type == UI_EV_FOCUS ||
	         e->type == UI_EV_COMMAND || e->type == UI_EV_MOVE)
	{
		h->value = e->in.value;
	}
}

static uint32_t answer(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	record(f, window, e);
	if (e->type == UI_EV_PAINT)
	{
		++f->paints;
		if (f->paint != NULL)
		{
			f->paint(f, window, view, &e->in.paint);
		}
	}
	if (f->on_event != NULL)
	{
		const uint32_t done = f->on_event(f, window, view, e, reply);
		if (done != UI_DEFAULT)
		{
			return done;
		}
	}
	if (e->type == UI_Q_CLOSE)
	{
		ui_reply_bool(reply, f->may_close);
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

static uint32_t pt_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	pt_fixture* f = (pt_fixture*)app;
	pt_view* v = (pt_view*)(void*)view;
	const uint32_t done = answer(f, v->window, view, e, reply);
	if (e->type == UI_EV_CLOSED)
	{
		v->used = false;
	}
	return done;
}

static uint32_t pt_canvas_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	pt_fixture* f = (pt_fixture*)app;
	pt_canvas_view* v = (pt_canvas_view*)(void*)view;
	const uint32_t done = answer(f, v->window, view, e, reply);
	if (e->type == UI_EV_CLOSED)
	{
		v->used = false;
	}
	return done;
}

static pt_view* view_new(pt_fixture* f, uint64_t key)
{
	for (uint32_t i = 0; i < PT_VIEWS; ++i)
	{
		pt_view* v = &f->views[i];
		if (!v->used)
		{
			memset(v, 0, sizeof *v);
			v->view.def = pt_view_defs;
			v->view.count = (uint32_t)(sizeof pt_view_defs / sizeof pt_view_defs[0]);
			v->view.size = (uint32_t)sizeof *v;
			v->view.name = dd_string_cstr("test");
			v->canvas.wants = UI_CANVAS_POINTER | UI_CANVAS_WHEEL;
			v->f = f;
			v->window = key;
			v->used = true;
			return v;
		}
	}
	return NULL;
}

static pt_canvas_view* canvas_new(pt_fixture* f, uint64_t key)
{
	for (uint32_t i = 0; i < PT_VIEWS; ++i)
	{
		pt_canvas_view* v = &f->canvases[i];
		if (!v->used)
		{
			memset(v, 0, sizeof *v);
			v->view.def = pt_canvas_defs;
			v->view.count = (uint32_t)(sizeof pt_canvas_defs / sizeof pt_canvas_defs[0]);
			v->view.size = (uint32_t)sizeof *v;
			v->view.name = dd_string_cstr("canvas");
			v->f = f;
			v->window = key;
			v->used = true;
			return v;
		}
	}
	return NULL;
}

pt_view* pt_view_of(pt_fixture* f, uint64_t key)
{
	for (uint32_t i = 0; i < PT_VIEWS; ++i)
	{
		if (f->views[i].used && f->views[i].window == key)
		{
			return &f->views[i];
		}
	}
	return NULL;
}

pt_canvas_view* pt_canvas_of(pt_fixture* f, uint64_t key)
{
	for (uint32_t i = 0; i < PT_VIEWS; ++i)
	{
		if (f->canvases[i].used && f->canvases[i].window == key)
		{
			return &f->canvases[i];
		}
	}
	return NULL;
}

/* ---- The application -------------------------------------------------------------------------------------------- */

static dd_status app_start(void* ctx, const pf_start* start)
{
	pt_fixture* f = (pt_fixture*)ctx;
	++f->starts;
	f->started = *start;
	return f->on_start != NULL ? f->on_start(f, start) : DD_OK;
}

static void app_step(void* ctx)
{
	pt_fixture* f = (pt_fixture*)ctx;
	++f->steps;
	if (f->on_step != NULL)
	{
		f->on_step(f);
	}
}

static void app_stop(void* ctx)
{
	pt_fixture* f = (pt_fixture*)ctx;
	++f->stops;
	if (f->on_stop != NULL)
	{
		f->on_stop(f);
	}
}

void pt_init(pt_fixture* f, dd_test* t)
{
	memset(f, 0, sizeof *f);
	memset(&pt_records, 0, sizeof pt_records);
	f->heard = pt_records.heard;
	f->views = pt_records.views;
	f->canvases = pt_records.canvases;
	f->caption = &pt_records.caption;
	f->t = t;
	pt_locked_init(&f->locked, t->alloc);
	f->app.ctx = f;
	f->app.start = app_start;
	f->app.step = app_step;
	f->app.stop = app_stop;
	f->may_close = true;
}

pf_config pt_config(const pt_fixture* f)
{
	pf_config config;
	memset(&config, 0, sizeof config);
	config.alloc = &f->locked.alloc;
	return config;
}

dd_status pt_begin(pt_fixture* f, const pf_config* config)
{
	pf_config given = config != NULL ? *config : pt_config(f);
	if (given.alloc == NULL)
	{
		given.alloc = &f->locked.alloc;
	}
	const dd_status status = pf_begin(&given, &f->app);
	f->begun = status == DD_OK;
	return status;
}

int pt_end(pt_fixture* f)
{
	if (!f->begun)
	{
		return 0;
	}
	f->begun = false;
	return pf_end();
}

/* ---- Pumping ---------------------------------------------------------------------------------------------------- */

static uint64_t elapsed_ms(uint64_t since_ns)
{
	return (sys_monotonic_ns() - since_ns) / 1000000u;
}

bool pt_pump_until(pt_fixture* f, pt_until_fn* fn, void* ctx, uint32_t ms)
{
	const uint64_t start = sys_monotonic_ns();
	for (;;)
	{
		if (fn(f, ctx))
		{
			return true;
		}
		if (elapsed_ms(start) >= ms)
		{
			return false;
		}
		if (!pf_pump(10))
		{
			return fn(f, ctx);
		}
	}
}

void pt_pump_for(pt_fixture* f, uint32_t ms)
{
	(void)f;
	const uint64_t start = sys_monotonic_ns();
	do
	{
		const uint64_t gone = elapsed_ms(start);
		const uint32_t left = gone >= ms ? 0u : (uint32_t)(ms - gone);
		if (!pf_pump(left < 10 ? left : 10))
		{
			return;
		}
	} while (elapsed_ms(start) < ms);
}

void pt_settle(pt_fixture* f)
{
	(void)f;
	const uint64_t start = sys_monotonic_ns();
	for (uint32_t passes = 0; passes < 1000 && elapsed_ms(start) < 5000; ++passes)
	{
		if (!pf_pump(0))
		{
			return;
		}
		if (pf_core_wait_ms() != 0)
		{
			return;
		}
	}
}

uint64_t pt_frames(uint64_t key)
{
	pf_window_info info;
	return pf_window_get(key, &info) == DD_OK ? info.frames : 0;
}

typedef struct frames_wait
{
	uint64_t key;
	uint64_t frames;
} frames_wait;

static bool frames_came(pt_fixture* f, void* ctx)
{
	(void)f;
	const frames_wait* w = (const frames_wait*)ctx;
	return pt_frames(w->key) >= w->frames;
}

bool pt_wait_frames(pt_fixture* f, uint64_t key, uint64_t frames)
{
	frames_wait w;
	w.key = key;
	w.frames = frames;
	return pt_pump_until(f, frames_came, &w, PT_PATIENCE_MS);
}

/* ---- Windows ---------------------------------------------------------------------------------------------------- */

static dd_status show_view(pt_fixture* f, uint64_t key)
{
	ui_window* w = pf_window_ui(key);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	pt_view* v = view_new(f, key);
	if (v == NULL)
	{
		return DD_LIMIT;
	}
	ui_window_set_slots(w, (ui_slot_list){pt_slots, sizeof pt_slots / sizeof pt_slots[0]});
	const dd_status status = ui_window_set_view(w, PT_SLOT, &v->view, pt_view_fn, f);
	if (status != DD_OK)
	{
		v->used = false;
	}
	return status;
}

static dd_status show_canvas(pt_fixture* f, uint64_t key)
{
	ui_window* w = pf_window_ui(key);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	pt_canvas_view* v = canvas_new(f, key);
	if (v == NULL)
	{
		return DD_LIMIT;
	}
	ui_window_set_slots(w, (ui_slot_list){pt_slots, sizeof pt_slots / sizeof pt_slots[0]});
	const dd_status status = ui_window_set_view(w, PT_SLOT, &v->view, pt_canvas_fn, f);
	if (status != DD_OK)
	{
		v->used = false;
	}
	return status;
}

/* ---- A drawn caption -------------------------------------------------------------------------------------------- */

static const ui_def pt_caption_defs[] = {
	{.kind = UI_ROW,
     .children = 4,
     .id = PT_CAPTION_ROW,
     .height = 32,
     .state = offsetof(pt_caption_view, row),
     .flags = UI_CAPTION},
	{.kind = UI_LABEL,
     .id = PT_CAPTION_TITLE,
     .grow = 1,
     .state = offsetof(pt_caption_view, title),
     .text = DD_STR("A caption")},
	{.kind = UI_BUTTON,
     .id = PT_CAPTION_MINIMISE,
     .width = 40,
     .state = offsetof(pt_caption_view, minimise),
     .command = UI_CMD_MINIMISE,
     .text = DD_STR("_")},
	{.kind = UI_BUTTON,
     .id = PT_CAPTION_MAXIMISE,
     .width = 40,
     .state = offsetof(pt_caption_view, maximise),
     .command = UI_CMD_MAXIMISE,
     .text = DD_STR("[]")},
	{.kind = UI_BUTTON,
     .id = PT_CAPTION_CLOSE,
     .width = 40,
     .state = offsetof(pt_caption_view, close),
     .command = UI_CMD_CLOSE,
     .text = DD_STR("X")},
};

static const ui_slot pt_caption_slots[] = {{.slot = PT_SLOT_CAPTION, .dock = UI_TOP},
                                           {.slot = PT_SLOT, .dock = UI_FILL}};

static uint32_t pt_caption_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	pt_fixture* f = (pt_fixture*)app;
	(void)view;
	if (e->type == UI_Q_CLOSE)
	{
		ui_reply_bool(reply, f->may_close);
		return UI_ANSWERED;
	}
	return UI_DEFAULT;
}

dd_status pt_open_caption(pt_fixture* f, uint64_t key, uint32_t flags, ld_size size)
{
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("A caption");
	desc.size = size;
	desc.min_size.width = 64;
	desc.min_size.height = 64;
	desc.flags = flags | PF_WINDOW_DRAWN_CAPTION | PF_WINDOW_OFFSCREEN;
	dd_status status = pf_window_open(key, &desc);
	if (status != DD_OK)
	{
		return status;
	}
	ui_window* w = pf_window_ui(key);
	pt_caption_view* c = f->caption;
	memset(c, 0, sizeof *c);
	c->view.def = pt_caption_defs;
	c->view.count = (uint32_t)(sizeof pt_caption_defs / sizeof pt_caption_defs[0]);
	c->view.size = (uint32_t)sizeof *c;
	c->view.name = dd_string_cstr("caption");
	ui_window_set_slots(w, (ui_slot_list){pt_caption_slots, sizeof pt_caption_slots / sizeof pt_caption_slots[0]});
	status = ui_window_set_view(w, PT_SLOT_CAPTION, &c->view, pt_caption_fn, f);
	if (status == DD_OK)
	{
		pt_view* v = view_new(f, key);
		status = v != NULL ? ui_window_set_view(w, PT_SLOT, &v->view, pt_view_fn, f) : DD_LIMIT;
	}
	if (status == DD_OK && !pt_wait_frames(f, key, 1))
	{
		status = DD_TIMEOUT;
	}
	return status;
}

bool pt_caption_centre(pt_fixture* f, uint32_t id, ld_point* out)
{
	pt_caption_view* c = f->caption;
	const ui_control* control = (const ui_control*)ui_state(&c->view, id);
	if (control == NULL || control->bounds.width <= 0.0f || control->bounds.height <= 0.0f)
	{
		return false;
	}
	const float scale = c->view.scale > 0.0f ? c->view.scale : 1.0f;
	out->x = (int32_t)((c->view.bounds.x + control->bounds.x + control->bounds.width * 0.5f) * scale);
	out->y = (int32_t)((c->view.bounds.y + control->bounds.y + control->bounds.height * 0.5f) * scale);
	return true;
}

dd_status pt_reshow(pt_fixture* f, uint64_t key)
{
	ui_window* w = pf_window_ui(key);
	pt_view* v = pt_view_of(f, key);
	if (w == NULL || v == NULL)
	{
		return DD_NOT_FOUND;
	}
	const dd_status emptied = ui_window_set_view(w, PT_SLOT, NULL, NULL, NULL);
	if (emptied != DD_OK)
	{
		return emptied;
	}
	v->used = true;
	v->window = key;
	return ui_window_set_view(w, PT_SLOT, &v->view, pt_view_fn, f);
}

pt_view* pt_show_dialog(pt_fixture* f, uint64_t key, uint32_t flags)
{
	ui_window* w = pf_window_ui(key);
	if (w == NULL)
	{
		return NULL;
	}
	pt_view* v = view_new(f, key);
	if (v == NULL)
	{
		return NULL;
	}
	v->view.name = dd_string_cstr("dialog");
	ui_dialog_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("A dialog");
	desc.size.width = 240.0f;
	desc.size.height = 160.0f;
	desc.flags = flags;
	if (ui_dialog_show(w, &v->view, pt_view_fn, f, &desc) != DD_OK)
	{
		v->used = false;
		return NULL;
	}
	return v;
}

static pf_window_desc plain_desc(uint32_t flags, ld_size size)
{
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("platform test");
	desc.size = size;
	desc.flags = flags | PF_WINDOW_OFFSCREEN;
	/* A test asks for the size it means: an application window's least is 640 by 320 unless the description names
	   one. */
	desc.min_size.width = 64;
	desc.min_size.height = 64;
	return desc;
}

dd_status pt_open_desc(pt_fixture* f, uint64_t key, const pf_window_desc* desc)
{
	pf_window_desc d = *desc;
	d.flags |= PF_WINDOW_OFFSCREEN;
	dd_status status = pf_window_open(key, &d);
	if (status == DD_OK)
	{
		status = show_view(f, key);
	}
	return status;
}

dd_status pt_open(pt_fixture* f, uint64_t key, uint32_t flags, ld_size size)
{
	const pf_window_desc desc = plain_desc(flags, size);
	dd_status status = pt_open_desc(f, key, &desc);
	if (status == DD_OK && (flags & PF_WINDOW_HIDDEN) == 0 && !pt_wait_frames(f, key, 1))
	{
		status = DD_TIMEOUT;
	}
	return status;
}

dd_status pt_open_canvas(pt_fixture* f, uint64_t key, uint32_t flags, ld_size size)
{
	const pf_window_desc desc = plain_desc(flags, size);
	dd_status status = pf_window_open(key, &desc);
	if (status == DD_OK)
	{
		status = show_canvas(f, key);
	}
	if (status == DD_OK && (flags & PF_WINDOW_HIDDEN) == 0 && !pt_wait_frames(f, key, 1))
	{
		status = DD_TIMEOUT;
	}
	return status;
}

/* ---- What was heard --------------------------------------------------------------------------------------------- */

uint32_t pt_count(const pt_fixture* f, uint16_t type)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < f->heard_count; ++i)
	{
		if (f->heard[i].type == type)
		{
			++n;
		}
	}
	return n;
}

uint32_t pt_count_id(const pt_fixture* f, uint16_t type, uint32_t id)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < f->heard_count; ++i)
	{
		if (f->heard[i].type == type && f->heard[i].id == id)
		{
			++n;
		}
	}
	return n;
}

const pt_heard* pt_last(const pt_fixture* f, uint16_t type)
{
	for (uint32_t i = f->heard_count; i > 0; --i)
	{
		if (f->heard[i - 1].type == type)
		{
			return &f->heard[i - 1];
		}
	}
	return NULL;
}

void pt_forget(pt_fixture* f)
{
	f->heard_count = 0;
	f->heard_dropped = 0;
}

bool pt_centre(pt_fixture* f, uint64_t key, uint32_t id, ld_point* out)
{
	pt_view* v = pt_view_of(f, key);
	if (v == NULL)
	{
		return false;
	}
	const ui_control* c = (const ui_control*)ui_state(&v->view, id);
	if (c == NULL || c->bounds.width <= 0.0f || c->bounds.height <= 0.0f)
	{
		return false;
	}
	const float scale = v->view.scale > 0.0f ? v->view.scale : 1.0f;
	out->x = (int32_t)((v->view.bounds.x + c->bounds.x + c->bounds.width * 0.5f) * scale);
	out->y = (int32_t)((v->view.bounds.y + c->bounds.y + c->bounds.height * 0.5f) * scale);
	return true;
}

/* ---- Input ------------------------------------------------------------------------------------------------------ */

uint32_t pt_input(uint64_t key, const pf_input* in)
{
	uint32_t result = 0;
	return pf_window_input(key, in, &result) == DD_OK ? result : 0u;
}

static pf_input pointer_input(uint8_t kind, ld_point at, uint8_t button)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = kind;
	in.at = at;
	in.button = button;
	in.pointer = PF_POINTER_MOUSE;
	return in;
}

uint32_t pt_move(uint64_t key, ld_point at)
{
	const pf_input in = pointer_input(PF_IN_POINTER_MOVE, at, 0);
	return pt_input(key, &in);
}

uint32_t pt_press(uint64_t key, ld_point at, uint8_t button)
{
	pf_input in = pointer_input(PF_IN_POINTER_DOWN, at, button);
	in.clicks = 1;
	return pt_input(key, &in);
}

uint32_t pt_release(uint64_t key, ld_point at, uint8_t button)
{
	const pf_input in = pointer_input(PF_IN_POINTER_UP, at, button);
	return pt_input(key, &in);
}

void pt_click_at(uint64_t key, ld_point at)
{
	(void)pt_move(key, at);
	(void)pt_press(key, at, PF_BUTTON_LEFT);
	(void)pt_release(key, at, PF_BUTTON_LEFT);
}

bool pt_click(pt_fixture* f, uint64_t key, uint32_t id)
{
	ld_point at;
	if (!pt_centre(f, key, id, &at))
	{
		return false;
	}
	pt_click_at(key, at);
	return true;
}

uint32_t pt_key(uint64_t key, uint16_t code, bool down, uint16_t mods)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = down ? (uint8_t)PF_IN_KEY_DOWN : (uint8_t)PF_IN_KEY_UP;
	in.key = code;
	in.mods = mods;
	return pt_input(key, &in);
}

uint32_t pt_text(uint64_t key, const char* utf8)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = PF_IN_TEXT;
	in.text = dd_string_cstr(utf8);
	return pt_input(key, &in);
}

uint32_t pt_wheel(uint64_t key, ld_point at, int32_t dy)
{
	pf_input in = pointer_input(PF_IN_WHEEL, at, 0);
	in.dy = dy;
	return pt_input(key, &in);
}

uint32_t pt_focus(uint64_t key, bool gained)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = PF_IN_FOCUS;
	in.button = gained ? 1u : 0u;
	return pt_input(key, &in);
}

/* ---- Text and files --------------------------------------------------------------------------------------------- */

bool pt_is(dd_string text, const char* s)
{
	const size_t n = strlen(s);
	return text.len == n && (n == 0 || memcmp(text.p, s, n) == 0);
}

bool pt_bytes_hold(dd_view_u8 bytes, const char* s)
{
	return pt_bytes_count(bytes, s) != 0;
}

bool pt_holds(dd_string text, const char* s)
{
	return pt_bytes_hold(dd_view_u8_make(text.p, text.len), s);
}

size_t pt_bytes_count(dd_view_u8 bytes, const char* s)
{
	const size_t n = strlen(s);
	size_t count = 0;
	if (n == 0 || bytes.len < n)
	{
		return 0;
	}
	for (size_t i = 0; i + n <= bytes.len; ++i)
	{
		if (memcmp(bytes.p + i, s, n) == 0)
		{
			++count;
		}
	}
	return count;
}

dd_view_u8 pt_file_read(dd_string path, dd_slice_u8 storage)
{
	size_t size = 0;
	if (sys_file_read_all(path, storage, &size, NULL) != DD_OK)
	{
		return dd_view_u8_make(NULL, 0);
	}
	return dd_view_u8_make(storage.p, size);
}

bool pt_file_exists(dd_string path)
{
	sys_file_info info;
	return path.len != 0 && sys_path_info(path, &info, NULL) == DD_OK;
}

void pt_file_remove(dd_string path)
{
	if (path.len == 0)
	{
		return;
	}
	if (sys_path_delete(path, NULL) != DD_OK)
	{
		(void)sys_dir_remove(path, NULL);
	}
}

dd_string pt_unique_name(const char* what, dd_slice_u8 storage)
{
	static uint32_t counter;
	++counter;
	const int n = snprintf((char*)storage.p, storage.len, "LD_PF_%s_%u_%u", what, (unsigned)sys_process_id(),
	                       (unsigned)counter);
	return n > 0 && (size_t)n < storage.len ? dd_string_make(storage.p, (size_t)n) : dd_string_make(NULL, 0);
}

static void copy_cstr(const pt_chars out, dd_string s)
{
	const size_t n = s.len < out.len - 1 ? s.len : out.len - 1;
	if (n != 0)
	{
		memcpy(out.p, s.p, n);
	}
	out.p[n] = '\0';
}

void pt_app_files_init(pt_app_files* a, dd_string name)
{
	memset(a, 0, sizeof *a);
	copy_cstr(pt_chars_make(a->name, sizeof a->name), name);
}

void pt_app_files_note(pt_app_files* a)
{
	sys_log* log = pf_log();
	if (log != NULL)
	{
		if (a->log[0] == '\0')
		{
			copy_cstr(pt_chars_make(a->log, sizeof a->log), sys_log_path(log));
		}
		if (a->previous[0] == '\0')
		{
			copy_cstr(pt_chars_make(a->previous, sizeof a->previous), sys_log_previous_path(log));
		}
	}
	uint8_t storage[1024];
	dd_string folder;
	if (a->folder[0] == '\0' && pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), &folder) == DD_OK)
	{
		copy_cstr(pt_chars_make(a->folder, sizeof a->folder), folder);
		uint8_t stem_storage[256];
		dd_string stem;
		if (sys_app_stem(dd_string_cstr(a->name), dd_slice_u8_make(stem_storage, sizeof stem_storage), &stem) == DD_OK)
		{
			const int n = snprintf(a->settings, sizeof a->settings, "%s/%.*s.ini", a->folder, (int)stem.len,
			                       (const char*)stem.p);
			/* A path cut short names some other file: none is better. */
			if (n < 0 || (size_t)n >= sizeof a->settings)
			{
				a->settings[0] = '\0';
			}
		}
	}
}

void pt_app_files_remove(pt_app_files* a)
{
	pt_file_remove(dd_string_cstr(a->log));
	pt_file_remove(dd_string_cstr(a->previous));
	pt_file_remove(dd_string_cstr(a->settings));
	/* The settings' lock file outlives every run, and would keep the folder. */
	if (a->settings[0] != '\0')
	{
		char lock[sizeof a->settings + sizeof ".lock"];
		(void)snprintf(lock, sizeof lock, "%s.lock", a->settings);
		pt_file_remove(dd_string_cstr(lock));
	}
	/* The folder goes only where the runs left it empty: a person's own data folder of the name is never touched. */
	if (a->folder[0] != '\0')
	{
		(void)sys_dir_remove(dd_string_cstr(a->folder), NULL);
	}
}

bool pt_is_log_line(dd_string line, const char* context, const char* message)
{
	/* "<thread> <ms> <context, in a column of 32> <message>": the thread and the milliseconds, eight digits each. */
	const size_t context_len = strlen(context);
	const size_t message_len = strlen(message);
	if (line.len < 18 + context_len + message_len)
	{
		return false;
	}
	for (size_t i = 0; i < 8; ++i)
	{
		const uint8_t c = line.p[i];
		const uint8_t m = line.p[9 + i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == ' ') ||
		    !(m >= '0' && m <= '9'))
		{
			return false;
		}
	}
	const dd_string rest = dd_string_make(line.p + 18, line.len - 18);
	if (rest.len < context_len || memcmp(rest.p, context, context_len) != 0)
	{
		return false;
	}
	const size_t tail = line.len - message_len;
	return memcmp(line.p + tail, message, message_len) == 0;
}

size_t pt_log_lines(dd_view_u8 text, const char* context, const char* message)
{
	size_t count = 0;
	size_t start = 0;
	for (size_t i = 0; i <= text.len; ++i)
	{
		if (i == text.len || text.p[i] == '\n')
		{
			size_t end = i;
			if (end > start && text.p[end - 1] == '\r')
			{
				--end;
			}
			if (end > start && pt_is_log_line(dd_string_make(text.p + start, end - start), context, message))
			{
				++count;
			}
			start = i + 1;
		}
	}
	return count;
}

bool pt_opted_in(const char* variable)
{
	uint8_t storage[16];
	dd_string value = dd_string_make(NULL, 0);
	size_t needed = 0;
	const dd_status status = sys_env_get(dd_string_cstr(variable), dd_slice_u8_make(storage, sizeof storage), &value,
	                                     &needed, NULL);
	/* Any value but the empty one asks, 0 among them: a value too long for storage is one. */
	if (status == DD_TOO_SMALL)
	{
		return true;
	}
	return status == DD_OK && value.len != 0;
}

dd_string pt_program(dd_slice_u8 storage)
{
	dd_string path;
	if (storage.len == 0 || sys_executable_path(dd_slice_u8_make(storage.p, storage.len - 1), &path, NULL) != DD_OK)
	{
		return dd_string_make(NULL, 0);
	}
	storage.p[path.len] = 0;
	return path;
}
