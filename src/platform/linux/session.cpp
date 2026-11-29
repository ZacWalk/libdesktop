// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Whether the session is locked, on Linux: in an X11 session, whether the X server's screen saver - which a
// lock screen there is - is on, through libX11 and libXss loaded by name. Without their headers at build time or the
// libraries at run time there is no answer, and Wayland gives an application none.

#include "libdesktop/platform.h"

#include <cstdlib>
#include <mutex>
#include <string_view>

#if __has_include(<X11/Xlib.h>) && __has_include(<X11/extensions/scrnsaver.h>)
#define LIBDESKTOP_XSS 1
#include <dlfcn.h>
#include <X11/Xlib.h>
#include <X11/extensions/scrnsaver.h>
#endif

#ifdef LIBDESKTOP_XSS
namespace
{
	std::string_view environment(const char* const name)
	{
		const char* const value = std::getenv(name);
		return value ? value : "";
	}

	// Xwayland, the X server of a Wayland session, knows nothing of the Wayland session's lock.
	bool x11_session()
	{
		const auto type = environment("XDG_SESSION_TYPE");
		if (!type.empty()) return type == "x11";
		return environment("WAYLAND_DISPLAY").empty() && !environment("DISPLAY").empty();
	}

	// A connection of its own to the session's X server, opened once, kept for the process, and asked by one thread at
	// a time.
	class screen_saver
	{
		void* _x11 = nullptr;
		void* _xss = nullptr;
		decltype(&XOpenDisplay) _open_display = nullptr;
		decltype(&XDefaultRootWindow) _default_root = nullptr;
		decltype(&XScreenSaverQueryExtension) _query_extension = nullptr;
		decltype(&XScreenSaverQueryInfo) _query_info = nullptr;
		Display* _display = nullptr;
		Window _root = 0;

		template <class function> static bool bind(void* const library, const char* const name, function& target)
		{
			target = reinterpret_cast<function>(dlsym(library, name));
			return target != nullptr;
		}

	public:
		screen_saver()
		{
			if (!x11_session()) return;
			_x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
			_xss = dlopen("libXss.so.1", RTLD_NOW | RTLD_LOCAL);
			if (!_x11 || !_xss) return;
			if (!bind(_x11, "XOpenDisplay", _open_display) || !bind(_x11, "XDefaultRootWindow", _default_root) ||
			    !bind(_xss, "XScreenSaverQueryExtension", _query_extension) ||
			    !bind(_xss, "XScreenSaverQueryInfo", _query_info))
				return;
			auto* const display = _open_display(nullptr);
			if (!display) return;
			int event_base = 0;
			int error_base = 0;
			if (!_query_extension(display, &event_base, &error_base)) return;
			_display = display;
			_root = _default_root(display);
		}

		bool on()
		{
			if (!_display) return false;
			XScreenSaverInfo info{};
			return _query_info(_display, _root, &info) != 0 && info.state == ScreenSaverOn;
		}
	};
}
#endif

bool platform::is_screen_locked()
{
#ifdef LIBDESKTOP_XSS
	static std::mutex mutex;
	// Never freed: the process keeps its connection to the end, after which the server closes it.
	static auto* const saver = new screen_saver;
	const std::lock_guard lock(mutex);
	return saver->on();
#else
	return false;
#endif
}
