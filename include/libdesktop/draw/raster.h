// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the CPU rasteriser. It replays a draw list into a picture the caller owns: first, on the calling thread, it
// makes resident in the atlas the glyphs of each text the damage reaches; then it renders each layer's group into a
// buffer of its own; and at last it replays the commands in bands of rows, each clipped to its band and to the damage,
// spread over the application's threads through a dd_dispatch where the damage is large enough to repay waking them. A
// pixel's value depends only on the commands that reach it, in order, so a frame is the same pixels on any number of
// threads, with any band height, and whichever kernels run. It makes no thread and no system call. C17 that also
// compiles as C++.

#ifndef LIBDESKTOP_DRAW_RASTER_H
#define LIBDESKTOP_DRAW_RASTER_H

#include "libdesktop/base.h"
#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/textures.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What the processor runs, as the caller reports it - sys's CPU features, on libdesktop. The kernels draw with the best
   of these the build has. */
enum
{
	DRAW_CPU_SSE2 = 1,
	DRAW_CPU_AVX2 = 2,
	DRAW_CPU_NEON = 4
};

/* Which kernels a frame draws with. Best takes the fastest the cpu bits allow; the others force one, falling back to
   plain where the build or the processor lacks it, which a test uses to hold the rest to the plain kernels. */
typedef enum draw_kernels_level
{
	DRAW_KERNELS_BEST = 0,
	DRAW_KERNELS_PLAIN = 1,
	DRAW_KERNELS_SSE2 = 2,
	DRAW_KERNELS_AVX2 = 3,
	DRAW_KERNELS_NEON = 4
} draw_kernels_level;

enum
{
	DRAW_KERNELS_LEVEL_COUNT = 5
};

/* Arenas, one for each worker of a dispatch. */
typedef struct draw_arena_slice
{
	dd_arena* p;
	size_t len;
} draw_arena_slice;

/* A frame: what to draw, the part of the target to repaint, and how. Pixels outside the damage are left as they
   were. */
typedef struct draw_frame
{
	/* The pixels drawn into: BGRA8, straight alpha, blended with its alpha; or BGRX8, treated as opaque - a picture
	   presented by copy, whose fourth byte is written 255. The caller's, for the call. */
	dd_image_slice target;
	ld_rect damage;
	const draw_list* list;
	/* The textures the list's image commands name; null where the list has none. */
	const draw_textures* textures;
	/* The atlas the list's text is drawn from. The first pass makes the glyphs of each text the damage reaches resident
	   in it, so it is written; null where the list has no text. */
	draw_atlas* atlas;
	/* Where the bands run: one task a band. Null, or a dispatch one worker wide, runs them on the calling thread. */
	const dd_dispatch* dispatch;
	/* One arena for each worker of the dispatch, dd_dispatch_width(dispatch) of them: a worker takes its bands' scratch
	   and its images' column tables from its arena, and restores the arena before the frame returns, so an arena keeps
	   its chunks from frame to frame. An arena whose chunk a frame outgrew reserves, once the frame is given back, a
	   region the frame fits in, so a steady frame allocates nothing from the second on. With fewer arenas than workers
	   but at least two, the bands are spread over as many workers as there are arenas; with one, they run on the
	   calling thread from it, and with none from the frame's scratch. */
	draw_arena_slice workers;
	/* DRAW_CPU_* bits. Zero selects the plain kernels, which every processor runs. */
	uint32_t cpu;
	draw_kernels_level kernels;
	/* The damage, in pixels, a frame needs before its bands are spread over the dispatch: waking the others costs more
	   than a small frame's rows save. Zero takes the default, 512 by 512; one spreads every frame. */
	uint64_t shared_pixels;
	/* Rows in a band; zero chooses: a cache-sized share of the target on one worker, else about four bands a worker. */
	uint32_t band_rows;
} draw_frame;

/* What a frame did, in counts: the work the raster did, with no timing, which belongs to the caller. */
typedef struct draw_stats
{
	uint64_t frames;
	uint64_t pixels;
	uint64_t bands;
	uint64_t commands;
	uint64_t commands_replayed;
	/* The commands the bands looked at, drawn or passed over: a band whose group was binned looks at its bin's alone,
	   where a band that scans looks at the group's every command. */
	uint64_t commands_scanned;
	uint64_t text_draws;
	uint64_t glyphs;
	/* Glyphs the atlas had no room for, so the frame lacks them. Drawn again after a draw_atlas_frame_begin that retires
	   a generation, it has them; those the atlas will never hold are not counted. */
	uint64_t glyphs_left_out;
	uint64_t image_draws;
	uint64_t image_pixels;
	/* The layers the frame drew: each one whose group was rendered, once, however many bands composited it. */
	uint64_t layers;
	/* The workers the frame's bands ran on: the dispatch's width, or the arenas given when fewer, where they were
	   spread; else one. */
	uint32_t workers_used;
} draw_stats;

/* Draws the frame. scratch holds the frame's own working storage - the commands' reach, the glyph quads, converted
   planar textures, layers' groups - and is restored before the call returns; a growable scratch whose chunk the frame
   outgrew then reserves a region the frame fits in (dd_arena_reserve), so it keeps one chunk as large as its largest
   frame until the caller frees it or restores past it. A refused reservation fails nothing: the next frame takes chunks
   as this one did. stats, when not null, is written.
   DD_INVALID_ARGUMENT for a frame with no list, a target that is not BGRA8 or BGRX8 or has no pixels, or text with no
   atlas; DD_NO_MEMORY when scratch or a worker's arena refuses the frame, whose damage may then be part drawn. An empty
   damage draws nothing and succeeds. */
dd_status draw_raster(const draw_frame* frame, dd_arena* scratch, draw_stats* stats);

#ifdef __cplusplus
}
#endif

#endif
