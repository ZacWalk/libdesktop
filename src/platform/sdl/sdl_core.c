// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the SDL backend's core: the process made ready - SDL's video, the hints, the headless driver where there is
// no display - and the loop's wait. The loop is SDL's main callbacks at "waitevent": SDL waits for an event, hands each
// to sdl_handle_event, then iterates, which runs one pass of the shared loop; a timer SDL runs on a thread of its own
// ends the wait at the loop's next deadline, and pf_native_wake ends it from any thread. Where a caller pumps by hand -
// the tests, an agent's tool - pf_native_wait does what SDL's callbacks do. It is fenced: it calls the system.

#include "sdl_internal.h"

#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>

#include <stdio.h>
#include <string.h>

sdl_state sdl;
sdl_waking sdl_waker;

/* ---- Helpers ----------------------------------------------------------------------------------------------------- */

void sdl_cstr(sdl_chars room, dd_string text)
{
	if (room.len == 0)
	{
		return;
	}
	char* const out = room.p;
	size_t len = text.len < room.len - 1 ? text.len : room.len - 1;
	/* Never in the middle of a UTF-8 sequence: back over its continuation bytes to the first of them. */
	while (len < text.len && len > 0 && (text.p[len] & 0xc0u) == 0x80u)
	{
		--len;
	}
	if (len != 0)
	{
		memcpy(out, text.p, len);
	}
	out[len] = 0;
}

pf_native* sdl_native_of(SDL_WindowID id)
{
	SDL_Window* window = id != 0 ? SDL_GetWindowFromID(id) : NULL;
	if (window == NULL)
	{
		return NULL;
	}
	return (pf_native*)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDLB_PROP_NATIVE, NULL);
}

uint32_t sdl_report(pf_native* native, const pf_event* event)
{
	if (native != NULL && (native->dead || native->window == NULL))
	{
		return 0;
	}
	return pf_core_event(native != NULL ? native->window : NULL, event);
}

uint32_t sdl_report_simple(pf_native* native, pf_event_kind kind, bool flag)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = (uint8_t)kind;
	e.flag = flag;
	return sdl_report(native, &e);
}

void sdl_report_size(pf_native* native)
{
	(void)sdl_report_simple(native, PF_EV_SIZE, false);
}

void sdl_report_expose(pf_native* native)
{
	(void)sdl_report_simple(native, PF_EV_EXPOSE, false);
}

void sdl_report_system(uint32_t what)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_SYSTEM;
	e.value = what;
	(void)sdl_report(NULL, &e);
}

/* ---- Waking ------------------------------------------------------------------------------------------------------ */

/* One wake queued is enough: the event that carries it clears the flag as the loop takes it, before the pass that reads
   what made the wake. A post after the clear queues another, and one before it is read by that pass. A thread is
   counted while it is here, and the run's end clears the event type and then waits for none to be: a wake that read
   the type pushes its event before SDL goes, and one after reads 0 and pushes nothing. */
void sdl_wake(void)
{
	(void)sys_atomic_add_u32(&sdl_waker.wakers, 1);
	const uint32_t type = sys_atomic_load_u32(&sdl_waker.event);
	if (type != 0 && sys_atomic_exchange_u32(&sdl_waker.pending, 1) == 0)
	{
		SDL_Event event;
		SDL_zero(event);
		event.type = type;
		if (!SDL_PushEvent(&event))
		{
			sys_atomic_store_u32(&sdl_waker.pending, 0);
		}
	}
	(void)sys_atomic_add_u32(&sdl_waker.wakers, UINT32_MAX);
}

void pf_native_wake(void)
{
	sdl_wake();
}

/* The timer runs on a thread of SDL's. It only wakes the loop: everything else happens on the loop's own. */
static Uint64 SDLCALL wake_timer(void* userdata, SDL_TimerID id, Uint64 interval_ns)
{
	(void)userdata;
	(void)interval_ns;
	uint32_t expected = (uint32_t)id;
	(void)sys_atomic_compare_exchange_u32(&sdl_waker.active_timer, &expected, 0);
	sdl_wake();
	return 0;
}

static void timer_remove(void)
{
	if (sdl.timer != 0)
	{
		(void)SDL_RemoveTimer(sdl.timer);
		uint32_t expected = (uint32_t)sdl.timer;
		(void)sys_atomic_compare_exchange_u32(&sdl_waker.active_timer, &expected, 0);
		sdl.timer = 0;
	}
}

/* The wait ends in ms milliseconds, or at once for 0, or never for PF_WAIT_FOREVER. A timer still armed for no later
   than that is kept: it wakes the loop in time, and one that wakes it early costs a pass that arms it again. Only a
   later deadline - or none, after one fired - arms one anew, so a steady frame or step rate does not take SDL's timer
   lock twice a pass. One whose time has passed is not kept: it may have fired before its id was stored below, which
   leaves it looking armed for good. */
static void arm_timer(uint32_t ms)
{
	if (ms == 0)
	{
		sdl_wake();
		return;
	}
	if (ms == PF_WAIT_FOREVER)
	{
		return;
	}
	const bool armed = sdl.timer != 0 && sys_atomic_load_u32(&sdl_waker.active_timer) == (uint32_t)sdl.timer;
	const uint64_t now_ns = sys_monotonic_ns();
	const uint64_t deadline_ns = now_ns + (uint64_t)ms * UINT64_C(1000000);
	if (armed && sdl.timer_deadline_ns > now_ns && sdl.timer_deadline_ns <= deadline_ns)
	{
		return;
	}
	timer_remove();
	sdl.timer = SDL_AddTimerNS((Uint64)ms * UINT64_C(1000000), wake_timer, NULL);
	if (sdl.timer != 0)
	{
		sdl.timer_deadline_ns = deadline_ns;
		sys_atomic_store_u32(&sdl_waker.active_timer, (uint32_t)sdl.timer);
	}
}

/* ---- Starting and ending a run ----------------------------------------------------------------------------------- */

/* The names SDL gives the application: its own, and the id the window system groups its windows by. */
static void name_application(const pf_config* config)
{
	char name[128];
	char id[128];
	sdl_cstr(sdl_chars_make(name, sizeof name), config->name);
	if (config->app_id.len != 0)
	{
		sdl_cstr(sdl_chars_make(id, sizeof id), config->app_id);
	}
	else
	{
		/* The stem: the name's lower-case letters and digits, as Windows' class name is made. */
		size_t n = 0;
		for (size_t i = 0; i < config->name.len && n + 1 < sizeof id; ++i)
		{
			const uint8_t c = config->name.p[i];
			if (c >= 'A' && c <= 'Z')
			{
				id[n++] = (char)(c - 'A' + 'a');
			}
			else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
			{
				id[n++] = (char)c;
			}
		}
		id[n] = 0;
	}
	if (name[0] != 0)
	{
		(void)SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING, name);
	}
	if (id[0] != 0)
	{
		(void)SDL_SetHint(SDL_HINT_APP_ID, id);
	}
}

/* SDL_Quit forgets the hints, so they are set before each start. */
static void set_hints(const pf_config* config)
{
	name_application(config);
	/* SDL holds the screen saver off from its start unless told otherwise; an application asks for that with
	   pf_keep_awake. */
	(void)SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
	/* The application decides what the last window's closing means, as it does everywhere else. */
	(void)SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
	/* Main callbacks iterate only after an event: the loop's own deadlines wake it. */
	(void)SDL_SetHint(SDL_HINT_MAIN_CALLBACK_RATE, "waitevent");
}

void sdl_log(const char* context, const char* message)
{
	sys_log* log = pf_log();
	if (log != NULL)
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr(context), dd_string_cstr(message));
	}
}

/* An allocator that refuses everything, for an arena made outside a run. */
static void* refuse_alloc(void* ctx, size_t size)
{
	(void)ctx;
	(void)size;
	return NULL;
}

static void refuse_free(void* ctx, void* p, size_t size)
{
	(void)ctx;
	(void)p;
	(void)size;
}

static const dd_allocator refusing = {refuse_alloc, refuse_free, NULL};

void sdl_arena(dd_arena* arena, size_t chunk)
{
	const dd_allocator* alloc = pf_core_alloc();
	dd_arena_init_growable(arena, alloc != NULL ? alloc : &refusing, chunk);
}

/* A failure that ends a start, where it is read: the log, and standard error for a program that has one. */
static void print_error(const char* what)
{
	char text[320];
	(void)snprintf(text, sizeof text, "%s: %.250s", what, SDL_GetError());
	sdl_log("sdl_core", text);
	(void)fprintf(stderr, "%s\n", text);
	(void)fflush(stderr);
}

/* Whether the command line asks for an agent session or a tool - -mcp, -tool:name - as ui's agent reads it. Such a run
   needs no screen. The loop has the command line by now: the application's, or the process's. */
static bool agent_wanted(const pf_config* config)
{
	ui_agent_command_line line;
	ui_agent_command_line_parse(config->args, &line);
	return ui_agent_command_line_wanted(&line);
}

/* The system's one menu bar shows the menu of the window the loop tells it for - macOS's: set as
   pf_native_begin.global_menu only where the system has such a bar (PF_CAP_GLOBAL_MENU), so that Linux's menu bar stays
   in the window, where ui draws it. */
static void sdl_global_menu(pf_native* native, const pf_menu_bar* bar)
{
	sdl_os_global_menu(native, bar);
}

/* The backend's own work at the start of each pass: what a dialog answered on another thread is handed over here. */
static void sdl_pass(uint64_t now_ns)
{
	(void)now_ns;
	sdl_dialogs_pass();
}

dd_status pf_native_begin_run(pf_native_begin* begin)
{
	memset(&sdl, 0, sizeof sdl);
	sdl.gpu_allowed = begin->render != PF_RENDER_SOFTWARE;
	const pf_config* config = begin->config;
	sdl_cstr(sdl_chars_make(sdl.name, sizeof sdl.name), config->name);

	set_hints(config);
	bool started = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
	if (!started && agent_wanted(config))
	{
		/* An agent session needs no screen: without a display its windows are SDL's offscreen ones. A driver the
		   environment names does not stand in its way. */
		SDL_Quit();
		set_hints(config);
		(void)SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, sdl_os_headless_driver(), SDL_HINT_OVERRIDE);
		started = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
	}
	if (!started)
	{
		print_error("Cannot open a display");
		SDL_Quit();
		memset(&sdl, 0, sizeof sdl);
		return DD_IO;
	}
	sdl.video = true;
	sdl_primary_hz_refresh();
	const char* driver = SDL_GetCurrentVideoDriver();
	(void)snprintf(sdl.driver, sizeof sdl.driver, "%s", driver != NULL ? driver : "");
	sdl.headless = strcmp(sdl.driver, "offscreen") == 0 || strcmp(sdl.driver, "dummy") == 0;
	/* A frame drawn by the CPU goes to the window through the driver's own framebuffer where it has one - X11's shared
	   memory, the offscreen driver's - rather than through a texture of an OpenGL renderer that SDL would set up on its
	   own: a headless run wants no GL stack, and the window systems that have no framebuffer of their own - Wayland,
	   Cocoa - have no other way. */
	if (strcmp(sdl.driver, "offscreen") == 0 || strcmp(sdl.driver, "x11") == 0)
	{
		(void)SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
	}
	/* The last step that can fail comes before anything outside SDL is set up, so a failure has only SDL to undo. */
	const uint32_t wake_event = SDL_RegisterEvents(1);
	if (wake_event == 0)
	{
		SDL_Quit();
		memset(&sdl, 0, sizeof sdl);
		return DD_NO_MEMORY;
	}
	sdl_os_video_begin(sdl.driver);
	sys_atomic_store_u32(&sdl_waker.pending, 0);
	sys_atomic_store_u32(&sdl_waker.event, wake_event);
	sdl_clipboard_begin();
	sdl_os_fonts(&begin->fonts);
	/* The screenshots the agent writes are compressed by SDL's own PNG writer. */
	begin->encode_png = sdl_encode_png;
	begin->titlebar_insets = sdl_os_titlebar_insets_hook();
	if ((sdl_os_caps() & PF_CAP_GLOBAL_MENU) != 0)
	{
		begin->global_menu = sdl_global_menu;
	}
	begin->pass = sdl_pass;
	sdl.appearance = pf_system_appearance();
	sdl.appearance_known = true;
	sdl.begun = true;
	return DD_OK;
}

void pf_native_end_run(void)
{
	if (!sdl.video)
	{
		return;
	}
	/* No more wakes, from this thread or another, before SDL goes: the type is cleared, and a wake that read it before
	   has pushed its event by the time none is under way. */
	sys_atomic_store_u32(&sdl_waker.event, 0);
	timer_remove();
	while (sys_atomic_load_u32(&sdl_waker.wakers) != 0)
	{
		sys_thread_yield();
	}
	sdl_clipboard_end();
	/* The services' state goes while SDL's subsystems are still up. */
	sdl_dialogs_end();
	sdl_audio_end();
	sdl_shell_end();
	sdl_os_menu_end();
	sdl_gpu_end();
	for (int i = 0; i < SDLB_CURSOR_COUNT; ++i)
	{
		if (sdl.cursors[i] != NULL)
		{
			SDL_DestroyCursor(sdl.cursors[i]);
		}
	}
	/* Inside SDL's AppQuit, SDL quits itself once it returns. */
	if (!sdl.in_app_quit)
	{
		SDL_Quit();
	}
	memset(&sdl, 0, sizeof sdl);
}

dd_status pf_native_args(dd_arena* arena, dd_view_string* out)
{
	return sdl_os_args(arena, out);
}

dd_status pf_native_text_host(draw_text_host* host)
{
	return sdl_os_text_host(host);
}

void pf_native_text_host_free(draw_text_host* host)
{
	sdl_os_text_host_free(host);
}

/* ---- The loop ---------------------------------------------------------------------------------------------------- */

static SDL_AppResult SDLCALL app_init(void** state, int argc, char** argv)
{
	(void)state;
	(void)argc;
	(void)argv;
	sdl.callbacks = true;
	/* SDL waits for an event before its first iteration: this is the one that lets the loop have its first pass at
	   once. */
	sdl_wake();
	return SDL_APP_CONTINUE;
}

static SDL_AppResult SDLCALL app_event(void* state, SDL_Event* event)
{
	(void)state;
	sdl_handle_event(event);
	return SDL_APP_CONTINUE;
}

/* One pass - which carries the agent's tick, and answers whether the run goes on - and the next wake: at the loop's own
   next deadline, at once while it has more to do, or never. */
static SDL_AppResult SDLCALL app_iterate(void* state)
{
	(void)state;
	if (!pf_pump(0))
	{
		return SDL_APP_SUCCESS;
	}
	arm_timer(pf_core_wait_ms());
	return SDL_APP_CONTINUE;
}

/* Called before SDL ends, which closes every window and every subsystem: the run is ended here, so the windows go while
   SDL is whole. pf_run's own end then finds it ended and answers the exit code. */
static void SDLCALL app_quit(void* state, SDL_AppResult result)
{
	(void)state;
	(void)result;
	sdl.callbacks = false;
	sdl.in_app_quit = true;
	(void)pf_end();
	sdl.in_app_quit = false;
}

dd_status pf_native_run_loop(void)
{
	(void)SDL_SetHint(SDL_HINT_MAIN_CALLBACK_RATE, "waitevent");
	const int code = SDL_EnterAppMainCallbacks(0, NULL, app_init, app_iterate, app_event, app_quit);
	return code == 0 ? DD_OK : DD_IO;
}

/* Dispatches what the system has for the application, a pump at a time: the first report is waited for, and the rest
   taken for at most one frame, so a burst of input does not starve the loop's other work. */
bool pf_native_wait(uint32_t timeout_ms)
{
	/* Under SDL's callbacks, SDL has taken what the system reported and hands it over itself. */
	if (sdl.callbacks)
	{
		return true;
	}
	SDL_Event event;
	if (timeout_ms != 0)
	{
		const Sint32 wait = timeout_ms == PF_WAIT_FOREVER      ? -1
		                    : timeout_ms > (uint32_t)INT32_MAX ? INT32_MAX
		                                                       : (Sint32)timeout_ms;
		if (SDL_WaitEventTimeout(&event, wait))
		{
			sdl_handle_event(&event);
		}
	}
	else
	{
		SDL_PumpEvents();
	}
	const uint64_t started = sys_monotonic_ns();
	while (SDL_PollEvent(&event))
	{
		sdl_handle_event(&event);
		if (sys_monotonic_ns() - started >= (uint64_t)SDLB_DISPATCH_BUDGET_NS)
		{
			break;
		}
	}
	return true;
}
