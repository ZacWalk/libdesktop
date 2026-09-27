// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the replay of a draw list into a picture. Each text the damage reaches is made resident and its glyph quads
// made, on the calling thread, before any band runs; then each command's reach is worked out, each layer's group is
// rendered, and the bands of the damage replay as tasks of the caller's dispatch, one task a band, each on a worker
// whose scratch is its own. A band replays, in order, every command whose reach meets its clip, with the clips the list
// pushes. A command passed over where its reach misses the clip changes no pixel, since every primitive writes only
// inside its clip.

#include "libdesktop/draw/raster.h"

#include "canvas.h"
#include "libdesktop/draw/replay.h"
#include "panorama.h"
#include "text_place.h"
#include "textures_internal.h"
#include "yuv.h"

#include <math.h>
#include <string.h>

enum
{
	DRAW_RASTER_BAND_BYTES = 1 << 20, // a band's rows take about this much of the target on one worker
	DRAW_RASTER_MIN_BAND_ROWS = 16,   // the fewest rows a band takes: each band costs a pass over the commands
	DRAW_RASTER_MARGIN = 2,     // the pixels past a primitive's geometry it may still touch: its fringe and rounding
	DRAW_RASTER_MIN_QUADS = 64, // the fewest glyph quads the frame's array grows to
	DRAW_RASTER_SHARED_PIXELS = 262144, // 512 by 512: the damage a frame needs before its bands are spread
	DRAW_RASTER_WORKER_ALIGN = 64       // a worker's record starts a cache line, so workers share none
};

// What one command contributes to a frame, worked out before the bands replay. Its reach is the pixels it can touch: a
// band whose clip misses them passes the command over. An image keeps its texture and its column table's index; a text
// names its quads, which are the frame's, from first on.
typedef struct draw_raster_entry
{
	ld_rect reach;
	uint64_t area;             // an image's destination, in pixels, for the stats
	const dd_image_view* view; // an image's texture
	const draw_panorama_levels* panorama;
	size_t table;       // an image's column table: its ordinal among the frame's images
	size_t table_base;  // where the table's entries start in the frame's table storage
	size_t table_count; // the table's entries: the destination's width times its taps; zero for no table
	size_t first;
	size_t count;
	int32_t owner; // the innermost layer whose content holds this command; -1 on the frame
	size_t layer;  // a layer's push: its index in the frame's layers
} draw_raster_entry;

typedef struct draw_raster_planar
{
	struct draw_raster_planar* next;
	const dd_image_view* source;
	dd_image_view packed;
} draw_raster_planar;

typedef struct draw_raster_panorama
{
	struct draw_raster_panorama* next;
	const dd_image_view* source;
	draw_panorama_levels levels;
} draw_raster_panorama;

// A layer of the list: what it draws, and the rects that place and size its group. Its bounds are in the coordinates
// its content is drawn in; its dst, where the composite lands, in its parent's (the frame's for a top-level layer); its
// buffer, the part of its own coordinates its group renders, with margins for the sampler; its src, the bounds within
// the buffer.
typedef struct draw_raster_layer
{
	size_t push;
	size_t pop;
	int32_t parent; // the enclosing layer, or -1 on the frame
	uint32_t depth;
	float opacity;
	draw_layer_transform transform;
	draw_sampler sampler;
	ld_rect bounds;
	ld_rect dst;
	ld_rect buffer;
	ld_rect src;
	bool ready; // the buffer is rendered into view, and the composite draws it
	dd_image_view view;
} draw_raster_layer;

// The layers' rects stay within this many pixels of the origin, so that every difference a sampler takes fits an
// int32.
enum
{
	DRAW_RASTER_LAYER_LIMIT = 1 << 29,
	DRAW_RASTER_LAYER_MARGIN = 2 // the buffer's margin past what the composite samples: a bicubic filter's taps
};

// Stands between an arena and its allocator for the length of a frame or a group, counting the bytes of the chunks the
// arena holds beyond the mark it was taken at, and the most it held at once. Inner marks give chunks back as their
// calls end; the most tells how large a region would have held them all, which the arena reserves once the frame is
// given back, so the next frame like it takes nothing from the allocator.
typedef struct draw_raster_meter
{
	dd_allocator self;
	const dd_allocator* inner; // the arena's own; null while not attached
	size_t live;
	size_t peak;
} draw_raster_meter;

// One worker's share of a group: the scratch its primitives take, the column tables of the frame's images, and the
// counts its bands make. The arena is a copy of the caller's for this worker, copied back when the group ends, so its
// allocations write only this record's lines, or the frame's scratch where the group runs on the calling thread
// without one. The caller's arena is restored to the mark taken before the group, so it keeps its chunks.
typedef struct draw_raster_worker
{
	dd_arena store;
	dd_arena* arena;
	dd_arena_mark mark;
	draw_raster_meter meter;
	bool owns_mark;
	draw_taps* slots; // one per image of the frame, filled by this worker as its bands draw the image
	draw_stats stats;
	bool failed; // a primitive's scratch was refused
} draw_raster_worker;

// A frame as its bands replay it. The frame's own fields hold for the whole frame. The group fields hold for the group
// being replayed: a canvas, its origin in the coordinates the commands draw in, the region of those coordinates the
// group covers, and the commands from begin to end. The frame is one group; each layer's content is another.
typedef struct draw_raster_frame
{
	ld_rect damage;
	const draw_list* list;
	const draw_textures* textures;
	draw_atlas* atlas;
	const draw_kernels* kernels;
	dd_arena* scratch;
	const dd_dispatch* dispatch;
	uint32_t width;     // the dispatch's workers
	uint64_t shared;    // the pixels a group needs before its bands are spread
	uint32_t band_rows; // the rows a band takes when the caller sets them; zero chooses
	draw_arena_slice worker_arenas;
	bool all_text;    // every text and panorama is placed, the damage culling none: the layers' plan
	bool layers_only; // a GPU measures layer content without preparing the software replay
	draw_raster_entry* entries;
	draw_raster_planar* planar;
	draw_raster_panorama* panoramas;
	size_t tables;      // the frame's images, each with a column table of its own
	size_t table_total; // the entries of all the tables, which the workers' arenas hold
	draw_glyph_quad* quads;
	size_t quad_len;
	size_t quad_cap;
	// The atlas pages the quads draw from, by format (coverage, then colour) and then page.
	dd_image_view pages[2][2];
	bool page_ok[2][2];
	draw_raster_layer* layers;
	size_t layer_count;
	draw_stats totals; // the groups' counts, summed
	uint32_t workers_used;
	draw_canvas canvas;
	ld_point origin;
	ld_rect region;
	size_t begin;
	size_t end;
	int32_t rows;
	uint64_t bands;
	uint8_t* worker_bytes; // the group's workers, worker_stride bytes apart
	size_t worker_stride;
	uint32_t worker_count;
	size_t* bin_offsets; // one more entry than bins when binned; null to scan directly
	uint32_t* bin_cmds;  // command indices for every bin, packed in bin order
	uint64_t bin_span;   // the bands a bin covers: bin b holds the commands that meet bands b * span up to the next
} draw_raster_frame;

enum
{
	DRAW_RASTER_MAX_BIN_BANDS = 4096,
	DRAW_RASTER_MAX_BIN_ENTRIES = 262144
};

static dd_status draw_raster_group(draw_raster_frame* f, draw_canvas canvas, ld_point origin, ld_rect region,
                                   size_t begin, size_t end);

static ld_rect draw_raster_whole(void)
{
	ld_rect r;
	r.left = INT32_MIN;
	r.top = INT32_MIN;
	r.right = INT32_MAX;
	r.bottom = INT32_MAX;
	return r;
}

static ld_rect draw_raster_empty(void)
{
	ld_rect r = {0, 0, 0, 0};
	return r;
}

// v, held to the int32 range. It is not NaN: every caller has checked that the values it passes are finite.
static int32_t draw_raster_clamp(const double v)
{
	if (v <= (double)INT32_MIN)
	{
		return INT32_MIN;
	}
	if (v >= (double)INT32_MAX)
	{
		return INT32_MAX;
	}
	return (int32_t)v;
}

// The box the points span, grown by margin and rounded outward to whole pixels. No points reach nothing; a point or a
// margin that is not finite reaches the whole plane.
static ld_rect draw_raster_points_reach(draw_pointf_view pts, const double margin)
{
	ld_rect r = {0, 0, 0, 0};
	double lo_x;
	double lo_y;
	double hi_x;
	double hi_y;
	if (pts.len == 0)
	{
		return r;
	}
	if (!isfinite(margin))
	{
		return draw_raster_whole();
	}
	lo_x = (double)pts.p[0].x;
	hi_x = (double)pts.p[0].x;
	lo_y = (double)pts.p[0].y;
	hi_y = (double)pts.p[0].y;
	for (size_t i = 0; i < pts.len; ++i)
	{
		const double x = (double)pts.p[i].x;
		const double y = (double)pts.p[i].y;
		if (!isfinite(x) || !isfinite(y))
		{
			return draw_raster_whole();
		}
		if (x < lo_x)
		{
			lo_x = x;
		}
		if (x > hi_x)
		{
			hi_x = x;
		}
		if (y < lo_y)
		{
			lo_y = y;
		}
		if (y > hi_y)
		{
			hi_y = y;
		}
	}
	r.left = draw_raster_clamp(floor(lo_x - margin));
	r.top = draw_raster_clamp(floor(lo_y - margin));
	r.right = draw_raster_clamp(ceil(hi_x + margin));
	r.bottom = draw_raster_clamp(ceil(hi_y + margin));
	return r;
}

// The rect grown by by on every side, rounded outward. An empty rect draws nothing, so it reaches nothing; a by that is
// not finite reaches the whole plane.
static ld_rect draw_raster_rect_reach(const ld_rect r, const double by)
{
	ld_rect out = {0, 0, 0, 0};
	if (ld_rect_is_empty(r))
	{
		return out;
	}
	if (!isfinite(by))
	{
		return draw_raster_whole();
	}
	out.left = draw_raster_clamp(floor((double)r.left - by));
	out.top = draw_raster_clamp(floor((double)r.top - by));
	out.right = draw_raster_clamp(ceil((double)r.right + by));
	out.bottom = draw_raster_clamp(ceil((double)r.bottom + by));
	return out;
}

static uint64_t draw_raster_area(const ld_rect r)
{
	if (ld_rect_is_empty(r))
	{
		return 0;
	}
	return (uint64_t)((int64_t)r.right - r.left) * (uint64_t)((int64_t)r.bottom - r.top);
}

// The pixels a polygon can touch, as the canvas bounds it. A border that is not finite reaches the whole plane.
static dd_status draw_raster_polygon_reach(dd_arena* scratch, const draw_pointf_view outline,
                                           const draw_polygon_style* style, ld_rect* out)
{
	dd_arena_mark mark;
	draw_polygon_point* pts;
	if (!isfinite(style->border_width))
	{
		*out = draw_raster_whole();
		return DD_OK;
	}
	if (outline.len == 0)
	{
		*out = draw_raster_empty();
		return DD_OK;
	}
	mark = dd_arena_save(scratch);
	pts = (draw_polygon_point*)dd_arena_array(scratch, outline.len, sizeof *pts, _Alignof(draw_polygon_point));
	if (pts == NULL)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < outline.len; ++i)
	{
		pts[i].x = (double)outline.p[i].x;
		pts[i].y = (double)outline.p[i].y;
	}
	*out = draw_polygon_bounds(pts, outline.len, style);
	dd_arena_restore(scratch, mark);
	return DD_OK;
}

// Converts a planar source view once per frame into packed pixels in scratch.
static dd_status draw_raster_convert_planar(draw_raster_frame* f, const dd_image_view* source,
                                            const dd_image_view** out)
{
	draw_raster_planar* converted;
	dd_status result;
	for (const draw_raster_planar* p = f->planar; p != NULL; p = p->next)
	{
		if (p->source == source)
		{
			*out = &p->packed;
			return DD_OK;
		}
	}
	converted = (draw_raster_planar*)dd_arena_alloc(f->scratch, sizeof *converted, _Alignof(draw_raster_planar));
	if (converted == NULL)
	{
		return DD_NO_MEMORY;
	}
	result = draw_yuv_bgrx(source, f->kernels, f->dispatch, f->scratch, &converted->packed);
	if (result != DD_OK)
	{
		return result;
	}
	converted->next = f->planar;
	converted->source = source;
	f->planar = converted;
	*out = &converted->packed;
	return DD_OK;
}

// Makes room for need more quads past those held, growing the frame's array in scratch. False when scratch refuses it.
static bool draw_raster_reserve(draw_raster_frame* f, const size_t need)
{
	size_t total;
	size_t cap;
	size_t bytes;
	size_t old_bytes;
	void* grown;
	if (!dd_add_size(f->quad_len, need, &total))
	{
		return false;
	}
	if (total <= f->quad_cap)
	{
		return true;
	}
	cap = f->quad_cap < DRAW_RASTER_MIN_QUADS ? DRAW_RASTER_MIN_QUADS : f->quad_cap;
	while (cap < total)
	{
		cap = cap <= SIZE_MAX / 2 ? cap * 2 : total;
	}
	if (!dd_mul_size(cap, sizeof *f->quads, &bytes) || !dd_mul_size(f->quad_cap, sizeof *f->quads, &old_bytes))
	{
		return false;
	}
	grown = dd_arena_grow(f->scratch, f->quads, old_bytes, bytes, _Alignof(draw_glyph_quad));
	if (grown == NULL)
	{
		return false;
	}
	f->quads = (draw_glyph_quad*)grown;
	f->quad_cap = cap;
	return true;
}

// Whether the damage culls an entry's text or panorama. A layer's content is drawn where its transform puts it, which
// the damage does not bound, so only what lies on the frame is culled.
static bool draw_raster_culls(const draw_raster_frame* f, const draw_raster_entry* e)
{
	return !f->all_text && e->owner < 0;
}

// Whether a text lies clear of the frame's damage by its glyphs' pens and lines alone, before the atlas is asked: the
// box from each pen to its advance and over each line's height, grown on every side by twice the tallest line, which a
// glyph's ink is taken not to pass. A text whose bounds are not finite is not culled here.
static bool draw_raster_text_far(const draw_raster_frame* f, const draw_text_layout* layout, const ld_point origin)
{
	double left = HUGE_VAL;
	double right = -HUGE_VAL;
	double top = HUGE_VAL;
	double bottom = -HUGE_VAL;
	double tallest = 0.0;
	double margin;
	if (layout->glyphs.len == 0)
	{
		return true;
	}
	for (size_t k = 0; k < layout->lines.len; ++k)
	{
		const draw_line* line = &layout->lines.p[k];
		const double height = fabs((double)line->height);
		top = fmin(top, (double)line->top);
		bottom = fmax(bottom, (double)line->top + (double)line->height);
		tallest = fmax(tallest, height);
	}
	for (size_t k = 0; k < layout->glyphs.len; ++k)
	{
		const draw_glyph* g = &layout->glyphs.p[k];
		const double x = (double)g->x;
		const double end = x + (double)g->advance;
		left = fmin(left, fmin(x, end));
		right = fmax(right, fmax(x, end));
		top = fmin(top, (double)g->y);
		bottom = fmax(bottom, (double)g->y);
	}
	margin = 2.0 * tallest;
	if (!isfinite(left) || !isfinite(right) || !isfinite(top) || !isfinite(bottom) || !isfinite(margin))
	{
		return false;
	}
	return (double)origin.x + right + margin <= (double)f->damage.left ||
	       (double)origin.x + left - margin >= (double)f->damage.right ||
	       (double)origin.y + bottom + margin <= (double)f->damage.top ||
	       (double)origin.y + top - margin >= (double)f->damage.bottom;
}

// Whether no glyph of a text reaches the frame's damage. It answers no unless every glyph is in the atlas, so every box
// is known: a glyph the atlas lacks may reach the damage, and its text is resolved and placed as usual.
static bool draw_raster_text_clear(const draw_raster_frame* f, const draw_text_layout* layout, const ld_point origin)
{
	for (size_t k = 0; k < layout->glyphs.len; ++k)
	{
		const draw_glyph* g = &layout->glyphs.p[k];
		draw_atlas_slot slot;
		ld_rect box;
		const dd_status status = draw_atlas_find(f->atlas, g->face, g->glyph, &slot);
		if (status == DD_INVALID_ARGUMENT)
		{
			continue; // a glyph of no face is never resident, so it never draws
		}
		if (status != DD_OK)
		{
			return false;
		}
		if (draw_text_place_glyph(g, &slot, origin, &box) && ld_rect_intersects(box, f->damage))
		{
			return false;
		}
	}
	return true;
}

// The glyphs of a text the atlas lacks. One it will never hold is remembered there, so it is not among them.
static uint64_t draw_raster_glyphs_left_out(const draw_atlas* atlas, const draw_text_layout* layout)
{
	uint64_t n = 0;
	for (size_t k = 0; k < layout->glyphs.len; ++k)
	{
		const draw_glyph* g = &layout->glyphs.p[k];
		draw_atlas_slot slot;
		n += g->face != 0 && draw_atlas_find(atlas, g->face, g->glyph, &slot) == DD_NOT_FOUND ? 1u : 0u;
	}
	return n;
}

// A text's quads, appended to the frame's, and its reach: the union of the boxes they draw into. A layout that is stale
// draws nothing. A text the damage does not reach - by its pens and lines, or by its resident glyphs' boxes - is neither
// resolved nor placed, so a damage repaint pays only for the text it draws. A text in a layer is always placed: a
// layer's content is drawn where its transform puts it, which the damage does not bound.
static dd_status draw_raster_text_entry(draw_raster_frame* f, const draw_cmd* cmd, draw_raster_entry* e)
{
	const draw_list* list = f->list;
	const draw_text_layout* layout = draw_list_layout(list, cmd);
	const draw_highlight_view highlights = draw_list_highlights(list, cmd);
	size_t need;
	size_t got = 0;
	ld_rect reach = {0, 0, 0, 0};
	e->reach = reach;
	e->count = 0;
	const bool culls = draw_raster_culls(f, e);
	if (layout == NULL || (culls && (draw_raster_text_far(f, layout, cmd->p.text.origin) ||
	                                 draw_raster_text_clear(f, layout, cmd->p.text.origin))))
	{
		return DD_OK;
	}
	// Pass one for this text: its glyphs become resident, so the quads read them. A glyph the atlas cannot fit this
	// frame is left out and counted, for the caller to draw the frame again.
	if (!f->layers_only && draw_text_resolve(f->atlas, layout) == DD_LIMIT)
	{
		f->totals.glyphs_left_out += draw_raster_glyphs_left_out(f->atlas, layout);
	}
	// Every glyph makes at most one quad, so its glyph count is a size the first call fits.
	need = layout->glyphs.len;
	for (;;)
	{
		draw_glyph_quad_slice out;
		dd_status status;
		if (!draw_raster_reserve(f, need))
		{
			return DD_NO_MEMORY;
		}
		out.p = f->quads != NULL ? f->quads + f->quad_len : NULL;
		out.len = f->quad_cap - f->quad_len;
		status = draw_text_glyph_quads(layout, f->atlas, cmd->p.text.origin, cmd->p.text.colour, highlights, out, &got);
		if (status == DD_OK)
		{
			break;
		}
		if (status != DD_TOO_SMALL)
		{
			return status;
		}
		LD_CHECK(got > out.len);
		need = got;
	}
	// The bands read only the quads that reach the damage, so the rest are dropped here, in order.
	size_t kept = 0;
	for (size_t k = 0; k < got; ++k)
	{
		const draw_glyph_quad quad = f->quads[f->quad_len + k];
		if (culls && !ld_rect_intersects(quad.dst, f->damage))
		{
			continue;
		}
		reach = ld_rect_union(reach, quad.dst);
		f->quads[f->quad_len + kept++] = quad;
	}
	if (kept == 0)
	{
		return DD_OK;
	}
	e->first = f->quad_len;
	e->count = kept;
	e->reach = reach;
	if (!f->layers_only)
	{
		f->quad_len += kept;
	}
	return DD_OK;
}

// A texture on a quad: its reach is the quad's box grown by the margin, and the box itself is where it lands.
static dd_status draw_raster_quad_entry(draw_raster_frame* f, const draw_cmd* cmd, draw_raster_entry* e)
{
	const draw_quad* quad = draw_list_quad(f->list, cmd);
	const dd_image_view* source = f->textures != NULL ? draw_textures_get(f->textures, cmd->p.quad.texture) : NULL;
	ld_pointf pts[4];
	draw_pointf_view corners;
	if ((draw_op)cmd->op == DRAW_OP_IMAGE_GRADED)
	{
		(void)draw_list_transform(f->list, cmd); // traps for a transform outside the list
	}
	e->view = source;
	if (source == NULL)
	{
		return DD_OK;
	}
	pts[0] = quad->a;
	pts[1] = quad->b;
	pts[2] = quad->c;
	pts[3] = quad->d;
	corners.p = pts;
	corners.len = 4;
	e->reach = draw_raster_points_reach(corners, DRAW_RASTER_MARGIN);
	e->area = draw_raster_area(draw_raster_points_reach(corners, 0.0));
	return DD_OK;
}

// A panorama's reach, and the levels it samples: those the table keeps with the texture, made the first frame it is
// drawn; else, from a table with no allocator or whose allocator refuses, made in scratch once a frame for each
// picture.
static dd_status draw_raster_panorama_entry(draw_raster_frame* f, const draw_cmd* cmd, draw_raster_entry* e)
{
	const draw_panorama_op* pano = &cmd->p.panorama;
	const dd_image_view* source = f->textures != NULL ? draw_textures_get(f->textures, pano->texture) : NULL;
	const draw_panorama_levels* kept = NULL;
	draw_raster_panorama* entry;
	dd_status result;
	if (source == NULL || !(pano->alpha > 0.0f) || !isfinite(pano->alpha) ||
	    !draw_panorama_camera_valid(draw_list_panorama_params(f->list, cmd)) || draw_panorama_view_ok(*source) != DD_OK)
	{
		return DD_OK;
	}
	e->reach = draw_raster_rect_reach(pano->dst, 0.0);
	e->area = draw_raster_area(e->reach);
	if (ld_rect_is_empty(e->reach) || f->layers_only ||
	    (draw_raster_culls(f, e) && !ld_rect_intersects(e->reach, f->damage)))
	{
		return DD_OK;
	}
	if (draw_textures_panorama_levels(f->textures, pano->texture, f->scratch, &kept) == DD_OK)
	{
		e->panorama = kept;
		return DD_OK;
	}
	for (const draw_raster_panorama* p = f->panoramas; p != NULL; p = p->next)
	{
		if (p->source == source)
		{
			e->panorama = &p->levels;
			return DD_OK;
		}
	}
	entry = (draw_raster_panorama*)dd_arena_alloc(f->scratch, sizeof *entry, _Alignof(draw_raster_panorama));
	if (entry == NULL)
	{
		return DD_NO_MEMORY;
	}
	result = draw_panorama_prepare(*source, f->scratch, f->scratch, &entry->levels);
	if (result != DD_OK)
	{
		return result;
	}
	entry->source = source;
	entry->next = f->panoramas;
	f->panoramas = entry;
	e->panorama = &entry->levels;
	return DD_OK;
}

// What command i contributes: its reach, and for an image or a text what it draws from.
static dd_status draw_raster_entry_make(draw_raster_frame* f, const size_t i)
{
	const draw_list* list = f->list;
	const draw_cmd* cmd = &list->commands.p[i];
	draw_raster_entry* e = &f->entries[i];
	ld_pointf pts[3];
	draw_pointf_view v;
	switch ((draw_op)cmd->op)
	{
	case DRAW_OP_CLEAR:
	case DRAW_OP_FILL_RECT:
	case DRAW_OP_BAR_FACE:
	case DRAW_OP_FILL_ROUNDED_RECT: e->reach = draw_raster_rect_reach(cmd->p.rect.rect, 0.0); return DD_OK;
	case DRAW_OP_STROKE_ROUNDED_RECT: e->reach = draw_raster_rect_reach(cmd->p.rounded.rect, 0.0); return DD_OK;
	case DRAW_OP_BAR_SHADOW:
		e->reach = draw_raster_rect_reach(cmd->p.rect.rect,
		                                  f->layers_only ? DRAW_BAR_GLASS_SHADOW : DRAW_BAR_SOFTWARE_SHADOW);
		return DD_OK;
	case DRAW_OP_FILL_ELLIPSE: e->reach = draw_raster_rect_reach(cmd->p.rect.rect, 1.0); return DD_OK;
	case DRAW_OP_FILL_RECT_GRADIENT: e->reach = draw_raster_rect_reach(cmd->p.gradient.rect, 0.0); return DD_OK;
	case DRAW_OP_FILL_SHADOW: e->reach = draw_raster_rect_reach(cmd->p.shadow.rect, 0.0); return DD_OK;
	case DRAW_OP_FILL_BORDER: e->reach = draw_raster_rect_reach(cmd->p.border.outside, 0.0); return DD_OK;
	case DRAW_OP_ELLIPSE:
		e->reach = draw_raster_rect_reach(cmd->p.stroke.rect, fabs((double)cmd->p.stroke.width) + DRAW_RASTER_MARGIN);
		return DD_OK;
	case DRAW_OP_FILL_TRIANGLE:
		pts[0] = cmd->p.triangle.a;
		pts[1] = cmd->p.triangle.b;
		pts[2] = cmd->p.triangle.c;
		v.p = pts;
		v.len = 3;
		e->reach = draw_raster_points_reach(v, DRAW_RASTER_MARGIN);
		return DD_OK;
	case DRAW_OP_LINE:
		pts[0] = cmd->p.line.a;
		pts[1] = cmd->p.line.b;
		v.p = pts;
		v.len = 2;
		e->reach = draw_raster_points_reach(v, fabs((double)cmd->p.line.width) + DRAW_RASTER_MARGIN);
		return DD_OK;
	case DRAW_OP_POLYLINE:
		e->reach = draw_raster_points_reach(draw_list_points(list, cmd),
		                                    fabs((double)cmd->p.polyline.width) + DRAW_RASTER_MARGIN);
		return DD_OK;
	case DRAW_OP_POLYGON:
		return draw_raster_polygon_reach(f->scratch, draw_list_points(list, cmd), draw_list_polygon_style(list, cmd),
		                                 &e->reach);
	case DRAW_OP_TEXT: return draw_raster_text_entry(f, cmd, e);
	case DRAW_OP_IMAGE:
	{
		e->view = f->textures != NULL ? draw_textures_get(f->textures, cmd->p.image.texture) : NULL;
		if (e->view != NULL)
		{
			e->reach = draw_raster_rect_reach(cmd->p.image.dst, DRAW_RASTER_MARGIN);
			e->area = draw_raster_area(cmd->p.image.dst);
		}
		return DD_OK;
	}
	case DRAW_OP_IMAGE_QUAD:
	case DRAW_OP_IMAGE_GRADED: return draw_raster_quad_entry(f, cmd, e);
	case DRAW_OP_PANORAMA: return draw_raster_panorama_entry(f, cmd, e);
	case DRAW_OP_CLIP_PUSH:
		// The pop is the push's count, and lies after it inside the list.
		LD_CHECK((size_t)cmd->count > i && (size_t)cmd->count < list->commands.len &&
		         list->commands.p[cmd->count].op == DRAW_OP_CLIP_POP);
		e->reach = cmd->p.clip.rect;
		return DD_OK;
	case DRAW_OP_CLIP_POP: return DD_OK;
	case DRAW_OP_LAYER_PUSH:
		// A layer's reach is its composite's rect, which the layers' placement works out once their content is
		// measured.
		e->reach = draw_raster_empty();
		return DD_OK;
	case DRAW_OP_LAYER_POP: return DD_OK;
	}
	ld_trap("a draw op the rasteriser does not know", __FILE__, __LINE__);
}

// The commands' entries, and the layers the list pushes: each layer with its push and pop, the layer it lies in, and
// its opacity, transform and sampler. A command's owner is the innermost layer whose content holds it. A push belongs
// to the layer it lies in, and so does its pop.
static dd_status draw_raster_entries(draw_raster_frame* f)
{
	const size_t n = f->list->commands.len;
	size_t pushes = 0;
	int32_t open[DRAW_LAYER_DEPTH];
	uint32_t depth = 0;
	if (n == 0)
	{
		return DD_OK;
	}
	f->entries = (draw_raster_entry*)dd_arena_array(f->scratch, n, sizeof *f->entries, _Alignof(draw_raster_entry));
	if (f->entries == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < n; ++i)
	{
		if (f->list->commands.p[i].op == DRAW_OP_LAYER_PUSH)
		{
			++pushes;
		}
	}
	if (pushes != 0)
	{
		f->layers = (draw_raster_layer*)dd_arena_array(f->scratch, pushes, sizeof *f->layers,
		                                               _Alignof(draw_raster_layer));
		if (f->layers == NULL)
		{
			return DD_NO_MEMORY;
		}
	}
	for (size_t i = 0; i < n; ++i)
	{
		const draw_cmd* cmd = &f->list->commands.p[i];
		draw_raster_entry* e = &f->entries[i];
		dd_status status;
		if ((draw_op)cmd->op == DRAW_OP_LAYER_POP)
		{
			LD_CHECK(depth != 0);
			--depth;
		}
		e->owner = depth != 0 ? open[depth - 1] : -1;
		if ((draw_op)cmd->op == DRAW_OP_LAYER_PUSH)
		{
			draw_raster_layer* layer;
			LD_CHECK(depth < DRAW_LAYER_DEPTH && f->layer_count < pushes);
			LD_CHECK((size_t)cmd->count > i && (size_t)cmd->count < n &&
			         f->list->commands.p[cmd->count].op == DRAW_OP_LAYER_POP);
			e->layer = f->layer_count;
			layer = &f->layers[f->layer_count++];
			layer->push = i;
			layer->pop = cmd->count;
			layer->parent = e->owner;
			layer->depth = depth;
			layer->opacity = cmd->p.layer.opacity;
			layer->transform = cmd->p.layer.transform;
			layer->sampler = (draw_sampler)cmd->sampler;
			open[depth++] = (int32_t)e->layer;
		}
		if (f->layers_only && depth == 0)
		{
			continue;
		}
		status = draw_raster_entry_make(f, i);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return DD_OK;
}

// A layer's composite rect: its bounds through the transform, each edge rounded to the nearest pixel edge, halves up.
// Held to the layers' limit. Empty where there are no bounds, or the transform does not give them a positive scale and
// a finite offset.
static int32_t draw_raster_layer_coord(const double v)
{
	const double limit = (double)DRAW_RASTER_LAYER_LIMIT;
	if (v <= -limit)
	{
		return -DRAW_RASTER_LAYER_LIMIT;
	}
	if (v >= limit)
	{
		return DRAW_RASTER_LAYER_LIMIT;
	}
	return (int32_t)floor(v + 0.5);
}

static ld_rect draw_raster_layer_dst(const ld_rect bounds, const draw_layer_transform* t)
{
	ld_rect r;
	if (ld_rect_is_empty(bounds))
	{
		return draw_raster_empty();
	}
	if (!(t->scale_x > 0.0f && t->scale_y > 0.0f) || !isfinite(t->scale_x) || !isfinite(t->scale_y) ||
	    !isfinite(t->offset_x) || !isfinite(t->offset_y))
	{
		return draw_raster_empty();
	}
	r.left = draw_raster_layer_coord((double)t->scale_x * bounds.left + (double)t->offset_x);
	r.top = draw_raster_layer_coord((double)t->scale_y * bounds.top + (double)t->offset_y);
	r.right = draw_raster_layer_coord((double)t->scale_x * bounds.right + (double)t->offset_x);
	r.bottom = draw_raster_layer_coord((double)t->scale_y * bounds.bottom + (double)t->offset_y);
	if (ld_rect_is_empty(r))
	{
		return draw_raster_empty();
	}
	return r;
}

// A position in a layer's content for the composite's sampling, rounded outward, and held to a range that keeps the
// sums of positions in an int32.
static int32_t draw_raster_layer_index(const double v, const bool up)
{
	const double limit = (double)(1 << 30);
	const double c = v <= -limit ? -limit : v >= limit ? limit : v;
	return (int32_t)(up ? ceil(c) : floor(c));
}

// The part of a layer's own coordinates its composite samples for the pixels of need, a rect of its dst: the positions
// those pixels sample in the bounds, with the sampler's margin, held to the bounds with the same margin.
static ld_rect draw_raster_layer_source(const draw_raster_layer* layer, const ld_rect need)
{
	const double scale_x = (double)(layer->bounds.right - layer->bounds.left) /
	                       (double)(layer->dst.right - layer->dst.left);
	const double scale_y = (double)(layer->bounds.bottom - layer->bounds.top) /
	                       (double)(layer->dst.bottom - layer->dst.top);
	const int32_t m = DRAW_RASTER_LAYER_MARGIN;
	ld_rect r;
	ld_rect held;
	r.left = draw_raster_layer_index(((double)need.left - layer->dst.left) * scale_x + layer->bounds.left, false) - m;
	r.top = draw_raster_layer_index(((double)need.top - layer->dst.top) * scale_y + layer->bounds.top, false) - m;
	r.right = draw_raster_layer_index(((double)need.right - layer->dst.left) * scale_x + layer->bounds.left, true) + m;
	r.bottom = draw_raster_layer_index(((double)need.bottom - layer->dst.top) * scale_y + layer->bounds.top, true) + m;
	held.left = layer->bounds.left - m;
	held.top = layer->bounds.top - m;
	held.right = layer->bounds.right + m;
	held.bottom = layer->bounds.bottom + m;
	return ld_rect_intersect(r, held);
}

// Each layer's bounds, innermost first: the reach of its own commands, and the composite rects of the layers it holds,
// all held to the layers' limit. Its dst is where the bounds land in its parent's coordinates. A layer's children come
// after it in the list, so they are measured first.
static void draw_raster_layers_bounds(draw_raster_frame* f)
{
	const ld_rect limit = {-DRAW_RASTER_LAYER_LIMIT, -DRAW_RASTER_LAYER_LIMIT, DRAW_RASTER_LAYER_LIMIT,
	                       DRAW_RASTER_LAYER_LIMIT};
	size_t l = f->layer_count;
	while (l-- > 0)
	{
		draw_raster_layer* layer = &f->layers[l];
		ld_rect bounds = draw_raster_empty();
		for (size_t i = layer->push + 1; i < layer->pop; ++i)
		{
			const draw_raster_entry* e = &f->entries[i];
			const draw_op op = (draw_op)f->list->commands.p[i].op;
			if (e->owner != (int32_t)l || op == DRAW_OP_CLIP_PUSH || op == DRAW_OP_CLIP_POP || op == DRAW_OP_LAYER_POP)
			{
				continue;
			}
			bounds = ld_rect_union(bounds, op == DRAW_OP_LAYER_PUSH ? f->layers[e->layer].dst : e->reach);
		}
		layer->bounds = ld_rect_intersect(bounds, limit);
		layer->dst = draw_raster_layer_dst(layer->bounds, &layer->transform);
	}
}

static bool draw_raster_has_op(const draw_list* list, const draw_op op)
{
	for (size_t i = 0; i < list->commands.len; ++i)
	{
		if (list->commands.p[i].op == op)
		{
			return true;
		}
	}
	return false;
}

// Where each layer's group is rendered, outermost first: the part of its composite the frame needs - or, for a layer
// in another, the part of that layer's buffer - and the part of its own coordinates that samples it. A layer none of
// whose pixels is needed is not ready, and draws nothing.
static void draw_raster_layers_place(draw_raster_frame* f)
{
	for (size_t l = 0; l < f->layer_count; ++l)
	{
		draw_raster_layer* layer = &f->layers[l];
		ld_rect need = draw_raster_empty();
		if (!ld_rect_is_empty(layer->dst) && layer->opacity > 0.0f)
		{
			need = layer->parent < 0 ? ld_rect_intersect(layer->dst, f->damage)
			                         : ld_rect_intersect(layer->dst, f->layers[layer->parent].buffer);
		}
		layer->buffer = ld_rect_is_empty(need) ? draw_raster_empty() : draw_raster_layer_source(layer, need);
		layer->ready = !ld_rect_is_empty(layer->buffer);
		layer->src.left = layer->bounds.left - layer->buffer.left;
		layer->src.top = layer->bounds.top - layer->buffer.top;
		layer->src.right = layer->bounds.right - layer->buffer.left;
		layer->src.bottom = layer->bounds.bottom - layer->buffer.top;
		f->entries[layer->push].reach = layer->ready ? layer->dst : draw_raster_empty();
	}
}

// Converts only the planar YUV textures whose command reaches its group's active region.
static dd_status draw_raster_prepare_planar(draw_raster_frame* f)
{
	const size_t n = f->list->commands.len;
	for (size_t i = 0; i < n; ++i)
	{
		draw_raster_entry* e = &f->entries[i];
		ld_rect region;
		dd_status status;
		if (e->view == NULL || !dd_pixel_is_planar(e->view->format) || ld_rect_is_empty(e->reach))
		{
			continue;
		}
		if (e->owner < 0)
		{
			region = f->damage;
		}
		else if (f->layers[e->owner].ready)
		{
			region = f->layers[e->owner].buffer;
		}
		else
		{
			continue;
		}
		if (!ld_rect_intersects(e->reach, region))
		{
			continue;
		}
		status = draw_raster_convert_planar(f, e->view, &e->view);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return DD_OK;
}

dd_status draw_layers_plan(const draw_list* list, const draw_textures* textures, draw_atlas* atlas, ld_rect damage,
                           dd_arena* scratch, draw_layer_placement_view* out)
{
	draw_raster_frame f;
	draw_layer_placement* p;
	dd_status result;
	if (list == NULL || scratch == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (atlas == NULL && (list->texts.count != 0 || draw_raster_has_op(list, DRAW_OP_TEXT)))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (list->failed)
	{
		return DD_NO_MEMORY;
	}
	memset(&f, 0, sizeof f);
	f.list = list;
	f.textures = textures;
	f.atlas = atlas;
	f.damage = damage;
	f.scratch = scratch;
	f.all_text = true;
	f.layers_only = true;
	result = draw_raster_entries(&f);
	if (result != DD_OK)
	{
		return result;
	}
	draw_raster_layers_bounds(&f);
	draw_raster_layers_place(&f);
	p = (draw_layer_placement*)dd_arena_array(scratch, f.layer_count, sizeof *p, _Alignof(draw_layer_placement));
	if (p == NULL && f.layer_count != 0)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < f.layer_count; ++i)
	{
		const draw_raster_layer* layer = &f.layers[i];
		p[i].push = layer->push;
		p[i].depth = layer->depth;
		p[i].dst = layer->dst;
		p[i].buffer = layer->buffer;
		p[i].src = layer->src;
	}
	out->p = f.layer_count != 0 ? p : NULL;
	out->len = f.layer_count;
	return DD_OK;
}

// Renders each ready layer's group, innermost first, so that a layer's children are rendered before it draws them.
// Each group is a canvas of its buffer's size, transparent to start, with its origin at the buffer's top left.
static dd_status draw_raster_layers_render(draw_raster_frame* f)
{
	size_t l = f->layer_count;
	while (l-- > 0)
	{
		draw_raster_layer* layer = &f->layers[l];
		const ld_rect b = layer->buffer;
		size_t w;
		size_t h;
		size_t count;
		uint32_t* pixels;
		draw_canvas canvas;
		ld_point origin;
		dd_status status;
		if (!layer->ready)
		{
			continue;
		}
		w = (size_t)(b.right - b.left);
		h = (size_t)(b.bottom - b.top);
		if (!dd_mul_size(w, h, &count))
		{
			return DD_NO_MEMORY;
		}
		pixels = (uint32_t*)dd_arena_array(f->scratch, count, sizeof *pixels, _Alignof(uint32_t));
		if (pixels == NULL)
		{
			return DD_NO_MEMORY;
		}
		memset(&layer->view, 0, sizeof layer->view);
		layer->view.pixels = (const uint8_t*)(const void*)pixels;
		layer->view.stride = (ptrdiff_t)w * 4;
		layer->view.width = (int32_t)w;
		layer->view.height = (int32_t)h;
		layer->view.format = DD_PIXEL_BGRA8;
		layer->view.orientation = DD_ORIENTATION_TOP_LEFT;
		canvas.pixels = (uint8_t*)(void*)pixels;
		canvas.stride = (ptrdiff_t)w * 4;
		canvas.width = (int32_t)w;
		canvas.height = (int32_t)h;
		canvas.opaque = false;
		origin.x = b.left;
		origin.y = b.top;
		status = draw_raster_group(f, canvas, origin, b, layer->push + 1, layer->pop);
		if (status != DD_OK)
		{
			return status;
		}
		++f->totals.layers;
	}
	return DD_OK;
}

static void draw_raster_pages(draw_raster_frame* f)
{
	for (size_t format = 0; format < 2; ++format)
	{
		for (uint32_t page = 0; page < 2; ++page)
		{
			const draw_glyph_format kind = format == 0 ? DRAW_GLYPH_COVERAGE : DRAW_GLYPH_COLOUR;
			f->page_ok[format][page] = draw_atlas_page(f->atlas, kind, page, &f->pages[format][page]) == DD_OK;
		}
	}
}

static void draw_raster_glyphs(const draw_raster_frame* f, const draw_painter* p, const draw_raster_entry* e)
{
	for (size_t k = 0; k < e->count; ++k)
	{
		const draw_glyph_quad* q = &f->quads[e->first + k];
		const size_t format = q->format == DRAW_GLYPH_COLOUR ? 1 : 0;
		if (q->page >= 2 || !f->page_ok[format][q->page])
		{
			continue;
		}
		if (format == 1)
		{
			draw_paint_glyph_colour(p, &f->pages[format][q->page], q->src, q->dst);
		}
		else
		{
			draw_paint_glyph_coverage(p, &f->pages[format][q->page], q->src, q->dst, q->colour);
		}
	}
}

static void draw_raster_note(draw_raster_worker* worker, const dd_status status)
{
	if (status == DD_NO_MEMORY)
	{
		worker->failed = true;
	}
}

static draw_raster_worker* draw_raster_worker_at(const draw_raster_frame* f, uint32_t index)
{
	LD_CHECK(index < f->worker_count);
	return (draw_raster_worker*)(void*)(f->worker_bytes + (size_t)index * f->worker_stride);
}

static void draw_raster_exec(const draw_raster_frame* f, draw_raster_worker* worker, draw_painter* p,
                             const draw_cmd* cmd, const draw_raster_entry* e, const draw_op op)
{
	const draw_list* list = f->list;
	switch (op)
	{
	case DRAW_OP_CLEAR: draw_paint_clear(p, cmd->p.rect.rect, cmd->p.rect.colour); break;
	case DRAW_OP_FILL_RECT: draw_paint_fill_rect(p, cmd->p.rect.rect, cmd->p.rect.colour); break;
	case DRAW_OP_FILL_ROUNDED_RECT:
		draw_paint_fill_rounded_rect(p, cmd->p.rect.rect, cmd->p.rect.radius, cmd->p.rect.colour);
		break;
	case DRAW_OP_STROKE_ROUNDED_RECT:
		draw_paint_stroke_rounded_rect(p, cmd->p.rounded.rect, cmd->p.rounded.radius, cmd->p.rounded.width,
		                               cmd->p.rounded.colour);
		break;
	case DRAW_OP_FILL_RECT_GRADIENT:
		draw_paint_fill_rect_gradient(p, cmd->p.gradient.rect, cmd->p.gradient.centre, cmd->p.gradient.corner);
		break;
	case DRAW_OP_FILL_BORDER:
		draw_paint_fill_border(p, cmd->p.border.inside, cmd->p.border.outside, cmd->p.border.inner,
		                       cmd->p.border.outer);
		break;
	case DRAW_OP_FILL_SHADOW:
		draw_paint_fill_shadow(p, cmd->p.shadow.rect, cmd->p.shadow.width, cmd->p.shadow.alpha);
		break;
	case DRAW_OP_BAR_SHADOW:
		draw_paint_fill_shadow(p, draw_bar_shadow_bounds(cmd->p.rect.rect, DRAW_BAR_SOFTWARE_SHADOW),
		                       DRAW_BAR_SOFTWARE_SHADOW, cmd->p.rect.colour.a * 0.35f);
		break;
	case DRAW_OP_BAR_FACE:
		draw_paint_fill_rect_gradient(p, cmd->p.rect.rect, draw_bar_emphasized(cmd->p.rect.colour), cmd->p.rect.colour);
		break;
	case DRAW_OP_FILL_ELLIPSE: draw_paint_fill_ellipse(p, cmd->p.rect.rect, cmd->p.rect.colour); break;
	case DRAW_OP_ELLIPSE:
		draw_paint_stroke_ellipse(p, cmd->p.stroke.rect, cmd->p.stroke.width, cmd->p.stroke.colour);
		break;
	case DRAW_OP_FILL_TRIANGLE:
		draw_paint_fill_triangle(p, cmd->p.triangle.a, cmd->p.triangle.b, cmd->p.triangle.c, cmd->p.triangle.colour);
		break;
	case DRAW_OP_LINE: draw_paint_line(p, cmd->p.line.a, cmd->p.line.b, cmd->p.line.width, cmd->p.line.colour); break;
	case DRAW_OP_POLYLINE:
		draw_raster_note(worker, draw_paint_polyline(p, draw_list_points(list, cmd), cmd->p.polyline.width,
		                                             cmd->p.polyline.colour));
		break;
	case DRAW_OP_POLYGON:
		draw_raster_note(worker,
		                 draw_paint_polygon(p, draw_list_points(list, cmd), draw_list_polygon_style(list, cmd)));
		break;
	case DRAW_OP_TEXT:
		++worker->stats.text_draws;
		worker->stats.glyphs += e->count;
		draw_raster_glyphs(f, p, e);
		break;
	case DRAW_OP_IMAGE:
		if (e->view != NULL)
		{
			++worker->stats.image_draws;
			worker->stats.image_pixels += e->area;
			draw_raster_note(worker,
			                 draw_paint_image(p, e->view, cmd->p.image.src, cmd->p.image.dst, cmd->p.image.radius,
			                                  cmd->p.image.alpha, (draw_sampler)cmd->sampler));
		}
		break;
	case DRAW_OP_IMAGE_QUAD:
	case DRAW_OP_IMAGE_GRADED:
		if (e->view != NULL)
		{
			const draw_transform* transform = op == DRAW_OP_IMAGE_GRADED ? draw_list_transform(list, cmd) : NULL;
			++worker->stats.image_draws;
			worker->stats.image_pixels += e->area;
			draw_raster_note(worker, draw_paint_image_quad(p, e->view, cmd->p.quad.src, draw_list_quad(list, cmd),
			                                               cmd->p.quad.alpha, (draw_sampler)cmd->sampler, transform));
		}
		break;
	case DRAW_OP_PANORAMA:
		if (e->panorama != NULL)
		{
			++worker->stats.image_draws;
			worker->stats.image_pixels += e->area;
			draw_panorama_paint(p, e->panorama, &cmd->p.panorama, draw_list_panorama_params(list, cmd));
		}
		break;
	case DRAW_OP_LAYER_PUSH:
	{
		const draw_raster_layer* layer = &f->layers[e->layer];
		draw_raster_note(worker,
		                 draw_paint_image(p, &layer->view, layer->src, layer->dst, 0, layer->opacity, layer->sampler));
		break;
	}
	case DRAW_OP_CLIP_PUSH:
	case DRAW_OP_CLIP_POP:
	case DRAW_OP_LAYER_POP: break;
	}
}

static void draw_raster_band(const draw_raster_frame* f, draw_raster_worker* worker, const ld_rect band)
{
	const draw_list* list = f->list;
	const size_t n = f->end;
	ld_rect stack[DRAW_CLIP_DEPTH];
	uint32_t depth = 0;
	draw_painter p;
	size_t i = f->begin;

	p.canvas = f->canvas;
	p.origin = f->origin;
	p.clip = band;
	p.k = f->kernels;
	p.scratch = worker->arena;
	p.table = NULL;

	while (i < n)
	{
		const draw_cmd* cmd = &list->commands.p[i];
		const draw_raster_entry* e = &f->entries[i];
		const draw_op op = (draw_op)cmd->op;
		p.table = e->table_count != 0 ? &worker->slots[e->table] : NULL;
		++worker->stats.commands_scanned;
		if (op == DRAW_OP_CLIP_POP)
		{
			LD_CHECK(depth != 0);
			p.clip = stack[--depth];
			++worker->stats.commands_replayed;
			++i;
			continue;
		}
		// A push whose rect misses the clip takes its whole group with it, through its pop.
		if (!ld_rect_intersects(e->reach, p.clip))
		{
			i = op == DRAW_OP_CLIP_PUSH || op == DRAW_OP_LAYER_PUSH ? (size_t)cmd->count + 1 : i + 1;
			continue;
		}
		++worker->stats.commands_replayed;
		if (op == DRAW_OP_CLIP_PUSH)
		{
			LD_CHECK(depth < DRAW_CLIP_DEPTH);
			stack[depth++] = p.clip;
			p.clip = ld_rect_intersect(p.clip, cmd->p.clip.rect);
		}
		else if (op == DRAW_OP_LAYER_PUSH)
		{
			// The group is composited where the band meets it; the commands up to its pop are the group's, not the
			// band's.
			draw_raster_exec(f, worker, &p, cmd, e, op);
			i = (size_t)cmd->count;
		}
		else
		{
			draw_raster_exec(f, worker, &p, cmd, e, op);
		}
		++i;
	}
}

static void draw_raster_band_binned(const draw_raster_frame* f, draw_raster_worker* worker, const ld_rect band,
                                    const size_t band_index)
{
	const draw_list* list = f->list;
	const size_t bin = (size_t)(band_index / f->bin_span);
	const size_t start = f->bin_offsets[bin];
	const size_t stop = f->bin_offsets[bin + 1];
	ld_rect stack[DRAW_CLIP_DEPTH];
	uint32_t depth = 0;
	draw_painter p;

	p.canvas = f->canvas;
	p.origin = f->origin;
	p.clip = band;
	p.k = f->kernels;
	p.scratch = worker->arena;
	p.table = NULL;

	for (size_t k = start; k < stop; ++k)
	{
		const size_t i = f->bin_cmds[k];
		const draw_cmd* cmd = &list->commands.p[i];
		const draw_raster_entry* e = &f->entries[i];
		const draw_op op = (draw_op)cmd->op;
		p.table = e->table_count != 0 ? &worker->slots[e->table] : NULL;
		++worker->stats.commands_scanned;
		if (op == DRAW_OP_CLIP_POP)
		{
			LD_CHECK(depth != 0);
			p.clip = stack[--depth];
			++worker->stats.commands_replayed;
		}
		else if (op == DRAW_OP_CLIP_PUSH)
		{
			// A bin covers several bands, so a push may miss this one; its clip then empties, and its group with it.
			LD_CHECK(depth < DRAW_CLIP_DEPTH);
			stack[depth++] = p.clip;
			p.clip = ld_rect_intersect(p.clip, cmd->p.clip.rect);
			++worker->stats.commands_replayed;
		}
		else if (ld_rect_intersects(e->reach, p.clip))
		{
			++worker->stats.commands_replayed;
			draw_raster_exec(f, worker, &p, cmd, e, op);
		}
	}
}

// The rows of band index: the group's region, cut every rows rows from its top, the last one short.
static ld_rect draw_raster_band_rect(const draw_raster_frame* f, const uint64_t index)
{
	const int64_t top = (int64_t)f->region.top + (int64_t)index * f->rows;
	int64_t bottom = top + f->rows;
	ld_rect r;
	if (bottom > f->region.bottom)
	{
		bottom = f->region.bottom;
	}
	r.left = f->region.left;
	r.top = (int32_t)top;
	r.right = f->region.right;
	r.bottom = (int32_t)bottom;
	return r;
}

// One band, on the worker the dispatch runs it on. A band's pixels depend on its own commands alone, so the order the
// bands run in, and which worker runs each, change no pixel.
static void draw_raster_band_task(void* ctx, size_t index, uint32_t worker)
{
	const draw_raster_frame* f = (const draw_raster_frame*)ctx;
	const ld_rect band = draw_raster_band_rect(f, (uint64_t)index);
	draw_raster_worker* w = draw_raster_worker_at(f, worker);
	if (f->bin_offsets != NULL)
	{
		draw_raster_band_binned(f, w, band, index);
	}
	else
	{
		draw_raster_band(f, w, band);
	}
}

// One lane of a group whose workers' arenas are fewer than the dispatch's width: the lane takes every lanes-th band
// from its index, on the worker record of its index, so no two lanes running at once share a record or an arena.
static void draw_raster_lane_task(void* ctx, size_t index, uint32_t worker)
{
	const draw_raster_frame* f = (const draw_raster_frame*)ctx;
	(void)worker;
	for (uint64_t b = index; b < f->bands; b += f->worker_count)
	{
		draw_raster_band_task(ctx, (size_t)b, (uint32_t)index);
	}
}

// Walks the group's commands as its bands will, giving each command that reaches the group to the bins its reach,
// within the clips around it, meets; a bin is bin_rows rows. Counting (cmds null), it adds one to each such bin's slot
// and returns false once the total passes the cap; filling, it writes the command's index at each bin's slot cursor.
static bool draw_raster_walk_bins(const draw_raster_frame* f, const int64_t bin_rows, size_t* slots, uint32_t* cmds,
                                  size_t* total)
{
	ld_rect clip_stack[DRAW_CLIP_DEPTH];
	size_t b0_stack[DRAW_CLIP_DEPTH];
	size_t b1_stack[DRAW_CLIP_DEPTH];
	uint32_t depth = 0;
	ld_rect cur = f->region;
	size_t i = f->begin;
	while (i < f->end)
	{
		const draw_cmd* cmd = &f->list->commands.p[i];
		const draw_raster_entry* e = &f->entries[i];
		const draw_op op = (draw_op)cmd->op;
		size_t b0;
		size_t b1;
		ld_rect hit = cur;
		if (op == DRAW_OP_CLIP_POP)
		{
			LD_CHECK(depth != 0);
			--depth;
			cur = clip_stack[depth];
			b0 = b0_stack[depth];
			b1 = b1_stack[depth];
		}
		else
		{
			hit = ld_rect_intersect(e->reach, cur);
			if (ld_rect_is_empty(hit))
			{
				i = op == DRAW_OP_CLIP_PUSH || op == DRAW_OP_LAYER_PUSH ? (size_t)cmd->count + 1 : i + 1;
				continue;
			}
			b0 = (size_t)(((int64_t)hit.top - f->region.top) / bin_rows);
			b1 = (size_t)(((int64_t)hit.bottom - 1 - f->region.top) / bin_rows);
		}
		if (cmds == NULL)
		{
			if (!dd_add_size(*total, b1 - b0 + 1, total) || *total > DRAW_RASTER_MAX_BIN_ENTRIES)
			{
				return false;
			}
			for (size_t b = b0; b <= b1; ++b)
			{
				++slots[b];
			}
		}
		else
		{
			for (size_t b = b0; b <= b1; ++b)
			{
				cmds[slots[b]++] = (uint32_t)i;
			}
		}
		if (op == DRAW_OP_CLIP_PUSH)
		{
			LD_CHECK(depth < DRAW_CLIP_DEPTH);
			clip_stack[depth] = cur;
			b0_stack[depth] = b0;
			b1_stack[depth] = b1;
			++depth;
			cur = hit;
			++i;
		}
		else if (op == DRAW_OP_LAYER_PUSH)
		{
			i = (size_t)cmd->count + 1;
		}
		else
		{
			++i;
		}
	}
	return true;
}

// Bins the group's commands into one flat index array per bin when there are multiple bands, so each band visits only
// the commands whose reach meets its bin. A bin covers one band, or, where the bands outnumber the bins allowed or the
// binned indices pass their cap, a span of bands doubled until both fit; a band still passes over the commands of its
// bin that miss it. One bin left scans directly.
static dd_status draw_raster_build_bins(draw_raster_frame* f)
{
	const dd_arena_mark mark = dd_arena_save(f->scratch);
	size_t* offsets = NULL;
	size_t* cursor;
	uint32_t* cmds;
	size_t bins;
	size_t total;
	uint64_t span;

	f->bin_offsets = NULL;
	f->bin_cmds = NULL;
	f->bin_span = 1;
	if (f->bands <= 1 || f->begin >= f->end)
	{
		return DD_OK;
	}

	// Pass 1: count binned entries per bin, coarsening the bins until they fit.
	span = (f->bands + DRAW_RASTER_MAX_BIN_BANDS - 1) / DRAW_RASTER_MAX_BIN_BANDS;
	for (;;)
	{
		bins = (size_t)((f->bands + span - 1) / span);
		if (bins <= 1)
		{
			dd_arena_restore(f->scratch, mark);
			return DD_OK;
		}
		if (offsets == NULL)
		{
			offsets = (size_t*)dd_arena_array(f->scratch, bins + 1, sizeof *offsets, _Alignof(size_t));
			if (offsets == NULL)
			{
				dd_arena_restore(f->scratch, mark);
				return DD_NO_MEMORY;
			}
		}
		else
		{
			memset(offsets, 0, (bins + 1) * sizeof *offsets);
		}
		total = 0;
		if (draw_raster_walk_bins(f, (int64_t)span * f->rows, offsets, NULL, &total))
		{
			break;
		}
		span *= 2;
	}

	{
		size_t running = 0;
		for (size_t b = 0; b < bins; ++b)
		{
			const size_t count = offsets[b];
			offsets[b] = running;
			running += count;
		}
		offsets[bins] = running;
	}

	f->bin_span = span;
	if (total == 0)
	{
		f->bin_offsets = offsets;
		return DD_OK;
	}

	cmds = (uint32_t*)dd_arena_alloc_uninit(f->scratch, total * sizeof *cmds, _Alignof(uint32_t));
	cursor = (size_t*)dd_arena_alloc_uninit(f->scratch, bins * sizeof *cursor, _Alignof(size_t));
	if (cmds == NULL || cursor == NULL)
	{
		f->bin_span = 1;
		dd_arena_restore(f->scratch, mark);
		return DD_NO_MEMORY;
	}
	memcpy(cursor, offsets, bins * sizeof *cursor);

	// Pass 2: fill command indices per bin.
	(void)draw_raster_walk_bins(f, (int64_t)span * f->rows, cursor, cmds, &total);

	f->bin_offsets = offsets;
	f->bin_cmds = cmds;
	return DD_OK;
}

// Sizes the column tap tables for the images in this group, clipped to region. Only populated when a group spans more
// than one band so tables are reused across bands.
static dd_status draw_raster_plan_tables(draw_raster_frame* f)
{
	f->tables = 0;
	f->table_total = 0;
	if (f->bands <= 1)
	{
		return DD_OK;
	}
	for (size_t i = f->begin; i < f->end;)
	{
		const draw_cmd* cmd = &f->list->commands.p[i];
		draw_raster_entry* e = &f->entries[i];
		if ((draw_op)cmd->op == DRAW_OP_LAYER_PUSH)
		{
			i = (size_t)cmd->count + 1;
			continue;
		}
		if ((draw_op)cmd->op == DRAW_OP_IMAGE && e->view != NULL)
		{
			const ld_rect clipped = ld_rect_intersect(cmd->p.image.dst, f->region);
			if (!ld_rect_is_empty(clipped))
			{
				const int64_t width = (int64_t)clipped.right - clipped.left;
				const size_t taps = cmd->sampler == DRAW_SAMPLER_POINT      ? 1
				                    : cmd->sampler == DRAW_SAMPLER_BILINEAR ? 2
				                                                            : 4;
				size_t count = 0;
				size_t next_total = 0;
				if (width > 0)
				{
					if (!dd_mul_size((size_t)width, taps, &count) || !dd_add_size(f->table_total, count, &next_total))
					{
						return DD_NO_MEMORY;
					}
					e->table = f->tables++;
					e->table_base = f->table_total;
					e->table_count = count;
					f->table_total = next_total;
				}
			}
		}
		++i;
	}
	return DD_OK;
}

// The worker's column tables: one slot per image of this group, and the entries their tables fill, both taken from the
// worker's arena for the group, so no primitive frees them. Each slot's table is worked out by the worker the first
// time one of its bands draws the image.
static dd_status draw_raster_reserve_tables(const draw_raster_frame* f, draw_raster_worker* worker)
{
	dd_arena* a = worker->arena;
	int32_t* offsets;
	float* weights;
	size_t total;
	worker->slots = NULL;
	if (f->tables == 0)
	{
		return DD_OK;
	}
	worker->slots = (draw_taps*)dd_arena_array(a, f->tables, sizeof *worker->slots, _Alignof(draw_taps));
	if (worker->slots == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (f->table_total == 0)
	{
		return DD_OK;
	}
	if (!dd_mul_size(f->table_total, sizeof *offsets, &total))
	{
		return DD_NO_MEMORY;
	}
	offsets = (int32_t*)dd_arena_alloc_uninit(a, total, _Alignof(int32_t));
	if (!dd_mul_size(f->table_total, sizeof *weights, &total))
	{
		return DD_NO_MEMORY;
	}
	weights = (float*)dd_arena_alloc_uninit(a, total, _Alignof(float));
	if (offsets == NULL || weights == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = f->begin; i < f->end;)
	{
		const draw_cmd* cmd = &f->list->commands.p[i];
		const draw_raster_entry* e = &f->entries[i];
		draw_taps* slot;
		if ((draw_op)cmd->op == DRAW_OP_LAYER_PUSH)
		{
			i = (size_t)cmd->count + 1;
			continue;
		}
		if (e->table_count != 0)
		{
			slot = &worker->slots[e->table];
			slot->offsets = offsets + e->table_base;
			slot->weights = weights + e->table_base;
			slot->cap = e->table_count;
			slot->valid = false;
		}
		++i;
	}
	return DD_OK;
}

static void* draw_raster_meter_alloc(void* ctx, const size_t size)
{
	draw_raster_meter* m = (draw_raster_meter*)ctx;
	void* p = m->inner->alloc(m->inner->ctx, size);
	if (p != NULL)
	{
		m->live += size;
		if (m->live > m->peak)
		{
			m->peak = m->live;
		}
	}
	return p;
}

static void draw_raster_meter_free(void* ctx, void* p, const size_t size)
{
	draw_raster_meter* m = (draw_raster_meter*)ctx;
	if (p != NULL)
	{
		m->live = m->live >= size ? m->live - size : 0;
	}
	m->inner->free(m->inner->ctx, p, size);
}

// Puts the meter between a growable arena and its allocator; a fixed arena takes no chunks, and is left alone.
static void draw_raster_meter_attach(draw_raster_meter* m, dd_arena* a)
{
	memset(m, 0, sizeof *m);
	if (a->alloc == NULL)
	{
		return;
	}
	m->inner = a->alloc;
	m->self.alloc = draw_raster_meter_alloc;
	m->self.free = draw_raster_meter_free;
	m->self.ctx = m;
	a->alloc = &m->self;
}

// Gives the arena its allocator back once it is restored to mark, then, where the frame took chunks beyond the room the
// mark left, reserves a region that holds all it took at once (an eighth more for the pieces' alignment), so a mark
// taken after it keeps that region. A refused reservation leaves the arena as it was: the next frame takes chunks as
// this one did.
static void draw_raster_meter_settle(draw_raster_meter* m, dd_arena* a, const dd_arena_mark mark)
{
	size_t need;
	if (m->inner == NULL)
	{
		return;
	}
	a->alloc = m->inner;
	m->inner = NULL;
	if (m->peak == 0 || !dd_add_size(mark.base != NULL ? mark.cap - mark.used : 0, m->peak, &need) ||
	    !dd_add_size(need, need / 8, &need))
	{
		return;
	}
	if (!dd_arena_reserve(a, need))
	{
		dd_arena_restore(a, dd_arena_save(a));
	}
}

// Restores the first count workers' arenas to the marks they stood at, and copies each back to the caller's.
static void draw_raster_release_workers(draw_raster_frame* f, const uint32_t count, const bool spread)
{
	for (uint32_t w = 0; w < count; ++w)
	{
		draw_raster_worker* worker = draw_raster_worker_at(f, w);
		if (!worker->owns_mark)
		{
			continue;
		}
		dd_arena_restore(&worker->store, worker->mark);
		draw_raster_meter_settle(&worker->meter, &worker->store, worker->mark);
		f->worker_arenas.p[spread ? w : 0] = worker->store;
	}
}

// Replays commands begin to end over region of canvas: its rows cut into bands, each band a task of the dispatch where
// the region repays spreading them, and the workers' counts added to the frame's totals. Its scratch is given back when
// it ends.
static dd_status draw_raster_group(draw_raster_frame* f, const draw_canvas canvas, const ld_point origin,
                                   const ld_rect region, const size_t begin, const size_t end)
{
	const int64_t height = (int64_t)region.bottom - region.top;
	// The workers a group spreads over: the dispatch's width, or as many as the caller gave arenas for, when fewer.
	const uint32_t lanes = f->worker_arenas.len < f->width ? (uint32_t)f->worker_arenas.len : f->width;
	const bool wants = lanes > 1 && draw_raster_area(region) >= f->shared;
	uint64_t cached = DRAW_RASTER_BAND_BYTES / (uint64_t)(canvas.stride > 0 ? canvas.stride : 1);
	uint64_t rows;
	const dd_arena_mark mark = dd_arena_save(f->scratch);
	dd_status result = DD_OK;
	bool spread;
	size_t record;

	f->canvas = canvas;
	f->origin = origin;
	f->region = region;
	f->begin = begin;
	f->end = end;
	f->tables = 0;
	f->table_total = 0;
	f->bin_offsets = NULL;
	f->bin_cmds = NULL;
	f->bin_span = 1;
	// One worker takes cache-sized bands. Several take about four a worker, so they finish together; no band is under
	// the minimum, since each costs a pass over the commands.
	if (cached < DRAW_RASTER_MIN_BAND_ROWS)
	{
		cached = DRAW_RASTER_MIN_BAND_ROWS;
	}
	if (f->band_rows != 0)
	{
		rows = f->band_rows;
	}
	else if (wants)
	{
		const uint64_t share = ((uint64_t)height + (uint64_t)lanes * 4 - 1) / ((uint64_t)lanes * 4);
		rows = share < DRAW_RASTER_MIN_BAND_ROWS ? DRAW_RASTER_MIN_BAND_ROWS : share > cached ? cached : share;
	}
	else
	{
		rows = cached;
	}
	f->rows = rows > INT32_MAX ? INT32_MAX : (int32_t)rows;
	f->bands = (uint64_t)((height + f->rows - 1) / f->rows);
	spread = wants && f->bands > 1;
	f->worker_count = spread ? lanes : 1;

	result = draw_raster_plan_tables(f);
	if (result == DD_OK)
	{
		result = draw_raster_build_bins(f);
	}
	if (result != DD_OK)
	{
		dd_arena_restore(f->scratch, mark);
		return result;
	}

	// Each worker's record starts a line of its own: its counts and its arena are written as its bands replay.
	size_t bytes;
	if (!dd_align_size(sizeof(draw_raster_worker), DRAW_RASTER_WORKER_ALIGN, &record) ||
	    !dd_mul_size(record, f->worker_count, &bytes))
	{
		dd_arena_restore(f->scratch, mark);
		return DD_NO_MEMORY;
	}
	f->worker_stride = record;
	f->worker_bytes = (uint8_t*)dd_arena_alloc(f->scratch, bytes, DRAW_RASTER_WORKER_ALIGN);
	if (f->worker_bytes == NULL)
	{
		dd_arena_restore(f->scratch, mark);
		return DD_NO_MEMORY;
	}
	for (uint32_t w = 0; w < f->worker_count; ++w)
	{
		draw_raster_worker* worker = draw_raster_worker_at(f, w);
		worker->owns_mark = f->worker_arenas.len != 0;
		if (worker->owns_mark)
		{
			// The worker's copy of its arena keeps the chunk it has: a zero-byte allocation takes the first chunk if
			// there is none, and the mark is taken after it, so the restore at the group's end frees only what the
			// group took beyond the mark.
			worker->store = f->worker_arenas.p[spread ? w : 0];
			worker->arena = &worker->store;
			(void)dd_arena_alloc_uninit(worker->arena, 0, 1);
			worker->mark = dd_arena_save(worker->arena);
			draw_raster_meter_attach(&worker->meter, worker->arena);
		}
		else
		{
			worker->arena = f->scratch;
		}
		result = draw_raster_reserve_tables(f, worker);
		if (result != DD_OK)
		{
			draw_raster_release_workers(f, w + 1, spread);
			dd_arena_restore(f->scratch, mark);
			return result;
		}
	}

	if (spread && lanes == f->width)
	{
		dd_dispatch_run(f->dispatch, (size_t)f->bands, draw_raster_band_task, f);
	}
	else if (spread)
	{
		dd_dispatch_run(f->dispatch, lanes, draw_raster_lane_task, f);
	}
	else
	{
		for (uint64_t b = 0; b < f->bands; ++b)
		{
			draw_raster_band_task(f, (size_t)b, 0);
		}
	}
	f->workers_used = spread ? f->worker_count : 1;
	for (uint32_t w = 0; w < f->worker_count; ++w)
	{
		const draw_raster_worker* worker = draw_raster_worker_at(f, w);
		if (worker->failed)
		{
			result = DD_NO_MEMORY;
		}
		f->totals.commands_replayed += worker->stats.commands_replayed;
		f->totals.commands_scanned += worker->stats.commands_scanned;
		f->totals.text_draws += worker->stats.text_draws;
		f->totals.glyphs += worker->stats.glyphs;
		f->totals.image_draws += worker->stats.image_draws;
		f->totals.image_pixels += worker->stats.image_pixels;
	}
	draw_raster_release_workers(f, f->worker_count, spread);
	dd_arena_restore(f->scratch, mark);
	return result;
}

static dd_status draw_raster_run(const draw_frame* frame, dd_arena* scratch, const ld_rect damage, draw_stats* stats)
{
	draw_raster_frame f;
	dd_status result;
	memset(&f, 0, sizeof f);
	f.damage = damage;
	f.list = frame->list;
	f.textures = frame->textures;
	f.atlas = frame->atlas;
	f.kernels = draw_kernels_select(frame->cpu, frame->kernels);
	f.scratch = scratch;
	f.dispatch = frame->dispatch;
	f.width = dd_dispatch_width(frame->dispatch);
	f.shared = frame->shared_pixels != 0 ? frame->shared_pixels : DRAW_RASTER_SHARED_PIXELS;
	f.band_rows = frame->band_rows;
	f.worker_arenas = frame->workers;

	result = draw_raster_entries(&f);
	if (result == DD_OK)
	{
		if (f.atlas != NULL)
		{
			draw_raster_pages(&f);
		}
		draw_raster_layers_bounds(&f);
		draw_raster_layers_place(&f);
		result = draw_raster_prepare_planar(&f);
	}
	if (result == DD_OK)
	{
		result = draw_raster_layers_render(&f);
	}
	if (result == DD_OK)
	{
		const ld_point origin = {0, 0};
		result = draw_raster_group(&f, draw_canvas_of(frame->target), origin, damage, 0, frame->list->commands.len);
	}

	if (stats != NULL)
	{
		memset(stats, 0, sizeof *stats);
		stats->frames = 1;
		stats->pixels = draw_raster_area(damage);
		stats->bands = f.bands;
		stats->commands = frame->list->commands.len;
		stats->commands_replayed = f.totals.commands_replayed;
		stats->commands_scanned = f.totals.commands_scanned;
		stats->text_draws = f.totals.text_draws;
		stats->glyphs = f.totals.glyphs;
		stats->glyphs_left_out = f.totals.glyphs_left_out;
		stats->image_draws = f.totals.image_draws;
		stats->image_pixels = f.totals.image_pixels;
		stats->layers = f.totals.layers;
		stats->workers_used = f.workers_used;
	}
	return result;
}

static bool draw_raster_target_ok(const dd_image_slice* t)
{
	return t->pixels != NULL && t->width > 0 && t->height > 0 &&
	       (t->format == DD_PIXEL_BGRA8 || t->format == DD_PIXEL_BGRX8) && (int64_t)t->stride >= (int64_t)t->width * 4;
}

dd_status draw_raster(const draw_frame* frame, dd_arena* scratch, draw_stats* stats)
{
	dd_arena_mark mark;
	draw_raster_meter meter;
	ld_rect whole;
	ld_rect damage;
	dd_status status;
	if (frame == NULL || frame->list == NULL || scratch == NULL || !draw_raster_target_ok(&frame->target))
	{
		return DD_INVALID_ARGUMENT;
	}
	if ((uint32_t)frame->kernels >= (uint32_t)DRAW_KERNELS_LEVEL_COUNT)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (frame->atlas == NULL && (frame->list->texts.count != 0 || draw_raster_has_op(frame->list, DRAW_OP_TEXT)))
	{
		return DD_INVALID_ARGUMENT;
	}
	// A list whose recording failed is incomplete, and is not drawn.
	if (frame->list->failed)
	{
		return DD_NO_MEMORY;
	}

	whole.left = 0;
	whole.top = 0;
	whole.right = frame->target.width;
	whole.bottom = frame->target.height;
	damage = ld_rect_intersect(frame->damage, whole);

	// The scratch keeps the chunk it has: a zero-byte allocation takes the first chunk if there is none, so the mark is
	// taken after it and the restore at the end frees only what the frame took beyond the mark. What it took is
	// reserved once the frame is given back, so a frame like it takes no chunk at all.
	(void)dd_arena_alloc_uninit(scratch, 0, 1);
	mark = dd_arena_save(scratch);
	draw_raster_meter_attach(&meter, scratch);
	if (ld_rect_is_empty(damage))
	{
		if (stats != NULL)
		{
			memset(stats, 0, sizeof *stats);
			stats->commands = frame->list->commands.len;
		}
		status = DD_OK;
	}
	else
	{
		status = draw_raster_run(frame, scratch, damage, stats);
	}
	dd_arena_restore(scratch, mark);
	draw_raster_meter_settle(&meter, scratch, mark);
	return status;
}
