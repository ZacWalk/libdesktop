// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the seam between the shared loop and a backend. Every backend - Windows' own window procedure, SDL over
// Linux and macOS - is a set of functions with the names below, in fenced files of its own that CMake selects by
// system; the loop (src/platform/pf_*.c) is written once and calls them. A backend creates the system's windows, turns
// what the system reports into pf_event records and hands them to pf_core_event, waits for the system when the loop has
// nothing to do, and shows the frames the loop draws. It decides nothing of what a window contains: that is ui's, and
// the loop's.
//
// Threads: every function here is for the loop's thread - the one that called pf_begin - but pf_native_wake and
// pf_access_post, which any thread may call. Units: places and sizes are in pixels of the window's own screen; a client
// point is from the client area's top left, y down. Memory: what a backend keeps comes from the run's allocator
// (pf_allocator), on the loop's thread; a native window's record is in the window's own block (pf_native_size).
//
// The services - clipboard, drags, dialogs, the tray, audio, the system's theme and screens - are not seam but API: a
// backend defines the functions of clipboard.h, drag.h, dialogs.h, shell.h, audio.h, image.h and system.h in files
// named for the service, each answering DD_UNSUPPORTED, or a capability bit of 0, for what it does not have. C17 that
// also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_BACKEND_H
#define LIBDESKTOP_PLATFORM_BACKEND_H

#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/raster.h"
#include "libdesktop/draw/text_host.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/ui/snapshot.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The system's own record of a window, which the backend makes in the window's block and the loop holds by pointer; and
   the loop's record of the same window, which the backend holds by pointer to name the window in what it reports.
   Neither is read by the other. */
typedef struct pf_native pf_native;
struct pf_window;

/* ---- What a backend reports -------------------------------------------------------------------------------------- */

typedef enum pf_event_kind
{
	/* A pf_input, in the window's client pixels: the pointer, the wheel, a key, typed or composed text, the keyboard
	   coming and going, the system taking a press's capture. A double click is a PF_IN_POINTER_DOWN with clicks 2 in
	   place of the second down. A backend leaves time_ms 0: the loop stamps the platform's clock. */
	PF_EV_INPUT = 1,
	/* The client area, the scale or the window's state - minimised, maximised, fullscreen, visible - changed: the loop
	   reads them again with pf_native_get. A backend reports it after the system's window has its new size, and a scale
	   change after it has resized the window as the system suggests. */
	PF_EV_SIZE,
	/* The user asked for the window to close. Nothing is closed: the window's ui asks its views whether it may. */
	PF_EV_CLOSE,
	/* The window has the keyboard (flag set) or has lost it. */
	PF_EV_FOCUS,
	/* The window is the application's active one - its caption lit - or is not. */
	PF_EV_ACTIVE,
	/* Part of the window must be drawn again - uncovered, the surface lost - or all of it, with an empty rect. */
	PF_EV_EXPOSE,
	/* Things dropped on the window: items, of paths_kind, at a client point; effect the PF_DROP_* the source allows (0:
	   it says nothing, so all three), input.mods the keys held. The answer is the one PF_DROP_* bit the window's ui
	   says the drop did (ui_window_drop_effect) - what the backend tells the source - or 0. */
	PF_EV_DROP,
	/* The session reports something: value is a pf_system_event; the window is null. */
	PF_EV_SYSTEM,
	/* An entry of the system's menu bar was chosen - a backend that has one, which tells the loop with
	   pf_native_begin's global_menu - value is the entry's command, as the loop told it in the menu, and the window is
	   the one whose menu it was. */
	PF_EV_MENU,
	/* A drag out of the window (pf_drag_start) ended: effect is the PF_DROP_* bit it performed, 0 for none. */
	PF_EV_DRAG_DONE,
	/* A drag from outside is over the window: value is its phase, a pf_drag_phase - entering with what it carries
	   (items, of paths_kind, where the system says before the drop), moving, leaving - at a client point; effect the
	   PF_DROP_* the source allows (0: it says nothing, so all three), input.mods the keys held. The answer is the one
	   PF_DROP_* bit a drop there would do, as the window's ui says (ui_window_drop_effect) of those the source allows
	   and the keys ask for, or 0 where it may not land: what the backend tells the system the pointer shows. 0 too
	   while a callback of the application's runs. */
	PF_EV_DRAG
} pf_event_kind;

enum
{
	PF_EVENT_KIND_COUNT = 11
};

/* PF_EV_DRAG's value. */
typedef enum pf_drag_phase
{
	PF_DRAG_ENTER = 1,
	PF_DRAG_OVER,
	PF_DRAG_LEAVE /* it left the window, or was abandoned */
} pf_drag_phase;

typedef struct pf_event
{
	uint32_t kind;              /* pf_event_kind */
	bool flag;                  /* PF_EV_FOCUS, PF_EV_ACTIVE */
	uint32_t value;             /* PF_EV_SYSTEM, PF_EV_MENU, PF_EV_DRAG */
	pf_input input;             /* PF_EV_INPUT; the mods of PF_EV_DROP and PF_EV_DRAG */
	ld_rect rect;               /* PF_EV_EXPOSE: in client pixels; empty is all */
	ld_point at;                /* PF_EV_DROP, PF_EV_DRAG */
	uint32_t paths_kind;        /* PF_EV_DROP, PF_EV_DRAG: pf_paths_kind */
	uint32_t effect;            /* PF_EV_DROP, PF_EV_DRAG, PF_EV_DRAG_DONE: PF_DROP_* */
	dd_view_string items;       /* PF_EV_DROP, PF_EV_DRAG: valid for the call */
	const dd_image_view* image; /* Optional borrowed picture; empty view during drag. Never deferred. */
} pf_event;

/* Hands the loop what the system reported for window - or null for what is the session's. The loop routes it at once -
   input to the window's ui, so the answer is there to read - unless a callback of the application's is running, when it
   waits for its end, and the answer is 0. The answer for an input is PF_INPUT_HANDLED where the window took it: a
   backend that declines a key - Windows' DefWindowProc, SDL's text input - does so on that. A drop's and a drag's
   answer is the effect, as each says. */
uint32_t pf_core_event(struct pf_window* window, const pf_event* event);

/* What a point of the window is to the system, for a drawn caption: Windows' hit test, SDL's. */
pf_hit pf_core_hit(struct pf_window* window, ld_point client);

/* Where a surface of the window's ui lies in the window's client pixels: (0, 0) for the window itself, its popup's
   place for a popup's, and (0, 0) for one that is not open. What an accessibility provider moves a snapshot node's
   bounds by. */
ld_point pf_core_surface_origin(struct pf_window* window, uint32_t surface);

/* The key the application opened the window with, or 0 for a null window: what a service that other threads call - UI
   Automation's provider - names the window by, taken on the loop's thread and kept. */
uint64_t pf_core_window_key(const struct pf_window* window);

/* The run's allocator, from the first step of pf_begin to the last of pf_end: what a backend takes what it keeps from,
   on the loop's thread. Null outside a run. */
const dd_allocator* pf_core_alloc(void);

/* Runs one pass of the loop without waiting: for a backend whose system calls it - a size or move loop that owns the
   thread - and for the timer it keeps while a nested loop of the system runs. Safe to call from within a system call
   the loop made itself: a pass already running makes it return at once. */
void pf_core_iterate(void);

/* How long the system may be waited on before the loop has something to do - a timer, a step, a frame owed - in
   milliseconds: 0 now, PF_WAIT_FOREVER never. pf_native_wait is given the lesser of this and the caller's. */
uint32_t pf_core_wait_ms(void);

/* A wheel turn of detents - a notch is 1, a fine touchpad's fraction - as pixels at the window's scale: 48 logical
   pixels a notch. The sign is the wheel's own: positive turning away from the user, which moves the content down. */
int32_t pf_wheel_pixels(const struct pf_window* window, double detents);

/* The GPU's crash guard (pf_render). A backend that draws with a GPU tells the loop what becomes of it: before the
   device is first made (arm), once a frame has presented on it (confirm), where it is not to be used and nothing
   faulted (release), and where the device was lost beyond use and the backend draws on the CPU from now on (fail). A
   backend with no GPU makes none of these calls. A backend that loses its device also reports
   PF_SYS_GRAPHICS_DEVICE_LOST, once, as PF_EV_SYSTEM. */
void pf_core_gpu_arm(void);
void pf_core_gpu_confirm(void);
void pf_core_gpu_release(void);
void pf_core_gpu_fail(void);

/* ---- Accessibility ----------------------------------------------------------------------------------------------- */

/* Whether assistive technology is reading the window - Windows' WM_GETOBJECT answered, a client listening - so the loop
   takes the window's snapshot only where one is. While it is, the loop hands the backend the snapshot again after each
   frame, and after each change the window's ui tells of. */
bool pf_native_accessibility_wanted(const pf_native* native);
/* The window's snapshot (ui/snapshot.h): its views and controls in tree order, in the pixels of the surface each is on,
   packed from the run's allocator. The backend holds it from now on - it answers clients from it, under a lock of its
   own - and gives it back with dd_block_free(&snapshot->block, pf_core_alloc()) on the loop's thread, when the next
   replaces it or the window goes. A node is named by its surface, its view's number, its control's id and its record's
   key, which outlive a snapshot. */
void pf_native_accessibility_update(pf_native* native, const ui_snapshot* snapshot);
/* What changed, as the window's ui said (ui_host.access): change is a ui_access_change, of control id of the view
   numbered view, at record item. The backend raises the system's event for it, from the snapshot it holds - the next
   one, where the change is to what the snapshot shows. */
void pf_native_accessibility_changed(pf_native* native, uint32_t change, uint32_t view, uint32_t id, uint64_t item);

/* Asks the window the application keyed window to do action, as a person would - UI Automation's Invoke, Toggle,
   SetValue, SetFocus - from any thread: the loop carries it out at its next pass through ui_window_act, via
   UI_VIA_ACCESS, in order with what was posted before it. Its text, at most 4 KiB, is copied. Nothing is said of what
   the ui did: a node that is gone or takes no such action does nothing. DD_INVALID_ARGUMENT for no window or a kind
   that is no action, DD_LIMIT when the mailbox is full, DD_NOT_FOUND when no run is going. */
dd_status pf_access_post(uint64_t window, const ui_action* action);
/* ---- The system's menu bar --------------------------------------------------------------------------------------- */

/* One entry of a menu bar the system shows for every window (macOS's): a title of the bar, an item in it, a separator,
   or the start and end of a submenu, in order. */
typedef enum pf_menu_entry_kind
{
	PF_MENU_TITLE = 1, /* a menu of the bar: the entries up to the next title are its */
	PF_MENU_ITEM,
	PF_MENU_SEPARATOR,
	PF_MENU_SUBMENU, /* an item that opens the entries up to its PF_MENU_END */
	PF_MENU_END
} pf_menu_entry_kind;

/* pf_menu_entry.flags */
enum
{
	PF_MENU_DISABLED = 1u << 0,
	PF_MENU_CHECKED = 1u << 1,
	PF_MENU_NO_REPEAT = 1u << 2 /* its key held down does not choose it again */
};

typedef struct pf_menu_entry
{
	uint32_t kind; /* pf_menu_entry_kind */
	uint32_t flags;
	uint32_t command; /* what PF_EV_MENU reports for an item */
	uint16_t key;     /* its shortcut: a PF_KEY_* or upper-case ASCII, 0 for none */
	uint16_t mods;    /* PF_MOD_* */
	uint32_t role;    /* a ui_command_role: an item macOS moves to its application menu - About, Settings, Quit */
	dd_string text;
} pf_menu_entry;

typedef struct pf_menu_bar
{
	const pf_menu_entry* p;
	size_t len;
	uint64_t version; /* changes whenever what it lists does */
	bool held; /* a modal dialog holds the window: the application's items are dimmed, the system's own are not */
} pf_menu_bar;

/* ---- What the loop asks of a backend ----------------------------------------------------------------------------- */

/* A hook that writes a picture as the bytes of a PNG file into arena: straight alpha for a BGRA8 picture, none for a
   BGRX8 one. DD_UNSUPPORTED for a picture the system's encoder cannot take as it is. */
typedef dd_status (*pf_encode_png_fn)(const dd_image_view* image, dd_arena* arena, dd_view_u8* out);

/* A hook that says what the system draws over a drawn caption's client area - macOS's traffic lights - by filling out,
   which is zeroed before the call. */
typedef void (*pf_titlebar_insets_fn)(const pf_native* native, pf_titlebar_insets* out);

/* A hook that shows bar as the system's one menu bar, for the window native: the loop calls it when that window changes
   or its menu does (its version). It holds bar only for the call, and reports what is chosen as PF_EV_MENU for native's
   window. */
typedef void (*pf_global_menu_fn)(pf_native* native, const pf_menu_bar* bar);

/* Before start: the system made ready - process-wide settings such as per-monitor DPI, the display, COM - and the
   families the platform's windows use where the application names none, as CSS lists, which must outlive the run. Fails
   with the system's status; nothing is left made. */
typedef struct pf_native_begin
{
	const pf_config* config; /* as the application gave it, strings copied by the loop */
	pf_fonts fonts;          /* out: the platform's default families; size 0 */
	/* pf_render the application asked for; PF_RENDER_SOFTWARE for a recovery session. */
	uint32_t render;
	/* out, optional: the system's PNG encoder, which the agent's screenshots are saved with. Null: the agent writes a
	   PNG of its own, which is not compressed. */
	pf_encode_png_fn encode_png;
	/* out, optional: what the system draws over a drawn caption's client area. Null: nothing, which is Windows'
	   answer. */
	pf_titlebar_insets_fn titlebar_insets;
	/* out, optional: shows a window's menu in the system's one menu bar - only a backend with such a bar sets it, with
	   PF_CAP_GLOBAL_MENU. Null: a window's menu bar is in the window, where ui draws it. */
	pf_global_menu_fn global_menu;
	/* out, optional: work of the backend's own at the start of each pass, on the loop's thread, before anything is
	   drawn - a dialog's answer to hand over, a lost device to recover. */
	void (*pass)(uint64_t now_ns);
	/* out, optional: a time - seconds since 1970 UTC - in the user's time zone and as the user's locale writes it, for
	   UI_TIME_DATE_TIME, UI_TIME_DATE and UI_TIME_TIME (ui_host.format_time): written into out, its length in *len,
	   DD_TOO_SMALL with *len what it needs. Null: the loop writes 16/12/2026 10:00 from sys's local time itself. */
	dd_status (*format_time)(int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len);
} pf_native_begin;

dd_status pf_native_begin_run(pf_native_begin* begin);
/* After stop, once every window is closed. */
void pf_native_end_run(void);
/* The process's command line as the system gave it, program first, in UTF-8, into arena: what pf_start carries where
   pf_config.args is empty. Called before pf_native_begin_run, so it needs nothing begun. */
dd_status pf_native_args(dd_arena* arena, dd_view_string* out);
/* A backend whose system calls the application in place of a loop of its own runs the loop itself: pf_run calls this
   after pf_begin in place of pumping, and it returns when the loop is done, having called pf_pump(0) for each
   iteration - a pass, and the agent's tick - and pf_core_wait_ms to decide how long to wait. A backend that does not
   own the loop answers DD_UNSUPPORTED, and pf_run pumps. */
dd_status pf_native_run_loop(void);

/* The system's text engine - DirectWrite, Pango, CoreText, through draw's adapters - as draw's host table, its state
   from the run's allocator: it stays valid until pf_native_text_host_free. */
dd_status pf_native_text_host(draw_text_host* host);
void pf_native_text_host_free(draw_text_host* host);

/* Ends a pf_native_wait that has begun or is about to, from any thread: the mailbox's door. A wake made when no one
   waits makes the next wait return at once. */
void pf_native_wake(void);
/* Dispatches what the system has for the application - each report becomes a pf_core_event - waiting up to timeout_ms
   for the first if nothing is waiting: 0 never waits, PF_WAIT_FOREVER waits for as long as it takes. It returns early
   for pf_native_wake. False where the system asked the application to end, as Windows' WM_QUIT does. A long burst of
   input is dispatched for at most one frame's time, and the rest taken up by the next call. */
bool pf_native_wait(uint32_t timeout_ms);

/* A window of the system's, made hidden. */
typedef struct pf_native_desc
{
	struct pf_window* window; /* names it in events; opaque to the backend */
	uint32_t kind;            /* pf_window_kind, including PF_WINDOW_POPUP */
	uint32_t flags;           /* PF_WINDOW_* */
	uint32_t popup_flags;     /* PF_POPUP_*, for a popup */
	dd_string title;
	ld_size size;     /* the client area at scale 1, in logical units; the backend makes it as large on its screen */
	ld_size min_size; /* the same, 0 for none */
	pf_placement placement; /* where it opens, in screen pixels, if valid; for a popup, its place on the screen */
	pf_native* owner;       /* the native window that owns it, or null */
	uint8_t alpha;          /* a layered popup's opacity */
} pf_native_desc;

/* pf_native_desc.popup_flags */
enum
{
	PF_POPUP_LAYERED = 1u << 0, /* per-pixel alpha, and the pointer passes through it: a bubble or a tooltip */
	PF_POPUP_FOCUS = 1u << 1    /* it may take the keyboard, which a menu or a tooltip never does */
};

/* The bytes a native window's record takes, aligned to 8: the loop makes it part of the window's block. */
size_t pf_native_size(void);
/* Makes the system's window, its record in block (pf_native_size bytes, zeroed, which outlives the window). */
dd_status pf_native_window_create(const pf_native_desc* desc, dd_slice_u8 block, pf_native** out);
/* Destroys the system's window and releases what its record holds; the block is the loop's. Events for it stop: the
   backend reports none after this returns. */
void pf_native_window_destroy(pf_native* native);

/* What the system says of a window now. */
typedef struct pf_native_state
{
	ld_size client;         /* the client area in pixels */
	double scale;           /* pixels to a logical unit */
	ld_rect bounds;         /* the frame on the screen, in pixels */
	pf_placement placement; /* where it returns to when restored, and whether it is maximised */
	bool visible;
	bool minimised;
	bool maximised;
	bool fullscreen;
	bool focused;  /* the window has the keyboard */
	bool occluded; /* nothing drawn now could reach the screen */
} pf_native_state;

void pf_native_get(const pf_native* native, pf_native_state* out);
void pf_native_set_title(pf_native* native, dd_string title);
/* Moves and resizes the frame, in screen pixels. */
void pf_native_set_bounds(pf_native* native, ld_rect bounds);
/* Resizes the client area to size pixels, keeping the window's place. */
void pf_native_set_client_size(pf_native* native, ld_size size);
void pf_native_command(pf_native* native, pf_command command);
void pf_native_set_cursor(pf_native* native, pf_cursor cursor);
void pf_native_set_capture(pf_native* native, bool capture);
/* The input method's place: active while a control takes typing, caret in client pixels. */
void pf_native_set_ime(pf_native* native, bool active, ld_rect caret);
void pf_native_set_dark_caption(pf_native* native, bool dark);
/* A window that takes no input while a dialog it owns is modal. */
void pf_native_set_enabled(pf_native* native, bool enabled);
ld_point pf_native_to_screen(const pf_native* native, ld_point client);
ld_point pf_native_from_screen(const pf_native* native, ld_point screen);
/* The system's own handle: an HWND on Windows, an SDL_Window* over SDL. */
void* pf_native_handle(const pf_native* native);

/* ---- Presenting a frame ------------------------------------------------------------------------------------------ */

/* What the loop draws and shows: the window's draw list, and what its commands refer to. */
typedef struct pf_frame
{
	const draw_list* list;
	const draw_textures* textures; /* may be null */
	draw_atlas* atlas; /* the glyph pages: the rasteriser resolves the list's text into them, a GPU samples them */
	ld_size size;      /* the client area the list was made for, in pixels */
	/* What changed since the last frame this backend presented for the window, in client pixels - ui's damage, and what
	   the backend itself owed: an expose, a surface made new. Never empty here. */
	ld_rect damage;
	uint8_t alpha; /* a layered window's opacity, 255 for none */
	bool software; /* the window is to be drawn on the CPU: it asked, or is not worth a GPU */
} pf_frame;

/* Draws the frame's list into target - BGRX8, as a window presented by copy is, or BGRA8 with its alpha, a layered
   popup's - for damage, with the platform's rasteriser - sys's pool for its threads - and scratch: the CPU path of
   every backend, and the screenshot's. */
dd_status pf_frame_raster(const pf_frame* frame, dd_image_slice target, ld_rect damage);
/* The first pass of the rasteriser alone, for a GPU backend: every glyph the list's text needs is made resident in the
   atlas, once per frame before the pages are read. DD_LIMIT where a glyph did not fit this frame: it is drawn by the
   next. */
dd_status pf_frame_resolve(const pf_frame* frame);

/* Shows the frame in the window: the Windows backend draws the list with its device, the others call pf_frame_raster
   into a surface or a canvas and copy the damage to the window or upload it to a texture. *presented is false where
   nothing was shown because nothing could be seen - minimised, hidden, locked - in which case the loop keeps the damage
   owed and offers the frame again once the window can be seen; the backend tells the loop that with PF_EV_EXPOSE.
   DD_TIMEOUT, with *presented false, is a swapchain that had no image free: the damage stays owed and the frame is
   offered again within a few milliseconds. A GPU backend that cannot go on draws on the CPU; DD_UNSUPPORTED is for a
   backend that cannot present at all. */
dd_status pf_native_present(pf_native* native, const pf_frame* frame, bool* presented);
/* Whether the window was drawn on the GPU by its last present. */
bool pf_native_gpu(const pf_native* native);
/* The refresh rate of the screen the window is most on, or the primary screen's for a null native; 60 where the system
   does not say. From any thread for a null native. */
uint32_t pf_native_display_hz(const pf_native* native);

/* ---- The agent's pipes ------------------------------------------------------------------------------------------- */

/* Claims standard input and output for the agent's transport: *in is the input as a pipe end the loop reads, *out an
   output the loop writes lines to, and the process's own standard output now goes to standard error, so nothing that
   prints can corrupt the protocol. DD_IO where the process has no input or output. Undone by pf_native_stdio_release,
   which must also end a read of *in that is blocked, as the reader thread is joined after it. A null in claims the
   output alone. */
dd_status pf_native_stdio_claim(sys_file* in, sys_file* out);
void pf_native_stdio_release(void);

/* ---- What the system says of the process ------------------------------------------------------------------------- */

/* A fact of the process or its graphics: a name of letters, digits and _, and its value, both text. */
typedef void (*pf_fact_fn)(void* ctx, dd_string name, dd_string value);
/* What the system can say of the process and what it draws with, for the agent's diagnostics, each given to add:
   "graphics", the device the windows are drawn on, where there is one; "memory_private_mb" and "memory_peak_mb", what
   the process holds. A backend leaves out what it cannot say. */
void pf_native_facts(pf_fact_fn add, void* ctx);

/* ---- Test seams -------------------------------------------------------------------------------------------------- */

/* A test's screen, in screen pixels, which every window - offscreen or not - is on from now until the run ends, for the
   work area a window that fits its content is held to and its popups flip against; null takes it away. */
void pf_test_work_area(const ld_rect* screen);
/* The system's menu bar as a test sees it: the hook a backend would have set, or null for none. Set before the windows
   open. */
void pf_test_global_menu(pf_global_menu_fn hook);

#ifdef __cplusplus
}
#endif

#endif
