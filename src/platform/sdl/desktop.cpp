// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What SDL answers of the desktop around the windows - the pointer, and the primary display's size, scale and
// refresh rate - and the state SDL keeps for each thread, which a thread_init frees.

#include "libdesktop/platform.h"
#include "window_internal.h"
#include "../crash_internal.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <cmath>

namespace
{
	std::atomic<int> cached_primary_w{0};
	std::atomic<int> cached_primary_h{0};
	std::atomic<int> cached_primary_dpi{96};
	std::atomic<int> cached_display_hz{60};
	std::atomic<bool> display_metrics_cached{false};
}

void platform::sdl_detail::refresh_display_metrics()
{
	if ((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) == 0)
	{
		display_metrics_cached.store(false, std::memory_order_release);
		return;
	}
	const auto display = SDL_GetPrimaryDisplay();
	if (!display) return;

	const auto scale = std::max(0.5f, SDL_GetDisplayContentScale(display));
	SDL_Rect bounds{};
	if (SDL_GetDisplayBounds(display, &bounds))
	{
		cached_primary_w.store(core::round(bounds.w * scale), std::memory_order_relaxed);
		cached_primary_h.store(core::round(bounds.h * scale), std::memory_order_relaxed);
	}
	cached_primary_dpi.store(scale > 0.0f ? core::round(96.0 * scale) : 96, std::memory_order_relaxed);
	const auto* const mode = SDL_GetCurrentDisplayMode(display);
	cached_display_hz.store(mode && mode->refresh_rate >= 1.0f ? static_cast<int>(std::lround(mode->refresh_rate)) : 60,
	                        std::memory_order_relaxed);
	display_metrics_cached.store(true, std::memory_order_release);
}

core::pointi platform::cursor_position()
{
	float x = 0;
	float y = 0;
	if (!SDL_GetGlobalMouseState(&x, &y)) return {-1, -1};
	const auto all = sdl_detail::displays();
	if (!all.empty()) return sdl_detail::sdl_point_to_physical(x, y, all);
	const auto display = SDL_GetPrimaryDisplay();
	const auto scale = display ? std::max(0.5f, SDL_GetDisplayContentScale(display)) : 1.0f;
	return {core::round(x * scale), core::round(y * scale)};
}

core::sizei platform::primary_screen_size()
{
	if (display_metrics_cached.load(std::memory_order_acquire) && !is_ui_thread())
	{
		return {cached_primary_w.load(std::memory_order_relaxed), cached_primary_h.load(std::memory_order_relaxed)};
	}
	const auto display = SDL_GetPrimaryDisplay();
	SDL_Rect bounds{};
	if (!display || !SDL_GetDisplayBounds(display, &bounds)) return {};
	const auto scale = std::max(0.5f, SDL_GetDisplayContentScale(display));
	return {core::round(bounds.w * scale), core::round(bounds.h * scale)};
}

int platform::primary_screen_dpi()
{
	if (display_metrics_cached.load(std::memory_order_acquire) && !is_ui_thread())
	{
		return cached_primary_dpi.load(std::memory_order_relaxed);
	}
	const auto display = SDL_GetPrimaryDisplay();
	if (!display) return 96;
	const auto scale = SDL_GetDisplayContentScale(display);
	return scale > 0.0f ? core::round(96.0 * scale) : 96;
}

// 60 where the display is not known, as it is not until the video subsystem has started: a headless run never starts it.
int platform::display_frequency()
{
	if (display_metrics_cached.load(std::memory_order_acquire) && !is_ui_thread())
	{
		return cached_display_hz.load(std::memory_order_relaxed);
	}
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
