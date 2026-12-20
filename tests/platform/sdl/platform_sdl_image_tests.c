// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the image service answers over SDL: an Adobe CMYK JPEG decoded as its colours, the formats it does not
// decode refused with the words that say which it does, corrupt pictures refused as invalid, a missing file and a
// folder each told apart, exactly the extensions it lists, and a compound document's preview unavailable.

#include "platform_tests.h"

#include "platform_image_fixtures.h"

#include <stdio.h>
#include <string.h>

typedef enum load_from
{
	FROM_MEMORY = 0,
	FROM_FILE,
	FROM_COMPOUND
} load_from;

static const pf_image_block* load(dd_test* t, load_from from, dd_view_u8 data, dd_string path,
                                  const pf_image_options* options)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_image_block* image = NULL;
	dd_status status = DD_INVALID_ARGUMENT;
	switch (from)
	{
	case FROM_MEMORY: status = pf_image_load_memory(data, options, &pack, &scratch, &image); break;
	case FROM_FILE: status = pf_image_load_file(path, options, &pack, &scratch, &image); break;
	case FROM_COMPOUND: status = pf_image_load_compound_preview(data, options, &pack, &scratch, &image); break;
	}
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

static pf_image_error failure_of(const pf_image_block* image)
{
	return image != NULL ? pf_image_failure(image) : PF_IMAGE_NONE;
}

static bool says(const pf_image_block* image, const char* words)
{
	return image != NULL && pt_holds(pf_image_diagnostic(image), words);
}

static uint32_t pixel_at(const dd_image_view* v, int32_t x, int32_t y)
{
	const uint8_t* p = v->pixels + (ptrdiff_t)y * v->stride + (ptrdiff_t)x * 4;
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | (uint32_t)p[0];
}

/* A file of bytes in the test's folder, its path in storage. */
static dd_string file_with(dd_test* t, const char* name, dd_view_u8 bytes, dd_slice_u8 storage)
{
	const dd_string path = sys_test_temp_path(t, name, storage);
	(void)sys_test_temp_write(t, path, bytes);
	return path;
}

static void test_a_gif_is_refused_with_what_is_decoded(dd_test* t)
{
	const dd_view_u8 gif = dd_view_u8_make(fixture_gif_two_frames, sizeof fixture_gif_two_frames);
	pf_image_options bounded;
	memset(&bounded, 0, sizeof bounded);
	const pf_image_block* from_memory = load(t, FROM_MEMORY, gif, dd_string_make(NULL, 0), &bounded);
	DD_EXPECT_EQ_U64(t, PF_IMAGE_INVALID_DATA, failure_of(from_memory));
	DD_EXPECT(t, says(from_memory, "PNG, JPEG or BMP"));
	release(t, from_memory);
	uint8_t storage[1024];
	const dd_string path = file_with(t, "two-frames.gif", gif, dd_slice_u8_make(storage, sizeof storage));
	const pf_image_block* from_file = load(t, FROM_FILE, dd_view_u8_make(NULL, 0), path, &bounded);
	DD_EXPECT_EQ_U64(t, PF_IMAGE_IO_ERROR, failure_of(from_file));
	release(t, from_file);
	pf_image_probe probe;
	memset(&probe, 0, sizeof probe);
	DD_EXPECT(t, pf_image_probe_memory(gif, &probe) != DD_OK);
}

static void test_a_cmyk_jpeg_is_its_colours(dd_test* t)
{
	const dd_view_u8 jpeg = dd_view_u8_make(fixture_cmyk_jpeg, sizeof fixture_cmyk_jpeg);
	const pf_image_block* loaded = load(t, FROM_MEMORY, jpeg, dd_string_make(NULL, 0), NULL);
	if (!DD_EXPECT(t, loaded != NULL && pf_image_success(loaded) && loaded->width == 16 && loaded->height == 8))
	{
		release(t, loaded);
		return;
	}
	const dd_image_view view = pf_image_view(loaded);
	const uint32_t red = pixel_at(&view, 4, 4);
	const uint32_t blue = pixel_at(&view, 12, 4);
#ifdef __APPLE__
	/* ImageIO converts CMYK through ColorSync's Generic CMYK profile rather than naive subtractive RGB: the dominant
	   channels are what is checked. */
	DD_EXPECT(t, (red >> 24) == 255 && ((red >> 16) & 0xff) > 180 && ((red >> 8) & 0xff) < 60 && (red & 0xff) < 60);
	DD_EXPECT(t,
	          (blue >> 24) == 255 && (blue & 0xff) > 100 && ((blue >> 16) & 0xff) < 80 && ((blue >> 8) & 0xff) < 100);
#else
	const uint32_t tolerance = FIXTURE_JPEG_TOLERANCE;
	DD_EXPECT(t, (red >> 24) == 255 && ((red >> 16) & 0xff) >= 255 - tolerance && ((red >> 8) & 0xff) <= tolerance &&
	                 (red & 0xff) <= tolerance);
	DD_EXPECT(t, (blue >> 24) == 255 && (blue & 0xff) >= 255 - tolerance && ((blue >> 16) & 0xff) <= tolerance &&
	                 ((blue >> 8) & 0xff) <= tolerance);
#endif
	release(t, loaded);
}

static void test_corrupt_pictures_are_invalid(dd_test* t)
{
	static uint8_t bmp[FIXTURE_BMP_BYTES];
	(void)fixture_bmp_with_alpha(bmp);
	static uint8_t png[sizeof fixture_rgba_png];
	const dd_view_u8 corrupt[3] = {fixture_corrupt_png(png), dd_view_u8_make(fixture_blocks_jpeg, 100),
	                               dd_view_u8_make(bmp, 80)};
	pf_image_options bounded;
	memset(&bounded, 0, sizeof bounded);
	for (size_t i = 0; i < 3; ++i)
	{
		const pf_image_block* from_memory = load(t, FROM_MEMORY, corrupt[i], dd_string_make(NULL, 0), &bounded);
		DD_EXPECT_EQ_U64(t, PF_IMAGE_INVALID_DATA, failure_of(from_memory));
		DD_EXPECT(t, from_memory != NULL && pf_image_diagnostic(from_memory).len != 0);
		release(t, from_memory);
		char name[32];
		(void)snprintf(name, sizeof name, "corrupt-%u.img", (unsigned)i);
		uint8_t storage[1024];
		const dd_string path = file_with(t, name, corrupt[i], dd_slice_u8_make(storage, sizeof storage));
		const pf_image_block* from_file = load(t, FROM_FILE, dd_view_u8_make(NULL, 0), path, &bounded);
		DD_EXPECT_EQ_U64(t, PF_IMAGE_INVALID_DATA, failure_of(from_file));
		release(t, from_file);
	}
	/* A thumbnail of a header past the limit is decoded, and SDL finds the data short of pixels. */
	static uint8_t wide[sizeof fixture_rgba_png];
	pf_image_options thumbnail;
	memset(&thumbnail, 0, sizeof thumbnail);
	thumbnail.thumbnail = true;
	thumbnail.target_width = 16;
	thumbnail.target_height = 16;
	const pf_image_block* short_of_pixels = load(t, FROM_MEMORY, fixture_wide_png(wide), dd_string_make(NULL, 0),
	                                             &thumbnail);
	DD_EXPECT_EQ_U64(t, PF_IMAGE_INVALID_DATA, failure_of(short_of_pixels));
	release(t, short_of_pixels);
}

static void test_a_missing_file_and_a_folder_are_told_apart(dd_test* t)
{
	pf_image_options bounded;
	memset(&bounded, 0, sizeof bounded);
	uint8_t storage[1024];
	const dd_string missing_path = sys_test_temp_path(t, "missing.png", dd_slice_u8_make(storage, sizeof storage));
	const pf_image_block* missing = load(t, FROM_FILE, dd_view_u8_make(NULL, 0), missing_path, &bounded);
	DD_EXPECT_EQ_U64(t, PF_IMAGE_IO_ERROR, failure_of(missing));
	DD_EXPECT(t, says(missing, "No such file"));
	release(t, missing);
	const dd_string folder = sys_test_temp_folder(t);
	const pf_image_block* as_file = load(t, FROM_FILE, dd_view_u8_make(NULL, 0), folder, &bounded);
	DD_EXPECT_EQ_U64(t, PF_IMAGE_IO_ERROR, failure_of(as_file));
	DD_EXPECT(t, says(as_file, "Is a directory"));
	release(t, as_file);
}

static void test_exactly_the_decoded_extensions_are_listed(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 16 * 1024);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_paths_block* list = NULL;
	const dd_status status = pf_image_installed_extensions(&pack, &scratch, &list);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, status) || list == NULL)
	{
		return;
	}
	static const char* const expected[] = {".bmp", ".dib", ".exif", ".jfif", ".jpe", ".jpeg", ".jpg", ".png", ".rle"};
	const size_t count = sizeof expected / sizeof expected[0];
	DD_EXPECT_EQ_U64(t, count, pf_paths_count(list));
	for (size_t i = 0; i < count && i < pf_paths_count(list); ++i)
	{
		DD_EXPECT_STR(t, expected[i], pf_paths_at(list, i));
	}
	dd_block_free(&list->header, t->alloc);
}

static void test_a_compound_preview_is_unavailable(dd_test* t)
{
	static const uint8_t one[1] = {0};
	const pf_image_block* preview = load(t, FROM_COMPOUND, dd_view_u8_make(one, 1), dd_string_make(NULL, 0), NULL);
	DD_EXPECT_EQ_U64(t, PF_IMAGE_UNAVAILABLE, failure_of(preview));
	DD_EXPECT(t, says(preview, "not available on this platform"));
	release(t, preview);
	const pf_image_block* empty = load(t, FROM_COMPOUND, dd_view_u8_make(NULL, 0), dd_string_make(NULL, 0), NULL);
	DD_EXPECT_EQ_U64(t, PF_IMAGE_UNAVAILABLE, failure_of(empty));
	release(t, empty);
}

static const dd_test_case cases[] = {
	{"gif_refused", test_a_gif_is_refused_with_what_is_decoded},
	{"cmyk_jpeg", test_a_cmyk_jpeg_is_its_colours},
	{"corrupt", test_corrupt_pictures_are_invalid},
	{"missing_and_folder", test_a_missing_file_and_a_folder_are_told_apart},
	{"extensions", test_exactly_the_decoded_extensions_are_listed},
	{"compound_unavailable", test_a_compound_preview_is_unavailable},
};

const dd_test_suite pt_backend_image_suite = {"platform_sdl_image", cases, sizeof cases / sizeof cases[0]};
