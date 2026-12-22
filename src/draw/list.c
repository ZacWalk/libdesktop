// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the draw list's recording and reads. Each emitter appends one command and the side arrays it names, copied
// into the recording's arena and addressed by first and count; the recorder holds the arrays' room, the list views of
// what they hold. A span opens with each owner, and a push takes its pop's index when the pop is recorded. Two spans
// compare command by command: side arrays by value, texts by content.

#include "libdesktop/draw/list.h"

#include <string.h>

enum
{
	DRAW_LIST_MIN_CAP = 16 // the fewest entries an array grows to
};

// What a refused push leaves in the recorder. No command's index is this: an array never passes UINT32_MAX entries.
static const uint32_t draw_refused = UINT32_MAX;

// Fails the recording, keeping its first failure.
static void draw_fail(draw_recorder* rec, dd_status status)
{
	if (rec->status == DD_OK)
	{
		rec->status = status;
	}
	rec->list->failed = true;
}

// Room for n more entries past count in items, an array of *cap entries of size bytes: items itself when it has them,
// else items grown with its capacity doubled until it fits, *cap updated - in place where it is the arena's newest
// piece, else a copy. Null, failing the recording, past what a command's uint32 indices name or when the arena refuses.
static void* draw_room(draw_recorder* rec, void* items, size_t* cap, size_t count, size_t n, size_t size, size_t align)
{
	size_t need;
	size_t grown;
	size_t bytes;
	uint32_t end;
	size_t old_bytes;
	void* copy;
	if (!dd_add_size(count, n, &need) || !dd_size_to_u32(need, &end))
	{
		draw_fail(rec, DD_LIMIT);
		return NULL;
	}
	if (need <= *cap && items != NULL)
	{
		return items;
	}
	grown = *cap < (size_t)DRAW_LIST_MIN_CAP ? (size_t)DRAW_LIST_MIN_CAP : *cap;
	while (grown < need)
	{
		grown = grown <= SIZE_MAX / 2 ? grown * 2 : need;
	}
	if (!dd_mul_size(grown, size, &bytes))
	{
		draw_fail(rec, DD_LIMIT);
		return NULL;
	}
	old_bytes = items != NULL ? *cap * size : 0;
	copy = dd_arena_grow(rec->arena, items, old_bytes, bytes, align);
	if (copy == NULL)
	{
		draw_fail(rec, DD_NO_MEMORY);
		return NULL;
	}
	*cap = grown;
	return copy;
}

static draw_cmd draw_cmd_make(draw_op op)
{
	draw_cmd cmd;
	memset(&cmd, 0, sizeof cmd);
	cmd.op = (uint8_t)op;
	return cmd;
}

// Appends cmd, stamped with the recorder's owner. False, with the recording failed, when it is refused.
static bool draw_emit(draw_recorder* rec, draw_cmd cmd)
{
	draw_list* list = rec->list;
	const size_t n = list->commands.len;
	draw_cmd* cmds = (draw_cmd*)draw_room(rec, rec->cmds.p, &rec->cmds.len, n, 1, sizeof(draw_cmd), _Alignof(draw_cmd));
	if (cmds == NULL)
	{
		return false;
	}
	rec->cmds.p = cmds;
	cmd.owner = rec->owner;
	cmds[n] = cmd;
	list->commands.p = cmds;
	list->commands.len = n + 1;
	return true;
}

static void draw_emit_rect(draw_recorder* rec, draw_op op, ld_rect rect, draw_color colour, int32_t radius)
{
	draw_cmd cmd = draw_cmd_make(op);
	cmd.p.rect.rect = rect;
	cmd.p.rect.colour = colour;
	cmd.p.rect.radius = radius;
	(void)draw_emit(rec, cmd); // a refusal fails the recording, which draw_list_end reports
}

// Closes the open span: its count is the commands emitted since it opened.
static void draw_close_span(draw_recorder* rec)
{
	draw_span* span;
	if (!rec->span_open)
	{
		return;
	}
	span = &rec->spans.p[rec->list->spans.len - 1];
	span->count = (uint32_t)(rec->list->commands.len - span->first);
	rec->span_open = false;
}

// Opens a span for the recorder's owner, starting at the next command.
static void draw_open_span(draw_recorder* rec)
{
	draw_list* list = rec->list;
	const size_t n = list->spans.len;
	draw_span* spans = (draw_span*)draw_room(rec, rec->spans.p, &rec->spans.len, n, 1, sizeof(draw_span),
	                                         _Alignof(draw_span));
	if (spans == NULL)
	{
		return;
	}
	rec->spans.p = spans;
	spans[n].owner = rec->owner;
	spans[n].first = (uint32_t)list->commands.len;
	spans[n].count = 0;
	list->spans.p = spans;
	list->spans.len = n + 1;
	rec->span_open = true;
}

// Copies the points of src to the end of the list's points. first is where they start.
static bool draw_points_add(draw_recorder* rec, draw_pointf_view src, uint32_t* first)
{
	draw_list* list = rec->list;
	const size_t n = list->points.len;
	ld_pointf* points;
	if (!dd_size_to_u32(n, first))
	{
		draw_fail(rec, DD_LIMIT);
		return false;
	}
	if (src.len == 0)
	{
		return true;
	}
	points = (ld_pointf*)draw_room(rec, rec->points.p, &rec->points.len, n, src.len, sizeof(ld_pointf),
	                               _Alignof(ld_pointf));
	if (points == NULL)
	{
		return false;
	}
	rec->points.p = points;
	memcpy(points + n, src.p, src.len * sizeof *src.p);
	list->points.p = points;
	list->points.len = n + src.len;
	return true;
}

// Copies the highlights of src to the end of the list's highlights. first is where they start.
static bool draw_highlights_add(draw_recorder* rec, draw_highlight_view src, uint32_t* first)
{
	draw_list* list = rec->list;
	const size_t n = list->highlights.len;
	draw_text_highlight* highlights;
	if (!dd_size_to_u32(n, first))
	{
		draw_fail(rec, DD_LIMIT);
		return false;
	}
	if (src.len == 0)
	{
		return true;
	}
	highlights = (draw_text_highlight*)draw_room(rec, rec->highlights.p, &rec->highlights.len, n, src.len,
	                                             sizeof(draw_text_highlight), _Alignof(draw_text_highlight));
	if (highlights == NULL)
	{
		return false;
	}
	rec->highlights.p = highlights;
	memcpy(highlights + n, src.p, src.len * sizeof *src.p);
	list->highlights.p = highlights;
	list->highlights.len = n + src.len;
	return true;
}

// Copies one polygon style to the list's polygons. index is where it lands.
static bool draw_polygon_add(draw_recorder* rec, const draw_polygon_style* style, uint32_t* index)
{
	draw_list* list = rec->list;
	const size_t n = list->polygons.len;
	draw_polygon_style* polygons = (draw_polygon_style*)draw_room(rec, rec->polygons.p, &rec->polygons.len, n, 1,
	                                                              sizeof(draw_polygon_style),
	                                                              _Alignof(draw_polygon_style));
	if (polygons == NULL)
	{
		return false;
	}
	rec->polygons.p = polygons;
	polygons[n] = *style;
	list->polygons.p = polygons;
	list->polygons.len = n + 1;
	*index = (uint32_t)n;
	return true;
}

// Copies one quad to the list's quads. index is where it lands.
static bool draw_quad_add(draw_recorder* rec, const draw_quad* quad, uint32_t* index)
{
	draw_list* list = rec->list;
	const size_t n = list->quads.len;
	draw_quad* quads = (draw_quad*)draw_room(rec, rec->quads.p, &rec->quads.len, n, 1, sizeof(draw_quad),
	                                         _Alignof(draw_quad));
	if (quads == NULL)
	{
		return false;
	}
	rec->quads.p = quads;
	quads[n] = *quad;
	list->quads.p = quads;
	list->quads.len = n + 1;
	*index = (uint32_t)n;
	return true;
}

// Copies one transform to the list's transforms. index is where it lands.
static bool draw_transform_add(draw_recorder* rec, const draw_transform* transform, uint32_t* index)
{
	draw_list* list = rec->list;
	const size_t n = list->transforms.len;
	draw_transform* transforms = (draw_transform*)draw_room(rec, rec->transforms.p, &rec->transforms.len, n, 1,
	                                                        sizeof(draw_transform), _Alignof(draw_transform));
	if (transforms == NULL)
	{
		return false;
	}
	rec->transforms.p = transforms;
	transforms[n] = *transform;
	list->transforms.p = transforms;
	list->transforms.len = n + 1;
	*index = (uint32_t)n;
	return true;
}

// Copies one panorama camera to the list's panoramas. index is where it lands.
static bool draw_panorama_add(draw_recorder* rec, const draw_panorama_params* params, uint32_t* index)
{
	draw_list* list = rec->list;
	const size_t n = list->panoramas.len;
	draw_panorama_params* panoramas = (draw_panorama_params*)draw_room(rec, rec->panoramas.p, &rec->panoramas.len, n, 1,
	                                                                   sizeof(draw_panorama_params),
	                                                                   _Alignof(draw_panorama_params));
	if (panoramas == NULL)
	{
		return false;
	}
	rec->panoramas.p = panoramas;
	panoramas[n] = *params;
	list->panoramas.p = panoramas;
	list->panoramas.len = n + 1;
	*index = (uint32_t)n;
	return true;
}

draw_recorder draw_list_begin(draw_list* list, dd_arena* arena)
{
	draw_recorder rec;
	uint32_t generation;
	LD_CHECK(list != NULL && arena != NULL);
	// The arrays were in an arena the owner restores, so none of them is freed here; the table keeps its generation, so
	// its refs from the last recording go stale when it clears. Nothing else of the list is read: it may be new.
	generation = list->texts.generation;
	memset(list, 0, sizeof *list);
	list->texts.generation = generation;
	draw_text_layouts_clear(&list->texts);
	memset(&rec, 0, sizeof rec);
	rec.list = list;
	rec.arena = arena;
	rec.status = DD_OK;
	return rec;
}

void draw_list_owner(draw_recorder* rec, uint64_t owner)
{
	draw_close_span(rec);
	rec->owner = owner;
	draw_open_span(rec);
}

void draw_list_clear(draw_recorder* rec, ld_rect rect, draw_color colour)
{
	draw_emit_rect(rec, DRAW_OP_CLEAR, rect, colour, 0);
}

void draw_list_fill_rect(draw_recorder* rec, ld_rect rect, draw_color colour)
{
	draw_emit_rect(rec, DRAW_OP_FILL_RECT, rect, colour, 0);
}

void draw_list_fill_rounded_rect(draw_recorder* rec, ld_rect rect, int32_t radius, draw_color colour)
{
	draw_emit_rect(rec, DRAW_OP_FILL_ROUNDED_RECT, rect, colour, radius);
}

void draw_list_fill_rect_gradient(draw_recorder* rec, ld_rect rect, draw_color centre, draw_color corner)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_FILL_RECT_GRADIENT);
	cmd.p.gradient.rect = rect;
	cmd.p.gradient.centre = centre;
	cmd.p.gradient.corner = corner;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_fill_border(draw_recorder* rec, ld_rect inside, ld_rect outside, draw_color inner, draw_color outer)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_FILL_BORDER);
	cmd.p.border.inside = inside;
	cmd.p.border.outside = outside;
	cmd.p.border.inner = inner;
	cmd.p.border.outer = outer;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

static int32_t draw_clamp_i64(const int64_t v)
{
	if (v < INT32_MIN)
	{
		return INT32_MIN;
	}
	if (v > INT32_MAX)
	{
		return INT32_MAX;
	}
	return (int32_t)v;
}

// A stroke is the border whose inside rect is the rect moved in by the width on every side.
void draw_list_stroke_rect(draw_recorder* rec, ld_rect rect, int32_t width, draw_color colour)
{
	ld_rect inside;
	LD_CHECK(width >= 0);
	inside.left = draw_clamp_i64((int64_t)rect.left + (int64_t)width);
	inside.top = draw_clamp_i64((int64_t)rect.top + (int64_t)width);
	inside.right = draw_clamp_i64((int64_t)rect.right - (int64_t)width);
	inside.bottom = draw_clamp_i64((int64_t)rect.bottom - (int64_t)width);
	draw_list_fill_border(rec, inside, rect, colour, colour);
}

void draw_list_stroke_rounded_rect(draw_recorder* rec, ld_rect rect, int32_t radius, float width, draw_color colour)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_STROKE_ROUNDED_RECT);
	cmd.p.rounded.rect = rect;
	cmd.p.rounded.colour = colour;
	cmd.p.rounded.radius = radius;
	cmd.p.rounded.width = width;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_fill_shadow(draw_recorder* rec, ld_rect rect, int32_t width, float alpha)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_FILL_SHADOW);
	cmd.p.shadow.rect = rect;
	cmd.p.shadow.width = width;
	cmd.p.shadow.alpha = alpha;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_fill_ellipse(draw_recorder* rec, ld_rect rect, draw_color colour)
{
	draw_emit_rect(rec, DRAW_OP_FILL_ELLIPSE, rect, colour, 0);
}

void draw_list_ellipse(draw_recorder* rec, ld_rect rect, float width, draw_color colour)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_ELLIPSE);
	cmd.p.stroke.rect = rect;
	cmd.p.stroke.colour = colour;
	cmd.p.stroke.width = width;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_fill_triangle(draw_recorder* rec, ld_pointf a, ld_pointf b, ld_pointf c, draw_color colour)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_FILL_TRIANGLE);
	cmd.p.triangle.a = a;
	cmd.p.triangle.b = b;
	cmd.p.triangle.c = c;
	cmd.p.triangle.colour = colour;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_line(draw_recorder* rec, ld_pointf a, ld_pointf b, float width, draw_color colour)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_LINE);
	cmd.p.line.a = a;
	cmd.p.line.b = b;
	cmd.p.line.colour = colour;
	cmd.p.line.width = width;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_polyline(draw_recorder* rec, draw_pointf_view points, float width, draw_color colour)
{
	draw_cmd cmd;
	uint32_t first = 0;
	if (!draw_points_add(rec, points, &first))
	{
		return;
	}
	cmd = draw_cmd_make(DRAW_OP_POLYLINE);
	cmd.first = first;
	cmd.count = (uint32_t)points.len;
	cmd.p.polyline.colour = colour;
	cmd.p.polyline.width = width;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_polygon(draw_recorder* rec, draw_pointf_view outline, const draw_polygon_style* style)
{
	draw_cmd cmd;
	uint32_t first = 0;
	uint32_t index = 0;
	LD_CHECK(style != NULL);
	if (!draw_points_add(rec, outline, &first) || !draw_polygon_add(rec, style, &index))
	{
		return;
	}
	cmd = draw_cmd_make(DRAW_OP_POLYGON);
	cmd.first = first;
	cmd.count = (uint32_t)outline.len;
	cmd.p.polygon.style = index;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_fill_rects(draw_recorder* rec, draw_coloured_rect_view rects)
{
	for (size_t i = 0; i < rects.len; ++i)
	{
		draw_list_fill_rect(rec, rects.p[i].rect, rects.p[i].colour);
	}
}

// Every shadow goes under every bar: all the shadows first, then the bars over them.
void draw_list_bars(draw_recorder* rec, draw_coloured_rect_view bars)
{
	for (size_t i = 0; i < bars.len; ++i)
	{
		const draw_coloured_rect* bar = &bars.p[i];
		if (ld_rect_is_empty(bar->rect) || (int64_t)bar->rect.bottom - bar->rect.top < 2)
		{
			continue;
		}
		draw_emit_rect(rec, DRAW_OP_BAR_SHADOW, bar->rect, bar->colour, 0);
	}
	for (size_t i = 0; i < bars.len; ++i)
	{
		const draw_coloured_rect* bar = &bars.p[i];
		if (!ld_rect_is_empty(bar->rect))
		{
			draw_emit_rect(rec, DRAW_OP_BAR_FACE, bar->rect, bar->colour, 0);
		}
	}
}

void draw_list_text(draw_recorder* rec, const draw_text_layout* layout, ld_point origin, draw_color colour,
                    draw_highlight_view highlights)
{
	draw_cmd cmd;
	draw_text_layout_ref ref;
	uint32_t first = 0;
	dd_status status;
	LD_CHECK(layout != NULL);
	status = draw_text_layouts_add(&rec->list->texts, rec->arena, layout, &ref);
	if (status != DD_OK)
	{
		draw_fail(rec, status);
		return;
	}
	if (!draw_highlights_add(rec, highlights, &first))
	{
		return;
	}
	cmd = draw_cmd_make(DRAW_OP_TEXT);
	cmd.first = first;
	cmd.count = (uint32_t)highlights.len;
	cmd.p.text.layout = ref;
	cmd.p.text.origin = origin;
	cmd.p.text.colour = colour;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_image(draw_recorder* rec, draw_texture_ref texture, ld_rect dst, ld_rect src, int32_t radius,
                     float alpha, draw_sampler sampler)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_IMAGE);
	cmd.sampler = (uint8_t)sampler;
	cmd.p.image.texture = texture;
	cmd.p.image.dst = dst;
	cmd.p.image.src = src;
	cmd.p.image.radius = radius;
	cmd.p.image.alpha = alpha;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_image_quad(draw_recorder* rec, draw_texture_ref texture, const draw_quad* quad, ld_rect src, float alpha,
                          draw_sampler sampler)
{
	draw_cmd cmd;
	uint32_t index = 0;
	LD_CHECK(quad != NULL);
	if (!draw_quad_add(rec, quad, &index))
	{
		return;
	}
	cmd = draw_cmd_make(DRAW_OP_IMAGE_QUAD);
	cmd.sampler = (uint8_t)sampler;
	cmd.first = index;
	cmd.p.quad.texture = texture;
	cmd.p.quad.src = src;
	cmd.p.quad.alpha = alpha;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_image_graded(draw_recorder* rec, draw_texture_ref texture, const draw_quad* quad, ld_rect src,
                            float alpha, draw_sampler sampler, const draw_transform* transform)
{
	draw_cmd cmd;
	uint32_t index = 0;
	uint32_t transform_index = 0;
	LD_CHECK(quad != NULL && transform != NULL);
	if (!draw_quad_add(rec, quad, &index) || !draw_transform_add(rec, transform, &transform_index))
	{
		return;
	}
	cmd = draw_cmd_make(DRAW_OP_IMAGE_GRADED);
	cmd.sampler = (uint8_t)sampler;
	cmd.first = index;
	cmd.p.quad.texture = texture;
	cmd.p.quad.src = src;
	cmd.p.quad.alpha = alpha;
	cmd.p.quad.transform = transform_index;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

void draw_list_panorama(draw_recorder* rec, draw_texture_ref texture, ld_rect dst, const draw_panorama_params* params,
                        float alpha)
{
	draw_cmd cmd;
	uint32_t index = 0;
	LD_CHECK(params != NULL);
	if (!draw_panorama_add(rec, params, &index))
	{
		return;
	}
	cmd = draw_cmd_make(DRAW_OP_PANORAMA);
	cmd.first = index;
	cmd.p.panorama.texture = texture;
	cmd.p.panorama.dst = dst;
	cmd.p.panorama.alpha = alpha;
	(void)draw_emit(rec, cmd); // a refusal fails the recording
}

// The clip depth past DRAW_CLIP_DEPTH is counted but not stored: those pushes were refused, and so are their pops.
void draw_list_clip_push(draw_recorder* rec, ld_rect rect)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_CLIP_PUSH);
	uint32_t open = draw_refused;
	cmd.p.clip.rect = rect;
	if (rec->clip_depth >= DRAW_CLIP_DEPTH)
	{
		draw_fail(rec, DD_LIMIT);
	}
	else
	{
		open = (uint32_t)rec->list->commands.len;
		if (!draw_emit(rec, cmd))
		{
			open = draw_refused;
		}
	}
	if (rec->clip_depth < DRAW_CLIP_DEPTH)
	{
		rec->clip_open[rec->clip_depth] = open;
	}
	++rec->clip_depth;
}

void draw_list_clip_pop(draw_recorder* rec)
{
	uint32_t open;
	LD_CHECK(rec->clip_depth != 0);
	if (rec->clip_depth > DRAW_CLIP_DEPTH)
	{
		--rec->clip_depth;
		return;
	}
	--rec->clip_depth;
	open = rec->clip_open[rec->clip_depth];
	if (open == draw_refused || !draw_emit(rec, draw_cmd_make(DRAW_OP_CLIP_POP)))
	{
		return;
	}
	rec->cmds.p[open].count = (uint32_t)(rec->list->commands.len - 1);
}

// An opacity held to zero to one; a NaN is transparent.
static float draw_layer_opacity(const float v)
{
	if (!(v > 0.0f))
	{
		return 0.0f;
	}
	return v >= 1.0f ? 1.0f : v;
}

// As a clip: a refused push takes its pop with it, and the depth past DRAW_LAYER_DEPTH is counted but not stored.
void draw_list_layer_push(draw_recorder* rec, float opacity, draw_layer_transform transform, draw_sampler sampler)
{
	draw_cmd cmd = draw_cmd_make(DRAW_OP_LAYER_PUSH);
	uint32_t open = draw_refused;
	cmd.sampler = (uint8_t)sampler;
	cmd.p.layer.opacity = draw_layer_opacity(opacity);
	cmd.p.layer.transform = transform;
	if (rec->layer_depth >= DRAW_LAYER_DEPTH)
	{
		draw_fail(rec, DD_LIMIT);
	}
	else
	{
		open = (uint32_t)rec->list->commands.len;
		if (!draw_emit(rec, cmd))
		{
			open = draw_refused;
		}
	}
	if (rec->layer_depth < DRAW_LAYER_DEPTH)
	{
		rec->layer_open[rec->layer_depth] = open;
		rec->layer_clip[rec->layer_depth] = rec->clip_depth;
	}
	++rec->layer_depth;
}

void draw_list_layer_pop(draw_recorder* rec)
{
	uint32_t open;
	LD_CHECK(rec->layer_depth != 0);
	if (rec->layer_depth > DRAW_LAYER_DEPTH)
	{
		--rec->layer_depth;
		return;
	}
	LD_CHECK(rec->clip_depth == rec->layer_clip[rec->layer_depth - 1]);
	--rec->layer_depth;
	open = rec->layer_open[rec->layer_depth];
	if (open == draw_refused || !draw_emit(rec, draw_cmd_make(DRAW_OP_LAYER_POP)))
	{
		return;
	}
	rec->cmds.p[open].count = (uint32_t)(rec->list->commands.len - 1);
}

dd_status draw_list_end(draw_recorder* rec)
{
	LD_CHECK(rec->clip_depth == 0);
	LD_CHECK(rec->layer_depth == 0);
	draw_close_span(rec);
	return rec->status;
}

draw_cmd_view draw_list_commands(const draw_list* list)
{
	return list->commands;
}

draw_span_view draw_list_spans(const draw_list* list)
{
	return list->spans;
}

// ---- A command's side arrays ----------------------------------------------------------------------------------------

static draw_pointf_view draw_points_of(const draw_list* list, uint32_t first, uint32_t count)
{
	draw_pointf_view view;
	LD_CHECK((size_t)first <= list->points.len && (size_t)count <= list->points.len - first);
	view.p = count != 0 ? list->points.p + first : NULL;
	view.len = count;
	return view;
}

static draw_highlight_view draw_highlights_of(const draw_list* list, uint32_t first, uint32_t count)
{
	draw_highlight_view view;
	LD_CHECK((size_t)first <= list->highlights.len && (size_t)count <= list->highlights.len - first);
	view.p = count != 0 ? list->highlights.p + first : NULL;
	view.len = count;
	return view;
}

static const draw_polygon_style* draw_polygon_at(const draw_list* list, uint32_t index)
{
	LD_CHECK((size_t)index < list->polygons.len);
	return &list->polygons.p[index];
}

static const draw_quad* draw_quad_at(const draw_list* list, uint32_t index)
{
	LD_CHECK((size_t)index < list->quads.len);
	return &list->quads.p[index];
}

static const draw_transform* draw_transform_at(const draw_list* list, uint32_t index)
{
	LD_CHECK((size_t)index < list->transforms.len);
	return &list->transforms.p[index];
}

static const draw_panorama_params* draw_panorama_at(const draw_list* list, uint32_t index)
{
	LD_CHECK((size_t)index < list->panoramas.len);
	return &list->panoramas.p[index];
}

draw_pointf_view draw_list_points(const draw_list* list, const draw_cmd* cmd)
{
	LD_CHECK(cmd->op == DRAW_OP_POLYLINE || cmd->op == DRAW_OP_POLYGON);
	return draw_points_of(list, cmd->first, cmd->count);
}

draw_highlight_view draw_list_highlights(const draw_list* list, const draw_cmd* cmd)
{
	LD_CHECK(cmd->op == DRAW_OP_TEXT);
	return draw_highlights_of(list, cmd->first, cmd->count);
}

const draw_polygon_style* draw_list_polygon_style(const draw_list* list, const draw_cmd* cmd)
{
	LD_CHECK(cmd->op == DRAW_OP_POLYGON);
	return draw_polygon_at(list, cmd->p.polygon.style);
}

const draw_quad* draw_list_quad(const draw_list* list, const draw_cmd* cmd)
{
	LD_CHECK(cmd->op == DRAW_OP_IMAGE_QUAD || cmd->op == DRAW_OP_IMAGE_GRADED);
	return draw_quad_at(list, cmd->first);
}

const draw_transform* draw_list_transform(const draw_list* list, const draw_cmd* cmd)
{
	LD_CHECK(cmd->op == DRAW_OP_IMAGE_GRADED);
	return draw_transform_at(list, cmd->p.quad.transform);
}

const draw_panorama_params* draw_list_panorama_params(const draw_list* list, const draw_cmd* cmd)
{
	LD_CHECK(cmd->op == DRAW_OP_PANORAMA);
	return draw_panorama_at(list, cmd->first);
}

const draw_text_layout* draw_list_layout(const draw_list* list, const draw_cmd* cmd)
{
	LD_CHECK(cmd->op == DRAW_OP_TEXT);
	return draw_text_layouts_get(&list->texts, cmd->p.text.layout);
}

// ---- Comparing spans ------------------------------------------------------------------------------------------------

// Floats compare with ==, so a NaN is unequal even to itself.

static bool draw_colour_equal(draw_color a, draw_color b)
{
	return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static bool draw_pointf_equal(ld_pointf a, ld_pointf b)
{
	return a.x == b.x && a.y == b.y;
}

static bool draw_point_equal(ld_point a, ld_point b)
{
	return a.x == b.x && a.y == b.y;
}

static bool draw_rect_equal(ld_rect a, ld_rect b)
{
	return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

static bool draw_texture_equal(draw_texture_ref a, draw_texture_ref b)
{
	return a.index == b.index && a.generation == b.generation;
}

static bool draw_paint_equal(const draw_paint* a, const draw_paint* b)
{
	return a->kind == b->kind && draw_pointf_equal(a->from, b->from) && draw_pointf_equal(a->to, b->to) &&
	       a->radius == b->radius && draw_colour_equal(a->from_colour, b->from_colour) &&
	       draw_colour_equal(a->to_colour, b->to_colour);
}

static bool draw_polygon_equal(const draw_polygon_style* a, const draw_polygon_style* b)
{
	return draw_paint_equal(&a->fill, &b->fill) && draw_colour_equal(a->border, b->border) &&
	       a->border_width == b->border_width && a->crisp == b->crisp;
}

static bool draw_quad_equal(const draw_quad* a, const draw_quad* b)
{
	return draw_pointf_equal(a->a, b->a) && draw_pointf_equal(a->b, b->b) && draw_pointf_equal(a->c, b->c) &&
	       draw_pointf_equal(a->d, b->d);
}

static bool draw_transform_equal(const draw_transform* a, const draw_transform* b)
{
	for (size_t i = 0; i < DRAW_TRANSFORM_CURVE_LEN; ++i)
	{
		if (a->curve[i] != b->curve[i])
		{
			return false;
		}
	}
	return a->perspective_horizontal == b->perspective_horizontal &&
	       a->perspective_vertical == b->perspective_vertical && a->saturation == b->saturation &&
	       a->vibrance == b->vibrance && a->red_gain == b->red_gain && a->green_gain == b->green_gain &&
	       a->blue_gain == b->blue_gain && a->has_perspective == b->has_perspective &&
	       a->has_color_changes == b->has_color_changes;
}

static bool draw_highlight_equal(const draw_text_highlight* a, const draw_text_highlight* b)
{
	return a->offset == b->offset && a->length == b->length && draw_colour_equal(a->colour, b->colour);
}

static bool draw_points_equal(draw_pointf_view a, draw_pointf_view b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (!draw_pointf_equal(a.p[i], b.p[i]))
		{
			return false;
		}
	}
	return true;
}

static bool draw_highlights_equal(draw_highlight_view a, draw_highlight_view b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (!draw_highlight_equal(&a.p[i], &b.p[i]))
		{
			return false;
		}
	}
	return true;
}

// Whether pop lies after push and inside the span that holds the push.
static bool draw_pop_in(draw_span span, size_t push, size_t pop)
{
	return pop > push && pop >= span.first && pop - span.first < span.count;
}

// A push's count is the index of its pop in its own list. When the pop lies in the push's span, the two pops are
// compared by how far past their pushes they lie. When it lies in a later span (a box pops its clip after its
// children), the push's rect, which the caller has compared, is its content here, and the pop is compared by the span
// that holds it.
static bool draw_clip_equal(const draw_list* la, size_t ia, draw_span sa, const draw_list* lb, size_t ib, draw_span sb)
{
	const size_t pop_a = la->commands.p[ia].count;
	const size_t pop_b = lb->commands.p[ib].count;
	const bool inside_a = draw_pop_in(sa, ia, pop_a);
	const bool inside_b = draw_pop_in(sb, ib, pop_b);
	if (inside_a != inside_b)
	{
		return false;
	}
	return !inside_a || pop_a - ia == pop_b - ib;
}

static bool draw_panorama_equal(const draw_panorama_params* a, const draw_panorama_params* b)
{
	return a->yaw == b->yaw && a->pitch == b->pitch && a->tan_half_fov == b->tan_half_fov && a->aspect == b->aspect &&
	       a->longitude_left == b->longitude_left && a->u_scale == b->u_scale && a->latitude_top == b->latitude_top &&
	       a->v_scale == b->v_scale && a->wraps == b->wraps;
}

static bool draw_layer_transform_equal(const draw_layer_transform* a, const draw_layer_transform* b)
{
	return a->scale_x == b->scale_x && a->scale_y == b->scale_y && a->offset_x == b->offset_x &&
	       a->offset_y == b->offset_y;
}

static bool draw_cmd_equal(const draw_list* la, size_t ia, draw_span sa, const draw_list* lb, size_t ib, draw_span sb)
{
	const draw_cmd* a = &la->commands.p[ia];
	const draw_cmd* b = &lb->commands.p[ib];
	if (a->op != b->op || a->sampler != b->sampler)
	{
		return false;
	}
	switch ((draw_op)a->op)
	{
	case DRAW_OP_CLEAR:
	case DRAW_OP_FILL_RECT:
	case DRAW_OP_FILL_ROUNDED_RECT:
	case DRAW_OP_BAR_SHADOW:
	case DRAW_OP_BAR_FACE:
	case DRAW_OP_FILL_ELLIPSE:
		return draw_rect_equal(a->p.rect.rect, b->p.rect.rect) &&
		       draw_colour_equal(a->p.rect.colour, b->p.rect.colour) && a->p.rect.radius == b->p.rect.radius;
	case DRAW_OP_STROKE_ROUNDED_RECT:
		return draw_rect_equal(a->p.rounded.rect, b->p.rounded.rect) &&
		       draw_colour_equal(a->p.rounded.colour, b->p.rounded.colour) &&
		       a->p.rounded.radius == b->p.rounded.radius && a->p.rounded.width == b->p.rounded.width;
	case DRAW_OP_FILL_RECT_GRADIENT:
		return draw_rect_equal(a->p.gradient.rect, b->p.gradient.rect) &&
		       draw_colour_equal(a->p.gradient.centre, b->p.gradient.centre) &&
		       draw_colour_equal(a->p.gradient.corner, b->p.gradient.corner);
	case DRAW_OP_FILL_BORDER:
		return draw_rect_equal(a->p.border.inside, b->p.border.inside) &&
		       draw_rect_equal(a->p.border.outside, b->p.border.outside) &&
		       draw_colour_equal(a->p.border.inner, b->p.border.inner) &&
		       draw_colour_equal(a->p.border.outer, b->p.border.outer);
	case DRAW_OP_FILL_SHADOW:
		return draw_rect_equal(a->p.shadow.rect, b->p.shadow.rect) && a->p.shadow.width == b->p.shadow.width &&
		       a->p.shadow.alpha == b->p.shadow.alpha;
	case DRAW_OP_ELLIPSE:
		return draw_rect_equal(a->p.stroke.rect, b->p.stroke.rect) &&
		       draw_colour_equal(a->p.stroke.colour, b->p.stroke.colour) && a->p.stroke.width == b->p.stroke.width;
	case DRAW_OP_FILL_TRIANGLE:
		return draw_pointf_equal(a->p.triangle.a, b->p.triangle.a) &&
		       draw_pointf_equal(a->p.triangle.b, b->p.triangle.b) &&
		       draw_pointf_equal(a->p.triangle.c, b->p.triangle.c) &&
		       draw_colour_equal(a->p.triangle.colour, b->p.triangle.colour);
	case DRAW_OP_LINE:
		return draw_pointf_equal(a->p.line.a, b->p.line.a) && draw_pointf_equal(a->p.line.b, b->p.line.b) &&
		       draw_colour_equal(a->p.line.colour, b->p.line.colour) && a->p.line.width == b->p.line.width;
	case DRAW_OP_POLYLINE:
		return draw_colour_equal(a->p.polyline.colour, b->p.polyline.colour) &&
		       a->p.polyline.width == b->p.polyline.width &&
		       draw_points_equal(draw_points_of(la, a->first, a->count), draw_points_of(lb, b->first, b->count));
	case DRAW_OP_POLYGON:
		return draw_points_equal(draw_points_of(la, a->first, a->count), draw_points_of(lb, b->first, b->count)) &&
		       draw_polygon_equal(draw_polygon_at(la, a->p.polygon.style), draw_polygon_at(lb, b->p.polygon.style));
	case DRAW_OP_TEXT:
		return draw_point_equal(a->p.text.origin, b->p.text.origin) &&
		       draw_colour_equal(a->p.text.colour, b->p.text.colour) &&
		       draw_highlights_equal(draw_highlights_of(la, a->first, a->count),
		                             draw_highlights_of(lb, b->first, b->count)) &&
		       draw_text_layouts_equal(&la->texts, a->p.text.layout, &lb->texts, b->p.text.layout);
	case DRAW_OP_IMAGE:
		return draw_texture_equal(a->p.image.texture, b->p.image.texture) &&
		       draw_rect_equal(a->p.image.dst, b->p.image.dst) && draw_rect_equal(a->p.image.src, b->p.image.src) &&
		       a->p.image.radius == b->p.image.radius && a->p.image.alpha == b->p.image.alpha;
	case DRAW_OP_IMAGE_QUAD:
		return draw_texture_equal(a->p.quad.texture, b->p.quad.texture) &&
		       draw_rect_equal(a->p.quad.src, b->p.quad.src) && a->p.quad.alpha == b->p.quad.alpha &&
		       draw_quad_equal(draw_quad_at(la, a->first), draw_quad_at(lb, b->first));
	case DRAW_OP_IMAGE_GRADED:
		return draw_texture_equal(a->p.quad.texture, b->p.quad.texture) &&
		       draw_rect_equal(a->p.quad.src, b->p.quad.src) && a->p.quad.alpha == b->p.quad.alpha &&
		       draw_quad_equal(draw_quad_at(la, a->first), draw_quad_at(lb, b->first)) &&
		       draw_transform_equal(draw_transform_at(la, a->p.quad.transform),
		                            draw_transform_at(lb, b->p.quad.transform));
	case DRAW_OP_PANORAMA:
		return draw_texture_equal(a->p.panorama.texture, b->p.panorama.texture) &&
		       draw_rect_equal(a->p.panorama.dst, b->p.panorama.dst) && a->p.panorama.alpha == b->p.panorama.alpha &&
		       draw_panorama_equal(draw_panorama_at(la, a->first), draw_panorama_at(lb, b->first));
	case DRAW_OP_CLIP_PUSH:
		return draw_rect_equal(a->p.clip.rect, b->p.clip.rect) && draw_clip_equal(la, ia, sa, lb, ib, sb);
	case DRAW_OP_CLIP_POP: return true;
	case DRAW_OP_LAYER_PUSH:
		return a->p.layer.opacity == b->p.layer.opacity &&
		       draw_layer_transform_equal(&a->p.layer.transform, &b->p.layer.transform) &&
		       draw_clip_equal(la, ia, sa, lb, ib, sb);
	case DRAW_OP_LAYER_POP: return true;
	}
	ld_trap("draw list holds an unknown op", __FILE__, __LINE__);
}

bool draw_list_span_equal(const draw_list* list_a, draw_span a, const draw_list* list_b, draw_span b)
{
	LD_CHECK((size_t)a.first <= list_a->commands.len && (size_t)a.count <= list_a->commands.len - a.first);
	LD_CHECK((size_t)b.first <= list_b->commands.len && (size_t)b.count <= list_b->commands.len - b.first);
	if (a.count != b.count)
	{
		return false;
	}
	for (uint32_t i = 0; i < a.count; ++i)
	{
		if (!draw_cmd_equal(list_a, (size_t)a.first + i, a, list_b, (size_t)b.first + i, b))
		{
			return false;
		}
	}
	return true;
}
