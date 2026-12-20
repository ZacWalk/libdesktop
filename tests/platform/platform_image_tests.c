// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the image service's suite, as every backend has it: PNG, BMP and JPEG decoded to straight BGRA8 with their
// alpha and turned upright by their EXIF orientation; probing without decoding; reductions, thumbnails, limits,
// progress and cancellation; damaged, oversize and missing pictures told apart; PNG encoded and read back; what the
// encoder refuses; the extensions; the application's icon; loads on several threads at once; and each result a packed
// block - into the caller's buffer, too small for it, from the allocator, its every allocation refused in turn.

#include "platform_tests.h"

#include "platform_image_fixtures.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A load of data with options (null: the plain form), its block from the test's allocator: free it with
   dd_block_free. */
static const pf_image_block* load(dd_test* t, dd_view_u8 data, const pf_image_options* options)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_image_block* image = NULL;
	const dd_status status = pf_image_load_memory(data, options, &pack, &scratch, &image);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, status))
	{
		return NULL;
	}
	return image;
}

static const pf_image_block* load_file(dd_test* t, dd_string path, const pf_image_options* options)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_image_block* image = NULL;
	const dd_status status = pf_image_load_file(path, options, &pack, &scratch, &image);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, status))
	{
		return NULL;
	}
	return image;
}

static void release(dd_test* t, const pf_image_block* image)
{
	if (image != NULL)
	{
		dd_block_free(&image->header, t->alloc);
	}
}

/* The pixel at x, y as 0xAARRGGBB. */
static uint32_t pixel_at(const dd_image_view* v, int32_t x, int32_t y)
{
	const uint8_t* p = v->pixels + (ptrdiff_t)y * v->stride + (ptrdiff_t)x * 4;
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | (uint32_t)p[0];
}

static bool near_colour(uint32_t a, uint32_t b, uint32_t tolerance)
{
	for (uint32_t shift = 0; shift < 32; shift += 8)
	{
		const int32_t ca = (int32_t)((a >> shift) & 0xFFu);
		const int32_t cb = (int32_t)((b >> shift) & 0xFFu);
		if ((uint32_t)abs(ca - cb) > tolerance)
		{
			return false;
		}
	}
	return true;
}

/* Whether the picture's blocks of side are the fixture's colours in the order of orientation's upright blocks. */
static bool blocks_upright(const dd_image_view* v, int32_t side, uint16_t orientation)
{
	const int32_t across = v->width / side;
	for (int32_t i = 0; i < 6; ++i)
	{
		const int32_t bx = i % across;
		const int32_t by = i / across;
		const uint32_t expected = fixture_block_colors[fixture_upright_blocks[orientation - 1][i]];
		if (!near_colour(expected, pixel_at(v, bx * side + side / 2, by * side + side / 2), FIXTURE_JPEG_TOLERANCE))
		{
			return false;
		}
	}
	return true;
}

/* ---- Decoding --------------------------------------------------------------------------------------------------- */

static void test_a_png_is_decoded_with_its_alpha_straight(dd_test* t)
{
	const pf_image_block* image = load(t, dd_view_u8_make(fixture_rgba_png, sizeof fixture_rgba_png), NULL);
	if (image == NULL)
	{
		return;
	}
	DD_EXPECT(t, pf_image_success(image));
	const dd_image_view v = pf_image_view(image);
	DD_EXPECT_EQ_I64(t, 2, v.width);
	DD_EXPECT_EQ_I64(t, 2, v.height);
	DD_EXPECT_EQ_U64(t, DD_PIXEL_BGRA8, v.format);
	DD_EXPECT_EQ_U64(t, 2, image->source_width);
	DD_EXPECT_EQ_U64(t, 2, image->source_height);
	DD_EXPECT_EQ_U64(t, 1, image->stored_orientation);
	DD_EXPECT_EQ_U64(t, 0xffff0000u, pixel_at(&v, 0, 0));
	DD_EXPECT_EQ_U64(t, 0x8000ff00u, pixel_at(&v, 1, 0));
	DD_EXPECT_EQ_U64(t, 0x000000ffu, pixel_at(&v, 0, 1));
	DD_EXPECT_EQ_U64(t, 0x40ffffffu, pixel_at(&v, 1, 1));
	/* A copy is read back through its check. */
	static union
	{
		uint64_t align;
		uint8_t bytes[4096];
	} copy;
	if (DD_EXPECT(t, image->header.size <= sizeof copy.bytes))
	{
		memcpy(copy.bytes, image, image->header.size);
		const pf_image_block* again = pf_image_check(dd_view_u8_make(copy.bytes, image->header.size));
		if (DD_EXPECT(t, again != NULL))
		{
			const dd_image_view w = pf_image_view(again);
			DD_EXPECT_EQ_U64(t, 0x40ffffffu, pixel_at(&w, 1, 1));
		}
	}
	release(t, image);
}

static void test_an_indexed_png_keeps_its_colour_key(dd_test* t)
{
	const pf_image_block* image = load(t, dd_view_u8_make(fixture_palette_png, sizeof fixture_palette_png), NULL);
	if (image == NULL)
	{
		return;
	}
	const dd_image_view v = pf_image_view(image);
	DD_EXPECT_EQ_I64(t, 2, v.width);
	DD_EXPECT_EQ_I64(t, 1, v.height);
	if (v.width == 2)
	{
		DD_EXPECT_EQ_U64(t, 0, pixel_at(&v, 0, 0) >> 24);
		DD_EXPECT_EQ_U64(t, 0xffc86432u, pixel_at(&v, 1, 0));
	}
	release(t, image);
}

static void test_a_bmp_keeps_its_alpha_mask(dd_test* t)
{
	uint8_t bytes[FIXTURE_BMP_BYTES];
	const dd_view_u8 bmp = fixture_bmp_with_alpha(bytes);
	const pf_image_block* image = load(t, bmp, NULL);
	if (image != NULL)
	{
		const dd_image_view v = pf_image_view(image);
		DD_EXPECT_EQ_I64(t, 2, v.width);
		DD_EXPECT_EQ_I64(t, 2, v.height);
		if (v.width == 2 && v.height == 2)
		{
			for (int32_t i = 0; i < 4; ++i)
			{
				DD_EXPECT_EQ_U64(t, fixture_bmp_pixels[i], pixel_at(&v, i % 2, i / 2));
			}
		}
		release(t, image);
	}
	uint8_t path_storage[1024];
	const dd_string path = sys_test_temp_path(t, "alpha.bmp", dd_slice_u8_make(path_storage, sizeof path_storage));
	if (path.len != 0 && sys_test_temp_write(t, path, bmp))
	{
		const pf_image_block* from_file = load_file(t, path, NULL);
		if (from_file != NULL)
		{
			const dd_image_view v = pf_image_view(from_file);
			DD_EXPECT(t, pf_image_success(from_file));
			DD_EXPECT(t, v.width == 2 && v.height == 2 && pixel_at(&v, 0, 0) == fixture_bmp_pixels[0]);
			release(t, from_file);
		}
	}
}

static void test_a_jpeg_is_turned_upright(dd_test* t)
{
	const dd_view_u8 jpeg = dd_view_u8_make(fixture_blocks_jpeg, sizeof fixture_blocks_jpeg);
	const pf_image_block* plain = load(t, jpeg, NULL);
	if (plain != NULL)
	{
		const dd_image_view v = pf_image_view(plain);
		DD_EXPECT_EQ_I64(t, 16, v.width);
		DD_EXPECT_EQ_I64(t, 24, v.height);
		DD_EXPECT(t, v.width == 16 && blocks_upright(&v, 8, 1));
		release(t, plain);
	}
	uint8_t oriented[sizeof fixture_blocks_jpeg + FIXTURE_EXIF_BYTES];
	for (uint16_t o = 1; o <= 8; ++o)
	{
		const dd_view_u8 bytes = fixture_with_orientation(jpeg, o, false, oriented);
		const pf_image_block* stored = load(t, bytes, NULL);
		if (stored != NULL)
		{
			DD_EXPECT_EQ_U64(t, o, stored->stored_orientation);
			DD_EXPECT_EQ_I64(t, 16, pf_image_view(stored).width);
			release(t, stored);
		}
		pf_image_options options;
		memset(&options, 0, sizeof options);
		options.apply_orientation = true;
		const pf_image_block* upright = load(t, bytes, &options);
		if (upright != NULL)
		{
			const dd_image_view v = pf_image_view(upright);
			const bool turned = o >= 5;
			DD_EXPECT_EQ_I64(t, turned ? 24 : 16, v.width);
			DD_EXPECT_EQ_I64(t, turned ? 16 : 24, v.height);
			DD_EXPECT_EQ_U64(t, 1, upright->stored_orientation);
			DD_EXPECT_EQ_U64(t, turned ? 24u : 16u, upright->source_width);
			DD_EXPECT(t, (v.width == 16 || v.width == 24) && blocks_upright(&v, 8, o));
			release(t, upright);
		}
	}
	/* The same orientation in the other byte order. */
	pf_image_options options;
	memset(&options, 0, sizeof options);
	options.apply_orientation = true;
	const pf_image_block* motorola = load(t, fixture_with_orientation(jpeg, 6, true, oriented), &options);
	if (motorola != NULL)
	{
		const dd_image_view v = pf_image_view(motorola);
		DD_EXPECT_EQ_I64(t, 24, v.width);
		DD_EXPECT(t, v.width == 24 && blocks_upright(&v, 8, 6));
		release(t, motorola);
	}
}

/* ---- Probing ---------------------------------------------------------------------------------------------------- */

static void test_an_image_is_probed_without_decoding(dd_test* t)
{
	pf_image_probe probe;
	DD_EXPECT_OK(t, pf_image_probe_memory(dd_view_u8_make(fixture_rgba_png, sizeof fixture_rgba_png), &probe));
	DD_EXPECT_EQ_U64(t, 2, probe.width);
	DD_EXPECT_EQ_U64(t, 2, probe.height);
	DD_EXPECT_EQ_U64(t, 1, probe.frame_count);
	DD_EXPECT_STR(t, "png", dd_string_cstr(probe.container));
	DD_EXPECT(t, probe.has_alpha);
	uint8_t bmp_bytes[FIXTURE_BMP_BYTES];
	uint8_t path_storage[1024];
	const dd_string bmp_path = sys_test_temp_path(t, "probe.bmp", dd_slice_u8_make(path_storage, sizeof path_storage));
	if (bmp_path.len != 0 && sys_test_temp_write(t, bmp_path, fixture_bmp_with_alpha(bmp_bytes)))
	{
		DD_EXPECT_OK(t, pf_image_probe_file(bmp_path, &probe));
		DD_EXPECT_EQ_U64(t, 2, probe.width);
		DD_EXPECT_EQ_U64(t, 2, probe.height);
		DD_EXPECT_STR(t, "bmp", dd_string_cstr(probe.container));
	}
	uint8_t oriented[sizeof fixture_blocks_jpeg + FIXTURE_EXIF_BYTES];
	const dd_view_u8 jpeg = fixture_with_orientation(dd_view_u8_make(fixture_blocks_jpeg, sizeof fixture_blocks_jpeg),
	                                                 6, false, oriented);
	DD_EXPECT_OK(t, pf_image_probe_memory(jpeg, &probe));
	DD_EXPECT_EQ_U64(t, 16, probe.width);
	DD_EXPECT_EQ_U64(t, 24, probe.height);
	DD_EXPECT_EQ_U64(t, 6, probe.orientation);
	DD_EXPECT_STR(t, "jpeg", dd_string_cstr(probe.container));
	DD_EXPECT(t, !probe.has_alpha);
	uint8_t jpeg_storage[1024];
	const dd_string jpeg_path = sys_test_temp_path(t, "probe.jpg", dd_slice_u8_make(jpeg_storage, sizeof jpeg_storage));
	if (jpeg_path.len != 0 && sys_test_temp_write(t, jpeg_path, jpeg))
	{
		DD_EXPECT_OK(t, pf_image_probe_file(jpeg_path, &probe));
		DD_EXPECT_EQ_U64(t, 6, probe.orientation);
	}
	uint8_t wide[sizeof fixture_rgba_png];
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_image_probe_memory(fixture_wide_png(wide), &probe));
	uint8_t missing_storage[1024];
	const dd_string missing = sys_test_temp_path(t, "missing.png",
	                                             dd_slice_u8_make(missing_storage, sizeof missing_storage));
	DD_EXPECT_STATUS(t, DD_IO, pf_image_probe_file(missing, &probe));
}

/* ---- Sizes, limits, progress and cancellation ------------------------------------------------------------------- */

typedef struct progress_log
{
	uint32_t calls;
	uint64_t done[8];
	uint64_t total[8];
	uint32_t asked;
	bool cancel;
} progress_log;

static void heard_progress(void* ctx, uint64_t done, uint64_t total)
{
	progress_log* p = (progress_log*)ctx;
	if (p->calls < 8)
	{
		p->done[p->calls] = done;
		p->total[p->calls] = total;
	}
	++p->calls;
}

static bool asked_to_cancel(void* ctx)
{
	progress_log* p = (progress_log*)ctx;
	++p->asked;
	return p->cancel;
}

static void test_an_image_is_reduced_and_bounded(dd_test* t)
{
	const dd_view_u8 jpeg = dd_view_u8_make(fixture_blocks_jpeg, sizeof fixture_blocks_jpeg);
	pf_image_options options;
	memset(&options, 0, sizeof options);
	options.target_width = 8;
	options.target_height = 8;
	const pf_image_block* half = load(t, jpeg, &options);
	if (half != NULL)
	{
		const dd_image_view v = pf_image_view(half);
		DD_EXPECT_EQ_I64(t, 8, v.width);
		DD_EXPECT_EQ_I64(t, 12, v.height);
		DD_EXPECT(t, v.width == 8 && blocks_upright(&v, 4, 1));
		DD_EXPECT_EQ_U64(t, 16, half->source_width);
		release(t, half);
	}
	options.target_width = 4;
	options.target_height = 4;
	const pf_image_block* quarter = load(t, jpeg, &options);
	if (quarter != NULL)
	{
		DD_EXPECT_EQ_I64(t, 4, pf_image_view(quarter).width);
		DD_EXPECT_EQ_I64(t, 6, pf_image_view(quarter).height);
		release(t, quarter);
	}
	/* A thumbnail fits the target, and says how far it got. */
	progress_log log;
	memset(&log, 0, sizeof log);
	options.thumbnail = true;
	options.progress = heard_progress;
	options.progress_ctx = &log;
	options.cancelled = asked_to_cancel;
	options.cancel_ctx = &log;
	const pf_image_block* thumb = load(t, jpeg, &options);
	if (thumb != NULL)
	{
		const dd_image_view v = pf_image_view(thumb);
		DD_EXPECT_EQ_I64(t, 2, v.width);
		DD_EXPECT_EQ_I64(t, 4, v.height);
		release(t, thumb);
	}
	/* Progress in the bytes decoded: none, then all of the thumbnail's. */
	DD_EXPECT(t, log.calls >= 2);
	DD_EXPECT_EQ_U64(t, 0, log.done[0]);
	DD_EXPECT_EQ_U64(t, 32, log.total[0]);
	DD_EXPECT_EQ_U64(t, 32, log.done[log.calls < 8 ? log.calls - 1 : 7]);
	DD_EXPECT(t, log.asked >= 1);
	/* Turned upright, the thumbnail is of the turned picture; and a thumbnail never grows. */
	uint8_t oriented[sizeof fixture_blocks_jpeg + FIXTURE_EXIF_BYTES];
	options.apply_orientation = true;
	options.progress = NULL;
	options.progress_ctx = NULL;
	options.cancelled = NULL;
	options.cancel_ctx = NULL;
	const pf_image_block* turned = load(t, fixture_with_orientation(jpeg, 6, false, oriented), &options);
	if (turned != NULL)
	{
		DD_EXPECT_EQ_I64(t, 4, pf_image_view(turned).width);
		DD_EXPECT_EQ_I64(t, 2, pf_image_view(turned).height);
		release(t, turned);
	}
	options.apply_orientation = false;
	options.target_width = 64;
	options.target_height = 64;
	const pf_image_block* big = load(t, jpeg, &options);
	if (big != NULL)
	{
		DD_EXPECT_EQ_I64(t, 16, pf_image_view(big).width);
		DD_EXPECT_EQ_I64(t, 24, pf_image_view(big).height);
		release(t, big);
	}
	options.target_width = 1;
	options.target_height = 1;
	const pf_image_block* dot = load(t, dd_view_u8_make(fixture_rgba_png, sizeof fixture_rgba_png), &options);
	if (dot != NULL)
	{
		DD_EXPECT_EQ_I64(t, 1, pf_image_view(dot).width);
		DD_EXPECT_EQ_I64(t, 1, pf_image_view(dot).height);
		release(t, dot);
	}
	/* The limits: the source's pixels and the bytes decoded. */
	pf_image_options limited;
	memset(&limited, 0, sizeof limited);
	limited.max_pixels = 383;
	const pf_image_block* over = load(t, jpeg, &limited);
	if (over != NULL)
	{
		DD_EXPECT_EQ_U64(t, PF_IMAGE_TOO_LARGE, pf_image_failure(over));
		release(t, over);
	}
	limited.max_pixels = 384;
	const pf_image_block* at = load(t, jpeg, &limited);
	if (at != NULL)
	{
		DD_EXPECT(t, pf_image_success(at));
		release(t, at);
	}
	limited.max_pixels = 0;
	limited.max_decoded_bytes = 1535;
	const pf_image_block* bytes = load(t, jpeg, &limited);
	if (bytes != NULL)
	{
		DD_EXPECT_EQ_U64(t, PF_IMAGE_TOO_LARGE, pf_image_failure(bytes));
		DD_EXPECT(t, pf_image_view(bytes).pixels == NULL);
		DD_EXPECT_EQ_U64(t, 16, bytes->source_width);
		release(t, bytes);
	}
	/* Cancelled: no pixels, and the question was asked. */
	pf_image_options cancelled;
	memset(&cancelled, 0, sizeof cancelled);
	cancelled.cancelled = asked_to_cancel;
	cancelled.cancel_ctx = &log;
	memset(&log, 0, sizeof log);
	log.cancel = true;
	const pf_image_block* stopped = load(t, jpeg, &cancelled);
	if (stopped != NULL)
	{
		DD_EXPECT_EQ_U64(t, PF_IMAGE_CANCELLED, pf_image_failure(stopped));
		DD_EXPECT(t, pf_image_view(stopped).pixels == NULL);
		release(t, stopped);
	}
	DD_EXPECT(t, log.asked >= 1);
}

static void test_a_side_past_the_limit_is_refused(dd_test* t)
{
	uint8_t wide[sizeof fixture_rgba_png];
	pf_image_options bounded;
	memset(&bounded, 0, sizeof bounded);
	const pf_image_block* image = load(t, fixture_wide_png(wide), &bounded);
	if (image != NULL)
	{
		DD_EXPECT_EQ_U64(t, PF_IMAGE_TOO_LARGE, pf_image_failure(image));
		release(t, image);
	}
	/* A thumbnail is not held to the limit: what it fails with is the data's, not the size's. */
	pf_image_options thumbnail;
	memset(&thumbnail, 0, sizeof thumbnail);
	thumbnail.thumbnail = true;
	thumbnail.target_width = 16;
	thumbnail.target_height = 16;
	const pf_image_block* thumb = load(t, fixture_wide_png(wide), &thumbnail);
	if (thumb != NULL)
	{
		DD_EXPECT(t, pf_image_failure(thumb) != PF_IMAGE_TOO_LARGE);
		release(t, thumb);
	}
}

static void test_damaged_and_missing_images_are_told_apart(dd_test* t)
{
	uint8_t corrupt[sizeof fixture_rgba_png];
	uint8_t bmp[FIXTURE_BMP_BYTES];
	const dd_view_u8 damaged[3] = {fixture_corrupt_png(corrupt), dd_view_u8_make(fixture_blocks_jpeg, 100),
	                               dd_view_u8_make(fixture_bmp_with_alpha(bmp).p, 80)};
	pf_image_options bounded;
	memset(&bounded, 0, sizeof bounded);
	for (size_t i = 0; i < 3; ++i)
	{
		const pf_image_block* plain = load(t, damaged[i], NULL);
		const pf_image_block* limited = load(t, damaged[i], &bounded);
		if (plain != NULL && limited != NULL)
		{
			if (!pf_image_success(plain))
			{
				DD_EXPECT(t, pf_image_diagnostic(plain).len != 0);
			}
			DD_EXPECT_EQ_U64(t, pf_image_failure(plain), pf_image_failure(limited));
		}
		release(t, plain);
		release(t, limited);
	}
	const pf_image_block* empty = load(t, dd_view_u8_make(NULL, 0), &bounded);
	if (empty != NULL)
	{
		DD_EXPECT_EQ_U64(t, PF_IMAGE_INVALID_DATA, pf_image_failure(empty));
		release(t, empty);
	}
	uint8_t path_storage[1024];
	const dd_string missing = sys_test_temp_path(t, "missing.png", dd_slice_u8_make(path_storage, sizeof path_storage));
	const pf_image_block* none = load_file(t, missing, &bounded);
	if (none != NULL)
	{
		DD_EXPECT_EQ_U64(t, PF_IMAGE_IO_ERROR, pf_image_failure(none));
		DD_EXPECT(t, pf_image_diagnostic(none).len != 0);
		release(t, none);
	}
}

/* ---- Encoding --------------------------------------------------------------------------------------------------- */

static const uint8_t png_signature[8] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};

static const pf_bytes_block* encode(dd_test* t, const dd_image_view* image)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_bytes_block* png = NULL;
	const dd_status status = pf_image_encode_png(image, &pack, &scratch, &png);
	dd_arena_free(&scratch);
	return status == DD_OK ? png : NULL;
}

static void test_a_picture_is_encoded_and_read_back(dd_test* t)
{
	static const uint32_t pixels[6] = {0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xff123456u, 0xffffffffu, 0};
	dd_image_view view;
	memset(&view, 0, sizeof view);
	view.pixels = (const uint8_t*)pixels;
	view.stride = 3 * 4;
	view.width = 3;
	view.height = 2;
	view.format = DD_PIXEL_BGRA8;
	const pf_bytes_block* png = encode(t, &view);
	if (!DD_EXPECT(t, png != NULL))
	{
		return;
	}
	const dd_view_u8 bytes = pf_bytes_view(png);
	DD_EXPECT(t, bytes.len > 8 && memcmp(bytes.p, png_signature, 8) == 0);
	const pf_image_block* back = load(t, bytes, NULL);
	if (back != NULL)
	{
		const dd_image_view v = pf_image_view(back);
		DD_EXPECT(t, v.width == 3 && v.height == 2);
		if (v.width == 3 && v.height == 2)
		{
			for (int32_t i = 0; i < 5; ++i)
			{
				DD_EXPECT_EQ_U64(t, pixels[i], pixel_at(&v, i % 3, i / 3));
			}
			DD_EXPECT_EQ_U64(t, 0, pixel_at(&v, 2, 1) >> 24);
		}
		release(t, back);
	}
	dd_block_free(&png->header, t->alloc);
	/* A flat picture is small, and one with no alpha reads back opaque. */
	static uint32_t flat[512 * 512];
	for (size_t i = 0; i < 512 * 512; ++i)
	{
		flat[i] = i < 32 * 512 ? 0x00202020u : 0x00f0f0f0u;
	}
	dd_image_view ground = view;
	ground.pixels = (const uint8_t*)flat;
	ground.stride = 512 * 4;
	ground.width = 512;
	ground.height = 512;
	ground.format = DD_PIXEL_BGRX8;
	const pf_bytes_block* small = encode(t, &ground);
	if (DD_EXPECT(t, small != NULL))
	{
		DD_EXPECT(t, pf_bytes_view(small).len < 16 * 1024);
		const pf_image_block* opaque = load(t, pf_bytes_view(small), NULL);
		if (opaque != NULL)
		{
			const dd_image_view v = pf_image_view(opaque);
			DD_EXPECT(t, v.width == 512 && pixel_at(&v, 0, 0) == 0xff202020u && pixel_at(&v, 5, 400) == 0xfff0f0f0u);
			release(t, opaque);
		}
		dd_block_free(&small->header, t->alloc);
	}
}

/* Every pixel of a pattern whose alpha varies comes back as it went, but a clear one's colour. */
static void test_a_patterns_pixels_come_back(dd_test* t)
{
	static uint32_t pattern[37 * 23];
	for (uint32_t y = 0; y < 23; ++y)
	{
		for (uint32_t x = 0; x < 37; ++x)
		{
			const uint32_t a = (x * 7u + y * 3u) & 255u;
			pattern[y * 37 + x] = a << 24 | ((x * 5u) & 255u) << 16 | ((y * 11u) & 255u) << 8 | ((x * y) & 255u);
		}
	}
	dd_image_view view;
	memset(&view, 0, sizeof view);
	view.pixels = (const uint8_t*)pattern;
	view.stride = 37 * 4;
	view.width = 37;
	view.height = 23;
	view.format = DD_PIXEL_BGRA8;
	const pf_bytes_block* png = encode(t, &view);
	if (!DD_EXPECT(t, png != NULL))
	{
		return;
	}
	const pf_image_block* back = load(t, pf_bytes_view(png), NULL);
	if (back != NULL)
	{
		const dd_image_view v = pf_image_view(back);
		uint32_t wrong = 0;
		for (int32_t y = 0; y < 23 && v.width == 37; ++y)
		{
			for (int32_t x = 0; x < 37; ++x)
			{
				const uint32_t want = pattern[y * 37 + x];
				const uint32_t got = pixel_at(&v, x, y);
				if ((want >> 24) == 0 ? (got >> 24) != 0 : got != want)
				{
					++wrong;
				}
			}
		}
		DD_EXPECT_EQ_I64(t, 37, v.width);
		DD_EXPECT_EQ_U64(t, 0, wrong);
		release(t, back);
	}
	dd_block_free(&png->header, t->alloc);
}

static void test_what_the_encoder_refuses(dd_test* t)
{
	static uint8_t scratch_pixels[64];
	dd_image_view nv12;
	memset(&nv12, 0, sizeof nv12);
	nv12.pixels = scratch_pixels;
	nv12.stride = 8;
	nv12.width = 4;
	nv12.height = 4;
	nv12.format = DD_PIXEL_NV12;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_bytes_block* png = NULL;
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, pf_image_encode_png(&nv12, &pack, &scratch, &png));
	dd_image_view none;
	memset(&none, 0, sizeof none);
	none.format = DD_PIXEL_BGRA8;
	none.width = 2;
	none.height = 2;
	none.stride = 8;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_image_encode_png(&none, &pack, &scratch, &png));
	dd_image_view empty = none;
	empty.pixels = scratch_pixels;
	empty.width = 0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_image_encode_png(&empty, &pack, &scratch, &png));
	dd_image_view short_rows = empty;
	short_rows.width = 3;
	short_rows.height = 4;
	short_rows.stride = 8;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_image_encode_png(&short_rows, &pack, &scratch, &png));
	DD_EXPECT(t, png == NULL);
	dd_arena_free(&scratch);
}

/* ---- What the platform has -------------------------------------------------------------------------------------- */

static void test_the_installed_extensions_are_sorted(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_paths_block* list = NULL;
	DD_EXPECT_OK(t, pf_image_installed_extensions(&pack, &scratch, &list));
	dd_arena_free(&scratch);
	if (!DD_EXPECT(t, list != NULL))
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, PF_PATHS_TEXT, list->kind);
	const size_t count = pf_paths_count(list);
	DD_EXPECT(t, count != 0);
	bool png = false;
	bool jpg = false;
	bool jpeg = false;
	bool bmp = false;
	uint32_t unsorted = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string e = pf_paths_at(list, i);
		png = png || pt_is(e, ".png");
		jpg = jpg || pt_is(e, ".jpg");
		jpeg = jpeg || pt_is(e, ".jpeg");
		bmp = bmp || pt_is(e, ".bmp");
		if (i != 0)
		{
			const dd_string before = pf_paths_at(list, i - 1);
			const size_t n = before.len < e.len ? before.len : e.len;
			const int order = memcmp(before.p, e.p, n);
			if (order > 0 || (order == 0 && before.len >= e.len))
			{
				++unsorted;
			}
		}
	}
	DD_EXPECT(t, png && jpg && jpeg && bmp);
	DD_EXPECT_EQ_U64(t, 0, unsorted);
	dd_block_free(&list->header, t->alloc);
}

static void test_no_app_icon_is_registered(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_image_block* icon = NULL;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_image_app_icon(&pack, &scratch, &icon));
	DD_EXPECT(t, icon == NULL);
	dd_arena_free(&scratch);
}

/* ---- Threads ---------------------------------------------------------------------------------------------------- */

typedef struct decoder
{
	const dd_allocator* alloc;
	uint32_t mismatches;
	sys_thread thread;
} decoder;

static void decode_sixteen_times(void* ctx)
{
	decoder* d = (decoder*)ctx;
	for (uint32_t i = 0; i < 16; ++i)
	{
		dd_arena scratch;
		dd_arena_init_growable(&scratch, d->alloc, 64 * 1024);
		dd_pack pack = dd_pack_alloc(d->alloc);
		const pf_image_block* png = NULL;
		if (pf_image_load_memory(dd_view_u8_make(fixture_rgba_png, sizeof fixture_rgba_png), NULL, &pack, &scratch,
		                         &png) != DD_OK ||
		    !pf_image_success(png) || png->source_width != 2)
		{
			++d->mismatches;
		}
		else
		{
			const dd_image_view v = pf_image_view(png);
			if (pixel_at(&v, 0, 0) != 0xffff0000u)
			{
				++d->mismatches;
			}
		}
		if (png != NULL)
		{
			dd_block_free(&png->header, d->alloc);
		}
		dd_pack jpeg_pack = dd_pack_alloc(d->alloc);
		const pf_image_block* jpeg = NULL;
		if (pf_image_load_memory(dd_view_u8_make(fixture_blocks_jpeg, sizeof fixture_blocks_jpeg), NULL, &jpeg_pack,
		                         &scratch, &jpeg) != DD_OK ||
		    !pf_image_success(jpeg) || jpeg->source_height != 24)
		{
			++d->mismatches;
		}
		if (jpeg != NULL)
		{
			dd_block_free(&jpeg->header, d->alloc);
		}
		pf_image_probe probe;
		if (pf_image_probe_memory(dd_view_u8_make(fixture_blocks_jpeg, sizeof fixture_blocks_jpeg), &probe) != DD_OK ||
		    probe.orientation != 1)
		{
			++d->mismatches;
		}
		dd_arena_free(&scratch);
	}
}

static void test_images_are_decoded_on_several_threads(dd_test* t)
{
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	decoder decoders[4];
	for (uint32_t i = 0; i < 4; ++i)
	{
		memset(&decoders[i], 0, sizeof decoders[i]);
		decoders[i].alloc = &locked.alloc;
		DD_EXPECT_OK(t, sys_thread_start(&decoders[i].thread, decode_sixteen_times, &decoders[i], NULL));
	}
	uint32_t mismatches = 0;
	for (uint32_t i = 0; i < 4; ++i)
	{
		sys_thread_join(&decoders[i].thread);
		mismatches += decoders[i].mismatches;
	}
	DD_EXPECT_EQ_U64(t, 0, mismatches);
}

/* ---- The block -------------------------------------------------------------------------------------------------- */

static void test_a_picture_into_the_callers_buffer(dd_test* t)
{
	static union
	{
		uint64_t align;
		uint8_t bytes[4096];
	} buffer;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack = dd_pack_into(dd_slice_u8_make(buffer.bytes, sizeof buffer.bytes));
	const pf_image_block* image = NULL;
	DD_EXPECT_OK(t, pf_image_load_memory(dd_view_u8_make(fixture_rgba_png, sizeof fixture_rgba_png), NULL, &pack,
	                                     &scratch, &image));
	DD_EXPECT(t, image != NULL && (const uint8_t*)image == buffer.bytes && !pack.allocated);
	/* Too small for it: told what it needs, nothing written. */
	dd_pack tight = dd_pack_into(dd_slice_u8_make(buffer.bytes, 32));
	const pf_image_block* none = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 pf_image_load_memory(dd_view_u8_make(fixture_rgba_png, sizeof fixture_rgba_png), NULL, &tight,
	                                      &scratch, &none));
	DD_EXPECT(t, none == NULL && tight.needed > 32);
	dd_arena_free(&scratch);
}

static dd_status load_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	const dd_view_u8* data = (const dd_view_u8*)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 4096);
	dd_pack pack = dd_pack_alloc(alloc);
	const pf_image_block* image = NULL;
	const dd_status status = pf_image_load_memory(*data, NULL, &pack, &scratch, &image);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		dd_block_free(&image->header, alloc);
	}
	return status;
}

static void test_a_load_refused_each_allocation(dd_test* t)
{
	dd_view_u8 png = dd_view_u8_make(fixture_rgba_png, sizeof fixture_rgba_png);
	dd_test_refuse_each(t, load_with, &png);
	dd_view_u8 jpeg = dd_view_u8_make(fixture_blocks_jpeg, sizeof fixture_blocks_jpeg);
	dd_test_refuse_each(t, load_with, &jpeg);
}

static const dd_test_case cases[] = {
	{"png_alpha_straight", test_a_png_is_decoded_with_its_alpha_straight},
	{"png_colour_key", test_an_indexed_png_keeps_its_colour_key},
	{"bmp_alpha_mask", test_a_bmp_keeps_its_alpha_mask},
	{"jpeg_upright", test_a_jpeg_is_turned_upright},
	{"probe", test_an_image_is_probed_without_decoding},
	{"reduce_and_bound", test_an_image_is_reduced_and_bounded},
	{"side_past_the_limit", test_a_side_past_the_limit_is_refused},
	{"damaged_and_missing", test_damaged_and_missing_images_are_told_apart},
	{"encode_png", test_a_picture_is_encoded_and_read_back},
	{"png_pattern", test_a_patterns_pixels_come_back},
	{"encoder_refuses", test_what_the_encoder_refuses},
	{"installed_extensions", test_the_installed_extensions_are_sorted},
	{"no_app_icon", test_no_app_icon_is_registered},
	{"worker_threads", test_images_are_decoded_on_several_threads},
	{"into_the_callers_buffer", test_a_picture_into_the_callers_buffer},
	{"refused_each", test_a_load_refused_each_allocation},
};

const dd_test_suite pt_image_suite = {"platform_image", cases, sizeof cases / sizeof cases[0]};
