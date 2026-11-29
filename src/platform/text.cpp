// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Code pages: the charset labels web pages use, and text in one made UTF-8 - UTF-16 here, the others by the
// system's converter (text_internal.h).

#include "libdesktop/platform.h"
#include "text_internal.h"

namespace
{
	constexpr uint32_t utf8_codepage = 65001;
	constexpr uint32_t utf16le_codepage = 1200;
	constexpr uint32_t utf16be_codepage = 1201;
}

uint32_t platform::charset_to_codepage(const std::string_view charset)
{
	struct entry
	{
		std::string_view name;
		uint32_t codepage;
	};

	// The labels web pages use. Unknown labels deliberately return zero so callers can
	// apply their UTF-8 default rather than guessing a locale-specific code page.
	static constexpr entry table[] = {
		{"utf-8", 65001},       {"utf8", 65001},         {"us-ascii", 65001},
		{"ascii", 65001},       {"utf-16", 1200},        {"utf-16le", 1200},
		{"utf-16be", 1201},     {"iso-8859-1", 28591},   {"latin1", 28591},
		{"l1", 28591},          {"iso8859-1", 28591},    {"windows-1250", 1250},
		{"windows-1251", 1251}, {"windows-1252", 1252},  {"windows-1253", 1253},
		{"windows-1254", 1254}, {"windows-1255", 1255},  {"windows-1256", 1256},
		{"windows-1257", 1257}, {"windows-1258", 1258},  {"cp1250", 1250},
		{"cp1251", 1251},       {"cp1252", 1252},        {"iso-8859-2", 28592},
		{"iso-8859-3", 28593},  {"iso-8859-4", 28594},   {"iso-8859-5", 28595},
		{"iso-8859-6", 28596},  {"iso-8859-7", 28597},   {"iso-8859-8", 28598},
		{"iso-8859-9", 28599},  {"iso-8859-13", 28603},  {"iso-8859-15", 28605},
		{"koi8-r", 20866},      {"koi8-u", 21866},       {"shift_jis", 932},
		{"shift-jis", 932},     {"sjis", 932},           {"ms_kanji", 932},
		{"euc-jp", 20932},      {"iso-2022-jp", 50220},  {"gb2312", 936},
		{"gbk", 936},           {"gb18030", 54936},      {"big5", 950},
		{"euc-kr", 949},        {"ks_c_5601-1987", 949}, {"windows-874", 874},
		{"tis-620", 874},
	};

	for (const auto& candidate : table)
		if (core::icmp(charset, candidate.name) == 0) return candidate.codepage;
	return 0;
}

std::string platform::transcode_to_utf8(const std::string_view bytes, const uint32_t codepage)
{
	if (codepage == 0 || codepage == utf8_codepage || bytes.empty()) return std::string(bytes);

	// No system converter is asked for UTF-16: its byte order is decoded here, and an odd last byte left out.
	if (codepage == utf16le_codepage || codepage == utf16be_codepage)
	{
		std::u16string units(bytes.size() / 2, u'\0');
		for (size_t i = 0; i != units.size(); ++i)
		{
			const auto first = static_cast<uint8_t>(bytes[i * 2]);
			const auto second = static_cast<uint8_t>(bytes[i * 2 + 1]);
			units[i] = static_cast<char16_t>(codepage == utf16le_codepage ? first | second << 8 : second | first << 8);
		}
		return core::utf16_to_utf8(std::u16string_view(units));
	}

	return detail::transcode_code_page(bytes, codepage);
}
