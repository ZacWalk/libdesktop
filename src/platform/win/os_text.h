// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// os_text.h - UTF-8 and UTF-16 conversion for the Windows os:: services. Internal to them.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <climits>
#include <string>
#include <string_view>

namespace os::detail
{
	inline std::wstring widen(const std::string_view text)
	{
		if (text.empty() || text.size() > INT_MAX) return {};
		const auto size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
		if (size <= 0) return {};
		std::wstring result;
		result.resize_and_overwrite(static_cast<size_t>(size), [&](wchar_t* const buf, const size_t cap) noexcept
		{
			const auto written = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), buf,
			                                         static_cast<int>(cap));
			return written > 0 ? static_cast<size_t>(written) : 0uz;
		});
		return result;
	}

	inline std::string narrow(const std::wstring_view text)
	{
		if (text.empty() || text.size() > INT_MAX) return {};
		const auto size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
		                                      nullptr, nullptr);
		if (size <= 0) return {};
		std::string result;
		result.resize_and_overwrite(static_cast<size_t>(size), [&](char* const buf, const size_t cap) noexcept
		{
			const auto written = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), buf,
			                                         static_cast<int>(cap), nullptr, nullptr);
			return written > 0 ? static_cast<size_t>(written) : 0uz;
		});
		return result;
	}
}
