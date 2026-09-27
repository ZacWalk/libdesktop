// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: drawing and presenting. A window's ui gives each frame as layers, one for each view, which the platform
// keeps between frames: a layer's pixels are drawn by the CPU rasteriser from the list ui gives when its view changed -
// over its damage alone - and are borrowed by the run's texture table. Each surface - the window, and each of its
// popups - is then a short list of those pictures over its ground, made again where something changed, which the
// backend shows. A device picture sits below a transparent opening in its layer. A screenshot or software
// presentation reads it back only when replaying the composite.

#include "pf_internal.h"
#include "../ui/ui_frame.h"
#include "../draw/video.h"
#include "libdesktop/platform/image.h"

#include <math.h>
#include <string.h>

static const dd_image_view* read_video(void* surface)
{
	return pf_video_surface_read(surface);
}

dd_status pf_video_surface_set_frame(draw_textures* textures, pf_video_surface* surface, int32_t width, int32_t height,
                                     const void* owner, void (*release)(const void*), draw_texture_ref* ref)
{
	return draw_textures_set_video(textures, surface, width, height, read_video, owner, release, ref);
}

/* ---- The rasteriser's threads ------------------------------------------------------------------------------------ */

typedef struct pool_job
{
	dd_task_fn* task;
	void* task_ctx;
} pool_job;

static void pool_task(void* ctx, size_t task, uint32_t worker)
{
	const pool_job* job = (const pool_job*)ctx;
	job->task(job->task_ctx, task, worker);
}

/* A frame's bands on sys's pool, the loop's thread among them, which waits for the last: what the bands take from their
   arenas is taken while it waits. */
static void pool_run(void* ctx, size_t count, dd_task_fn* task, void* task_ctx)
{
	(void)ctx;
	pool_job job;
	job.task = task;
	job.task_ctx = task_ctx;
	sys_pool_run(&pf.pool, pool_task, &job, count);
}

dd_status pf_raster_begin(void)
{
	/* Half the processors, at most eight: more wake more than they save. */
	uint32_t participants = sys_cpu_count() / 2;
	if (participants < 1)
	{
		participants = 1;
	}
	if (participants > PF_RASTER_THREADS)
	{
		participants = PF_RASTER_THREADS;
	}
	pf.raster_threads = 1;
	if (participants > 1 && sys_pool_start(&pf.pool, participants, NULL) == DD_OK)
	{
		pf.pool_open = true;
		pf.raster_threads = participants;
	}
	memset(&pf.dispatch, 0, sizeof pf.dispatch);
	pf.dispatch.run = pf.pool_open ? pool_run : NULL;
	pf.dispatch.width = pf.raster_threads;
	dd_arena_init_growable(&pf.scratch, pf_alloc(), PF_RASTER_CHUNK);
	for (uint32_t i = 0; i < PF_RASTER_THREADS; ++i)
	{
		dd_arena_init_growable(&pf.task_arenas[i], pf_alloc(), PF_RASTER_TASK_CHUNK);
	}
	const uint32_t features = sys_cpu_features();
	uint32_t cpu = 0;
	if ((features & SYS_CPU_SSE2) != 0)
	{
		cpu |= DRAW_CPU_SSE2;
	}
	if ((features & SYS_CPU_AVX2) != 0)
	{
		cpu |= DRAW_CPU_AVX2;
	}
	if ((features & SYS_CPU_NEON) != 0)
	{
		cpu |= DRAW_CPU_NEON;
	}
	pf.raster_cpu = cpu;
	return DD_OK;
}

void pf_raster_end(void)
{
	if (pf.pool_open)
	{
		sys_pool_stop(&pf.pool);
	}
	pf.pool_open = false;
	for (uint32_t i = 0; i < PF_RASTER_THREADS; ++i)
	{
		dd_arena_free(&pf.task_arenas[i]);
	}
	dd_arena_free(&pf.scratch);
}

/* Draws a list with the atlas as it is. */
static dd_status raster_list(const draw_list* list, dd_image_slice target, ld_rect damage, draw_stats* stats)
{
	draw_frame f;
	memset(&f, 0, sizeof f);
	f.target = target;
	f.damage = damage;
	f.list = list;
	f.textures = pf.textures;
	f.atlas = pf.atlas;
	f.dispatch = pf.pool_open ? &pf.dispatch : NULL;
	f.workers.p = pf.task_arenas;
	f.workers.len = pf.pool_open ? pf.raster_threads : 1;
	f.cpu = pf.raster_cpu;
	return draw_raster(&f, &pf.scratch, stats);
}

static dd_status raster(const draw_list* list, dd_image_slice target, ld_rect damage, draw_stats* stats)
{
	draw_atlas_frame_begin(pf.atlas);
	return raster_list(list, target, damage, stats);
}

/* Begins the atlas's next frame early for glyphs the last one left out. False where that made no room for them. */
static bool atlas_renew(void)
{
	const uint64_t epoch = draw_atlas_epoch(pf.atlas);
	draw_atlas_frame_begin(pf.atlas);
	return draw_atlas_epoch(pf.atlas) != epoch;
}

dd_status pf_frame_raster(const pf_frame* frame, dd_image_slice target, ld_rect damage)
{
	return raster(frame->list, target, damage, NULL);
}

dd_status pf_frame_resolve(const pf_frame* frame)
{
	if (frame->atlas == NULL || frame->list == NULL)
	{
		return DD_OK;
	}
	draw_atlas_frame_begin(frame->atlas);
	const draw_cmd_view cmds = draw_list_commands(frame->list);
	dd_status result = DD_OK;
	for (size_t i = 0; i < cmds.len; ++i)
	{
		const draw_cmd* c = &cmds.p[i];
		if (c->op != DRAW_OP_TEXT)
		{
			continue;
		}
		const draw_text_layout* layout = draw_list_layout(frame->list, c);
		if (layout == NULL)
		{
			continue;
		}
		const dd_status status = draw_text_resolve(frame->atlas, layout);
		if (status != DD_OK)
		{
			result = status;
		}
	}
	return result;
}

/* ---- Layers ------------------------------------------------------------------------------------------------------ */

/* The layer of key: looked for first at hint, where the last frame's list put the layer this frame lists at hint, since
   the layers are kept in that order and a frame mostly lists them as the last did. */
static pf_layer* layer_find(pf_window* w, uint32_t key, uint32_t hint)
{
	if (hint < w->layer_count && w->layers[hint].key == key)
	{
		return &w->layers[hint];
	}
	for (uint32_t i = 0; i < w->layer_count; ++i)
	{
		if (w->layers[i].key == key)
		{
			return &w->layers[i];
		}
	}
	return NULL;
}

static pf_layer* layer_add(pf_window* w, uint32_t key)
{
	if (w->layer_count == w->layer_cap)
	{
		const uint32_t cap = w->layer_cap == 0 ? 16 : w->layer_cap * 2;
		pf_layer* grown = (pf_layer*)dd_alloc(pf_alloc(), (size_t)cap * sizeof(pf_layer));
		if (grown == NULL)
		{
			return NULL;
		}
		if (w->layer_count != 0)
		{
			memcpy(grown, w->layers, (size_t)w->layer_count * sizeof(pf_layer));
		}
		dd_free(pf_alloc(), w->layers, (size_t)w->layer_cap * sizeof(pf_layer));
		w->layers = grown;
		w->layer_cap = cap;
	}
	pf_layer* l = &w->layers[w->layer_count++];
	memset(l, 0, sizeof *l);
	l->key = key;
	return l;
}

static void layer_pixels_free(pf_layer* l)
{
	if (l->texture.generation != 0)
	{
		draw_textures_remove(pf.textures, l->texture);
	}
	memset(&l->texture, 0, sizeof l->texture);
	l->video = (draw_image_op){0};
	l->overlay_hash = 0;
	dd_free(pf_alloc(), l->pixels, l->bytes);
	l->pixels = NULL;
	l->bytes = 0;
	memset(&l->held, 0, sizeof l->held);
}

/* The native window that shows a surface of owner: the owner for 0, its popup otherwise; null for a popup that has
   gone. */
static pf_window* surface_native(pf_window* owner, uint32_t surface)
{
	return surface == 0 ? owner : pf_popup_find(owner, surface);
}

static void owe(pf_window* owner, uint32_t surface, ld_rect r)
{
	pf_window* target = surface_native(owner, surface);
	if (target == NULL || ld_rect_is_empty(r))
	{
		return;
	}
	target->damage = pf_rect_add(target->damage, ld_rect_intersect(r, pf_rect_of_size(target->client)));
}

/* The layers back to front by the order the frame listed them in: an insertion sort, which costs a pass over them for
   a frame that lists them as the last did. */
static void layers_sort(pf_window* w)
{
	for (uint32_t i = 1; i < w->layer_count; ++i)
	{
		if (w->layers[i - 1].order <= w->layers[i].order)
		{
			continue;
		}
		const pf_layer moving = w->layers[i];
		uint32_t j = i;
		while (j > 0 && w->layers[j - 1].order > moving.order)
		{
			w->layers[j] = w->layers[j - 1];
			--j;
		}
		w->layers[j] = moving;
	}
}

void pf_layers_free(pf_window* w)
{
	for (uint32_t i = 0; i < w->layer_count; ++i)
	{
		layer_pixels_free(&w->layers[i]);
	}
	dd_free(pf_alloc(), w->layers, (size_t)w->layer_cap * sizeof(pf_layer));
	w->layers = NULL;
	w->layer_count = 0;
	w->layer_cap = 0;
}

void pf_layers_free_surface(pf_window* owner, uint32_t surface)
{
	uint32_t kept = 0;
	for (uint32_t i = 0; i < owner->layer_count; ++i)
	{
		if (owner->layers[i].surface == surface)
		{
			layer_pixels_free(&owner->layers[i]);
		}
		else
		{
			owner->layers[kept++] = owner->layers[i];
		}
	}
	owner->layer_count = kept;
}

static dd_image_slice layer_slice(const pf_layer* l)
{
	dd_image_slice s;
	memset(&s, 0, sizeof s);
	s.pixels = l->pixels;
	s.stride = (ptrdiff_t)l->held.width * 4;
	s.width = l->size.width;
	s.height = l->size.height;
	s.format = DD_PIXEL_BGRA8;
	return s;
}

/* A side of a layer's pixels made for want where held is too small: a quarter more than held where that is enough, so
   that a layer that grows frame by frame - a splitter dragged, a panel animated - is not made again at each. */
static int32_t layer_side(int32_t want, int32_t held)
{
	if (want <= held)
	{
		return held;
	}
	const int64_t grown = (int64_t)held + held / 4;
	return (int64_t)want > grown ? want : (int32_t)grown;
}

/* A layer's pixels that its bounds' size fits in, lent to the texture table at that size. They are made again only to
   grow, or to shrink where a quarter of them would do; where the size changed *fresh says so, they are cleared to
   transparent, and the layer is then drawn whole. */
static dd_status layer_size(pf_layer* l, ld_size size, bool* fresh)
{
	*fresh = false;
	if (l->pixels != NULL && l->size.width == size.width && l->size.height == size.height)
	{
		return DD_OK;
	}
	*fresh = true;
	if (size.width <= 0 || size.height <= 0)
	{
		layer_pixels_free(l);
		l->size = size;
		return DD_OK;
	}
	const bool fits = l->pixels != NULL && size.width <= l->held.width && size.height <= l->held.height &&
	                  (int64_t)size.width * size.height * 4 >= (int64_t)l->held.width * l->held.height;
	if (fits)
	{
		/* The texture is lent again at the new size: the table's view of it is its size. */
		draw_textures_remove(pf.textures, l->texture);
		memset(&l->texture, 0, sizeof l->texture);
		const size_t stride = (size_t)l->held.width * 4;
		for (int32_t y = 0; y < size.height; ++y)
		{
			memset(l->pixels + (size_t)y * stride, 0, (size_t)size.width * 4);
		}
	}
	else
	{
		ld_size want;
		want.width = layer_side(size.width, l->pixels != NULL ? l->held.width : 0);
		want.height = layer_side(size.height, l->pixels != NULL ? l->held.height : 0);
		if ((int64_t)want.width * want.height > (int64_t)size.width * size.height * 4)
		{
			want = size;
		}
		layer_pixels_free(l);
		l->size = size;
		size_t stride = 0;
		size_t bytes = 0;
		if (!dd_mul_size((size_t)want.width, 4, &stride) || !dd_mul_size(stride, (size_t)want.height, &bytes))
		{
			return DD_TOO_LARGE;
		}
		uint8_t* pixels = (uint8_t*)dd_alloc(pf_alloc(), bytes);
		if (pixels == NULL)
		{
			return DD_NO_MEMORY;
		}
		memset(pixels, 0, bytes);
		l->pixels = pixels;
		l->bytes = bytes;
		l->held = want;
	}
	l->size = size;
	const dd_status status = draw_textures_borrow(pf.textures, dd_image_slice_view(layer_slice(l)), &l->texture);
	if (status != DD_OK)
	{
		layer_pixels_free(l);
		return status;
	}
	return DD_OK;
}

/* Replace an opaque picture by a transparent clear at exactly its position in the command stream.
   Later subtitles and controls remain above it. Nested opacity groups need ordinary rasterisation. */
static uint64_t separate_video(pf_layer* l, draw_list* list, dd_arena* arena)
{
	l->video = (draw_image_op){0};
	const draw_cmd_view cmds = list->commands;
	for (size_t i = 0; i < cmds.len; ++i)
	{
		const draw_cmd* c = &cmds.p[i];
		if (c->op != DRAW_OP_IMAGE || c->p.image.radius != 0 || c->p.image.alpha != 1.0f ||
		    draw_textures_video(pf.textures, c->p.image.texture) == NULL)
		{
			continue;
		}
		ld_rect clip = pf_rect_of_size(l->size);
		for (size_t j = 0; j < i; ++j)
		{
			const draw_cmd* push = &cmds.p[j];
			if (push->count > i && push->op == DRAW_OP_LAYER_PUSH)
			{
				return 0;
			}
			if (push->count > i && push->op == DRAW_OP_CLIP_PUSH)
			{
				clip = ld_rect_intersect(clip, push->p.clip.rect);
			}
		}
		draw_cmd* copy = dd_arena_array(arena, cmds.len, sizeof *copy, _Alignof(draw_cmd));
		if (copy == NULL)
		{
			return 0;
		}
		memcpy(copy, cmds.p, cmds.len * sizeof *copy);
		l->video = c->p.image;
		l->video_clip = clip;
		l->video_sampler = (draw_sampler)c->sampler;
		copy[i] = (draw_cmd){.op = DRAW_OP_CLEAR, .p.rect.rect = c->p.image.dst};
		list->commands.p = copy;
		uint64_t hash = ui_core_hash_span(0, list, (draw_span){.count = (uint32_t)cmds.len});
		for (size_t j = 0; j < cmds.len; ++j)
		{
			const draw_cmd* other = &copy[j];
			draw_texture_ref ref;
			switch (other->op)
			{
			case DRAW_OP_IMAGE: ref = other->p.image.texture; break;
			case DRAW_OP_IMAGE_QUAD:
			case DRAW_OP_IMAGE_GRADED: ref = other->p.quad.texture; break;
			case DRAW_OP_PANORAMA: ref = other->p.panorama.texture; break;
			default: continue;
			}
			hash = (hash ^ draw_textures_version(pf.textures, ref)) * UINT64_C(1099511628211);
		}
		return hash;
	}
	return 0;
}

static void layer_clear(pf_layer* l, ld_rect r)
{
	const dd_image_slice target = layer_slice(l);
	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		memset(l->pixels + (size_t)y * (size_t)target.stride + (size_t)r.left * 4, 0, (size_t)(r.right - r.left) * 4);
	}
}

static dd_status layer_draw(pf_layer* l, const draw_list* list, ld_rect damage, bool whole, dd_arena* arena)
{
	const dd_image_slice target = layer_slice(l);
	const ld_rect r = ld_rect_intersect(damage, pf_rect_of_size(l->size));
	if (ld_rect_is_empty(r) || l->pixels == NULL)
	{
		return DD_OK;
	}
	draw_list overlay = *list;
	const uint64_t hash = separate_video(l, &overlay, arena);
	if (!whole && hash != 0 && hash == l->overlay_hash)
	{
		return DD_OK;
	}
	draw_stats stats;
	layer_clear(l, r);
	dd_status status = raster(&overlay, target, r, &stats);
	/* A layer is drawn again only where its view changes, so glyphs a full atlas left out are drawn now. */
	if (status == DD_OK && stats.glyphs_left_out != 0 && atlas_renew())
	{
		layer_clear(l, r);
		status = raster_list(&overlay, target, r, &stats);
	}
	l->overlay_hash = status == DD_OK ? hash : 0;
	/* The pixels changed in place: record the dirty sub-rectangle so a GPU backend can upload only what changed. */
	(void)draw_textures_replace_rect(pf.textures, l->texture, dd_image_slice_view(target), r);
	return status;
}

static bool transform_valid(draw_layer_transform t)
{
	return t.scale_x > 0.0f && t.scale_y > 0.0f && isfinite(t.scale_x) && isfinite(t.scale_y) && isfinite(t.offset_x) &&
	       isfinite(t.offset_y);
}

/* ui's transform, with an all-zero one taken as none. */
static draw_layer_transform transform_of(draw_layer_transform t)
{
	if (t.scale_x == 0.0f && t.scale_y == 0.0f && t.offset_x == 0.0f && t.offset_y == 0.0f)
	{
		return draw_layer_identity();
	}
	return t;
}

static int32_t round_half_up(double v)
{
	return (int32_t)floor(v + 0.5);
}

/* A rect of a layer's surface - its bounds, or a part of them - through its transform: its edges rounded to the nearest
   pixel, as draw lands an upright layer. */
static ld_rect place(ld_rect r, draw_layer_transform t)
{
	ld_rect out;
	out.left = round_half_up((double)t.scale_x * r.left + (double)t.offset_x);
	out.top = round_half_up((double)t.scale_y * r.top + (double)t.offset_y);
	out.right = round_half_up((double)t.scale_x * r.right + (double)t.offset_x);
	out.bottom = round_half_up((double)t.scale_y * r.bottom + (double)t.offset_y);
	return out;
}

static ld_rect placed_of(ld_rect bounds, draw_layer_transform t, ld_rect clip)
{
	if (!transform_valid(t))
	{
		return pf_rect_empty();
	}
	return ld_rect_intersect(place(bounds, t), clip);
}

static bool same_rect(ld_rect a, ld_rect b)
{
	return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

static bool same_transform(draw_layer_transform a, draw_layer_transform b)
{
	return a.scale_x == b.scale_x && a.scale_y == b.scale_y && a.offset_x == b.offset_x && a.offset_y == b.offset_y;
}

/* One layer of the frame: its pixels made its bounds' size, what its view changed drawn, and what changed where it
   lands added to its surface's damage. */
static bool frame_layer(pf_window* w, const ui_layer* in, uint32_t order)
{
	pf_layer* l = layer_find(w, in->key, order);
	const bool known = l != NULL;
	const bool drawn = (in->flags & UI_LAYER_DRAWN) != 0 && in->list != NULL;
	if (!drawn && (l == NULL || l->pixels == NULL))
	{
		/* A fading outgoing view can no longer supply a list to replace missing pixels. */
		return true;
	}
	if (l == NULL)
	{
		l = layer_add(w, in->key);
		if (l == NULL)
		{
			pf_note("present", "a layer was refused: it will be drawn again whole");
			return false;
		}
	}
	if (known && l->surface != in->surface)
	{
		/* It moved to another surface: where it was is uncovered. */
		owe(w, l->surface, l->placed);
		l->placed = pf_rect_empty();
	}
	l->surface = in->surface;
	l->listed = true;
	ld_size size;
	size.width = in->bounds.right - in->bounds.left;
	size.height = in->bounds.bottom - in->bounds.top;
	bool fresh = false;
	bool ok = layer_size(l, size, &fresh) == DD_OK;
	if (!ok)
	{
		pf_note("present", "a layer's pixels were refused: it will be drawn again whole");
	}
	const bool whole = fresh || (in->flags & UI_LAYER_NEW) != 0;
	ld_rect redrawn = pf_rect_empty();
	if (drawn && l->pixels != NULL)
	{
		redrawn = whole ? pf_rect_of_size(l->size) : in->damage;
		if (layer_draw(l, in->list, redrawn, whole, &w->frame_arena) != DD_OK)
		{
			pf_note("present", "a layer's frame was refused: it will be drawn again whole");
			redrawn = pf_rect_of_size(l->size);
			ok = false;
		}
	}
	const draw_layer_transform t = transform_of(in->transform);
	const ld_rect placed = placed_of(in->bounds, t, in->clip);
	const bool moved = !known || fresh || !same_rect(placed, l->placed) || !same_rect(in->bounds, l->bounds) ||
	                   !same_transform(t, l->transform) || !same_rect(in->clip, l->clip) || in->opacity != l->opacity ||
	                   order != l->order;
	if (moved)
	{
		owe(w, l->surface, l->placed);
		owe(w, l->surface, placed);
	}
	else if (!ld_rect_is_empty(redrawn))
	{
		ld_rect part = redrawn;
		part.left += in->bounds.left;
		part.right += in->bounds.left;
		part.top += in->bounds.top;
		part.bottom += in->bounds.top;
		ld_rect landed = place(part, t);
		/* A layer that is scaled smears a changed pixel into its neighbours. */
		if (t.scale_x != 1.0f || t.scale_y != 1.0f)
		{
			landed.left -= 1;
			landed.top -= 1;
			landed.right += 1;
			landed.bottom += 1;
		}
		owe(w, l->surface, ld_rect_intersect(landed, placed));
	}
	l->placed = placed;
	l->bounds = in->bounds;
	l->transform = t;
	l->clip = in->clip;
	l->opacity = in->opacity;
	l->order = order;
	return ok;
}

static void retry_frame(pf_window* w, uint64_t now_ns)
{
	if (w->frame_due_ns == 0 || w->frame_due_ns <= now_ns)
	{
		w->frame_due_ns = now_ns + (uint64_t)PF_BLOCKED_POLL_MS * UINT64_C(1000000);
	}
}

void pf_window_paint(pf_window* w, uint64_t now_ns)
{
	const bool retry = w->frame_due_ns != 0 && now_ns >= w->frame_due_ns;
	if (!w->needs_frame && !retry)
	{
		return;
	}
	w->needs_frame = false;
	if (w->ui == NULL || w->client.width <= 0 || w->client.height <= 0)
	{
		w->frame_due_ns = 0;
		return;
	}
	dd_arena* arena = &w->frame_arena;
	if (!w->frame_ready)
	{
		(void)dd_arena_alloc(arena, 8, 8);
		w->frame_empty = dd_arena_save(arena);
		w->frame_ready = !arena->failed;
		if (!w->frame_ready)
		{
			dd_arena_free(arena);
			pf_note("present", "a frame arena was refused: it will be tried again");
			retry_frame(w, now_ns);
			return;
		}
	}
	ui_frame frame;
	memset(&frame, 0, sizeof frame);
	pf_busy_enter();
	const bool changed = ui_window_record_frame(w->ui, arena, &frame, retry);
	pf_busy_leave();
	if (w->closing)
	{
		dd_arena_restore(arena, w->frame_empty);
		return;
	}
	bool complete = frame.serial != 0;
	/* A window's first frame is drawn whatever its views have to draw - its ground where it shows none - so that it is
	   shown; a refused recording has no serial. */
	const bool first = !w->framed && frame.serial != 0;
	if (changed || first)
	{
		for (uint32_t k = 0; k < w->layer_count; ++k)
		{
			w->layers[k].listed = false;
		}
		for (size_t i = 0; i < frame.layer_count; ++i)
		{
			if (!frame_layer(w, &frame.layers[i], (uint32_t)i))
			{
				complete = false;
			}
		}
		/* A layer the frame no longer lists has gone with its view; the rest are kept in the frame's order. */
		uint32_t kept = 0;
		for (uint32_t k = 0; k < w->layer_count; ++k)
		{
			pf_layer* l = &w->layers[k];
			if (!l->listed)
			{
				owe(w, l->surface, l->placed);
				layer_pixels_free(l);
			}
			else
			{
				w->layers[kept++] = *l;
			}
		}
		w->layer_count = kept;
		layers_sort(w);
		if (w->ground != frame.ground || !w->framed)
		{
			w->ground = frame.ground;
			w->damage = pf_rect_of_size(w->client);
		}
		w->damage = pf_rect_add(w->damage, ld_rect_intersect(frame.damage, pf_rect_of_size(w->client)));
		for (size_t i = 0; i < frame.surface_count; ++i)
		{
			const ui_frame_surface* s = &frame.surfaces[i];
			pf_window* popup = pf_popup_find(w, s->surface);
			if (popup == NULL)
			{
				continue;
			}
			if (popup->ground != s->ground || !popup->framed)
			{
				popup->ground = s->ground;
				popup->framed = true;
				popup->damage = pf_rect_of_size(popup->client);
			}
		}
		w->framed = true;
	}
	/* The lists are drawn into the layers: the frame's arena is the window's again. */
	dd_arena_restore(arena, w->frame_empty);
	if (complete && retry)
	{
		w->frame_due_ns = 0;
	}
	else if (!complete)
	{
		if (frame.serial == 0)
		{
			pf_note("present", "a frame's recording was refused: it will be tried again");
		}
		retry_frame(w, now_ns);
	}
}

/* ---- Compositing ------------------------------------------------------------------------------------------------- */

static draw_sampler sampler_of(draw_layer_transform t)
{
	const bool whole = t.scale_x == 1.0f && t.scale_y == 1.0f && t.offset_x == floorf(t.offset_x) &&
	                   t.offset_y == floorf(t.offset_y);
	return whole ? DRAW_SAMPLER_POINT : DRAW_SAMPLER_BILINEAR;
}

/* The layers of a surface of owner, back to front, as pictures moved by offset: their pixels landing where they lie. */
static void compose_layers(draw_recorder* rec, const pf_window* owner, uint32_t surface, ld_point offset,
                           ld_rect within)
{
	/* Back to front: the layers are kept in the order the last frame listed them in. */
	for (uint32_t i = 0; i < owner->layer_count; ++i)
	{
		const pf_layer* best = &owner->layers[i];
		if (best->surface != surface)
		{
			continue;
		}
		ld_rect placed = best->placed;
		placed.left += offset.x;
		placed.right += offset.x;
		placed.top += offset.y;
		placed.bottom += offset.y;
		if (best->pixels == NULL || ld_rect_is_empty(ld_rect_intersect(placed, within)) || !(best->opacity > 0.0f))
		{
			continue;
		}
		ld_rect dst = place(best->bounds, best->transform);
		dst.left += offset.x;
		dst.right += offset.x;
		dst.top += offset.y;
		dst.bottom += offset.y;
		draw_list_clip_push(rec, placed);
		if (best->video.texture.generation != 0)
		{
			const ld_point at = {best->bounds.left, best->bounds.top};
			const ld_rect clip = place(ld_rect_offset(best->video_clip, at), best->transform);
			const ld_rect video = place(ld_rect_offset(best->video.dst, at), best->transform);
			draw_list_clip_push(rec, ld_rect_offset(clip, offset));
			draw_list_image(rec, best->video.texture, ld_rect_offset(video, offset), best->video.src, 0,
			                best->opacity > 1.0f ? 1.0f : best->opacity, best->video_sampler);
			draw_list_clip_pop(rec);
		}
		draw_list_image(rec, best->texture, dst, pf_rect_empty(), 0, best->opacity > 1.0f ? 1.0f : best->opacity,
		                sampler_of(best->transform));
		draw_list_clip_pop(rec);
	}
}

/* What a native window shows over damage: its surface's ground, then its layers. */
static dd_status compose(pf_window* w, ld_rect damage, dd_arena* arena, draw_list* list)
{
	const pf_window* owner = w->kind == PF_WINDOW_POPUP ? w->owner : w;
	const uint32_t surface = w->kind == PF_WINDOW_POPUP ? w->popup_id : 0;
	draw_recorder rec = draw_list_begin(list, arena);
	draw_list_clear(&rec, damage, ui_color_draw(w->ground));
	ld_point origin;
	origin.x = 0;
	origin.y = 0;
	compose_layers(&rec, owner, surface, origin, damage);
	return draw_list_end(&rec);
}

static bool drawn_in_software(const pf_window* w)
{
	return (w->flags & PF_WINDOW_SOFTWARE) != 0 || pf.config.render == PF_RENDER_SOFTWARE || pf_session_active() ||
	       (w->kind != PF_WINDOW_APP && (w->flags & PF_WINDOW_GPU) == 0);
}

void pf_window_present(pf_window* w)
{
	const ld_rect damage = ld_rect_intersect(w->damage, pf_rect_of_size(w->client));
	if (ld_rect_is_empty(damage))
	{
		w->damage = pf_rect_empty();
		return;
	}
	const pf_window* owner = w->kind == PF_WINDOW_POPUP ? w->owner : w;
	if (w->native == NULL || owner == NULL || !owner->framed || !w->framed)
	{
		return;
	}
	const dd_arena_mark mark = dd_arena_save(&pf.pass);
	draw_list list;
	memset(&list, 0, sizeof list);
	/* Compose the full surface so GPU flip-model redraw (damage union previous) and CPU fallback have every layer. */
	if (compose(w, pf_rect_of_size(w->client), &pf.pass, &list) != DD_OK)
	{
		dd_arena_restore(&pf.pass, mark);
		pf_note("present", "a frame's composite was refused: it is offered again");
		w->blocked = true;
		w->blocked_until_ns = pf_now_ns() + (uint64_t)PF_BLOCKED_POLL_MS * UINT64_C(1000000);
		return;
	}
	pf_frame frame;
	memset(&frame, 0, sizeof frame);
	frame.list = &list;
	frame.textures = pf.textures;
	frame.atlas = pf.atlas;
	frame.size = w->client;
	frame.damage = damage;
	frame.alpha = w->alpha != 0 ? w->alpha : 255;
	frame.software = drawn_in_software(w);

	bool presented = false;
	pf_busy_enter();
	const dd_status status = pf_native_present(w->native, &frame, &presented);
	if (status == DD_OK && presented)
	{
		w->last_damage = damage;
		/* Clear before pf_busy_leave so damage added by deferred expose/size events is preserved. */
		w->damage = pf_rect_empty();
		++w->frames;
		w->gpu = pf_native_gpu(w->native);
		w->blocked = false;
	}
	else
	{
		/* Nothing could be seen, or the backend failed: the damage stays owed and the frame is offered again when the
		   window can be seen, or after a short wait - a very short one where only the swapchain was full. */
		const uint64_t wait_ms = status == DD_TIMEOUT ? (uint64_t)PF_SWAP_POLL_MS : (uint64_t)PF_BLOCKED_POLL_MS;
		w->blocked = true;
		w->blocked_until_ns = pf_now_ns() + wait_ms * UINT64_C(1000000);
	}
	pf_busy_leave();
	dd_arena_restore(&pf.pass, mark);
}

/* ---- The screenshot ---------------------------------------------------------------------------------------------- */

dd_status pf_window_compose_shot(pf_window* w, dd_image_slice target)
{
	if (w->ui == NULL || !w->framed || w->client.width <= 0 || w->client.height <= 0 || target.pixels == NULL ||
	    target.width != w->client.width || target.height != w->client.height ||
	    target.stride < (ptrdiff_t)w->client.width * 4)
	{
		return DD_INVALID_ARGUMENT;
	}
	const ld_rect whole = pf_rect_of_size(w->client);
	const dd_arena_mark mark = dd_arena_save(&pf.pass);
	draw_list list;
	memset(&list, 0, sizeof list);
	draw_recorder rec = draw_list_begin(&list, &pf.pass);
	draw_list_clear(&rec, whole, ui_color_draw(w->ground));
	ld_point origin;
	origin.x = 0;
	origin.y = 0;
	compose_layers(&rec, w, 0, origin, whole);
	/* Its popups over it, where they lie in its client pixels, in the order they opened. */
	for (uint32_t n = 0;; ++n)
	{
		const pf_window* p = pf_window_at(n);
		if (p == NULL)
		{
			break;
		}
		if (p->kind != PF_WINDOW_POPUP || p->owner != w || p->closing || !p->framed)
		{
			continue;
		}
		const ld_rect bounds = ld_rect_intersect(p->bounds_in_owner, whole);
		if (ld_rect_is_empty(bounds))
		{
			continue;
		}
		draw_list_clip_push(&rec, bounds);
		draw_list_fill_rect(&rec, bounds, ui_color_draw(p->ground));
		ld_point at;
		at.x = p->bounds_in_owner.left;
		at.y = p->bounds_in_owner.top;
		compose_layers(&rec, w, p->popup_id, at, bounds);
		draw_list_clip_pop(&rec);
	}
	dd_status status = draw_list_end(&rec);
	if (status == DD_OK)
	{
		/* A window is presented by copy, its alpha ignored, and the rasteriser's blend for such a picture rounds an
		   edge another way than the one that keeps alpha: the picture is drawn the way the window is - into BGRX8 - and
		   handed back as BGRA8 with its fourth byte 255, which a picture copied unscaled leaves as its own. */
		dd_image_slice opaque = target;
		opaque.format = DD_PIXEL_BGRX8;
		status = raster(&list, opaque, whole, NULL);
		for (int32_t y = 0; y < target.height; ++y)
		{
			uint8_t* row = target.pixels + (ptrdiff_t)y * target.stride;
			for (int32_t x = 0; x < target.width; ++x)
			{
				row[(size_t)x * 4 + 3] = 0xff;
			}
		}
	}
	dd_arena_restore(&pf.pass, mark);
	return status;
}

dd_status pf_window_screenshot(uint64_t key, dd_image_slice out)
{
	LD_CHECK(!pf_is_running() || pf_is_ui_thread());
	pf_window* w = pf_window_find(key);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (out.format != DD_PIXEL_BGRA8)
	{
		return DD_INVALID_ARGUMENT;
	}
	return pf_window_compose_shot(w, out);
}
