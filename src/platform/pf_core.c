// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the run and its loop: pf_begin, pf_pump and pf_end, the pass each pump makes - what the system reported
// routed, the mailbox handed over, steps run, every window's ui ticked, drawn and presented where it has something to
// show - and how long the system may be waited on. The loop is written once; a backend only waits for the system and
// reports what it says.

#include "pf_internal.h"

#if !defined(_WIN32)
#include <locale.h>
#endif
#include <string.h>

pf_state pf;

/* The allocator the application is handed, pf_allocator's: outside the run's state, which each run's end clears, so
   that a worker giving a block back as the run ends never finds it cleared under it. The next run's begin replaces
   it. */
static dd_allocator kept_alloc;

uint64_t pf_now_ns(void)
{
	return sys_monotonic_ns();
}

uint64_t pf_now_ms(void)
{
	return sys_monotonic_ns() / UINT64_C(1000000);
}

const dd_allocator* pf_alloc(void)
{
	return &pf.alloc;
}

const dd_allocator* pf_allocator(void)
{
	return pf_is_running() ? &kept_alloc : NULL;
}

const dd_allocator* pf_core_alloc(void)
{
	return pf.alloc.alloc != NULL ? &pf.alloc : NULL;
}

void pf_note(const char* context, const char* message)
{
	pf_log_note(dd_string_cstr(context), dd_string_cstr(message));
}

/* ---- Callbacks and the input that waits for them ----------------------------------------------------------------- */

void pf_busy_enter(void)
{
	++pf.busy;
}

void pf_busy_leave(void)
{
	LD_CHECK(pf.busy > 0);
	--pf.busy;
	if (pf.busy == 0 && (pf.deferred_count != 0 || pf.deferred_system != 0))
	{
		pf_events_flush();
	}
}

/* The application's stop, once: at the run's end, or at once where the session is ending and the process may not live
   to see the run end. */
static void app_stop(void)
{
	if (pf.stopped || pf.app.stop == NULL)
	{
		pf.stopped = true;
		return;
	}
	pf.stopped = true;
	pf_busy_enter();
	pf.app.stop(pf.app.ctx);
	pf_busy_leave();
}

/* ---- What the session reports ------------------------------------------------------------------------------------ */

static void unblock_all(void)
{
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		if (pf.windows[i] != NULL)
		{
			pf.windows[i]->blocked = false;
			pf.windows[i]->native_dirty = true;
		}
	}
}

void pf_system_report(pf_system_event event)
{
	switch (event)
	{
	case PF_SYS_SCREEN_UNLOCKED:
	case PF_SYS_RESUMED:
	case PF_SYS_SCREENS_CHANGED: unblock_all(); break;
	case PF_SYS_APPEARANCE_CHANGED:
		pf.appearance = pf_system_appearance();
		for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
		{
			pf_window* w = pf.windows[i];
			if (w != NULL && !w->closing && w->ui != NULL)
			{
				pf_ui_appearance(w);
				w->needs_frame = true;
			}
		}
		break;
	case PF_SYS_OPTIONS_CHANGED:
	case PF_SYS_SCREEN_LOCKED:
	case PF_SYS_SUSPENDING:
	case PF_SYS_SESSION_ENDING:
	case PF_SYS_DEVICES_CHANGED:
	case PF_SYS_CLIPBOARD_CHANGED:
	case PF_SYS_GRAPHICS_DEVICE_LOST: break;
	}
	if (pf.system_fn != NULL)
	{
		pf_busy_enter();
		pf.system_fn(pf.system_ctx, event);
		pf_busy_leave();
	}
	/* The session is ending, and the system may end the process as soon as this returns: the application stops now,
	   where it saves what it must, and the run ends. */
	if (event == PF_SYS_SESSION_ENDING)
	{
		app_stop();
		pf_quit(0);
	}
}

dd_status pf_system_listen(pf_system_fn* fn, void* ctx)
{
	if (!pf_is_running())
	{
		return DD_NOT_FOUND;
	}
	LD_CHECK(pf_is_ui_thread());
	pf.system_fn = fn;
	pf.system_ctx = fn != NULL ? ctx : NULL;
	return DD_OK;
}

/* ---- Steps ------------------------------------------------------------------------------------------------------- */

/* The time between steps at a rate, rounded to the nearest nanosecond: 0 for a rate of 0. False for a rate that is
   negative, not a number or more than a billion a second. pf_config's rate and pf_step_rate's agree through it. */
static bool step_interval(double steps_per_second, uint64_t* step_ns)
{
	if (!(steps_per_second >= 0.0) || steps_per_second > 1e9)
	{
		return false;
	}
	if (steps_per_second == 0.0)
	{
		*step_ns = 0;
		return true;
	}
	const uint64_t ns = (uint64_t)(1e9 / steps_per_second + 0.5);
	*step_ns = ns != 0 ? ns : 1;
	return true;
}

dd_status pf_step_rate(double steps_per_second)
{
	if (!pf_is_running())
	{
		return DD_NOT_FOUND;
	}
	LD_CHECK(pf_is_ui_thread());
	uint64_t step_ns = 0;
	if (!step_interval(steps_per_second, &step_ns))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf.step_rescheduled = true;
	pf.step_ns = step_ns;
	if (step_ns != 0)
	{
		pf.next_step_ns = pf_now_ns() + step_ns;
	}
	return DD_OK;
}

static void steps_run(uint64_t now_ns)
{
	uint32_t ran = 0;
	while (pf.step_ns != 0 && now_ns >= pf.next_step_ns && ran < PF_MAX_STEPS)
	{
		pf.step_rescheduled = false;
		if (pf.app.step != NULL)
		{
			pf_busy_enter();
			pf.app.step(pf.app.ctx);
			pf_busy_leave();
		}
		/* Each window's canvases that want the step hear it, and are drawn again. */
		pf_ui_step();
		++ran;
		/* A step that set the rate has set when the next is due, from now - or stopped them: none is made up for the
		   time before. */
		if (pf.step_rescheduled)
		{
			break;
		}
		pf.next_step_ns += pf.step_ns;
	}
	/* A stall of more than the steps run is dropped: the next is one step from now, not a burst to catch up. */
	if (pf.step_ns != 0 && now_ns >= pf.next_step_ns)
	{
		pf.next_step_ns = now_ns + pf.step_ns;
	}
}

/* ---- The pass ---------------------------------------------------------------------------------------------------- */

static void pass_run(void)
{
	pf.in_pass = true;
	dd_arena_restore(&pf.pass, pf.pass_empty);
	const uint64_t now_ns = pf_now_ns();
	pf_events_flush();
	if (pf.native_pass != NULL)
	{
		pf.native_pass(now_ns);
	}
	pf_agent_deliver();
	pf_mailbox_drain();
	steps_run(now_ns);
	/* A window's popups are drawn after it, from what its ui recorded this pass. */
	for (uint32_t sweep = 0; sweep < 2; ++sweep)
	{
		for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
		{
			pf_window* w = pf.windows[i];
			if (w != NULL && !w->closing && (w->kind == PF_WINDOW_POPUP) == (sweep == 1))
			{
				pf_window_run(w, now_ns);
			}
		}
	}
	pf_windows_reap();
	/* The system's menu bar follows the window it belongs to. */
	pf_global_menu_update();
	pf.in_pass = false;
	/* The last window's closing ends the run, as a game's or a tool's must; an application that keeps windows to come
	   says so in pf_config. */
	if (pf.had_window && pf.window_count == 0 && !pf.config.keep_running)
	{
		sys_atomic_store_u32(&pf.quit_flag, 1);
	}
}

uint32_t pf_core_wait_ms(void)
{
	if (!pf_is_running())
	{
		return 0;
	}
	if (sys_atomic_load_u32(&pf.quit_flag) != 0 || pf.deferred_count != 0 || pf.deferred_system != 0 ||
	    pf_mailbox_pending() || pf_agent_pending())
	{
		return 0;
	}
	const uint64_t now_ns = pf_now_ns();
	uint64_t next = UINT64_MAX;
	if (pf.step_ns != 0 && pf.next_step_ns < next)
	{
		next = pf.next_step_ns;
	}
	if (pf.session_next_ns != 0 && pf.session_next_ns < next)
	{
		next = pf.session_next_ns;
	}
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		const pf_window* w = pf.windows[i];
		if (w == NULL)
		{
			continue;
		}
		if (pf_window_wants_pass(w, now_ns))
		{
			return 0;
		}
		const uint64_t n = pf_window_next_ns(w);
		if (n < next)
		{
			next = n;
		}
	}
	if (next == UINT64_MAX)
	{
		return PF_WAIT_FOREVER;
	}
	if (next <= now_ns)
	{
		return 0;
	}
	const uint64_t ms = (next - now_ns + UINT64_C(999999)) / UINT64_C(1000000);
	return ms >= (uint64_t)PF_WAIT_FOREVER ? PF_WAIT_FOREVER - 1u : (uint32_t)ms;
}

void pf_core_iterate(void)
{
	if (!pf_is_running() || pf.in_pass || pf.busy != 0)
	{
		return;
	}
	pass_run();
}

bool pf_pump(uint32_t timeout_ms)
{
	LD_CHECK(pf_is_running() && pf_is_ui_thread());
	if (pf.in_pass || pf.busy != 0)
	{
		return sys_atomic_load_u32(&pf.quit_flag) == 0;
	}
	uint32_t wait = timeout_ms;
	if (wait != 0)
	{
		const uint32_t due = pf_core_wait_ms();
		if (due < wait)
		{
			wait = due;
		}
	}
	if (!pf_native_wait(wait))
	{
		sys_atomic_store_u32(&pf.quit_flag, 1);
	}
	pass_run();
	/* The session runs what waits on the windows, and says when it next wants a pass. */
	pf_session_tick();
	return sys_atomic_load_u32(&pf.quit_flag) == 0;
}

void pf_quit(int code)
{
	sys_atomic_store_u32(&pf.exit_code, (uint32_t)(int32_t)code);
	sys_atomic_store_u32(&pf.quit_flag, 1);
	if (pf_is_running())
	{
		pf_native_wake();
	}
}

bool pf_is_running(void)
{
	return sys_atomic_load_u32(&pf.running) != 0;
}

bool pf_is_ui_thread(void)
{
	return pf_is_running() && pf.thread == sys_thread_id();
}

/* ---- Begin and end ----------------------------------------------------------------------------------------------- */

static dd_string keep_string(dd_string s)
{
	if (s.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_arena_string(&pf.arena, s);
}

/* The crash reporter, where the application asks for one: installed once the log is open, so that where its reports
   go - or why there are none - is in it. A reporter that cannot be installed is no failure of the run. */
static void crash_begin(void)
{
	if (!pf.config.crash_reports || pf.logging.session || pf.config.name.len == 0)
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, &pf.alloc, 0);
	uint8_t* folder_room = (uint8_t*)dd_arena_alloc(&scratch, PF_PATH_MAX, 1);
	uint8_t* exe_room = (uint8_t*)dd_arena_alloc(&scratch, PF_PATH_MAX, 1);
	uint8_t line[PF_PATH_MAX / 2];
	ld_string_buf b = ld_string_buf_make(dd_slice_u8_make(line, sizeof line));
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_status status = folder_room != NULL && exe_room != NULL ? DD_OK : DD_NO_MEMORY;
	sys_crash_config config;
	memset(&config, 0, sizeof config);
	if (status == DD_OK)
	{
		status = pf_app_data_folder(dd_slice_u8_make(folder_room, PF_PATH_MAX), &config.folder);
	}
	if (status == DD_OK)
	{
		status = sys_executable_path(dd_slice_u8_make(exe_room, PF_PATH_MAX), &config.executable, &error);
	}
	if (status == DD_OK)
	{
		config.app = pf.logging.app;
		config.build_id = pf.config.build_id;
		config.notify = pf.config.crash_notify;
		config.notify_ctx = pf.config.crash_ctx;
		config.notify_only = pf.config.crash_notify_only;
		status = sys_crash_install(&config, &scratch, &error);
	}
	if (status == DD_OK)
	{
		pf.crash_installed = true;
		if (pf.config.crash_notify_only)
		{
			ld_string_buf_add(&b, pf_str("crashes are told to the application; no report is written"));
		}
		else
		{
			ld_string_buf_add(&b, pf_str("crash reports are written to "));
			ld_string_buf_add(&b, config.folder);
		}
	}
	else
	{
		dd_string words = dd_string_cstr(error.text);
		if (words.len == 0)
		{
			words = dd_status_name(status);
		}
		ld_string_buf_add(&b, pf_str("the crash reporter could not be installed ("));
		ld_string_buf_add(&b, words);
		ld_string_buf_add(&b, pf_str("): a crash leaves no report"));
	}
	pf_log_note(pf_str("crash"), ld_string_buf_text(&b));
	dd_arena_free(&scratch);
}

/* The reporter this run installed is removed. */
static void crash_end(void)
{
	if (pf.crash_installed)
	{
		sys_crash_uninstall();
		pf.crash_installed = false;
	}
}

/* Everything begin made, newest first; the windows are gone by now. */
static void teardown(void)
{
	/* The session goes before the windows it reads. */
	pf_session_end();
	pf_windows_close_all();
	pf_events_clear();
	pf_agent_stop();
	pf_mailbox_close();
	draw_textures_destroy(pf.textures, pf_alloc());
	pf.textures = NULL;
	pf_raster_end();
	pf_text_end();
	/* The GPU's marker is cleared while the settings are there to clear it in and before the device goes: this run did
	   not crash in it. */
	pf_guard_end(true);
	pf_native_end_run();
	/* The crash reporter goes before the log, which says where its reports went. */
	crash_end();
	/* The log closes last: everything above may have a line to write as it ends. */
	pf_log_end();
	dd_arena_free(&pf.pass);
	dd_arena_free(&pf.arena);
	sys_atomic_store_u32(&pf.running, 0);
	/* The exit code outlives the run: where SDL's callbacks end it, pf_run's own pf_end asks for it after. pf_begin
	   clears it. */
	const uint32_t code = sys_atomic_load_u32(&pf.exit_code);
	memset(&pf, 0, sizeof pf);
	sys_atomic_store_u32(&pf.exit_code, code);
}

/* A begin that failed before the system was begun: what it made is given back, and nothing is left. */
static void abandon(void)
{
	crash_end();
	pf_guard_end(false);
	pf_log_end();
	dd_arena_free(&pf.pass);
	dd_arena_free(&pf.arena);
	memset(&pf, 0, sizeof pf);
}

static dd_status keep_config(const pf_config* config)
{
	pf.config = *config;
	pf.config.alloc = &kept_alloc;
	pf.config.name = keep_string(config->name);
	pf.config.app_id = keep_string(config->app_id);
	pf.config.data_folder = keep_string(config->data_folder);
	pf.config.build_id = keep_string(config->build_id);
	pf.config.args.p = NULL;
	pf.config.args.len = 0;
	if (config->args.len != 0)
	{
		dd_string* args = (dd_string*)dd_arena_array(&pf.arena, config->args.len, sizeof(dd_string), 8);
		if (args == NULL)
		{
			return DD_NO_MEMORY;
		}
		for (size_t i = 0; i < config->args.len; ++i)
		{
			args[i] = keep_string(config->args.p[i]);
		}
		pf.args.p = args;
		pf.args.len = config->args.len;
	}
	pf.config.args = pf.args;
	return pf.arena.failed ? DD_NO_MEMORY : DD_OK;
}

static dd_status select_renderer(void)
{
	if (pf.config.render != PF_RENDER_SOFTWARE_DEFAULT)
	{
		return DD_OK;
	}
	pf.config.render = PF_RENDER_SOFTWARE;
	const dd_view_string args = pf.args;
	dd_string* kept = NULL;
	size_t count = 0;
	size_t i = 1;
	for (; i < args.len; ++i)
	{
		const dd_string arg = args.p[i];
		if (dd_string_eq(arg, (dd_string)DD_STR("--")))
		{
			break;
		}
		const bool cpu = dd_string_eq(arg, (dd_string)DD_STR("-cpu")) || dd_string_eq(arg, (dd_string)DD_STR("--cpu"));
		const bool gpu = dd_string_eq(arg, (dd_string)DD_STR("-gpu")) || dd_string_eq(arg, (dd_string)DD_STR("--gpu"));
		if (cpu || gpu)
		{
			pf.config.render = gpu ? PF_RENDER_AUTO : PF_RENDER_SOFTWARE;
			if (kept == NULL)
			{
				kept = dd_arena_array(&pf.arena, args.len, sizeof *kept, _Alignof(dd_string));
				if (kept == NULL)
				{
					return DD_NO_MEMORY;
				}
				memcpy(kept, args.p, i * sizeof *kept);
				count = i;
			}
		}
		else if (kept != NULL)
		{
			kept[count++] = arg;
		}
	}
	if (kept != NULL)
	{
		memcpy(kept + count, args.p + i, (args.len - i) * sizeof *kept);
		pf.args = dd_view_string_make(kept, count + args.len - i);
		pf.config.args = pf.args;
	}
	return DD_OK;
}

dd_status pf_begin(const pf_config* config, const pf_app* app)
{
	LD_CHECK(config != NULL && app != NULL);
	if (pf_is_running())
	{
		return DD_EXISTS;
	}
	uint64_t step_ns = 0;
	if (config->alloc == NULL || config->alloc->alloc == NULL || config->alloc->free == NULL ||
	    !step_interval((double)config->steps_per_second, &step_ns))
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(&pf, 0, sizeof pf);
	pf.alloc = *config->alloc;
	kept_alloc = *config->alloc;
	pf.thread = sys_thread_id();
	pf.app = *app;
	dd_arena_init_growable(&pf.arena, &pf.alloc, PF_RUN_CHUNK);
	dd_arena_init_growable(&pf.pass, &pf.alloc, PF_PASS_CHUNK);
	/* The pass arena keeps its first chunk from pass to pass: it is restored to just after it. */
	(void)dd_arena_alloc(&pf.pass, 8, 8);
	pf.pass_empty = dd_arena_save(&pf.pass);

	dd_status status = keep_config(config);
	if (status == DD_OK && pf.pass.failed)
	{
		status = DD_NO_MEMORY;
	}
	if (status != DD_OK)
	{
		abandon();
		return status;
	}
	/* The command line is read before anything begins: whether this is an agent's session decides what the settings are
	   over and what the GPU's crash guard may touch, and what the guard finds decides how the system is begun. */
	if (pf.args.len == 0)
	{
		dd_view_string args;
		args.p = NULL;
		args.len = 0;
		if (pf_native_args(&pf.arena, &args) == DD_OK)
		{
			pf.args = args;
			pf.config.args = args;
		}
	}
	status = select_renderer();
	if (status != DD_OK)
	{
		abandon();
		return status;
	}
	pf.logging.session = pf_session_wanted();
	/* The application is named and its log opened before the rest begins, so what the system, the text engine and the
	   rasteriser have to say is in it. */
	status = pf_log_begin();
	if (status != DD_OK)
	{
		abandon();
		return status;
	}
	crash_begin();

	pf_native_begin begin;
	memset(&begin, 0, sizeof begin);
	begin.config = &pf.config;
	begin.render = pf_guard_begin(pf.config.render, pf.logging.session);
	status = pf_native_begin_run(&begin);
	if (status != DD_OK)
	{
		abandon();
		return status;
	}
#if !defined(_WIN32)
	if (setlocale(LC_CTYPE, "C.UTF-8") == NULL)
	{
		(void)setlocale(LC_CTYPE, "");
	}
#endif
	sys_atomic_store_u32(&pf.running, 1);
	pf.encode_png = begin.encode_png;
	pf.titlebar_insets = begin.titlebar_insets;
	pf.global_menu = begin.global_menu;
	pf.native_pass = begin.pass;
	pf.format_time = begin.format_time;

	/* The faces: the application's families, and the platform's where it named none. */
	pf.fonts = config->fonts;
	if (pf.fonts.text.len == 0)
	{
		pf.fonts.text = begin.fonts.text;
	}
	if (pf.fonts.code.len == 0)
	{
		pf.fonts.code = begin.fonts.code;
	}
	if (pf.fonts.icons.len == 0 && pf.fonts.icon_font.len == 0)
	{
		pf.fonts.icons = begin.fonts.icons;
	}
	if (pf.fonts.size <= 0)
	{
		pf.fonts.size = 16;
	}
	pf.appearance = pf_system_appearance();
	pf.last_input_ns = pf_now_ns();

	status = pf_mailbox_open();
	if (status == DD_OK)
	{
		status = pf_text_begin();
	}
	if (status == DD_OK)
	{
		status = pf_raster_begin();
	}
	if (status == DD_OK)
	{
		pf_ui_begin();
		draw_textures_config textures;
		memset(&textures, 0, sizeof textures);
		textures.slots = PF_TEXTURE_SLOTS;
		textures.alloc = pf_alloc();
		status = draw_textures_create(&textures, pf_alloc(), &pf.textures);
	}
	/* An agent's session, where the command line asks for one, is made before the application starts, so the windows it
	   opens are the session's to keep out of sight. */
	if (status == DD_OK)
	{
		status = pf_session_begin();
	}
	if (status != DD_OK)
	{
		teardown();
		return status;
	}
	if (step_ns != 0)
	{
		pf.step_ns = step_ns;
		pf.next_step_ns = pf_now_ns() + step_ns;
	}

	if (app->start != NULL)
	{
		pf_start start;
		memset(&start, 0, sizeof start);
		start.args = pf.args;
		start.name = pf.config.name;
		start.agent = pf.session_wanted;
		pf_busy_enter();
		status = app->start(app->ctx, &start);
		pf_busy_leave();
		if (status != DD_OK)
		{
			/* Stop is called for every run start was called for: it undoes what start made before it failed. */
			app_stop();
			teardown();
			return status;
		}
	}
	/* A startup that rejected the command line has already set the exit code. */
	if (sys_atomic_load_u32(&pf.quit_flag) != 0)
	{
		return DD_OK;
	}
	/* A session reads its client's lines from here on; a tool is called once, and the run ends with what it answers. */
	status = pf_session_serve();
	if (status != DD_OK)
	{
		app_stop();
		teardown();
		return status;
	}
	return DD_OK;
}

int pf_end(void)
{
	if (!pf_is_running())
	{
		return (int)(int32_t)sys_atomic_load_u32(&pf.exit_code);
	}
	LD_CHECK(pf_is_ui_thread());
	/* Inside the loop - a callback of a pass, start or stop - the run is not ended under the code that is running: it
	   is asked to end, and ends at the pf_end that follows the loop's. */
	if (pf.in_pass || pf.busy != 0)
	{
		sys_atomic_store_u32(&pf.quit_flag, 1);
		pf_native_wake();
		return (int)(int32_t)sys_atomic_load_u32(&pf.exit_code);
	}
	/* The windows are still open while the application stops, so it can read what it must save of them. */
	app_stop();
	const int code = (int)(int32_t)sys_atomic_load_u32(&pf.exit_code);
	teardown();
	return code;
}

int pf_run(const pf_config* config, const pf_app* app)
{
	if (pf_begin(config, app) != DD_OK)
	{
		return 1;
	}
	if (pf_native_run_loop() == DD_UNSUPPORTED)
	{
		while (pf_pump(PF_WAIT_FOREVER))
		{
		}
	}
	return pf_end();
}
