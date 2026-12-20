// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what platform's suites share. A fixture that is the application - its start, step and stop functions the
// test's, what happens counted - and the test view every window it opens shows: a heading, a button, a check, an edit
// and a canvas, whose callback records what it hears. Helpers pump the loop until something has happened, find a
// control's centre in a window's pixels, and give a window the input a person would through pf_window_input. The
// windows the suites open are offscreen: real windows the desktop never shows - cloaked on Windows, SDL's offscreen
// driver elsewhere. What a suite asks of the system itself - the keyboard coming, a close asked for - is a backend's
// helper, at the end. C17.

#ifndef LIBDESKTOP_PLATFORM_TESTS_H
#define LIBDESKTOP_PLATFORM_TESTS_H

#include "dd_test.h"
#include "libdesktop/platform.h"
#include "libdesktop/platform/backend.h"
#include "libdesktop/sys.h"
#include "libdesktop/ui.h"
#include "sys/sys_test_temp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- The suites ------------------------------------------------------------------------------------------------- */

extern const dd_test_suite pt_loop_suite;
extern const dd_test_suite pt_post_suite;
extern const dd_test_suite pt_data_suite;
extern const dd_test_suite pt_window_suite;
extern const dd_test_suite pt_ui_suite;
extern const dd_test_suite pt_present_suite;
extern const dd_test_suite pt_services_suite;
extern const dd_test_suite pt_audio_suite;
extern const dd_test_suite pt_image_suite;
extern const dd_test_suite pt_agent_suite;
extern const dd_test_suite pt_guard_suite;
/* The backend's own: Windows' messages, Direct3D, WIC, the endpoints and UI Automation; or SDL's events and SDL_GPU. */
extern const dd_test_suite pt_backend_suite;
extern const dd_test_suite pt_backend_gpu_suite;
extern const dd_test_suite pt_backend_image_suite;
extern const dd_test_suite pt_backend_access_suite;

/* The child processes the agent and services suites start: this program, with the first argument naming the child. Each
   returns the process's exit code. */
int pt_agent_child_main(int argc, char** argv);
int pt_agent_tool_child_main(int argc, char** argv);
int pt_agent_session_child_main(int argc, char** argv);
int pt_agent_log_child_main(int argc, char** argv);
int pt_services_clipboard_child_main(int argc, char** argv);

/* ---- The fixture ------------------------------------------------------------------------------------------------ */

enum
{
	PT_MAIN = 1,
	/* How long a test waits, at most, for what is bound to happen: a frame, a worker's post, a child's answer. A minute
	   is an age for any of them, and a machine running every other build is slow, not wrong. */
	PT_PATIENCE_MS = 60000,
	PT_HEARD = 1024,
	PT_VIEWS = 8,
	PT_TEXT = 256,
	PT_EDIT_BYTES = 128
};

/* The test view's controls. */
enum
{
	PT_ID_LABEL = 1,
	PT_ID_BUTTON,
	PT_ID_CHECK,
	PT_ID_EDIT,
	PT_ID_CANVAS
};

/* The slot every window's test view is shown in, and the one a drawn caption's view is shown in above it. */
enum
{
	PT_SLOT = 1,
	PT_SLOT_CAPTION
};

/* The drawn caption's controls. */
enum
{
	PT_CAPTION_ROW = 1,
	PT_CAPTION_TITLE,
	PT_CAPTION_MINIMISE,
	PT_CAPTION_MAXIMISE,
	PT_CAPTION_CLOSE
};

/* The tally behind a lock: the platform takes memory from workers' threads too - a posted block, an audio ring - and
   the tally counts on one thread at a time. */
typedef struct pt_locked
{
	dd_allocator alloc; /* pass this */
	const dd_allocator* inner;
	sys_mutex lock;
} pt_locked;

void pt_locked_init(pt_locked* l, const dd_allocator* inner);

/* Room for a NUL-terminated string a test builds: its bytes and how many, the terminator's among them. */
typedef struct pt_chars
{
	char* p;
	size_t len;
} pt_chars;

static inline pt_chars pt_chars_make(char* p, size_t len)
{
	pt_chars c;
	c.p = p;
	c.len = len;
	return c;
}

/* One event a test view heard. */
typedef struct pt_heard
{
	uint64_t window; /* the key of the window whose view heard it */
	uint16_t type;   /* ui_event_type */
	uint16_t via;
	uint32_t id;
	uint64_t item;
	int64_t value;
	double number;
	uint64_t token; /* UI_EV_POSTED */
	uint64_t generation;
	size_t text_len; /* the text, or a posted payload, as far as it fits */
	char text[PT_TEXT];
} pt_heard;

struct pt_fixture;

/* What a canvas of a test view paints, into the recorder of its paint event: the test's own. view is the view the
   canvas is in. */
typedef void pt_paint_fn(struct pt_fixture* f, uint64_t window, const ui_view* view, const ui_paint_event* paint);

/* The view every window the fixture opens shows. The canvas grows to take the room below the controls. */
typedef struct pt_view
{
	ui_view view;
	ui_label_state label;
	ui_button_state button;
	ui_check_state check;
	ui_edit_state edit;
	ui_canvas_state canvas;
	char edit_text[PT_EDIT_BYTES];
	struct pt_fixture* f;
	uint64_t window;
	bool used;
} pt_view;

/* A view that is a canvas alone, filling its slot: what a suite draws known pixels with. */
typedef struct pt_canvas_view
{
	ui_view view;
	ui_canvas_state canvas;
	struct pt_fixture* f;
	uint64_t window;
	bool used;
} pt_canvas_view;

/* A drawn caption: its title, and buttons that run the window's minimise, maximise and close. */
typedef struct pt_caption_view
{
	ui_view view;
	ui_box_state row;
	ui_label_state title;
	ui_button_state minimise;
	ui_button_state maximise;
	ui_button_state close;
} pt_caption_view;

typedef struct pt_fixture
{
	dd_test* t;
	pt_locked locked;
	pf_app app;
	/* What the loop asks of the application; each may be null. */
	dd_status (*on_start)(struct pt_fixture* f, const pf_start* start);
	void (*on_step)(struct pt_fixture* f);
	void (*on_stop)(struct pt_fixture* f);
	/* What a view does with an event, after it is recorded; null: the default. */
	uint32_t (*on_event)(struct pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply);
	pt_paint_fn* paint;
	void* user;

	pf_start started; /* what start was told; its strings valid for the run */
	uint32_t starts;
	uint32_t steps;
	uint32_t stops;
	bool begun;
	bool may_close; /* what the views answer UI_Q_CLOSE: whether the window may close */
	uint32_t paints;

	/* The fixture's records - what was heard, the views its windows show - are in storage of the fixture's own, one set
	   for the one run a process can have, so that a fixture is small enough for a test's frame. pt_init clears them. */
	pt_heard* heard; /* PT_HEARD */
	uint32_t heard_count;
	uint32_t heard_dropped;

	pt_view* views;           /* PT_VIEWS */
	pt_canvas_view* canvases; /* PT_VIEWS */
	pt_caption_view* caption;
} pt_fixture;

/* Zeroes the fixture for test t, and the records it keeps: its allocator is the test's tally, behind a lock. */
void pt_init(pt_fixture* f, dd_test* t);
/* The configuration the fixture begins with where a test passes none: no name, the allocator, the software renderer. */
pf_config pt_config(const pt_fixture* f);
/* Begins a run with config (null: pt_config's), the fixture as the application. The status pf_begin answered. */
dd_status pt_begin(pt_fixture* f, const pf_config* config);
/* Ends the run, if one is going: pf_end's exit code. */
int pt_end(pt_fixture* f);

typedef bool pt_until_fn(pt_fixture* f, void* ctx);

/* Pumps the loop until fn holds or ms have passed: whether it held. The wait ends as soon as what it waits for has
   happened, so the limit only decides a test that has failed. */
bool pt_pump_until(pt_fixture* f, pt_until_fn* fn, void* ctx, uint32_t ms);
/* Pumps for ms, whatever happens - one pass at least. */
void pt_pump_for(pt_fixture* f, uint32_t ms);
/* Pumps until nothing more is owed: frames drawn, posts handed over. */
void pt_settle(pt_fixture* f);

/* Opens a window of key with flags (PF_WINDOW_OFFSCREEN added) at size in logical units, shows the test view in it, and
   lets it present its first frame. The status of what failed, or DD_TIMEOUT where no frame came. */
dd_status pt_open(pt_fixture* f, uint64_t key, uint32_t flags, ld_size size);
/* As pt_open, with a canvas view alone in the window: f->paint draws it. */
dd_status pt_open_canvas(pt_fixture* f, uint64_t key, uint32_t flags, ld_size size);
/* Opens a window of key with desc as it is, PF_WINDOW_OFFSCREEN added, showing the test view, without waiting for a
   frame. */
dd_status pt_open_desc(pt_fixture* f, uint64_t key, const pf_window_desc* desc);
/* Opens a window of key with a drawn caption (PF_WINDOW_DRAWN_CAPTION and flags) whose view is the fixture's caption,
   the test view below it, and lets it present its first frame. */
dd_status pt_open_caption(pt_fixture* f, uint64_t key, uint32_t flags, ld_size size);
/* The centre of a control of the fixture's caption, in its window's client pixels. */
bool pt_caption_centre(pt_fixture* f, uint32_t id, ld_point* out);
/* Shows the window's test view again in its slot - the same block, which hears UI_EV_CLOSED and UI_EV_OPENED - so that
   its generation rises. */
dd_status pt_reshow(pt_fixture* f, uint64_t key);
/* Shows another test view in a dialog over the window of key (ui_dialog_show), with UI_DIALOG_* flags: the view, or
   null. */
pt_view* pt_show_dialog(pt_fixture* f, uint64_t key, uint32_t flags);
/* The test view a window of key shows, or null. */
pt_view* pt_view_of(pt_fixture* f, uint64_t key);
pt_canvas_view* pt_canvas_of(pt_fixture* f, uint64_t key);

/* Pumps until the window has presented at least frames frames. */
bool pt_wait_frames(pt_fixture* f, uint64_t key, uint64_t frames);
/* The frames the window has presented; 0 for one not open. */
uint64_t pt_frames(uint64_t key);

/* How many of the events heard have this type; the last of them, or null. */
uint32_t pt_count(const pt_fixture* f, uint16_t type);
uint32_t pt_count_id(const pt_fixture* f, uint16_t type, uint32_t id);
const pt_heard* pt_last(const pt_fixture* f, uint16_t type);
/* Forgets what was heard. */
void pt_forget(pt_fixture* f);

/* The centre of control id of the window's test view, in the window's client pixels. False where it does not show. */
bool pt_centre(pt_fixture* f, uint64_t key, uint32_t id, ld_point* out);

/* Input, as a person gives it, through pf_window_input: the answer's bits, or 0 where the call
   failed. */
uint32_t pt_input(uint64_t key, const pf_input* in);
uint32_t pt_move(uint64_t key, ld_point at);
uint32_t pt_press(uint64_t key, ld_point at, uint8_t button);
uint32_t pt_release(uint64_t key, ld_point at, uint8_t button);
/* A move, a press and a release of the left button at at. */
void pt_click_at(uint64_t key, ld_point at);
/* A click on control id of the window's test view; false where it does not show. */
bool pt_click(pt_fixture* f, uint64_t key, uint32_t id);
uint32_t pt_key(uint64_t key, uint16_t code, bool down, uint16_t mods);
uint32_t pt_text(uint64_t key, const char* utf8);
uint32_t pt_wheel(uint64_t key, ld_point at, int32_t dy);
uint32_t pt_focus(uint64_t key, bool gained);

/* ---- Text and files --------------------------------------------------------------------------------------------- */

/* Whether text is s. */
bool pt_is(dd_string text, const char* s);
/* Whether text holds s. */
bool pt_holds(dd_string text, const char* s);
/* Whether bytes hold s. */
bool pt_bytes_hold(dd_view_u8 bytes, const char* s);
/* The number of times s is in bytes. */
size_t pt_bytes_count(dd_view_u8 bytes, const char* s);

/* The whole of the file at path into storage: its bytes, empty where there is none or it does not fit. */
dd_view_u8 pt_file_read(dd_string path, dd_slice_u8 storage);
bool pt_file_exists(dd_string path);
/* Removes a file or an empty folder; nothing where there is none. */
void pt_file_remove(dd_string path);

/* A name no other run has, for an application whose log and settings are files: "<what>_<process>_<n>", mixed case, so
   that the stem its files are named from is seen to be its lower case. Written into storage. */
dd_string pt_unique_name(const char* what, dd_slice_u8 storage);

/* What runs of an application of a name leave behind - its log, the log before it, its settings file and the folder
   that holds them - removed by pt_app_files_remove, so that no test leaves them. */
typedef struct pt_app_files
{
	char name[128];
	char log[1024];
	char previous[1024];
	char settings[1024];
	char folder[1024];
	bool registry; /* Windows: a key Software\<name> may have been made */
} pt_app_files;

void pt_app_files_init(pt_app_files* a, dd_string name);
/* Notes where a run of the application keeps its log and its settings, while the run goes. */
void pt_app_files_note(pt_app_files* a);
void pt_app_files_remove(pt_app_files* a);

/* Whether a line of the log has the form sys writes - the thread and the milliseconds, the context in a column, the
   message - for context and message. */
bool pt_is_log_line(dd_string line, const char* context, const char* message);
/* The number of lines of text that are log lines of context and message. */
size_t pt_log_lines(dd_view_u8 text, const char* context, const char* message);

/* ---- What a suite asks of the system ---------------------------------------------------------------------------- */

/* The system tells the window the keyboard came or went, as it does when the user switches to it or away. */
void pt_os_focus(uint64_t key, bool gained);
/* The system tells the window its user asked it to close: its close box, Alt+F4. */
void pt_os_close_request(uint64_t key);
/* Whether the system's clipboard holds anything but text: what the suites leave alone, since it is a person's. */
bool pt_os_clipboard_holds_more_than_text(void);
/* Whether the clipboard is the process's own, nobody's to lose: SDL's offscreen driver keeps it inside the process. */
bool pt_os_clipboard_private(void);
/* Whether the system draws nothing over a drawn caption, as Windows draws nothing: macOS draws its traffic lights
   there. */
bool pt_os_caption_is_the_applications(void);
/* Two files' paths as the system writes them - from a drive on Windows, from / elsewhere - one with a space and one
   with letters beyond ASCII: the files the clipboard's tests put on it. */
dd_view_string pt_os_sample_files(void);
/* A stand-in in place of the desktop's file dialogs, on: each dialog shown answers at once with the paths, under the
   filter - a cancel where there are none - as the desktop's answers, the loop's next pass handing it over. Off puts
   the desktop's back. The paths are copied. */
void pt_os_dialog_stand_in(bool on, dd_view_string paths, uint32_t filter);
/* Whether an opt-in variable is set, to any value but the empty one (0 counts as set): LD_TEST_CLIPBOARD_TAKEOVER,
   LD_TEST_FILE_DIALOGS, LD_TEST_TRAY_ICON, LD_TEST_SPELLING_USER_DICTIONARY. */
bool pt_opted_in(const char* variable);

/* The path of the running test program, NUL-terminated, into storage. */
dd_string pt_program(dd_slice_u8 storage);

/* ---- The GPU's crash guard -------------------------------------------------------------------------------------- */

/* What one run of a named application saw of the GPU's marker, and of what drew its window. */
typedef struct pt_guard_run
{
	dd_status begun;
	bool gpu;                 /* its window was drawn by the GPU */
	bool gpu_capable;         /* the platform said it had one */
	bool suppressed;          /* the GPU was set aside for the run */
	bool marker_at_start;     /* the run's settings held the marker before its window opened */
	bool marker_after_frames; /* and once the window's first frames had presented */
	bool marker_after_hook;   /* and once the hook had done what it does - a backend's suite loses the device */
} pt_guard_run;

typedef void pt_guard_hook(pt_fixture* f, pt_guard_run* run);

/* A run of the application of name, at render (pf_render), with a window drawn to its first frames and then, where
   there is one, hook; files notes where the run kept its log and settings. */
pt_guard_run pt_guard_run_named(dd_test* t, dd_string name, pt_app_files* files, uint32_t render, pt_guard_hook* hook);
/* The marker of guard in the settings of the application of name, as its next start finds it; and one left there, as a
   run that crashed leaves it. Between runs. */
bool pt_guard_stored(dd_string name, sys_crash_guard guard);
void pt_guard_leave(dd_string name, sys_crash_guard guard, bool on);
/* Whether the log at path, read after its run, has a line of context that says message. */
bool pt_log_says(const char* path, const char* context, const char* message);
/* Whether this machine's windows are drawn on a GPU: what a run's capabilities say. */
bool pt_gpu_there(dd_test* t);

/* What a recovery session's start says in the log. */
static const char PT_RECOVERY_LINE[] =
	"Previous run lost the GPU device - using software rendering for this recovery session";

#endif
