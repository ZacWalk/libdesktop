// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What a view copies text to and pastes from: the system's clipboard unless it is given another - in a test,
// the test's own (ui::test::fake_clipboard).

#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ui
{
	// Non-virtual handle to a text clipboard backend (platform clipboard or test fake).
	class text_clipboard
	{
	public:
		using set_text_fn = bool (*)(void*, std::string_view);
		using text_fn = std::optional<std::string> (*)(void*);

		constexpr text_clipboard(void* const state, const set_text_fn set_fn, const text_fn get_fn) noexcept :
			_state(state), _set_text(set_fn), _text(get_fn)
		{
		}

		bool set_text(const std::string_view value) { return _set_text && _set_text(_state, value); }
		std::optional<std::string> text() { return _text ? _text(_state) : std::nullopt; }

		// The system's: platform::set_clipboard and platform::clipboard_text, which an application uses itself.
		[[nodiscard]] static text_clipboard& system();

	protected:
		~text_clipboard() = default;
		text_clipboard(const text_clipboard&) = delete;
		text_clipboard& operator=(const text_clipboard&) = delete;

	private:
		void* _state = nullptr;
		set_text_fn _set_text = nullptr;
		text_fn _text = nullptr;
	};
}
