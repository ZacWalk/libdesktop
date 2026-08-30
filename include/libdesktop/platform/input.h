// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Keyboard, pointer, cursor, and input-state abstractions.

#pragma once

#include "libdesktop/core.h"

// libdesktop's key codes, the same on every backend: each backend translates the keys its system reports into these.
// They are the values of Windows' virtual-key codes, letters are U'A' to U'Z' and digits U'0' to U'9', and they are
// not typed text: F1 to F12 and the numeric keypad share values with lower-case ASCII, so a key code is never
// case-folded.
namespace platform::keys
{
	inline constexpr char32_t APPS = 0x5D;
	inline constexpr char32_t BACK = 0x08;
	inline constexpr char32_t BROWSER_BACK = 0xA6;
	inline constexpr char32_t BROWSER_FAVORITES = 0xAB;
	inline constexpr char32_t BROWSER_FORWARD = 0xA7;
	inline constexpr char32_t BROWSER_HOME = 0xAC;
	inline constexpr char32_t BROWSER_REFRESH = 0xA8;
	inline constexpr char32_t BROWSER_SEARCH = 0xAA;
	inline constexpr char32_t BROWSER_STOP = 0xA9;
	inline constexpr char32_t DEL = 0x2E;
	inline constexpr char32_t DOWN = 0x28;
	inline constexpr char32_t ESCAPE = 0x1B;
	inline constexpr char32_t F1 = 0x70;
	inline constexpr char32_t F2 = 0x71;
	inline constexpr char32_t F3 = 0x72;
	inline constexpr char32_t F4 = 0x73;
	inline constexpr char32_t F5 = 0x74;
	inline constexpr char32_t F6 = 0x75;
	inline constexpr char32_t F7 = 0x76;
	inline constexpr char32_t F8 = 0x77;
	inline constexpr char32_t F9 = 0x78;
	inline constexpr char32_t F10 = 0x79;
	inline constexpr char32_t F11 = 0x7A;
	inline constexpr char32_t F12 = 0x7B;
	inline constexpr char32_t INSERT = 0x2D;
	inline constexpr char32_t LEFT = 0x25;
	inline constexpr char32_t MEDIA_NEXT_TRACK = 0xB0;
	inline constexpr char32_t MEDIA_PLAY_PAUSE = 0xB3;
	inline constexpr char32_t MEDIA_PREV_TRACK = 0xB1;
	inline constexpr char32_t MEDIA_STOP = 0xB2;
	inline constexpr char32_t NEXT = 0x22;
	inline constexpr char32_t OEM_1 = 0xBA;
	inline constexpr char32_t OEM_2 = 0xBF;
	inline constexpr char32_t OEM_3 = 0xC0;
	inline constexpr char32_t OEM_4 = 0xDB;
	inline constexpr char32_t OEM_5 = 0xDC;
	inline constexpr char32_t OEM_6 = 0xDD;
	inline constexpr char32_t OEM_7 = 0xDE;
	inline constexpr char32_t OEM_102 = 0xE2;
	inline constexpr char32_t OEM_COMMA = 0xBC;
	inline constexpr char32_t OEM_PERIOD = 0xBE;
	inline constexpr char32_t OEM_MINUS = 0xBD;
	inline constexpr char32_t OEM_PLUS = 0xBB;
	inline constexpr char32_t PRIOR = 0x21;
	inline constexpr char32_t RETURN = 0x0D;
	inline constexpr char32_t RIGHT = 0x27;
	inline constexpr char32_t SPACE = 0x20;
	inline constexpr char32_t TAB = 0x09;
	inline constexpr char32_t UP = 0x26;
	inline constexpr char32_t VOLUME_DOWN = 0xAE;
	inline constexpr char32_t VOLUME_MUTE = 0xAD;
	inline constexpr char32_t VOLUME_UP = 0xAF;
	inline constexpr char32_t HOME = 0x24;
	inline constexpr char32_t END = 0x23;
	inline constexpr char32_t SHIFT = 0x10;
	inline constexpr char32_t CONTROL = 0x11;
	inline constexpr char32_t ALT = 0x12;
	inline constexpr char32_t LSHIFT = 0xA0;
	inline constexpr char32_t RSHIFT = 0xA1;
	inline constexpr char32_t LCONTROL = 0xA2;
	inline constexpr char32_t RCONTROL = 0xA3;
	inline constexpr char32_t LALT = 0xA4;
	inline constexpr char32_t RALT = 0xA5;
	inline constexpr char32_t LWIN = 0x5B;
	inline constexpr char32_t RWIN = 0x5C;
	inline constexpr char32_t PAUSE = 0x13;
	inline constexpr char32_t CAPITAL = 0x14;
	inline constexpr char32_t NUMLOCK = 0x90;
	inline constexpr char32_t SCROLL = 0x91;
	inline constexpr char32_t SNAPSHOT = 0x2C;
	inline constexpr char32_t NUMPAD0 = 0x60;
	inline constexpr char32_t NUMPAD1 = 0x61;
	inline constexpr char32_t NUMPAD2 = 0x62;
	inline constexpr char32_t NUMPAD3 = 0x63;
	inline constexpr char32_t NUMPAD4 = 0x64;
	inline constexpr char32_t NUMPAD5 = 0x65;
	inline constexpr char32_t NUMPAD6 = 0x66;
	inline constexpr char32_t NUMPAD7 = 0x67;
	inline constexpr char32_t NUMPAD8 = 0x68;
	inline constexpr char32_t NUMPAD9 = 0x69;
	inline constexpr char32_t MULTIPLY = 0x6A;
	inline constexpr char32_t ADD = 0x6B;
	inline constexpr char32_t SUBTRACT = 0x6D;
	inline constexpr char32_t DECIMAL = 0x6E;
	inline constexpr char32_t DIVIDE = 0x6F;
	inline constexpr char32_t SEPARATOR = 0x6C;

	std::string_view format(char32_t key);

	// The keypad's digits (NUMPAD0 to NUMPAD9) are codes of their own, apart from the top row's ('0' to '9'), and
	// with NumLock on the keypad sends them, so an accelerator bound to a digit would never fire from the keypad. This
	// maps a keypad digit onto the top row's and passes every other key through unchanged.
	constexpr char32_t numpad0 = 0x60;
	constexpr char32_t numpad9 = 0x69;
	constexpr char32_t normalize_numpad(const char32_t key)
	{
		return (key >= numpad0 && key <= numpad9) ? U'0' + (key - numpad0) : key;
	}
};

namespace platform
{
	struct keyboard_accelerator_t
	{
		char32_t key = 0;
		uint32_t key_state = 0;
		static constexpr auto shift = 0x04;
		static constexpr auto control = 0x08;
		static constexpr auto alt = 0x10;
	};

	std::string format_keyboard_accelerator(const std::vector<keyboard_accelerator_t>& keyboard_accelerators);
	// Seconds since the user last pressed a key, pressed a button, moved the pointer or touched the screen in one of
	// the application's windows - Left and Right aside, which step through what is shown rather than act - or since
	// input was sent as theirs (ui::send_key and the like).
	double seconds_since_user_action();
	// Starts that measure again, for input the platform does not see: a game controller the application reads itself.
	void note_user_action();

	enum class cursor
	{
		none,
		normal,
		link,
		zoom,
		select,
		text_select,
		move,
		size_all,
		left_right,
		up_down,
		hand_up,
		hand_down
	};

	struct key_state
	{
		bool control = false;
		bool shift = false;
		bool alt = false;
		// A key-down the keyboard repeated while the key was held, rather than a fresh press.
		bool repeat = false;
		// The key types a character with the layout's AltGr: text, not a shortcut, though Windows reports
		// AltGr as Ctrl+Alt and so control and alt are set too.
		bool alt_graph = false;
	};

	enum class wheel_axis
	{
		vertical,
		horizontal
	};

	// Whole detents from a possibly-fractional delta. A precision wheel or a touchpad emits many
	// small deltas that a consumer dividing by the detent would round away entirely, so the
	// remainder is carried rather than discarded.
	inline int accumulate_wheel_steps(double& pending, const double delta, const double detent = 120.0) noexcept
	{
		if (detent <= 0.0) return 0;
		pending += delta;
		const auto steps = static_cast<int>(pending / detent);
		pending -= steps * detent;
		return steps;
	}

	// One wheel event, accumulated once at the frame boundary. `steps` is whole detents, for the
	// surfaces that move by detent; `delta` is the same movement in logical units, for the ones that
	// scroll smoothly. Accumulating in one place is what stops each consumer inventing its own
	// rounding, and what keeps a touchpad from being divided down to nothing on the way through.
	struct wheel_notch
	{
		wheel_axis axis = wheel_axis::vertical;
		int steps = 0;
		int delta = 0;
		key_state keys{};
		bool is_vertical() const noexcept { return axis == wheel_axis::vertical; }
		bool is_horizontal() const noexcept { return axis == wheel_axis::horizontal; }
	};

	enum class other_mouse_button
	{
		xb1,
		xb2
	};

	key_state current_key_state();
	bool is_key_down(char32_t key);
	bool is_key_down_async(char32_t key);
	core::pointi cursor_position();
	core::sizei primary_screen_size();
	int primary_screen_dpi();
}
