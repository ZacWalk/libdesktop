// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What SDL answers of the desktop around the windows - the pointer, and the primary display's size, scale and
// refresh rate - and the state SDL keeps for each thread, which a thread_init frees.

#include "libdesktop/platform.h"
#include "../crash_internal.h"

#include <SDL3/SDL.h>

#include <cmath>

core::pointi platform::cursor_position()
{
	float x = 0;
	float y = 0;
	if (!SDL_GetGlobalMouseState(&x, &y)) return {-1, -1};
	const auto display = SDL_GetPrimaryDisplay();
	const auto scale = display ? std::max(0.5f, SDL_GetDisplayContentScale(display)) : 1.0f;
	return {core::round(x * scale), core::round(y * scale)};
}

core::sizei platform::primary_screen_size()
{
	const auto display = SDL_GetPrimaryDisplay();
	SDL_Rect bounds{};
	if (!display || !SDL_GetDisplayBounds(display, &bounds)) return {};
	const auto scale = std::max(0.5f, SDL_GetDisplayContentScale(display));
	return {core::round(bounds.w * scale), core::round(bounds.h * scale)};
}

int platform::primary_screen_dpi()
{
	const auto display = SDL_GetPrimaryDisplay();
	if (!display) return 96;
	const auto scale = SDL_GetDisplayContentScale(display);
	return scale > 0.0f ? core::round(96.0 * scale) : 96;
}

// 60 where the display is not known, as it is not until the video subsystem has started: a headless run never starts it.
int platform::display_frequency()
{
	if ((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) == 0) return 60;
	const auto display = SDL_GetPrimaryDisplay();
	const auto* const mode = display ? SDL_GetCurrentDisplayMode(display) : nullptr;
	return mode && mode->refresh_rate >= 1.0f ? static_cast<int>(std::lround(mode->refresh_rate)) : 60;
}

platform::thread_init::thread_init() : thread_init(thread_purpose::shell)
{
}

// There are no apartments here: every purpose is the crash handler's stack and SDL's per-thread state.
platform::thread_init::thread_init(const thread_purpose purpose) : _purpose(purpose)
{
	detail::use_crash_stack();
}

// SDL keeps text for each thread that calls it, and frees that for a thread it did not start only here.
platform::thread_init::~thread_init()
{
	SDL_CleanupTLS();
}

bool platform::thread_init::ready() const
{
	return true;
}
