// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Portable keyboard labels and accelerator formatting, and how long ago the user last acted.

#include "libdesktop/platform.h"

namespace
{
	// Read from any thread - an application deciding whether to defer background work - and written on the UI thread.
	std::atomic<int64_t> last_user_action_us = core::now_us();
}

double platform::seconds_since_user_action()
{
	return static_cast<double>(core::now_us() - last_user_action_us.load(std::memory_order_relaxed)) / 1'000'000.0;
}

void platform::note_user_action()
{
	last_user_action_us.store(core::now_us(), std::memory_order_relaxed);
}

std::string_view platform::format_key(const platform::key code)
{
	using enum platform::key;
	const auto& words = platform::text();
	switch (code)
	{
	case backspace: return words.keyboard_back;
	case browser_back: return words.keyboard_browser_back;
	case browser_favorites: return words.keyboard_browser_favorites;
	case browser_forward: return words.keyboard_browser_forward;
	case browser_home: return words.keyboard_browser_home;
	case browser_refresh: return words.keyboard_browser_refresh;
	case browser_search: return words.keyboard_browser_search;
	case browser_stop: return words.keyboard_browser_stop;
	case del: return words.keyboard_del;
	case down: return words.keyboard_down;
	case end: return words.keyboard_end;
	case escape: return words.keyboard_escape;
	case f1: return words.keyboard_f1;
	case f2: return words.keyboard_f2;
	case f3: return words.keyboard_f3;
	case f4: return words.keyboard_f4;
	case f5: return words.keyboard_f5;
	case f6: return words.keyboard_f6;
	case f7: return words.keyboard_f7;
	case f8: return words.keyboard_f8;
	case f9: return words.keyboard_f9;
	case f10: return words.keyboard_f10;
	case f11: return words.keyboard_f11;
	case f12: return words.keyboard_f12;
	case home: return words.keyboard_home;
	case insert: return words.keyboard_insert;
	case left: return words.keyboard_left;
	case media_next_track: return words.keyboard_media_next_track;
	case media_play_pause: return words.keyboard_media_play_pause;
	case media_prev_track: return words.keyboard_media_prev_track;
	case media_stop: return words.keyboard_media_stop;
	case page_down: return words.keyboard_next;
	case left_bracket: return words.keyboard_oem_4;
	case right_bracket: return words.keyboard_oem_6;
	case minus: return words.keyboard_oem_minus;
	case equal: return words.keyboard_oem_plus;
	case page_up: return words.keyboard_prior;
	case enter: return words.keyboard_enter;
	case right: return words.keyboard_right;
	case space: return words.keyboard_space;
	case tab: return words.keyboard_tab;
	case up: return words.keyboard_up;
	case volume_down: return words.keyboard_volume_down;
	case volume_mute: return words.keyboard_volume_mute;
	case volume_up: return words.keyboard_volume_up;
	case numpad0: return "num0";
	case numpad1: return "num1";
	case numpad2: return "num2";
	case numpad3: return "num3";
	case numpad4: return "num4";
	case numpad5: return "num5";
	case numpad6: return "num6";
	case numpad7: return "num7";
	case numpad8: return "num8";
	case numpad9: return "num9";
	case numpad_add: return "num+";
	case numpad_subtract: return "num-";
	case numpad_multiply: return "num*";
	case numpad_divide: return "num/";
	case numpad_decimal: return "num.";
	case semicolon: return ";";
	case slash: return "/";
	case grave: return "`";
	case backslash:
	case oem_102: return "\\";
	case apostrophe: return "'";
	case comma: return ",";
	case period: return ".";
	case menu: return "apps";
	case pause: return "pause";
	case caps_lock: return "caps-lock";
	case num_lock: return "num-lock";
	case scroll_lock: return "scroll-lock";
	default: return "?";
	}
}

std::string platform::format_keyboard_accelerator(
	const std::span<const platform::keyboard_accelerator_t> keyboard_accelerators)
{
	constexpr auto control = platform::keyboard_accelerator_t::control;
	constexpr auto shift = platform::keyboard_accelerator_t::shift;
	constexpr auto alt = platform::keyboard_accelerator_t::alt;
	constexpr auto meta = platform::keyboard_accelerator_t::meta;
	const auto& words = platform::text();

	std::string result;

	for (const auto& ac : keyboard_accelerators)
	{
		// Add Accelerator
		if (!result.empty())
		{
			result += std::format(" {} ", words.keyboard_or);
		}

		if (ac.key_state & control)
		{
			result += std::format("{}+", words.keyboard_control);
		}
		if (ac.key_state & alt)
		{
			result += std::format("{}+", words.keyboard_alt);
		}
		if (ac.key_state & shift)
		{
			result += std::format("{}+", words.keyboard_shift);
		}
		if (ac.key_state & meta)
		{
			result += std::format("{}+", words.keyboard_meta);
		}

		if (ac.key == platform::key::enter)
		{
			result += words.keyboard_enter;
		}
		else if (ac.key == platform::key::backspace)
		{
			result += words.keyboard_backspace;
		}
		else if (ac.key == platform::key::equal || ac.key == platform::key::minus)
		{
			// Quoted so the key is not read as the modifier separator.
			result += std::format("'{}'", platform::format_key(ac.key));
		}
		else if (const auto ch = platform::key_to_ascii(ac.key); ch != '\0')
		{
			result += ch;
		}
		else
		{
			result += platform::format_key(ac.key);
		}
	}

	return result;
}
