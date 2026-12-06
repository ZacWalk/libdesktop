// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Keyboard, pointer, cursor, and input-state abstractions.

#pragma once

#include "libdesktop/core.h"

// libdesktop's strong key codes, the same on every backend: each backend translates the keys its system reports into
// platform::key. They are physical/logical key identifiers, never typed text: enum class prevents accidentally mixing
// key codes with Unicode char32_t text or case-folding them.
namespace platform
{
	enum class key : uint16_t
	{
		none = 0,
		backspace = 0x08,
		tab = 0x09,
		enter = 0x0D,
		shift = 0x10,
		control = 0x11,
		alt = 0x12,
		pause = 0x13,
		caps_lock = 0x14,
		escape = 0x1B,
		space = 0x20,
		page_up = 0x21,
		page_down = 0x22,
		end = 0x23,
		home = 0x24,
		left = 0x25,
		up = 0x26,
		right = 0x27,
		down = 0x28,
		print_screen = 0x2C,
		insert = 0x2D,
		del = 0x2E,
		d0 = 0x30,
		d1 = 0x31,
		d2 = 0x32,
		d3 = 0x33,
		d4 = 0x34,
		d5 = 0x35,
		d6 = 0x36,
		d7 = 0x37,
		d8 = 0x38,
		d9 = 0x39,
		a = 0x41,
		b = 0x42,
		c = 0x43,
		d = 0x44,
		e = 0x45,
		f = 0x46,
		g = 0x47,
		h = 0x48,
		i = 0x49,
		j = 0x4A,
		k = 0x4B,
		l = 0x4C,
		m = 0x4D,
		n = 0x4E,
		o = 0x4F,
		p = 0x50,
		q = 0x51,
		r = 0x52,
		s = 0x53,
		t = 0x54,
		u = 0x55,
		v = 0x56,
		w = 0x57,
		x = 0x58,
		y = 0x59,
		z = 0x5A,
		left_meta = 0x5B,
		right_meta = 0x5C,
		menu = 0x5D,
		numpad0 = 0x60,
		numpad1 = 0x61,
		numpad2 = 0x62,
		numpad3 = 0x63,
		numpad4 = 0x64,
		numpad5 = 0x65,
		numpad6 = 0x66,
		numpad7 = 0x67,
		numpad8 = 0x68,
		numpad9 = 0x69,
		numpad_multiply = 0x6A,
		numpad_add = 0x6B,
		numpad_separator = 0x6C,
		numpad_subtract = 0x6D,
		numpad_decimal = 0x6E,
		numpad_divide = 0x6F,
		f1 = 0x70,
		f2 = 0x71,
		f3 = 0x72,
		f4 = 0x73,
		f5 = 0x74,
		f6 = 0x75,
		f7 = 0x76,
		f8 = 0x77,
		f9 = 0x78,
		f10 = 0x79,
		f11 = 0x7A,
		f12 = 0x7B,
		f13 = 0x7C,
		f14 = 0x7D,
		f15 = 0x7E,
		f16 = 0x7F,
		f17 = 0x80,
		f18 = 0x81,
		f19 = 0x82,
		f20 = 0x83,
		f21 = 0x84,
		f22 = 0x85,
		f23 = 0x86,
		f24 = 0x87,
		num_lock = 0x90,
		scroll_lock = 0x91,
		left_shift = 0xA0,
		right_shift = 0xA1,
		left_control = 0xA2,
		right_control = 0xA3,
		left_alt = 0xA4,
		right_alt = 0xA5,
		browser_back = 0xA6,
		browser_forward = 0xA7,
		browser_refresh = 0xA8,
		browser_stop = 0xA9,
		browser_search = 0xAA,
		browser_favorites = 0xAB,
		browser_home = 0xAC,
		volume_mute = 0xAD,
		volume_down = 0xAE,
		volume_up = 0xAF,
		media_next_track = 0xB0,
		media_prev_track = 0xB1,
		media_stop = 0xB2,
		media_play_pause = 0xB3,
		semicolon = 0xBA,
		equal = 0xBB,
		comma = 0xBC,
		minus = 0xBD,
		period = 0xBE,
		slash = 0xBF,
		grave = 0xC0,
		left_bracket = 0xDB,
		backslash = 0xDC,
		right_bracket = 0xDD,
		apostrophe = 0xDE,
		oem_102 = 0xE2,
	};

	std::string_view format_key(key k);

	[[nodiscard]] constexpr bool is_letter(const key k) noexcept
	{
		return k >= key::a && k <= key::z;
	}

	[[nodiscard]] constexpr bool is_digit(const key k) noexcept
	{
		return k >= key::d0 && k <= key::d9;
	}

	[[nodiscard]] constexpr bool is_numpad_digit(const key k) noexcept
	{
		return k >= key::numpad0 && k <= key::numpad9;
	}

	// Maps an ASCII letter (either case) or digit to its key code, or key::none for anything else.
	[[nodiscard]] constexpr key key_from_ascii(const char32_t ch) noexcept
	{
		if (ch >= U'0' && ch <= U'9') return static_cast<key>(std::to_underlying(key::d0) + (ch - U'0'));
		if (ch >= U'A' && ch <= U'Z') return static_cast<key>(std::to_underlying(key::a) + (ch - U'A'));
		if (ch >= U'a' && ch <= U'z') return static_cast<key>(std::to_underlying(key::a) + (ch - U'a'));
		return key::none;
	}

	// Returns the uppercase ASCII letter or digit for a letter/digit key, or '\0' for all other keys.
	[[nodiscard]] constexpr char key_to_ascii(const key k) noexcept
	{
		if (is_digit(k)) return static_cast<char>('0' + (std::to_underlying(k) - std::to_underlying(key::d0)));
		if (is_letter(k)) return static_cast<char>('A' + (std::to_underlying(k) - std::to_underlying(key::a)));
		return '\0';
	}

	// The keypad's digits (numpad0 to numpad9) are codes of their own, apart from the top row's (d0 to d9), and
	// with NumLock on the keypad sends them, so an accelerator bound to a digit would never fire from the keypad. This
	// maps a keypad digit onto the top row's and passes every other key through unchanged.
	[[nodiscard]] constexpr key normalize_numpad(const key k) noexcept
	{
		return is_numpad_digit(k) ? static_cast<key>(std::to_underlying(key::d0) +
		                                             (std::to_underlying(k) - std::to_underlying(key::numpad0)))
		                          : k;
	}

	struct keyboard_accelerator_t
	{
		platform::key key = platform::key::none;
		uint32_t key_state = 0;
		static constexpr auto shift = 0x04;
		static constexpr auto control = 0x08;
		static constexpr auto alt = 0x10;
		static constexpr auto meta = 0x20;
		// The platform's standard command shortcut modifier: Command on macOS, Control elsewhere.
#ifdef __APPLE__
		static constexpr auto primary = meta;
#else
		static constexpr auto primary = control;
#endif
	};

	// Portable standard shortcuts that differ between macOS and Windows/Linux.
	enum class standard_shortcut : uint8_t
	{
		copy,
		cut,
		paste,
		undo,
		redo,
		select_all,
		find,
		save,
		open,
		close_window,
		preferences,
		nav_back,
		nav_forward,
	};

	[[nodiscard]] constexpr keyboard_accelerator_t standard_accelerator(const standard_shortcut s) noexcept
	{
		constexpr auto pri = keyboard_accelerator_t::primary;
		switch (s)
		{
		case standard_shortcut::copy: return {key::c, pri};
		case standard_shortcut::cut: return {key::x, pri};
		case standard_shortcut::paste: return {key::v, pri};
		case standard_shortcut::undo: return {key::z, pri};
		case standard_shortcut::redo:
#ifdef __APPLE__
			return {key::z, pri | keyboard_accelerator_t::shift};
#else
			return {key::y, pri};
#endif
		case standard_shortcut::select_all: return {key::a, pri};
		case standard_shortcut::find: return {key::f, pri};
		case standard_shortcut::save: return {key::s, pri};
		case standard_shortcut::open: return {key::o, pri};
		case standard_shortcut::close_window: return {key::w, pri};
		case standard_shortcut::preferences: return {key::comma, pri};
		case standard_shortcut::nav_back:
#ifdef __APPLE__
			return {key::left_bracket, pri};
#else
			return {key::left, keyboard_accelerator_t::alt};
#endif
		case standard_shortcut::nav_forward:
#ifdef __APPLE__
			return {key::right_bracket, pri};
#else
			return {key::right, keyboard_accelerator_t::alt};
#endif
		}
		std::unreachable();
	}

	std::string format_keyboard_accelerator(std::span<const keyboard_accelerator_t> keyboard_accelerators);
	inline std::string format_keyboard_accelerator(const std::initializer_list<keyboard_accelerator_t> list)
	{
		return format_keyboard_accelerator(std::span<const keyboard_accelerator_t>(list.begin(), list.size()));
	}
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
		// Command (macOS) / Super / Windows key.
		bool meta = false;

		// The platform's standard command shortcut modifier: Command on macOS, Control elsewhere.
		[[nodiscard]] constexpr bool primary() const noexcept
		{
#ifdef __APPLE__
			return meta;
#else
			return control;
#endif
		}

		// The platform's standard word-navigation/deletion modifier: Option (Alt) on macOS, Control elsewhere.
		[[nodiscard]] constexpr bool word_modifier() const noexcept
		{
#ifdef __APPLE__
			return alt && !control && !meta;
#else
			return control && !alt && !meta;
#endif
		}

		[[nodiscard]] constexpr bool has_command_modifier() const noexcept { return control || alt || meta; }

		// A key_state carrying only the platform's primary shortcut modifier (Command on macOS, Control elsewhere).
		[[nodiscard]] static constexpr key_state primary_only() noexcept
		{
#ifdef __APPLE__
			return {.meta = true};
#else
			return {.control = true};
#endif
		}
	};

	// Whether Alt / F10 activates the in-window menu bar. On macOS, Option (Alt) types characters and must not
	// hijack keyboard input into menu-bar mode.
#ifdef __APPLE__
	inline constexpr bool alt_activates_menu_bar = false;
#else
	inline constexpr bool alt_activates_menu_bar = true;
#endif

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

	// Typed, RTTI-free, trivially-copyable handle to a backend's native window (replaces std::any).
	enum class native_window_kind : uint8_t
	{
		none,
		win32,
		sdl,
		cocoa,
	};

	struct native_window_handle
	{
		native_window_kind kind = native_window_kind::none;
		void* ptr = nullptr;

		constexpr native_window_handle() noexcept = default;
		constexpr native_window_handle(const native_window_kind k, void* const p) noexcept :
			kind(p ? k : native_window_kind::none), ptr(p)
		{
		}

		[[nodiscard]] constexpr bool has_value() const noexcept
		{
			return kind != native_window_kind::none && ptr != nullptr;
		}
		[[nodiscard]] constexpr explicit operator bool() const noexcept { return has_value(); }
		[[nodiscard]] constexpr bool operator==(const native_window_handle&) const noexcept = default;

		template <class T> [[nodiscard]] T as(const native_window_kind expected) const noexcept
		{
			return kind == expected ? reinterpret_cast<T>(ptr) : nullptr;
		}
	};
	static_assert(std::is_trivially_copyable_v<native_window_handle>);

	key_state current_key_state();
	bool is_key_down(key k);
	bool is_key_down_async(key k);
	core::pointi cursor_position();
	core::sizei primary_screen_size();
	int primary_screen_dpi();
}
