// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application and its loop. An application is three functions - start, step, stop - and the configuration
// that names it and gives it its allocator; pf_run drives one loop that routes what the system reports to each window's
// ui, hands posted work and timers to the views they are for, runs the game's fixed step, draws what changed and
// presents it, and waits on the system when nothing does. Everything the platform keeps comes from the application's
// allocator. Nothing nests: a dialog is a window and its answer an event. Agent mode is the same loop with its input
// from a session. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_APP_H
#define LIBDESKTOP_PLATFORM_APP_H

#include "libdesktop/base.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/command.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Names ------------------------------------------------------------------------------------------------------- */

enum
{
	/* The longest pf_config.name, in bytes: the stem of the log's file name must fit a file name with ".previous.log"
	   after it. */
	PF_NAME_MAX = 200
};

/* The key of no window. A window's key is any other number the application chooses when it opens the window. */
static const uint64_t PF_NO_WINDOW = 0;

/* A wait with no end: pf_pump's timeout, an audio output's wait. */
static const uint32_t PF_WAIT_FOREVER = UINT32_MAX;

/* ---- The application --------------------------------------------------------------------------------------------- */

/* How a window is drawn where it does not say. */
typedef enum pf_render
{
	/* Direct3D or the GPU where the system has one that works, and the CPU rasteriser otherwise - and from then on, for
	   a window whose device is lost. The next run is a recovery session, which draws on the CPU alone: the crash guard
	   (a marker in pf_settings(), section "crash", name gpu_render_active) is set while the GPU is first made, cleared
	   by the first frame it presents and left set by a device lost, and a run that finds it left set by one that
	   crashed sets the GPU aside and says so in the log; its clean end lets the GPU back. An agent session leaves the
	   marker alone. */
	PF_RENDER_AUTO = 0,
	/* The CPU rasteriser everywhere: the same pixels on every machine. */
	PF_RENDER_SOFTWARE,
	/* Software by default. Consume -cpu/--cpu and -gpu/--gpu before "--" in the command line; the last wins.
	   GPU requests PF_RENDER_AUTO, retaining software fallback and the crash guard. */
	PF_RENDER_SOFTWARE_DEFAULT
} pf_render;

/* The faces the windows' text is set in. Zero is the system's own. A family is a CSS list - "Calibri, Segoe UI" -
   resolved to the first family the system has. */
typedef struct pf_fonts
{
	dd_string text;  /* the body, dialog and title faces */
	dd_string code;  /* the code face */
	dd_string icons; /* an installed family whose code points are the icon indices; or, with icon_font, its name */
	dd_view_u8
		icon_font; /* the application's icon font file, which must outlive the run; empty: icons names a family */
	int32_t size;  /* the body text's em size in pixels at scale 1; 0: 16 */
} pf_fonts;

/* Where the application keeps what it writes from one run to the next: its settings - the crash guard's markers among
   them - and its log. */
typedef enum pf_data_place
{
	/* As sys names them: the log in the folder the running program is in where that is writable (not on macOS), else in
	   the data folder; the settings in the registry key Software\<name> where it exists (Windows), else <stem>.ini in
	   the data folder. */
	PF_DATA_SYSTEM = 0,
	/* A portable application's: <stem>.ini and <stem>.log in the folder the running program is in where that is
	   writable, else in the data folder - the registry is not used. */
	PF_DATA_BESIDE_PROGRAM,
	/* <stem>.ini and <stem>.log in pf_config.data_folder - a profile the user named, a folder of a test's own - the
	   registry not used. */
	PF_DATA_FOLDER
} pf_data_place;

/* What names the application and how it runs. Zero is the default of every field but alloc. The platform copies what it
   keeps, into memory from alloc. */
typedef struct pf_config
{
	/* The application's name, as a person reads it: its log, settings and folders are named from it - its lower case is
	   the stem of the files - and the platform names nothing else. At most PF_NAME_MAX bytes: pf_begin fails with
	   DD_INVALID_ARGUMENT for a longer one. Empty: the application has no files - its log is kept in memory alone and
	   its settings for the run. */
	dd_string name;
	/* What the window system calls it: Wayland's app_id, X11's WM_CLASS, a Windows application user model id. Empty:
	   the stem. */
	dd_string app_id;
	/* The command line, program first, in UTF-8. Empty: the process's own. pf_start omits consumed renderer switches. */
	dd_view_string args;
	/* The application's allocator: every block the platform makes - its own state, each window's, the mailbox, the text
	   engine's caches, textures, the packed results it hands out - comes from it and goes back to it when it ends. It
	   is called on the loop's thread, on sys's pool while a frame is rasterised - each band's arena grows there - and
	   by whatever worker makes a block to post: it must be safe from any thread, as sys_heap_allocator() is. Required;
	   it must outlive the run. */
	const dd_allocator* alloc;
	/* The application's tables: what every window's ui reads its strings, commands, menus and theme from
	   (ui/command.h). They must outlive the run. Their theme is the windows' own where it names one; where it names
	   none, each window's follows the system's appearance, dark or light. Null: no strings, commands or menus. */
	const ui_app_def* ui;
	/* What the application tells the agent that only it knows - its own tools, topics, its make_window (ui/agent.h).
	   Null: the generic tools alone. It must outlive the run. */
	const ui_agent_app* agent;
	/* A game's fixed step: pf_app.step is called at this many steps a second, at most five at once - a stall is
	   dropped, not caught up. 0: never. pf_step_rate changes it while the run goes, to a rate that need not be
	   whole. */
	uint32_t steps_per_second;
	uint32_t render; /* pf_render */
	/* Set: the loop goes on when the last window has closed, until pf_quit. Clear: the last window's closing ends
	   it. */
	bool keep_running;
	pf_fonts fonts;
	/* Where the settings and the log are kept: a pf_data_place. Only PF_DATA_FOLDER takes data_folder - an absolute
	   path in UTF-8, made, with its parents, where it is missing - and any place but the system's needs a name to name
	   its files from: pf_begin fails with DD_INVALID_ARGUMENT for a place that is none, a folder that is missing or not
	   absolute, or a folder given to another place. A folder that cannot be made or written is no failure of the run:
	   the log has no file and the settings are held in memory. */
	uint32_t data_place;
	dd_string data_folder;
	/* Set: crash reports (sys/crash.h) are written to the data folder while the run goes - each one the next start
	   finds with sys_crash_list_pending - and a broken invariant (LD_CHECK) is named in the report of the abort after
	   it. The log says where they go, or why they do not; a reporter that cannot be installed is no failure of the run.
	   An agent session and an application with no name have none. */
	bool crash_reports;
	/* With crash_reports: no report is written - a Store package's crashes reach its publisher through Windows Error
	   Reporting - and crash_notify is still told of a crash. */
	bool crash_notify_only;
	/* A report's "build-id:" line. Empty: the program's own where the system names one (Windows: the PDB's), else
	   none. */
	dd_string build_id;
	/* Told of a crash on the reporter's thread once the report is written (sys_crash_notify_fn), with crash_ctx. Null:
	   nothing is. */
	sys_crash_notify_fn crash_notify;
	void* crash_ctx;
} pf_config;

/* What start is told. */
typedef struct pf_start
{
	dd_view_string args; /* the command line, program first, as pf_config.args gave it or the process was started */
	dd_string name;      /* pf_config.name */
	/* The command line asks for an agent's session (-mcp) or a tool called once (-tool:): the windows the application
	   opens are kept out of sight unless the session says otherwise, and the run ends when the client goes. */
	bool agent;
} pf_start;

/* The application: its state, and what the loop asks of it. Every function is called on the loop's thread, never inside
   another, and each may be null. What the user does reaches the application's views, through their callbacks; what its
   workers finish reaches them through pf_post. */
typedef struct pf_app
{
	void* ctx;
	/* The command line: the application opens its first window here - pf_window_open - shows its views and starts its
	   workers. Anything but DD_OK ends the run without a loop - stop is called first, as for any run start was called
	   for - and pf_run returns 1. */
	dd_status (*start)(void* ctx, const pf_start* start);
	/* A game's fixed step, at pf_config.steps_per_second. A step changes the application's state; the views it shows
	   are told with ui_update, as any change is. */
	void (*step)(void* ctx);
	/* The loop has ended - the last window closed, pf_quit was called, or the session ends - or start failed: called
	   once for every run start was called for, before the platform closes any window still open, so the application
	   can save what it must - pf_window_get's placement - and undo what a start that failed made before it failed. The
	   application's workers must be stopped by the time it returns: nothing it posts or allocates through the platform
	   may outlive the run. */
	void (*stop)(void* ctx);
} pf_app;

/* Names the application, takes its allocator and runs it: pf_begin, pf_pump until it ends, pf_end. Returns the exit
   code pf_quit gave, or 1 where start failed or the platform could not begin. A process's main is `return
   pf_run(&config, &app);`. */
int pf_run(const pf_config* config, const pf_app* app);

/* The loop in three parts, for whatever owns the thread otherwise: a test, an agent's tool that waits, a host that
   pumps beside work of its own. pf_begin makes the platform ready - the system, the text engine, the rasteriser's
   threads, the agent's session where the command line asks for one - and calls start; it fails with start's status or
   the system's, having undone what it made. DD_EXISTS while a run is going, DD_INVALID_ARGUMENT for a configuration
   with no allocator or a pf_config.steps_per_second of more than a billion. pf_pump runs one pass of the loop and
   answers whether it goes on. pf_end ends the run - stop, every window closed (each view hears it), everything the
   platform made given back - and returns the exit code, which it answers again when called once the run has ended.
   Called inside the loop - from a callback of a pass, a view's event, start or stop - it only asks the run to end, as
   pf_quit does with the exit code so far, and returns that code: the run ends at the pf_end that follows the loop's
   end, pf_run's own. One run at a time. */
dd_status pf_begin(const pf_config* config, const pf_app* app);
/* One pass: what the system reported is routed, posted work and due timers are handed to their views, steps run, and
   every window with something to show draws and presents it. When nothing is waiting it waits on the system for at most
   timeout_ms - 0 never waits, PF_WAIT_FOREVER until something happens - and wakes earlier for a timer, a step or a
   frame that comes due. False once pf_quit has been called or the system asked the application to end. */
bool pf_pump(uint32_t timeout_ms);
int pf_end(void);

/* Asks the loop to end once the pass it is in is done: pf_pump then returns false, and pf_run's exit code is code. Any
   thread. */
void pf_quit(int code);
/* Whether a run has begun and not ended. */
bool pf_is_running(void);
/* Whether the calling thread is the one that began the run: the only one that may call the platform but where a call
   says otherwise. */
bool pf_is_ui_thread(void);

/* The allocator the run was given, for what the platform hands over and the application gives back - a posted block, a
   dialog's answer. Null outside a run. What it answers stays valid after the run ends, until the next pf_begin: a
   block a refused post leaves with the caller can still be given back through it. */
const dd_allocator* pf_allocator(void);

/* The text cache every window of the run measures and lays out through, over the system's text engine: for an
   application's own text outside a paint - a document laid out before it is drawn. Null outside a run, or where the
   text engine could not be made. */
draw_text_cache* pf_text_cache(void);

/* ---- The application's log and settings -------------------------------------------------------------------------- */

/* The application's log, which the platform owns so that everything a run holds - the application's workers, the
   backends, the agent's session - writes one file. pf_begin opens it before start, named from pf_config.name:
   <stem>.log in the folder the running program is in where that is writable (not on macOS), else in the application's
   data folder - or where pf_config.data_place says - the file the last run left having been moved to
   <stem>.previous.log first. With no name the log has no file. A line is sys's - sys_log_write(pf_log(),
   SYS_LOG_MESSAGE, context, message) - from any thread. An agent's session hears every line the file gets. Never null
   from before start until after stop; null outside a run. */
sys_log* pf_log(void);

/* The application's settings: one store, named from pf_config.name - on Windows the registry key Software\<name> where
   it exists, else <stem>.ini in the application's data folder; elsewhere <stem>.ini there; or, where
   pf_config.data_place says, <stem>.ini in the folder it names - made by pf_begin and ended with the run, so any thread
   may use it. An agent's session keeps what it sets in memory over that store, which it reads and never writes, so
   nothing a session does changes what the user's next start finds. Where there is no name, or the store cannot be
   opened (the failure is in the log), they are held in memory for the run. The crash guards are kept here, in the
   section "crash": the platform's for the GPU (see pf_render), and hardware video decoding's - hw_decode_active - which
   is the decoder's own, through sys_guard_*. Null outside a run. */
sys_settings* pf_settings(void);

/* The application's data folder - where its settings file lives, and where it keeps what it needs from one run to the
   next - named from pf_config.name as sys names it (Windows: %LOCALAPPDATA%\<name>; elsewhere the data home's folder of
   that name), made where it is missing, and written into storage as UTF-8 with no trailing separator: *folder is a view
   of it. Where pf_config.data_place says otherwise it is the folder the settings and the log are in. DD_NOT_FOUND where
   the application has no name or no run is going, DD_TOO_SMALL where storage cannot hold the path, and sys's status
   where the folder cannot be made. Any thread. */
dd_status pf_app_data_folder(dd_slice_u8 storage, dd_string* folder);

/* ---- The game's step --------------------------------------------------------------------------------------------- */

/* Sets the rate of the game's fixed step while the run goes - a speed menu's - in steps a second, which need not be
   whole (20.8, 31.25); pf_config.steps_per_second is where it begins. The next step is one step from now: none is made
   up for the time before the change, and a step that asks for the change is not run again for it. 0 stops the steps
   until a rate is given again. DD_INVALID_ARGUMENT for a rate that is negative, not a number or more than a billion a
   second, DD_NOT_FOUND when no run is going. The loop's thread. */
dd_status pf_step_rate(double steps_per_second);

#ifdef __cplusplus
}
#endif

#endif
