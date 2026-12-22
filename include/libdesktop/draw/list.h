// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the draw list, draw's one seam between what is drawn and what draws it. A list is plain data: fixed-size
// tagged commands, with their side arrays addressed by first and count, all held in the arena it was recorded into - a
// window's frame arena, reset every frame. It holds no pointer to the caller's memory but the text layouts it names,
// which live in the same arena: colours and points are copied in, and textures are named by ref. Each command carries
// the id of the node it belongs to, and the spans of one id are recorded as they are emitted, so a consumer compares a
// node's commands with the last frame's to find what changed. A recorder builds a list and holds the arena only while
// it builds. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_LIST_H
#define LIBDESKTOP_DRAW_LIST_H

#include "libdesktop/base.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/grade.h"
#include "libdesktop/draw/paint.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DRAW_CLIP_DEPTH = 64, /* the most clips a recording may nest */
	DRAW_LAYER_DEPTH = 8  /* the most layers a recording may nest */
};

/* The commands, each recorded by the draw_list_* function of its name. A command's side arrays are named by its
   payload and its first and count: its points, highlights, polygon style, quad and transform. A CLIP_PUSH's and a
   LAYER_PUSH's count is the index of its pop; the pops carry nothing. */
typedef enum draw_op
{
	DRAW_OP_CLEAR = 1,                /* rect: the rect written with the colour, its alpha too, unconditionally */
	DRAW_OP_FILL_RECT = 2,            /* rect: the colour blended over the rect */
	DRAW_OP_FILL_ROUNDED_RECT = 3,    /* rect: the rect with corners of the radius */
	DRAW_OP_FILL_RECT_GRADIENT = 4,   /* gradient: the centre colour at the middle, the corner's at the corners */
	DRAW_OP_FILL_BORDER = 5,          /* border: the ring between the inside and outside rects, inner to outer */
	DRAW_OP_FILL_SHADOW = 6,          /* shadow: a soft black shadow in the width inside the rect, of the alpha */
	DRAW_OP_FILL_ELLIPSE = 7,         /* rect: the ellipse the rect bounds */
	DRAW_OP_ELLIPSE = 8,              /* stroke: the ellipse's outline, of the width */
	DRAW_OP_FILL_TRIANGLE = 9,        /* triangle */
	DRAW_OP_LINE = 10,                /* line: a stroke of the width between two points */
	DRAW_OP_POLYLINE = 11,            /* polyline: points by first and count, each segment stroked */
	DRAW_OP_POLYGON = 12,             /* polygon: points by first and count, the style by index */
	DRAW_OP_TEXT = 13,                /* text: a layout of the list's table at an origin; highlights by first, count */
	DRAW_OP_IMAGE = 14,               /* image: a texture into the rect, cropped to src where src is not empty */
	DRAW_OP_IMAGE_QUAD = 15,          /* quad: a texture on the quad (by first), cropped to src */
	DRAW_OP_IMAGE_GRADED = 16,        /* quad: as IMAGE_QUAD, through the transform (by index) */
	DRAW_OP_PANORAMA = 17,            /* panorama: an equirectangular texture as the sphere its camera sees */
	DRAW_OP_CLIP_PUSH = 18,           /* clip: the rect clips what follows, up to the matching pop */
	DRAW_OP_CLIP_POP = 19,            /* nothing: it closes its push */
	DRAW_OP_LAYER_PUSH = 20,          /* layer: what follows up to its pop, drawn apart, composited at its opacity */
	DRAW_OP_LAYER_POP = 21,           /* nothing: it closes its push */
	DRAW_OP_BAR_SHADOW = 22,          /* rect: a raised bar's shadow, glass on a GPU, soft in software */
	DRAW_OP_BAR_FACE = 23,            /* rect: a raised bar's face, after every shadow of its group */
	DRAW_OP_STROKE_ROUNDED_RECT = 24, /* rounded: the ring of the width inside a rect with corners of the radius */
} draw_op;

/* CLEAR, FILL_RECT, FILL_ROUNDED_RECT, FILL_ELLIPSE, BAR_SHADOW and BAR_FACE. The radius is zero but for the rounded
   rect's. */
typedef struct draw_rect_op
{
	ld_rect rect;
	draw_color colour;
	int32_t radius;
} draw_rect_op;

typedef struct draw_gradient_op
{
	ld_rect rect;
	draw_color centre;
	draw_color corner;
} draw_gradient_op;

typedef struct draw_border_op
{
	ld_rect inside;
	ld_rect outside;
	draw_color inner;
	draw_color outer;
} draw_border_op;

typedef struct draw_shadow_op
{
	ld_rect rect;
	int32_t width;
	float alpha;
} draw_shadow_op;

typedef struct draw_stroke_op
{
	ld_rect rect;
	draw_color colour;
	float width;
} draw_stroke_op;

/* The ring between the rect, with corners of the radius, and the rect moved in by the width on every side, with
   corners of the radius less the width; anti-aliased as a rounded fill is. */
typedef struct draw_rounded_stroke_op
{
	ld_rect rect;
	draw_color colour;
	int32_t radius;
	float width;
} draw_rounded_stroke_op;

typedef struct draw_triangle_op
{
	ld_pointf a;
	ld_pointf b;
	ld_pointf c;
	draw_color colour;
} draw_triangle_op;

typedef struct draw_line_op
{
	ld_pointf a;
	ld_pointf b;
	draw_color colour;
	float width;
} draw_line_op;

typedef struct draw_polyline_op
{
	draw_color colour;
	float width;
} draw_polyline_op;

typedef struct draw_polygon_op
{
	uint32_t style; /* an index into the list's polygon styles */
} draw_polygon_op;

typedef struct draw_text_op
{
	draw_text_layout_ref layout; /* in the list's own table */
	ld_point origin;
	draw_color colour;
} draw_text_op;

/* A texture's radius is kept and compared, and not applied: a backend draws the texture square. */
typedef struct draw_image_op
{
	draw_texture_ref texture;
	ld_rect dst;
	ld_rect src; /* empty for the whole texture */
	int32_t radius;
	float alpha;
} draw_image_op;

typedef struct draw_quad_op
{
	draw_texture_ref texture;
	ld_rect src;
	float alpha;
	uint32_t transform; /* an index into the list's transforms, for IMAGE_GRADED; zero otherwise */
} draw_quad_op;

/* The camera a panorama is drawn through: what inverts a destination pixel onto the sphere. */
typedef struct draw_panorama_params
{
	float yaw;
	float pitch;
	float tan_half_fov;
	float aspect;
	float longitude_left;
	float u_scale;
	float latitude_top;
	float v_scale;
	bool wraps; /* the panorama is a whole turn: it decides the addressing, not the arithmetic */
} draw_panorama_params;

/* A panorama's camera is in the list's panoramas, at the command's first, so the camera does not size every command. */
typedef struct draw_panorama_op
{
	draw_texture_ref texture;
	ld_rect dst;
	float alpha;
} draw_panorama_op;

typedef struct draw_clip_op
{
	ld_rect rect;
} draw_clip_op;

/* A layer's transform, from the coordinates its content is drawn in to the target's: the content is scaled about the
   origin by scale, then moved by offset. The scale must be positive and finite, else the layer draws nothing. An
   upright transform lands the layer on whole pixels: the edges of its bounds round to the nearest pixel, halves up. */
typedef struct draw_layer_transform
{
	float scale_x;
	float scale_y;
	float offset_x;
	float offset_y;
} draw_layer_transform;

typedef struct draw_layer_op
{
	float opacity; /* from zero, transparent, to one, opaque */
	draw_layer_transform transform;
} draw_layer_op;

/* The payload of a command: the member its op names, and only that one. */
typedef union draw_payload
{
	draw_rect_op rect;
	draw_gradient_op gradient;
	draw_border_op border;
	draw_shadow_op shadow;
	draw_stroke_op stroke;
	draw_rounded_stroke_op rounded;
	draw_triangle_op triangle;
	draw_line_op line;
	draw_polyline_op polyline;
	draw_polygon_op polygon;
	draw_text_op text;
	draw_image_op image;
	draw_quad_op quad;
	draw_panorama_op panorama;
	draw_clip_op clip;
	draw_layer_op layer;
} draw_payload;

/* One command, a fixed-size record. owner is the id of its node, zero when it has none. */
typedef struct draw_cmd
{
	uint64_t owner;
	uint8_t op;      /* a draw_op */
	uint8_t sampler; /* a draw_sampler, for the image commands and a layer */
	uint16_t reserved;
	uint32_t first; /* where its side array starts: points, highlights, the quad, or the panorama's camera */
	uint32_t count; /* how many elements it has; for a push, the index of its pop */
	draw_payload p;
} draw_cmd;

/* The commands emitted for one owner in one run: the commands first to first + count - 1 carry owner. A node that
   paints in two runs, before and after its children, has two spans. */
typedef struct draw_span
{
	uint64_t owner;
	uint32_t first;
	uint32_t count;
} draw_span;

/* A quad in the target's pixels: its corners top left, top right, bottom right and bottom left. */
typedef struct draw_quad
{
	ld_pointf a;
	ld_pointf b;
	ld_pointf c;
	ld_pointf d;
} draw_quad;

/* A rect with its colour: a flat fill, or a raised bar. */
typedef struct draw_coloured_rect
{
	ld_rect rect;
	draw_color colour;
} draw_coloured_rect;

typedef struct draw_cmd_view
{
	const draw_cmd* p;
	size_t len;
} draw_cmd_view;

typedef struct draw_cmd_slice
{
	draw_cmd* p;
	size_t len;
} draw_cmd_slice;

typedef struct draw_span_view
{
	const draw_span* p;
	size_t len;
} draw_span_view;

typedef struct draw_span_slice
{
	draw_span* p;
	size_t len;
} draw_span_slice;

typedef struct draw_pointf_view
{
	const ld_pointf* p;
	size_t len;
} draw_pointf_view;

typedef struct draw_pointf_slice
{
	ld_pointf* p;
	size_t len;
} draw_pointf_slice;

typedef struct draw_highlight_slice
{
	draw_text_highlight* p;
	size_t len;
} draw_highlight_slice;

typedef struct draw_polygon_style_view
{
	const draw_polygon_style* p;
	size_t len;
} draw_polygon_style_view;

typedef struct draw_polygon_style_slice
{
	draw_polygon_style* p;
	size_t len;
} draw_polygon_style_slice;

typedef struct draw_quad_view
{
	const draw_quad* p;
	size_t len;
} draw_quad_view;

typedef struct draw_quad_slice
{
	draw_quad* p;
	size_t len;
} draw_quad_slice;

typedef struct draw_transform_view
{
	const draw_transform* p;
	size_t len;
} draw_transform_view;

typedef struct draw_transform_slice
{
	draw_transform* p;
	size_t len;
} draw_transform_slice;

typedef struct draw_panorama_params_view
{
	const draw_panorama_params* p;
	size_t len;
} draw_panorama_params_view;

typedef struct draw_panorama_params_slice
{
	draw_panorama_params* p;
	size_t len;
} draw_panorama_params_slice;

typedef struct draw_coloured_rect_view
{
	const draw_coloured_rect* p;
	size_t len;
} draw_coloured_rect_view;

/* A list: read-only views of what was recorded, in the arena it was recorded into. All-zero is an empty list. The
   caller restores that arena to drop it, and draw_list_begin starts it again. The text table is embedded, so it is
   cleared with the list. */
typedef struct draw_list
{
	draw_cmd_view commands;
	draw_span_view spans;
	draw_pointf_view points;
	draw_highlight_view highlights;
	draw_polygon_style_view polygons;
	draw_quad_view quads;
	draw_transform_view transforms;
	draw_panorama_params_view panoramas;
	draw_text_layouts texts;
	/* The recording failed - an append refused, or a nesting past its depth - and the list is incomplete. */
	bool failed;
} draw_list;

/* The state of a recording. It is transient: it holds the arena and the room of the list's arrays, each a slice of
   their capacity, while the list is built, and nothing once it is done. */
typedef struct draw_recorder
{
	draw_list* list;
	dd_arena* arena;
	uint64_t owner;
	bool span_open;
	dd_status status; /* the first failure */
	draw_cmd_slice cmds;
	draw_span_slice spans;
	draw_pointf_slice points;
	draw_highlight_slice highlights;
	draw_polygon_style_slice polygons;
	draw_quad_slice quads;
	draw_transform_slice transforms;
	draw_panorama_params_slice panoramas;
	uint32_t clip_depth;
	uint32_t clip_open[DRAW_CLIP_DEPTH];
	/* Layers: the depth, each open layer's push index (or the refused marker), and the clip depth it was pushed at,
	   which its pop must find again: a clip may not cross a layer's edge. */
	uint32_t layer_depth;
	uint32_t layer_open[DRAW_LAYER_DEPTH];
	uint32_t layer_clip[DRAW_LAYER_DEPTH];
} draw_recorder;

/* Starts a recording into list, out of arena, which must outlive the list. The list is emptied and its text table
   cleared, so its generation rises: refs from the last recording are stale. Nothing else of the list is read, so it
   may be new. The arena is the caller's, to restore when the frame is done. */
draw_recorder draw_list_begin(draw_list* list, dd_arena* arena);

/* Stamps the commands that follow with owner. Each call opens a new span, even for the same owner. */
void draw_list_owner(draw_recorder* rec, uint64_t owner);

/* Each records one command. Nothing is checked for drawing - an empty rect, a zero alpha, a stale texture draw
   nothing - and a refused append fails the list, which draw_list_end reports. */
void draw_list_clear(draw_recorder* rec, ld_rect rect, draw_color colour);
void draw_list_fill_rect(draw_recorder* rec, ld_rect rect, draw_color colour);
void draw_list_fill_rounded_rect(draw_recorder* rec, ld_rect rect, int32_t radius, draw_color colour);
void draw_list_fill_rect_gradient(draw_recorder* rec, ld_rect rect, draw_color centre, draw_color corner);
void draw_list_fill_border(draw_recorder* rec, ld_rect inside, ld_rect outside, draw_color inner, draw_color outer);
/* A rect's outline: a border of the width inside it, in one colour. width is not negative. */
void draw_list_stroke_rect(draw_recorder* rec, ld_rect rect, int32_t width, draw_color colour);
/* A rounded rect's outline: the ring of the width inside it, its corners of the radius. */
void draw_list_stroke_rounded_rect(draw_recorder* rec, ld_rect rect, int32_t radius, float width, draw_color colour);
void draw_list_fill_shadow(draw_recorder* rec, ld_rect rect, int32_t width, float alpha);
void draw_list_fill_ellipse(draw_recorder* rec, ld_rect rect, draw_color colour);
void draw_list_ellipse(draw_recorder* rec, ld_rect rect, float width, draw_color colour);
void draw_list_fill_triangle(draw_recorder* rec, ld_pointf a, ld_pointf b, ld_pointf c, draw_color colour);
void draw_list_line(draw_recorder* rec, ld_pointf a, ld_pointf b, float width, draw_color colour);
/* The points are copied. */
void draw_list_polyline(draw_recorder* rec, draw_pointf_view points, float width, draw_color colour);
/* The outline and the style are copied. */
void draw_list_polygon(draw_recorder* rec, draw_pointf_view outline, const draw_polygon_style* style);
/* Flat fills, one FILL_RECT each. */
void draw_list_fill_rects(draw_recorder* rec, draw_coloured_rect_view rects);
/* Raised bars: first the shadows of the bars at least two rows tall, then every bar's face. A backend draws its own
   material from the slot and colour: glass on a GPU, a soft shadow and a gradient in software. */
void draw_list_bars(draw_recorder* rec, draw_coloured_rect_view bars);

/* A text layout at origin in colour, with the highlights, copied, recolouring the glyphs they cover. The layout is
   added to the list's table, so it must live as long as the list: in the same arena, or one that outlives it. */
void draw_list_text(draw_recorder* rec, const draw_text_layout* layout, ld_point origin, draw_color colour,
                    draw_highlight_view highlights);

/* A texture into dst, cropped to src (empty for the whole texture), with corners of the radius (kept, not applied) and
   alpha, sampled by sampler where it is scaled. */
void draw_list_image(draw_recorder* rec, draw_texture_ref texture, ld_rect dst, ld_rect src, int32_t radius,
                     float alpha, draw_sampler sampler);
/* A texture on a quad, cropped to src; the quad is copied. */
void draw_list_image_quad(draw_recorder* rec, draw_texture_ref texture, const draw_quad* quad, ld_rect src, float alpha,
                          draw_sampler sampler);
/* As draw_list_image_quad, through transform, which is copied. */
void draw_list_image_graded(draw_recorder* rec, draw_texture_ref texture, const draw_quad* quad, ld_rect src,
                            float alpha, draw_sampler sampler, const draw_transform* transform);
/* An upright packed or wide equirectangular texture drawn into dst through the camera in params, which is copied, at
   alpha. */
void draw_list_panorama(draw_recorder* rec, draw_texture_ref texture, ld_rect dst, const draw_panorama_params* params,
                        float alpha);

/* A clip that holds until its pop. Clips nest to DRAW_CLIP_DEPTH; a deeper push fails the list with DD_LIMIT, and its
   pop is taken with it. */
void draw_list_clip_push(draw_recorder* rec, ld_rect rect);
void draw_list_clip_pop(draw_recorder* rec);

/* The identity transform: a layer's content lands where it was drawn. */
static inline draw_layer_transform draw_layer_identity(void)
{
	draw_layer_transform t;
	t.scale_x = 1.0f;
	t.scale_y = 1.0f;
	t.offset_x = 0.0f;
	t.offset_y = 0.0f;
	return t;
}

/* Opens a layer. What is drawn up to its matching pop goes to a group of its own, transparent to start, and the group
   is then composited into what lies beneath it: each pixel of the group is blended over the target at opacity, times
   its own alpha, so the group fades as one, not each command apart. Opacity is held to zero to one, and a NaN is zero.
   The group's pixels land where transform puts them, resampled by sampler where the transform scales them; an upright
   transform with no scale copies them whole. A layer may contain layers, to DRAW_LAYER_DEPTH; a deeper push fails the
   list with DD_LIMIT. Clips may not cross a layer's edge: each clip opened inside a layer is closed in it. */
void draw_list_layer_push(draw_recorder* rec, float opacity, draw_layer_transform transform, draw_sampler sampler);
void draw_list_layer_pop(draw_recorder* rec);

/* Ends the recording: the first failure, DD_NO_MEMORY when an append was refused or DD_LIMIT for a nesting past its
   depth or an array past UINT32_MAX, and the list is incomplete. A clip or layer left open, a pop with no push, or a
   clip that crosses a layer's edge is a bug in the caller and traps. */
dd_status draw_list_end(draw_recorder* rec);

/* The list's commands, in the order they were emitted. */
draw_cmd_view draw_list_commands(const draw_list* list);
/* The list's spans, in the order they were opened. */
draw_span_view draw_list_spans(const draw_list* list);

/* A command's side arrays, for a backend that draws the list: each traps for a command of another op or one whose
   array lies outside the list. The points of a POLYLINE or POLYGON; the highlights of a TEXT; the style of a POLYGON;
   the quad of an IMAGE_QUAD or IMAGE_GRADED; the transform of an IMAGE_GRADED; the camera of a PANORAMA; the layout of
   a TEXT, null when its ref is stale. Each lives as long as the list. */
draw_pointf_view draw_list_points(const draw_list* list, const draw_cmd* cmd);
draw_highlight_view draw_list_highlights(const draw_list* list, const draw_cmd* cmd);
const draw_polygon_style* draw_list_polygon_style(const draw_list* list, const draw_cmd* cmd);
const draw_quad* draw_list_quad(const draw_list* list, const draw_cmd* cmd);
const draw_transform* draw_list_transform(const draw_list* list, const draw_cmd* cmd);
const draw_panorama_params* draw_list_panorama_params(const draw_list* list, const draw_cmd* cmd);
const draw_text_layout* draw_list_layout(const draw_list* list, const draw_cmd* cmd);

/* Whether span a of list_a and span b of list_b hold the same commands: the same count and, command by command, the
   same operation and values, with side arrays compared by content and texts by draw_text_layouts_equal. A different
   count is unequal. The owners are not compared: a caller that matches spans by owner compares those itself. */
bool draw_list_span_equal(const draw_list* list_a, draw_span a, const draw_list* list_b, draw_span b);

#ifdef __cplusplus
}
#endif

#endif
