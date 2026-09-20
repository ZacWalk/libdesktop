// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the seam inside the platform's image service. pf_image.c is the shared part - the options' checks, the
// budgets, the orientation's turn, the result block and its accessors - and gives the backends the helpers below; each
// backend's image file (win/image_win.c, sdl/image_sdl.c, macos/image_macos.m) defines the native hooks at the foot of
// this file, which decode through the system. Internal to the platform; C17.

#ifndef LIBDESKTOP_PLATFORM_PF_IMAGE_INTERNAL_H
#define LIBDESKTOP_PLATFORM_PF_IMAGE_INTERNAL_H

#include "libdesktop/platform/image.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The longest side a source may have under the source limit, which WIC and SDL's loads both take. */
enum
{
	PF_IMAGE_MAX_SIDE = 100000
};

/* The words a backend gives the failures that carry none of their own. */
typedef struct pf_image_texts
{
	dd_string unavailable;
	dd_string invalid_data;
	dd_string too_large;
	dd_string io_error;
	dd_string cancelled;
} pf_image_texts;

/* One load in progress: what the call has learned, and the picture it is making. scratch is the caller's, restored to
   its mark by pf_image_load_finish, which also makes the result. */
typedef struct pf_image_load
{
	const pf_image_options* options; /* never null: a zeroed set for the plain forms */
	bool plain;                      /* the form without options: decodes whatever it is given */
	bool capped;                     /* the source limit applies: the forms with options, and never to a thumbnail */
	pf_image_error error;
	dd_string diagnostic; /* empty: the backend's words for the error are used */
	uint32_t source_width;
	uint32_t source_height;
	uint16_t stored_orientation;
	dd_pack* pack;               /* where the result goes */
	const pf_image_block* block; /* the picture, once pf_image_begin has made its block */
	bool block_allocated;        /* it came from the pack's allocator */
	uint8_t* pixels;             /* that picture's pixels, to be written */
	uint32_t stride;
	dd_arena* scratch;
	dd_arena_mark scratch_mark;
	dd_status pack_status; /* the pack or the scratch refused: what the call answers, with nothing made */
} pf_image_load;

/* The shared steps. A load starts with init, makes its checks with plan, makes its picture with begin and store, and
   ends with finish, whatever happened; fail records a reason and ends the load's steps, and no later step may
   succeed. */
void pf_image_load_init(pf_image_load* ld, const pf_image_options* options, dd_pack* pack, dd_arena* scratch);
void pf_image_load_fail(pf_image_load* ld, pf_image_error error, dd_string diagnostic);
bool pf_image_cancelled(const pf_image_load* ld);
void pf_image_progress(const pf_image_load* ld, uint64_t done, uint64_t total);
/* The checks every decoder makes before it decodes, in order: the source limit, the source's size and turn,
   cancellation, the pixel budget, the size to reduce to and the decoded-bytes budget, then progress at zero. Gives the
   size to reduce to and the bytes it will take. False, with the error recorded, where the load ends here. */
bool pf_image_plan(pf_image_load* ld, uint32_t width, uint32_t height, uint16_t orientation, ld_size* target,
                   uint64_t* decoded_bytes);
/* Makes the picture's block at width by height in the load's pack, its pixels zeroed and its source size and
   orientation as the load has them. DD_NO_MEMORY, DD_TOO_SMALL or DD_LIMIT where it cannot be made. */
dd_status pf_image_begin(pf_image_load* ld, uint32_t width, uint32_t height);
/* Copies a picture of the size begin made into the block. */
void pf_image_store(pf_image_load* ld, const dd_image_view* picture);
/* The result: the picture when the load made one, else the failure with its words, in the load's pack. The scratch is
   restored. */
dd_status pf_image_load_finish(pf_image_load* ld, const pf_image_texts* texts, const pf_image_block** out);
/* A probe's container name, NUL-terminated and cut to the probe's buffer. */
void pf_image_probe_container(pf_image_probe* probe, const char* name);

/* The native half, which each backend defines. The decoders record their outcome in the load and make the picture with
   begin and store, taking what they need on the way from the load's scratch; the probes and the list of extensions
   answer what the system says. */
const pf_image_texts* pf_image_backend_texts(void);
void pf_image_backend_decode_file(pf_image_load* ld, dd_string path);
void pf_image_backend_decode_memory(pf_image_load* ld, dd_view_u8 data);
void pf_image_backend_compound(pf_image_load* ld, dd_view_u8 data);
dd_status pf_image_backend_probe_file(dd_string path, pf_image_probe* out);
dd_status pf_image_backend_probe_memory(dd_view_u8 data, pf_image_probe* out);
dd_status pf_image_backend_extensions(dd_arena* arena, dd_view_string* out);
dd_status pf_image_backend_encode(const dd_image_view* image, dd_arena* arena, dd_view_u8* out);

#endif
