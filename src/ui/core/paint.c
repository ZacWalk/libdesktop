// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: drawing - each dirty view recorded into its own layer, a control's commands under its own owner and a
// clip to its bounds; each control's and part's commands hashed and compared with the last frame's, so damage is what
// changed; transitions as data, through layers' opacity and transforms; the frame the platform presents; and the
// helpers the kinds draw with, in dips.

#include "core.h"
#include "../ui_frame.h"

ui_ctx* ui_paint_base(ui_paint* p)
{
	return &p->base;
}

/* ---- Units ---------------------------------------------------------------------------------------------------- */

static float scale_of(const ui_ctx* c)
{
	return c->scale > 0.0f ? c->scale : 1.0f;
}

static int32_t round_px(float v)
{
	if (!(v > -1.0e9f))
	{
		return -1000000000;
	}
	if (!(v < 1.0e9f))
	{
		return 1000000000;
	}
	return (int32_t)floorf(v + 0.5f);
}

float ui_px(const ui_ctx* c, float dips)
{
	return dips * scale_of(c);
}

ld_rect ui_px_rect(const ui_ctx* c, ld_rectf r)
{
	float s = scale_of(c);
	ld_rect o;
	o.left = round_px(r.x * s);
	o.top = round_px(r.y * s);
	o.right = round_px((r.x + r.width) * s);
	o.bottom = round_px((r.y + r.height) * s);
	return o;
}

ld_pointf ui_dips(const ui_ctx* c, ld_pointf pixels)
{
	float s = scale_of(c);
	return ui_pointf(pixels.x / s, pixels.y / s);
}

static ld_pointf px_point(const ui_ctx* c, ld_pointf p)
{
	float s = scale_of(c);
	return ui_pointf(p.x * s, p.y * s);
}

static bool rect_eq(ld_rect a, ld_rect b)
{
	return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

/* ---- Hashing commands ----------------------------------------------------------------------------------------- */

/* Values are mixed eight bytes at a time, two 32-bit fields to a step. */
static uint64_t mix_u32(uint64_t h, uint32_t v)
{
	return ui_core_mix(h, v);
}

static uint64_t mix_u64(uint64_t h, uint64_t v)
{
	return ui_core_mix(h, v);
}

static uint32_t f32_bits(float f)
{
	uint32_t bits;
	memcpy(&bits, &f, sizeof bits);
	return bits;
}

static uint64_t mix_pair(uint64_t h, uint32_t a, uint32_t b)
{
	return ui_core_mix(h, (uint64_t)a | ((uint64_t)b << 32));
}

static uint64_t mix_f32(uint64_t h, float f)
{
	return ui_core_mix(h, f32_bits(f));
}

static uint64_t mix_rect(uint64_t h, ld_rect r)
{
	h = mix_pair(h, (uint32_t)r.left, (uint32_t)r.top);
	return mix_pair(h, (uint32_t)r.right, (uint32_t)r.bottom);
}

static uint64_t mix_colour(uint64_t h, draw_color c)
{
	h = mix_pair(h, f32_bits(c.r), f32_bits(c.g));
	return mix_pair(h, f32_bits(c.b), f32_bits(c.a));
}

static uint64_t mix_point(uint64_t h, ld_pointf p)
{
	return mix_pair(h, f32_bits(p.x), f32_bits(p.y));
}

static uint64_t mix_texture(uint64_t h, draw_texture_ref t)
{
	return mix_u32(mix_u32(h, t.index), t.generation);
}

static uint64_t mix_points(uint64_t h, draw_pointf_view points)
{
	size_t i;
	h = mix_u32(h, (uint32_t)points.len);
	for (i = 0; i < points.len; ++i)
	{
		h = mix_point(h, points.p[i]);
	}
	return h;
}

static uint64_t mix_quad(uint64_t h, const draw_quad* q)
{
	if (q == NULL)
	{
		return mix_u32(h, 0);
	}
	return mix_point(mix_point(mix_point(mix_point(h, q->a), q->b), q->c), q->d);
}

static uint64_t mix_transform(uint64_t h, const draw_transform* t)
{
	size_t i;
	if (t == NULL)
	{
		return mix_u32(h, 0);
	}
	for (i = 0; i < (size_t)DRAW_TRANSFORM_CURVE_LEN; ++i)
	{
		h = mix_f32(h, t->curve[i]);
	}
	h = mix_f32(h, t->perspective_horizontal);
	h = mix_f32(h, t->perspective_vertical);
	h = mix_f32(h, t->saturation);
	h = mix_f32(h, t->vibrance);
	h = mix_f32(h, t->red_gain);
	h = mix_f32(h, t->green_gain);
	h = mix_f32(h, t->blue_gain);
	h = mix_u32(h, t->has_perspective ? 1u : 0u);
	return mix_u32(h, t->has_color_changes ? 1u : 0u);
}

static uint64_t mix_paint(uint64_t h, const draw_paint* p)
{
	h = mix_u32(h, (uint32_t)p->kind);
	h = mix_point(h, p->from);
	h = mix_point(h, p->to);
	h = mix_f32(h, p->radius);
	h = mix_colour(h, p->from_colour);
	return mix_colour(h, p->to_colour);
}

uint64_t ui_core_hash_span(uint64_t seed, const draw_list* list, draw_span span)
{
	uint64_t h = seed != 0 ? seed : UINT64_C(0xCBF29CE484222325);
	draw_cmd_view cmds = draw_list_commands(list);
	uint32_t i;
	for (i = 0; i < span.count; ++i)
	{
		size_t at = (size_t)span.first + i;
		const draw_cmd* cmd;
		if (at >= cmds.len)
		{
			break;
		}
		cmd = &cmds.p[at];
		h = mix_pair(h, cmd->op, cmd->sampler);
		if (cmd->op < (uint8_t)DRAW_OP_CLEAR || cmd->op > (uint8_t)DRAW_OP_STROKE_ROUNDED_RECT)
		{
			continue;
		}
		/* Each op's values, never the indices into the list's side arrays, which move as other commands do. */
		switch ((draw_op)cmd->op)
		{
		case DRAW_OP_CLEAR:
		case DRAW_OP_FILL_RECT:
		case DRAW_OP_FILL_ROUNDED_RECT:
		case DRAW_OP_FILL_ELLIPSE:
		case DRAW_OP_BAR_SHADOW:
		case DRAW_OP_BAR_FACE:
			h = mix_rect(h, cmd->p.rect.rect);
			h = mix_colour(h, cmd->p.rect.colour);
			h = mix_u32(h, (uint32_t)cmd->p.rect.radius);
			break;
		case DRAW_OP_FILL_RECT_GRADIENT:
			h = mix_rect(h, cmd->p.gradient.rect);
			h = mix_colour(h, cmd->p.gradient.centre);
			h = mix_colour(h, cmd->p.gradient.corner);
			break;
		case DRAW_OP_FILL_BORDER:
			h = mix_rect(h, cmd->p.border.inside);
			h = mix_rect(h, cmd->p.border.outside);
			h = mix_colour(h, cmd->p.border.inner);
			h = mix_colour(h, cmd->p.border.outer);
			break;
		case DRAW_OP_FILL_SHADOW:
			h = mix_rect(h, cmd->p.shadow.rect);
			h = mix_u32(h, (uint32_t)cmd->p.shadow.width);
			h = mix_f32(h, cmd->p.shadow.alpha);
			break;
		case DRAW_OP_ELLIPSE:
			h = mix_rect(h, cmd->p.stroke.rect);
			h = mix_colour(h, cmd->p.stroke.colour);
			h = mix_f32(h, cmd->p.stroke.width);
			break;
		case DRAW_OP_FILL_TRIANGLE:
			h = mix_point(h, cmd->p.triangle.a);
			h = mix_point(h, cmd->p.triangle.b);
			h = mix_point(h, cmd->p.triangle.c);
			h = mix_colour(h, cmd->p.triangle.colour);
			break;
		case DRAW_OP_LINE:
			h = mix_point(h, cmd->p.line.a);
			h = mix_point(h, cmd->p.line.b);
			h = mix_colour(h, cmd->p.line.colour);
			h = mix_f32(h, cmd->p.line.width);
			break;
		case DRAW_OP_POLYLINE:
			h = mix_colour(h, cmd->p.polyline.colour);
			h = mix_f32(h, cmd->p.polyline.width);
			h = mix_points(h, draw_list_points(list, cmd));
			break;
		case DRAW_OP_POLYGON:
		{
			const draw_polygon_style* style = draw_list_polygon_style(list, cmd);
			if (style != NULL)
			{
				h = mix_paint(h, &style->fill);
				h = mix_colour(h, style->border);
				h = mix_f32(h, style->border_width);
				h = mix_u32(h, style->crisp ? 1u : 0u);
			}
			h = mix_points(h, draw_list_points(list, cmd));
			break;
		}
		case DRAW_OP_TEXT:
		{
			const draw_text_layout* layout = draw_list_layout(list, cmd);
			draw_highlight_view highlights = draw_list_highlights(list, cmd);
			size_t k;
			h = mix_u64(h, layout != NULL ? layout->hash : 0);
			h = mix_u32(h, (uint32_t)cmd->p.text.origin.x);
			h = mix_u32(h, (uint32_t)cmd->p.text.origin.y);
			h = mix_colour(h, cmd->p.text.colour);
			h = mix_u32(h, (uint32_t)highlights.len);
			for (k = 0; k < highlights.len; ++k)
			{
				h = mix_u32(h, highlights.p[k].offset);
				h = mix_u32(h, highlights.p[k].length);
				h = mix_colour(h, highlights.p[k].colour);
			}
			break;
		}
		case DRAW_OP_IMAGE:
			h = mix_texture(h, cmd->p.image.texture);
			h = mix_rect(h, cmd->p.image.dst);
			h = mix_rect(h, cmd->p.image.src);
			h = mix_u32(h, (uint32_t)cmd->p.image.radius);
			h = mix_f32(h, cmd->p.image.alpha);
			break;
		case DRAW_OP_IMAGE_QUAD:
			h = mix_texture(h, cmd->p.quad.texture);
			h = mix_rect(h, cmd->p.quad.src);
			h = mix_f32(h, cmd->p.quad.alpha);
			h = mix_quad(h, draw_list_quad(list, cmd));
			break;
		case DRAW_OP_IMAGE_GRADED:
			h = mix_texture(h, cmd->p.quad.texture);
			h = mix_rect(h, cmd->p.quad.src);
			h = mix_f32(h, cmd->p.quad.alpha);
			h = mix_quad(h, draw_list_quad(list, cmd));
			h = mix_transform(h, draw_list_transform(list, cmd));
			break;
		case DRAW_OP_PANORAMA:
		{
			const draw_panorama_params* camera = draw_list_panorama_params(list, cmd);
			h = mix_texture(h, cmd->p.panorama.texture);
			h = mix_rect(h, cmd->p.panorama.dst);
			h = mix_f32(h, camera->yaw);
			h = mix_f32(h, camera->pitch);
			h = mix_f32(h, camera->tan_half_fov);
			h = mix_f32(h, camera->aspect);
			h = mix_f32(h, camera->longitude_left);
			h = mix_f32(h, camera->u_scale);
			h = mix_f32(h, camera->latitude_top);
			h = mix_f32(h, camera->v_scale);
			h = mix_u32(h, camera->wraps ? 1u : 0u);
			h = mix_f32(h, cmd->p.panorama.alpha);
			break;
		}
		case DRAW_OP_CLIP_PUSH: h = mix_rect(h, cmd->p.clip.rect); break;
		case DRAW_OP_CLIP_POP: break;
		case DRAW_OP_LAYER_PUSH:
			h = mix_f32(h, cmd->p.layer.opacity);
			h = mix_f32(h, cmd->p.layer.transform.scale_x);
			h = mix_f32(h, cmd->p.layer.transform.scale_y);
			h = mix_f32(h, cmd->p.layer.transform.offset_x);
			h = mix_f32(h, cmd->p.layer.transform.offset_y);
			break;
		case DRAW_OP_LAYER_POP: break;
		case DRAW_OP_STROKE_ROUNDED_RECT:
			h = mix_rect(h, cmd->p.rounded.rect);
			h = mix_colour(h, cmd->p.rounded.colour);
			h = mix_u32(h, (uint32_t)cmd->p.rounded.radius);
			h = mix_f32(h, cmd->p.rounded.width);
			break;
		}
	}
	return h;
}

/* ---- Records of what a frame painted -------------------------------------------------------------------------- */

static uint32_t new_rec(ui_paint* p)
{
	ui_paint_rec* rec;
	if (p->failed)
	{
		return UINT32_MAX;
	}
	if (p->rec_count == p->rec_cap)
	{
		uint32_t cap = p->rec_cap < 64 ? 64 : p->rec_cap * 2;
		ui_paint_rec* grown = (ui_paint_rec*)dd_arena_grow(p->base.scratch, p->recs, (size_t)p->rec_cap * sizeof *grown,
		                                                   (size_t)cap * sizeof *grown, 8);
		if (grown == NULL)
		{
			p->failed = true;
			return UINT32_MAX;
		}
		p->recs = grown;
		p->rec_cap = cap;
	}
	rec = &p->recs[p->rec_count];
	memset(rec, 0, sizeof *rec);
	p->rec_count += 1;
	return p->rec_count - 1;
}

/* Commands that follow are rec's again. */
static void reopen(ui_paint* p, uint32_t rec)
{
	draw_list_owner(&p->rec, (uint64_t)rec + 1);
	p->current = rec;
}

static void at_row(ui_paint* p, uint32_t row, uint8_t* base, uint32_t element)
{
	ui_ctx* c = &p->base;
	c->row = row;
	c->base = base;
	c->base_size = c->view != NULL ? ui_core_block_at(c->view, base).len : 0;
	c->state = ui_core_state(base, &c->defs[row]);
	c->element = element;
}

static ld_rect slide_px_rect(const ui_paint* p, ld_rectf r)
{
	ld_rect px = ui_px_rect(&p->base, r);
	if (p->slide_offset.x != 0.0f || p->slide_offset.y != 0.0f)
	{
		int32_t dx = round_px(p->slide_offset.x);
		int32_t dy = round_px(p->slide_offset.y);
		px.left += dx;
		px.right += dx;
		px.top += dy;
		px.bottom += dy;
	}
	return px;
}

/* ---- Painting a view ------------------------------------------------------------------------------------------ */

static uint32_t paint_rows(ui_paint* p, uint32_t first, uint32_t child_count, uint8_t* base, uint32_t element);

/* The control at row, base and element of the view being drawn animates: the next tick visits it. */
static void animates(ui_paint* p, uint32_t row, const uint8_t* base, uint32_t element)
{
	ui_ctx* c = &p->base;
	if (c->view != NULL && c->defs == c->view->def)
	{
		ui_core_animate(p->w, c->view, row, base, element);
	}
	else if (p->w != NULL)
	{
		p->w->animating_over = true;
	}
}

static double duration_of(const ui_ctx* c, uint16_t ms)
{
	return (double)(ms != 0 ? ms : c->theme->metrics.transition) / 1000.0;
}

/* Where a control's transition has it now: its bounds, opacity and slide; false once it has ended. */
static bool transition(ui_paint* p, const ui_def* d, ui_control* control, ld_rectf* shown, float* opacity,
                       ld_pointf* slide)
{
	ui_ctx* c = &p->base;
	float t = ui_transition_at(c, control->start, duration_of(c, d->duration), (uint32_t)(d->motion & UI_CURVE_MASK));
	ld_rectf from = control->from;
	if (t >= 1.0f)
	{
		control->motion = 0;
		control->live &= (uint16_t)~UI_MOVING;
		return false;
	}
	if ((control->motion & UI_MOTION_MOVE) != 0)
	{
		shown->x = from.x + (shown->x - from.x) * t;
		shown->y = from.y + (shown->y - from.y) * t;
	}
	if ((control->motion & UI_MOTION_SIZE) != 0)
	{
		shown->width = from.width + (shown->width - from.width) * t;
		shown->height = from.height + (shown->height - from.height) * t;
	}
	if ((control->motion & UI_MOTION_FADE) != 0)
	{
		*opacity = t;
	}
	if ((control->motion & UI_MOTION_SLIDE) != 0)
	{
		float k = 1.0f - t;
		switch (d->dock)
		{
		case UI_TOP: *slide = ui_pointf(0.0f, -k * shown->height); break;
		case UI_LEFT: *slide = ui_pointf(-k * shown->width, 0.0f); break;
		case UI_RIGHT: *slide = ui_pointf(k * shown->width, 0.0f); break;
		default: *slide = ui_pointf(0.0f, k * ui_minf(shown->height, 24.0f)); break;
		}
	}
	control->live |= (uint16_t)UI_LIVE_WANT;
	ui_paint_want(p, c->now + 1.0 / 60.0);
	return true;
}

static void push_layer(ui_paint* p, float opacity, ld_pointf slide, bool* pushed, ld_pointf* saved_slide)
{
	draw_layer_transform t = draw_layer_identity();
	float s = scale_of(&p->base);
	*pushed = false;
	*saved_slide = p->slide_offset;
	if (p->layer >= (uint32_t)DRAW_LAYER_DEPTH - 1 || (opacity >= 1.0f && slide.x == 0.0f && slide.y == 0.0f))
	{
		return;
	}
	t.offset_x = slide.x * s;
	t.offset_y = slide.y * s;
	draw_list_layer_push(&p->rec, opacity, t, DRAW_SAMPLER_POINT);
	p->slide_offset.x += t.offset_x;
	p->slide_offset.y += t.offset_y;
	p->layer += 1;
	*pushed = true;
}

static void pop_layer(ui_paint* p, bool pushed, ld_pointf saved_slide)
{
	if (pushed)
	{
		draw_list_layer_pop(&p->rec);
		p->slide_offset = saved_slide;
		p->layer -= 1;
	}
}

/* A control hidden while its fade runs: drawn where it was, fading out. */
static void paint_fading_out(ui_paint* p, uint32_t row, uint8_t* base, uint32_t element, ui_control* control,
                             const ui_kind_ops* ops)
{
	ui_ctx* c = &p->base;
	const ui_def* d = &c->defs[row];
	float t = ui_transition_at(c, control->start, duration_of(c, d->duration), (uint32_t)(d->motion & UI_CURVE_MASK));
	ld_rectf saved = control->bounds;
	uint32_t rec;
	bool layer;
	ld_pointf saved_slide;
	bool clip;
	if (t >= 1.0f || control->from.width <= 0.0f || control->from.height <= 0.0f || ops == NULL || ops->paint == NULL)
	{
		control->motion = 0;
		control->live &= (uint16_t)~UI_MOVING;
		return;
	}
	rec = new_rec(p);
	if (rec == UINT32_MAX)
	{
		return;
	}
	p->recs[rec].control = control;
	p->recs[rec].row = row;
	p->recs[rec].element = element;
	p->recs[rec].pixels = slide_px_rect(p, control->from);
	p->control = rec;
	reopen(p, rec);
	push_layer(p, 1.0f - t, ui_pointf(0.0f, 0.0f), &layer, &saved_slide);
	control->bounds = control->from;
	clip = ui_paint_clip_push(p, control->from);
	at_row(p, row, base, element);
	ops->paint(p, d, control);
	reopen(p, rec);
	if (clip)
	{
		ui_paint_clip_pop(p);
	}
	pop_layer(p, layer, saved_slide);
	control->bounds = saved;
	control->live |= (uint16_t)(UI_LIVE_PAINTED | UI_LIVE_WANT);
	ui_paint_want(p, c->now + 1.0 / 60.0);
}

static void rail_line(ui_paint* p, bool horizontal, float middle, float start, float end)
{
	if (end <= start)
	{
		return;
	}
	ld_rect line = ui_px_rect(&p->base, horizontal ? ui_rectf(start, middle, end - start, 0.0f)
	                                               : ui_rectf(middle, start, 0.0f, end - start));
	if (horizontal)
	{
		line.bottom = line.top + 1;
	}
	else
	{
		line.right = line.left + 1;
	}
	draw_list_fill_rect(&p->rec, line, ui_color_draw(p->base.theme->divider));
}

void ui_core_paint_rail(ui_paint* p, ld_rectf bar, ld_rectf grip_area, bool horizontal, bool hot)
{
	const ui_theme* theme = p->base.theme;
	const float length = horizontal ? bar.width : bar.height;
	const float gap = ui_rail_gap(length);
	const float middle = horizontal ? bar.y + bar.height * 0.5f : bar.x + bar.width * 0.5f;
	const float extent = horizontal ? grip_area.width : grip_area.height;
	const float start = (horizontal ? bar.x : bar.y) + gap;
	const float end = (horizontal ? bar.x : bar.y) + extent - (extent < length ? gap * 0.5f : gap);
	if (bar.width <= 0.0f || bar.height <= 0.0f || end <= start)
	{
		return;
	}
	const float centre = (start + end) * 0.5f;
	const float step = ui_minf(6.0f, (end - start) * 0.25f);
	const float size = ui_minf(horizontal ? bar.height : bar.width, ui_minf(step * 0.8f, hot ? 4.5f : 3.0f));
	const int32_t half = ui_rail_half_width(&p->base, size);
	const int32_t axis = round_px(ui_px(&p->base, middle));
	rail_line(p, horizontal, middle, start, centre - 2.0f * step);
	rail_line(p, horizontal, middle, centre + 2.0f * step, end);
	for (int i = -1; i <= 1; ++i)
	{
		const int32_t at = round_px(ui_px(&p->base, centre + (float)i * step));
		const int32_t x = horizontal ? at : axis;
		const int32_t y = horizontal ? axis : at;
		const ld_rect dot = {x - half, y - half, x + half + 1, y + half + 1};
		draw_list_fill_rounded_rect(&p->rec, dot, half + 1,
		                            ui_color_draw(hot ? theme->scroll_thumb_hover : theme->scroll_thumb));
	}
}

static void paint_shared_slot_rail(ui_paint* p, const ui_slot_rt* slot)
{
	ld_rectf bar = slot->bar;
	ld_rectf grip = ui_core_slot_resize_bar(slot);
	bar.x -= slot->view->bounds.x;
	bar.y -= slot->view->bounds.y;
	grip.x = bar.x;
	grip.y = bar.y;
	ui_core_paint_rail(p, bar, grip, false, slot->bar_hot != 0 || slot->dragging != 0);
}

static uint32_t skip_def(const ui_def* defs, uint32_t count, uint32_t row)
{
	if (row >= count)
	{
		return count;
	}
	return defs[row].children == 0 ? row + 1 : ui_def_next(ui_def_list_make(defs, count), row);
}

static uint32_t paint_control(ui_paint* p, uint32_t row, uint8_t* base, uint32_t element, ui_control* control,
                              ui_kind kind)
{
	ui_ctx* c = &p->base;
	const ui_def* d = &c->defs[row];
	const ui_kind_ops* ops = ui_kind_ops_of(kind);
	ld_rectf shown = control->bounds;
	ld_rectf saved = control->bounds;
	float opacity = 1.0f;
	ld_pointf slide = {0.0f, 0.0f};
	ld_pointf saved_slide = p->slide_offset;
	bool layer = false;
	bool clip;
	uint32_t rec;
	uint32_t next = row + 1;
	if (control->motion != 0 && transition(p, d, control, &shown, &opacity, &slide))
	{
		animates(p, row, base, element);
	}
	if (shown.width <= 0.0f || shown.height <= 0.0f)
	{
		return skip_def(c->defs, c->count, row);
	}
	rec = new_rec(p);
	if (rec == UINT32_MAX)
	{
		return c->count;
	}
	p->recs[rec].control = control;
	p->recs[rec].row = row;
	p->recs[rec].element = element;
	p->control = rec;
	reopen(p, rec);
	push_layer(p, opacity, slide, &layer, &saved_slide);
	p->recs[rec].pixels = slide_px_rect(p, shown);
	control->bounds = shown;
	clip = ui_paint_clip_push(p, shown);
	if (ops != NULL && ops->paint != NULL)
	{
		at_row(p, row, base, element);
		ops->paint(p, d, control);
	}
	if (row == 0)
	{
		const ui_slot_rt* slot = ui_core_content_rail_slot(c->view);
		if (slot != NULL)
		{
			paint_shared_slot_rail(p, slot);
		}
	}
	reopen(p, rec);
	if (clip)
	{
		ui_paint_clip_pop(p);
	}
	control->bounds = saved;
	control->live |= (uint16_t)UI_LIVE_PAINTED;
	if (d->children != 0)
	{
		if (ui_core_choices(d))
		{
			next = skip_def(c->defs, c->count, row);
		}
		else
		{
			/* What it holds: clipped to its viewport where it scrolls or clips, its bars over it. */
			bool clips = kind == UI_SCROLL || (d->flags & UI_CLIP) != 0;
			ld_rectf inner = ui_rectf(shown.x + (float)(d->pad + d->pad_x), shown.y + (float)(d->pad + d->pad_y),
			                          ui_maxf(0.0f, shown.width - 2.0f * (float)(d->pad + d->pad_x)),
			                          ui_maxf(0.0f, shown.height - 2.0f * (float)(d->pad + d->pad_y)));
			const bool shared_rail = ui_core_scroll_split_rail(d);
			ld_rectf content = kind == UI_SCROLL ? inner : shown;
			if (shared_rail)
			{
				content.width = ui_maxf(0.0f, content.width - (float)c->theme->metrics.scroll_bar);
			}
			bool pushed = clips && ui_paint_clip_push(p, content);
			const ui_color backdrop = c->backdrop;
			if ((d->flags & UI_CHROME) != 0)
			{
				c->backdrop = c->theme->chrome;
			}
			else if ((d->flags & UI_PANEL) != 0)
			{
				c->backdrop = c->theme->panel;
			}
			if (kind == UI_REPEAT)
			{
				const ui_repeat_state* rs = (const ui_repeat_state*)(const void*)control;
				uint32_t capacity = ui_core_repeat_capacity(d);
				uint32_t n = rs->count < capacity ? rs->count : capacity;
				uint32_t e;
				if (n == 0)
				{
					next = skip_def(c->defs, c->count, row);
				}
				else
				{
					for (e = 0; e < n && !p->failed; ++e)
					{
						next = paint_rows(p, row + 1, d->children, ui_core_repeat_base(base, d, e), e + 1);
					}
				}
			}
			else
			{
				next = paint_rows(p, row + 1, d->children, base, element);
			}
			c->backdrop = backdrop;
			reopen(p, rec);
			if (pushed)
			{
				ui_paint_clip_pop(p);
			}
			if (kind == UI_SCROLL)
			{
				const ui_scroll_state* ss = (const ui_scroll_state*)(const void*)control;
				if (ui_paint_clip_push(p, shown))
				{
					at_row(p, row, base, element);
					const ld_rectf track_area = ui_core_scroll_track_area(d, shared_rail ? shown : inner);
					if (shared_rail && row == 0 && c->view->surface == 0)
					{
						for (uint32_t i = 0; i < c->window->slot_count; ++i)
						{
							const ui_slot_rt* slot = &c->window->slots[i];
							if (slot->view == c->view && ui_core_slot_scroll_rail(slot))
							{
								paint_shared_slot_rail(p, slot);
								break;
							}
						}
					}
					ui_scroller_paint(p, &ss->scroll, track_area);
					ui_paint_clip_pop(p);
				}
			}
		}
	}
	pop_layer(p, layer, saved_slide);
	return next;
}

static uint32_t paint_rows(ui_paint* p, uint32_t first, uint32_t child_count, uint8_t* base, uint32_t element)
{
	const ui_def* defs = p->base.defs;
	uint32_t count = p->base.count;
	uint32_t row = first;
	uint32_t done = 0;
	while (done < child_count && row < count && !p->failed)
	{
		const ui_def* d = &defs[row];
		ui_control* control = ui_core_control(base, d);
		ui_kind kind;
		if (!ui_kind_from_u16(d->kind, &kind))
		{
			row = skip_def(defs, count, row);
			done += 1;
			continue;
		}
		if (control == NULL)
		{
			if (d->children != 0 && !ui_core_choices(d))
			{
				row = paint_rows(p, row + 1, d->children, base, element);
			}
			else
			{
				row = skip_def(defs, count, row);
			}
			done += 1;
			continue;
		}
		if ((control->flags & UI_HIDDEN) != 0 || (control->live & UI_SHOWN) == 0)
		{
			if ((control->motion & UI_MOTION_FADE) != 0)
			{
				paint_fading_out(p, row, base, element, control, ui_kind_ops_of(kind));
			}
			else if (control->motion != 0)
			{
				/* Slide-only hidden controls do not fade out: clear motion so ticks stop immediately. */
				control->motion = 0;
				control->live &= (uint16_t)~UI_MOVING;
			}
			row = skip_def(defs, count, row);
			done += 1;
			continue;
		}
		row = paint_control(p, row, base, element, control, kind);
		done += 1;
	}
	return row;
}

/* A custom popup's content, which its owner's kind draws with its own context into the popup's layer. */
static void paint_custom(ui_paint* p, ui_popup_rt* pop)
{
	ui_window* w = p->w;
	ui_view* view = p->base.view;
	ui_view* owner = pop->owner_view;
	ui_control* box = &pop->builtin.as.tip.box.control;
	const ui_def* d;
	ui_kind kind;
	const ui_kind_ops* ops;
	uint8_t* base;
	void* state;
	ui_ctx saved = p->base;
	uint32_t rec;
	bool clip;
	if (owner == NULL || owner->window != w || pop->owner_row >= owner->count || box->bounds.width <= 0.0f ||
	    box->bounds.height <= 0.0f)
	{
		return;
	}
	d = &owner->def[pop->owner_row];
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		return;
	}
	ops = ui_kind_ops_of(kind);
	base = ui_core_base_of(owner, pop->owner_row, pop->owner_element);
	state = ui_core_state(base, d);
	if (ops == NULL || ops->popup_paint == NULL || state == NULL)
	{
		return;
	}
	rec = new_rec(p);
	if (rec == UINT32_MAX)
	{
		return;
	}
	p->recs[rec].control = box;
	p->recs[rec].pixels = slide_px_rect(p, box->bounds);
	p->control = rec;
	reopen(p, rec);
	clip = ui_paint_clip_push(p, box->bounds);
	ui_core_ctx(w, owner, pop->owner_row, ui_core_block_at(owner, base), pop->owner_element, &p->base);
	p->base.scratch = saved.scratch;
	p->base.scale = saved.scale;
	ops->popup_paint(p, d, state, ui_sizef(view->bounds.width, view->bounds.height));
	p->base = saved;
	reopen(p, rec);
	if (clip)
	{
		ui_paint_clip_pop(p);
	}
	box->live |= (uint16_t)UI_LIVE_PAINTED;
}

static void clear_painted(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 block, uint32_t element)
{
	uint8_t* base = block.p;
	ui_control* c = ui_core_control(base, &view->def[row]);
	(void)ctx;
	(void)element;
	if (c != NULL)
	{
		c->live &= (uint16_t)~UI_LIVE_PAINTED;
	}
}

typedef struct gone_walk
{
	ld_rect damage;
} gone_walk;

/* Measures damage of controls drawn last frame and absent this frame without mutating them (for atomic OOM). */
static void measure_gone(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 block, uint32_t element)
{
	uint8_t* base = block.p;
	gone_walk* g = (gone_walk*)ctx;
	const ui_control* c = ui_core_control(base, &view->def[row]);
	(void)element;
	if (c != NULL && (c->live & UI_LIVE_PAINTED) == 0 && !ld_rect_is_empty(c->drawn))
	{
		g->damage = ld_rect_union(g->damage, c->drawn);
	}
}

/* Commits disappearance of controls absent this frame after the whole frame succeeded. */
static void commit_gone(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 block, uint32_t element)
{
	uint8_t* base = block.p;
	ui_control* c = ui_core_control(base, &view->def[row]);
	(void)ctx;
	(void)element;
	if (c != NULL && (c->live & UI_LIVE_PAINTED) == 0 && !ld_rect_is_empty(c->drawn))
	{
		memset(&c->drawn, 0, sizeof c->drawn);
		c->hash = 0;
	}
}

/* ---- Parts ---------------------------------------------------------------------------------------------------- */

static int compare_parts(const ui_part_rt* a, const ui_part_rt* b)
{
	if (a->layer != b->layer)
	{
		return a->layer < b->layer ? -1 : 1;
	}
	if (a->row != b->row)
	{
		return a->row < b->row ? -1 : 1;
	}
	if (a->element != b->element)
	{
		return a->element < b->element ? -1 : 1;
	}
	if (a->part != b->part)
	{
		return a->part < b->part ? -1 : 1;
	}
	return 0;
}

/* The parts a frame keeps, in their order: the window's arrays and their counts. */
typedef struct part_slice
{
	ui_part_rt* p;
	size_t len;
} part_slice;

static part_slice part_slice_make(ui_part_rt* p, size_t len)
{
	part_slice s;
	LD_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

/* Sifts the part at start down the heap of the first end parts. */
static void sift(part_slice parts, size_t start, size_t end)
{
	ui_part_rt* a = parts.p;
	size_t root = start;
	LD_CHECK(end <= parts.len);
	while (2 * root + 1 < end)
	{
		size_t child = 2 * root + 1;
		size_t pick = root;
		ui_part_rt tmp;
		if (compare_parts(&a[pick], &a[child]) < 0)
		{
			pick = child;
		}
		if (child + 1 < end && compare_parts(&a[pick], &a[child + 1]) < 0)
		{
			pick = child + 1;
		}
		if (pick == root)
		{
			return;
		}
		tmp = a[root];
		a[root] = a[pick];
		a[pick] = tmp;
		root = pick;
	}
}

static void sort_parts(part_slice parts)
{
	const size_t n = parts.len;
	size_t i;
	if (n < 2)
	{
		return;
	}
	for (i = n / 2; i-- > 0;)
	{
		sift(parts, i, n);
	}
	for (i = n; i-- > 1;)
	{
		ui_part_rt tmp = parts.p[0];
		parts.p[0] = parts.p[i];
		parts.p[i] = tmp;
		sift(parts, 0, i);
	}
}

static const ui_part_rt* find_part(part_slice parts, const ui_part_rt* key)
{
	size_t lo = 0;
	size_t hi = parts.len;
	while (lo < hi)
	{
		size_t mid = lo + (hi - lo) / 2;
		int c = compare_parts(&parts.p[mid], key);
		if (c == 0)
		{
			return &parts.p[mid];
		}
		if (c < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return NULL;
}

/* Finds the contiguous sorted range [begin, end) of parts belonging to layer in O(log n). */
static void layer_part_range(const ui_part_rt* parts, uint32_t count, uint32_t layer, uint32_t* begin_out,
                             uint32_t* end_out)
{
	uint32_t lo = 0;
	uint32_t hi = count;
	uint32_t begin;
	while (lo < hi)
	{
		uint32_t mid = lo + (hi - lo) / 2;
		if (parts[mid].layer < layer)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	begin = lo;
	hi = count;
	while (lo < hi)
	{
		uint32_t mid = lo + (hi - lo) / 2;
		if (parts[mid].layer <= layer)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	*begin_out = begin;
	*end_out = lo;
}

/* ---- One view's layer ----------------------------------------------------------------------------------------- */

typedef struct painted_view
{
	ui_view* view;
	ui_popup_rt* popup;
	ui_paint_rec* recs;
	uint32_t rec_count;
	ld_rect damage;
	uint32_t saved_dirty;
	uint32_t cur_begin;
	uint32_t cur_end;
	uint64_t bubble_hash;
	double want_at;
	bool has_bubble;
} painted_view;

static ui_color ground_of(const ui_window* w, const ui_view* view)
{
	const ui_popup_rt* p = view->surface != 0 ? ui_core_popup(w, view->surface) : NULL;
	if (p == NULL)
	{
		return w->theme.ground;
	}
	return ui_core_popup_bubble(p) ? 0 : w->theme.popup;
}

static void paint_bubble(ui_paint* p, const ui_popup_rt* popup, const ui_view* view)
{
	const ui_theme* theme = p->base.theme;
	const ld_rectf body = ui_core_popup_body(p->w, view);
	const float radius = (float)theme->metrics.radius;
	const float arrow = (float)theme->metrics.arrow;
	const float scale = scale_of(&p->base);
	const float ax = ((float)(popup->anchor.left - popup->bounds.left) +
	                  (float)(popup->anchor.right - popup->anchor.left) * 0.5f) /
	                 scale;
	const float ay = ((float)(popup->anchor.top - popup->bounds.top) +
	                  (float)(popup->anchor.bottom - popup->anchor.top) * 0.5f) /
	                 scale;
	const ui_color ink = popup->kind == UI_POPUP_TOOLTIP ? theme->tooltip : theme->popup;
	const bool vertical = popup->bubble_side == UI_TOP || popup->bubble_side == UI_BOTTOM;
	const bool leading = popup->bubble_side == UI_TOP || popup->bubble_side == UI_LEFT;
	const float start = vertical ? body.x : body.y;
	const float span = vertical ? body.width : body.height;
	const float edge = vertical ? body.y + (leading ? 0.0f : body.height) : body.x + (leading ? 0.0f : body.width);
	const float half = ui_minf(arrow, ui_maxf(0.0f, span * 0.5f - radius));
	const float inset = ui_minf(span * 0.5f, half + radius);
	const float mid = ui_clampf(vertical ? ax : ay, start + inset, start + span - inset);
	const float tip = edge + (leading ? -arrow : arrow);
	const float base = edge + (leading ? 1.0f : -1.0f);
	if (body.width <= 0.0f || body.height <= 0.0f)
	{
		return;
	}
	ui_paint_shadow(p, body, (float)theme->metrics.shadow);
	ui_paint_round(p, body, radius, ink);
	if (half > 0.0f)
	{
		draw_list_fill_triangle(&p->rec,
		                        px_point(&p->base,
		                                 vertical ? ui_pointf(mid - half, base) : ui_pointf(base, mid - half)),
		                        px_point(&p->base, vertical ? ui_pointf(mid, tip) : ui_pointf(tip, mid)),
		                        px_point(&p->base,
		                                 vertical ? ui_pointf(mid + half, base) : ui_pointf(base, mid + half)),
		                        ui_color_draw(ink));
	}
}

/* Records view's layer into arena and computes damage without committing persistent state (committed atomically once
   the entire frame succeeds). Returns false if the arena refused. */
static bool paint_view(ui_window* w, ui_view* view, dd_arena* arena, bool* io_whole, const draw_list** out_list,
                       ld_rect* out_damage, painted_view* pv)
{
	ui_paint p;
	draw_list* list = (draw_list*)dd_arena_alloc(arena, sizeof(draw_list), 8);
	ld_rect lr = ui_core_layer_rect(view);
	ld_rect layer_rect;
	ld_rect damage = {0, 0, 0, 0};
	draw_span_view spans;
	gone_walk gone;
	dd_status st;
	uint32_t i;
	uint32_t prev_begin = 0;
	uint32_t prev_end = 0;
	uint32_t cur_begin;
	uint32_t cur_end;
	bool whole = *io_whole;
	bool overflow = false;
	ui_popup_rt* popup = view->surface != 0 ? ui_core_popup(w, view->surface) : NULL;
	if (list == NULL)
	{
		return false;
	}
	memset(pv, 0, sizeof *pv);
	/* A paint callback can invalidate the view for the next frame; save dirty bits for rollback on OOM. */
	pv->saved_dirty = view->flags & (UI_VIEW_DIRTY | UI_VIEW_NEW | (uint32_t)UI_VIEW_REPAINT);
	view->flags &= ~(uint32_t)(UI_VIEW_DIRTY | UI_VIEW_NEW | (uint32_t)UI_VIEW_REPAINT);
	layer_rect.left = 0;
	layer_rect.top = 0;
	layer_rect.right = lr.right - lr.left;
	layer_rect.bottom = lr.bottom - lr.top;
	memset(&p, 0, sizeof p);
	ui_core_ctx(w, view, 0, ui_core_block(view), 0, &p.base);
	p.base.scratch = arena;
	p.base.backdrop = popup == NULL                     ? w->theme.ground
	                  : popup->kind == UI_POPUP_TOOLTIP ? w->theme.tooltip
	                                                    : w->theme.popup;
	p.w = w;
	ui_core_each(view, clear_painted, NULL);
	p.rec = draw_list_begin(list, arena);
	draw_list_owner(&p.rec, 0);
	draw_list_clear(&p.rec, layer_rect, ui_color_draw(ground_of(w, view)));
	if (ui_core_popup_bubble(popup))
	{
		uint32_t brec = new_rec(&p);
		if (brec != UINT32_MAX)
		{
			p.recs[brec].pixels = layer_rect;
			p.control = brec;
			reopen(&p, brec);
			paint_bubble(&p, popup, view);
		}
	}
	if (view->fn == ui_core_popup_fn && view->app != NULL && ((ui_popup_rt*)view->app)->custom != 0)
	{
		paint_custom(&p, (ui_popup_rt*)view->app);
	}
	else
	{
		(void)paint_rows(&p, 0, UINT32_MAX, (uint8_t*)view, 0);
	}
	st = draw_list_end(&p.rec);
	if (st != DD_OK || p.failed)
	{
		view->flags |= pv->saved_dirty;
		return false;
	}
	if (!whole && (pv->saved_dirty & (uint32_t)UI_VIEW_REPAINT) == 0)
	{
		/* Only controls marked UI_DIRTY look different: one drawn where it was keeps its hash, its commands unread. */
		for (i = 0; i < p.rec_count; ++i)
		{
			ui_paint_rec* r = &p.recs[i];
			const ui_control* c = r->control;
			if (r->part == 0 && c != NULL && (c->live & UI_DIRTY) == 0 && c->hash != 0 &&
			    rect_eq(c->drawn, ld_rect_intersect(r->pixels, layer_rect)))
			{
				r->hash = c->hash;
				r->kept = true;
			}
		}
	}
	spans = draw_list_spans(list);
	for (i = 0; i < spans.len; ++i)
	{
		uint64_t owner = spans.p[i].owner;
		if (owner != 0 && owner <= p.rec_count && !p.recs[owner - 1].kept)
		{
			ui_paint_rec* r = &p.recs[owner - 1];
			r->hash = ui_core_hash_span(r->hash, list, spans.p[i]);
		}
	}
	layer_part_range(w->parts_prev, w->parts_prev_count, view->layer, &prev_begin, &prev_end);
	cur_begin = w->parts_cur_count;
	for (i = 0; i < p.rec_count; ++i)
	{
		ui_paint_rec* r = &p.recs[i];
		ld_rect drawn = ld_rect_intersect(r->pixels, layer_rect);
		r->pixels = drawn;
		if (r->part == 0)
		{
			ui_control* c = r->control;
			if (c == NULL)
			{
				/* Bubble chrome record: force full-layer damage when geometry/anchor/ink changed. */
				if (popup != NULL)
				{
					pv->popup = popup;
					pv->bubble_hash = r->hash;
					pv->has_bubble = true;
					if (popup->bubble_hash != r->hash)
					{
						whole = true;
					}
				}
			}
			else if (!whole && (c->hash != r->hash || !rect_eq(c->drawn, drawn)))
			{
				damage = ld_rect_union(damage, ld_rect_union(c->drawn, drawn));
			}
		}
		else
		{
			ui_part_rt key;
			const ui_part_rt* old;
			memset(&key, 0, sizeof key);
			key.layer = view->layer;
			key.row = r->row;
			key.element = r->element;
			key.part = r->part;
			old = find_part(part_slice_make(w->parts_prev + prev_begin, prev_end - prev_begin), &key);
			if (!whole && (old == NULL || old->hash != r->hash || !rect_eq(old->drawn, drawn)))
			{
				damage = ld_rect_union(damage, old != NULL ? ld_rect_union(old->drawn, drawn) : drawn);
			}
			if (w->parts_cur_count < w->config.parts)
			{
				key.hash = r->hash;
				key.drawn = drawn;
				w->parts_cur[w->parts_cur_count] = key;
				w->parts_cur_count += 1;
			}
			else
			{
				/* Parts budget overflow: full-layer damage now, and next time, as what was drawn is not all kept. */
				whole = true;
				overflow = true;
			}
		}
	}
	cur_end = w->parts_cur_count;
	sort_parts(part_slice_make(w->parts_cur + cur_begin, cur_end - cur_begin));
	if (!whole && prev_begin < prev_end)
	{
		/* Linear merge against this view's sorted new parts finds disappeared parts in O(prev + cur). */
		uint32_t pi = prev_begin;
		uint32_t ci = cur_begin;
		while (pi < prev_end)
		{
			while (ci < cur_end && compare_parts(&w->parts_cur[ci], &w->parts_prev[pi]) < 0)
			{
				ci += 1;
			}
			if (ci < cur_end && compare_parts(&w->parts_cur[ci], &w->parts_prev[pi]) == 0)
			{
				ci += 1;
			}
			else
			{
				damage = ld_rect_union(damage, w->parts_prev[pi].drawn);
			}
			pi += 1;
		}
	}
	gone.damage = damage;
	if (!whole)
	{
		ui_core_each(view, measure_gone, &gone);
	}
	damage = whole ? layer_rect : ld_rect_intersect(gone.damage, layer_rect);
	pv->view = view;
	pv->recs = p.recs;
	pv->rec_count = p.rec_count;
	pv->damage = damage;
	pv->cur_begin = cur_begin;
	pv->cur_end = cur_end;
	pv->want_at = p.want_at;
	if (overflow)
	{
		view->flags |= UI_VIEW_NEW;
	}
	*io_whole = whole;
	*out_list = list;
	*out_damage = damage;
	return true;
}

/* ---- The frame ------------------------------------------------------------------------------------------------ */

typedef struct frame_build
{
	ui_window* w;
	dd_arena* arena;
	ui_layer* layers;
	uint32_t count;
	uint32_t cap;
	painted_view* painted;
	uint32_t painted_count;
	uint32_t painted_cap;
	bool redraw_all;
	bool changed;
	bool failed;
} frame_build;

static ld_rect surface_rect(const ui_window* w, uint32_t surface)
{
	ld_rect r = {0, 0, 0, 0};
	const ui_popup_rt* p = surface != 0 ? ui_core_popup(w, surface) : NULL;
	if (surface == 0)
	{
		r.right = w->pixels.width;
		r.bottom = w->pixels.height;
	}
	else if (p != NULL)
	{
		r.right = p->bounds.right - p->bounds.left;
		r.bottom = p->bounds.bottom - p->bounds.top;
	}
	return r;
}

static ui_layer* add_layer(frame_build* f)
{
	ui_layer* l;
	if (f->count >= f->cap)
	{
		return NULL;
	}
	l = &f->layers[f->count];
	memset(l, 0, sizeof *l);
	l->transform = draw_layer_identity();
	l->opacity = 1.0f;
	f->count += 1;
	return l;
}

static void list_slot_rail(frame_build* f, ui_slot_rt* slot)
{
	ui_window* w = f->w;
	if (slot->shown == 0 || ui_core_slot_scroll_rail(slot))
	{
		return;
	}
	ui_paint p = {0};
	p.base.theme = &w->theme;
	p.base.scale = w->scale;
	const ld_rect bounds = ui_px_rect(&p.base, slot->bar);
	if (ld_rect_is_empty(bounds))
	{
		return;
	}
	ui_layer* layer = add_layer(f);
	LD_CHECK(layer != NULL);
	const bool hot = slot->bar_hot != 0 || slot->dragging != 0;
	const ui_color ink = hot ? w->theme.scroll_thumb_hover : w->theme.scroll_thumb;
	const ld_size size = {bounds.right - bounds.left, bounds.bottom - bounds.top};
	const bool redraw = f->redraw_all || slot->bar_layer == 0 || size.width != slot->bar_pixels.width ||
	                    size.height != slot->bar_pixels.height || ink != slot->bar_ink ||
	                    w->theme.divider != slot->bar_line;
	layer->bounds = bounds;
	layer->clip = surface_rect(w, 0);
	if (redraw)
	{
		draw_list* list = dd_arena_alloc(f->arena, sizeof *list, 8);
		if (list == NULL)
		{
			f->failed = true;
			return;
		}
		const ld_rect pixels = {0, 0, size.width, size.height};
		const ld_rectf bar = ui_rectf(0.0f, 0.0f, slot->bar.width, slot->bar.height);
		p.rec = draw_list_begin(list, f->arena);
		draw_list_clear(&p.rec, pixels, ui_color_draw(0));
		ui_core_paint_rail(&p, bar, bar, slot->def->dock == UI_TOP || slot->def->dock == UI_BOTTOM, hot);
		if (draw_list_end(&p.rec) != DD_OK)
		{
			f->failed = true;
			return;
		}
		if (slot->bar_layer == 0)
		{
			slot->bar_layer = w->next_layer++;
		}
		layer->key = slot->bar_layer;
		layer->flags = UI_LAYER_DRAWN | UI_LAYER_NEW;
		layer->list = list;
		layer->damage = pixels;
		f->changed = true;
	}
	else
	{
		layer->key = slot->bar_layer;
	}
}

static void list_view(frame_build* f, ui_view* view, float opacity)
{
	ui_window* w = f->w;
	ui_layer* l;
	ld_rect bounds = ui_core_layer_rect(view);
	bool whole = f->redraw_all || (view->flags & UI_VIEW_NEW) != 0;
	if (ld_rect_is_empty(bounds) || view->layer == 0)
	{
		return;
	}
	l = add_layer(f);
	if (l == NULL)
	{
		return;
	}
	l->key = view->layer;
	l->surface = view->surface;
	l->opacity = opacity;
	l->bounds = bounds;
	l->clip = surface_rect(w, view->surface);
	if (opacity < 1.0f)
	{
		f->changed = true;
	}
	if (whole || (view->flags & UI_VIEW_DIRTY) != 0)
	{
		const draw_list* list = NULL;
		ld_rect damage;
		painted_view* pv;
		if (f->painted_count >= f->painted_cap)
		{
			f->failed = true;
			return;
		}
		pv = &f->painted[f->painted_count];
		if (!paint_view(w, view, f->arena, &whole, &list, &damage, pv))
		{
			f->failed = true;
			return;
		}
		f->painted_count += 1;
		l->list = list;
		l->flags = UI_LAYER_DRAWN | (whole ? (uint32_t)UI_LAYER_NEW : 0u);
		l->damage = damage;
		f->changed = true;
	}
}

static bool layer_is_listed(const frame_build* f, uint32_t layer)
{
	uint32_t k;
	for (k = 0; k < f->count; ++k)
	{
		if (f->layers[k].key == layer)
		{
			return true;
		}
	}
	return false;
}

static bool layer_was_painted(const frame_build* f, uint32_t layer)
{
	uint32_t k;
	for (k = 0; k < f->painted_count; ++k)
	{
		if (f->painted[k].view->layer == layer)
		{
			return true;
		}
	}
	return false;
}

/* The parts of parts_prev[from, to) were not kept: their layers' views are drawn whole next, as nothing is left to
   compare them with. */
static void forget_parts(ui_window* w, uint32_t from, uint32_t to)
{
	uint32_t i;
	uint32_t v;
	for (i = from; i < to; ++i)
	{
		if (i > from && w->parts_prev[i].layer == w->parts_prev[i - 1].layer)
		{
			continue;
		}
		for (v = 0; v < w->view_cap; ++v)
		{
			if (w->views[v] != NULL && w->views[v]->layer == w->parts_prev[i].layer)
			{
				w->views[v]->flags |= UI_VIEW_NEW;
			}
		}
	}
}

/* Updates w->parts_prev in O(N) without heap-sorting unchanged layers' parts: compacts kept runs in place, sorts only
   the tiny painted-view list by layer, then merges kept runs and new runs backwards into w->parts_prev. */
static void commit_parts(ui_window* w, const frame_build* f)
{
	uint32_t kept = 0;
	uint32_t i = 0;
	uint32_t cur_total = 0;
	uint32_t run_count = 0;
	uint32_t order[64];
	uint32_t* runs = order;
	uint32_t k;
	while (i < w->parts_prev_count)
	{
		uint32_t layer = w->parts_prev[i].layer;
		uint32_t end = i + 1;
		while (end < w->parts_prev_count && w->parts_prev[end].layer == layer)
		{
			end += 1;
		}
		if (layer_is_listed(f, layer) && !layer_was_painted(f, layer))
		{
			uint32_t len = end - i;
			if (kept != i)
			{
				memmove(w->parts_prev + kept, w->parts_prev + i, (size_t)len * sizeof w->parts_prev[0]);
			}
			kept += len;
		}
		i = end;
	}
	for (k = 0; k < f->painted_count; ++k)
	{
		if (f->painted[k].cur_end > f->painted[k].cur_begin)
		{
			cur_total += f->painted[k].cur_end - f->painted[k].cur_begin;
			if (run_count < (uint32_t)(sizeof order / sizeof order[0]))
			{
				runs[run_count] = k;
				run_count += 1;
			}
		}
	}
	if (cur_total == 0)
	{
		w->parts_prev_count = kept;
		w->parts_cur_count = 0;
		return;
	}
	if (f->painted_count > (uint32_t)(sizeof order / sizeof order[0]))
	{
		/* Extremely rare (>64 painted views in one frame): fall back to copy + sort. */
		uint32_t room = w->config.parts - w->parts_cur_count;
		uint32_t take = kept < room ? kept : room;
		forget_parts(w, take, kept);
		if (take != 0)
		{
			memcpy(w->parts_cur + w->parts_cur_count, w->parts_prev, (size_t)take * sizeof w->parts_prev[0]);
			w->parts_cur_count += take;
		}
		sort_parts(part_slice_make(w->parts_cur, w->parts_cur_count));
		{
			ui_part_rt* swap = w->parts_prev;
			w->parts_prev = w->parts_cur;
			w->parts_cur = swap;
			w->parts_prev_count = w->parts_cur_count;
			w->parts_cur_count = 0;
		}
		return;
	}
	/* Insertion-sort the painted runs by layer key (typically 1..4 entries). */
	for (i = 1; i < run_count; ++i)
	{
		uint32_t key_idx = runs[i];
		uint32_t key_layer = f->painted[key_idx].view->layer;
		uint32_t j = i;
		while (j > 0 && f->painted[runs[j - 1]].view->layer > key_layer)
		{
			runs[j] = runs[j - 1];
			j -= 1;
		}
		runs[j] = key_idx;
	}
	/* Clamp kept count if combined parts exceed w->config.parts so backwards merge always fits. */
	if (cur_total > w->config.parts)
	{
		cur_total = w->config.parts;
	}
	if (kept > w->config.parts - cur_total)
	{
		forget_parts(w, w->config.parts - cur_total, kept);
		kept = w->config.parts - cur_total;
	}
	{
		uint32_t total = kept + cur_total;
		uint32_t write = total;
		uint32_t p_idx = kept;
		uint32_t r_idx = run_count;
		uint32_t cur_left = cur_total;
		while (r_idx > 0 && cur_left > 0)
		{
			const painted_view* pv = &f->painted[runs[r_idx - 1]];
			uint32_t r_layer = pv->view->layer;
			uint32_t r_len = pv->cur_end - pv->cur_begin;
			if (r_len > cur_left)
			{
				r_len = cur_left;
			}
			while (p_idx > 0 && w->parts_prev[p_idx - 1].layer > r_layer)
			{
				write -= 1;
				p_idx -= 1;
				w->parts_prev[write] = w->parts_prev[p_idx];
			}
			write -= r_len;
			memcpy(w->parts_prev + write, w->parts_cur + pv->cur_begin, (size_t)r_len * sizeof w->parts_prev[0]);
			cur_left -= r_len;
			r_idx -= 1;
		}
		w->parts_prev_count = total;
		w->parts_cur_count = 0;
	}
}

static float slot_fade(const ui_window* w, const ui_slot_rt* s)
{
	ui_ctx c;
	double duration;
	memset(&c, 0, sizeof c);
	c.window = (ui_window*)(uintptr_t)w;
	c.theme = &w->theme;
	c.now = w->now;
	duration = (double)(s->def->duration != 0 ? s->def->duration : w->theme.metrics.transition) / 1000.0;
	return ui_transition_at(&c, s->changed_at, duration, (uint32_t)(s->def->motion & UI_CURVE_MASK));
}

static void repaint_caption(ui_window* w)
{
	const bool maximised = ui_core_window_maximised(w);
	if (maximised == w->caption_maximised)
	{
		return;
	}
	w->caption_maximised = maximised;
	/* A native state change need not resize the window or invalidate its retained layers. */
	for (uint32_t i = 0; i < w->view_cap; ++i)
	{
		ui_view* view = w->views[i];
		if (view == NULL)
		{
			continue;
		}
		for (uint32_t row = 0; row < view->count; ++row)
		{
			if (view->def[row].restore_icon != 0)
			{
				view->flags |= UI_VIEW_DIRTY | (uint32_t)UI_VIEW_REPAINT;
				if (w->tooltip_view == view->index + 1 && w->tooltip_row == row)
				{
					ui_core_tooltip_hide(w);
				}
			}
		}
	}
}

bool ui_window_record_frame(ui_window* w, dd_arena* frame, ui_frame* out, bool redraw_all)
{
	frame_build f;
	dd_arena_mark mark = dd_arena_save(frame);
	ui_frame_surface* surfaces;
	uint32_t surface_count = 0;
	uint32_t i;
	ld_rect damage = {0, 0, 0, 0};
	bool slot_fade_wake = false;
	memset(out, 0, sizeof *out);
	ui_core_begin(w);
	repaint_caption(w);
	ui_core_layout(w);
	memset(&f, 0, sizeof f);
	f.w = w;
	f.arena = frame;
	f.redraw_all = redraw_all;
	f.cap = w->view_cap + 2u * w->config.slots;
	f.painted_cap = w->view_cap;
	f.layers = (ui_layer*)dd_arena_array(frame, f.cap, sizeof(ui_layer), 8);
	f.painted = (painted_view*)dd_arena_array(frame, f.painted_cap, sizeof(painted_view), 8);
	surfaces = (ui_frame_surface*)dd_arena_array(frame, w->config.popups, sizeof(ui_frame_surface), 8);
	if (f.layers == NULL || f.painted == NULL || surfaces == NULL)
	{
		dd_arena_restore(frame, mark);
		ui_core_end(w);
		return false;
	}
	w->serial += 1;
	w->parts_cur_count = 0;
	/* The window's slots, in their order: a view swapped out fading under the one swapped in. */
	for (i = 0; i < w->slot_count && !f.failed; ++i)
	{
		ui_slot_rt* s = &w->slots[i];
		bool moving = (s->def->motion & UI_MOTION_FADE) != 0 && (w->flags & UI_WIN_STILL) == 0 &&
		              (w->flags & UI_WIN_CLOCK) != 0;
		float t = moving ? slot_fade(w, s) : 1.0f;
		if (s->old_layer != 0 && t < 1.0f && s->view != NULL)
		{
			ui_layer* l = add_layer(&f);
			if (l != NULL)
			{
				l->key = s->old_layer;
				l->opacity = 1.0f - t;
				l->bounds = s->old_bounds;
				l->clip = surface_rect(w, 0);
			}
			f.changed = true;
		}
		if (s->view != NULL && s->shown != 0)
		{
			list_view(&f, s->view, t);
			if (t < 1.0f)
			{
				slot_fade_wake = true;
			}
			if (!f.failed)
			{
				list_slot_rail(&f, s);
			}
		}
	}
	/* Then each popup, the latest in front. */
	for (;;)
	{
		const ui_popup_rt* next = NULL;
		uint32_t k;
		for (k = 0; k < w->config.popups; ++k)
		{
			const ui_popup_rt* p = &w->popups[k];
			bool listed = false;
			uint32_t j;
			if (p->used == 0 || p->closing != 0 || p->opened == 0 || p->view == NULL)
			{
				continue;
			}
			for (j = 0; j < surface_count; ++j)
			{
				listed = listed || surfaces[j].surface == p->number;
			}
			if (!listed && (next == NULL || p->order < next->order))
			{
				next = p;
			}
		}
		if (next == NULL || f.failed)
		{
			break;
		}
		surfaces[surface_count].surface = next->number;
		surfaces[surface_count].kind = next->kind;
		surfaces[surface_count].bounds = next->bounds;
		surfaces[surface_count].ground = ground_of(w, next->view);
		surface_count += 1;
		list_view(&f, next->view, 1.0f);
	}
	if (f.failed)
	{
		/* Frame arena OOM: roll back all dirty flags and drop everything recorded cleanly. */
		for (i = 0; i < f.painted_count; ++i)
		{
			f.painted[i].view->flags |= f.painted[i].saved_dirty;
		}
		w->serial -= 1;
		w->parts_cur_count = 0;
		dd_arena_restore(frame, mark);
		ui_core_end(w);
		return false;
	}
	/* Commit phase: every view and layer succeeded, so commit hashes, drawn rects, gone controls, wakes and layers. */
	for (i = 0; i < f.painted_count; ++i)
	{
		painted_view* pv = &f.painted[i];
		uint32_t j;
		for (j = 0; j < pv->rec_count; ++j)
		{
			const ui_paint_rec* r = &pv->recs[j];
			if (r->part == 0 && r->control != NULL)
			{
				r->control->hash = r->hash;
				r->control->drawn = r->pixels;
				r->control->live &= (uint16_t)~UI_DIRTY;
			}
		}
		if (pv->has_bubble && pv->popup != NULL)
		{
			pv->popup->bubble_hash = pv->bubble_hash;
		}
		ui_core_each(pv->view, commit_gone, NULL);
		pv->view->frame = w->serial;
		pv->view->damage = pv->damage;
		if (pv->want_at != 0.0)
		{
			ui_core_wake(w, pv->want_at);
		}
	}
	if (slot_fade_wake)
	{
		ui_core_wake(w, w->now + 1.0 / 60.0);
	}
	for (i = 0; i < w->slot_count; ++i)
	{
		ui_slot_rt* s = &w->slots[i];
		if (s->old_layer != 0)
		{
			bool moving = (s->def->motion & UI_MOTION_FADE) != 0 && (w->flags & UI_WIN_STILL) == 0 &&
			              (w->flags & UI_WIN_CLOCK) != 0;
			float t = moving ? slot_fade(w, s) : 1.0f;
			if (t >= 1.0f || s->view == NULL)
			{
				w->layers_released = true;
				s->old_layer = 0;
			}
		}
	}
	commit_parts(w, &f);
	for (i = 0; i < f.count; ++i)
	{
		const ui_layer* l = &f.layers[i];
		if (l->surface == 0 && !ld_rect_is_empty(l->damage))
		{
			ld_point at = {l->bounds.left, l->bounds.top};
			damage = ld_rect_union(damage, ld_rect_offset(l->damage, at));
		}
	}
	for (i = 0; i < w->slot_count; ++i)
	{
		ui_slot_rt* slot = &w->slots[i];
		if (slot->bar_layer != 0)
		{
			const ui_ctx c = {.scale = w->scale};
			const ld_rect bounds = ui_px_rect(&c, slot->bar);
			slot->bar_pixels = (ld_size){bounds.right - bounds.left, bounds.bottom - bounds.top};
			slot->bar_ink = slot->bar_hot != 0 || slot->dragging != 0 ? w->theme.scroll_thumb_hover
			                                                          : w->theme.scroll_thumb;
			slot->bar_line = w->theme.divider;
		}
	}
	out->layers = f.layers;
	out->layer_count = f.count;
	out->surfaces = surfaces;
	out->surface_count = surface_count;
	out->ground = w->theme.ground;
	out->damage = damage;
	out->serial = w->serial;
	if (w->layers_released)
	{
		/* A layer left the list: the host releases every layer the frame no longer lists. */
		f.changed = true;
	}
	if (f.changed || w->paints == 0)
	{
		w->paints += 1;
	}
	w->layers_released = false;
	ui_core_end(w);
	return f.changed;
}

bool ui_window_frame(ui_window* w, dd_arena* frame, ui_frame* out)
{
	return ui_window_record_frame(w, frame, out, false);
}

uint64_t ui_window_paints(const ui_window* w)
{
	return w != NULL && w->magic == UI_WINDOW_MAGIC ? w->paints : 0;
}

/* ---- The helpers ---------------------------------------------------------------------------------------------- */

draw_recorder* ui_paint_recorder(ui_paint* p)
{
	return &p->rec;
}

ld_rect ui_paint_bounds(const ui_paint* p)
{
	const ui_control* c = (const ui_control*)p->base.state;
	ld_rect none = {0, 0, 0, 0};
	return c != NULL ? ui_px_rect(&p->base, c->bounds) : none;
}

void ui_paint_rect(ui_paint* p, ld_rectf r, ui_color color)
{
	if (color != 0)
	{
		draw_list_fill_rect(&p->rec, ui_px_rect(&p->base, r), ui_color_draw(color));
	}
}

void ui_paint_round(ui_paint* p, ld_rectf r, float radius, ui_color color)
{
	float rad = radius > 0.0f ? radius : (float)p->base.theme->metrics.radius;
	if (color != 0)
	{
		draw_list_fill_rounded_rect(&p->rec, ui_px_rect(&p->base, r), round_px(rad * scale_of(&p->base)),
		                            ui_color_draw(color));
	}
}

void ui_paint_border(ui_paint* p, ld_rectf r, float width, float radius, ui_color color)
{
	float s = scale_of(&p->base);
	if (color == 0 || width <= 0.0f)
	{
		return;
	}
	if (radius > 0.0f)
	{
		draw_list_stroke_rounded_rect(&p->rec, ui_px_rect(&p->base, r), round_px(radius * s), width * s,
		                              ui_color_draw(color));
	}
	else
	{
		int32_t px = round_px(width * s);
		draw_list_stroke_rect(&p->rec, ui_px_rect(&p->base, r), px < 1 ? 1 : px, ui_color_draw(color));
	}
}

void ui_paint_line(ui_paint* p, ld_pointf a, ld_pointf b, float width, ui_color color)
{
	if (color != 0)
	{
		draw_list_line(&p->rec, px_point(&p->base, a), px_point(&p->base, b), width * scale_of(&p->base),
		               ui_color_draw(color));
	}
}

void ui_paint_ellipse(ui_paint* p, ld_rectf r, ui_color color)
{
	if (color != 0)
	{
		draw_list_fill_ellipse(&p->rec, ui_px_rect(&p->base, r), ui_color_draw(color));
	}
}

void ui_paint_shadow(ui_paint* p, ld_rectf r, float width)
{
	float s = scale_of(&p->base);
	ui_color shadow = p->base.theme->shadow;
	float alpha = shadow != 0 ? (float)(shadow >> 24) / 255.0f : 0.35f;
	ld_rectf outer = ui_rectf(r.x - width, r.y - width, r.width + 2.0f * width, r.height + 2.0f * width);
	if (width > 0.0f)
	{
		draw_list_fill_shadow(&p->rec, ui_px_rect(&p->base, outer), round_px(width * s), alpha);
	}
}

const draw_text_layout* ui_paint_text(ui_paint* p, ld_rectf box, ui_face face, dd_string text, ui_color color,
                                      uint32_t justify, bool wrap)
{
	const draw_text_layout* layout;
	ld_pointf at;
	ld_point origin;
	if (text.len == 0 || color == 0)
	{
		return NULL;
	}
	layout = ui_text_layout(&p->base, face, text, box.width, box.height, justify, wrap);
	if (layout == NULL)
	{
		return NULL;
	}
	at = px_point(&p->base, ui_pointf(box.x, box.y));
	origin.x = round_px(at.x);
	origin.y = round_px(at.y);
	draw_list_text(&p->rec, layout, origin, ui_color_draw(color), (draw_highlight_view){NULL, 0});
	return layout;
}

void ui_paint_layout(ui_paint* p, const draw_text_layout* layout, ld_pointf origin, ui_color color,
                     draw_highlight_view highlights)
{
	ld_pointf at;
	ld_point o;
	if (layout == NULL)
	{
		return;
	}
	at = px_point(&p->base, origin);
	o.x = round_px(at.x);
	o.y = round_px(at.y);
	draw_list_text(&p->rec, layout, o, ui_color_draw(color), highlights);
}

void ui_paint_icon(ui_paint* p, ld_rectf box, uint32_t icon, ui_face face, ui_color color)
{
	ui_ctx* c = &p->base;
	uint8_t* bytes;
	size_t n;
	const draw_text_layout* layout;
	ld_rect px = ui_px_rect(c, box);
	ld_point origin;
	if (icon == 0 || color == 0 || c->scratch == NULL)
	{
		return;
	}
	bytes = (uint8_t*)dd_arena_alloc(c->scratch, 4, 1);
	if (bytes == NULL)
	{
		return;
	}
	n = txt_utf8_encode(icon, dd_slice_u8_make(bytes, 4));
	if (n == 0)
	{
		return;
	}
	layout = ui_text_layout(c, face, dd_string_make(bytes, n), 0.0f, 0.0f, UI_JUSTIFY_START, false);
	if (layout == NULL)
	{
		return;
	}
	origin.x = px.left + ((px.right - px.left) - layout->extent.width) / 2;
	origin.y = px.top + ((px.bottom - px.top) - layout->extent.height) / 2;
	draw_list_text(&p->rec, layout, origin, ui_color_draw(color), (draw_highlight_view){NULL, 0});
}

void ui_paint_image(ui_paint* p, draw_texture_ref texture, ld_rectf dst, ld_rect src, float radius, float alpha,
                    draw_sampler sampler)
{
	draw_list_image(&p->rec, texture, ui_px_rect(&p->base, dst), src, round_px(radius * scale_of(&p->base)), alpha,
	                sampler);
}

ld_rectf ui_fit_rect(ld_size size, uint32_t orientation, ld_rectf box, uint32_t fit)
{
	float w = (float)size.width;
	float h = (float)size.height;
	float k;
	ld_rectf r;
	if (orientation >= (uint32_t)DD_ORIENTATION_LEFT_TOP && orientation <= (uint32_t)DD_ORIENTATION_LEFT_BOTTOM)
	{
		float t = w;
		w = h;
		h = t;
	}
	if (w <= 0.0f || h <= 0.0f || box.width <= 0.0f || box.height <= 0.0f)
	{
		return ui_rectf(box.x, box.y, 0.0f, 0.0f);
	}
	switch (fit)
	{
	case UI_FIT_STRETCH: return box;
	case UI_FIT_COVER: k = ui_maxf(box.width / w, box.height / h); break;
	case UI_FIT_INTEGER:
		k = floorf(ui_minf(box.width / w, box.height / h));
		if (k < 1.0f)
		{
			k = ui_minf(box.width / w, box.height / h);
		}
		break;
	default: k = ui_minf(box.width / w, box.height / h); break;
	}
	r.width = w * k;
	r.height = h * k;
	r.x = box.x + (box.width - r.width) * 0.5f;
	r.y = box.y + (box.height - r.height) * 0.5f;
	return r;
}

bool ui_paint_clip_push(ui_paint* p, ld_rectf r)
{
	if (p->clip_depth >= (uint32_t)DRAW_CLIP_DEPTH - 1)
	{
		return false;
	}
	draw_list_clip_push(&p->rec, ui_px_rect(&p->base, r));
	p->clip_depth += 1;
	return true;
}

void ui_paint_clip_pop(ui_paint* p)
{
	if (p->clip_depth > 0)
	{
		draw_list_clip_pop(&p->rec);
		p->clip_depth -= 1;
	}
}

void ui_paint_focus_ring(ui_paint* p, ld_rectf r, float radius)
{
	const ui_ctx* c = &p->base;
	float ring = (float)c->theme->metrics.ring;
	if (!ui_ctx_focused(c) || !ui_ctx_window_active(c) || (c->view != NULL && c->view->fn == ui_core_popup_fn))
	{
		return;
	}
	draw_list_stroke_rounded_rect(&p->rec, ui_px_rect(c, r), round_px(radius * scale_of(c)), ring * scale_of(c),
	                              ui_color_draw(c->theme->focus_ring));
}

static void polyline(ui_paint* p, draw_pointf_view points, float width, ui_color color)
{
	ld_pointf px[8];
	size_t i;
	for (i = 0; i < points.len && i < 8; ++i)
	{
		px[i] = px_point(&p->base, points.p[i]);
	}
	draw_list_polyline(&p->rec, (draw_pointf_view){px, i}, width * scale_of(&p->base), ui_color_draw(color));
}

static ld_pointf at_box(ld_rectf b, float x, float y)
{
	return ui_pointf(b.x + b.width * x, b.y + b.height * y);
}

void ui_paint_tick(ui_paint* p, ld_rectf box, ui_color color)
{
	ld_pointf pts[3];
	if (color == 0)
	{
		return;
	}
	pts[0] = at_box(box, 0.2f, 0.52f);
	pts[1] = at_box(box, 0.42f, 0.74f);
	pts[2] = at_box(box, 0.8f, 0.3f);
	polyline(p, (draw_pointf_view){pts, 3}, ui_maxf(1.5f, box.width * 0.12f), color);
}

void ui_paint_chevron(ui_paint* p, ld_rectf box, uint32_t towards, ui_color color)
{
	ld_pointf pts[3];
	if (color == 0)
	{
		return;
	}
	switch (towards)
	{
	case UI_TOP:
		pts[0] = at_box(box, 0.25f, 0.62f);
		pts[1] = at_box(box, 0.5f, 0.38f);
		pts[2] = at_box(box, 0.75f, 0.62f);
		break;
	case UI_LEFT:
		pts[0] = at_box(box, 0.62f, 0.25f);
		pts[1] = at_box(box, 0.38f, 0.5f);
		pts[2] = at_box(box, 0.62f, 0.75f);
		break;
	case UI_RIGHT:
		pts[0] = at_box(box, 0.38f, 0.25f);
		pts[1] = at_box(box, 0.62f, 0.5f);
		pts[2] = at_box(box, 0.38f, 0.75f);
		break;
	default:
		pts[0] = at_box(box, 0.25f, 0.38f);
		pts[1] = at_box(box, 0.5f, 0.62f);
		pts[2] = at_box(box, 0.75f, 0.38f);
		break;
	}
	polyline(p, (draw_pointf_view){pts, 3}, 1.5f, color);
}

void ui_paint_dot(ui_paint* p, ld_rectf box, ui_color color)
{
	ui_paint_ellipse(p, box, color);
}

void ui_paint_cross(ui_paint* p, ld_rectf box, ui_color color)
{
	ui_paint_line(p, at_box(box, 0.25f, 0.25f), at_box(box, 0.75f, 0.75f), 1.5f, color);
	ui_paint_line(p, at_box(box, 0.75f, 0.25f), at_box(box, 0.25f, 0.75f), 1.5f, color);
}

void ui_paint_stars(ui_paint* p, ld_rectf box, uint32_t rating, ui_color color)
{
	float size = ui_minf(box.height, box.width / 5.0f);
	uint32_t i;
	if (color == 0 || size <= 0.0f)
	{
		return;
	}
	for (i = 0; i < 5; ++i)
	{
		ld_pointf pts[10];
		draw_polygon_style style;
		float cx = box.x + size * ((float)i + 0.5f);
		float cy = box.y + box.height * 0.5f;
		uint32_t k;
		ui_color ink = i < rating ? color : ((color & 0x00FFFFFFu) | 0x40000000u);
		for (k = 0; k < 10; ++k)
		{
			float angle = -1.5707964f + (float)k * 0.62831855f;
			float radius = (k % 2 == 0 ? 0.48f : 0.2f) * size;
			pts[k] = px_point(&p->base, ui_pointf(cx + cosf(angle) * radius, cy + sinf(angle) * radius));
		}
		memset(&style, 0, sizeof style);
		style.fill = draw_paint_solid(ui_color_draw(ink));
		draw_list_polygon(&p->rec, (draw_pointf_view){pts, 10}, &style);
	}
}

void ui_paint_part(ui_paint* p, uint64_t part, ld_rectf bounds)
{
	ui_paint_part_pixels(p, part, ui_px_rect(&p->base, bounds));
}

void ui_paint_part_pixels(ui_paint* p, uint64_t part, ld_rect pixels)
{
	uint32_t rec;
	if (p->control >= p->rec_count)
	{
		return;
	}
	if (part == 0)
	{
		reopen(p, p->control);
		return;
	}
	rec = new_rec(p);
	if (rec == UINT32_MAX)
	{
		return;
	}
	p->recs[rec].part = part;
	p->recs[rec].control_rec = p->control;
	p->recs[rec].row = p->recs[p->control].row;
	p->recs[rec].element = p->recs[p->control].element;
	const ld_point slide = {round_px(p->slide_offset.x), round_px(p->slide_offset.y)};
	p->recs[rec].pixels = ld_rect_offset(pixels, slide);
	reopen(p, rec);
}

void ui_paint_want(ui_paint* p, double at)
{
	ui_control* c = (ui_control*)p->base.state;
	if (p->want_at == 0.0 || at < p->want_at)
	{
		p->want_at = at;
	}
	if (c != NULL)
	{
		c->live |= (uint16_t)UI_LIVE_WANT;
		animates(p, p->base.row, p->base.base, p->base.element);
	}
}

void ui_paint_salt(ui_paint* p, uint64_t value)
{
	if (p->current < p->rec_count)
	{
		p->recs[p->current].hash = ui_hash_u64(p->recs[p->current].hash, value);
	}
}

/* ---- Transitions ---------------------------------------------------------------------------------------------- */

float ui_curve(uint32_t curve, float t)
{
	float u;
	t = ui_clampf(t, 0.0f, 1.0f);
	switch (curve & UI_CURVE_MASK)
	{
	case UI_CURVE_LINEAR: return t;
	case UI_CURVE_EASE_IN: return t * t * t;
	case UI_CURVE_EASE_IN_OUT: return t < 0.5f ? 4.0f * t * t * t : 1.0f - 4.0f * (1.0f - t) * (1.0f - t) * (1.0f - t);
	default: u = 1.0f - t; return 1.0f - u * u * u;
	}
}

float ui_transition_at(const ui_ctx* c, double start, double duration, uint32_t curve)
{
	double t;
	if (duration <= 0.0 || c->window == NULL || (c->window->flags & UI_WIN_STILL) != 0 ||
	    (c->window->flags & UI_WIN_CLOCK) == 0)
	{
		return 1.0f;
	}
	t = (c->now - start) / duration;
	if (t >= 1.0)
	{
		return 1.0f;
	}
	return ui_curve(curve, t <= 0.0 ? 0.0f : (float)t);
}
