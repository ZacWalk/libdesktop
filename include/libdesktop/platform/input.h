// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: input as the platform reports it - the pointer, the wheel, keys, typed and composed text, the keyboard
// coming and going - in a window's client pixels. A backend turns the system's messages and events into these, and the
// loop hands them to the window's ui. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_INPUT_H
#define LIBDESKTOP_PLATFORM_INPUT_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A key is a virtual-key code, numbered as Windows numbers them: a letter or a digit is its upper-case ASCII - 'O', '7'
   - and the rest are these. A chord is a key with modifiers: PF_MOD_CTRL | 'O'. */
enum
{
	PF_KEY_NONE = 0,
	PF_KEY_BACKSPACE = 0x08,
	PF_KEY_TAB = 0x09,
	PF_KEY_ENTER = 0x0D,
	PF_KEY_SHIFT = 0x10,
	PF_KEY_CONTROL = 0x11,
	PF_KEY_ALT = 0x12,
	PF_KEY_PAUSE = 0x13,
	PF_KEY_CAPS_LOCK = 0x14,
	PF_KEY_ESCAPE = 0x1B,
	PF_KEY_SPACE = 0x20,
	PF_KEY_PAGE_UP = 0x21,
	PF_KEY_PAGE_DOWN = 0x22,
	PF_KEY_END = 0x23,
	PF_KEY_HOME = 0x24,
	PF_KEY_LEFT = 0x25,
	PF_KEY_UP = 0x26,
	PF_KEY_RIGHT = 0x27,
	PF_KEY_DOWN = 0x28,
	PF_KEY_PRINT_SCREEN = 0x2C,
	PF_KEY_INSERT = 0x2D,
	PF_KEY_DELETE = 0x2E,
	PF_KEY_LEFT_META = 0x5B,
	PF_KEY_RIGHT_META = 0x5C,
	PF_KEY_MENU = 0x5D,
	PF_KEY_NUMPAD_0 = 0x60, /* to PF_KEY_NUMPAD_0 + 9 */
	PF_KEY_NUMPAD_MULTIPLY = 0x6A,
	PF_KEY_NUMPAD_ADD = 0x6B,
	PF_KEY_NUMPAD_SEPARATOR = 0x6C,
	PF_KEY_NUMPAD_SUBTRACT = 0x6D,
	PF_KEY_NUMPAD_DECIMAL = 0x6E,
	PF_KEY_NUMPAD_DIVIDE = 0x6F,
	PF_KEY_F1 = 0x70, /* F1 to F24 are 0x70 to 0x87 */
	PF_KEY_F10 = 0x79,
	PF_KEY_F12 = 0x7B,
	PF_KEY_F13 = 0x7C,
	PF_KEY_NUM_LOCK = 0x90,
	PF_KEY_SCROLL_LOCK = 0x91,
	PF_KEY_BROWSER_BACK = 0xA6,
	PF_KEY_BROWSER_FORWARD = 0xA7,
	PF_KEY_BROWSER_REFRESH = 0xA8,
	PF_KEY_BROWSER_STOP = 0xA9,
	PF_KEY_BROWSER_SEARCH = 0xAA,
	PF_KEY_BROWSER_FAVORITES = 0xAB,
	PF_KEY_BROWSER_HOME = 0xAC,
	PF_KEY_VOLUME_MUTE = 0xAD,
	PF_KEY_VOLUME_DOWN = 0xAE,
	PF_KEY_VOLUME_UP = 0xAF,
	PF_KEY_MEDIA_NEXT_TRACK = 0xB0,
	PF_KEY_MEDIA_PREV_TRACK = 0xB1,
	PF_KEY_MEDIA_STOP = 0xB2,
	PF_KEY_MEDIA_PLAY_PAUSE = 0xB3,
	PF_KEY_SEMICOLON = 0xBA,
	PF_KEY_EQUAL = 0xBB,
	PF_KEY_COMMA = 0xBC,
	PF_KEY_MINUS = 0xBD,
	PF_KEY_PERIOD = 0xBE,
	PF_KEY_SLASH = 0xBF,
	PF_KEY_GRAVE = 0xC0,
	PF_KEY_LEFT_BRACKET = 0xDB,
	PF_KEY_BACKSLASH = 0xDC,
	PF_KEY_RIGHT_BRACKET = 0xDD,
	PF_KEY_APOSTROPHE = 0xDE,
	PF_KEY_OEM_102 = 0xE2 /* the key between left Shift and Z on an ISO keyboard */
};

/* The most key codes the keyboard's state is kept for: every code is below it. */
enum
{
	PF_KEY_LIMIT = 256
};

/* Modifiers, above the key code, so that a chord is one number. */
enum
{
	PF_MOD_SHIFT = 0x0100,
	PF_MOD_CTRL = 0x0200,
	PF_MOD_ALT = 0x0400,
	PF_MOD_META = 0x0800,   /* Command on macOS, the Windows key elsewhere */
	PF_MOD_REPEAT = 0x1000, /* a key down the keyboard repeated while the key was held */
	PF_MOD_ALTGR = 0x2000   /* the key types a character with the layout's AltGr: text, not a shortcut */
};

typedef enum pf_input_kind
{
	PF_IN_NONE = 0,
	PF_IN_POINTER_MOVE,  /* at */
	PF_IN_POINTER_DOWN,  /* at, button, clicks */
	PF_IN_POINTER_UP,    /* at, button */
	PF_IN_POINTER_LEAVE, /* the pointer left the window */
	PF_IN_WHEEL,         /* at, dx, dy: pixels, positive moving the content down and right */
	PF_IN_KEY_DOWN,      /* key, mods */
	PF_IN_KEY_UP,        /* key, mods */
	PF_IN_TEXT,          /* text: UTF-8 typed or committed by the input method, valid for the call */
	/* The input method's uncommitted text: text, with dx the caret and dy the length of the clause being converted, as
	   UTF-8 byte offsets into it. Empty text ends the composition; what it commits arrives as PF_IN_TEXT. */
	PF_IN_COMPOSE,
	PF_IN_FOCUS,       /* the window gained the keyboard (button 1) or lost it (button 0) */
	PF_IN_CAPTURE_LOST /* the system took the pointer from a press: it ends without being performed */
} pf_input_kind;

enum
{
	PF_INPUT_KIND_COUNT = 12
};

typedef enum pf_button
{
	PF_BUTTON_LEFT = 0,
	PF_BUTTON_MIDDLE,
	PF_BUTTON_RIGHT,
	PF_BUTTON_BACK,
	PF_BUTTON_FORWARD
} pf_button;

/* What the pointer is: touch arrives as the pointer's - a tap is a click, a pan the wheel, a pinch the wheel with
   PF_MOD_CTRL. */
typedef enum pf_pointer_kind
{
	PF_POINTER_MOUSE = 0,
	PF_POINTER_PEN,
	PF_POINTER_TOUCH
} pf_pointer_kind;

/* One event, in the window's client pixels. Zero is the default of every field. */
typedef struct pf_input
{
	uint8_t kind;    /* pf_input_kind */
	uint8_t button;  /* pf_button */
	uint8_t clicks;  /* 2: the press is a double click */
	uint8_t pointer; /* pf_pointer_kind */
	uint16_t key;
	uint16_t mods;
	ld_point at;
	int32_t dx;
	int32_t dy;
	dd_string text;
	/* The platform's clock in milliseconds when it happened; 0: a backend gave none, and the loop stamps it. */
	uint64_t time_ms;
} pf_input;

/* What the loop answers for an input a window was given. */
enum
{
	PF_INPUT_HANDLED = 1, /* the window took it: nothing else - the system's default - should see it */
	PF_INPUT_DEFERRED = 2 /* pf_window_input queued it; the window's answer is not yet known */
};

#ifdef __cplusplus
}
#endif

#endif
