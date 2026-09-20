// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the helpers draw's suites share: inputs from fixed seeds, digests, pictures in a test's memory, the dispatch
// that runs on this thread, and the golden pictures and digests.

#include "draw_tests.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ---- Inputs from fixed seeds -------------------------------------------------------------------------------- */

draw_test_rng draw_test_rng_make(uint32_t seed)
{
	draw_test_rng r;
	r.state = (uint64_t)seed;
	return r;
}

uint32_t draw_test_rng_word(draw_test_rng* r)
{
	uint64_t z;
	r->state += UINT64_C(0x9e3779b97f4a7c15);
	z = r->state;
	z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
	z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
	z ^= z >> 31;
	return (uint32_t)(z >> 32);
}

uint32_t draw_test_rng_below(draw_test_rng* r, uint32_t n)
{
	return draw_test_rng_word(r) % n;
}

float draw_test_rng_unit(draw_test_rng* r)
{
	return (float)(draw_test_rng_word(r) >> 8) / 16777216.0f;
}

float draw_test_rng_between(draw_test_rng* r, float lo, float hi)
{
	return lo + (hi - lo) * draw_test_rng_unit(r);
}

/* ---- Digests ------------------------------------------------------------------------------------------------ */

uint64_t draw_test_digest_start(void)
{
	return UINT64_C(0xcbf29ce484222325);
}

uint64_t draw_test_digest(uint64_t digest, dd_view_u8 bytes)
{
	for (size_t i = 0; i < bytes.len; ++i)
	{
		digest ^= (uint64_t)bytes.p[i];
		digest *= UINT64_C(0x100000001b3);
	}
	return digest;
}

static void draw_test_put_u32(uint8_t* p, uint32_t value)
{
	p[0] = (uint8_t)(value & 0xffu);
	p[1] = (uint8_t)(value >> 8 & 0xffu);
	p[2] = (uint8_t)(value >> 16 & 0xffu);
	p[3] = (uint8_t)(value >> 24 & 0xffu);
}

static uint32_t draw_test_get_u32(const uint8_t* p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The bytes of one row of a picture's pixels, the padding left out. */
static size_t draw_test_row_bytes(dd_image_view picture)
{
	return picture.width > 0 ? (size_t)picture.width * draw_pixel_size(picture.format) : 0;
}

static const uint8_t* draw_test_row(dd_image_view picture, int32_t y)
{
	return picture.pixels + (ptrdiff_t)y * picture.stride;
}

uint64_t draw_test_digest_picture(dd_image_view picture)
{
	uint8_t header[12];
	uint64_t digest = draw_test_digest_start();
	const size_t row = draw_test_row_bytes(picture);
	draw_test_put_u32(header, (uint32_t)picture.width);
	draw_test_put_u32(header + 4, (uint32_t)picture.height);
	draw_test_put_u32(header + 8, (uint32_t)picture.format);
	digest = draw_test_digest(digest, dd_view_u8_make(header, sizeof header));
	if (picture.pixels == NULL || row == 0)
	{
		return digest;
	}
	for (int32_t y = 0; y < picture.height; ++y)
	{
		digest = draw_test_digest(digest, dd_view_u8_make(draw_test_row(picture, y), row));
	}
	return digest;
}

/* ---- Pictures in a test's memory ---------------------------------------------------------------------------- */

bool draw_test_picture_make(dd_test* t, dd_pixel_format format, int32_t width, int32_t height, draw_test_picture* out)
{
	size_t stride = 0;
	size_t size = 0;
	uint8_t* p;
	memset(out, 0, sizeof *out);
	if (!DD_EXPECT(t, draw_surface_layout(format, width, height, &stride, &size)))
	{
		return false;
	}
	p = (uint8_t*)dd_alloc(t->alloc, size);
	if (!DD_EXPECT(t, p != NULL))
	{
		return false;
	}
	out->memory = dd_slice_u8_make(p, size);
	out->alloc = t->alloc;
	if (!DD_EXPECT_OK(t, draw_surface_make(out->memory, format, width, height, &out->slice)))
	{
		draw_test_picture_free(out);
		return false;
	}
	return true;
}

void draw_test_picture_free(draw_test_picture* p)
{
	if (p->alloc != NULL)
	{
		dd_free(p->alloc, p->memory.p, p->memory.len);
	}
	memset(p, 0, sizeof *p);
}

dd_image_view draw_test_picture_view(const draw_test_picture* p)
{
	return dd_image_slice_view(p->slice);
}

uint32_t draw_test_pixel(dd_image_view picture, int32_t x, int32_t y)
{
	const size_t size = draw_pixel_size(picture.format);
	const uint8_t* p = draw_test_row(picture, y) + (size_t)x * size;
	uint32_t value = 0;
	for (size_t i = 0; i < size && i < 4; ++i)
	{
		value |= (uint32_t)p[i] << (8 * i);
	}
	return value;
}

void draw_test_set_pixel(dd_image_slice picture, int32_t x, int32_t y, uint32_t value)
{
	const size_t size = draw_pixel_size(picture.format);
	uint8_t* p = picture.pixels + (ptrdiff_t)y * picture.stride + (size_t)x * size;
	for (size_t i = 0; i < size && i < 4; ++i)
	{
		p[i] = (uint8_t)(value >> (8 * i) & 0xffu);
	}
}

uint16_t draw_test_wide(dd_image_view picture, int32_t x, int32_t y, int32_t c)
{
	const uint8_t* p = draw_test_row(picture, y) + (size_t)x * 8 + (size_t)c * 2;
	return (uint16_t)(p[0] | p[1] << 8);
}

void draw_test_set_wide(dd_image_slice picture, int32_t x, int32_t y, int32_t c, uint16_t value)
{
	uint8_t* p = picture.pixels + (ptrdiff_t)y * picture.stride + (size_t)x * 8 + (size_t)c * 2;
	p[0] = (uint8_t)(value & 0xffu);
	p[1] = (uint8_t)(value >> 8);
}

void draw_test_fill(dd_image_slice picture, uint32_t value)
{
	for (int32_t y = 0; y < picture.height; ++y)
	{
		for (int32_t x = 0; x < picture.width; ++x)
		{
			draw_test_set_pixel(picture, x, y, value);
		}
	}
}

void draw_test_fill_random(dd_image_slice picture, uint32_t seed)
{
	draw_test_rng r = draw_test_rng_make(seed);
	const size_t row = draw_test_row_bytes(dd_image_slice_view(picture));
	for (int32_t y = 0; y < picture.height; ++y)
	{
		uint8_t* p = picture.pixels + (ptrdiff_t)y * picture.stride;
		for (size_t i = 0; i < row; ++i)
		{
			p[i] = (uint8_t)(draw_test_rng_word(&r) & 0xffu);
		}
	}
}

/* The first pixel at which two pictures of one layout differ, or false where none does. */
static bool draw_test_first_difference(dd_image_view a, dd_image_view b, int32_t* x, int32_t* y)
{
	const size_t size = draw_pixel_size(a.format);
	const size_t row = draw_test_row_bytes(a);
	for (int32_t j = 0; j < a.height; ++j)
	{
		const uint8_t* pa = draw_test_row(a, j);
		const uint8_t* pb = draw_test_row(b, j);
		if (memcmp(pa, pb, row) == 0)
		{
			continue;
		}
		for (size_t i = 0; i < row; ++i)
		{
			if (pa[i] != pb[i])
			{
				*x = (int32_t)(i / size);
				*y = j;
				return true;
			}
		}
	}
	return false;
}

static bool draw_test_same_layout(dd_image_view a, dd_image_view b)
{
	return a.width == b.width && a.height == b.height && a.format == b.format && draw_pixel_size(a.format) != 0;
}

bool draw_test_same_pixels(dd_image_view a, dd_image_view b)
{
	int32_t x = 0;
	int32_t y = 0;
	return draw_test_same_layout(a, b) && !draw_test_first_difference(a, b, &x, &y);
}

/* Words for a difference between two pictures: their sizes, or the first pixel that differs. Empty where none does. */
static void draw_test_describe(dd_image_view expected, dd_image_view actual, const char* what, char* out, size_t len)
{
	int32_t x = 0;
	int32_t y = 0;
	out[0] = '\0';
	if (!draw_test_same_layout(expected, actual))
	{
		(void)snprintf(out, len, "%s: expected %dx%d of format %d, got %dx%d of format %d", what, (int)expected.width,
		               (int)expected.height, (int)expected.format, (int)actual.width, (int)actual.height,
		               (int)actual.format);
		return;
	}
	if (draw_test_first_difference(expected, actual, &x, &y))
	{
		if (draw_pixel_is_wide(expected.format))
		{
			(void)snprintf(out, len,
			               "%s: pixel (%d, %d) differs: expected %" PRIu16 " %" PRIu16 " %" PRIu16 " %" PRIu16
			               ", got %" PRIu16 " %" PRIu16 " %" PRIu16 " %" PRIu16,
			               what, (int)x, (int)y, draw_test_wide(expected, x, y, 0), draw_test_wide(expected, x, y, 1),
			               draw_test_wide(expected, x, y, 2), draw_test_wide(expected, x, y, 3),
			               draw_test_wide(actual, x, y, 0), draw_test_wide(actual, x, y, 1),
			               draw_test_wide(actual, x, y, 2), draw_test_wide(actual, x, y, 3));
		}
		else
		{
			(void)snprintf(out, len, "%s: pixel (%d, %d) differs: expected 0x%08" PRIx32 ", got 0x%08" PRIx32, what,
			               (int)x, (int)y, draw_test_pixel(expected, x, y), draw_test_pixel(actual, x, y));
		}
	}
}

bool draw_test_expect_same_pixels(dd_test* t, dd_image_view expected, dd_image_view actual, const char* what)
{
	char words[512];
	draw_test_describe(expected, actual, what, words, sizeof words);
	return dd_test_expect(t, words[0] == '\0', words, __FILE__, __LINE__);
}

/* ---- A dispatch on this thread ------------------------------------------------------------------------------ */

/* The task run k-th of count: in order, reversed, or the odd ones from the last down and then the even ones up. */
static size_t draw_test_task_at(draw_test_order order, size_t k, size_t count)
{
	const size_t odd = count / 2;
	size_t index = k;
	switch (order)
	{
	case DRAW_TEST_IN_ORDER: index = k; break;
	case DRAW_TEST_REVERSED: index = count - 1 - k; break;
	case DRAW_TEST_SCRAMBLED: index = k < odd ? 1 + 2 * (odd - 1 - k) : 2 * (k - odd); break;
	}
	return index;
}

static void draw_test_dispatch_run(void* ctx, size_t count, dd_task_fn* task, void* task_ctx)
{
	draw_test_dispatch* d = (draw_test_dispatch*)ctx;
	d->runs += 1;
	for (size_t k = 0; k < count; ++k)
	{
		const uint32_t worker = (uint32_t)(k % d->dispatch.width);
		if (worker < 32)
		{
			d->workers_seen |= 1u << worker;
		}
		d->tasks += 1;
		task(task_ctx, draw_test_task_at(d->order, k, count), worker);
	}
}

void draw_test_dispatch_init(draw_test_dispatch* d, uint32_t width, draw_test_order order)
{
	memset(d, 0, sizeof *d);
	d->dispatch.run = draw_test_dispatch_run;
	d->dispatch.ctx = d;
	d->dispatch.width = width > 0 ? width : 1u;
	d->order = order;
}

/* ---- Golden pictures and digests ---------------------------------------------------------------------------- */

enum
{
	DRAW_TEST_GOLDEN_HEADER = 16
};

/* The golden picture's bytes as a view of its pixels; false, with the test failed, for a file that is not one. */
static bool draw_test_golden_view(dd_test* t, const char* name, dd_view_u8 bytes, dd_image_view* out)
{
	/* Room for a fixture's path, as long as its caller's buffer of 300 bytes holds, and the words around it. */
	char words[512];
	uint32_t width;
	uint32_t height;
	uint32_t format;
	size_t size;
	size_t need;
	memset(out, 0, sizeof *out);
	if (bytes.len < DRAW_TEST_GOLDEN_HEADER || memcmp(bytes.p, "DRG1", 4) != 0)
	{
		(void)snprintf(words, sizeof words, "golden %s: not a DRG1 picture", name);
		return dd_test_expect(t, false, words, __FILE__, __LINE__);
	}
	width = draw_test_get_u32(bytes.p + 4);
	height = draw_test_get_u32(bytes.p + 8);
	format = draw_test_get_u32(bytes.p + 12);
	size = format <= (uint32_t)DD_PIXEL_P010 ? draw_pixel_size((dd_pixel_format)format) : 0;
	if (size == 0 || width > 65536 || height > 65536 || !dd_mul_size((size_t)width * size, (size_t)height, &need) ||
	    bytes.len - DRAW_TEST_GOLDEN_HEADER != need)
	{
		(void)snprintf(words, sizeof words,
		               "golden %s: a picture of %" PRIu32 "x%" PRIu32 ", format %" PRIu32 ", does not fit %zu bytes",
		               name, width, height, format, bytes.len);
		return dd_test_expect(t, false, words, __FILE__, __LINE__);
	}
	out->pixels = bytes.p + DRAW_TEST_GOLDEN_HEADER;
	out->stride = (ptrdiff_t)((size_t)width * size);
	out->width = (int32_t)width;
	out->height = (int32_t)height;
	out->format = (dd_pixel_format)format;
	return true;
}

/* Writes actual to the --out folder as file, for a person to look at. */
static void draw_test_write_golden(dd_test* t, const char* file, dd_image_view actual)
{
	const size_t row = draw_test_row_bytes(actual);
	size_t size;
	uint8_t* bytes;
	if (row == 0 || actual.pixels == NULL || !dd_mul_size(row, (size_t)actual.height, &size) ||
	    !dd_add_size(size, DRAW_TEST_GOLDEN_HEADER, &size))
	{
		return;
	}
	bytes = (uint8_t*)dd_alloc(t->alloc, size);
	if (bytes == NULL)
	{
		return;
	}
	memcpy(bytes, "DRG1", 4);
	draw_test_put_u32(bytes + 4, (uint32_t)actual.width);
	draw_test_put_u32(bytes + 8, (uint32_t)actual.height);
	draw_test_put_u32(bytes + 12, (uint32_t)actual.format);
	for (int32_t y = 0; y < actual.height; ++y)
	{
		memcpy(bytes + DRAW_TEST_GOLDEN_HEADER + (size_t)y * row, draw_test_row(actual, y), row);
	}
	(void)dd_test_write_output(t, file, dd_view_u8_make(bytes, size));
	dd_free(t->alloc, bytes, size);
}

void draw_test_slug(const char* label, char* out, size_t len)
{
	size_t n = 0;
	if (len == 0)
	{
		return;
	}
	for (const char* p = label; *p != '\0' && n + 1 < len; ++p)
	{
		const char c = *p;
		if (c >= 'A' && c <= 'Z')
		{
			out[n++] = (char)(c - 'A' + 'a');
		}
		else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
		{
			out[n++] = c;
		}
		else if (n > 0 && out[n - 1] != '-')
		{
			out[n++] = '-';
		}
	}
	while (n > 0 && out[n - 1] == '-')
	{
		--n;
	}
	out[n] = '\0';
}

bool draw_test_expect_golden(dd_test* t, const char* area, const char* label, dd_image_view actual)
{
	char slug[128];
	char path[300];
	char file[300];
	char words[600];
	dd_image_view golden;
	dd_view_u8 bytes;
	draw_test_slug(label, slug, sizeof slug);
	(void)snprintf(path, sizeof path, "golden/draw/%s/%s.bgra", area, slug);
	(void)snprintf(file, sizeof file, "%s-%s.bgra", area, slug);
	bytes = dd_test_fixture(t, path);
	if (bytes.len == 0 || !draw_test_golden_view(t, path, bytes, &golden))
	{
		draw_test_write_golden(t, file, actual);
		return false;
	}
	draw_test_describe(golden, actual, path, words, sizeof words);
	if (words[0] != '\0')
	{
		draw_test_write_golden(t, file, actual);
	}
	return dd_test_expect(t, words[0] == '\0', words, __FILE__, __LINE__);
}

static int draw_test_hex(uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

/* The digest on the line of name in bytes; false where there is no such line or its digest is not sixteen digits. */
static bool draw_test_find_digest(dd_view_u8 bytes, const char* name, uint64_t* out)
{
	const size_t name_len = strlen(name);
	size_t line = 0;
	while (line < bytes.len)
	{
		size_t end = line;
		while (end < bytes.len && bytes.p[end] != '\n')
		{
			++end;
		}
		if (end - line >= name_len + 17 && memcmp(bytes.p + line, name, name_len) == 0 &&
		    bytes.p[line + name_len] == ' ')
		{
			uint64_t value = 0;
			bool ok = true;
			for (size_t i = 0; i < 16; ++i)
			{
				const int digit = draw_test_hex(bytes.p[line + name_len + 1 + i]);
				ok = ok && digit >= 0;
				value = value << 4 | (uint64_t)(digit >= 0 ? digit : 0);
			}
			*out = value;
			return ok;
		}
		line = end + 1;
	}
	return false;
}

bool draw_test_expect_golden_digest(dd_test* t, const char* file, const char* name, uint64_t digest)
{
	char path[300];
	char words[400];
	uint64_t want = 0;
	dd_view_u8 bytes;
	(void)snprintf(path, sizeof path, "golden/draw/%s", file);
	bytes = dd_test_fixture(t, path);
	if (bytes.len == 0)
	{
		return false;
	}
	if (!draw_test_find_digest(bytes, name, &want))
	{
		(void)snprintf(words, sizeof words, "golden %s has no digest for %s; got %016" PRIx64, file, name, digest);
		return dd_test_expect(t, false, words, __FILE__, __LINE__);
	}
	(void)snprintf(words, sizeof words, "%s in golden %s: expected %016" PRIx64 ", got %016" PRIx64, name, file, want,
	               digest);
	return dd_test_expect(t, want == digest, words, __FILE__, __LINE__);
}
