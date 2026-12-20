// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the GPU's crash guard (pf_guard.c), whatever the backend: a start that finds the marker a crashed run left
// draws on the CPU for that run alone and says why, and its clean end clears it; a crash while decoding is never taken
// for the GPU's; a run that asks for the CPU clears what a crash left; an agent session neither reads nor writes the
// marker; and a GPU that is armed and not used clears what it set, where one that failed keeps it. The runs are of
// named applications, whose settings and logs are files, read between runs as the next start reads them. The helpers
// the backends' GPU suites use for the losses only they can make are here too (platform_tests.h).

#include "platform_tests.h"

#include "pf_internal.h"

#include <string.h>

/* ---- The helpers ------------------------------------------------------------------------------------------------ */

/* The application's store, opened again as its next start opens it: a block of the test's own, and the stem it is named
   by. */
static uint64_t store_block[8192];
static uint8_t store_stem[PF_NAME_MAX + 1];

static sys_settings* open_store(dd_string name)
{
	sys_app app;
	memset(&app, 0, sizeof app);
	app.name = name;
	if (sys_app_stem(name, dd_slice_u8_make(store_stem, sizeof store_stem), &app.stem) != DD_OK)
	{
		return NULL;
	}
	sys_settings_config config;
	memset(&config, 0, sizeof config);
	config.max_entries = 64;
	config.max_bytes = 16 * 1024;
	config.alloc = sys_heap_allocator();
	if (sys_settings_size(&config) > sizeof store_block)
	{
		return NULL;
	}
	sys_settings* settings = NULL;
	if (sys_settings_open_app(dd_slice_u8_make((uint8_t*)store_block, sizeof store_block), &config, &app, &settings,
	                          NULL) != DD_OK)
	{
		return NULL;
	}
	return settings;
}

bool pt_guard_stored(dd_string name, sys_crash_guard guard)
{
	const sys_settings* settings = open_store(name);
	return settings != NULL && sys_guard_read(settings, guard);
}

void pt_guard_leave(dd_string name, sys_crash_guard guard, bool on)
{
	sys_settings* settings = open_store(name);
	if (settings != NULL)
	{
		(void)sys_guard_set(settings, guard, on);
	}
}

bool pt_log_says(const char* path, const char* context, const char* message)
{
	static uint8_t text[256 * 1024];
	const dd_view_u8 bytes = pt_file_read(dd_string_cstr(path), dd_slice_u8_make(text, sizeof text));
	return pt_log_lines(bytes, context, message) != 0;
}

bool pt_gpu_there(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (pt_begin(&f, NULL) != DD_OK)
	{
		return false;
	}
	const bool there = (pf_capabilities() & PF_CAP_GPU) != 0;
	(void)pt_end(&f);
	return there;
}

static bool marker_now(void)
{
	const sys_settings* settings = pf_settings();
	return settings != NULL && sys_guard_read(settings, SYS_GUARD_GPU_RENDER);
}

pt_guard_run pt_guard_run_named(dd_test* t, dd_string name, pt_app_files* files, uint32_t render, pt_guard_hook* hook)
{
	pt_guard_run r;
	memset(&r, 0, sizeof r);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = name;
	config.render = render;
	r.begun = pt_begin(&f, &config);
	if (r.begun != DD_OK)
	{
		return r;
	}
	pt_app_files_note(files);
	r.suppressed = sys_guard_suppressed(SYS_GUARD_GPU_RENDER);
	r.marker_at_start = marker_now();
	ld_size size;
	size.width = 300;
	size.height = 200;
	(void)pt_open(&f, PT_MAIN, PF_WINDOW_DRAWN_CAPTION, size);
	pt_settle(&f);
	pf_window_info info;
	memset(&info, 0, sizeof info);
	(void)pf_window_get(PT_MAIN, &info);
	r.gpu = info.gpu;
	r.gpu_capable = (pf_capabilities() & PF_CAP_GPU) != 0;
	r.marker_after_frames = marker_now();
	if (hook != NULL)
	{
		hook(&f, &r);
	}
	(void)pf_window_close(PT_MAIN);
	(void)pt_end(&f);
	return r;
}

/* ---- The guard -------------------------------------------------------------------------------------------------- */

static void test_a_start_that_finds_the_marker_draws_on_the_cpu(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("GuardLeft", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, true);
	const pt_guard_run run = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, NULL);
	DD_EXPECT_OK(t, run.begun);
	DD_EXPECT(t, run.suppressed);
	DD_EXPECT(t, !run.gpu);
	DD_EXPECT(t, !run.gpu_capable);
	/* The marker stays while the run goes: if it crashes too, the next start finds it. */
	DD_EXPECT(t, run.marker_at_start && run.marker_after_frames);
	DD_EXPECT(t, pt_log_says(files.log, "pf_guard_begin", PT_RECOVERY_LINE));
	/* A clean end clears it, and gives the GPU back. */
	DD_EXPECT(t, !pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
	DD_EXPECT(t, !sys_guard_suppressed(SYS_GUARD_GPU_RENDER));
	pt_app_files_remove(&files);
}

/* The narrowest attribution: a crash while decoding video is the decoder's, which the application reads for itself. */
static void test_a_crash_in_decoding_is_never_the_gpus(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("GuardDecode", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, true);
	pt_guard_leave(name, SYS_GUARD_HW_VIDEO_DECODE, true);
	const bool gpu = pt_gpu_there(t);
	const pt_guard_run run = pt_guard_run_named(t, name, &files, PF_RENDER_AUTO, NULL);
	DD_EXPECT_OK(t, run.begun);
	DD_EXPECT(t, !run.suppressed);
	DD_EXPECT(t, run.gpu == gpu);
	DD_EXPECT(t, !pt_log_says(files.log, "pf_guard_begin", PT_RECOVERY_LINE));
	DD_EXPECT(t, !run.marker_at_start);
	DD_EXPECT(t, pt_guard_stored(name, SYS_GUARD_HW_VIDEO_DECODE));
	pt_guard_leave(name, SYS_GUARD_HW_VIDEO_DECODE, false);
	pt_app_files_remove(&files);
}

static void test_a_run_that_asks_for_the_cpu_clears_what_a_crash_left(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("GuardSoft", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, true);
	const pt_guard_run run = pt_guard_run_named(t, name, &files, PF_RENDER_SOFTWARE, NULL);
	DD_EXPECT_OK(t, run.begun);
	/* The application chose the CPU: nothing is set aside, and no recovery is said. */
	DD_EXPECT(t, !run.suppressed);
	DD_EXPECT(t, !run.gpu);
	DD_EXPECT(t, !pt_log_says(files.log, "pf_guard_begin", PT_RECOVERY_LINE));
	DD_EXPECT(t, run.marker_at_start && run.marker_after_frames);
	/* A clean end clears it, so the next start that wants the GPU has it. */
	DD_EXPECT(t, !pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
	pt_app_files_remove(&files);
}

/* An agent session is no start of the user's: it neither takes what a crashed run left for its own nor leaves anything
   the user's next start would find. */
static void test_an_agent_session_leaves_the_marker_alone(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("GuardSession", dd_slice_u8_make(name_storage, sizeof name_storage));
	static pt_app_files files;
	pt_app_files_init(&files, name);
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, true);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = name;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		pt_app_files_remove(&files);
		return;
	}
	pt_app_files_note(&files);
	/* The run began as the user's, and found the marker: this is what the same start is for a session. */
	pf_guard_end(false);
	DD_EXPECT_EQ_U64(t, PF_RENDER_AUTO, pf_guard_begin(PF_RENDER_AUTO, true));
	DD_EXPECT(t, !sys_guard_suppressed(SYS_GUARD_GPU_RENDER));
	pf_core_gpu_arm();
	pf_core_gpu_confirm();
	/* What its use of the GPU clears is not what the user's next start reads... */
	DD_EXPECT(t, pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
	pt_guard_leave(name, SYS_GUARD_GPU_RENDER, false);
	pf_guard_end(false);
	(void)pf_guard_begin(PF_RENDER_AUTO, true);
	pf_core_gpu_arm();
	/* ...nor does it set one. */
	DD_EXPECT(t, !pt_guard_stored(name, SYS_GUARD_GPU_RENDER));
	pf_guard_end(false);
	(void)pt_end(&f);
	pt_app_files_remove(&files);
}

/* The device that cannot be made, and the swap chain that cannot: nothing faulted, so the marker set for them is not
   left to be blamed for what a later run does. A guard that failed keeps its marker, whatever else is said of it. */
static void test_a_gpu_that_is_not_used_clears_the_marker_it_set(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	/* Whatever the backend did with the GPU at its start is put aside: the guard begins again for the test. */
	pf_guard_end(false);
	(void)pf_guard_begin(PF_RENDER_AUTO, false);
	(void)sys_guard_set(pf_settings(), SYS_GUARD_GPU_RENDER, false);
	DD_EXPECT(t, !marker_now());
	pf_core_gpu_arm();
	DD_EXPECT(t, marker_now());
	pf_core_gpu_arm();
	pf_core_gpu_release();
	/* Released: cleared, once however often it was armed. */
	DD_EXPECT(t, !marker_now());
	pf_core_gpu_release();
	DD_EXPECT(t, !marker_now());
	pf_core_gpu_fail();
	DD_EXPECT(t, marker_now());
	pf_core_gpu_release();
	DD_EXPECT(t, marker_now());
	pf_core_gpu_confirm();
	DD_EXPECT(t, marker_now());
	pf_guard_end(false);
	(void)pt_end(&f);
}

static const dd_test_case cases[] = {
	{"left_set", test_a_start_that_finds_the_marker_draws_on_the_cpu},
	{"decode", test_a_crash_in_decoding_is_never_the_gpus},
	{"software", test_a_run_that_asks_for_the_cpu_clears_what_a_crash_left},
	{"session", test_an_agent_session_leaves_the_marker_alone},
	{"release", test_a_gpu_that_is_not_used_clears_the_marker_it_set},
};

const dd_test_suite pt_guard_suite = {"platform_guard", cases, sizeof cases / sizeof cases[0]};
