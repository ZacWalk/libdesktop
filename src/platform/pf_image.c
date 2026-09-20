// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the image service's shared part, which every platform answers through. It holds the options' checks, in one
// order for every decoder, the budgets, the turn a picture takes under apply_orientation, the one packed block a
// decoded picture or a failure is returned in, and the PNG encoder's refusals; the decoders are the backend's
// (win/image_win.c, sdl/image_sdl.c, macos/image_macos.m).

#include "pf_image_internal.h"

#include "pf_internal.h"
#include "libdesktop/sys/resources.h"

#include <string.h>

_Static_assert(sizeof(pf_image_block) == 64, "the picture's block is laid out as its header declares");

typedef struct pf_image_draft
{
	uint32_t error;
	uint32_t source_width;
	uint32_t source_height;
	uint32_t stored_orientation;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	size_t pixel_bytes;
	dd_string diagnostic;
} pf_image_draft;

static void layout_picture(dd_packer* p, const void* value)
{
	const pf_image_draft* d = (const pf_image_draft*)value;
	const dd_ref head = dd_pack_space(p, sizeof(pf_image_block), 8);
	const dd_ref text = dd_pack_string(p, d->diagnostic);
	/* The packer aligns to 8 at most; the rows' stride, not the pixels' start, is the 16-byte multiple. */
	const dd_ref pixels = dd_pack_space(p, d->pixel_bytes, 8);
	pf_image_block* b = (pf_image_block*)dd_packer_at(p, head);
	if (b == NULL)
	{
		return;
	}
	b->diagnostic = text;
	b->pixels = pixels;
	b->error = d->error;
	b->source_width = d->source_width;
	b->source_height = d->source_height;
	b->stored_orientation = d->stored_orientation;
	b->width = d->width;
	b->height = d->height;
	b->stride = d->stride;
}

static dd_string failure_text(const pf_image_texts* texts, pf_image_error error)
{
	switch (error)
	{
	case PF_IMAGE_UNAVAILABLE: return texts->unavailable;
	case PF_IMAGE_INVALID_DATA: return texts->invalid_data;
	case PF_IMAGE_TOO_LARGE: return texts->too_large;
	case PF_IMAGE_IO_ERROR: return texts->io_error;
	case PF_IMAGE_CANCELLED: return texts->cancelled;
	case PF_IMAGE_NONE: break;
	}
	return dd_string_make(NULL, 0);
}

static bool turned_by(const pf_image_options* options, uint16_t orientation)
{
	return options->apply_orientation && orientation >= 5 && orientation <= 8;
}

/* The size a picture of width by height is reduced to, upright as the options ask: a thumbnail fits the target without
   growing, and any other is reduced by a half or a quarter where the target is that much smaller. */
static void reduced_size(const pf_image_options* options, uint32_t width, uint32_t height, bool turned,
                         uint32_t* out_width, uint32_t* out_height)
{
	const double upright_width = turned ? (double)height : (double)width;
	const double upright_height = turned ? (double)width : (double)height;
	double fit = (double)options->target_width / upright_width;
	const double by_height = (double)options->target_height / upright_height;
	if (options->thumbnail)
	{
		double scale = fit < by_height ? fit : by_height;
		if (scale > 1.0)
		{
			scale = 1.0;
		}
		uint32_t fitted_width = (uint32_t)(upright_width * scale);
		uint32_t fitted_height = (uint32_t)(upright_height * scale);
		if (fitted_width < 1)
		{
			fitted_width = 1;
		}
		if (fitted_height < 1)
		{
			fitted_height = 1;
		}
		*out_width = turned ? fitted_height : fitted_width;
		*out_height = turned ? fitted_width : fitted_height;
		return;
	}
	if (by_height < fit)
	{
		fit = by_height;
	}
	const uint64_t divisor = fit <= .25 ? 4u : fit <= .5 ? 2u : 1u;
	*out_width = (uint32_t)(((uint64_t)width + divisor - 1) / divisor);
	*out_height = (uint32_t)(((uint64_t)height + divisor - 1) / divisor);
}

void pf_image_load_init(pf_image_load* ld, const pf_image_options* options, dd_pack* pack, dd_arena* scratch)
{
	static const pf_image_options no_options = {0};
	memset(ld, 0, sizeof *ld);
	ld->options = options != NULL ? options : &no_options;
	ld->plain = options == NULL;
	ld->capped = options != NULL && !options->thumbnail;
	ld->error = PF_IMAGE_NONE;
	ld->stored_orientation = 1;
	ld->pack = pack;
	ld->scratch = scratch;
	ld->scratch_mark = dd_arena_save(scratch);
	ld->pack_status = DD_OK;
}

void pf_image_load_fail(pf_image_load* ld, pf_image_error error, dd_string diagnostic)
{
	ld->error = error;
	ld->diagnostic = diagnostic.len != 0 ? dd_arena_string(ld->scratch, diagnostic) : dd_string_make(NULL, 0);
}

bool pf_image_cancelled(const pf_image_load* ld)
{
	return ld->options->cancelled != NULL && ld->options->cancelled(ld->options->cancel_ctx);
}

void pf_image_progress(const pf_image_load* ld, uint64_t done, uint64_t total)
{
	if (ld->options->progress != NULL)
	{
		ld->options->progress(ld->options->progress_ctx, done, total);
	}
}

bool pf_image_plan(pf_image_load* ld, uint32_t width, uint32_t height, uint16_t orientation, ld_size* target,
                   uint64_t* decoded_bytes)
{
	const pf_image_options* o = ld->options;
	const dd_string none = dd_string_make(NULL, 0);
	if (ld->capped && (width > PF_IMAGE_MAX_SIDE || height > PF_IMAGE_MAX_SIDE))
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE, none);
		return false;
	}
	const bool turned = turned_by(o, orientation);
	ld->source_width = turned ? height : width;
	ld->source_height = turned ? width : height;
	ld->stored_orientation = o->apply_orientation ? 1 : orientation;
	if (pf_image_cancelled(ld))
	{
		pf_image_load_fail(ld, PF_IMAGE_CANCELLED, none);
		return false;
	}
	if (o->max_pixels != 0 && (uint64_t)width * height > o->max_pixels)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE, none);
		return false;
	}
	uint32_t reduced_width = width;
	uint32_t reduced_height = height;
	if (o->target_width != 0 && o->target_height != 0)
	{
		reduced_size(o, width, height, turned, &reduced_width, &reduced_height);
	}
	if (reduced_height != 0 && (uint64_t)reduced_width > UINT64_MAX / ((uint64_t)reduced_height * 4))
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE, none);
		return false;
	}
	const uint64_t bytes = (uint64_t)reduced_width * reduced_height * 4;
	if (o->max_decoded_bytes != 0 && bytes > o->max_decoded_bytes)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE, none);
		return false;
	}
	pf_image_progress(ld, 0, bytes);
	if (reduced_width > INT32_MAX || reduced_height > INT32_MAX)
	{
		pf_image_load_fail(ld, PF_IMAGE_TOO_LARGE, none);
		return false;
	}
	target->width = (int32_t)reduced_width;
	target->height = (int32_t)reduced_height;
	*decoded_bytes = bytes;
	return true;
}

dd_status pf_image_begin(pf_image_load* ld, uint32_t width, uint32_t height)
{
	if (width == 0 || height == 0 || width > INT32_MAX || height > INT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t row = 0;
	size_t stride = 0;
	size_t bytes = 0;
	if (!dd_mul_size(width, 4, &row) || !dd_align_size(row, 16, &stride))
	{
		return DD_LIMIT;
	}
	if (stride > INT32_MAX || !dd_mul_size(stride, height, &bytes) || bytes > UINT32_MAX)
	{
		return DD_LIMIT;
	}
	pf_image_draft draft;
	memset(&draft, 0, sizeof draft);
	draft.source_width = ld->source_width;
	draft.source_height = ld->source_height;
	draft.stored_orientation = ld->stored_orientation;
	draft.width = width;
	draft.height = height;
	draft.stride = (uint32_t)stride;
	draft.pixel_bytes = bytes;
	const dd_block* block = NULL;
	const dd_status status = dd_pack_make(layout_picture, &draft, PF_IMAGE_MAGIC, PF_IMAGE_VERSION, ld->pack, &block);
	if (status != DD_OK)
	{
		/* The pack refused the picture: the call answers so, and makes no failure block in its place. */
		ld->pack_status = status;
		return status;
	}
	const pf_image_block* b = (const pf_image_block*)(const void*)block;
	ld->block = b;
	ld->block_allocated = ld->pack->allocated;
	ld->pixels = (uint8_t*)(uintptr_t)block + b->pixels.off;
	ld->stride = (uint32_t)stride;
	return DD_OK;
}

void pf_image_store(pf_image_load* ld, const dd_image_view* picture)
{
	LD_CHECK(ld->pixels != NULL);
	const size_t row = (size_t)picture->width * 4;
	for (int32_t y = 0; y < picture->height; ++y)
	{
		memcpy(ld->pixels + (size_t)y * ld->stride, picture->pixels + (ptrdiff_t)y * picture->stride, row);
	}
}

static void give_back(pf_image_load* ld)
{
	if (ld->block != NULL && ld->block_allocated)
	{
		dd_block_free(&ld->block->header, ld->pack->alloc);
	}
	ld->block = NULL;
	ld->block_allocated = false;
	ld->pixels = NULL;
}

dd_status pf_image_load_finish(pf_image_load* ld, const pf_image_texts* texts, const pf_image_block** out)
{
	dd_status status = DD_OK;
	/* The scratch refused what a decoder asked of it: the call answers DD_NO_MEMORY rather than a failure it did not
	   meet. */
	if (ld->pack_status == DD_OK && ld->scratch->failed)
	{
		ld->pack_status = DD_NO_MEMORY;
	}
	if (ld->pack_status != DD_OK)
	{
		/* The picture could not be placed: nothing is made, and the pack says how much it needed. */
		give_back(ld);
		status = ld->pack_status;
	}
	else
	{
		if (ld->error == PF_IMAGE_NONE && ld->block == NULL)
		{
			ld->error = PF_IMAGE_INVALID_DATA;
		}
		if (ld->error == PF_IMAGE_NONE)
		{
			pf_image_block* b = (pf_image_block*)(uintptr_t)ld->block;
			b->error = PF_IMAGE_NONE;
			b->source_width = ld->source_width;
			b->source_height = ld->source_height;
			b->stored_orientation = ld->stored_orientation;
			*out = ld->block;
		}
		else
		{
			give_back(ld);
			if (ld->diagnostic.len == 0)
			{
				ld->diagnostic = failure_text(texts, ld->error);
			}
			pf_image_draft draft;
			memset(&draft, 0, sizeof draft);
			draft.error = (uint32_t)ld->error;
			draft.source_width = ld->source_width;
			draft.source_height = ld->source_height;
			draft.stored_orientation = ld->stored_orientation;
			draft.diagnostic = ld->diagnostic;
			const dd_block* block = NULL;
			status = dd_pack_make(layout_picture, &draft, PF_IMAGE_MAGIC, PF_IMAGE_VERSION, ld->pack, &block);
			if (status == DD_OK)
			{
				*out = (const pf_image_block*)(const void*)block;
			}
		}
	}
	dd_arena_restore(ld->scratch, ld->scratch_mark);
	return status;
}

void pf_image_probe_container(pf_image_probe* probe, const char* name)
{
	size_t n = 0;
	while (name[n] != '\0' && n + 1 < sizeof probe->container)
	{
		probe->container[n] = name[n];
		++n;
	}
	probe->container[n] = '\0';
}

/* ---- The calls --------------------------------------------------------------------------------------------------- */

static bool load_arguments_valid(const dd_pack* pack, const dd_arena* scratch, const pf_image_block* const* out)
{
	return pack != NULL && scratch != NULL && out != NULL;
}

dd_status pf_image_load_file(dd_string path, const pf_image_options* options, dd_pack* pack, dd_arena* scratch,
                             const pf_image_block** out)
{
	if (!load_arguments_valid(pack, scratch, out))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_image_load ld;
	pf_image_load_init(&ld, options, pack, scratch);
	pf_image_backend_decode_file(&ld, path);
	return pf_image_load_finish(&ld, pf_image_backend_texts(), out);
}

dd_status pf_image_load_memory(dd_view_u8 data, const pf_image_options* options, dd_pack* pack, dd_arena* scratch,
                               const pf_image_block** out)
{
	if (!load_arguments_valid(pack, scratch, out))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_image_load ld;
	pf_image_load_init(&ld, options, pack, scratch);
	pf_image_backend_decode_memory(&ld, data);
	return pf_image_load_finish(&ld, pf_image_backend_texts(), out);
}

dd_status pf_image_load_compound_preview(dd_view_u8 data, const pf_image_options* options, dd_pack* pack,
                                         dd_arena* scratch, const pf_image_block** out)
{
	if (!load_arguments_valid(pack, scratch, out))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_image_load ld;
	pf_image_load_init(&ld, options, pack, scratch);
	pf_image_backend_compound(&ld, data);
	return pf_image_load_finish(&ld, pf_image_backend_texts(), out);
}

dd_status pf_image_app_icon(dd_pack* pack, dd_arena* scratch, const pf_image_block** out)
{
	if (!load_arguments_valid(pack, scratch, out))
	{
		return DD_INVALID_ARGUMENT;
	}
	const dd_view_u8 data = sys_resource_bytes(pf_str("app-icon.bmp"));
	if (data.len == 0)
	{
		return DD_NOT_FOUND;
	}
	return pf_image_load_memory(data, NULL, pack, scratch, out);
}

dd_status pf_image_probe_file(dd_string path, pf_image_probe* out)
{
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	return pf_image_backend_probe_file(path, out);
}

dd_status pf_image_probe_memory(dd_view_u8 data, pf_image_probe* out)
{
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	return pf_image_backend_probe_memory(data, out);
}

dd_status pf_image_installed_extensions(dd_pack* pack, dd_arena* scratch, const pf_paths_block** out)
{
	if (pack == NULL || scratch == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_view_string extensions;
	extensions.p = NULL;
	extensions.len = 0;
	dd_status status = pf_image_backend_extensions(scratch, &extensions);
	if (status == DD_OK)
	{
		status = pf_paths_pack(extensions, PF_PATHS_TEXT, 0, 0, 0, pack, out);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

/* ---- Reading a picture ------------------------------------------------------------------------------------------- */

const pf_image_block* pf_image_check(dd_view_u8 bytes)
{
	const dd_block* b = dd_block_check(bytes, PF_IMAGE_MAGIC, PF_IMAGE_VERSION);
	return b != NULL && b->size >= sizeof(pf_image_block) ? (const pf_image_block*)(const void*)b : NULL;
}

static const pf_image_block* picture_of(const pf_image_block* image)
{
	LD_CHECK(image != NULL && image->header.magic == PF_IMAGE_MAGIC);
	return image;
}

pf_image_error pf_image_failure(const pf_image_block* image)
{
	const uint32_t error = picture_of(image)->error;
	return error < PF_IMAGE_ERROR_COUNT ? (pf_image_error)error : PF_IMAGE_INVALID_DATA;
}

bool pf_image_success(const pf_image_block* image)
{
	const pf_image_block* b = picture_of(image);
	return b->error == PF_IMAGE_NONE && b->pixels.len != 0;
}

dd_string pf_image_diagnostic(const pf_image_block* image)
{
	return dd_block_string(&picture_of(image)->header, image->diagnostic);
}

dd_image_view pf_image_view(const pf_image_block* image)
{
	const pf_image_block* b = picture_of(image);
	dd_image_view view;
	memset(&view, 0, sizeof view);
	const dd_view_u8 pixels = dd_block_bytes(&b->header, b->pixels);
	if (pixels.len == 0 || b->width == 0 || b->height == 0 || b->width > INT32_MAX || b->height > INT32_MAX ||
	    (uint64_t)b->stride * b->height > pixels.len)
	{
		return view;
	}
	view.pixels = pixels.p;
	view.stride = (ptrdiff_t)b->stride;
	view.width = (int32_t)b->width;
	view.height = (int32_t)b->height;
	view.format = DD_PIXEL_BGRA8;
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	return view;
}

/* ---- Encoding ---------------------------------------------------------------------------------------------------- */

static bool pixels_packed(dd_pixel_format format)
{
	return format == DD_PIXEL_BGRA8 || format == DD_PIXEL_BGRX8;
}

dd_status pf_image_encode_png(const dd_image_view* image, dd_pack* pack, dd_arena* scratch, const pf_bytes_block** out)
{
	if (pack == NULL || scratch == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	const dd_string context = pf_str("encode_png");
	const dd_string refused = pf_str("Only a packed surface is encoded as PNG");
	if (image == NULL || image->pixels == NULL || image->width <= 0 || image->height <= 0)
	{
		pf_log_note(context, refused);
		return DD_INVALID_ARGUMENT;
	}
	/* The format first: a planar or a single-channel picture's rows are not four bytes a pixel, whatever their
	   stride. */
	if (!pixels_packed(image->format))
	{
		pf_log_note(context, refused);
		return DD_UNSUPPORTED;
	}
	if (image->stride < (ptrdiff_t)image->width * 4 || image->stride > INT32_MAX)
	{
		pf_log_note(context, refused);
		return DD_INVALID_ARGUMENT;
	}
	/* The pixels as they lie: a view's orientation is not applied. */
	dd_image_view view = *image;
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_view_u8 bytes = dd_view_u8_make(NULL, 0);
	dd_status status = pf_image_backend_encode(&view, scratch, &bytes);
	if (status == DD_OK)
	{
		status = pf_bytes_pack(bytes, pack, out);
	}
	dd_arena_restore(scratch, mark);
	return status;
}
