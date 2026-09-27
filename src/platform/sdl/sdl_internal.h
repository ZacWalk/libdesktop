// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the SDL backend's internals, shared by its files: the system's record of a window, the backend's one static
// state, the functions between its files, the seams the services each answer through, and what each Unix answers its
// own way (sdl_os_*, defined in src/platform/linux or macos). Nothing outside src/platform/sdl, linux and macos
// includes this, but the tests, which use the seams declared last. C17.

#ifndef LIBDESKTOP_PLATFORM_SDL_INTERNAL_H
#define LIBDESKTOP_PLATFORM_SDL_INTERNAL_H

#include "libdesktop/platform.h"
#include "libdesktop/platform/backend.h"
#include "libdesktop/sys.h"

#include <SDL3/SDL.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* A budget for dispatching events in one call, in nanoseconds: one frame's. */
	SDLB_DISPATCH_BUDGET_NS = 16000000,
	SDLB_MAX_DISPLAYS = 16,
	SDLB_MAX_FINGERS = 4,
	SDLB_CURSOR_COUNT = 16
};

/* The property of an SDL window that names its pf_native, so an event's window id finds it. */
static const char SDLB_PROP_NATIVE[] = "libdesktop.native";

/* ---- A window ---------------------------------------------------------------------------------------------------- */

/* A finger on a touch screen, as the window's gesture follows it. */
typedef struct sdl_finger
{
	SDL_FingerID id;
	float x; /* the window's pixels */
	float y;
} sdl_finger;

/* How a window is drawn, decided at its first frame: through SDL_GPU or through the window's surface. */
typedef enum sdl_path
{
	SDL_PATH_UNDECIDED = 0,
	SDL_PATH_SURFACE,
	SDL_PATH_GPU
} sdl_path;

struct sdl_gpu_window;
typedef struct sdl_gpu_window sdl_gpu_window;

/* The CPU path's state: the window's surface the last frame went to and a canvas of its own where drawing straight into
   the surface is not possible - a layered window, a surface of another format or size. */
typedef struct sdl_surface_state
{
	SDL_Surface*
		surface; /* SDL replaces it when the window is resized, and what was drawn on the old one is not on the new */
	ld_size surface_size;
	uint8_t* canvas;     /* BGRA, straight alpha, canvas_held.width * 4 bytes a row; null when not needed */
	ld_size canvas_size; /* the frame's size, drawn in its top left */
	ld_size canvas_held; /* what it was made for: it grows, and is not made again for a frame that fits */
	float opacity;       /* the window's opacity last asked of SDL */
} sdl_surface_state;

/* The system's record of one window. */
struct pf_native
{
	SDL_Window* handle; /* null once the system has destroyed it */
	SDL_WindowID id;
	struct pf_window* window; /* the loop's record, named in what is reported */
	pf_native* owner;
	uint32_t kind;  /* pf_window_kind */
	uint32_t flags; /* PF_WINDOW_* */
	uint32_t popup_flags;
	uint8_t alpha;
	bool dead;          /* being destroyed: nothing more is reported */
	bool drawn_caption; /* its caption is the application's: SDL's hit test asks the loop */
	bool offscreen;     /* a real window the desktop never shows */
	bool managed; /* the system keeps its place and state; otherwise this record does, as no window system is there */
	bool layered; /* per-pixel alpha */
	bool fixed_size;
	bool accepts_drops;
	bool stand_in;   /* a popup made as a borderless window of its own, where there are no popup windows */
	bool icon_given; /* the embedded icon was read and handed to SDL, which a driver with no screen has no use for */
	bool capturing;  /* the loop asked for the pointer and has not let it go */
	bool ime_active;
	bool composing; /* the input method has uncommitted text in the window */
	bool focused;
	bool active;
	bool inside; /* the pointer is in the window */
	uint32_t disable_count;
	pf_cursor cursor;
	ld_size min_logical;
	ld_rect ime_caret;
	ld_point pointer; /* where the pointer last was, in client pixels */

	/* what the system said of the window's scale */
	double scale;          /* pixels to a logical unit: the screen's content scale */
	float density;         /* pixels to an SDL point */
	double scale_override; /* a test's: the window's screen has this scale */

	/* a window the system does not manage: its record is the truth */
	bool visible;
	bool minimised;
	bool maximised;
	bool fullscreen;
	ld_point origin;  /* its client area's top left on the screen, in pixels */
	ld_size client;   /* the client area in pixels */
	ld_rect restored; /* the client area on the screen before it was maximised or made full screen, in pixels */

	/* input */
	uint32_t buttons;     /* bit n set while pointer button n is down */
	bool suppress_text;   /* the key just taken typed nothing */
	double pinch_pending; /* the part of a trackpad pinch not yet a whole unit of the wheel */
	sdl_finger fingers[SDLB_MAX_FINGERS];
	uint32_t finger_count;
	bool gesture; /* two fingers are down: the pointer's events from touch are not heard */
	ld_point pan_last;
	double zoom_distance;

	/* what is drawn on */
	uint8_t path; /* sdl_path */
	sdl_surface_state surface;
	struct sdl_gpu_window* gpu;
	bool gpu_ready;        /* the window's last frame went through the device */
	bool gpu_refused;      /* the device was lost or failed the window too often: the CPU draws it from now on */
	uint8_t gpu_failures;  /* frames in a row the device failed while it was still there */
	uint64_t gpu_retry_ns; /* SDL_GetTicksNS when the device is offered the window again after a failure; 0 if not */
	bool accessibility_wanted;
};

/* ---- A display --------------------------------------------------------------------------------------------------- */

/* A display as SDL gives it - its bounds and usable area in SDL's points, its scale - and where it lies in
   screen pixels: displays of different scales are placed so they do not overlap, as Windows' virtual desktop does. */
typedef struct sdl_display
{
	SDL_DisplayID id;
	SDL_Rect bounds;
	SDL_Rect usable;
	float scale;       /* pixels to a logical unit: SDL's content scale times pixel_scale, as for a window */
	float pixel_scale; /* pixels to an SDL point: 1 where the window system has no density of its own (X11) */
	ld_rect screen;    /* in screen pixels */
	ld_rect screen_usable;
} sdl_display;

/* ---- The backend's one static state ------------------------------------------------------------------------------ */

typedef struct sdl_state
{
	bool begun;
	bool video;        /* SDL's video subsystem is up */
	bool headless;     /* its driver is SDL's offscreen or dummy one: no window system, no GPU, no popup windows */
	bool callbacks;    /* the loop is driven by SDL's main callbacks */
	bool in_app_quit;  /* the run is ending inside SDL's AppQuit, after which SDL quits itself */
	bool gpu_allowed;  /* pf_config.render is not PF_RENDER_SOFTWARE */
	SDL_TimerID timer; /* the one-shot timer that ends a wait at the loop's next deadline */
	uint64_t timer_deadline_ns; /* when it fires */
	pf_appearance appearance;
	bool appearance_known;
	SDL_Cursor* cursors[SDLB_CURSOR_COUNT];
	bool cursor_hidden;
	pf_cursor cursor_shown; /* the shape last applied, whether or not the video driver has a cursor to show it with */
	char driver[24];        /* the video driver's name: "x11", "wayland", "cocoa", "offscreen", "dummy" */
	char name[128];         /* the application's name, as a person reads it: a failure's box is titled with it */
} sdl_state;

extern sdl_state sdl;

/* What wakes the loop from any thread: outside sdl_state, which each run's end clears, so that a thread waking the loop
   as the run ends never finds it cleared under it. Each field is read and written atomically. */
typedef struct sdl_waking
{
	uint32_t event;        /* the SDL event type that ends a wait; 0 outside a run, and once its end has begun */
	uint32_t pending;      /* a wake is queued: one is enough */
	uint32_t active_timer; /* SDL_TimerID of the armed one-shot timer, 0 when none or once it has fired */
	uint32_t wakers;       /* threads inside sdl_wake: the run's end waits for none before SDL goes */
} sdl_waking;

extern sdl_waking sdl_waker;

/* ---- sdl_core.c -------------------------------------------------------------------------------------------------- */

/* The record of the window SDL names, or null. */
pf_native* sdl_native_of(SDL_WindowID id);
/* Hands one report to the loop - the backend's entry, with the checks every report shares. */
uint32_t sdl_report(pf_native* native, const pf_event* event);
/* A report of the kinds that carry no more than a flag. */
uint32_t sdl_report_simple(pf_native* native, pf_event_kind kind, bool flag);
/* Reports that the window's size, scale or state changed: the loop reads them again. */
void sdl_report_size(pf_native* native);
void sdl_report_expose(pf_native* native);
void sdl_report_system(uint32_t what);
/* Reads the primary screen's refresh rate again, for the threads that may not ask SDL. On the main thread. */
void sdl_primary_hz_refresh(void);
/* Room for a NUL-terminated string, as SDL's calls take their text. */
typedef struct sdl_chars
{
	char* p;
	size_t len;
} sdl_chars;

static inline sdl_chars sdl_chars_make(char* p, size_t len)
{
	sdl_chars c;
	c.p = p;
	c.len = len;
	return c;
}

/* NUL-terminated copy of text in storage, cut at a character's edge where it does not fit. */
void sdl_cstr(sdl_chars out, dd_string text);
/* Ends the wait the loop is in, or is about to begin: from any thread. */
void sdl_wake(void);
/* A line of the application's log under a context, from any thread: where a person reads why a window system would not
   do what the application asked, as a program started from a launcher has no terminal. Nothing where the run has no
   log. */
void sdl_log(const char* context, const char* message);
/* A growable arena over the run's allocator (pf_core_alloc), for what a call needs on its way and gives back before it
   returns; outside a run it refuses everything. The loop's thread. */
void sdl_arena(dd_arena* arena, size_t chunk);

/* ---- sdl_events.c ------------------------------------------------------------------------------------------------ */

/* One event SDL made, turned into what the loop is told. */
void sdl_handle_event(const SDL_Event* event);

/* ---- sdl_keys.c -------------------------------------------------------------------------------------------------- */

/* The key the platform names - a virtual-key code, PF_KEY_* - for a key SDL reports: by what it types where that is
   known, and by where it is on a US keyboard otherwise, so a shortcut works on a layout with other letters. 0 for a key
   it knows nothing of. */
uint16_t sdl_key_of(SDL_Keycode key, SDL_Scancode scancode);
/* The PF_MOD_* for SDL's modifier state. */
uint16_t sdl_mods_of(SDL_Keymod mods);

/* ---- sdl_window.c ------------------------------------------------------------------------------------------------ */

/* The window's pixel size, as SDL or its own record has it. */
ld_size sdl_client_size(const pf_native* native);
/* Reads the window's scale and density from the system again; true where either changed. */
bool sdl_update_metrics(pf_native* native);
/* Updates the window's minimum size in SDL points for its current scale and pixel density. */
void sdl_apply_min_size(pf_native* native);
/* Whether a frame drawn now could be seen: the window is shown, and not minimised or covered. */
bool sdl_can_be_seen(const pf_native* native);
/* Notes where the window returns to when restored, while it is neither maximised, minimised nor full screen. */
void sdl_track_restored(pf_native* native);
/* Applies the window's cursor, and the input method's place, as the window gains the pointer or the keyboard. */
void sdl_apply_cursor(pf_native* native);
void sdl_apply_ime(pf_native* native);
/* The window's client area's top left on the screen, in pixels. */
ld_point sdl_origin(const pf_native* native);
/* The client pixel for a point of the window that SDL reported. */
ld_point sdl_client_from_points(const pf_native* native, float x, float y);

/* ---- sdl_present.c, sdl_gpu.c ------------------------------------------------------------------------------------ */

void sdl_surface_free(pf_native* native);
/* What a buffer held for a side of held pixels is made for when a frame needs want: held where want fits, else a
   quarter more than held where that is enough, so that a window dragged larger is not given new buffers at each step. */
int32_t sdl_grown_side(int32_t want, int32_t held);
/* Whether a hardware device can draw windows: probed once, and false for the offscreen driver and for
   PF_RENDER_SOFTWARE. */
bool sdl_gpu_usable(void);
/* Makes the window's swap chain and its texture; false leaves the window to the CPU path. */
bool sdl_gpu_attach(pf_native* native);
void sdl_gpu_detach(pf_native* native);
/* Draws the frame's damage into the window's own canvas, uploads what changed and presents. DD_TIMEOUT where the
   swapchain had no image free, so the frame waits for the next rather than the loop for the display; DD_UNSUPPORTED
   where the window cannot go on with the device. */
dd_status sdl_gpu_present(pf_native* native, const pf_frame* frame, bool* presented);
void sdl_gpu_end(void);
/* The device the windows are drawn on, for the agent's diagnostics: "Vulkan (adapter)", "Metal (adapter)"; empty where
   there is none. */
const char* sdl_gpu_description(void);

/* ---- sdl_png.c --------------------------------------------------------------------------------------------------- */

/* A picture as the bytes of a PNG, written into arena: the hook pf_native_begin.encode_png is given. */
dd_status sdl_encode_png(const dd_image_view* image, dd_arena* arena, dd_view_u8* out);

/* ---- sdl_system.c ------------------------------------------------------------------------------------------------ */

/* The displays in SDL's order, laid out in screen pixels. */
/* Displays, as they are read, and as they are held. */
typedef struct sdl_display_slice
{
	sdl_display* p;
	size_t len;
} sdl_display_slice;

typedef struct sdl_display_view
{
	const sdl_display* p;
	size_t len;
} sdl_display_view;

size_t sdl_displays_get(sdl_display_slice out);
/* The display that holds most of the pixel rectangle: the first where it holds none; null where there are no
   displays. */
const sdl_display* sdl_display_for(sdl_display_view all, ld_rect screen);
/* The screen pixel of a point of SDL's desktop, and the point of SDL's desktop for a screen pixel, with the pixels to a
   point there. */
ld_point sdl_points_to_screen(sdl_display_view all, float x, float y);
ld_point sdl_screen_to_points(sdl_display_view all, ld_point screen, float* pixel_scale);

/* ---- The services' seams ----------------------------------------------------------------------------------------- */

/* Each service lives in a file of its own - clipboard_sdl.c, drag_sdl.c, dialogs_sdl.c, shell_sdl.c, audio_sdl.c,
   access_sdl.c - which answers DD_UNSUPPORTED and capability 0 for what is not written. What the core needs of them is
   here. */

/* The clipboard's change listener: SDL_EVENT_CLIPBOARD_UPDATE reaches sdl_clipboard_event, which reports a change
   another program made. True where the event was the clipboard's. */
void sdl_clipboard_begin(void);
void sdl_clipboard_end(void);
bool sdl_clipboard_event(const SDL_Event* event);
/* A window that accepts drops is made and goes; the drop events reach sdl_drag_event, which reports PF_EV_DROP. True
   where the event was a drop's. */
void sdl_drag_attach(pf_native* native);
void sdl_drag_detach(pf_native* native);
bool sdl_drag_event(const SDL_Event* event);
/* What each service can do, as PF_CAP_* bits, for pf_capabilities. */
uint32_t sdl_clipboard_caps(void);
uint32_t sdl_drag_caps(void);
uint32_t sdl_dialogs_caps(void);
uint32_t sdl_shell_caps(void);
uint32_t sdl_audio_caps(void);
uint32_t sdl_access_caps(void);
/* The services' state ends with the run, before SDL does: pf_native_end_run calls these once every window is closed and
   SDL's subsystems are still up. The audio outputs and sounds are closed - SDL frees the streams with its audio
   subsystem, which an application may still hold - and the tray is removed and the screen saver allowed again. */
void sdl_audio_end(void);
void sdl_shell_end(void);
/* SDL says a device has gone: each output open on it is lost. */
void sdl_audio_device_removed(SDL_AudioDeviceID device);
/* A file dialog still open when the run ends: its answer is dropped, and its job given back. */
void sdl_dialogs_end(void);
/* At the start of each pass, on the loop's thread: a file dialog's answer that came on another thread is posted to its
   view. */
void sdl_dialogs_pass(void);

/* ---- What each Unix answers its own way -------------------------------------------------------------------------- */

/* The process's command line, program first, in UTF-8, into arena: Linux reads /proc/self/cmdline, macOS the arguments
   the C runtime keeps. */
dd_status sdl_os_args(dd_arena* arena, dd_view_string* out);
/* "Ubuntu 24.04.1 LTS, Linux 6.8.0" or "macOS 15.1": written into out, NUL-terminated. */
void sdl_os_describe(sdl_chars out);
/* The kernel's counts for the process, in bytes: what none shares of what it holds, and the most it has held. False
   where the system does not say. */
bool sdl_os_memory(uint64_t* private_bytes, uint64_t* peak_bytes);
/* The families the platform's windows draw in where the application names none, as CSS lists that live as long as the
   run. */
void sdl_os_fonts(pf_fonts* fonts);
/* The system's text engine as draw's host table: Pango, CoreText. */
dd_status sdl_os_text_host(draw_text_host* host);
void sdl_os_text_host_free(draw_text_host* host);
/* The video driver SDL runs headless on: "offscreen", or "dummy" where the system has no EGL (macOS). */
const char* sdl_os_headless_driver(void);
/* Called once SDL's video has started, with the driver's name: Linux keeps an X server's refusal of SDL's wake-up
   message to a window that has closed from ending the process. */
void sdl_os_video_begin(const char* driver);
/* Whether a wheel turned by a user who set natural scrolling is reported as SDL gave it - macOS, where the system's
   setting is the user's - or turned back to the wheel's own direction, as Linux's is. */
bool sdl_os_wheel_follows_system(void);
/* Whether a window's own icon is set from the embedded BMP: Linux's window systems show one on the frame and in the
   task list; macOS's SDL turns the call into the application's Dock icon, which the bundle has already and better. */
bool sdl_os_window_icons(void);
/* What the system adds to pf_capabilities: PF_CAP_DARK_CAPTION where it can draw a dark caption. */
uint32_t sdl_os_caps(void);
/* The system's caption drawn dark or light; false where it cannot be asked. */
bool sdl_os_set_dark_caption(SDL_Window* window, bool dark);
/* The accent colour as 0xAABBGGRR, 0 where the system names none. */
uint32_t sdl_os_accent(void);
/* Whether the user asked the system for a high-contrast theme, which pf_system_appearance reports and
   pf_system_color_value gives the colours of. Linux says false: SDL has no way to ask and the desktops' settings are
   many. macOS defines it in the fenced Objective-C (appkit_macos.m). */
bool sdl_os_high_contrast(void);
/* Whether SDL's tray can exist on this system. Linux's is made of GTK 3 and an AppIndicator library, which SDL loads
   when the first tray is made and cannot make one without: they are tried the same way here, so that PF_CAP_TRAY is no
   promise the first call breaks. macOS's menu bar always has room. A driver with no screen has no tray, which the
   caller knows and this does not. */
bool sdl_os_tray_available(void);
/* What the system draws over a drawn caption's client area, for pf_native_begin.titlebar_insets: macOS's traffic
   lights. Null on Linux, where the window system draws the whole caption or the application does. */
pf_titlebar_insets_fn sdl_os_titlebar_insets_hook(void);
/* The MIME types a copy or cut of files travels as on this system, *count of them, in the order the clipboard offers
   them: Linux's x-special/gnome-copied-files and its mate twin, text/uri-list and KDE's cut mark; macOS's text/uri-list
   alone, which SDL's Cocoa maps to file URLs. The array is static. */
const char* const* sdl_os_copied_file_formats(size_t* count);
/* How long the caret stays on, in milliseconds as the user set it; 0 for a caret that does not blink. */
uint32_t sdl_os_caret_blink_ms(void);
/* The system's own drag of files, text or a picture out of the window the press is in, which SDL does not offer. Linux
   starts none; macOS's dragging session is in the fenced Objective-C. */
dd_status sdl_os_drag_start(SDL_Window* window, const pf_clip_data* data, uint32_t effects);
/* Whether SDL's file dialogs can be shown here: the desktop's portal or zenity on Linux, which SDL's Cocoa dialogs need
   no more of than macOS has. */
bool sdl_os_file_dialogs_available(void);
/* The system's spell checker for the language named (empty: the user's), by a handle of the system's own that is never
   0: DD_UNSUPPORTED where the system has none, DD_NOT_FOUND for a language it has no dictionary for. What pf_spell_*
   answer with (shell_sdl.c). sdl_os_spell_available is non-mutating and allocates no spell document tag. */
bool sdl_os_spell_available(void);
dd_status sdl_os_spell_open(dd_string language, uintptr_t* handle);
bool sdl_os_spell_check(uintptr_t handle, dd_string word);
dd_status sdl_os_spell_suggest(uintptr_t handle, dd_string word, dd_slice_u8 storage, dd_slice_string out,
                               size_t* count);
dd_status sdl_os_spell_add(uintptr_t handle, dd_string word);
/* Releases OS-owned shell and menu state at run end (called from sdl_shell_end and pf_native_end_run). */
void sdl_os_shell_end(void);
void sdl_os_menu_end(void);
/* The title bar's insets over a window, which pf_native_begin.titlebar_insets answers with on macOS: its traffic
   lights. */
void sdl_appkit_titlebar_insets(const pf_native* native, pf_titlebar_insets* out);
/* The menu bar the system shows for the key window, where the system has one for every window (macOS): bar is the
   window's, as the loop made it from the application's tables, valid for the call only - the system copies what it
   keeps. The loop reaches it through pf_native_begin.global_menu, which the SDL core sets only where PF_CAP_GLOBAL_MENU
   is set, so Linux never calls it. */
void sdl_os_global_menu(pf_native* native, const pf_menu_bar* bar);
/* Whether the menu the system shows takes the shortcut - a PF_KEY_* and its shortcut modifiers - for native: an enabled
   entry does, so the key-down is not reported to the window's ui, which would run the command as well. False where
   there is no such menu. */
bool sdl_os_menu_takes_key(const pf_native* native, uint16_t key, uint16_t mods);

/* ---- Test seams -------------------------------------------------------------------------------------------------- */

/* Nothing outside the backend and its tests uses them. They change or copy nothing unless a test calls them. */

/* The window's screen has this scale from now on - 0 gives the system's back - as moving it to another screen would,
   and the system reports it. SDL's offscreen driver has one screen of scale 1, so a test cannot make it another way. */
void sdl_test_set_scale(pf_native* native, double scale);
/* What SDL's hit test answers for a point of the window - in SDL's points, as SDL asks it: the callback a drawn
   caption's window is given, run as SDL runs it. */
SDL_HitTestResult sdl_test_hit(pf_native* native, SDL_Point point);
/* Gives the window the icon of the embedded BMP of this name, as a new application window is given "app-icon.bmp";
   whether it was given one. The BMP not being there is no icon and no complaint; one SDL cannot read is said in the
   log. */
bool sdl_test_set_icon(pf_native* native, const char* resource);
/* The system's menu bar takes this key - a PF_KEY_* code and the shortcut modifiers - from now on, as an enabled entry
   with it would: its key-down is withheld from the window's ui, repeats and the text it would type with it. 0 gives the
   system's answer alone. */
void sdl_test_menu_takes_key(uint16_t key, uint16_t mods);
/* Lets a video driver that has no screen - SDL's offscreen driver - and a device that is software draw windows, which
   they do not unless a test says: the GPU path then runs where there is only llvmpipe and no display. Before the run
   begins. */
void sdl_test_gpu_allow(bool headless, bool software);
/* The pixels the window's GPU texture holds, downloaded: BGRA, top down, valid until the next frame or the next call.
   False where the window is not drawn on the GPU. */
bool sdl_test_gpu_read(pf_native* native, dd_image_view* out);
/* Treats the GPU device as lost, as the first call that answers a lost device does: the CPU draws from then on, the log
   says so and the crash guard fails. */
void sdl_test_gpu_lose(void);
/* The next frame of any window fails with this error, as a call of the device would have failed with it: an error that
   names a lost device ends the GPU path for the run as sdl_test_gpu_lose does; any other costs that window the GPU
   alone. */
void sdl_test_gpu_fail_next(const char* error);

#endif
