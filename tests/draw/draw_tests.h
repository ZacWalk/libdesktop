// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what draw's suites share: the suites, inputs from fixed seeds, pictures in a test's memory, a dispatch that
// runs its tasks out of order on this thread, golden pictures and digests, and the processor's features.

#ifndef LIBDESKTOP_TESTS_DRAW_TESTS_H
#define LIBDESKTOP_TESTS_DRAW_TESTS_H

#include "dd_test.h"
#include "libdesktop/draw.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The suites. Each "golden.draw.*" suite holds draw to what an earlier implementation drew, from the pictures and
   digests under tests/data/golden/draw; the "draw.*" suites need none. */
extern const dd_test_suite draw_kernel_suite;
extern const dd_test_suite draw_kernel_golden_suite;
extern const dd_test_suite draw_surface_suite;
extern const dd_test_suite draw_surface_golden_suite;
extern const dd_test_suite draw_grade_suite;
extern const dd_test_suite draw_grade_golden_suite;
extern const dd_test_suite draw_canvas_suite;
extern const dd_test_suite draw_canvas_golden_suite;
extern const dd_test_suite draw_list_suite;
extern const dd_test_suite draw_textures_suite;
extern const dd_test_suite draw_raster_suite;
extern const dd_test_suite draw_raster_golden_suite;
extern const dd_test_suite draw_text_suite;
extern const dd_test_suite draw_bench_suite;

/* ---- Inputs from fixed seeds -------------------------------------------------------------------------------- */

/* splitmix64: every run sees the same values on every machine. The goldens were drawn from the same one. */
typedef struct draw_test_rng
{
	uint64_t state;
} draw_test_rng;

draw_test_rng draw_test_rng_make(uint32_t seed);
uint32_t draw_test_rng_word(draw_test_rng* r);
/* A value from 0 to n - 1; n is at least one. */
uint32_t draw_test_rng_below(draw_test_rng* r, uint32_t n);
/* A float from 0 up to, not including, 1: the high 24 bits of a word. */
float draw_test_rng_unit(draw_test_rng* r);
float draw_test_rng_between(draw_test_rng* r, float lo, float hi);

/* ---- Digests ------------------------------------------------------------------------------------------------ */

/* FNV-1a over 64 bits: digest is the running value, draw_test_digest_start() to begin. */
uint64_t draw_test_digest_start(void);
uint64_t draw_test_digest(uint64_t digest, dd_view_u8 bytes);
/* The digest of a picture: its width, height and format, each four bytes little-endian, then its pixel bytes row by
   row, the padding left out. */
uint64_t draw_test_digest_picture(dd_image_view picture);

/* ---- Pictures in a test's memory ---------------------------------------------------------------------------- */

/* A surface laid out by draw_surface_layout in a block from the test's allocator. */
typedef struct draw_test_picture
{
	dd_image_slice slice;
	dd_slice_u8 memory;
	const dd_allocator* alloc;
} draw_test_picture;

/* A zeroed picture; false, with the test failed, when it cannot be made. */
bool draw_test_picture_make(dd_test* t, dd_pixel_format format, int32_t width, int32_t height, draw_test_picture* out);
void draw_test_picture_free(draw_test_picture* p);
dd_image_view draw_test_picture_view(const draw_test_picture* p);

/* A pixel of a packed or grey picture, its bytes read little-endian: 0xAARRGGBB for BGRA8 and BGRX8. */
uint32_t draw_test_pixel(dd_image_view picture, int32_t x, int32_t y);
void draw_test_set_pixel(dd_image_slice picture, int32_t x, int32_t y, uint32_t value);
/* A wide picture's channel c (0 red to 3 alpha) at (x, y). */
uint16_t draw_test_wide(dd_image_view picture, int32_t x, int32_t y, int32_t c);
void draw_test_set_wide(dd_image_slice picture, int32_t x, int32_t y, int32_t c, uint16_t value);
/* Every pixel of a packed picture set to value. */
void draw_test_fill(dd_image_slice picture, uint32_t value);
/* Random bytes in every pixel of a picture, from seed. */
void draw_test_fill_random(dd_image_slice picture, uint32_t seed);
/* Whether two pictures hold the same size, format and pixel bytes, the padding left out. */
bool draw_test_same_pixels(dd_image_view a, dd_image_view b);
/* Checks that two pictures hold the same pixels, naming the first pixel that differs. */
bool draw_test_expect_same_pixels(dd_test* t, dd_image_view expected, dd_image_view actual, const char* what);

/* ---- A dispatch on this thread ------------------------------------------------------------------------------ */

typedef enum draw_test_order
{
	DRAW_TEST_IN_ORDER = 0,
	DRAW_TEST_REVERSED = 1,
	DRAW_TEST_SCRAMBLED = 2
} draw_test_order;

/* Runs every task on the calling thread, in the order it names, each on a worker that turns round the width: what a
   pool may do, so a result that depends on the order or on the worker shows. */
typedef struct draw_test_dispatch
{
	dd_dispatch dispatch;
	draw_test_order order;
	uint64_t runs;
	uint64_t tasks;
	uint32_t workers_seen; /* a bit for each worker a task ran on, the first 32 */
} draw_test_dispatch;

void draw_test_dispatch_init(draw_test_dispatch* d, uint32_t width, draw_test_order order);

/* ---- Golden pictures and digests ---------------------------------------------------------------------------- */

/* A golden picture is tests/data/golden/draw/<area>/<slug>.bgra: "DRG1", then the width, height and dd_pixel_format,
   each four bytes little-endian, then its rows of pixel bytes, packed. Each is what an earlier implementation drew of
   the same inputs (docs/draw.md), named by the slug of its comparison's label. */

/* A label's slug: its letters lowered and its digits, every other run of characters one '-', none at either end, at
   most len - 1 bytes. The goldens were named with the same one. */
void draw_test_slug(const char* label, char* out, size_t len);

/* Checks actual against the golden picture of label in area. On a difference, writes actual to the --out folder as
   <area>-<slug>.bgra and names the first pixel that differs. */
bool draw_test_expect_golden(dd_test* t, const char* area, const char* label, dd_image_view actual);

/* Checks digest against the line of name in the golden digest file tests/data/golden/draw/<file>, whose lines are a
   name, a space and sixteen hex digits. On a difference, notes the digest got. */
bool draw_test_expect_golden_digest(dd_test* t, const char* file, const char* name, uint64_t digest);

/* ---- The processor ------------------------------------------------------------------------------------------ */

/* The DRAW_CPU_* bits of the processor the test runs on: CPUID and the saved register state on x64, NEON on arm64. */
uint32_t draw_test_cpu(void);

/* ---- The C library ------------------------------------------------------------------------------------------ */

/* The golden digest file, beside the others, of what an earlier implementation's grading made through this system's C
   library: its tones and graded pixels, which pass through the library's tanh, exp, exp2 and atan2, whose last bits
   differ from one library to another. Null where no golden was made with this library; the suites that need one then
   skip. */
const char* draw_test_libm_digest(void);

/* ---- Small makers ------------------------------------------------------------------------------------------- */

static inline ld_rect draw_test_rect(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	ld_rect r;
	r.left = left;
	r.top = top;
	r.right = right;
	r.bottom = bottom;
	return r;
}

static inline ld_point draw_test_point(int32_t x, int32_t y)
{
	ld_point p;
	p.x = x;
	p.y = y;
	return p;
}

static inline ld_pointf draw_test_pointf(float x, float y)
{
	ld_pointf p;
	p.x = x;
	p.y = y;
	return p;
}

static inline ld_size draw_test_size(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static inline draw_color draw_test_color(float r, float g, float b, float a)
{
	draw_color c;
	c.r = r;
	c.g = g;
	c.b = b;
	c.a = a;
	return c;
}

#endif
