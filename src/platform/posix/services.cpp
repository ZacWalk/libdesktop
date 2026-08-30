// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Text and file system services over POSIX: URLs, the file system's path queries, and POSIX's answers to what
// the shared code asks - a canonical path (files_internal.h) and text in a code page made UTF-8 by iconv
// (text_internal.h).

#include "libdesktop/platform.h"
#include "../files_internal.h"
#include "../text_internal.h"

#include <cerrno>
#include <cctype>
#include <filesystem>
#include <iconv.h>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	std::string normalize_url_path(const std::string_view path)
	{
		const bool absolute = !path.empty() && path.front() == '/';
		const bool trailing = !path.empty() && path.back() == '/';
		std::vector<std::string_view> parts;
		size_t begin = 0;
		while (begin <= path.size())
		{
			const auto end = path.find('/', begin);
			const auto part = path.substr(begin, end == std::string_view::npos ? path.size() - begin : end - begin);
			if (part.empty() || part == ".")
			{
			}
			else if (part == "..")
			{
				if (!parts.empty() && parts.back() != "..") parts.pop_back();
				else if (!absolute) parts.push_back(part);
			}
			else
			{
				parts.push_back(part);
			}
			if (end == std::string_view::npos) break;
			begin = end + 1;
		}

		std::string result;
		if (absolute) result = "/";
		for (size_t i = 0; i != parts.size(); ++i)
		{
			if (!result.empty() && result.back() != '/') result += '/';
			result += parts[i];
		}
		if (trailing && (result.empty() || result.back() != '/')) result += '/';
		if (result.empty() && absolute) result = "/";
		return result;
	}

	bool url_has_scheme(const std::string_view text)
	{
		const auto colon = text.find(':');
		if (colon == std::string_view::npos || colon == 0) return false;
		for (size_t i = 0; i != colon; ++i)
		{
			const auto c = static_cast<unsigned char>(text[i]);
			if (!(std::isalnum(c) || c == '+' || c == '-' || c == '.')) return false;
		}
		return true;
	}

	const char* iconv_name(const uint32_t codepage)
	{
		switch (codepage)
		{
		case 1250: return "WINDOWS-1250";
		case 1251: return "WINDOWS-1251";
		case 1252: return "WINDOWS-1252";
		case 1253: return "WINDOWS-1253";
		case 1254: return "WINDOWS-1254";
		case 1255: return "WINDOWS-1255";
		case 1256: return "WINDOWS-1256";
		case 1257: return "WINDOWS-1257";
		case 1258: return "WINDOWS-1258";
		case 28591: return "ISO-8859-1";
		case 28592: return "ISO-8859-2";
		case 28593: return "ISO-8859-3";
		case 28594: return "ISO-8859-4";
		case 28595: return "ISO-8859-5";
		case 28596: return "ISO-8859-6";
		case 28597: return "ISO-8859-7";
		case 28598: return "ISO-8859-8";
		case 28599: return "ISO-8859-9";
		case 28603: return "ISO-8859-13";
		case 28605: return "ISO-8859-15";
		case 20866: return "KOI8-R";
		case 21866: return "KOI8-U";
		case 932: return "SHIFT_JIS";
		case 20932: return "EUC-JP";
		case 50220: return "ISO-2022-JP";
		case 936: return "GBK";
		case 54936: return "GB18030";
		case 950: return "BIG5";
		case 949: return "EUC-KR";
		case 874: return "TIS-620";
		default: return nullptr;
		}
	}
}

std::string platform::detail::canonical_text(const std::string_view input)
{
	if (input.empty()) return {};
	std::error_code error;
	auto result = std::filesystem::weakly_canonical(std::filesystem::path(std::string(input)), error);
	if (error)
	{
		error.clear();
		result = std::filesystem::absolute(std::filesystem::path(std::string(input)), error);
		if (error) return std::filesystem::path(std::string(input)).lexically_normal().generic_string();
		result = result.lexically_normal();
	}
	return result.generic_string();
}

bool platform::is_directory(const core::file_path& path)
{
	if (path.is_empty()) return false;
	std::error_code error;
	return std::filesystem::is_directory(std::filesystem::path(path.str()), error) && !error;
}

bool platform::is_directory(const core::folder_path& path)
{
	if (path.is_empty()) return false;
	std::error_code error;
	return std::filesystem::is_directory(std::filesystem::path(std::string(path.text().sv())), error) && !error;
}

core::folder_path platform::current_directory()
{
	std::error_code error;
	const auto path = std::filesystem::current_path(error);
	return error ? core::folder_path{} : core::folder_path(path.generic_string());
}

std::string platform::resolve_url(const std::string_view base, const std::string_view relative)
{
	if (relative.empty()) return std::string(base);
	if (url_has_scheme(relative)) return std::string(relative);

	const auto scheme_end = base.find("://");
	if (scheme_end == std::string_view::npos)
		return relative.front() == '/' ? normalize_url_path(relative) : std::string(relative);

	const auto authority_end = base.find('/', scheme_end + 3);
	const auto prefix = std::string(base.substr(0, authority_end));
	const auto base_path = authority_end == std::string_view::npos ? std::string_view("/") : base.substr(authority_end);
	if (relative.starts_with("//")) return std::string(base.substr(0, scheme_end)) + ":" + std::string(relative);

	const auto query_or_fragment = base_path.find_first_of("?#");
	const auto path_without_query = base_path.substr(0, query_or_fragment);
	if (relative.front() == '#' || relative.front() == '?')
		return prefix + std::string(path_without_query) + std::string(relative);

	std::string joined;
	if (relative.front() == '/') joined = std::string(relative);
	else
	{
		const auto slash = path_without_query.find_last_of('/');
		joined = std::string(path_without_query.substr(0, slash == std::string_view::npos ? 0 : slash + 1));
		joined += relative;
	}
	return prefix + normalize_url_path(joined);
}

std::string platform::detail::transcode_code_page(const std::string_view bytes, const uint32_t codepage)
{
	if (codepage == 28591)
	{
		std::string result;
		result.reserve(bytes.size() * 2);
		for (const auto byte : bytes) core::char32_to_utf8(std::back_inserter(result), static_cast<uint8_t>(byte));
		return result;
	}

	const auto encoding = iconv_name(codepage);
	if (!encoding) return std::string(bytes);
	const auto converter = iconv_open("UTF-8", encoding);
	if (converter == reinterpret_cast<iconv_t>(-1)) return std::string(bytes);

	std::vector<char> output(std::max<size_t>(64, bytes.size() * 4 + 16));
	char* input = const_cast<char*>(bytes.data());
	size_t input_left = bytes.size();
	std::string result;
	while (input_left != 0)
	{
		char* out = output.data();
		size_t output_left = output.size();
		const auto converted = iconv(converter, &input, &input_left, &out, &output_left);
		result.append(output.data(), output.size() - output_left);
		if (converted != static_cast<size_t>(-1)) continue;
		if (errno == E2BIG) continue;
		iconv_close(converter);
		return std::string(bytes);
	}
	iconv_close(converter);
	return result;
}

std::string platform::url_encode(const std::string_view input)
{
	static constexpr char hex[] = "0123456789ABCDEF";
	std::string result;
	result.reserve(input.size());
	for (const auto c : input)
	{
		const auto byte = static_cast<uint8_t>(c);
		if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') ||
		    byte == '-' || byte == '_' || byte == '.' || byte == '~')
			result += static_cast<char>(byte);
		else
		{
			result += '%';
			result += hex[byte >> 4];
			result += hex[byte & 0x0f];
		}
	}
	return result;
}
