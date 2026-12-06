// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Typed event variants and compile-time dispatch for ui::control and ui::frame_host.

#pragma once

#include "libdesktop/core/util.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/fwd.h"

#include <concepts>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace ui
{
	// Shared pointer, wheel and keyboard events delivered to both controls and frame hosts.
	struct pointer_down_event : platform::pointer_event
	{
	};

	struct pointer_move_event : platform::pointer_event
	{
	};

	struct pointer_up_event : platform::pointer_event
	{
	};

	struct double_click_event : platform::pointer_event
	{
	};

	struct pointer_leave_event : platform::pointer_event
	{
	};

	struct wheel_event : platform::wheel_event
	{
	};

	struct key_event
	{
		platform::key key = platform::key::none;
		platform::key_state keys{};
	};

	// Control-specific events.
	struct focus_event
	{
		bool focused = false;
		bool select_all = false;
	};

	struct keyboard_event
	{
		bool has_keyboard = false;
	};

	struct text_event
	{
		std::string_view text;
	};

	// Uncommitted IME or dead-key composition text shown inline at the caret; empty text clears preedit.
	// start and length are codepoint offsets within text naming the active composition clause.
	struct text_editing_event
	{
		std::string_view text;
		int start = 0;
		int length = 0;
	};

	struct capture_lost_event
	{
	};

	struct blink_event
	{
	};

	struct scale_changed_event
	{
	};

	struct placed_event
	{
		render::measure_context* measure = nullptr;
		render::measure_context& mc() const noexcept { return *measure; }
	};

	using control_event =
		std::variant<focus_event, keyboard_event, key_event, text_event, text_editing_event, pointer_down_event,
	                 pointer_move_event, pointer_up_event, double_click_event, pointer_leave_event, capture_lost_event,
	                 wheel_event, blink_event, scale_changed_event, placed_event>;

	// Frame-host-specific events.
	struct destroy_event
	{
	};

	using platform::double_tap_gesture;
	using platform::gesture_event;
	using platform::gesture_phase;
	using platform::pan_gesture;
	using platform::pinch_gesture;

	struct focus_changed_event
	{
		bool has_focus = false;
		control* child = nullptr;
	};

	struct pane_focus_changed_event
	{
		bool has_focus = false;
		frame* pane = nullptr;
	};

	struct tick_event
	{
	};

	struct activate_event
	{
		bool is_active = false;
	};

	struct command_hover_event
	{
		command_ptr command;
		core::recti window_bounds{};
	};

	struct drag_leave_event
	{
	};

	struct dpi_changed_event
	{
	};

	struct escape_event
	{
	};

	using controller_event = std::variant<pointer_down_event, pointer_move_event, pointer_up_event, double_click_event,
	                                      pointer_leave_event, key_event, escape_event, tick_event>;

	using frame_event =
		std::variant<destroy_event, pointer_move_event, pointer_down_event, pointer_up_event, double_click_event,
	                 pointer_leave_event, capture_lost_event, wheel_event, gesture_event, focus_changed_event,
	                 pane_focus_changed_event, tick_event, activate_event, key_event, command_hover_event,
	                 drag_leave_event, dpi_changed_event>;

	// Event variants stay nothrow-movable so std::variant can never enter a valueless_by_exception state.
	static_assert(std::is_nothrow_move_constructible_v<control_event>);
	static_assert(std::is_nothrow_move_constructible_v<controller_event>);
	static_assert(std::is_nothrow_move_constructible_v<frame_event>);

	namespace detail
	{
		template <class Handler, class Variant> struct handler_matches_variant : std::false_type
		{
		};

		template <class Handler, class... Events>
		struct handler_matches_variant<Handler, std::variant<Events...>> :
			std::bool_constant<(std::invocable<Handler&, const Events&> || ...)>
		{
		};
	}

	// Dispatches a control_event or frame_event to typed handlers. Void handlers count as handled (return true);
	// unmatched alternatives invoke fallback(event). Compile-time checked so a handler for a non-member event type
	// fails to build.
	template <class Variant, class Fallback, class... Handlers>
	bool dispatch_or(const Variant& event, Fallback&& fallback, Handlers&&... handlers)
	{
		static_assert((detail::handler_matches_variant<std::decay_t<Handlers>, std::decay_t<Variant>>::value && ...),
		              "Every handler in ui::dispatch_or must match an event type in the variant");

		auto visitor = core::overloaded{std::forward<Handlers>(handlers)...,
		                                [&](const auto&) -> bool { return fallback(event); }};
		return std::visit([&visitor](const auto& ev) -> bool
		{
			if constexpr (std::is_void_v<decltype(visitor(ev))>)
			{
				visitor(ev);
				return true;
			}
			else
			{
				return visitor(ev);
			}
		}, event);
	}

	// Dispatches a control_event or frame_event to typed handlers; unmatched alternatives return false.
	template <class Variant, class... Handlers> bool dispatch(const Variant& event, Handlers&&... handlers)
	{
		return dispatch_or(event, [](const auto&) noexcept { return false; }, std::forward<Handlers>(handlers)...);
	}
}
