// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: two kinds that show pixels made elsewhere. UI_VIDEO shows a video's frame, a texture the host provides by
// handle - a decoder's surface, replaced in place frame by frame - fitted to its bounds with its pixels' shape kept;
// its transport is the application's other controls, and a press or a double click on it is the view's to act on.
// UI_FRAMEBUFFER shows pixels bound to it, the application's - an emulator's screen, low-ban's panes - uploaded
// through the host when their generation moves, fitted, by whole multiples where an emulator wants them.

#include "ui_internal.h"

#include <math.h>

/* ---- What they share ------------------------------------------------------------------------------------------ */

/* A picture of shown pixels fitted into box, in the layer's pixels (UI_FIT_*). Whole multiples are of the screen's
   pixels, so that every pixel of an emulator's screen is the same size; a picture larger than box at one is fitted. */
static ld_rect video_fit(ld_sizef shown, ld_rect box, uint32_t fit)
{
	const float box_width = (float)(box.right - box.left);
	const float box_height = (float)(box.bottom - box.top);
	float scale;
	float width;
	float height;
	ld_rect r;
	memset(&r, 0, sizeof r);
	if (shown.width <= 0.0f || shown.height <= 0.0f || box_width <= 0.0f || box_height <= 0.0f)
	{
		return r;
	}
	scale = ui_minf(box_width / shown.width, box_height / shown.height);
	switch (fit)
	{
	case UI_FIT_STRETCH: return box;
	case UI_FIT_COVER: scale = ui_maxf(box_width / shown.width, box_height / shown.height); break;
	case UI_FIT_INTEGER: scale = floorf(scale) >= 1.0f ? floorf(scale) : scale; break;
	case UI_FIT_CONTAIN:
	default: break;
	}
	width = shown.width * scale;
	height = shown.height * scale;
	r.left = box.left + (int32_t)floorf((box_width - width) * 0.5f);
	r.top = box.top + (int32_t)floorf((box_height - height) * 0.5f);
	r.right = r.left + (int32_t)floorf(width + 0.5f);
	r.bottom = r.top + (int32_t)floorf(height + 0.5f);
	return r;
}

/* Pixels of size shown as a pixel of aspect, width over height, has them: the width scaled. */
static ld_sizef video_shown(int32_t width, int32_t height, float aspect)
{
	if (width <= 0 || height <= 0)
	{
		return ui_sizef(0.0f, 0.0f);
	}
	return ui_sizef((float)width * (aspect > 0.0f ? aspect : 1.0f), (float)height);
}

/* As large as the picture at a pixel to a pixel, within what it is given, its shape kept. */
static ld_sizef video_measure_size(const ui_ctx* c, ld_sizef shown, ld_sizef avail)
{
	const float scale = c->scale > 0.0f ? c->scale : 1.0f;
	ld_sizef want = ui_sizef(shown.width / scale, shown.height / scale);
	if (want.width > avail.width && want.width > 0.0f)
	{
		want.height *= avail.width / want.width;
		want.width = avail.width;
	}
	if (want.height > avail.height && want.height > 0.0f)
	{
		want.width *= avail.height / want.height;
		want.height = avail.height;
	}
	return want;
}

/* Point where the picture is drawn a pixel to a pixel; else bilinear, or point where smoothing is not wanted. */
static draw_sampler video_sampler(ld_rect dst, ld_sizef shown, bool smooth)
{
	const float width = (float)(dst.right - dst.left);
	const float height = (float)(dst.bottom - dst.top);
	if (!smooth || (fabsf(width - shown.width) < 0.5f && fabsf(height - shown.height) < 0.5f))
	{
		return DRAW_SAMPLER_POINT;
	}
	return DRAW_SAMPLER_BILINEAR;
}

/* A press on it, released over it, is UI_EV_PRESS; a double click UI_EV_OPEN: the view's to act on - play or pause,
   full screen. */
static bool video_pointer(ui_input_ctx* ic, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return false;
		}
		if ((ui_ctx_control(c)->flags & (uint32_t)UI_FOCUSABLE) != 0)
		{
			ui_input_focus(ic);
		}
		if (in->clicks >= 2)
		{
			(void)ui_emit(ic, (uint16_t)UI_EV_OPEN, 0);
			return true;
		}
		ui_input_capture(ic);
		return true;
	case UI_IN_POINTER_UP:
		if (!ui_input_captured(ic))
		{
			return false;
		}
		ui_input_release(ic);
		if (ui_ctx_contains(c, in->at))
		{
			(void)ui_emit(ic, (uint16_t)UI_EV_PRESS, 0);
		}
		return true;
	case UI_IN_KEY_DOWN:
		if (!ui_key_plain(in) || (in->key != (uint16_t)UI_KEY_ENTER && in->key != (uint16_t)UI_KEY_SPACE) ||
		    (in->mods & (uint16_t)UI_MOD_REPEAT) != 0)
		{
			return false;
		}
		(void)ui_emit(ic, (uint16_t)UI_EV_PRESS, 0);
		return true;
	default: return false;
	}
}

static dd_status video_act_common(ui_input_ctx* ic, const ui_action* action)
{
	switch (action->kind)
	{
	case UI_DO_PRESS: (void)ui_emit(ic, (uint16_t)UI_EV_PRESS, 0); return DD_OK;
	case UI_DO_OPEN: (void)ui_emit(ic, (uint16_t)UI_EV_OPEN, 0); return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

/* ---- UI_VIDEO ------------------------------------------------------------------------------------------------- */

static void video_settle(ui_video_state* v)
{
	const bool pending = v->frame.generation == 0 || v->size.width <= 0 || v->size.height <= 0;
	v->pending = (uint8_t)(pending ? 1 : 0);
}

static void video_init(ui_ctx* c, const ui_def* d, void* state)
{
	(void)c;
	(void)d;
	video_settle((ui_video_state*)state);
}

/* A frame was shown - a new texture, or the same one's pixels replaced in place - or its size or fit changed. */
static void video_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_video_state* v = state;
	const bool was_pending = v->pending != 0;
	(void)d;
	v->frames += 1;
	video_settle(v);
	if (was_pending != (v->pending != 0))
	{
		ui_ctx_relayout(c);
	}
	ui_ctx_dirty(c);
}

static void video_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	const ui_video_state* v = state;
	(void)d;
	*out = video_measure_size(ui_layout_base(l), video_shown(v->size.width, v->size.height, v->aspect), avail);
}

static void video_paint(ui_paint* p, const ui_def* d, void* state)
{
	const ui_video_state* v = state;
	const ld_sizef shown = video_shown(v->size.width, v->size.height, v->aspect);
	ld_rect dst;
	ld_rect whole;
	(void)d;
	/* The frame's pixels change under one texture: its count is what tells the damage so. */
	ui_paint_salt(p, v->frames);
	if (v->frame.generation == 0 || shown.width <= 0.0f)
	{
		return;
	}
	dst = video_fit(shown, ui_paint_bounds(p), v->fit);
	if (ld_rect_is_empty(dst))
	{
		return;
	}
	memset(&whole, 0, sizeof whole);
	draw_list_image(ui_paint_recorder(p), v->frame, dst, whole, 0, 1.0f, video_sampler(dst, shown, true));
	if (v->overlay)
	{
		ui_ctx* c = ui_paint_base(p);
		const ui_reply* answer = NULL;
		ui_event e = {0};
		e.type = (uint16_t)UI_EV_PAINT;
		e.in.paint = (ui_paint_event){.rec = ui_paint_recorder(p),
		                              .pixels = dst,
		                              .scale = c->scale,
		                              .now = c->now,
		                              .text = c->host != NULL ? c->host->text : NULL,
		                              .scratch = c->scratch};
		(void)ui_query(c, &e, &answer);
	}
}

static bool video_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	(void)d;
	(void)state;
	return video_pointer(ic, in);
}

static void video_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_video_state* v = state;
	(void)s;
	(void)d;
	node->actions |= (uint64_t)(UI_CAN_PRESS | UI_CAN_OPEN);
	node->value = (double)v->frames;
	if (v->frame.generation == 0)
	{
		node->state |= (uint64_t)UI_STATE_BUSY;
	}
}

static dd_status video_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	(void)d;
	(void)state;
	return video_act_common(ic, action);
}

static const ui_kind_ops video_ops = {
	.kind = (uint32_t)UI_VIDEO,
	.state_size = (uint32_t)sizeof(ui_video_state),
	.state_align = (uint32_t)_Alignof(ui_video_state),
	.flags = (uint32_t)(UI_KIND_STATE | UI_KIND_PRESS),
	.role = (uint32_t)UI_ROLE_VIDEO,
	.init = video_init,
	.update = video_update,
	.measure = video_measure,
	.paint = video_paint,
	.input = video_input,
	.snapshot = video_snapshot,
	.act = video_act,
};

const ui_kind_ops* ui_ops_video(void)
{
	return &video_ops;
}

/* ---- UI_FRAMEBUFFER ------------------------------------------------------------------------------------------- */

static bool framebuffer_has_pixels(const ui_framebuffer_state* f)
{
	return f->pixels.image.pixels != NULL && f->pixels.image.width > 0 && f->pixels.image.height > 0;
}

/* The key the host holds its texture by: the state's place, unique while the view shows. */
static uint64_t framebuffer_key(const ui_framebuffer_state* f)
{
	return (uint64_t)(uintptr_t)(const void*)f;
}

/* The pixels as a texture of the host's, uploaded again when their generation moves or they changed in place. */
static void framebuffer_upload(ui_ctx* c, ui_framebuffer_state* f)
{
	draw_texture_ref ref;
	if (!framebuffer_has_pixels(f) || (f->texture.generation != 0 && f->uploaded == f->pixels.generation) ||
	    c->host == NULL || c->host->texture_put == NULL)
	{
		return;
	}
	memset(&ref, 0, sizeof ref);
	if (c->host->texture_put(c->host->ctx, c->window, framebuffer_key(f), &f->pixels.image, &ref) != DD_OK)
	{
		return;
	}
	f->texture = ref;
	f->uploaded = f->pixels.generation;
	f->uploads += 1;
}

static void framebuffer_drop(ui_ctx* c, ui_framebuffer_state* f)
{
	if (f->texture.generation != 0 && c->host != NULL && c->host->texture_drop != NULL)
	{
		c->host->texture_drop(c->host->ctx, c->window, framebuffer_key(f));
	}
	memset(&f->texture, 0, sizeof f->texture);
	f->uploaded = 0;
}

static ld_sizef framebuffer_shown(const ui_framebuffer_state* f)
{
	if (!framebuffer_has_pixels(f))
	{
		return ui_sizef(0.0f, 0.0f);
	}
	return video_shown(f->pixels.image.width, f->pixels.image.height, f->pixels.aspect);
}

static void framebuffer_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_framebuffer_state* f = state;
	(void)c;
	(void)d;
	/* A view shown anew has nothing of the host's: its pixels are uploaded at its first frame. */
	memset(&f->texture, 0, sizeof f->texture);
	f->uploaded = 0;
}

static void framebuffer_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void framebuffer_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	(void)d;
	*out = video_measure_size(ui_layout_base(l), framebuffer_shown((const ui_framebuffer_state*)state), avail);
}

static void framebuffer_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_framebuffer_state* f = state;
	const ld_sizef shown = framebuffer_shown(f);
	ld_rect dst;
	ld_rect whole;
	(void)d;
	framebuffer_upload(ui_paint_base(p), f);
	/* The host replaces a texture's pixels in place under one ref: the uploads are what tell the damage so. */
	ui_paint_salt(p, f->uploads);
	if (f->texture.generation == 0 || shown.width <= 0.0f)
	{
		return;
	}
	dst = video_fit(shown, ui_paint_bounds(p), f->fit);
	if (ld_rect_is_empty(dst))
	{
		return;
	}
	memset(&whole, 0, sizeof whole);
	draw_list_image(ui_paint_recorder(p), f->texture, dst, whole, 0, 1.0f, video_sampler(dst, shown, f->smooth != 0));
}

static bool framebuffer_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	(void)d;
	(void)state;
	return video_pointer(ic, in);
}

static dd_status framebuffer_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_framebuffer_state* f = state;
	(void)d;
	switch (bound->kind)
	{
	case UI_BOUND_NONE:
		framebuffer_drop(c, f);
		memset(&f->pixels, 0, sizeof f->pixels);
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		return DD_OK;
	case UI_BOUND_PIXELS:
		if (bound->as.pixels.image.pixels == NULL || bound->as.pixels.image.width <= 0 ||
		    bound->as.pixels.image.height <= 0 || dd_pixel_is_planar(bound->as.pixels.image.format))
		{
			return DD_INVALID_ARGUMENT;
		}
		f->pixels = bound->as.pixels;
		f->uploaded = f->pixels.generation + 1u;
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		return DD_OK;
	case UI_BOUND_RECORDS:
	case UI_BOUND_TEXT:
	case UI_BOUND_DOCUMENT:
	case UI_BOUND_DIFF:
	case UI_BOUND_BYTES:
	case UI_BOUND_CELLS:
	case UI_BOUND_FORM: return DD_INVALID_ARGUMENT;
	}
	return DD_INVALID_ARGUMENT;
}

/* The pixels changed in place without a new generation: uploaded again at the next frame. */
static void framebuffer_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_framebuffer_state* f = state;
	(void)d;
	(void)key;
	if (framebuffer_has_pixels(f))
	{
		f->uploaded = f->pixels.generation + 1u;
	}
	ui_ctx_dirty(c);
}

static void framebuffer_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_framebuffer_state* f = state;
	(void)s;
	(void)d;
	node->actions |= (uint64_t)(UI_CAN_PRESS | UI_CAN_OPEN);
	node->value = (double)f->pixels.generation;
}

static dd_status framebuffer_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	(void)d;
	(void)state;
	return video_act_common(ic, action);
}

static void framebuffer_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	framebuffer_drop(c, (ui_framebuffer_state*)state);
}

static const ui_kind_ops framebuffer_ops = {
	.kind = (uint32_t)UI_FRAMEBUFFER,
	.state_size = (uint32_t)sizeof(ui_framebuffer_state),
	.state_align = (uint32_t)_Alignof(ui_framebuffer_state),
	.flags = (uint32_t)(UI_KIND_STATE | UI_KIND_BINDS | UI_KIND_PRESS),
	.role = (uint32_t)UI_ROLE_IMAGE,
	.init = framebuffer_init,
	.update = framebuffer_update,
	.measure = framebuffer_measure,
	.paint = framebuffer_paint,
	.input = framebuffer_input,
	.bind = framebuffer_bind,
	.changed = framebuffer_changed,
	.snapshot = framebuffer_snapshot,
	.act = framebuffer_act,
	.close = framebuffer_close,
};

const ui_kind_ops* ui_ops_framebuffer(void)
{
	return &framebuffer_ops;
}
