// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the freedesktop file managers exchange for files on a clipboard - the file: URIs, the list of them and
// the text that carries cut or copy - built and read, behind the clipboard seams system.h declares.

#include "clipboard_formats.h"

///////////////////////////////////////////////////////////////////////////////////////////////////
// URIs and the lists of them
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	char lower_ascii(const char c)
	{
		return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
	}

	bool starts_with_ignoring_case(const std::string_view text, const std::string_view prefix)
	{
		return text.size() >= prefix.size() &&
		       std::ranges::equal(text.substr(0, prefix.size()), prefix, {}, lower_ascii, lower_ascii);
	}

	int hex_value(const char c)
	{
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	}

	// None for an escape that is not two hex digits, and for a NUL, which no path holds.
	std::optional<std::string> percent_decode(const std::string_view text)
	{
		std::string result;
		result.reserve(text.size());

		for (size_t i = 0; i < text.size(); ++i)
		{
			if (text[i] == '\0') return std::nullopt;

			if (text[i] != '%')
			{
				result += text[i];
				continue;
			}

			if (i + 2 >= text.size()) return std::nullopt;

			const auto high = hex_value(text[i + 1]);
			const auto low = hex_value(text[i + 2]);
			if (high < 0 || low < 0) return std::nullopt;

			const auto byte = static_cast<char>((high << 4) | low);
			if (byte == '\0') return std::nullopt;

			result += byte;
			i += 2;
		}

		return result;
	}

	// The lines of a text that are not blank, ended CRLF, LF or CR, without the blanks around each.
	std::vector<std::string_view> lines_of(const std::string_view text)
	{
		std::vector<std::string_view> result;

		for (size_t start = 0; start < text.size();)
		{
			auto end = text.find_first_of("\r\n", start);
			if (end == std::string_view::npos) end = text.size();

			auto line = text.substr(start, end - start);
			start = end + 1;

			while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
			while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
			if (!line.empty()) result.push_back(line);
		}

		return result;
	}
}

std::string platform::linux_detail::file_uri_from_path(const std::string_view path)
{
	constexpr std::string_view digits = "0123456789ABCDEF";
	// RFC 3986's unreserved characters and sub-delimiters, ':' and '@', and the separator; GLib leaves these alone too.
	constexpr std::string_view allowed = "-._~!$&'()*+,;=:@/";

	std::string result = "file://";
	result.reserve(result.size() + path.size() + path.size() / 4);

	for (const auto c : path)
	{
		const auto is_plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		                      allowed.contains(c);

		if (is_plain)
		{
			result += c;
		}
		else
		{
			const auto byte = static_cast<unsigned char>(c);
			result += '%';
			result += digits[byte >> 4];
			result += digits[byte & 0x0F];
		}
	}

	return result;
}

std::optional<std::string> platform::linux_detail::path_from_file_uri(std::string_view uri)
{
	constexpr std::string_view scheme = "file:";
	if (!starts_with_ignoring_case(uri, scheme)) return std::nullopt;
	uri.remove_prefix(scheme.size());

	if (uri.starts_with("//"))
	{
		uri.remove_prefix(2);
		const auto path_at = uri.find('/');
		if (path_at == std::string_view::npos) return std::nullopt;

		// A host other than this one names a file that is not here to be had.
		const auto host = uri.substr(0, path_at);
		if (!host.empty() && !(host.size() == 9 && starts_with_ignoring_case(host, "localhost"))) return std::nullopt;

		uri.remove_prefix(path_at);
	}
	else if (!uri.starts_with('/'))
	{
		return std::nullopt;
	}

	auto path = percent_decode(uri);
	if (!path || path->empty() || path->front() != '/') return std::nullopt;

	while (path->size() > 1 && path->back() == '/') path->pop_back();
	return path;
}

std::string platform::linux_detail::build_uri_list(const std::span<const std::string> paths)
{
	std::string result;

	for (const auto& path : paths)
	{
		result += file_uri_from_path(path);
		result += "\r\n";
	}

	return result;
}

std::vector<std::string> platform::linux_detail::parse_uri_list(const std::string_view text)
{
	std::vector<std::string> result;

	for (const auto line : lines_of(text))
	{
		if (line.front() == '#') continue;
		if (auto path = path_from_file_uri(line)) result.push_back(std::move(*path));
	}

	return result;
}

std::string platform::linux_detail::build_copied_files(const bool cut, const std::span<const std::string> paths)
{
	std::string result = cut ? "cut" : "copy";

	for (const auto& path : paths)
	{
		result += '\n';
		result += file_uri_from_path(path);
	}

	return result;
}

platform::sys::copied_files platform::linux_detail::parse_copied_files(const std::string_view text)
{
	sys::copied_files result;
	auto first = true;

	for (const auto line : lines_of(text))
	{
		if (first)
		{
			first = false;

			if (line == "copy") continue;

			if (line == "cut")
			{
				result.cut = true;
				continue;
			}
		}

		if (auto path = path_from_file_uri(line)) result.paths.push_back(std::move(*path));
	}

	return result;
}

platform::sys::copied_files platform::linux_detail::files_in(const file_formats& formats)
{
	for (const auto* const text : {&formats.gnome_copied, &formats.mate_copied})
	{
		if (auto named = parse_copied_files(*text); !named.paths.empty()) return named;
	}

	sys::copied_files result;
	result.paths = parse_uri_list(formats.uri_list);
	result.cut = !result.paths.empty() && !formats.kde_cut.empty() && formats.kde_cut.front() == '1';
	return result;
}

std::optional<bool> platform::sys::set_native_clipboard_files(bool, std::span<const std::string>)
{
	return std::nullopt;
}

std::optional<platform::sys::copied_files> platform::sys::get_native_clipboard_files()
{
	return std::nullopt;
}

std::span<const std::string_view> platform::sys::file_formats()
{
	static constexpr std::string_view formats[] = {linux_detail::mime_gnome_copied_files,
	                                               linux_detail::mime_mate_copied_files, linux_detail::mime_uri_list,
	                                               linux_detail::mime_kde_cut_selection};
	return formats;
}

std::string platform::sys::file_format_data(const std::string_view format, const bool cut,
                                            const std::span<const std::string> paths)
{
	using namespace linux_detail;
	if (format == mime_gnome_copied_files || format == mime_mate_copied_files) return build_copied_files(cut, paths);
	if (format == mime_uri_list) return build_uri_list(paths);
	if (format == mime_kde_cut_selection) return cut ? "1" : "0";
	return {};
}

platform::sys::copied_files platform::sys::files_named(const std::span<const std::string> held)
{
	linux_detail::file_formats formats;
	std::string* const texts[] = {&formats.gnome_copied, &formats.mate_copied, &formats.uri_list, &formats.kde_cut};
	for (size_t i = 0; i < held.size() && i < std::size(texts); ++i) *texts[i] = held[i];
	return linux_detail::files_in(formats);
}
