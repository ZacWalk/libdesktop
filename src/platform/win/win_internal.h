// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows backend's internals, shared by its files: the system's record of a window, the backend's one
// static state, and the functions between its files - and the seams the services each answer through. Nothing outside
// src/platform/win includes this. C17.

#ifndef LIBDESKTOP_PLATFORM_WIN_INTERNAL_H
#define LIBDESKTOP_PLATFORM_WIN_INTERNAL_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>

#include "libdesktop/platform.h"
#include "libdesktop/platform/backend.h"
#include "libdesktop/sys.h"
#include "clipboard_formats_win.h"
#include <stdint.h>

/* Messages of the backend's own, posted to its windows. */
enum
{
	WIN_WM_WAKE = WM_APP + 1,
	/* Posted to the sink by pf_drag_start: DoDragDrop runs when the loop dispatches it, outside any pass. */
	WIN_WM_DRAG = WM_APP + 2,
	/* The tray icon's callback, which the sink hears. */
	WIN_TRAY_MESSAGE = WM_APP + 0x34,
	/* The timer a system loop - a move, a size, a menu - leaves the loop with: it runs a pass of the platform's. */
	WIN_TIMER_ITERATE = 0x7001,
	WIN_ITERATE_MS = 16,
	/* A budget for dispatching messages in one call, in microseconds: one frame's. */
	WIN_DISPATCH_BUDGET_US = 16000
};

struct win_gpu;

/* A DIB section the CPU rasteriser draws into and GDI copies from. */
typedef struct win_dib
{
	HDC dc;
	HBITMAP bitmap;
	HGDIOBJ previous;
	uint8_t* bits; /* top-down BGRA, stride bytes a row */
	ptrdiff_t stride;
	int32_t width;
	int32_t height;
} win_dib;

/* The system's record of one window. */
struct pf_native
{
	HWND hwnd;
	HWND owner;
	struct pf_window* window; /* the loop's record, named in what is reported */
	uint32_t kind;            /* pf_window_kind */
	uint32_t flags;           /* PF_WINDOW_* */
	uint32_t popup_flags;
	bool dead;          /* being destroyed: nothing more is reported */
	bool drawn_caption; /* its caption is the application's: WM_NCCALCSIZE takes the system's away */
	bool offscreen;     /* cloaked: a real window the desktop never shows */
	bool layered;       /* per-pixel alpha, drawn with UpdateLayeredWindow */
	bool fixed_size;
	bool accepts_drops;
	bool first_nccalc;
	bool composition;         /* DWM composes the desktop */
	uint32_t size_move_depth; /* WM_ENTERSIZEMOVE nesting */
	uint32_t menu_depth;      /* WM_ENTERMENULOOP nesting */
	bool tracking;            /* the pointer's leave is being tracked */
	bool nc_tracking;         /* and the non-client leave */
	bool caption_hot;         /* the pointer is over the drawn caption's maximise button */
	bool mouse_inside;
	bool capturing; /* the loop asked for the pointer and has not let it go */
	bool focused;
	bool active;
	bool fullscreen;
	bool ime_active;
	bool ime_off; /* the window has no input context: no text is edited in it */
	bool ime_caret_made;
	bool dark_caption;
	bool notified_end;
	uint32_t disable_count;
	UINT dpi;
	double scale;
	ld_size min_logical;
	ld_rect ime_caret;
	pf_cursor cursor;
	HCURSOR cursor_handle;
	wchar_t high_surrogate;
	ULONGLONG zoom_distance;
	ld_point pan_last;
	uint8_t alpha;
	ld_rect window_region; /* a drawn caption's window region, kept so it is not made again */
	bool window_region_set;
	WINDOWPLACEMENT restore_placement; /* before full screen */
	LONG_PTR restore_style;
	LONG_PTR restore_ex_style;

	/* what is drawn on */
	win_dib dib;     /* the CPU path's surface */
	win_dib display; /* a layered window's premultiplied copy */
	struct win_gpu* gpu;
	pf_native* gpu_next; /* the next live swapchain, for tearing down the entire device after a loss */
	bool gpu_ready;      /* the window is drawn on the GPU */
	bool gpu_refused;    /* a window-specific GPU failure: the CPU draws it until the size or the device changes */
	ld_size gpu_refused_size;
	uint32_t gpu_refused_device; /* win_gpu_generation when it was refused */
	bool presented_once;
	bool accessibility_wanted;
	void* uia; /* the services' UI Automation provider's, null until one is attached */
	/* The taskbar button's progress as pf_taskbar_progress last set it, which Windows is told again when it makes the
	   button again (shell_win.c). A record is zeroed when it is made, so nothing needs freeing with the window. */
	uint8_t progress_state; /* pf_progress */
	uint64_t progress_done;
	uint64_t progress_total;
};

/* The backend's one static state. */
typedef struct win_state
{
	bool begun;
	HINSTANCE instance;
	wchar_t class_name[96];
	wchar_t sink_class[112];
	wchar_t title[128]; /* the application's name, for a message box */
	HWND sink;
	HANDLE wake;  /* an automatic event: pf_native_wake sets it */
	HANDLE timer; /* a high-resolution waitable timer for the loop's deadline; null where there is none */
	bool quit_seen;
	int quit_code;
	DWORD build;
	bool win11;
	char description[48]; /* "Windows 11 10.0.26100" */
	bool com_up;
	UINT iterate_depth;
	HICON icon_big;
	HICON icon_small;
	HCURSOR cursors[16];
	bool cursor_owned[16];
	bool cursors_made;
	bool dark;
	bool appearance_known;
	pf_appearance last_appearance;
	bool session_ending_sent;
	HWINEVENTHOOK cloak_hook; /* hears the shell cloak and uncloak a window; null where there is none */
	UINT message_taskbar_created;
	/* The shell's auto-hiding taskbar on each edge (ABE_LEFT ... ABE_BOTTOM), or null, as asked once and asked again
	   after the work area or the screens change: a maximised drawn caption needs it in every WM_NCCALCSIZE. */
	bool autohide_known;
	HWND autohide_bar[4];
	bool gpu_allowed;
	/* The families Windows gives the platform's windows where the application names none. */
	pf_fonts fonts;
} win_state;

extern win_state win;

/* ---- win_core.c -------------------------------------------------------------------------------------------------- */

/* Names the loop's own window class and a window's native record. */
pf_native* win_native_of(HWND hwnd);
/* Windows' release: 22000 or more is Windows 11, which has snap layouts. */
bool win_is_windows_11(void);
/* A UTF-8 string as UTF-16 in arena, NUL-terminated. Null where it does not fit. */
wchar_t* win_widen(dd_arena* arena, dd_string text);
/* UTF-16 text as Windows' wide calls give it: its units, no terminator among them. */
typedef struct win_wide
{
	const wchar_t* p;
	size_t len;
} win_wide;
/* Room for UTF-16 text a wide call fills, NUL-terminated: its units, the terminator's among them. */
typedef struct win_wide_slice
{
	wchar_t* p;
	size_t len;
} win_wide_slice;
/* Room for a NUL-terminated UTF-8 string: a record's fixed field, or the words of a failure. */
typedef struct win_chars
{
	char* p;
	size_t len;
} win_chars;

static inline win_chars win_chars_make(char* p, size_t len)
{
	win_chars c;
	c.p = p;
	c.len = len;
	return c;
}

static inline win_wide_slice win_wide_slice_make(wchar_t* p, size_t len)
{
	win_wide_slice s;
	s.p = p;
	s.len = len;
	return s;
}

/* The units of a NUL-terminated wide string, or none for null. */
win_wide win_wide_cstr(const wchar_t* text);
/* UTF-16 as UTF-8 in arena, NUL-terminated after its length; empty where the arena is out, or for none. */
dd_string win_narrow(dd_arena* arena, win_wide text);
/* Hands one report to the loop - the platform's own entry, with the checks that every report shares. */
uint32_t win_report(pf_native* native, const pf_event* event);
/* The rect of a native window as ld_rect, and back. */
ld_rect win_rect(RECT r);
RECT win_to_rect(ld_rect r);

/* ---- win_system.c ------------------------------------------------------------------------------------------------ */

/* A time - seconds since 1970 UTC - as the user's locale writes it, in local time: pf_native_begin's format_time. */
dd_status win_format_time(int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len);

/* ---- win_window.c ------------------------------------------------------------------------------------------------ */

LRESULT CALLBACK win_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
dd_status win_class_register(void);
void win_class_unregister(void);
void win_cursors_make(void);
void win_cursors_free(void);
UINT win_dpi_of(HWND hwnd);
void win_update_composition(pf_native* n);
void win_update_region(pf_native* n);
/* Where a window shows - not hidden, not minimised, not cloaked by the shell - so a frame drawn can be seen. */
bool win_can_be_seen(const pf_native* n);
/* The window's client size in pixels. */
ld_size win_client_size(const pf_native* n);
void win_set_cursor_now(pf_native* n);
void win_apply_ime(pf_native* n);

/* Guards a window against being reaped while its window procedure is active on the stack (pf_window.c). */
void pf_window_dispatch_enter(struct pf_window* w);
void pf_window_dispatch_leave(struct pf_window* w);

/* ---- win_wndproc.c ----------------------------------------------------------------------------------------------- */

LRESULT win_handle_message(pf_native* n, UINT message, WPARAM wparam, LPARAM lparam);
LRESULT CALLBACK win_sink_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
/* The keyboard's modifiers as ui names them, as the message loop last saw them. */
uint16_t win_modifiers(void);

/* ---- win_present.c ----------------------------------------------------------------------------------------------- */

void win_dib_free(win_dib* d);
dd_status win_dib_ensure(win_dib* d, HDC like, int32_t width, int32_t height);
void win_surface_free(pf_native* n);
/* Copies the surface's damage to the window again, as WM_PAINT asks. False where there is no surface. */
bool win_paint_from_surface(pf_native* n, HDC dc, const RECT* clip);

/* The render thread borrows the frame's shader views until destroy. */
struct pf_video_surface;
typedef struct win_video_binding
{
	void* luma;
	void* chroma;
	dd_image_view view;
} win_video_binding;
bool win_video_bind(struct pf_video_surface* surface, void* device, win_video_binding* out);

typedef struct win_video_stats
{
	uint64_t surfaces;
	uint64_t yuv_surfaces;
	uint64_t rgb_surfaces;
	uint64_t pool_reuses;
	uint64_t pool_creations;
	uint64_t source_copies;
	uint64_t compute_dispatches;
	uint64_t render_copies;
	uint64_t readbacks;
} win_video_stats;

/* Test-only accounting and the A/B switch for a video picture's normal SDR path. */
void win_video_stats_begin(void);
win_video_stats win_video_stats_end(void);
void win_video_force_rgb_for_test(bool force);
/* Makes the planar path fail as a driver without it does: where the shared texture is made, or where it is opened. */
void win_video_refuse_yuv_for_test(bool create, bool render);
/* The entries of the pool that keep a picture's textures, held or free. */
uint32_t win_video_pool_count(void);
/* Frees every pooled picture that no surface holds. */
void win_video_pool_trim(void);

/* ---- win_d3d.c --------------------------------------------------------------------------------------------------- */

/* Whether this machine has a hardware Direct3D 11 device the renderer can use. Probed once; false for a software
   adapter or when pf_config.render says software. */
bool win_gpu_usable(void);
/* Makes the window's swap chain; false leaves the window to the CPU path. */
bool win_gpu_attach(pf_native* n);
void win_gpu_detach(pf_native* n);
void win_gpu_prepare_present(uint64_t now_ns);
bool win_gpu_loss_pending(void);
/* The window's client area changed size. */
void win_gpu_resized(pf_native* n);
/* Draws the frame's damage on the GPU and presents it. DD_UNSUPPORTED where the window cannot be drawn on it - no
   device, or a side past the device's largest texture. */
dd_status win_gpu_present(pf_native* n, const pf_frame* frame, bool* presented);
/* Lets go of the window's textures for pictures the table no longer holds, whether or not a frame is presented. */
void win_gpu_sweep(pf_native* n, const draw_textures* textures);
/* Counts the devices made in the run: a window refused the GPU tries it again on a new one. */
uint32_t win_gpu_generation(void);
/* Ends the device for the run: nothing may use it afterwards. */
void win_gpu_end(void);
/* The ID3D11Device the windows are drawn on. Null where there is no GPU; never released by the caller. The device is
   made with video support where the driver has it. */
void* win_gpu_device(void);
/* The device in words for diagnostics - "Direct3D 11.1 (NVIDIA ...)" - valid until the device ends; empty where there
   is none. */
dd_string win_gpu_description(void);
/* Test seams: while a window's capture is on, each frame it presents on the GPU is also read back from the back buffer
   as it was drawn, and win_gpu_capture_get returns the last one - BGRA, top down, valid until the next frame read back
   or the window's GPU goes. False where the window has none. Nothing is copied unless a test turns it on. */
void win_gpu_capture_arm(pf_native* n, bool on);
bool win_gpu_capture_get(const pf_native* n, dd_image_view* out);
uint32_t win_gpu_layers_drawn(const pf_native* n);
uint32_t win_gpu_planar_draws(const pf_native* n);
/* The device is treated as lost, as the first present that answers DXGI_ERROR_DEVICE_REMOVED treats it: every window
   goes on, drawn by the CPU, and the application is told (PF_SYS_GRAPHICS_DEVICE_LOST). Nothing where there is no
   device. */
void win_gpu_simulate_loss(void);
/* The same loss as a driver reports, including eligibility for recovery. */
void win_gpu_simulate_recoverable_loss(void);

/* ---- The services' test seams ------------------------------------------------------------------------------------ */

/* A hook a test sets, called on a file dialog's thread once the dialog shows - delay_ms after, where it is not 0 - with
   the dialog, an IFileDialog*, so that the test answers as a person would. Null takes it away. */
typedef void (*win_dialog_hook_fn)(void* context, void* dialog);
void win_dialogs_set_hook(win_dialog_hook_fn fn, void* context, uint32_t delay_ms);
/* A stand-in a test puts in place of the file dialogs, which shows none: a dialog shown while it is on answers at once,
   from a thread of its own as a dialog does, with the paths given under the filter given - a cancel where there are
   none - and the loop's next pass hands the answer over. The paths are copied here; off takes it away. */
void win_dialogs_set_stand_in(bool on, dd_view_string paths, uint32_t filter);
/* The IDropTarget* a window was registered with, for a test that drives it as OLE does. */
void* win_drag_test_target(HWND hwnd);
/* Cancels future test drags at once, without entering the native drag loop. */
void win_drag_test_stand_in(bool on);
/* The IDataObject* a drag out of this data offers, for a test that asks it as a target does; the caller releases it. */
void* win_drag_test_object(const pf_clip_data* data);

/* Names the view the tray's callbacks are posted to, with no icon on the tray. */
void win_shell_test_tray(struct ui_view* view, uint64_t token, uint64_t generation);

/* ---- win_stdio.c ------------------------------------------------------------------------------------------------- */

/* The agent's pipes: pf_native_stdio_claim and pf_native_stdio_release. */

/* ---- The services' seams ----------------------------------------------------------------------------------------- */

/* Each service lives in a file of its own - clipboard_win.c, drag_win.c, dialogs_win.c, shell_win.c, audio_win.c,
   access_win.c - which answers DD_UNSUPPORTED and capability 0 until it is written. What the core needs of them is
   here. */

/* The clipboard's formats, which a drag offers as well (clipboard_win.c). Each builder makes a movable HGLOBAL its
   caller takes - the system with SetClipboardData, a drag's data object with its GetData, released there with
   ReleaseStgMedium - using the scratch arena for what it needs on the way. win_clip_has says whether a kind is there at
   all for the data. */
typedef enum win_clip_kind
{
	WIN_CLIP_TEXT = 0, /* CF_UNICODETEXT */
	WIN_CLIP_FILES,    /* CF_HDROP */
	WIN_CLIP_EFFECT,   /* Preferred DropEffect: a cut or a copy of the files */
	WIN_CLIP_PNG,      /* PNG */
	WIN_CLIP_DIB,      /* CF_DIB: opaque */
	WIN_CLIP_DIBV5,    /* CF_DIBV5: with its alpha */
	WIN_CLIP_HTML      /* HTML Format */
} win_clip_kind;
enum
{
	WIN_CLIP_COUNT = WIN_CLIP_HTML + 1 /* the kinds, each an index from 0 */
};
UINT win_clip_format_id(win_clip_kind kind);
bool win_clip_has(win_clip_kind kind, const pf_clip_data* data);
HGLOBAL win_clip_make(win_clip_kind kind, const pf_clip_data* data, dd_arena* scratch);
/* A picture format the clipboard renders when asked, built as WM_RENDERFORMAT builds it - from the platform's own copy
   of the pixels - for a test that never touches the clipboard. The HGLOBAL is the caller's; NULL where the kind is not
   one rendered late. */
void* win_clipboard_test_render(const pf_clip_data* data, win_clip_kind kind);
/* The paths in a CF_HDROP's memory, copied into arena. DD_IO for memory that is not a file list. */
dd_status win_hdrop_read(HGLOBAL memory, dd_arena* arena, dd_view_string* out);
/* A failure the application's log says, under the context's name, with the system's error code (clipboard_win.c). */
void win_log_failure(const char* context, const char* what, DWORD error);

/* The hidden window that hears what no application window does is up, or about to go: the clipboard listener and the
   shell's notifications attach to it. */
void win_clipboard_attach(HWND sink);
void win_clipboard_detach(HWND sink);
void win_shell_attach(HWND sink);
void win_shell_detach(HWND sink);
/* A message the sink window got that the core did not take: answered true, with *result, where a service took it. */
bool win_clipboard_message(UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result);
bool win_shell_message(UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result);
/* The sink's messages for a drag out: the posted start, and the timer that runs passes under DoDragDrop. A finished job is
   reported on the loop's next pass. */
bool win_drag_message(UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result);
void win_drag_pass(void);
void win_drag_end(void);
/* The loop's pass: a file dialog's answer, once its thread has one, is posted to the view that asked. */
void win_dialogs_pass(void);
/* The run ends: a dialog still showing is waited for, a while, and its answer dropped; one that has not answered by
   then is abandoned to its thread, which drops it. */
void win_dialogs_end(void);
/* A growable arena over the run's allocator (pf_core_alloc), for what a call needs on its way and gives back before it
   returns; outside a run it refuses everything. The loop's thread. */
void win_arena(dd_arena* arena, size_t chunk);
/* The taskbar button of an application window was made again (the registered TaskbarButtonCreated, sent to the window,
   not the sink): its progress is applied again from the window's record (shell_win.c). */
void win_shell_taskbar_created(pf_native* n);
/* A window that accepts drops is made - RegisterDragDrop - and goes. */
void win_drag_attach(pf_native* native);
void win_drag_detach(pf_native* native);
/* WM_GETOBJECT: the UI Automation provider's answer, or 0 where it gave none. */
LRESULT win_access_get_object(pf_native* native, WPARAM wparam, LPARAM lparam);
void win_access_detach(pf_native* native);
/* What each service can do, as PF_CAP_* bits, for pf_capabilities. */
uint32_t win_clipboard_caps(void);
uint32_t win_drag_caps(void);
uint32_t win_dialogs_caps(void);
uint32_t win_shell_caps(void);
uint32_t win_audio_caps(void);
uint32_t win_access_caps(void);

#endif
