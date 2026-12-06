// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI application callbacks layered over platform::app.

#pragma once

#include "libdesktop/render.h"
#include "libdesktop/ui/fwd.h"
#include "libdesktop/ui/style.h"

namespace ui
{
	// Whether a command runs, or a drawn menu is open for input, which counts as one: what must not start meanwhile -
	// a command's tooltip, a key repeating a command - asks first.
	bool is_command_active();

	// Whether a command runs, the drawn menus open for input counted out: a menu shows commands rather than running one,
	// so an application that makes its commands unavailable while one runs asks this, or a menu's own items would dim
	// under it. A menu opened from a running command's dialog leaves that command running.
	bool is_command_running();

	// Whether a drawn menu is open for input.
	bool is_menu_active();

	// A command running, for as long as the scope lives; they nest.
	class command_scope
	{
	public:
		command_scope();
		~command_scope();
		command_scope(const command_scope&) = delete;
		command_scope& operator=(const command_scope&) = delete;
	};

	// A drawn menu open for input - and so a command active - for as long as the scope lives: an application tracking
	// a menu of its own marks it with one.
	class menu_scope
	{
		command_scope _command;

	public:
		menu_scope();
		~menu_scope();
		menu_scope(const menu_scope&) = delete;
		menu_scope& operator=(const menu_scope&) = delete;
	};

	// When the application's ui::app was made: the session's start, in UTC.
	core::date_t session_start();
}

namespace ui
{
	enum class focus_mode
	{
		none,
		view,
		text_edit
	};

	// The UI part of an application's lifecycle. Platform setup, process events and the main loop
	// belong to platform::app; these callbacks are the only ones a frame needs from the UI.
	class app : public platform::app
	{
	public:
		// Applications construct their UI app before platform::run. Install the system palette and
		// session start timestamp here so windowed and console modes observe the same initialization.
		app()
		{
			mark_session_start();
			style::install({
				platform::system_color_value(platform::system_color::window),
				platform::system_color_value(platform::system_color::window_text),
				platform::system_color_value(platform::system_color::desktop),
			});
		}

		~app() override = default;

		virtual bool wants_gpu() const = 0;
		virtual bool key_down(platform::key k, platform::key_state keys) = 0;
		// A key let go, outside a dialog: what an application that reads held keys - a game, an emulator - needs
		// to know. True when it took the key.
		virtual bool key_up(platform::key /*k*/, platform::key_state /*keys*/) { return false; }
		virtual bool text_input(std::string_view text) = 0;
		virtual ui::focus_mode focus_mode() const = 0;
		virtual void track_menu(frame& parent, core::recti button_bounds, const std::vector<command_ptr>& buttons) = 0;

		// Non-RTTI identity for an application object that also implements frame_host (e.g. ui::shell).
		virtual const frame_host* as_frame_host() const noexcept { return nullptr; }

	private:
		static void mark_session_start();
	};
}
