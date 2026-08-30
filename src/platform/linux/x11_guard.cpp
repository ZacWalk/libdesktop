// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Keeps an X server's refusal of SDL's wake-up message for a window that has closed from ending the process,
// behind the guard_display_wakeups seam posix/system.h declares.

#include "libdesktop/platform.h"
#include "../posix/system.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <cstring>
#include <dlfcn.h>

// SDL's X11 driver is built with these same headers, so where they are missing there is no X11 driver to guard.
#if __has_include(<X11/Xlib.h>) && __has_include(<X11/Xproto.h>)
#define LIBDESKTOP_XLIB 1
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#endif

#ifdef LIBDESKTOP_XLIB
namespace
{
	std::atomic<XErrorHandler> previous_handler{nullptr};

	// Any thread that posts UI work makes SDL wake the event loop with a message to its newest window, which the loop
	// may close before the server handles it. The server answers BadWindow, and Xlib's default handler ends the
	// process: SDL installs none for this message.
	int ignore_wakeup_to_closed_window(Display* display, XErrorEvent* error)
	{
		if (error->error_code == BadWindow && error->request_code == X_SendEvent) return 0;
		const auto previous = previous_handler.load();
		return previous ? previous(display, error) : 0;
	}
}
#endif

void platform::sys::guard_display_wakeups()
{
#ifdef LIBDESKTOP_XLIB
	const auto* const driver = SDL_GetCurrentVideoDriver();
	if (!driver || std::strcmp(driver, "x11") != 0) return;

	// SDL has loaded libX11 by now, and links none: this finds that copy and never loads one.
	void* const xlib = dlopen("libX11.so.6", RTLD_NOW | RTLD_NOLOAD);
	if (!xlib) return;

	using set_error_handler = XErrorHandler (*)(XErrorHandler);
	if (const auto set_handler = reinterpret_cast<set_error_handler>(dlsym(xlib, "XSetErrorHandler")))
	{
		// SDL swaps handlers around some requests and restores what it found, so this one stays in the chain.
		const auto previous = set_handler(ignore_wakeup_to_closed_window);
		if (previous != ignore_wakeup_to_closed_window) previous_handler = previous;
	}

	dlclose(xlib);
#endif
}
