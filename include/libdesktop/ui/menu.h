// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn menu: its host interface, open session and level state, and tracking entry point.

#pragma once

#include "libdesktop/ui/command.h"
#include "libdesktop/ui/frame.h"

namespace ui
{
	class menu_session;

	// A row of an open menu as it shows: an item, a separator, a row of buttons - each cell an item of its own - or
	// content its owner draws. Text is without its mnemonic marker; keys is the accelerator text beside it, or in a
	// cell's tooltip, and reason why it is dimmed. Bounds are the level's popup's client pixels.
	struct menu_item_row
	{
		command_ptr command;
		std::string text;
		std::string keys;
		std::string reason;
		bool enabled = true;
		bool checked = false;
		bool submenu = false;
		bool selected = false;
		core::recti bounds;
	};

	struct menu_separator_row
	{
		core::recti bounds;
	};

	struct menu_content_row
	{
		core::recti bounds;
	};

	struct menu_buttons_row
	{
		core::recti bounds;
		std::vector<menu_item_row> cells;
	};

	using menu_row_state = std::variant<menu_item_row, menu_separator_row, menu_content_row, menu_buttons_row>;

	[[nodiscard]] inline core::recti menu_row_bounds(const menu_row_state& row) noexcept
	{
		return std::visit([](const auto& r) { return r.bounds; }, row);
	}

	[[nodiscard]] inline std::string_view menu_row_text(const menu_row_state& row) noexcept
	{
		const auto* const item = std::get_if<menu_item_row>(&row);
		return item ? std::string_view(item->text) : std::string_view{};
	}

	// One level of an open menu: the popup it is drawn in, its rows, and the row of the level before it that it opened
	// from, or -1 for the first.
	struct menu_level_state
	{
		// The popup the level shows in, by id (find_frame).
		frame_id popup = 0;
		std::vector<menu_row_state> rows;
		int opened_from = -1;
	};

	namespace detail
	{
		struct menu_host_ops
		{
			render::measure_context* (*menu_measure)(void*) = nullptr;
			frame_ptr (*create_menu_popup)(void*, frame_host&, frame*) = nullptr;
			core::recti (*menu_work_area)(void*, core::recti) = nullptr;
			void (*run_menu_loop)(void*, menu_session&) = nullptr;
		};

		template <class Host> consteval menu_host_ops make_menu_host_ops()
		{
			menu_host_ops ops{};
			ops.menu_measure = [](void* p)
			{
				return static_cast<Host*>(p)->menu_measure();
			};
			ops.create_menu_popup = [](void* p, frame_host& content, frame* parent)
			{
				return static_cast<Host*>(p)->create_menu_popup(content, parent);
			};
			ops.menu_work_area = [](void* p, const core::recti bounds)
			{
				return static_cast<Host*>(p)->menu_work_area(bounds);
			};
			ops.run_menu_loop = [](void* p, menu_session& session)
			{
				static_cast<Host*>(p)->run_menu_loop(session);
			};
			return ops;
		}
	}

	// Non-virtual handle to what a window layer gives the drawn menu: popups to draw it in, and its message loop.
	class menu_host final
	{
	public:
		constexpr menu_host() noexcept = default;
		constexpr menu_host(void* const state, const detail::menu_host_ops* const ops) noexcept :
			_state(state), _ops(ops)
		{
		}

		template <class Host>
			requires(!std::same_as<std::remove_cvref_t<Host>, menu_host>)
		static menu_host bind(Host& host) noexcept
		{
			static constexpr auto ops = detail::make_menu_host_ops<Host>();
			return {&host, &ops};
		}

		// Fonts and metrics at the scale the menu is drawn at; null when there is none.
		render::measure_context* menu_measure() { return _ops ? _ops->menu_measure(_state) : nullptr; }
		// A popup drawn by content, placed with window_bounds in screen pixels. A submenu's names the popup
		// it opens from, since Wayland nests a menu's popups each in the one before.
		frame_ptr create_menu_popup(frame_host& content, frame* parent)
		{
			return _ops ? _ops->create_menu_popup(_state, content, parent) : nullptr;
		}
		// The work area of the display nearest bounds, in screen pixels.
		core::recti menu_work_area(const core::recti bounds)
		{
			return _ops ? _ops->menu_work_area(_state, bounds) : core::recti{};
		}
		// Runs the message loop until the session is done. Keys go to session.key_down, not to the
		// windows they were meant for; a press outside the session's popups, or the application losing
		// the keyboard, cancels it.
		void run_menu_loop(menu_session& session)
		{
			if (_ops) _ops->run_menu_loop(_state, session);
		}

	private:
		void* _state = nullptr;
		const detail::menu_host_ops* _ops = nullptr;
	};

	// One drawn menu, open until a command is chosen or it is dismissed.
	class menu_session final
	{
	public:
		menu_session(const menu_session&) = delete;
		menu_session& operator=(const menu_session&) = delete;

		bool done() const;
		void cancel();
		bool key_down(platform::key key, platform::key_state keys);
		// Whether a horizontal key belongs to the deepest popup rather than to a menu-bar neighbour.
		bool takes_horizontal_key(platform::key key) const;
		// The popups open now, deepest last: a press on any other window dismisses the menu.
		std::vector<frame_id> popups() const;
		// Its levels as they show now, the first first: for whoever works the menu from outside it - an agent, a test -
		// which presses a row where its level's popup shows it.
		std::vector<menu_level_state> levels() const;

	private:
		struct impl;
		explicit menu_session(impl& state) noexcept : _impl(state) {}
		impl& _impl;

		friend void track_drawn_menu(menu_host, core::recti, core::recti, const std::vector<command_ptr>&);
	};

	// The drawn menu open now, its loop running, or null.
	menu_session* open_menu_session();

	// Shows commands as a drawn menu beside button_bounds - below or above it as owner_bounds leaves
	// room, or at its top left when it is a point - and invokes the command chosen once the menu has
	// closed. Bounds are screen pixels. Returns when the menu has closed.
	void track_drawn_menu(menu_host host, core::recti button_bounds, core::recti owner_bounds,
	                      const std::vector<command_ptr>& commands);

	template <class Host>
		requires(!std::same_as<std::remove_cvref_t<Host>, menu_host>)
	void track_drawn_menu(Host& host, const core::recti button_bounds, const core::recti owner_bounds,
	                      const std::vector<command_ptr>& commands)
	{
		track_drawn_menu(menu_host::bind(host), button_bounds, owner_bounds, commands);
	}
}
