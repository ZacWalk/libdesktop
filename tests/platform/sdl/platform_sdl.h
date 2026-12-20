// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the SDL suites share: a window's SDL window and the backend's record of it, and the events a window
// system makes, handed to the backend as SDL hands them - at once, on the loop's thread, as a message sent to a Windows
// window has its effect there at once. A place is a pixel of the window's client area; the event carries it as SDL
// does, in points. C17.

#ifndef PLATFORM_SDL_H
#define PLATFORM_SDL_H

#include "platform_tests.h"

#include "sdl_internal.h"

#include <SDL3/SDL.h>

SDL_Window* pt_sdl_window_of(uint64_t key);
/* The backend's record of a window, or null for a key not open. */
pf_native* pt_sdl_native_of(uint64_t key);
/* Hands the backend an event as SDL does. */
void pt_sdl_deliver(const SDL_Event* event);

void pt_sdl_move(uint64_t key, ld_point client);
void pt_sdl_button(uint64_t key, uint8_t button, bool down, ld_point client, uint8_t clicks);
/* The pointer's move to a place, and a press and release of the left button there. */
void pt_sdl_click(uint64_t key, ld_point client);
void pt_sdl_key(uint64_t key, SDL_Keycode code, SDL_Scancode scancode, bool down, SDL_Keymod mods, bool repeat);
void pt_sdl_text(uint64_t key, const char* utf8);
/* The input method's uncommitted text; start and length are in characters, as SDL counts them. */
void pt_sdl_editing(uint64_t key, const char* utf8, int start, int length);
void pt_sdl_wheel(uint64_t key, float x, float y, ld_point client, SDL_MouseWheelDirection direction);
void pt_sdl_window_event(uint64_t key, SDL_EventType type);
/* A finger of a touch screen, at a place of the window's client area. */
void pt_sdl_finger(uint64_t key, SDL_EventType type, SDL_FingerID finger, ld_point client);
/* A drop's event over a window - its begin, a position, a file or text, its end - as SDL makes them; data may be
   null. */
void pt_sdl_drop(uint64_t key, SDL_EventType type, ld_point client, const char* data);

#endif
