// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the keys ui names, for the keys SDL reports. ui's keys are Windows' virtual-key codes - a letter or a digit
// is its upper-case ASCII - so what SDL calls a key is turned into one: by what it types, where that is a Latin letter,
// a digit or a mark; and by where it sits on a US keyboard where it is not, so Ctrl+C is Ctrl+C on a Cyrillic layout as
// it is on Windows. It is fenced: it names SDL's keys.

#include "sdl_internal.h"

enum
{
	KEY_PAUSE = 0x13,
	KEY_CAPS_LOCK = 0x14,
	KEY_PRINT_SCREEN = 0x2C,
	KEY_LEFT_META = 0x5B,
	KEY_RIGHT_META = 0x5C,
	KEY_MENU = 0x5D,
	KEY_NUMPAD0 = 0x60,
	KEY_NUMPAD_MULTIPLY = 0x6A,
	KEY_NUMPAD_ADD = 0x6B,
	KEY_NUMPAD_SEPARATOR = 0x6C,
	KEY_NUMPAD_SUBTRACT = 0x6D,
	KEY_NUMPAD_DECIMAL = 0x6E,
	KEY_NUMPAD_DIVIDE = 0x6F,
	KEY_F13 = 0x7C,
	KEY_NUM_LOCK = 0x90,
	KEY_SCROLL_LOCK = 0x91,
	KEY_BROWSER_BACK = 0xA6,
	KEY_BROWSER_FORWARD = 0xA7,
	KEY_BROWSER_REFRESH = 0xA8,
	KEY_BROWSER_STOP = 0xA9,
	KEY_BROWSER_SEARCH = 0xAA,
	KEY_BROWSER_FAVORITES = 0xAB,
	KEY_BROWSER_HOME = 0xAC,
	KEY_VOLUME_MUTE = 0xAD,
	KEY_VOLUME_DOWN = 0xAE,
	KEY_VOLUME_UP = 0xAF,
	KEY_MEDIA_NEXT_TRACK = 0xB0,
	KEY_MEDIA_PREV_TRACK = 0xB1,
	KEY_MEDIA_STOP = 0xB2,
	KEY_MEDIA_PLAY_PAUSE = 0xB3,
	KEY_SEMICOLON = 0xBA,
	KEY_EQUAL = 0xBB,
	KEY_COMMA = 0xBC,
	KEY_MINUS = 0xBD,
	KEY_PERIOD = 0xBE,
	KEY_SLASH = 0xBF,
	KEY_GRAVE = 0xC0,
	KEY_LEFT_BRACKET = 0xDB,
	KEY_BACKSLASH = 0xDC,
	KEY_RIGHT_BRACKET = 0xDD,
	KEY_APOSTROPHE = 0xDE,
	KEY_OEM_102 = 0xE2
};

uint16_t sdl_mods_of(SDL_Keymod mods)
{
	uint16_t result = 0;
	if ((mods & SDL_KMOD_SHIFT) != 0)
	{
		result |= PF_MOD_SHIFT;
	}
	if ((mods & SDL_KMOD_CTRL) != 0)
	{
		result |= PF_MOD_CTRL;
	}
	if ((mods & SDL_KMOD_ALT) != 0)
	{
		result |= PF_MOD_ALT;
	}
	if ((mods & SDL_KMOD_GUI) != 0)
	{
		result |= PF_MOD_META;
	}
	return result;
}

/* What the key types where it is a Latin letter, a digit or a mark, or what it is as a key in itself. */
static uint16_t from_keycode(SDL_Keycode key)
{
	if (key >= SDLK_A && key <= SDLK_Z)
	{
		return (uint16_t)('A' + (key - SDLK_A));
	}
	if (key >= SDLK_0 && key <= SDLK_9)
	{
		return (uint16_t)('0' + (key - SDLK_0));
	}
	if (key >= SDLK_F1 && key <= SDLK_F12)
	{
		return (uint16_t)(PF_KEY_F1 + (key - SDLK_F1));
	}
	if (key >= SDLK_F13 && key <= SDLK_F24)
	{
		return (uint16_t)(KEY_F13 + (key - SDLK_F13));
	}
	if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
	{
		return (uint16_t)(KEY_NUMPAD0 + 1 + (key - SDLK_KP_1));
	}
	switch (key)
	{
	case SDLK_KP_0: return KEY_NUMPAD0;
	case SDLK_BACKSPACE: return PF_KEY_BACKSPACE;
	case SDLK_TAB: return PF_KEY_TAB;
	case SDLK_RETURN:
	case SDLK_KP_ENTER: return PF_KEY_ENTER;
	case SDLK_LSHIFT:
	case SDLK_RSHIFT: return PF_KEY_SHIFT;
	case SDLK_LCTRL:
	case SDLK_RCTRL: return PF_KEY_CONTROL;
	case SDLK_LALT:
	case SDLK_RALT: return PF_KEY_ALT;
	case SDLK_PAUSE: return KEY_PAUSE;
	case SDLK_CAPSLOCK: return KEY_CAPS_LOCK;
	case SDLK_ESCAPE: return PF_KEY_ESCAPE;
	case SDLK_SPACE: return PF_KEY_SPACE;
	case SDLK_PAGEUP: return PF_KEY_PAGE_UP;
	case SDLK_PAGEDOWN: return PF_KEY_PAGE_DOWN;
	case SDLK_END: return PF_KEY_END;
	case SDLK_HOME: return PF_KEY_HOME;
	case SDLK_LEFT: return PF_KEY_LEFT;
	case SDLK_UP: return PF_KEY_UP;
	case SDLK_RIGHT: return PF_KEY_RIGHT;
	case SDLK_DOWN: return PF_KEY_DOWN;
	case SDLK_PRINTSCREEN: return KEY_PRINT_SCREEN;
	case SDLK_INSERT: return PF_KEY_INSERT;
	case SDLK_DELETE: return PF_KEY_DELETE;
	case SDLK_LGUI: return KEY_LEFT_META;
	case SDLK_RGUI: return KEY_RIGHT_META;
	case SDLK_APPLICATION: return KEY_MENU;
	case SDLK_KP_MULTIPLY: return KEY_NUMPAD_MULTIPLY;
	case SDLK_KP_PLUS: return KEY_NUMPAD_ADD;
	case SDLK_KP_COMMA: return KEY_NUMPAD_SEPARATOR;
	case SDLK_KP_MINUS: return KEY_NUMPAD_SUBTRACT;
	case SDLK_KP_PERIOD: return KEY_NUMPAD_DECIMAL;
	case SDLK_KP_DIVIDE: return KEY_NUMPAD_DIVIDE;
	case SDLK_NUMLOCKCLEAR: return KEY_NUM_LOCK;
	case SDLK_SCROLLLOCK: return KEY_SCROLL_LOCK;
	case SDLK_AC_BACK: return KEY_BROWSER_BACK;
	case SDLK_AC_FORWARD: return KEY_BROWSER_FORWARD;
	case SDLK_AC_REFRESH: return KEY_BROWSER_REFRESH;
	case SDLK_AC_STOP: return KEY_BROWSER_STOP;
	case SDLK_AC_SEARCH: return KEY_BROWSER_SEARCH;
	case SDLK_AC_BOOKMARKS: return KEY_BROWSER_FAVORITES;
	case SDLK_AC_HOME: return KEY_BROWSER_HOME;
	case SDLK_MUTE: return KEY_VOLUME_MUTE;
	case SDLK_VOLUMEDOWN: return KEY_VOLUME_DOWN;
	case SDLK_VOLUMEUP: return KEY_VOLUME_UP;
	case SDLK_MEDIA_NEXT_TRACK: return KEY_MEDIA_NEXT_TRACK;
	case SDLK_MEDIA_PREVIOUS_TRACK: return KEY_MEDIA_PREV_TRACK;
	case SDLK_MEDIA_STOP: return KEY_MEDIA_STOP;
	case SDLK_MEDIA_PLAY_PAUSE: return KEY_MEDIA_PLAY_PAUSE;
	case SDLK_SEMICOLON: return KEY_SEMICOLON;
	case SDLK_EQUALS: return KEY_EQUAL;
	case SDLK_COMMA: return KEY_COMMA;
	case SDLK_MINUS: return KEY_MINUS;
	case SDLK_PERIOD: return KEY_PERIOD;
	case SDLK_SLASH: return KEY_SLASH;
	case SDLK_GRAVE: return KEY_GRAVE;
	case SDLK_LEFTBRACKET: return KEY_LEFT_BRACKET;
	case SDLK_BACKSLASH: return KEY_BACKSLASH;
	case SDLK_RIGHTBRACKET: return KEY_RIGHT_BRACKET;
	case SDLK_APOSTROPHE: return KEY_APOSTROPHE;
	default: return 0;
	}
}

/* Where the key is on a US keyboard, for a layout whose keys type something ui has no code for. */
static uint16_t from_scancode(SDL_Scancode scancode)
{
	if (scancode >= SDL_SCANCODE_A && scancode <= SDL_SCANCODE_Z)
	{
		return (uint16_t)('A' + (scancode - SDL_SCANCODE_A));
	}
	if (scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_9)
	{
		return (uint16_t)('1' + (scancode - SDL_SCANCODE_1));
	}
	/* The scancode is a number from the system, of the hundreds SDL names: switched on as one. */
	switch ((uint32_t)scancode)
	{
	case SDL_SCANCODE_0: return '0';
	case SDL_SCANCODE_MINUS: return KEY_MINUS;
	case SDL_SCANCODE_EQUALS: return KEY_EQUAL;
	case SDL_SCANCODE_LEFTBRACKET: return KEY_LEFT_BRACKET;
	case SDL_SCANCODE_RIGHTBRACKET: return KEY_RIGHT_BRACKET;
	case SDL_SCANCODE_BACKSLASH: return KEY_BACKSLASH;
	case SDL_SCANCODE_SEMICOLON: return KEY_SEMICOLON;
	case SDL_SCANCODE_APOSTROPHE: return KEY_APOSTROPHE;
	case SDL_SCANCODE_GRAVE: return KEY_GRAVE;
	case SDL_SCANCODE_COMMA: return KEY_COMMA;
	case SDL_SCANCODE_PERIOD: return KEY_PERIOD;
	case SDL_SCANCODE_SLASH: return KEY_SLASH;
	default: return 0;
	}
}

uint16_t sdl_key_of(SDL_Keycode key, SDL_Scancode scancode)
{
	/* The key between left Shift and Z on ISO keyboards is known by its place: its keycode is whatever the layout
	   prints there. */
	if (scancode == SDL_SCANCODE_NONUSBACKSLASH)
	{
		return KEY_OEM_102;
	}
	const uint16_t typed = from_keycode(key);
	return typed != 0 ? typed : from_scancode(scancode);
}
