// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A video session for the tests that need SDL's clipboard or a window: SDL's offscreen driver, which needs no
// display and keeps the clipboard inside the process, unless the environment names a driver - SDL_VIDEODRIVER=x11 or
// wayland runs the same tests against the desktop's.

#pragma once

#include "test.h"

#include <SDL3/SDL.h>

#include <cstdio>

class video_session
{
public:
	video_session()
	{
		// Fails, as it should, where the environment names a driver: that one wins.
		// SDL's offscreen driver uses EGL/OpenGL which macOS lacks; dummy provides pure CPU surfaces there.
#ifdef __APPLE__
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
#else
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
#endif
		_started = SDL_InitSubSystem(SDL_INIT_VIDEO);
		if (_started) _driver = SDL_GetCurrentVideoDriver();
		else _error = SDL_GetError();
	}

	~video_session()
	{
		if (_started) SDL_QuitSubSystem(SDL_INIT_VIDEO);
	}

	video_session(const video_session&) = delete;
	video_session& operator=(const video_session&) = delete;

	bool started() const { return _started; }

	// The driver, or why there is none: what a failed check names, so a run says which display it had.
	std::string describe() const
	{
		return _started ? std::format("SDL video driver {}", _driver) : std::format("no video driver: {}", _error);
	}

	// What a run through this session cannot show. Said once a run: a driver that keeps the clipboard inside the
	// process shows how the code reads and writes it, and not that another program can.
	void say_what_it_cannot_check() const
	{
		static bool said = false;
		if (said || !_started) return;
		said = true;
		if (_driver == "offscreen" || _driver == "dummy")
		{
			std::printf(
				"NOTE  SDL's %s driver keeps the clipboard and drops in this process: nothing was checked across "
				"programs. SDL_VIDEODRIVER=x11 or wayland, with a display, runs the clipboard tests there.\n",
				_driver.c_str());
		}
	}

private:
	bool _started = false;
	std::string _driver;
	std::string _error;
};
