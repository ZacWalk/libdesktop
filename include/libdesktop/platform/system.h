// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system as a window shows it: its theme and the changes to it, its screens and their scale and refresh,
// what the session reports, what this platform can and cannot do, and how long the user has been away. Every call is
// for the loop's thread, but where one says otherwise. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_SYSTEM_H
#define LIBDESKTOP_PLATFORM_SYSTEM_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- What the session reports ------------------------------------------------------------------------------------ */

typedef enum pf_system_event
{
	PF_SYS_OPTIONS_CHANGED = 1, /* a system setting changed: number formats, the scroll lines, the caret's blink */
	PF_SYS_SCREEN_LOCKED,       /* nothing the application shows can be seen */
	PF_SYS_SCREEN_UNLOCKED,
	PF_SYS_SUSPENDING, /* the machine is going to sleep */
	PF_SYS_RESUMED,
	/* The user is logging off or shutting down, and the system may end the process at any moment after: once the
	   listener has heard it, the platform calls the application's stop at once - where it saves what it must - and ends
	   the run. */
	PF_SYS_SESSION_ENDING,
	PF_SYS_DEVICES_CHANGED,   /* a device came or went: an audio endpoint, a drive */
	PF_SYS_SCREENS_CHANGED,   /* a screen came or went, or changed its place or size: pf_monitors lists them again */
	PF_SYS_CLIPBOARD_CHANGED, /* another program put something on the clipboard: what a paste offers may differ */
	/* The appearance changed - dark or light, high contrast, the accent: pf_system_appearance says it, and every
	   window's ui has been given the theme that follows it. */
	PF_SYS_APPEARANCE_CHANGED,
	/* The graphics device the windows are drawn on was lost - removed, reset or taken away - so what the application
	   made on it is gone: a hardware video decoder made on the platform's device. Told once for a loss. Every window is
	   drawn by the CPU from then on, and the next start of an application with a name is a recovery session
	   (pf_render). */
	PF_SYS_GRAPHICS_DEVICE_LOST
} pf_system_event;

enum
{
	PF_SYSTEM_EVENT_COUNT = 11
};

/* Hears what the session reports, on the loop's thread, between passes. */
typedef void pf_system_fn(void* ctx, pf_system_event event);

/* Makes fn the run's listener - one at a time - or, with null, stops it. What the platform does for each - drawing a
   window again once it can be seen, a theme for the appearance, the run's end for the session's - it does whether or
   not anyone listens. DD_NOT_FOUND when no run is going. */
dd_status pf_system_listen(pf_system_fn* fn, void* ctx);

/* ---- The appearance ---------------------------------------------------------------------------------------------- */

typedef struct pf_appearance
{
	bool dark;          /* the applications' colour preference: dark rather than light */
	bool high_contrast; /* a high-contrast theme, whose colours pf_system_color_value gives */
	uint32_t accent;    /* the user's accent colour as 0xAABBGGRR; 0: the system names none */
} pf_appearance;

pf_appearance pf_system_appearance(void);

/* A colour of a high-contrast theme. */
typedef enum pf_system_color
{
	PF_COLOR_WINDOW = 0,
	PF_COLOR_WINDOW_TEXT,
	PF_COLOR_DESKTOP,
	PF_COLOR_BUTTON_FACE,
	PF_COLOR_BUTTON_TEXT,
	PF_COLOR_HIGHLIGHT,
	PF_COLOR_HIGHLIGHT_TEXT,
	PF_COLOR_GRAY_TEXT,
	PF_COLOR_SCROLLBAR
} pf_system_color;

enum
{
	PF_SYSTEM_COLOR_COUNT = 9
};

/* The colour as 0xAABBGGRR, opaque; 0 for a value that is no pf_system_color. */
uint32_t pf_system_color_value(pf_system_color color);

/* Formats only the calendar date of a wall-clock time (100 ns intervals since 1601-01-01), without a time-zone
   conversion. Uses the system's short date where available, ISO otherwise. Writes UTF-8 without a terminator and
   puts its size in *len; DD_TOO_SMALL reports the required size without writing. */
dd_status pf_format_calendar_day(int64_t local, dd_slice_u8 out, size_t* len);

/* ---- The screens ------------------------------------------------------------------------------------------------- */

typedef struct pf_monitor
{
	ld_rect bounds;      /* in screen pixels */
	ld_rect work;        /* what windows may cover: the bounds less the taskbar and the docks */
	double scale;        /* pixels to a logical unit: its density over 96 DPI */
	uint32_t refresh_hz; /* its refresh rate; 60 where the system does not say */
	bool primary;
	char id
		[64]; /* what names it from one run to the next, for an application to remember it by; UTF-8, NUL-terminated */
	char name[64]; /* what the screen calls itself, for a person choosing among them; empty where it gives none */
} pf_monitor;

typedef struct pf_monitor_slice
{
	pf_monitor* p;
	size_t len;
} pf_monitor_slice;

/* The desktop's screens, the primary first, into out: *count is how many there are, which may be more than out holds,
   and DD_TOO_SMALL says so after filling what fits. */
dd_status pf_monitors(pf_monitor_slice out, size_t* count);

/* The refresh rate of the screen window is most on - how often a frame it wants comes - or the primary screen's for
   PF_NO_WINDOW, or a window that is not open. A window is named from the loop's thread; PF_NO_WINDOW from any, where
   another thread may be given the primary's rate as the loop's thread last read it. */
uint32_t pf_display_hz(uint64_t window);

/* ---- What the platform can do ------------------------------------------------------------------------------------ */

/* As bits: a query that says no where the platform has not got it, never a success it did not have. Each service's
   calls answer DD_UNSUPPORTED to match. */
enum
{
	PF_CAP_GPU = 1u << 0,     /* windows can be drawn on the GPU */
	PF_CAP_POPUPS = 1u << 1,  /* popup windows leave their owner */
	PF_CAP_LAYERED = 1u << 2, /* popups with per-pixel alpha */
	PF_CAP_CLIPBOARD_FILES = 1u << 3,
	PF_CAP_CLIPBOARD_IMAGES = 1u << 4,
	PF_CAP_CLIPBOARD_HTML = 1u << 5,
	PF_CAP_DRAG_IN = 1u << 6, /* drops reach windows that accept them */
	PF_CAP_DRAG_OUT = 1u << 7,
	PF_CAP_FILE_DIALOGS = 1u << 8,
	PF_CAP_TRAY = 1u << 9,
	PF_CAP_TASKBAR_PROGRESS = 1u << 10,
	PF_CAP_NOTIFICATIONS = 1u << 11,
	PF_CAP_AUDIO = 1u << 12,
	PF_CAP_ACCESSIBILITY = 1u << 13, /* the system's assistive technology reads the windows' snapshots */
	PF_CAP_DRAWN_CAPTION = 1u
	                       << 14, /* the platform hit-tests a drawn caption, and snap layouts work over its maximise */
	PF_CAP_DARK_CAPTION = 1u << 15,
	PF_CAP_GLOBAL_MENU = 1u << 16, /* one menu bar serves every window, the system's own (macOS) */
	PF_CAP_SPELLING = 1u << 17     /* the system has a spell checker with a dictionary (shell.h) */
};

uint32_t pf_capabilities(void);

/* The device the renderer draws with, for a decoder to make its frames on the same GPU: on Windows the Direct3D 11
   device (an ID3D11Device*, made with video support where the driver has it), which the caller does not release -
   AddRef it to keep it past the renderer's own loss of it; NULL elsewhere, before the first window is drawn on the
   GPU, or when drawing in software. */
void* pf_gpu_device(void);

/* The renderer's device in words, for people to read: "Direct3D 11.1 (NVIDIA GeForce RTX 4070)". Empty when drawing
   in software, and before the first window is drawn on the GPU. UI thread; good until the device is lost. */
dd_string pf_gpu_description(void);

/* The system's own description, for diagnostics and the agent: "Windows 11 10.0.26100". Static. */
dd_string pf_system_description(void);

/* Seconds since the user last pressed a key or a button, moved the pointer or touched the screen in one of the
   application's windows, or since pf_note_input: for an application that idles. */
double pf_idle_seconds(void);
/* Starts that measure again, for input the platform does not see: a game controller the application reads itself. */
void pf_note_input(void);

/* How long the caret stays on, in milliseconds, as the user set it; 0 for a caret that does not blink. */
uint32_t pf_caret_blink_ms(void);

#ifdef __cplusplus
}
#endif

#endif
