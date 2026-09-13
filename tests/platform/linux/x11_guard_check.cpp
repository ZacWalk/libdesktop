// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The platform smoke's check that an X server's refusal of a message to a window that has gone does not end
// the process, as Xlib's default handler would. SDL sends such a message to wake the event loop, to the newest
// window, which the loop may have closed by the time the server handles it.

#include "x11_guard_check.h"

#include <atomic>
#include <dlfcn.h>
#include <format>

// Xlib is found by name, as SDL finds it, and its headers are those SDL's X11 driver is built with: without them there
// is no X11 driver for the check to run on.
#if __has_include(<X11/Xlib.h>) && __has_include(<X11/Xproto.h>)
#define LIBDESKTOP_SMOKE_XLIB 1
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#endif

#ifdef LIBDESKTOP_SMOKE_XLIB
namespace
{
	struct xlib
	{
		Display* (*open_display)(const char*) = nullptr;
		int (*close_display)(Display*) = nullptr;
		Window (*root_window)(Display*, int) = nullptr;
		Window (*create_window)(Display*, Window, int, int, unsigned, unsigned, unsigned, unsigned long,
		                        unsigned long) = nullptr;
		int (*destroy_window)(Display*, Window) = nullptr;
		Atom (*intern_atom)(Display*, const char*, int) = nullptr;
		Status (*send_event)(Display*, Window, int, long, XEvent*) = nullptr;
		int (*sync)(Display*, int) = nullptr;
		XErrorHandler (*set_error_handler)(XErrorHandler) = nullptr;
	};

	template <typename F> bool resolve(void* const library, const char* const name, F& function)
	{
		function = reinterpret_cast<F>(dlsym(library, name));
		return function != nullptr;
	}

	// The library stays open: SDL finds this copy when it starts the X11 driver.
	bool load(xlib& x)
	{
		void* const library = dlopen("libX11.so.6", RTLD_NOW);
		return library && resolve(library, "XOpenDisplay", x.open_display) &&
		       resolve(library, "XCloseDisplay", x.close_display) && resolve(library, "XRootWindow", x.root_window) &&
		       resolve(library, "XCreateSimpleWindow", x.create_window) &&
		       resolve(library, "XDestroyWindow", x.destroy_window) && resolve(library, "XInternAtom", x.intern_atom) &&
		       resolve(library, "XSendEvent", x.send_event) && resolve(library, "XSync", x.sync) &&
		       resolve(library, "XSetErrorHandler", x.set_error_handler);
	}

	// What the server last refused, with the handler the loop installed behind it: the loop's ignores the refusal
	// being provoked, where Xlib's own would end the process before this one reported.
	std::atomic<int> refused_error = 0;
	std::atomic<int> refused_request = 0;
	XErrorHandler behind = nullptr;

	int note_error(Display* display, XErrorEvent* error)
	{
		refused_error = error->error_code;
		refused_request = error->request_code;
		return behind ? behind(display, error) : 0;
	}

	class x11_guard_app final : public platform::app
	{
	public:
		// Everything is done here, once the loop has started SDL's video driver and installed what guards it.
		bool init(std::string_view) override
		{
			constexpr auto checks = 2;
			auto failures = checks;
			xlib x;
			Display* display = nullptr;

			if (load(x) && (display = x.open_display(nullptr)))
			{
				// A window made and destroyed on a connection of the check's own, so that the server holds no such window.
				const auto gone = x.create_window(display, x.root_window(display, 0), 0, 0, 1, 1, 0, 0, 0);
				x.destroy_window(display, gone);
				x.sync(display, False);

				XClientMessageEvent message{};
				message.type = ClientMessage;
				message.display = display;
				message.window = gone;
				message.message_type = x.intern_atom(display, "_LIBDESKTOP_SMOKE", False);
				message.format = 8;

				behind = x.set_error_handler(note_error);
				x.send_event(display, gone, False, NoEventMask, reinterpret_cast<XEvent*>(&message));
				x.sync(display, False);
				x.set_error_handler(behind);
				x.close_display(display);

				// The server refused the message; and reaching this line is the other check: the process lives.
				failures = refused_error == BadWindow && refused_request == X_SendEvent ? 0 : 1;
			}

			platform::write_stdout(std::format("X11 error guard: {} checks, {} failed\n", checks, failures));
			platform::quit(failures == 0 ? 0 : 1);
			return false;
		}

		void crash(const platform::crash_info&) override {}
		void save_recovery_state() override {}
	};
}
#endif

bool x11_server_reachable()
{
#ifdef LIBDESKTOP_SMOKE_XLIB
	xlib x;
	if (!load(x)) return false;
	Display* const display = x.open_display(nullptr);
	if (!display) return false;
	x.close_display(display);
	return true;
#else
	return false;
#endif
}

std::unique_ptr<platform::app> make_x11_guard_check()
{
#ifdef LIBDESKTOP_SMOKE_XLIB
	return std::make_unique<x11_guard_app>();
#else
	return {};
#endif
}
