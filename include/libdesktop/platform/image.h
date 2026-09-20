// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system's image codecs: bounded decoding, compound-document previews, the application's own artwork, the
// formats the system decodes, and encoding a picture as PNG. A decoded picture - or the failure that made none - is one
// packed block placed by the caller's pack and read through the accessors below; a decoder's working memory is the
// caller's scratch arena, restored before the call returns. Every call may be made from any thread. C17 that also
// compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_IMAGE_H
#define LIBDESKTOP_PLATFORM_IMAGE_H

#include "libdesktop/base.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/data.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A worker's GPU converter. Calls on one instance are serial, independent of the window and its device.
   The allocator outlives the instance. DD_UNSUPPORTED without a compute device. Destroy accepts null. */
typedef struct pf_tone_mapper pf_tone_mapper;
dd_status pf_tone_mapper_create(const dd_allocator* alloc, pf_tone_mapper** out);
void pf_tone_mapper_destroy(pf_tone_mapper* mapper);

/* A converted, immutable frame. texture is a decoder's D3D11 NV12 or P010 texture array; width and height
   exclude padding. The slice and optional colour cube are borrowed only for the call. The decoder device
   must allow multithread protection, which this enables. DD_UNSUPPORTED where unavailable. The thread-safe
   allocator outlives the surface. Destroy accepts null and follows the last use on every thread. */
typedef struct pf_video_surface pf_video_surface;
dd_status pf_video_surface_create(const dd_allocator* alloc, void* texture, uint32_t slice, int32_t width,
                                  int32_t height, dd_yuv_matrix matrix, dd_chroma_siting siting, bool limited_range,
                                  const draw_tone_map* map, pf_video_surface** out);
void pf_video_surface_destroy(pf_video_surface* surface);
/* Reads back on first demand only. The BGRX8 view is valid until destroy; null on failure. */
const dd_image_view* pf_video_surface_read(pf_video_surface* surface);

/* A progressive 4:2:0 frame the size of dst. Y followed by interleaved CbCr (v null: NV12 or P010),
   or separate Cb and Cr (ten-bit samples then occupy the low bits). Strides are positive bytes. */
typedef struct pf_video_planes
{
	const uint8_t* y;
	const uint8_t* u;
	const uint8_t* v;
	ptrdiff_t y_stride, u_stride, v_stride;
	dd_yuv_matrix matrix;
	dd_chroma_siting siting;
	bool limited_range;
	bool ten_bit;
} pf_video_planes;

/* Converts the signal through map (2 to 65 samples per axis) to opaque BGRX8 or BGRA8. All pixels and cube
   samples are borrowed only during this call. On failure use the software path for this frame. */
dd_status pf_tone_mapper_apply(pf_tone_mapper* mapper, const pf_video_planes* src, const draw_tone_map* map,
                               dd_image_slice dst);

/* On the texture table's thread. As draw_textures_set_frame, with owner keeping the device picture alive.
   Pass the visible size given to create. Only software consumers read the picture back. */
dd_status pf_video_surface_set_frame(draw_textures* textures, pf_video_surface* surface, int32_t width, int32_t height,
                                     const void* owner, void (*release)(const void*), draw_texture_ref* ref);

/* Why a load made no picture. PF_IMAGE_NONE is a picture made. */
typedef enum pf_image_error
{
	PF_IMAGE_NONE = 0,
	PF_IMAGE_UNAVAILABLE,
	PF_IMAGE_INVALID_DATA,
	PF_IMAGE_TOO_LARGE,
	PF_IMAGE_CANCELLED,
	PF_IMAGE_IO_ERROR
} pf_image_error;

enum
{
	PF_IMAGE_ERROR_COUNT = 6,
	/* The magic and version of a picture's block. */
	PF_IMAGE_MAGIC = 0x4D494650, /* "PFIM" */
	PF_IMAGE_VERSION = 1
};

/* Asked between the steps of a load; true stops it, with PF_IMAGE_CANCELLED. */
typedef bool (*pf_image_cancel_fn)(void* ctx);
/* Told how many of the picture's decoded bytes are done, of how many it will take: first zero, then all. */
typedef void (*pf_image_progress_fn)(void* ctx, uint64_t done, uint64_t total);

/* The limits and steps a load takes. A null options pointer, to the load and probe calls, is the plain form: it decodes
   whatever it is given, with no source limit and no budget. Any other options apply their limits. Source pixels and
   returned BGRA bytes are separate budgets, and a zero budget means no limit. */
typedef struct pf_image_options
{
	uint64_t max_pixels;        /* the source's pixels; more fails with PF_IMAGE_TOO_LARGE */
	uint64_t max_decoded_bytes; /* the BGRA bytes returned; more fails with PF_IMAGE_TOO_LARGE */
	uint32_t target_width;      /* with target_height, the size the picture is reduced to */
	uint32_t target_height;
	bool thumbnail;         /* fit the target without growing; a thumbnail is not held to the 100,000-pixel limit */
	bool apply_orientation; /* turn the picture upright by its EXIF orientation, and report it as stored at 1 */
	pf_image_cancel_fn cancelled;
	void* cancel_ctx;
	pf_image_progress_fn progress;
	void* progress_ctx;
} pf_image_options;

/* What a probe says of a picture, without decoding it. container is NUL-terminated: "png", "jpeg", "gif", "bmp",
   "tiff", "ico" or "unknown". */
typedef struct pf_image_probe
{
	uint32_t width;
	uint32_t height;
	uint32_t frame_count;
	uint16_t orientation;
	bool has_alpha;
	char container[16];
} pf_image_probe;

/* A decoded picture, or the failure that made none, in one block: the header, the diagnostic's text, and the pixels -
   BGRA8, straight alpha, top left - stride bytes a row. */
typedef struct pf_image_block
{
	dd_block header;
	dd_ref diagnostic;
	dd_ref pixels;
	uint32_t error; /* pf_image_error */
	uint32_t source_width;
	uint32_t source_height;
	uint32_t stored_orientation;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t reserved;
} pf_image_block;

/* Decodes the file at path, UTF-8, into one block that pack places, with scratch for the decoder's working memory.
   Whatever the load meets, the block says it: *out is written with DD_OK and the picture or the failure, the accessors
   telling which. The source limit - 100,000 pixels a side, unless a thumbnail - applies to the forms with options.
   DD_TOO_SMALL with pack->needed where the pack has neither room nor an allocator, DD_NO_MEMORY when its allocator or
   the scratch refuses, with *out untouched. */
dd_status pf_image_load_file(dd_string path, const pf_image_options* options, dd_pack* pack, dd_arena* scratch,
                             const pf_image_block** out);
/* The same for bytes the caller holds, which the block does not keep: empty data and more than 4 GiB fail as invalid
   data and too large. */
dd_status pf_image_load_memory(dd_view_u8 data, const pf_image_options* options, dd_pack* pack, dd_arena* scratch,
                               const pf_image_block** out);
/* A compound document's OLE thumbnail as a picture: a Windows metafile, rendered. Where the platform has no compound
   documents the block fails as unavailable. */
dd_status pf_image_load_compound_preview(dd_view_u8 data, const pf_image_options* options, dd_pack* pack,
                                         dd_arena* scratch, const pf_image_block** out);
/* The application's own artwork: the app-icon.bmp the build registers beside its icon, 128 pixels square, decoded as
   the plain form. DD_NOT_FOUND where no such resource is registered. */
dd_status pf_image_app_icon(dd_pack* pack, dd_arena* scratch, const pf_image_block** out);

/* What the file or the bytes are, without decoding them. out is written on DD_OK only. DD_IO where the file cannot be
   opened; DD_INVALID_ARGUMENT for data that is not an image the platform decodes, a header it cannot read, or a side
   past 100,000 pixels; DD_UNSUPPORTED where the decoder for the format is missing. */
dd_status pf_image_probe_file(dd_string path, pf_image_probe* out);
dd_status pf_image_probe_memory(dd_view_u8 data, pf_image_probe* out);

/* The extensions the platform decodes, lower case and with their dot, sorted and without repeats, as one block of texts
   (PF_PATHS_TEXT) that pack places, with scratch for the system's list on the way. */
dd_status pf_image_installed_extensions(dd_pack* pack, dd_arena* scratch, const pf_paths_block** out);

/* bytes as a picture's block - a copy kept - or null unless it is exactly one. */
const pf_image_block* pf_image_check(dd_view_u8 bytes);
/* Whether the block is a load's picture, and the reason it is not one. */
pf_image_error pf_image_failure(const pf_image_block* image);
bool pf_image_success(const pf_image_block* image);
/* The text that says why a load failed; empty where none was given. */
dd_string pf_image_diagnostic(const pf_image_block* image);
/* The picture's pixels: BGRA8, straight alpha, top left, valid while the block is. Empty where the load failed. The
   source size and the orientation the file stored, 1 to 8 - or 1 where apply_orientation turned the picture - are the
   block's fields. */
dd_image_view pf_image_view(const pf_image_block* image);

/* A picture as the bytes of a PNG file, in one block that pack places, with scratch for the encoder. Alpha is written
   straight for a BGRA8 picture and not at all for a BGRX8 one, whatever its fourth bytes hold; the pixels are written
   as they lie, whatever orientation the view names. DD_UNSUPPORTED for a planar or wide picture or where the platform
   has no encoder, and DD_INVALID_ARGUMENT for a view with no pixels, an empty size or a stride below a row. */
dd_status pf_image_encode_png(const dd_image_view* image, dd_pack* pack, dd_arena* scratch, const pf_bytes_block** out);

#ifdef __cplusplus
}
#endif

#endif
