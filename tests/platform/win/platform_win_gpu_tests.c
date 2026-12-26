// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Direct3D 11 on Windows. What the GPU presents - each layer's pixels composited by the device - is read back
// from the back buffer and held to what the CPU composes for a screenshot, whole and after partial and resized frames,
// for one window and two sharing the device; a run that asks for the CPU gets it; a device lost is told once and the
// windows go on on the CPU, recovering the device twice with a gap between and then keeping the CPU; the log says what
// draws; and the crash guard's marker is set for the first use of the GPU, cleared by its first frame, left by a loss
// for the next start - a recovery session - and its failing clear is logged. A machine with no hardware adapter draws
// on the CPU, which each test checks instead.

#define COBJMACROS
#include "platform_win.h"

#include "pf_internal.h"
#include "win_internal.h"
#include "libdesktop/platform/image.h"

#include <d3d11.h>
#include <stdio.h>
#include <string.h>

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static pf_window_info info_of(uint64_t key)
{
	pf_window_info info;
	memset(&info, 0, sizeof info);
	(void)pf_window_get(key, &info);
	return info;
}

static pf_native* native_of(uint64_t key)
{
	pf_window* w = pf_window_find(key);
	return w != NULL ? w->native : NULL;
}

/* How far the GPU's frame is from the CPU's: the pixels any of whose colours differ by more than tolerance. The fourth
   byte is not compared - the swap chain's is ignored, the screenshot's opaque. */
typedef struct difference
{
	uint64_t beyond;
	uint64_t total;
	bool same_size;
} difference;

static difference compare(const dd_image_view* a, dd_image_slice b, int tolerance)
{
	difference d;
	memset(&d, 0, sizeof d);
	d.same_size = a->width == b.width && a->height == b.height;
	if (!d.same_size)
	{
		return d;
	}
	for (int32_t y = 0; y < a->height; ++y)
	{
		const uint8_t* p = a->pixels + (ptrdiff_t)y * a->stride;
		const uint8_t* q = b.pixels + (ptrdiff_t)y * b.stride;
		for (int32_t x = 0; x < a->width; ++x)
		{
			bool off = false;
			for (int c = 0; c < 3; ++c)
			{
				const int delta = (int)p[x * 4 + c] - (int)q[x * 4 + c];
				if (delta > tolerance || -delta > tolerance)
				{
					off = true;
				}
			}
			d.beyond += off ? 1u : 0u;
			++d.total;
		}
	}
	return d;
}

/* The CPU's composite of the window, as a screenshot is made, in memory from the test's allocator: given back by
   shot_free. */
static dd_image_slice shot_of(dd_test* t, uint64_t key)
{
	dd_image_slice s;
	memset(&s, 0, sizeof s);
	const pf_window_info info = info_of(key);
	size_t stride = 0;
	size_t bytes = 0;
	if (!dd_image_layout(DD_PIXEL_BGRA8, info.size.width, info.size.height, &stride, &bytes))
	{
		return s;
	}
	uint8_t* pixels = (uint8_t*)dd_alloc(t->alloc, bytes);
	if (pixels == NULL)
	{
		return s;
	}
	s.pixels = pixels;
	s.stride = (ptrdiff_t)stride;
	s.width = info.size.width;
	s.height = info.size.height;
	s.format = DD_PIXEL_BGRA8;
	if (pf_window_screenshot(key, s) != DD_OK)
	{
		dd_free(t->alloc, pixels, bytes);
		memset(&s, 0, sizeof s);
	}
	return s;
}

static void shot_free(dd_test* t, dd_image_slice* s)
{
	if (s->pixels != NULL)
	{
		dd_free(t->alloc, s->pixels, (size_t)s->stride * (size_t)s->height);
	}
	memset(s, 0, sizeof *s);
}

/* What the GPU presented of the window is what the CPU composes for it. */
static void expect_the_cpus_picture(dd_test* t, uint64_t key, const char* what)
{
	dd_image_view shown;
	memset(&shown, 0, sizeof shown);
	const pf_native* native = native_of(key);
	if (!DD_EXPECT(t, native != NULL && win_gpu_capture_get(native, &shown)))
	{
		return;
	}
	dd_image_slice shot = shot_of(t, key);
	if (DD_EXPECT(t, shot.pixels != NULL))
	{
		const difference d = compare(&shown, shot, 2);
		DD_EXPECT(t, d.same_size);
		if (!DD_EXPECT(t, d.total != 0 && d.beyond * 50 <= d.total))
		{
			char text[160];
			(void)snprintf(text, sizeof text, "%s: %llu of %llu pixels differ", what, (unsigned long long)d.beyond,
			               (unsigned long long)d.total);
			dd_test_note(t, text);
		}
	}
	shot_free(t, &shot);
}

typedef struct frames_after
{
	uint64_t key;
	uint64_t frames;
} frames_after;

static bool a_frame_came(pt_fixture* f, void* ctx)
{
	(void)f;
	const frames_after* w = (const frames_after*)ctx;
	return pt_frames(w->key) > w->frames;
}

/* Something of the window's view is drawn again - its check pressed - and the frame that shows it presented. */
static bool draw_again(pt_fixture* f, uint64_t key)
{
	frames_after w;
	w.key = key;
	w.frames = pt_frames(key);
	if (!pt_click(f, key, PT_ID_CHECK))
	{
		return false;
	}
	const bool came = pt_pump_until(f, a_frame_came, &w, PT_PATIENCE_MS);
	pt_settle(f);
	return came;
}

/* A window with a drawn caption, opened and settled: whether the GPU draws it. */
static bool open_drawn(dd_test* t, pt_fixture* f, uint64_t key, ld_size size)
{
	if (!DD_EXPECT_OK(t, pt_open(f, key, PF_WINDOW_DRAWN_CAPTION, size)))
	{
		return false;
	}
	pt_settle(f);
	return info_of(key).gpu;
}

static bool begin(dd_test* t, pt_fixture* f)
{
	pt_init(f, t);
	return DD_EXPECT_OK(t, pt_begin(f, NULL));
}

/* Where there is no hardware adapter, the window is the CPU's - which is what a test checks instead. */
static void expect_the_cpu(dd_test* t, uint64_t key)
{
	const pf_window_info info = info_of(key);
	DD_EXPECT(t, !info.gpu && info.frames >= 1);
	dd_test_note(t, "no hardware Direct3D 11 adapter: the CPU draws, and that is checked instead");
}

/* ---- What the GPU draws ----------------------------------------------------------------------------------------- */

static void test_the_gpu_shows_the_cpus_picture(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(360, 240)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	win_gpu_capture_arm(native_of(PT_MAIN), true);
	DD_EXPECT(t, draw_again(&f, PT_MAIN));
	DD_EXPECT(t, info_of(PT_MAIN).gpu);
	expect_the_cpus_picture(t, PT_MAIN, "the whole");
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* Each frame presents what changed alone: the two buffers of the swap chain each hold every change once both have
   shown. */
static void test_partial_frames_add_up_in_both_buffers(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(360, 240)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	win_gpu_capture_arm(native_of(PT_MAIN), true);
	for (int round = 0; round < 3; ++round)
	{
		DD_EXPECT(t, draw_again(&f, PT_MAIN));
		const pf_window_info info = info_of(PT_MAIN);
		DD_EXPECT(t, info.damage.right - info.damage.left < info.size.width ||
		                 info.damage.bottom - info.damage.top < info.size.height);
		expect_the_cpus_picture(t, PT_MAIN, "after a partial frame");
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* Hovering or updating a second control whose damage is disjoint from the previous frame's must still preserve and
   redraw the previous region cleanly in both swap-chain buffers. */
static void test_disjoint_partial_frames_preserve_previous_region(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(360, 240)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	win_gpu_capture_arm(native_of(PT_MAIN), true);
	DD_EXPECT(t, draw_again(&f, PT_MAIN));
	expect_the_cpus_picture(t, PT_MAIN, "after first control change");

	ld_point pt;
	if (DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &pt)))
	{
		frames_after w;
		w.key = PT_MAIN;
		w.frames = pt_frames(PT_MAIN);
		pt_move(PT_MAIN, pt);
		DD_EXPECT(t, pt_pump_until(&f, a_frame_came, &w, PT_PATIENCE_MS));
		pt_settle(&f);
		expect_the_cpus_picture(t, PT_MAIN, "after disjoint second control hover");
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_resize_makes_new_buffers(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(360, 240)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	win_gpu_capture_arm(native_of(PT_MAIN), true);
	frames_after w;
	w.key = PT_MAIN;
	w.frames = pt_frames(PT_MAIN);
	DD_EXPECT_OK(t, pf_window_set_size(PT_MAIN, size_of(420, 300)));
	DD_EXPECT(t, pt_pump_until(&f, a_frame_came, &w, PT_PATIENCE_MS));
	pt_settle(&f);
	DD_EXPECT(t, info_of(PT_MAIN).gpu);
	expect_the_cpus_picture(t, PT_MAIN, "after a resize");
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* A list the shaders do not draw - a rounded rect's ring, a polygon's coverage - is drawn whole by the rasteriser and
   copied to the back buffer: what the window shows is the rasteriser's picture of it, to the bit. */
static void test_a_list_the_shaders_cannot_draw_is_the_rasterisers(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(240, 160)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	pf_native* native = native_of(PT_MAIN);
	win_gpu_capture_arm(native, true);
	const pf_window_info info = info_of(PT_MAIN);
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 16384);
	draw_list list;
	memset(&list, 0, sizeof list);
	draw_recorder rec = draw_list_begin(&list, &arena);
	const ld_rect whole = {0, 0, info.size.width, info.size.height};
	const draw_color ground = {0.1f, 0.2f, 0.3f, 1.0f};
	const draw_color ring = {0.9f, 0.6f, 0.1f, 1.0f};
	draw_list_clear(&rec, whole, ground);
	const ld_rect box = {12, 10, info.size.width - 14, info.size.height - 12};
	draw_list_stroke_rounded_rect(&rec, box, 18, 3.5f, ring);
	DD_EXPECT_OK(t, draw_list_end(&rec));

	pf_frame frame;
	memset(&frame, 0, sizeof frame);
	frame.list = &list;
	frame.textures = pf_textures();
	frame.atlas = pf.atlas;
	frame.size = info.size;
	frame.damage = whole;
	frame.alpha = 255;
	bool presented = false;
	DD_EXPECT_OK(t, pf_native_present(native, &frame, &presented));
	DD_EXPECT(t, presented && pf_native_gpu(native));
	dd_image_view shown;
	memset(&shown, 0, sizeof shown);
	size_t stride = 0;
	size_t bytes = 0;
	if (DD_EXPECT(t, win_gpu_capture_get(native, &shown)) &&
	    DD_EXPECT(t, dd_image_layout(DD_PIXEL_BGRX8, info.size.width, info.size.height, &stride, &bytes)))
	{
		uint8_t* pixels = (uint8_t*)dd_alloc(t->alloc, bytes);
		if (DD_EXPECT(t, pixels != NULL))
		{
			dd_image_slice raster;
			memset(&raster, 0, sizeof raster);
			raster.pixels = pixels;
			raster.stride = (ptrdiff_t)stride;
			raster.width = info.size.width;
			raster.height = info.size.height;
			raster.format = DD_PIXEL_BGRX8;
			DD_EXPECT_OK(t, pf_frame_raster(&frame, raster, whole));
			const difference d = compare(&shown, raster, 0);
			DD_EXPECT(t, d.same_size && d.total != 0 && d.beyond == 0);
			dd_free(t->alloc, pixels, bytes);
		}
	}
	dd_arena_free(&arena);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* One frame of the list the shaders cannot draw: the ring, and a square at each of `marks` places. */
static void record_ring(dd_test* t, draw_list* list, dd_arena* arena, ld_size size, int marks)
{
	memset(list, 0, sizeof *list);
	draw_recorder rec = draw_list_begin(list, arena);
	const ld_rect whole = {0, 0, size.width, size.height};
	const draw_color ground = {0.1f, 0.2f, 0.3f, 1.0f};
	const draw_color ring = {0.9f, 0.6f, 0.1f, 1.0f};
	const draw_color mark = {0.2f, 0.8f, 0.4f, 1.0f};
	draw_list_clear(&rec, whole, ground);
	const ld_rect box = {12, 10, size.width - 14, size.height - 12};
	draw_list_stroke_rounded_rect(&rec, box, 18, 3.5f, ring);
	for (int i = 0; i < marks; ++i)
	{
		const ld_rect at = {30 + i * 60, 40, 50 + i * 60, 60};
		draw_list_fill_rect(&rec, at, mark);
	}
	DD_EXPECT_OK(t, draw_list_end(&rec));
}

/* The rasteriser draws only what changed of a frame the shaders cannot draw, and the copy to the back buffer is only
   what that buffer lacks: after partial frames, both buffers still hold the rasteriser's picture of the whole. */
static void test_the_rasterisers_partial_frames_add_up(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(240, 160)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	pf_native* native = native_of(PT_MAIN);
	win_gpu_capture_arm(native, true);
	const pf_window_info info = info_of(PT_MAIN);
	const ld_rect whole = {0, 0, info.size.width, info.size.height};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 16384);
	draw_list list;
	pf_frame frame;
	memset(&frame, 0, sizeof frame);
	frame.list = &list;
	frame.textures = pf_textures();
	frame.atlas = pf.atlas;
	frame.size = info.size;
	frame.alpha = 255;
	size_t stride = 0;
	size_t bytes = 0;
	DD_EXPECT(t, dd_image_layout(DD_PIXEL_BGRX8, info.size.width, info.size.height, &stride, &bytes));
	uint8_t* pixels = (uint8_t*)dd_alloc(t->alloc, bytes);
	const dd_arena_mark mark = dd_arena_save(&arena);
	for (int marks = 0; marks < 3 && pixels != NULL; ++marks)
	{
		record_ring(t, &list, &arena, info.size, marks);
		if (marks == 0)
		{
			frame.damage = whole;
		}
		else
		{
			const ld_rect changed = {30 + (marks - 1) * 60, 40, 50 + (marks - 1) * 60, 60};
			frame.damage = changed;
		}
		bool presented = false;
		DD_EXPECT_OK(t, pf_native_present(native, &frame, &presented));
		DD_EXPECT(t, presented && pf_native_gpu(native));
		dd_image_view shown;
		memset(&shown, 0, sizeof shown);
		if (DD_EXPECT(t, win_gpu_capture_get(native, &shown)))
		{
			dd_image_slice raster;
			memset(&raster, 0, sizeof raster);
			raster.pixels = pixels;
			raster.stride = (ptrdiff_t)stride;
			raster.width = info.size.width;
			raster.height = info.size.height;
			raster.format = DD_PIXEL_BGRX8;
			pf_frame all = frame;
			all.damage = whole;
			DD_EXPECT_OK(t, pf_frame_raster(&all, raster, whole));
			const difference d = compare(&shown, raster, 0);
			DD_EXPECT(t, d.same_size && d.total != 0 && d.beyond == 0);
		}
		dd_arena_restore(&arena, mark);
	}
	DD_EXPECT(t, pixels != NULL);
	if (pixels != NULL)
	{
		dd_free(t->alloc, pixels, bytes);
	}
	dd_arena_free(&arena);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_software_choice_is_kept(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	DD_EXPECT(t, !open_drawn(t, &f, PT_MAIN, size_of(300, 200)));
	dd_image_view none;
	const pf_native* native = native_of(PT_MAIN);
	DD_EXPECT(t, native != NULL && !win_gpu_capture_get(native, &none));
	DD_EXPECT_EQ_U64(t, 0, pf_capabilities() & PF_CAP_GPU);
	/* A window that asks for the CPU in a run that has the GPU gets it too. */
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
	pt_fixture g;
	if (!begin(t, &g))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&g, 2, PF_WINDOW_SOFTWARE, size_of(300, 200)));
	pt_settle(&g);
	DD_EXPECT(t, !info_of(2).gpu);
	DD_EXPECT_OK(t, pf_window_close(2));
	(void)pt_end(&g);
}

static void test_windows_share_the_device(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	const bool first = open_drawn(t, &f, 1, size_of(300, 200));
	const bool second = open_drawn(t, &f, 2, size_of(360, 240));
	if (!first || !second)
	{
		expect_the_cpu(t, 1);
		expect_the_cpu(t, 2);
		(void)pf_window_close(1);
		(void)pf_window_close(2);
		(void)pt_end(&f);
		return;
	}
	win_gpu_capture_arm(native_of(1), true);
	win_gpu_capture_arm(native_of(2), true);
	DD_EXPECT(t, draw_again(&f, 1));
	DD_EXPECT(t, draw_again(&f, 2));
	expect_the_cpus_picture(t, 1, "the first window");
	expect_the_cpus_picture(t, 2, "the second window");
	/* One closing leaves the other drawing on the device they shared. */
	DD_EXPECT_OK(t, pf_window_close(1));
	pt_pump_for(&f, 20);
	DD_EXPECT(t, draw_again(&f, 2));
	DD_EXPECT(t, info_of(2).gpu);
	expect_the_cpus_picture(t, 2, "the window left");
	DD_EXPECT_OK(t, pf_window_close(2));
	(void)pt_end(&f);
}

/* ---- A device lost ---------------------------------------------------------------------------------------------- */

static void count_losses(void* ctx, pf_system_event event)
{
	if (event == PF_SYS_GRAPHICS_DEVICE_LOST)
	{
		++*(uint32_t*)ctx;
	}
}

static bool told(pt_fixture* f, void* ctx)
{
	(void)f;
	return *(const uint32_t*)ctx != 0;
}

static void test_a_lost_device_goes_to_the_cpu(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(300, 200)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	uint32_t losses = 0;
	DD_EXPECT_OK(t, pf_system_listen(count_losses, &losses));
	const pf_window_info before = info_of(PT_MAIN);
	win_gpu_simulate_loss();
	frames_after w;
	w.key = PT_MAIN;
	w.frames = before.frames;
	DD_EXPECT(t, pt_pump_until(&f, a_frame_came, &w, PT_PATIENCE_MS));
	pt_settle(&f);
	/* The whole frame, by the CPU from then on. */
	const pf_window_info after = info_of(PT_MAIN);
	DD_EXPECT(t, !after.gpu);
	DD_EXPECT(t, after.damage.left == 0 && after.damage.top == 0 && after.damage.right == after.size.width &&
	                 after.damage.bottom == after.size.height);
	/* The application is told, once, and the platform no longer says it has a GPU. */
	DD_EXPECT(t, pt_pump_until(&f, told, &losses, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 1, losses);
	DD_EXPECT_EQ_U64(t, 0, pf_capabilities() & PF_CAP_GPU);
	/* A device that is gone cannot be lost again. */
	win_gpu_simulate_loss();
	pt_pump_for(&f, 60);
	DD_EXPECT_EQ_U64(t, 1, losses);
	/* A window opened afterwards has no device to draw on either, and draws. */
	DD_EXPECT(t, !open_drawn(t, &f, 2, size_of(300, 200)));
	DD_EXPECT(t, info_of(2).frames >= 1);
	DD_EXPECT_OK(t, pf_system_listen(NULL, NULL));
	DD_EXPECT_OK(t, pf_window_close(2));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

typedef struct two_frames
{
	uint64_t first;
	uint64_t second;
} two_frames;

static bool both_drew(pt_fixture* f, void* ctx)
{
	(void)f;
	const two_frames* w = (const two_frames*)ctx;
	return pt_frames(PT_MAIN) > w->first && pt_frames(2) > w->second;
}

/* A loss the driver reports is recovered from - twice, with a gap of five seconds between - and the third keeps the
   CPU; each is told once, and every window draws again after each. */
static void test_a_device_recovers_twice_and_then_uses_the_cpu(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(300, 200)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	DD_EXPECT(t, open_drawn(t, &f, 2, size_of(300, 200)));
	uint32_t losses = 0;
	DD_EXPECT_OK(t, pf_system_listen(count_losses, &losses));
	for (int loss = 0; loss < 3; ++loss)
	{
		two_frames w;
		w.first = pt_frames(PT_MAIN);
		w.second = pt_frames(2);
		win_gpu_simulate_recoverable_loss();
		DD_EXPECT(t, pt_pump_until(&f, both_drew, &w, PT_PATIENCE_MS));
		pt_settle(&f);
		const bool restored = info_of(PT_MAIN).gpu && info_of(2).gpu;
		DD_EXPECT(t, restored == (loss < 2));
		if (loss < 2 && !restored)
		{
			break;
		}
		if (loss < 2)
		{
			pt_pump_for(&f, 5100);
		}
	}
	pt_pump_for(&f, 20);
	DD_EXPECT_EQ_U64(t, 3, losses);
	DD_EXPECT_OK(t, pf_system_listen(NULL, NULL));
	DD_EXPECT_OK(t, pf_window_close(2));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_rapid_second_loss_does_not_retry(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(300, 200)))
	{
		expect_the_cpu(t, PT_MAIN);
		(void)pt_end(&f);
		return;
	}
	win_gpu_simulate_recoverable_loss();
	(void)pf_pump(0);
	const bool recovered = win_gpu_usable();
	DD_EXPECT(t, recovered);
	if (recovered)
	{
		/* Within the gap, a second loss keeps the CPU. */
		win_gpu_simulate_recoverable_loss();
		(void)pf_pump(0);
		DD_EXPECT(t, !win_gpu_usable());
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- The log and the crash guard -------------------------------------------------------------------------------- */

static void lose_the_device(pt_fixture* f, pt_guard_run* run)
{
	if (!run->gpu)
	{
		return;
	}
	const uint64_t frames = pt_frames(PT_MAIN);
	win_gpu_simulate_loss();
	run->marker_after_hook = sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER);
	frames_after w;
	w.key = PT_MAIN;
	w.frames = frames;
	(void)pt_pump_until(f, a_frame_came, &w, PT_PATIENCE_MS);
}

/* What draws - the adapter, or that there is none - and a device lost are in the application's log, where a report of a
   window gone slow is read. */
static void test_the_log_says_what_draws(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("GpuLog", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	const pt_guard_run run = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, lose_the_device);
	DD_EXPECT_OK(t, run.begun);
	DD_EXPECT(t, pt_log_says(files.log, "win_gpu", "GPU rendering enabled - creating Direct3D 11 device"));
	if (run.gpu)
	{
		DD_EXPECT(t, pt_log_says(files.log, "win_gpu", "Direct3D device removed or reset"));
		DD_EXPECT(t, pt_log_says(files.log, "win_gpu", "The CPU rasteriser draws from now on"));
	}
	else
	{
		DD_EXPECT(t, pt_log_says(files.log, "win_gpu", "no hardware Direct3D 11 device: the CPU rasteriser draws"));
	}
	/* The device lost left the marker: it is cleared for the next test's runs of the name, and the files go. */
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, false);
	pt_app_files_remove(&files);
}

static void test_the_marker_is_set_for_the_gpus_first_use_and_cleared_by_its_first_frame(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT(t, !sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
	if (!win_gpu_usable())
	{
		/* No device: nothing is left for a later crash to be blamed on. */
		DD_EXPECT(t, !sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
		(void)pt_end(&f);
		return;
	}
	/* Set once the device is there, before a frame has presented. */
	DD_EXPECT(t, sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
	DD_EXPECT(t, open_drawn(t, &f, PT_MAIN, size_of(300, 200)));
	DD_EXPECT(t, info_of(PT_MAIN).frames >= 1);
	DD_EXPECT(t, !sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* A device lost beyond use sets the marker, which a clean end does not clear; the next start finds it and draws on the
   CPU, its clean end clears it, and the start after has the GPU again. */
static void test_a_lost_device_makes_the_next_start_a_recovery_session(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("GuardLoss", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	const bool gpu = pt_gpu_there(t);
	const pt_guard_run first = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, lose_the_device);
	DD_EXPECT_OK(t, first.begun);
	DD_EXPECT(t, !first.marker_at_start);
	DD_EXPECT(t, first.gpu == gpu);
	DD_EXPECT(t, !first.marker_after_frames);
	if (!gpu)
	{
		DD_EXPECT(t, !pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
		pt_app_files_remove(&files);
		return;
	}
	DD_EXPECT(t, first.marker_after_hook);
	/* In the file, where the next start reads it, after a clean end. */
	DD_EXPECT(t, pt_guard_stored(name, SYS_GUARD_GPU_RENDER));

	const pt_guard_run second = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, NULL);
	DD_EXPECT(t, second.suppressed);
	DD_EXPECT(t, !second.gpu && !second.gpu_capable);
	DD_EXPECT(t, second.marker_at_start && second.marker_after_frames);
	DD_EXPECT(t, pt_log_says(files.log, "pf_guard_begin", PT_RECOVERY_LINE));
	DD_EXPECT(t, !pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
	DD_EXPECT(t, !sys_guard_suppressed(SYS_GUARD_GPU_RENDER));

	/* The log of the third run is a new one: what it says of recovery is its own. */
	pt_file_remove(dd_string_cstr(files.log));
	const pt_guard_run third = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, NULL);
	DD_EXPECT(t, !third.suppressed);
	DD_EXPECT(t, third.gpu && third.gpu_capable);
	DD_EXPECT(t, !third.marker_after_frames);
	DD_EXPECT(t, !pt_log_says(files.log, "pf_guard_begin", PT_RECOVERY_LINE));
	pt_app_files_remove(&files);
}

/* A clear that fails is the dangerous direction - the next start would take this clean run for a crash - so the log has
   the cause. The settings file is made one that cannot be written, as a full or locked disk is. */
static void test_a_clear_that_fails_is_logged(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("GuardClear", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, true);
	/* A run that only notes where the files are. */
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		config.render = PF_RENDER_SOFTWARE;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		pt_app_files_note(&files);
		pf_guard_end(false);
		(void)pt_end(&f);
	}
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, true);
	wchar_t wide[1024];
	const int n = MultiByteToWideChar(CP_UTF8, 0, files.settings, -1, wide, 1024);
	if (!DD_EXPECT(t, n > 0))
	{
		pt_app_files_remove(&files);
		return;
	}
	(void)SetFileAttributesW(wide, FILE_ATTRIBUTE_READONLY);
	const pt_guard_run run = pt_guard_run_named(t, name, &files, PF_RENDER_SOFTWARE, NULL);
	DD_EXPECT_OK(t, run.begun);
	DD_EXPECT(t, pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
	(void)SetFileAttributesW(wide, FILE_ATTRIBUTE_NORMAL);
	DD_EXPECT(t, pt_log_says(files.log, "pf_guard_set", "Failed to clear crash guard"));
	pt_app_files_remove(&files);
}

static void check_render_copy(dd_test* t, ID3D11Device* device, pf_video_surface* surface, bool red)
{
	ID3D11ShaderResourceView* srv = win_video_srv(surface, device);
	if (!DD_EXPECT(t, srv != NULL))
	{
		return;
	}
	DD_EXPECT(t, srv == win_video_srv(surface, device));
	ID3D11Resource* resource = NULL;
	ID3D11ShaderResourceView_GetResource(srv, &resource);
	const D3D11_TEXTURE2D_DESC desc = {.Width = 3,
	                                   .Height = 2,
	                                   .MipLevels = 1,
	                                   .ArraySize = 1,
	                                   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
	                                   .SampleDesc = {1, 0},
	                                   .Usage = D3D11_USAGE_STAGING,
	                                   .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
	ID3D11Texture2D* staging = NULL;
	if (DD_EXPECT(t, SUCCEEDED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging))))
	{
		ID3D11DeviceContext* ctx = NULL;
		ID3D11Device_GetImmediateContext(device, &ctx);
		ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource*)staging, resource);
		D3D11_MAPPED_SUBRESOURCE read;
		if (DD_EXPECT(t,
		              SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource*)staging, 0, D3D11_MAP_READ, 0, &read))))
		{
			const uint8_t* bytes = read.pData;
			DD_EXPECT(t, bytes[0] == 0 && bytes[8] == 255 && bytes[10] == (red ? 0 : 255) && bytes[11] == 255);
			ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource*)staging, 0);
		}
		(void)ID3D11DeviceContext_Release(ctx);
		(void)ID3D11Texture2D_Release(staging);
	}
	(void)ID3D11Resource_Release(resource);
}

static void check_decoder_slice(dd_test* t, ID3D11Device* decoder, ID3D11Device* render, bool wide)
{
	/* The second slice has studio black and white. Padding below the picture has non-neutral chroma. */
	const uint8_t samples[] = {16, 16, 235, 16, 16,  16,  235, 16,  0, 0, 0, 0,
	                           0,  0,  0,   0,  128, 128, 128, 128, 0, 0, 0, 0};
	uint16_t words[24];
	for (size_t i = 0; i < 24; ++i)
	{
		words[i] = (uint16_t)(samples[i] << 8);
	}
	const uint16_t blank[24] = {0};
	const UINT pitch = wide ? 8 : 4;
	const D3D11_SUBRESOURCE_DATA data[] = {{blank, pitch, 0}, {wide ? (const void*)words : samples, pitch, 0}};
	const D3D11_TEXTURE2D_DESC desc = {.Width = 4,
	                                   .Height = 4,
	                                   .MipLevels = 1,
	                                   .ArraySize = 2,
	                                   .Format = wide ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12,
	                                   .SampleDesc = {1, 0}};
	ID3D11Texture2D* texture = NULL;
	if (FAILED(ID3D11Device_CreateTexture2D(decoder, &desc, data, &texture)))
	{
		dd_test_skip(t, "no planar texture support");
		return;
	}
	uint16_t cube[32] = {0};
	for (size_t i = 1; i < 8; i += 2)
	{
		cube[i * 4] = UINT16_MAX;
	}
	const draw_tone_map map = {.size = 2, .samples = dd_view_u16_make(cube, 32)};
	pf_video_surface* surface = NULL;
	DD_EXPECT(t, pf_video_surface_create(t->alloc, texture, 2, 3, 1, DD_YUV_BT709, DD_CHROMA_LEFT, true, NULL,
	                                     &surface) == DD_INVALID_ARGUMENT);
	t->tally.refuse_at = t->tally.asked + 1;
	DD_EXPECT(t, pf_video_surface_create(t->alloc, texture, 1, 3, 1, DD_YUV_BT709, DD_CHROMA_LEFT, true, NULL,
	                                     &surface) == DD_NO_MEMORY);
	t->tally.refuse_at = 0;
	const dd_status status = pf_video_surface_create(t->alloc, texture, 1, 3, 2, DD_YUV_BT709, DD_CHROMA_LEFT, true,
	                                                 wide ? &map : NULL, &surface);
	(void)ID3D11Texture2D_Release(texture);
	if (DD_EXPECT_OK(t, status))
	{
		check_render_copy(t, render, surface, wide);
		t->tally.refuse_at = t->tally.asked + 1;
		DD_EXPECT(t, pf_video_surface_read(surface) == NULL);
		t->tally.refuse_at = 0;
		const dd_image_view* image = pf_video_surface_read(surface);
		if (DD_EXPECT(t, image != NULL))
		{
			DD_EXPECT(t, image == pf_video_surface_read(surface));
			DD_EXPECT(t, image->format == DD_PIXEL_BGRX8 && image->width == 3 && image->height == 2);
			DD_EXPECT(t, image->pixels[image->stride + 10] == 255);
			DD_EXPECT(t, image->pixels[2] == 0 && image->pixels[8] == (wide ? 0 : 255) && image->pixels[10] == 255);
		}
	}
	pf_video_surface_destroy(surface);
}

static void test_video_surface(dd_test* t)
{
	const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	ID3D11Device* decoder = NULL;
	ID3D11Device* render = NULL;
	if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION, &decoder, NULL,
	                             NULL)))
	{
		dd_test_skip(t, "no compute device");
		return;
	}
	if (DD_EXPECT(t, SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION,
	                                             &render, NULL, NULL))))
	{
		check_decoder_slice(t, decoder, render, false);
		check_decoder_slice(t, decoder, render, true);
		(void)ID3D11Device_Release(render);
	}
	(void)ID3D11Device_Release(decoder);
}

static const dd_test_case cases[] = {
	{"video_surface", test_video_surface},
	{"picture", test_the_gpu_shows_the_cpus_picture},
	{"partial_presents", test_partial_frames_add_up_in_both_buffers},
	{"disjoint_partial_presents", test_disjoint_partial_frames_preserve_previous_region},
	{"resize", test_a_resize_makes_new_buffers},
	{"rasteriser_fallback", test_a_list_the_shaders_cannot_draw_is_the_rasterisers},
	{"rasteriser_partial", test_the_rasterisers_partial_frames_add_up},
	{"software_choice", test_the_software_choice_is_kept},
	{"two_windows", test_windows_share_the_device},
	{"device_lost", test_a_lost_device_goes_to_the_cpu},
	{"device_recovery_budget", test_a_device_recovers_twice_and_then_uses_the_cpu},
	{"device_recovery_cooldown", test_a_rapid_second_loss_does_not_retry},
	{"log", test_the_log_says_what_draws},
	{"guard_marker", test_the_marker_is_set_for_the_gpus_first_use_and_cleared_by_its_first_frame},
	{"guard_recovery", test_a_lost_device_makes_the_next_start_a_recovery_session},
	{"guard_clear_fails", test_a_clear_that_fails_is_logged},
};

const dd_test_suite pt_backend_gpu_suite = {"platform_win_gpu", cases, sizeof cases / sizeof cases[0]};
