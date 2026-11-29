// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Local time and the user's formats: numbers, sizes and dates as the user reads them, and the formatters
// std::format uses for core's dates and sizes.

#pragma once

#include "libdesktop/core.h"

namespace platform
{
	std::string format_number(const std::string& num_text);
	std::string number_dec_sep();
	std::string format_size(const core::file_size& size);

	// dates
	uint64_t utc_to_local(uint64_t ts);
	uint64_t local_to_utc(uint64_t ts);
	core::date_t utc_to_local(core::date_t timestamp);
	core::date_t local_to_utc(core::date_t timestamp);
	core::date_t dos_date_to_ts(uint16_t dos_date, uint16_t dos_time);
	std::string format_date_time(core::date_t d);
	std::string format_date(core::date_t d);
	std::string format_time(core::date_t d);

	std::string user_language();
}

// These formatters use platform locale/date services and therefore belong to the platform API,
// not the core umbrella.
template <> struct std::formatter<core::date_t, char> : std::formatter<std::string_view, char>
{
	auto format(const core::date_t& d, std::format_context& ctx) const
	{
		return std::formatter<std::string_view, char>::format(platform::format_date_time(d), ctx);
	}
};

template <> struct std::formatter<core::file_size, char> : std::formatter<std::string_view, char>
{
	auto format(const core::file_size& size, std::format_context& ctx) const
	{
		return std::formatter<std::string_view, char>::format(platform::format_size(size), ctx);
	}
};
