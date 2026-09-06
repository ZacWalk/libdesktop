// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows URL resolution and encoding, and its answer to what the shared text code asks (text_internal.h):
// text in a code page made UTF-8 by MultiByteToWideChar.

#include "libdesktop/platform.h"
#include "os.h"
#include "../text_internal.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlwapi.h>

#include <climits>
#include <string>
#include <string_view>

#pragma comment(lib, "shlwapi.lib")

std::string platform::resolve_url(const std::string_view base, const std::string_view relative)
{
	const auto wrelative = core::utf8_to_utf16(relative);
	const auto wbase = core::utf8_to_utf16(base);
	std::wstring resolved;

	if (PathIsRelativeW(wrelative.c_str()) && !PathIsURLW(wrelative.c_str()))
	{
		wchar_t buffer[2084] = {};
		DWORD length = static_cast<DWORD>(std::size(buffer));
		if (UrlCombineW(wbase.c_str(), wrelative.c_str(), buffer, &length, 0) == S_OK) resolved.assign(buffer, length);
	}
	else if (PathIsURLW(wrelative.c_str()))
	{
		resolved = wrelative;
	}
	else
	{
		wchar_t buffer[2084] = {};
		DWORD length = static_cast<DWORD>(std::size(buffer));
		if (UrlCreateFromPathW(wrelative.c_str(), buffer, &length, 0) == S_OK) resolved.assign(buffer, length);
	}

	auto result = core::utf16_to_utf8(resolved);
	// The legacy API returns filesystem paths for file URLs, not a file:// spelling.
	if (result.starts_with("file:///")) result.erase(5, 1);
	if (result.starts_with("file://")) result.erase(0, 7);
	return result;
}

std::string platform::detail::transcode_code_page(const std::string_view bytes, const uint32_t codepage)
{
	if (bytes.size() > INT_MAX) return std::string(bytes);

	const auto byte_count = static_cast<int>(bytes.size());
	const auto wide_count = MultiByteToWideChar(static_cast<UINT>(codepage), 0, bytes.data(), byte_count, nullptr, 0);
	if (wide_count <= 0) return std::string(bytes);

	std::wstring wide;
	wide.resize_and_overwrite(static_cast<size_t>(wide_count), [&](wchar_t* const buf, const size_t cap) noexcept
	{
		const auto written = MultiByteToWideChar(static_cast<UINT>(codepage), 0, bytes.data(), byte_count, buf,
		                                         static_cast<int>(cap));
		return written > 0 ? static_cast<size_t>(written) : 0uz;
	});
	if (wide.empty()) return std::string(bytes);
	return core::utf16_to_utf8(wide);
}

std::string platform::url_encode(const std::string_view input)
{
	return os::url_encode(input);
}
