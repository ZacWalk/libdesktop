// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SDL_GPU over SDL. A window drawn through the device holds in its texture what the CPU composes for a
// screenshot - whole, after partial frames and after a resize - for one window and two sharing the device; a run that
// asks for the CPU gets it, and a software device is not used unless a test allows it; a device lost is told once and
// the windows go on on the CPU, and a failing call loses the device only where SDL says it is lost; the log says what
// draws; and the crash guard's marker is set for the device's first use, cleared by its first frame, and left by a loss
// for the next start - a recovery session. SDL's offscreen driver has no screen, so the suite lets the GPU path run
// there, on a software device where that is all there is (sdl_test_gpu_allow); where no device can be made at all, the
// CPU draws, which each test checks instead.

#include "platform_sdl.h"

#include "pf_internal.h"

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

/* A run whose windows may be drawn by any device SDL makes: begun, or false. The allowance is taken away by end. */
static bool begin_allowed(dd_test* t, pt_fixture* f)
{
	sdl_test_gpu_allow(true, true);
	pt_init(f, t);
	if (!DD_EXPECT_OK(t, pt_begin(f, NULL)))
	{
		sdl_test_gpu_allow(false, false);
		return false;
	}
	return true;
}

static void end_allowed(pt_fixture* f)
{
	(void)pt_end(f);
	sdl_test_gpu_allow(false, false);
}

/* The pixels the window's texture holds, and what the CPU composes for it, the same but for the fourth byte. */
static void expect_the_cpus_picture(dd_test* t, uint64_t key)
{
	dd_image_view shown;
	memset(&shown, 0, sizeof shown);
	if (!DD_EXPECT(t, sdl_test_gpu_read(pt_sdl_native_of(key), &shown)))
	{
		return;
	}
	const pf_window_info info = info_of(key);
	size_t stride = 0;
	size_t bytes = 0;
	if (!DD_EXPECT(t, dd_image_layout(DD_PIXEL_BGRA8, info.size.width, info.size.height, &stride, &bytes)))
	{
		return;
	}
	uint8_t* pixels = (uint8_t*)dd_alloc(t->alloc, bytes);
	if (!DD_EXPECT(t, pixels != NULL))
	{
		return;
	}
	dd_image_slice shot;
	memset(&shot, 0, sizeof shot);
	shot.pixels = pixels;
	shot.stride = (ptrdiff_t)stride;
	shot.width = info.size.width;
	shot.height = info.size.height;
	shot.format = DD_PIXEL_BGRA8;
	if (DD_EXPECT_OK(t, pf_window_screenshot(key, shot)) &&
	    DD_EXPECT(t, shown.width == shot.width && shown.height == shot.height))
	{
		uint64_t different = 0;
		for (int32_t y = 0; y < shot.height; ++y)
		{
			const uint8_t* p = shown.pixels + (ptrdiff_t)y * shown.stride;
			const uint8_t* q = shot.pixels + (ptrdiff_t)y * shot.stride;
			for (int32_t x = 0; x < shot.width; ++x)
			{
				if (memcmp(p + x * 4, q + x * 4, 3) != 0)
				{
					++different;
				}
			}
		}
		DD_EXPECT_EQ_U64(t, 0, different);
	}
	dd_free(t->alloc, pixels, bytes);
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

/* The check of the window's view pressed, and the frame that shows it presented. */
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

/* A window with a drawn caption, opened and settled: whether the device draws it. */
static bool open_drawn(dd_test* t, pt_fixture* f, uint64_t key, ld_size size)
{
	if (!DD_EXPECT_OK(t, pt_open(f, key, PF_WINDOW_DRAWN_CAPTION, size)))
	{
		return false;
	}
	pt_settle(f);
	return info_of(key).gpu;
}

static void expect_the_cpu(dd_test* t, uint64_t key)
{
	const pf_window_info info = info_of(key);
	DD_EXPECT(t, !info.gpu && info.frames >= 1);
	dd_test_note(t, "no SDL_GPU device can be made here: the CPU draws, and that is checked instead");
}

/* ---- What the device draws -------------------------------------------------------------------------------------- */

static void test_the_device_shows_the_cpus_picture(dd_test* t)
{
	pt_fixture f;
	if (!begin_allowed(t, &f))
	{
		return;
	}
	if (open_drawn(t, &f, PT_MAIN, size_of(360, 240)))
	{
		DD_EXPECT(t, draw_again(&f, PT_MAIN));
		expect_the_cpus_picture(t, PT_MAIN);
		/* Each frame uploads what changed alone: what the texture holds stays the whole picture. */
		for (int round = 0; round < 3; ++round)
		{
			DD_EXPECT(t, draw_again(&f, PT_MAIN));
			expect_the_cpus_picture(t, PT_MAIN);
		}
	}
	else
	{
		expect_the_cpu(t, PT_MAIN);
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	end_allowed(&f);
}

static void test_a_resize_makes_a_new_texture(dd_test* t)
{
	pt_fixture f;
	if (!begin_allowed(t, &f))
	{
		return;
	}
	if (open_drawn(t, &f, PT_MAIN, size_of(360, 240)))
	{
		frames_after w;
		w.key = PT_MAIN;
		w.frames = pt_frames(PT_MAIN);
		DD_EXPECT_OK(t, pf_window_set_size(PT_MAIN, size_of(420, 300)));
		DD_EXPECT(t, pt_pump_until(&f, a_frame_came, &w, PT_PATIENCE_MS));
		pt_settle(&f);
		DD_EXPECT(t, info_of(PT_MAIN).gpu);
		expect_the_cpus_picture(t, PT_MAIN);
	}
	else
	{
		expect_the_cpu(t, PT_MAIN);
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	end_allowed(&f);
}

static void test_windows_share_the_device(dd_test* t)
{
	pt_fixture f;
	if (!begin_allowed(t, &f))
	{
		return;
	}
	const bool first = open_drawn(t, &f, 1, size_of(300, 200));
	const bool second = open_drawn(t, &f, 2, size_of(360, 240));
	if (first && second)
	{
		expect_the_cpus_picture(t, 1);
		expect_the_cpus_picture(t, 2);
		/* One closing leaves the other drawing on the device they shared. */
		DD_EXPECT_OK(t, pf_window_close(1));
		pt_pump_for(&f, 20);
		DD_EXPECT(t, draw_again(&f, 2));
		DD_EXPECT(t, info_of(2).gpu);
		expect_the_cpus_picture(t, 2);
	}
	else
	{
		expect_the_cpu(t, 1);
		expect_the_cpu(t, 2);
		(void)pf_window_close(1);
	}
	DD_EXPECT_OK(t, pf_window_close(2));
	end_allowed(&f);
}

static void test_the_software_choice_is_kept(dd_test* t)
{
	sdl_test_gpu_allow(true, true);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.render = PF_RENDER_SOFTWARE;
	if (DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		DD_EXPECT(t, !open_drawn(t, &f, PT_MAIN, size_of(300, 200)));
		dd_image_view none;
		DD_EXPECT(t, !sdl_test_gpu_read(pt_sdl_native_of(PT_MAIN), &none));
		DD_EXPECT_EQ_U64(t, 0, pf_capabilities() & PF_CAP_GPU);
		DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
		(void)pt_end(&f);
	}
	sdl_test_gpu_allow(false, false);
}

/* A software device - llvmpipe, lavapipe, SwiftShader - is slower than the CPU rasteriser and is not the GPU: unless a
   test allows it, it is not used, and nothing is left for a later crash to be blamed on. */
static bool software_named(const char* device)
{
	char folded[256];
	size_t n = 0;
	for (; device[n] != 0 && n + 1 < sizeof folded; ++n)
	{
		const char c = device[n];
		folded[n] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
	}
	folded[n] = 0;
	return strstr(folded, "llvmpipe") != NULL || strstr(folded, "lavapipe") != NULL ||
	       strstr(folded, "swiftshader") != NULL;
}

static void test_a_software_device_is_not_used(dd_test* t)
{
	sdl_test_gpu_allow(true, false);
	pt_fixture f;
	pt_init(&f, t);
	if (DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		(void)open_drawn(t, &f, PT_MAIN, size_of(300, 200));
		DD_EXPECT(t, !software_named(sdl_gpu_description()));
		DD_EXPECT(t, info_of(PT_MAIN).frames >= 1);
		DD_EXPECT(t, !sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
		DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
		(void)pt_end(&f);
	}
	sdl_test_gpu_allow(false, false);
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
	if (!begin_allowed(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(300, 200)))
	{
		expect_the_cpu(t, PT_MAIN);
		DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
		end_allowed(&f);
		return;
	}
	uint32_t losses = 0;
	DD_EXPECT_OK(t, pf_system_listen(count_losses, &losses));
	sdl_test_gpu_lose();
	DD_EXPECT(t, draw_again(&f, PT_MAIN));
	/* By the CPU from then on, the whole frame; told once, and the platform no longer says it has a GPU. */
	const pf_window_info after = info_of(PT_MAIN);
	DD_EXPECT(t, !after.gpu);
	DD_EXPECT(t, pt_pump_until(&f, told, &losses, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 1, losses);
	DD_EXPECT_EQ_U64(t, 0, pf_capabilities() & PF_CAP_GPU);
	sdl_test_gpu_lose();
	pt_pump_for(&f, 60);
	DD_EXPECT_EQ_U64(t, 1, losses);
	/* A window opened afterwards has no device to draw on either, and draws. */
	DD_EXPECT(t, !open_drawn(t, &f, 2, size_of(300, 200)));
	DD_EXPECT(t, info_of(2).frames >= 1);
	DD_EXPECT_OK(t, pf_system_listen(NULL, NULL));
	DD_EXPECT_OK(t, pf_window_close(2));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	end_allowed(&f);
}

/* A call that fails costs the window the device and no more, unless SDL says the device is lost - its Vulkan names
   VK_ERROR_DEVICE_LOST - which ends the device for the run, as a loss does. */
static void test_a_failure_loses_the_device_only_where_sdl_says_so(dd_test* t)
{
	pt_fixture f;
	if (!begin_allowed(t, &f))
	{
		return;
	}
	if (!open_drawn(t, &f, PT_MAIN, size_of(300, 200)))
	{
		expect_the_cpu(t, PT_MAIN);
		DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
		end_allowed(&f);
		return;
	}
	uint32_t losses = 0;
	DD_EXPECT_OK(t, pf_system_listen(count_losses, &losses));
	sdl_test_gpu_fail_next("a swapchain that went away");
	DD_EXPECT(t, draw_again(&f, PT_MAIN));
	pt_pump_for(&f, 30);
	DD_EXPECT(t, !info_of(PT_MAIN).gpu);
	DD_EXPECT_EQ_U64(t, 0, losses);
	DD_EXPECT(t, (pf_capabilities() & PF_CAP_GPU) != 0);
	/* Another window still draws on the device. */
	DD_EXPECT(t, open_drawn(t, &f, 2, size_of(300, 200)));
	sdl_test_gpu_fail_next("vkQueueSubmit: VK_ERROR_DEVICE_LOST");
	DD_EXPECT(t, draw_again(&f, 2));
	DD_EXPECT(t, pt_pump_until(&f, told, &losses, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 1, losses);
	DD_EXPECT_EQ_U64(t, 0, pf_capabilities() & PF_CAP_GPU);
	DD_EXPECT_OK(t, pf_system_listen(NULL, NULL));
	DD_EXPECT_OK(t, pf_window_close(2));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	end_allowed(&f);
}

/* ---- The log and the crash guard -------------------------------------------------------------------------------- */

static void lose_the_device(pt_fixture* f, pt_guard_run* run)
{
	if (!run->gpu)
	{
		return;
	}
	sdl_test_gpu_lose();
	run->marker_after_hook = sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER);
	(void)draw_again(f, PT_MAIN);
}

static void test_the_log_says_what_draws(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("SdlGpuLog", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	sdl_test_gpu_allow(true, true);
	const pt_guard_run run = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, lose_the_device);
	sdl_test_gpu_allow(false, false);
	DD_EXPECT_OK(t, run.begun);
	DD_EXPECT(t, pt_log_says(files.log, "sdl_gpu", "GPU rendering enabled - creating an SDL_GPU device"));
	if (run.gpu)
	{
		DD_EXPECT(t, pt_log_says(files.log, "sdl_gpu",
		                         "GPU device lost (lost by a test): the CPU rasteriser draws from now on"));
	}
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, false);
	pt_app_files_remove(&files);
}

static void test_the_marker_is_set_for_the_devices_first_use_and_cleared_by_its_first_frame(dd_test* t)
{
	pt_fixture f;
	if (!begin_allowed(t, &f))
	{
		return;
	}
	DD_EXPECT(t, !sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
	if (sdl_gpu_usable())
	{
		DD_EXPECT(t, sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
		DD_EXPECT(t, open_drawn(t, &f, PT_MAIN, size_of(300, 200)));
		DD_EXPECT(t, !sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
		DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	}
	else
	{
		/* No device: nothing is left for a later crash to be blamed on. */
		DD_EXPECT(t, !sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
	}
	end_allowed(&f);
}

/* A device lost sets the marker, which a clean end does not clear; the next start finds it and draws on the CPU, and
   its clean end clears it. */
static void test_a_lost_device_makes_the_next_start_a_recovery_session(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("SdlGuardLoss", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	sdl_test_gpu_allow(true, true);
	const pt_guard_run first = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, lose_the_device);
	DD_EXPECT_OK(t, first.begun);
	DD_EXPECT(t, !first.marker_at_start && !first.marker_after_frames);
	if (first.gpu)
	{
		DD_EXPECT(t, first.marker_after_hook);
		DD_EXPECT(t, pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
		const pt_guard_run second = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, NULL);
		DD_EXPECT(t, second.suppressed);
		DD_EXPECT(t, !second.gpu && !second.gpu_capable);
		DD_EXPECT(t, pt_log_says(files.log, "pf_guard_begin", PT_RECOVERY_LINE));
		DD_EXPECT(t, !pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
	}
	else
	{
		DD_EXPECT(t, !pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
	}
	sdl_test_gpu_allow(false, false);
	pt_app_files_remove(&files);
}

static const dd_test_case cases[] = {
	{"picture", test_the_device_shows_the_cpus_picture},
	{"resize", test_a_resize_makes_a_new_texture},
	{"two_windows", test_windows_share_the_device},
	{"software_choice", test_the_software_choice_is_kept},
	{"software_device", test_a_software_device_is_not_used},
	{"device_lost", test_a_lost_device_goes_to_the_cpu},
	{"failure", test_a_failure_loses_the_device_only_where_sdl_says_so},
	{"log", test_the_log_says_what_draws},
	{"guard_marker", test_the_marker_is_set_for_the_devices_first_use_and_cleared_by_its_first_frame},
	{"guard_recovery", test_a_lost_device_makes_the_next_start_a_recovery_session},
};

const dd_test_suite pt_backend_gpu_suite = {"platform_sdl_gpu", cases, sizeof cases / sizeof cases[0]};
