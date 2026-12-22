// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the loop's suite: a run's beginning, passes and end, pf_run's exit code, the last window ending a run, the
// fixed step and its rate, what the system reports, the idle clock, the capabilities against the services, and the
// application's log, settings and data folder in each place the configuration names.

#include "platform_tests.h"

#include "pf_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static uint8_t file_storage[1u << 20];
static uint8_t other_storage[1u << 20];

static dd_view_u8 read_file(const char* path)
{
	return pt_file_read(dd_string_cstr(path), dd_slice_u8_make(file_storage, sizeof file_storage));
}

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static dd_string leaf_of(dd_string path)
{
	size_t at = path.len;
	while (at > 0 && path.p[at - 1] != '/' && path.p[at - 1] != '\\')
	{
		--at;
	}
	return dd_string_make(path.p + at, path.len - at);
}

/* Whether a is b in lower case. */
static bool is_lower_of(dd_string a, const char* b)
{
	const size_t n = strlen(b);
	if (a.len != n)
	{
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		const char c = b[i] >= 'A' && b[i] <= 'Z' ? (char)(b[i] - 'A' + 'a') : b[i];
		if ((char)a.p[i] != c)
		{
			return false;
		}
	}
	return true;
}

/* ---- The run ---------------------------------------------------------------------------------------------------- */

static void test_begin_pump_end(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	static const dd_string args[] = {DD_STR("prog.exe"), DD_STR("--flag")};
	pf_config config = pt_config(&f);
	config.args.p = args;
	config.args.len = 2;
	DD_EXPECT(t, !pf_is_running());
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	DD_EXPECT(t, pf_is_running());
	DD_EXPECT(t, pf_is_ui_thread());
	DD_EXPECT(t, pf_log() != NULL);
	DD_EXPECT(t, pf_allocator() != NULL && pf_allocator()->ctx == f.locked.alloc.ctx);
	DD_EXPECT_EQ_U64(t, 1, f.starts);
	DD_EXPECT_EQ_U64(t, 2, f.started.args.len);
	if (f.started.args.len == 2)
	{
		DD_EXPECT_STR(t, "prog.exe", f.started.args.p[0]);
		DD_EXPECT_STR(t, "--flag", f.started.args.p[1]);
	}
	DD_EXPECT(t, !f.started.agent);
	DD_EXPECT_STATUS(t, DD_EXISTS, pf_begin(&config, &f.app));
	DD_EXPECT(t, pf_pump(0));
	pf_quit(3);
	DD_EXPECT(t, !pf_pump(0));
	DD_EXPECT_EQ_I64(t, 3, pt_end(&f));
	DD_EXPECT_EQ_U64(t, 1, f.stops);
	DD_EXPECT(t, !pf_is_running());
	DD_EXPECT(t, pf_log() == NULL);
	DD_EXPECT(t, pf_allocator() == NULL);
}

static void test_renderer_switches(dd_test* t)
{
	static const struct
	{
		pf_render setting;
		pf_render expected;
		dd_string args[6];
		size_t count;
		dd_string kept[4];
		size_t kept_count;
	} cases[] = {
		{PF_RENDER_SOFTWARE_DEFAULT, PF_RENDER_SOFTWARE, {DD_STR("app")}, 1, {DD_STR("app")}, 1},
		{PF_RENDER_SOFTWARE_DEFAULT,
	     PF_RENDER_AUTO,
	     {DD_STR("app"), DD_STR("-gpu"), DD_STR("a file")},
	     3,
	     {DD_STR("app"), DD_STR("a file")},
	     2},
		{PF_RENDER_SOFTWARE_DEFAULT,
	     PF_RENDER_SOFTWARE,
	     {DD_STR("app"), DD_STR("--gpu"), DD_STR("file"), DD_STR("-cpu"), DD_STR("--"), DD_STR("-gpu")},
	     6,
	     {DD_STR("app"), DD_STR("file"), DD_STR("--"), DD_STR("-gpu")},
	     4},
		{PF_RENDER_AUTO, PF_RENDER_AUTO, {DD_STR("app"), DD_STR("-cpu")}, 2, {DD_STR("app"), DD_STR("-cpu")}, 2},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.render = (uint32_t)cases[i].setting;
		config.args = dd_view_string_make(cases[i].args, cases[i].count);
		if (DD_EXPECT_OK(t, pt_begin(&f, &config)))
		{
			DD_EXPECT_EQ_U64(t, (uint32_t)cases[i].expected, pf.config.render);
			if (DD_EXPECT_EQ_U64(t, cases[i].kept_count, f.started.args.len))
			{
				for (size_t j = 0; j < f.started.args.len; ++j)
				{
					DD_EXPECT(t, dd_string_eq(cases[i].kept[j], f.started.args.p[j]));
				}
			}
			(void)pt_end(&f);
		}
	}
}

static dd_status start_fails(pt_fixture* f, const pf_start* start)
{
	(void)f;
	(void)start;
	return DD_NO_MEMORY;
}

static void test_start_failure(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	f.on_start = start_fails;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, pt_begin(&f, NULL));
	DD_EXPECT(t, !pf_is_running());
	/* A start that fails is stopped, as any start is, so it can let go of what it made before it failed. */
	DD_EXPECT_EQ_U64(t, 1, f.stops);
	f.on_start = NULL;
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT(t, pf_is_running());
	(void)pt_end(&f);
}

static void test_no_allocator(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config;
	memset(&config, 0, sizeof config);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_begin(&config, &f.app));
	DD_EXPECT(t, !pf_is_running());
	DD_EXPECT_EQ_U64(t, 0, f.starts);
	/* A step rate past a billion a second is refused before anything is made. */
	config = pt_config(&f);
	config.steps_per_second = 2000000000u;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_begin(&config, &f.app));
	DD_EXPECT(t, !pf_is_running());
	DD_EXPECT_EQ_U64(t, 0, f.starts);
}

static void test_misuse(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.size = size_of(320, 200);
	desc.flags = PF_WINDOW_OFFSCREEN;
	/* Outside a run nothing is there to ask. */
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_open(PT_MAIN, &desc));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_post(&f.views[0].view, 1, 0, dd_view_u8_make(NULL, 0)));
	DD_EXPECT(t, !pf_window_exists(PT_MAIN));
	DD_EXPECT(t, pf_window_ui(PT_MAIN) == NULL);

	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_window_open(PF_NO_WINDOW, &desc));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	DD_EXPECT_STATUS(t, DD_EXISTS, pf_window_open(PT_MAIN, &desc));
	/* A dialog's owner must be open. */
	pf_window_desc dialog = desc;
	dialog.kind = PF_WINDOW_DIALOG;
	dialog.owner = 99;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_open(2, &dialog));
	dialog.kind = PF_WINDOW_KIND_COUNT;
	dialog.owner = PT_MAIN;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_window_open(2, &dialog));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_post(NULL, 1, 0, dd_view_u8_make(NULL, 0)));
	uint8_t big[PF_POST_PAYLOAD + 1];
	memset(big, 7, sizeof big);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 pf_post(&pt_view_of(&f, PT_MAIN)->view, 1, 0, dd_view_u8_make(big, sizeof big)));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_close(99));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_command(99, PF_CMD_SHOW));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_set_title(99, dd_string_cstr("none")));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* pf_run: start opens a window whose view runs a timer; the timer's third tick quits with 7. */
static dd_status start_with_a_window(pt_fixture* f, const pf_start* start)
{
	(void)start;
	ld_size size = size_of(200, 120);
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.size = size;
	desc.min_size = size;
	return pt_open_desc(f, PT_MAIN, &desc);
}

static uint32_t quit_on_the_third_tick(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e,
                                       ui_reply* reply)
{
	(void)f;
	(void)window;
	(void)reply;
	if (e->type == UI_EV_OPENED)
	{
		(void)ui_view_timer(view, 9, 40);
	}
	if (e->type == UI_EV_TIMER && e->id == 9 && e->in.value >= 3)
	{
		pf_quit(7);
	}
	return UI_DEFAULT;
}

static void test_run_returns_the_exit_code(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	f.on_start = start_with_a_window;
	f.on_event = quit_on_the_third_tick;
	pf_config config = pt_config(&f);
	const int code = pf_run(&config, &f.app);
	DD_EXPECT_EQ_I64(t, 7, code);
	DD_EXPECT_EQ_U64(t, 1, f.stops);
	DD_EXPECT(t, pt_count(&f, UI_EV_TIMER) >= 3);
	DD_EXPECT(t, !pf_is_running());
}

static dd_status start_fails_io(pt_fixture* f, const pf_start* start)
{
	(void)f;
	(void)start;
	return DD_IO;
}

static void test_run_start_failure_is_one(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	f.on_start = start_fails_io;
	pf_config config = pt_config(&f);
	DD_EXPECT_EQ_I64(t, 1, pf_run(&config, &f.app));
	DD_EXPECT(t, !pf_is_running());
}

static void test_first_window(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	pf_window_info info;
	DD_EXPECT_OK(t, pf_window_get(PT_MAIN, &info));
	DD_EXPECT(t, info.frames >= 1);
	DD_EXPECT(t, info.size.width > 0 && info.size.height > 0);
	DD_EXPECT(t, info.scale >= 1.0);
	DD_EXPECT(t, info.visible);
	DD_EXPECT(t, (info.flags & PF_WINDOW_HIDDEN) == 0);
	DD_EXPECT(t, !ld_rect_is_empty(info.damage));
	DD_EXPECT(t, pf_window_ui(PT_MAIN) != NULL);
	DD_EXPECT(t, pf_window_native(PT_MAIN) != NULL);
	/* The view was shown and drawn: it heard its opening, and its canvas painted. */
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_OPENED));
	DD_EXPECT(t, f.paints >= 1);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	pt_pump_for(&f, 10);
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_CLOSED));
	(void)pt_end(&f);
}

static bool window_gone(pt_fixture* f, void* ctx)
{
	(void)f;
	return !pf_window_exists(*(const uint64_t*)ctx);
}

static bool view_closed(pt_fixture* f, void* ctx)
{
	(void)ctx;
	return pt_count(f, UI_EV_CLOSED) != 0;
}

static void test_last_window_ends_the_run(dd_test* t)
{
	{
		pt_fixture f;
		pt_init(&f, t);
		DD_EXPECT_OK(t, pt_begin(&f, NULL));
		DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(240, 160)));
		DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
		bool going = true;
		for (int i = 0; i < 100 && going; ++i)
		{
			going = pf_pump(10);
		}
		DD_EXPECT(t, !going);
		(void)pt_end(&f);
	}
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.keep_running = true;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(240, 160)));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	uint64_t key = PT_MAIN;
	DD_EXPECT(t, pt_pump_until(&f, window_gone, &key, PT_PATIENCE_MS));
	pt_pump_for(&f, 60);
	DD_EXPECT(t, pf_pump(0));
	pf_quit(0);
	DD_EXPECT(t, !pf_pump(0));
	(void)pt_end(&f);
}

/* The system's close box asks the window's views whether it may close: a view that says no keeps it open. */
static void test_close_request_asks_the_views(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	f.may_close = false;
	pt_os_close_request(PT_MAIN);
	pt_pump_for(&f, 30);
	DD_EXPECT(t, pt_count(&f, UI_Q_CLOSE) >= 1);
	DD_EXPECT(t, pf_window_exists(PT_MAIN));
	f.may_close = true;
	pt_os_close_request(PT_MAIN);
	/* The window is the application's no longer once the close is agreed; its views hear it as the pass ends. */
	DD_EXPECT(t, pt_pump_until(&f, view_closed, NULL, PT_PATIENCE_MS));
	DD_EXPECT(t, !pf_window_exists(PT_MAIN));
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_CLOSED));
	(void)pt_end(&f);
}

/* ---- The fixed step --------------------------------------------------------------------------------------------- */

static bool ten_steps(pt_fixture* f, void* ctx)
{
	(void)ctx;
	return f->steps >= 10;
}

static void test_steps_at_a_fixed_rate(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.steps_per_second = 100;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	const uint64_t start = sys_monotonic_ns();
	DD_EXPECT(t, pt_pump_until(&f, ten_steps, NULL, PT_PATIENCE_MS));
	const double seconds = (double)(sys_monotonic_ns() - start) / 1e9;
	/* Ten steps at a hundred a second take a tenth of a second at the least: none comes early. */
	DD_EXPECT(t, seconds >= 0.085);
	/* A stall is dropped, not caught up: after half a second asleep, one pass runs at most five. */
	const uint32_t before = f.steps;
	sys_sleep_ms(500);
	(void)pf_pump(0);
	const uint32_t burst = f.steps - before;
	DD_EXPECT(t, burst >= 1 && burst <= 5);
	pt_pump_for(&f, 50);
	DD_EXPECT(t, f.steps - before <= 15);
	(void)pt_end(&f);
}

static bool steps_reach(pt_fixture* f, void* ctx)
{
	return f->steps >= *(const uint32_t*)ctx;
}

static void stop_at_the_tenth(pt_fixture* f)
{
	if (f->steps == 10)
	{
		(void)pf_step_rate(0);
	}
}

static void test_the_step_rate_changes_while_it_runs(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.steps_per_second = 100;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_step_rate(-1.0));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_step_rate((double)NAN));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_step_rate((double)INFINITY));
	DD_EXPECT_OK(t, pf_step_rate(20.0));
	uint32_t target = f.steps + 4;
	uint64_t start = sys_monotonic_ns();
	DD_EXPECT(t, pt_pump_until(&f, steps_reach, &target, PT_PATIENCE_MS));
	DD_EXPECT(t, (sys_monotonic_ns() - start) / 1000000u >= 150);
	/* A rate that is not whole. */
	DD_EXPECT_OK(t, pf_step_rate(12.5));
	target = f.steps + 3;
	start = sys_monotonic_ns();
	DD_EXPECT(t, pt_pump_until(&f, steps_reach, &target, PT_PATIENCE_MS));
	DD_EXPECT(t, (sys_monotonic_ns() - start) / 1000000u >= 160);
	/* Zero stops them; a rate again starts them with no burst for the time stopped. */
	DD_EXPECT_OK(t, pf_step_rate(0));
	const uint32_t stopped = f.steps;
	pt_pump_for(&f, 120);
	DD_EXPECT_EQ_U64(t, stopped, f.steps);
	DD_EXPECT_OK(t, pf_step_rate(2.0));
	(void)pf_pump(0);
	DD_EXPECT(t, f.steps - stopped <= 1);
	/* A step may change the rate: stopped from the tenth, it is the last. */
	DD_EXPECT_OK(t, pf_step_rate(100.0));
	f.steps = 0;
	f.on_step = stop_at_the_tenth;
	target = 10;
	DD_EXPECT(t, pt_pump_until(&f, steps_reach, &target, PT_PATIENCE_MS));
	pt_pump_for(&f, 60);
	DD_EXPECT_EQ_U64(t, 10, f.steps);
	(void)pt_end(&f);
}

static void end_on_the_third_step(pt_fixture* f)
{
	if (f->steps == 3)
	{
		(void)pf_end();
	}
}

/* pf_end from a step only asks the run to end: the step's pass finishes with the run whole, and pf_end after the loop
   ends it. */
static void test_an_end_inside_a_pass_is_deferred(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.steps_per_second = 200;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	f.steps = 0;
	f.on_step = end_on_the_third_step;
	bool going = true;
	const uint64_t start = sys_monotonic_ns();
	while (going && (sys_monotonic_ns() - start) / 1000000u < PT_PATIENCE_MS)
	{
		going = pf_pump(10);
	}
	DD_EXPECT(t, !going);
	DD_EXPECT(t, pf_is_running());
	DD_EXPECT(t, pf_window_exists(PT_MAIN));
	DD_EXPECT_EQ_U64(t, 0, f.stops);
	(void)pt_end(&f);
	DD_EXPECT(t, !pf_is_running());
	DD_EXPECT_EQ_U64(t, 1, f.stops);
}

/* ---- What the system says --------------------------------------------------------------------------------------- */

static void test_system_reports(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	pf_monitor monitors[16];
	pf_monitor_slice slice;
	slice.p = monitors;
	slice.len = 16;
	size_t count = 0;
	DD_EXPECT_OK(t, pf_monitors(slice, &count));
	DD_EXPECT(t, count >= 1);
	if (count >= 1)
	{
		DD_EXPECT(t, monitors[0].primary);
		DD_EXPECT(t, !ld_rect_is_empty(monitors[0].bounds));
		DD_EXPECT(t, monitors[0].work.right - monitors[0].work.left > 0);
		DD_EXPECT(t, monitors[0].scale >= 1.0);
		DD_EXPECT(t, monitors[0].refresh_hz >= 24);
		DD_EXPECT(t, monitors[0].id[0] != '\0');
	}
	pf_monitor one;
	slice.p = &one;
	slice.len = 0;
	size_t again = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, pf_monitors(slice, &again));
	DD_EXPECT_EQ_U64(t, count, again);
	DD_EXPECT(t, pf_display_hz(PF_NO_WINDOW) >= 24);
	/* A window's rate is its screen's; one not open is the primary's. */
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	DD_EXPECT(t, pf_display_hz(PT_MAIN) >= 24);
	DD_EXPECT_EQ_U64(t, pf_display_hz(PF_NO_WINDOW), pf_display_hz(99));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	const pf_appearance appearance = pf_system_appearance();
	(void)appearance;
	DD_EXPECT_EQ_U64(t, 0xFF000000u, pf_system_color_value(PF_COLOR_WINDOW) & 0xFF000000u);
	DD_EXPECT_EQ_U64(t, 0, pf_system_color_value((pf_system_color)99));
	DD_EXPECT(t, pf_caret_blink_ms() < 100000);
	(void)pt_end(&f);
}

static void test_idle_seconds(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT(t, pf_idle_seconds() < 1.0);
	sys_sleep_ms(60);
	DD_EXPECT(t, pf_idle_seconds() >= 0.05);
	pf_note_input();
	DD_EXPECT(t, pf_idle_seconds() < 0.05);
	(void)pt_end(&f);
}

static void heard_system(void* ctx, pf_system_event event)
{
	uint32_t* seen = (uint32_t*)ctx;
	*seen |= 1u << (uint32_t)event;
}

/* What the session reports reaches the run's listener, between passes, one at a time. */
static void test_the_system_is_listened_to(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	uint32_t seen = 0;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_system_listen(heard_system, &seen));
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pf_system_listen(heard_system, &seen));
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_SYSTEM;
	e.value = PF_SYS_SCREEN_LOCKED;
	(void)pf_core_event(NULL, &e);
	pt_pump_for(&f, 20);
	DD_EXPECT(t, (seen & (1u << PF_SYS_SCREEN_LOCKED)) != 0);
	DD_EXPECT_OK(t, pf_system_listen(NULL, NULL));
	seen = 0;
	(void)pf_core_event(NULL, &e);
	pt_pump_for(&f, 20);
	DD_EXPECT_EQ_U64(t, 0, seen);
	(void)pt_end(&f);
}

/* What the platform says it can do, against what its services answer. */
static void test_capabilities_and_services(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	const uint32_t caps = pf_capabilities();
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = PF_DIALOG_OPEN;
	dialog.window = PT_MAIN;
	if ((caps & PF_CAP_FILE_DIALOGS) == 0)
	{
		dialog.view = &pt_view_of(&f, PT_MAIN)->view;
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, pf_file_dialog_show(&dialog));
	}
	else
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_file_dialog_show(&dialog));
		dialog.view = &pt_view_of(&f, PT_MAIN)->view;
		dialog.window = 99;
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_file_dialog_show(&dialog));
	}
	pf_spell spell;
	const dd_status spelled = pf_spell_open(dd_string_make(NULL, 0), &spell);
	DD_EXPECT_EQ_U64(t, (caps & PF_CAP_SPELLING) != 0 ? 1u : 0u, spelled == DD_OK ? 1u : 0u);
	pf_audio_device devices[8];
	pf_audio_device_slice list;
	list.p = devices;
	list.len = 8;
	size_t count = 0;
	const dd_status listed = pf_audio_devices(list, &count);
	if ((caps & PF_CAP_AUDIO) == 0)
	{
		DD_EXPECT(t, listed != DD_OK || count == 0);
	}
	if ((caps & PF_CAP_TRAY) == 0)
	{
		pf_tray_desc tray;
		memset(&tray, 0, sizeof tray);
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, pf_tray_set(&tray));
	}
	if ((caps & PF_CAP_DRAG_OUT) == 0)
	{
		pf_clip_data data;
		memset(&data, 0, sizeof data);
		data.text = dd_string_cstr("dragged");
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, pf_drag_start(PT_MAIN, &data, PF_DROP_COPY));
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- The log ---------------------------------------------------------------------------------------------------- */

typedef struct log_start
{
	char path[1024];
	bool existed;
} log_start;

static dd_status start_writes_the_log(pt_fixture* f, const pf_start* start)
{
	(void)start;
	log_start* s = (log_start*)f->user;
	const dd_string path = sys_log_path(pf_log());
	(void)snprintf(s->path, sizeof s->path, "%.*s", (int)path.len, (const char*)path.p);
	s->existed = pt_file_exists(path);
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("test"), dd_string_cstr("written by start"));
	return DD_OK;
}

static void stop_writes_the_log(pt_fixture* f)
{
	(void)f;
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("test"), dd_string_cstr("written by stop"));
}

/* Where the first line of text that is a log line of context and message begins, or SIZE_MAX. */
static size_t line_offset(dd_view_u8 text, const char* context, const char* message)
{
	size_t start = 0;
	for (size_t i = 0; i <= text.len; ++i)
	{
		if (i == text.len || text.p[i] == '\n')
		{
			size_t end = i;
			if (end > start && text.p[end - 1] == '\r')
			{
				--end;
			}
			if (end > start && pt_is_log_line(dd_string_make(text.p + start, end - start), context, message))
			{
				return start;
			}
			start = i + 1;
		}
	}
	return SIZE_MAX;
}

static size_t line_count(dd_view_u8 text)
{
	size_t n = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\n')
		{
			++n;
		}
	}
	return n;
}

static void test_the_log_is_named_from_the_application(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Log", dd_slice_u8_make(name_storage, sizeof name_storage));
	pt_app_files files;
	pt_app_files_init(&files, name);
	log_start s;
	memset(&s, 0, sizeof s);
	pt_fixture f;
	pt_init(&f, t);
	f.user = &s;
	f.on_start = start_writes_the_log;
	f.on_stop = stop_writes_the_log;
	pf_config config = pt_config(&f);
	config.name = name;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	pt_app_files_note(&files);
	DD_EXPECT(t, pf_log() != NULL);
	DD_EXPECT(t, s.existed);
	char expected[160];
	(void)snprintf(expected, sizeof expected, "%.*s.log", (int)name.len, (const char*)name.p);
	DD_EXPECT(t, is_lower_of(leaf_of(dd_string_cstr(s.path)), expected));
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("loop"),
	              dd_string_cstr("a path C:\\Users\\someone\\file.txt"));
	sys_log_write(pf_log(), SYS_LOG_ONCE, dd_string_cstr("once"), dd_string_cstr("said once"));
	sys_log_write(pf_log(), SYS_LOG_ONCE, dd_string_cstr("once"), dd_string_cstr("said once"));
	sys_log_write(pf_log(), SYS_LOG_TRACE, dd_string_cstr("trace"), dd_string_cstr("never in the file"));
	(void)pt_end(&f);
	DD_EXPECT(t, pf_log() == NULL);
	const dd_view_u8 text = read_file(s.path);
	const size_t start_at = line_offset(text, "test", "written by start");
	const size_t loop_at = line_offset(text, "loop", "a path C:\\Users\\%user%\\file.txt");
	const size_t once_at = line_offset(text, "once", "said once");
	const size_t stop_at = line_offset(text, "test", "written by stop");
	DD_EXPECT(t, start_at != SIZE_MAX);
	DD_EXPECT(t, loop_at != SIZE_MAX && loop_at > start_at);
	DD_EXPECT(t, once_at != SIZE_MAX && once_at > loop_at);
	DD_EXPECT(t, stop_at != SIZE_MAX && stop_at > once_at);
	DD_EXPECT_EQ_U64(t, 1, pt_log_lines(text, "once", "said once"));
	DD_EXPECT(t, !pt_bytes_hold(text, "never in the file"));
	pt_app_files_remove(&files);
}

/* A run of an application of name that writes line to its log; where the log was, into path. */
static void run_that_logs(dd_test* t, dd_string name, const char* line, pt_app_files* files)
{
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = name;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	pt_app_files_note(files);
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("test"), dd_string_cstr(line));
	(void)pt_end(&f);
}

static void test_the_last_runs_log_is_kept_as_the_previous(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Rotate", dd_slice_u8_make(name_storage, sizeof name_storage));
	pt_app_files files;
	pt_app_files_init(&files, name);
	run_that_logs(t, name, "the first run", &files);
	DD_EXPECT(t, files.log[0] != '\0');
	DD_EXPECT(t, pt_bytes_hold(read_file(files.log), "the first run"));
	DD_EXPECT(t, !pt_file_exists(dd_string_cstr(files.previous)));
	run_that_logs(t, name, "the second run", &files);
	dd_view_u8 current = read_file(files.log);
	DD_EXPECT(t, pt_bytes_hold(current, "the second run") && !pt_bytes_hold(current, "the first run"));
	dd_view_u8 previous = pt_file_read(dd_string_cstr(files.previous),
	                                   dd_slice_u8_make(other_storage, sizeof other_storage));
	DD_EXPECT(t, pt_bytes_hold(previous, "the first run") && !pt_bytes_hold(previous, "the second run"));
	run_that_logs(t, name, "the third run", &files);
	current = read_file(files.log);
	previous = pt_file_read(dd_string_cstr(files.previous), dd_slice_u8_make(other_storage, sizeof other_storage));
	DD_EXPECT(t, pt_bytes_hold(current, "the third run") && pt_bytes_hold(previous, "the second run"));
	DD_EXPECT(t, !pt_bytes_hold(previous, "the first run"));
	pt_app_files_remove(&files);
}

static void test_an_application_with_no_name_has_no_log_file(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT(t, pf_log() != NULL);
	DD_EXPECT_EQ_U64(t, 0, sys_log_path(pf_log()).len);
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("test"), dd_string_cstr("kept by nothing"));
	(void)pt_end(&f);
	DD_EXPECT(t, pf_log() == NULL);
}

static void test_a_name_too_long_to_name_files_is_refused(dd_test* t)
{
	uint8_t stem_storage[64];
	const dd_string stem = pt_unique_name("Long", dd_slice_u8_make(stem_storage, sizeof stem_storage));
	char longest[PF_NAME_MAX + 2];
	memset(longest, 'x', sizeof longest);
	memcpy(longest, stem.p, stem.len);
	longest[PF_NAME_MAX + 1] = '\0';
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = dd_string_make((const uint8_t*)longest, PF_NAME_MAX + 1);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pt_begin(&f, &config));
		DD_EXPECT(t, !pf_is_running());
		DD_EXPECT(t, pf_log() == NULL);
	}
	longest[PF_NAME_MAX] = '\0';
	const dd_string name = dd_string_make((const uint8_t*)longest, PF_NAME_MAX);
	pt_app_files files;
	pt_app_files_init(&files, name);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = name;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	pt_app_files_note(&files);
	/* Where the system lets a file have so long a name, that is the log's. */
	if (files.log[0] != '\0')
	{
		char expected[PF_NAME_MAX + 8];
		(void)snprintf(expected, sizeof expected, "%s.log", longest);
		DD_EXPECT(t, is_lower_of(leaf_of(dd_string_cstr(files.log)), expected));
	}
	(void)pt_end(&f);
	pt_app_files_remove(&files);
}

typedef struct log_worker
{
	uint32_t index;
	sys_thread thread;
} log_worker;

static void write_a_hundred(void* ctx)
{
	const log_worker* w = (const log_worker*)ctx;
	for (uint32_t i = 0; i < 100; ++i)
	{
		char line[64];
		(void)snprintf(line, sizeof line, "thread %u line %u", (unsigned)w->index, (unsigned)i);
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("worker"), dd_string_cstr(line));
	}
}

static void test_the_log_is_written_from_any_thread(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Threads", dd_slice_u8_make(name_storage, sizeof name_storage));
	pt_app_files files;
	pt_app_files_init(&files, name);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = name;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	pt_app_files_note(&files);
	log_worker workers[4];
	for (uint32_t i = 0; i < 4; ++i)
	{
		memset(&workers[i], 0, sizeof workers[i]);
		workers[i].index = i;
		DD_EXPECT_OK(t, sys_thread_start(&workers[i].thread, write_a_hundred, &workers[i], NULL));
	}
	pt_pump_for(&f, 30);
	for (uint32_t i = 0; i < 4; ++i)
	{
		sys_thread_join(&workers[i].thread);
	}
	(void)pt_end(&f);
	const dd_view_u8 text = read_file(files.log);
	size_t found = 0;
	for (uint32_t w = 0; w < 4; ++w)
	{
		for (uint32_t i = 0; i < 100; ++i)
		{
			char line[64];
			(void)snprintf(line, sizeof line, "thread %u line %u", (unsigned)w, (unsigned)i);
			found += pt_log_lines(text, "worker", line) != 0 ? 1u : 0u;
		}
	}
	DD_EXPECT_EQ_U64(t, 400, found);
	DD_EXPECT_EQ_U64(t, 400, line_count(text));
	pt_app_files_remove(&files);
}

/* ---- The settings and the data folder --------------------------------------------------------------------------- */

static const dd_string section = DD_STR("platform test");

/* The text the run's settings hold under name, written into storage, or "(none)". */
static dd_string setting_text(const char* name, dd_slice_u8 storage)
{
	dd_string value;
	if (sys_settings_get_text(pf_settings(), section, dd_string_cstr(name), storage, &value, NULL) != DD_OK)
	{
		return dd_string_cstr("(none)");
	}
	return value;
}

static void ask_for_the_settings(void* ctx)
{
	*(sys_settings**)ctx = pf_settings();
}

static void test_the_settings_are_the_applications_own(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Settings", dd_slice_u8_make(name_storage, sizeof name_storage));
	pt_app_files files;
	pt_app_files_init(&files, name);
	uint8_t storage[64];
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		pt_app_files_note(&files);
		sys_settings* settings = pf_settings();
		DD_EXPECT(t, settings != NULL);
		DD_EXPECT(t, pf_settings() == settings);
		sys_settings* from_a_thread = NULL;
		sys_thread thread;
		memset(&thread, 0, sizeof thread);
		DD_EXPECT_OK(t, sys_thread_start(&thread, ask_for_the_settings, &from_a_thread, NULL));
		sys_thread_join(&thread);
		DD_EXPECT(t, from_a_thread == settings);
		DD_EXPECT(t, sys_settings_set_text(settings, section, dd_string_cstr("greeting"), dd_string_cstr("hello")));
		DD_EXPECT(t, sys_settings_set_u32(settings, section, dd_string_cstr("count"), 42));
		(void)pt_end(&f);
		DD_EXPECT(t, pf_settings() == NULL);
	}
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		DD_EXPECT_STR(t, "hello", setting_text("greeting", dd_slice_u8_make(storage, sizeof storage)));
		uint32_t count = 0;
		DD_EXPECT(t, sys_settings_get_u32(pf_settings(), section, dd_string_cstr("count"), &count) && count == 42);
		(void)pt_end(&f);
	}
	{
		uint8_t other_name[128];
		const dd_string other = pt_unique_name("SettingsOther", dd_slice_u8_make(other_name, sizeof other_name));
		pt_app_files other_files;
		pt_app_files_init(&other_files, other);
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = other;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		pt_app_files_note(&other_files);
		DD_EXPECT_STR(t, "(none)", setting_text("greeting", dd_slice_u8_make(storage, sizeof storage)));
		(void)pt_end(&f);
		pt_app_files_remove(&other_files);
	}
	pt_app_files_remove(&files);
}

typedef struct folder_answer
{
	char text[1024];
	bool ok;
} folder_answer;

static void ask_for_the_folder(void* ctx)
{
	folder_answer* a = (folder_answer*)ctx;
	uint8_t storage[1024];
	dd_string folder;
	a->ok = pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), &folder) == DD_OK;
	if (a->ok)
	{
		(void)snprintf(a->text, sizeof a->text, "%.*s", (int)folder.len, (const char*)folder.p);
	}
}

static void test_the_data_folder_is_the_applications_own(dd_test* t)
{
	uint8_t storage[1024];
	dd_string folder;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), &folder));
	{
		pt_fixture f;
		pt_init(&f, t);
		DD_EXPECT_OK(t, pt_begin(&f, NULL));
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), &folder));
		(void)pt_end(&f);
	}
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Folder", dd_slice_u8_make(name_storage, sizeof name_storage));
	pt_app_files files;
	pt_app_files_init(&files, name);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = name;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	pt_app_files_note(&files);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), NULL));
	DD_EXPECT_OK(t, pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), &folder));
	DD_EXPECT_STR(t, files.folder, folder);
	DD_EXPECT(t, pt_file_exists(folder));
	DD_EXPECT(t, folder.len != 0 && folder.p[folder.len - 1] != '/' && folder.p[folder.len - 1] != '\\');
	uint8_t tiny[4];
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, pf_app_data_folder(dd_slice_u8_make(tiny, sizeof tiny), &folder));
	folder_answer answer;
	memset(&answer, 0, sizeof answer);
	sys_thread thread;
	memset(&thread, 0, sizeof thread);
	DD_EXPECT_OK(t, sys_thread_start(&thread, ask_for_the_folder, &answer, NULL));
	sys_thread_join(&thread);
	DD_EXPECT(t, answer.ok);
	DD_EXPECT_STR(t, files.folder, dd_string_cstr(answer.text));
	(void)pt_end(&f);
	pt_app_files_remove(&files);
}

static void test_settings_with_no_name_are_kept_in_memory(dd_test* t)
{
	{
		pt_fixture f;
		pt_init(&f, t);
		DD_EXPECT_OK(t, pt_begin(&f, NULL));
		sys_settings* settings = pf_settings();
		DD_EXPECT(t, settings != NULL);
		DD_EXPECT(t, sys_settings_set_i32(settings, section, dd_string_cstr("level"), -7));
		int32_t level = 0;
		DD_EXPECT(t, sys_settings_get_i32(settings, section, dd_string_cstr("level"), &level) && level == -7);
		(void)pt_end(&f);
	}
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	int32_t level = 0;
	DD_EXPECT(t, !sys_settings_get_i32(pf_settings(), section, dd_string_cstr("level"), &level));
	(void)pt_end(&f);
}

static void test_settings_that_cannot_be_opened_are_held_in_memory(dd_test* t)
{
	static const uint8_t bad[8] = {'b', 'a', 'd', 0, 'n', 'a', 'm', 'e'};
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = dd_string_make(bad, sizeof bad);
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	DD_EXPECT_EQ_U64(t, 0, sys_log_path(pf_log()).len);
	sys_settings* settings = pf_settings();
	DD_EXPECT(t, settings != NULL);
	DD_EXPECT(t, sys_settings_set_text(settings, section, dd_string_cstr("word"), dd_string_cstr("kept")));
	uint8_t storage[16];
	DD_EXPECT_STR(t, "kept", setting_text("word", dd_slice_u8_make(storage, sizeof storage)));
	(void)pt_end(&f);
}

/* path + separator + leaf into out, with the separator the folder's own paths use. */
static dd_string in_folder(dd_string folder, dd_string leaf, const pt_chars out)
{
	bool back = false;
	for (size_t i = 0; i < folder.len; ++i)
	{
		back = back || folder.p[i] == '\\';
	}
	const int n = snprintf(out.p, out.len, "%.*s%c%.*s", (int)folder.len, (const char*)folder.p, back ? '\\' : '/',
	                       (int)leaf.len, (const char*)leaf.p);
	return n > 0 && (size_t)n < out.len ? dd_string_make((const uint8_t*)out.p, (size_t)n) : dd_string_make(NULL, 0);
}

static void lower_into(const pt_chars out, dd_string s)
{
	const size_t n = s.len < out.len - 1 ? s.len : out.len - 1;
	for (size_t i = 0; i < n; ++i)
	{
		const char c = (char)s.p[i];
		out.p[i] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
	}
	out.p[n] = '\0';
}

static void test_the_files_are_beside_the_program_where_asked(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Beside", dd_slice_u8_make(name_storage, sizeof name_storage));
	char stem[128];
	lower_into(pt_chars_make(stem, sizeof stem), name);
	/* What the runs below leave, kept out of the test's frame. */
	static uint8_t program_storage[4096];
	const dd_string program = pt_program(dd_slice_u8_make(program_storage, sizeof program_storage));
	const dd_string program_folder = sys_path_folder(program);
	const bool writable = sys_app_folder_writable(program_folder);
	static pt_app_files files;
	pt_app_files_init(&files, name);
	char log_name[160];
	char ini_name[160];
	(void)snprintf(log_name, sizeof log_name, "%s.log", stem);
	(void)snprintf(ini_name, sizeof ini_name, "%s.ini", stem);
	static char folder_text[1024];
	folder_text[0] = '\0';
	static char ini_path[1200];
	static char log_path[1200];
	static char previous_path[1200];
	ini_path[0] = '\0';
	log_path[0] = '\0';
	previous_path[0] = '\0';
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		config.data_place = PF_DATA_BESIDE_PROGRAM;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		uint8_t storage[1024];
		dd_string folder;
		DD_EXPECT_OK(t, pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), &folder));
		(void)snprintf(folder_text, sizeof folder_text, "%.*s", (int)folder.len, (const char*)folder.p);
		const dd_string log = sys_log_path(pf_log());
		(void)snprintf(log_path, sizeof log_path, "%.*s", (int)log.len, (const char*)log.p);
		const dd_string previous = sys_log_previous_path(pf_log());
		(void)snprintf(previous_path, sizeof previous_path, "%.*s", (int)previous.len, (const char*)previous.p);
		char expected[1200];
		const dd_string expected_log = in_folder(folder, dd_string_cstr(log_name),
		                                         pt_chars_make(expected, sizeof expected));
		DD_EXPECT(t, dd_string_eq(log, expected_log));
		if (writable)
		{
			char program_there[1200];
			DD_EXPECT(t, pt_file_exists(in_folder(folder, sys_path_file_name(program),
			                                      pt_chars_make(program_there, sizeof program_there))));
		}
		DD_EXPECT(t,
		          sys_settings_set_text(pf_settings(), section, dd_string_cstr("greeting"), dd_string_cstr("hello")));
		(void)pt_end(&f);
	}
	(void)in_folder(dd_string_cstr(folder_text), dd_string_cstr(ini_name), pt_chars_make(ini_path, sizeof ini_path));
	DD_EXPECT(t, pt_file_exists(dd_string_cstr(ini_path)));
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		config.data_place = PF_DATA_BESIDE_PROGRAM;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		uint8_t storage[64];
		DD_EXPECT_STR(t, "hello", setting_text("greeting", dd_slice_u8_make(storage, sizeof storage)));
		(void)pt_end(&f);
	}
	if (writable)
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		pt_app_files_note(&files);
		uint8_t storage[64];
		DD_EXPECT_STR(t, "(none)", setting_text("greeting", dd_slice_u8_make(storage, sizeof storage)));
		(void)pt_end(&f);
	}
	pt_file_remove(dd_string_cstr(log_path));
	pt_file_remove(dd_string_cstr(previous_path));
	pt_file_remove(dd_string_cstr(ini_path));
	pt_app_files_remove(&files);
}

static void test_the_files_are_in_the_folder_the_application_names(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Named", dd_slice_u8_make(name_storage, sizeof name_storage));
	char stem[128];
	lower_into(pt_chars_make(stem, sizeof stem), name);
	uint8_t root_storage[1024];
	const dd_string root = sys_test_temp_dir(t, "named", dd_slice_u8_make(root_storage, sizeof root_storage));
	if (root.len == 0)
	{
		return;
	}
	/* A profile two folders down, given with a separator at its end, which is not the folder's. */
	char profile[1100];
	(void)snprintf(profile, sizeof profile, "%.*s/profile/one/", (int)root.len, (const char*)root.p);
	char log_name[160];
	(void)snprintf(log_name, sizeof log_name, "%s.log", stem);
	for (int run = 0; run < 2; ++run)
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		config.data_place = PF_DATA_FOLDER;
		config.data_folder = dd_string_cstr(profile);
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		uint8_t storage[1024];
		dd_string folder;
		DD_EXPECT_OK(t, pf_app_data_folder(dd_slice_u8_make(storage, sizeof storage), &folder));
		DD_EXPECT(t, folder.len + 1 == strlen(profile) && memcmp(folder.p, profile, folder.len) == 0);
		DD_EXPECT(t, pt_file_exists(folder));
		char expected[1200];
		const dd_string expected_log = in_folder(folder, dd_string_cstr(log_name),
		                                         pt_chars_make(expected, sizeof expected));
		DD_EXPECT(t, dd_string_eq(sys_log_path(pf_log()), expected_log));
		uint8_t tiny[8];
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, pf_app_data_folder(dd_slice_u8_make(tiny, sizeof tiny), &folder));
		uint8_t text[64];
		if (run == 0)
		{
			DD_EXPECT(t,
			          sys_settings_set_text(pf_settings(), section, dd_string_cstr("greeting"), dd_string_cstr("hi")));
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("test"), dd_string_cstr("the first run"));
		}
		else
		{
			DD_EXPECT_STR(t, "hi", setting_text("greeting", dd_slice_u8_make(text, sizeof text)));
			const dd_string previous = sys_log_previous_path(pf_log());
			char previous_text[1200];
			(void)snprintf(previous_text, sizeof previous_text, "%.*s", (int)previous.len, (const char*)previous.p);
			DD_EXPECT(t, pt_bytes_hold(read_file(previous_text), "the first run"));
		}
		(void)pt_end(&f);
	}
}

static void test_the_crash_guard_is_kept_where_the_application_names(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Guard", dd_slice_u8_make(name_storage, sizeof name_storage));
	uint8_t root_storage[1024];
	const dd_string root = sys_test_temp_dir(t, "guard", dd_slice_u8_make(root_storage, sizeof root_storage));
	if (root.len == 0)
	{
		return;
	}
	pt_app_files files;
	pt_app_files_init(&files, name);
	/* A marker left set in the folder's store, as by a run that crashed on the GPU. */
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		config.data_place = PF_DATA_FOLDER;
		config.data_folder = root;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		DD_EXPECT(t, !sys_guard_suppressed(SYS_GUARD_GPU_RENDER));
		/* As a run that crashed in a driver leaves it. */
		DD_EXPECT(t, sys_guard_set(pf_settings(), SYS_GUARD_GPU_RENDER, true));
		(void)pt_end(&f);
	}
	/* The system's places have their own store: the folder's marker is not theirs. */
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		pt_app_files_note(&files);
		DD_EXPECT(t, !sys_guard_suppressed(SYS_GUARD_GPU_RENDER));
		(void)pt_end(&f);
	}
	/* The folder's next run finds it, and is a recovery session; the one after starts clean. */
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		config.data_place = PF_DATA_FOLDER;
		config.data_folder = root;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		DD_EXPECT(t, sys_guard_suppressed(SYS_GUARD_GPU_RENDER));
		(void)pt_end(&f);
	}
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		config.data_place = PF_DATA_FOLDER;
		config.data_folder = root;
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		DD_EXPECT(t, !sys_guard_suppressed(SYS_GUARD_GPU_RENDER));
		DD_EXPECT(t, !sys_guard_read(pf_settings(), SYS_GUARD_GPU_RENDER));
		(void)pt_end(&f);
	}
	pt_app_files_remove(&files);
}

static void test_the_crash_reporter_lasts_the_run(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Reporter", dd_slice_u8_make(name_storage, sizeof name_storage));
	uint8_t root_storage[1024];
	const dd_string root = sys_test_temp_dir(t, "reporter", dd_slice_u8_make(root_storage, sizeof root_storage));
	if (root.len == 0)
	{
		return;
	}
	for (int run = 0; run < 2; ++run)
	{
		const bool notify_only = run == 1;
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = name;
		config.data_place = PF_DATA_FOLDER;
		config.data_folder = root;
		config.crash_reports = true;
		config.crash_notify_only = notify_only;
		DD_EXPECT(t, !sys_crash_reporting());
		DD_EXPECT_OK(t, pt_begin(&f, &config));
		/* A reporter that writes reports says where in the log; one that only tells the application writes none. */
		DD_EXPECT(t, sys_crash_reporting() == !notify_only);
		char log_path[1200];
		const dd_string log = sys_log_path(pf_log());
		(void)snprintf(log_path, sizeof log_path, "%.*s", (int)log.len, (const char*)log.p);
		(void)pt_end(&f);
		DD_EXPECT(t, !sys_crash_reporting());
		DD_EXPECT(t, pt_bytes_hold(read_file(log_path),
		                           notify_only ? "no report is written" : "crash reports are written to"));
	}
	/* An application with no name has no files, and so no reports. */
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.crash_reports = true;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	DD_EXPECT(t, !sys_crash_reporting());
	(void)pt_end(&f);
}

static void test_a_place_that_says_nothing_is_refused(dd_test* t)
{
	uint8_t root_storage[1024];
	const dd_string root = sys_test_temp_dir(t, "refused", dd_slice_u8_make(root_storage, sizeof root_storage));
	if (root.len == 0)
	{
		return;
	}
	char missing[1200];
	(void)snprintf(missing, sizeof missing, "%.*s/never", (int)root.len, (const char*)root.p);
	typedef struct refused
	{
		uint32_t place;
		bool named;
		const char* folder;
	} refused;
	const refused cases[] = {
		{PF_DATA_FOLDER, true, ""},              /* a folder place with no folder */
		{PF_DATA_SYSTEM, true, missing},         /* a folder given to the system's place */
		{PF_DATA_BESIDE_PROGRAM, true, missing}, /* or to the program's */
		{PF_DATA_FOLDER, true, "relative/one"},  /* a folder that is not absolute */
		{9, true, ""},                           /* no place at all */
		{PF_DATA_BESIDE_PROGRAM, false, ""},     /* a place that needs a name, with none */
		{PF_DATA_FOLDER, false, missing},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		pt_fixture f;
		pt_init(&f, t);
		pf_config config = pt_config(&f);
		config.name = cases[i].named ? dd_string_cstr("LD_PF_Refused") : dd_string_make(NULL, 0);
		config.data_place = cases[i].place;
		config.data_folder = dd_string_cstr(cases[i].folder);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pt_begin(&f, &config));
		DD_EXPECT(t, !pf_is_running());
		DD_EXPECT(t, pf_log() == NULL);
		(void)pt_end(&f);
	}
	DD_EXPECT(t, !pt_file_exists(dd_string_cstr(missing)));
}

static void test_a_folder_that_cannot_be_made_leaves_the_run_without_files(dd_test* t)
{
	uint8_t root_storage[1024];
	const dd_string root = sys_test_temp_dir(t, "blocked", dd_slice_u8_make(root_storage, sizeof root_storage));
	if (root.len == 0)
	{
		return;
	}
	/* A file where the folder's parent would be. */
	char blocker[1200];
	(void)snprintf(blocker, sizeof blocker, "%.*s/blocker", (int)root.len, (const char*)root.p);
	DD_EXPECT(t, sys_test_temp_write(t, dd_string_cstr(blocker), dd_view_u8_make((const uint8_t*)"x", 1)));
	char inside[1300];
	(void)snprintf(inside, sizeof inside, "%s/profile", blocker);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = dd_string_cstr("LD_PF_Blocked");
	config.data_place = PF_DATA_FOLDER;
	config.data_folder = dd_string_cstr(inside);
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	DD_EXPECT_EQ_U64(t, 0, sys_log_path(pf_log()).len);
	DD_EXPECT(t, sys_settings_set_text(pf_settings(), section, dd_string_cstr("word"), dd_string_cstr("kept")));
	uint8_t storage[16];
	DD_EXPECT_STR(t, "kept", setting_text("word", dd_slice_u8_make(storage, sizeof storage)));
	uint8_t folder_storage[1024];
	dd_string folder;
	DD_EXPECT(t, pf_app_data_folder(dd_slice_u8_make(folder_storage, sizeof folder_storage), &folder) != DD_OK);
	(void)pt_end(&f);
	DD_EXPECT(t, !pt_file_exists(dd_string_cstr(inside)));
}

/* ---- The window's caption --------------------------------------------------------------------------------------- */

static void test_the_titlebar_insets_are_the_backends(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	pf_titlebar_insets insets;
	memset(&insets, 0, sizeof insets);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_titlebar_insets(PT_MAIN, &insets));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, PF_WINDOW_DRAWN_CAPTION, size_of(320, 200)));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_window_titlebar_insets(PT_MAIN, NULL));
	insets.left = 7;
	insets.right = 7;
	insets.height = 7;
	insets.native_buttons = true;
	DD_EXPECT_OK(t, pf_window_titlebar_insets(PT_MAIN, &insets));
	if (pt_os_caption_is_the_applications())
	{
		DD_EXPECT(t, insets.left == 0 && insets.right == 0 && insets.height == 0 && !insets.native_buttons);
	}
	else
	{
		DD_EXPECT(t, insets.left >= 0 && insets.right >= 0 && insets.height >= 0);
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- The system's menu bar -------------------------------------------------------------------------------------- */

enum
{
	CMD_OPEN = 10,
	CMD_SAVE,
	CMD_QUIT,
	MENU_BAR = 1,
	MENU_FILE
};

static const ui_command menu_commands[] = {
	{.id = CMD_OPEN, .text = DD_STR("&Open..."), .name = DD_STR("file_open"), .keys = {UI_MOD_CTRL | 'O'}},
	{.id = CMD_SAVE, .text = DD_STR("&Save"), .name = DD_STR("file_save")},
	{.id = CMD_QUIT, .text = DD_STR("E&xit"), .name = DD_STR("quit"), .role = UI_COMMAND_ROLE_QUIT},
};

static const ui_menu_entry file_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = CMD_OPEN},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_COMMAND, .command = CMD_SAVE},
	{.kind = UI_MENU_COMMAND, .command = CMD_QUIT},
};

static const ui_menu_entry bar_entries[] = {
	{.kind = UI_MENU_SUBMENU, .menu = MENU_FILE},
};

static const ui_menu menu_menus[] = {
	{.id = MENU_BAR, .text = DD_STR("Bar"), .entries = bar_entries, .entry_count = 1},
	{.id = MENU_FILE, .text = DD_STR("&File"), .entries = file_entries, .entry_count = 4},
};

typedef struct menu_seen
{
	uint32_t calls;
	uint64_t version;
	size_t len;
	uint32_t kinds[8];
	uint32_t flags[8];
	uint32_t commands[8];
	uint32_t roles[8];
	char texts[8][32];
	uint16_t keys[8];
	uint16_t mods[8];
	pf_native* native;
} menu_seen;

static menu_seen seen_menu;

static void global_menu(pf_native* native, const pf_menu_bar* bar)
{
	++seen_menu.calls;
	seen_menu.native = native;
	seen_menu.version = bar->version;
	seen_menu.len = bar->len;
	for (size_t i = 0; i < bar->len && i < 8; ++i)
	{
		seen_menu.kinds[i] = bar->p[i].kind;
		seen_menu.flags[i] = bar->p[i].flags;
		seen_menu.commands[i] = bar->p[i].command;
		seen_menu.roles[i] = bar->p[i].role;
		seen_menu.keys[i] = bar->p[i].key;
		seen_menu.mods[i] = bar->p[i].mods;
		(void)snprintf(seen_menu.texts[i], sizeof seen_menu.texts[i], "%.*s", (int)bar->p[i].text.len,
		               (const char*)bar->p[i].text.p);
	}
}

static void test_the_menu_bar_is_the_systems(dd_test* t)
{
	uint8_t states[3] = {0, 0, 0};
	ui_app_def tables;
	memset(&tables, 0, sizeof tables);
	tables.name = dd_string_cstr("Menus");
	tables.commands = menu_commands;
	tables.command_count = 3;
	tables.command_states = states;
	tables.menus = menu_menus;
	tables.menu_count = 2;
	tables.menu_bar = MENU_BAR;
	memset(&seen_menu, 0, sizeof seen_menu);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.ui = &tables;
	DD_EXPECT_OK(t, pt_begin(&f, &config));
	pf_test_global_menu(global_menu);
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_settle(&f);
	DD_EXPECT_EQ_U64(t, 1, seen_menu.calls);
	DD_EXPECT(t, seen_menu.version != 0);
	/* The bar: the File title, Open with its key and no mnemonic, a separator, Save, and Exit with its role. */
	DD_EXPECT_EQ_U64(t, 5, seen_menu.len);
	DD_EXPECT_EQ_U64(t, PF_MENU_TITLE, seen_menu.kinds[0]);
	DD_EXPECT_STR(t, "File", dd_string_cstr(seen_menu.texts[0]));
	DD_EXPECT_EQ_U64(t, PF_MENU_ITEM, seen_menu.kinds[1]);
	DD_EXPECT_STR(t, "Open...", dd_string_cstr(seen_menu.texts[1]));
	DD_EXPECT_EQ_U64(t, CMD_OPEN, seen_menu.commands[1]);
	DD_EXPECT_EQ_U64(t, 'O', seen_menu.keys[1]);
	DD_EXPECT_EQ_U64(t, PF_MOD_CTRL, seen_menu.mods[1]);
	DD_EXPECT_EQ_U64(t, PF_MENU_SEPARATOR, seen_menu.kinds[2]);
	DD_EXPECT_EQ_U64(t, CMD_SAVE, seen_menu.commands[3]);
	DD_EXPECT_EQ_U64(t, UI_COMMAND_ROLE_QUIT, seen_menu.roles[4]);
	/* A command the application disables is dimmed, under a new version. */
	const uint64_t before = seen_menu.version;
	states[1] = UI_COMMAND_DISABLED;
	ui_commands_changed(pf_window_ui(PT_MAIN));
	pt_pump_for(&f, 30);
	DD_EXPECT_EQ_U64(t, 2, seen_menu.calls);
	DD_EXPECT(t, seen_menu.version != before);
	DD_EXPECT(t, (seen_menu.flags[3] & PF_MENU_DISABLED) != 0);
	/* A choice in it runs the command as the window's own menu bar's row would. */
	pt_view* v = pt_view_of(&f, PT_MAIN);
	ui_window_set_focus(pf_window_ui(PT_MAIN), &v->view);
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_MENU;
	e.value = CMD_OPEN;
	(void)pf_core_event(pf_window_find(PT_MAIN), &e);
	pt_pump_for(&f, 10);
	DD_EXPECT_EQ_U64(t, 1, pt_count_id(&f, UI_EV_COMMAND, CMD_OPEN));
	/* A command that is disabled is not run from the bar. */
	e.value = CMD_SAVE;
	(void)pf_core_event(pf_window_find(PT_MAIN), &e);
	pt_pump_for(&f, 10);
	DD_EXPECT_EQ_U64(t, 0, pt_count_id(&f, UI_EV_COMMAND, CMD_SAVE));
	pf_test_global_menu(NULL);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static const dd_test_case cases[] = {
	{"begin_pump_end", test_begin_pump_end},
	{"renderer_switches", test_renderer_switches},
	{"start_failure", test_start_failure},
	{"no_allocator", test_no_allocator},
	{"misuse", test_misuse},
	{"run_returns_exit_code", test_run_returns_the_exit_code},
	{"run_start_failure", test_run_start_failure_is_one},
	{"first_window", test_first_window},
	{"last_window_ends_run", test_last_window_ends_the_run},
	{"close_request", test_close_request_asks_the_views},
	{"steps", test_steps_at_a_fixed_rate},
	{"step_rate", test_the_step_rate_changes_while_it_runs},
	{"end_inside_a_pass", test_an_end_inside_a_pass_is_deferred},
	{"system_reports", test_system_reports},
	{"idle", test_idle_seconds},
	{"system_listener", test_the_system_is_listened_to},
	{"capabilities", test_capabilities_and_services},
	{"log_named_from_the_application", test_the_log_is_named_from_the_application},
	{"log_previous", test_the_last_runs_log_is_kept_as_the_previous},
	{"log_no_name", test_an_application_with_no_name_has_no_log_file},
	{"log_name_too_long", test_a_name_too_long_to_name_files_is_refused},
	{"log_any_thread", test_the_log_is_written_from_any_thread},
	{"settings", test_the_settings_are_the_applications_own},
	{"data_folder", test_the_data_folder_is_the_applications_own},
	{"settings_in_memory", test_settings_with_no_name_are_kept_in_memory},
	{"settings_cannot_open", test_settings_that_cannot_be_opened_are_held_in_memory},
	{"data_beside_program", test_the_files_are_beside_the_program_where_asked},
	{"data_named_folder", test_the_files_are_in_the_folder_the_application_names},
	{"data_crash_guard", test_the_crash_guard_is_kept_where_the_application_names},
	{"crash_reporter", test_the_crash_reporter_lasts_the_run},
	{"data_refused", test_a_place_that_says_nothing_is_refused},
	{"data_blocked", test_a_folder_that_cannot_be_made_leaves_the_run_without_files},
	{"titlebar_insets", test_the_titlebar_insets_are_the_backends},
	{"menu_bar", test_the_menu_bar_is_the_systems},
};

const dd_test_suite pt_loop_suite = {"platform_loop", cases, sizeof cases / sizeof cases[0]};
