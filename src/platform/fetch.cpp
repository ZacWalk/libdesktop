// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The synchronous client's GET of a whole URL, and data: URLs, which both clients read without the
// network. The rest of each client is its backend's.

#include "libdesktop/platform.h"
#include "libdesktop/core/base64.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	char ascii_lower(const char c)
	{
		return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
	}

	bool starts_with_nocase(const std::string_view text, const std::string_view prefix)
	{
		return text.size() >= prefix.size() &&
		       std::ranges::equal(text.substr(0, prefix.size()), prefix,
		                          [](const char a, const char b) { return ascii_lower(a) == ascii_lower(b); });
	}

	bool is_ascii_whitespace(const char c)
	{
		return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
	}

	std::string_view trim(std::string_view text)
	{
		while (!text.empty() && is_ascii_whitespace(text.front())) text.remove_prefix(1);
		while (!text.empty() && is_ascii_whitespace(text.back())) text.remove_suffix(1);
		return text;
	}

	bool is_alphanumeric(const char c)
	{
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
	}

	// The characters HTTP allows in a token, which a media type's names are.
	bool is_token(const std::string_view text)
	{
		return !text.empty() && std::ranges::all_of(text, [](const char c)
		{ return is_alphanumeric(c) || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos; });
	}

	int hex_value(const char c)
	{
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	}

	// A '%' that two hex digits do not follow stays as it is.
	std::string percent_decode(const std::string_view text)
	{
		std::string result;
		result.reserve(text.size());

		for (size_t i = 0; i < text.size(); ++i)
		{
			const auto high = text[i] == '%' && i + 2 < text.size() ? hex_value(text[i + 1]) : -1;
			const auto low = high >= 0 ? hex_value(text[i + 2]) : -1;

			if (low >= 0)
			{
				result.push_back(static_cast<char>(high * 16 + low));
				i += 2;
			}
			else
			{
				result.push_back(text[i]);
			}
		}

		return result;
	}

	// The standard's forgiving base64: whitespace anywhere and the padding optional, but nothing outside the
	// alphabet, and never a single character left over.
	std::optional<std::string> forgiving_base64_decode(const std::string_view text)
	{
		std::string clean;
		clean.reserve(text.size());
		for (const auto c : text)
			if (!is_ascii_whitespace(c)) clean.push_back(c);

		if (clean.size() % 4 == 0 && clean.ends_with('='))
		{
			clean.pop_back();
			if (clean.ends_with('=')) clean.pop_back();
		}

		if (clean.size() % 4 == 1) return {};
		if (!std::ranges::all_of(clean, [](const char c) { return is_alphanumeric(c) || c == '+' || c == '/'; }))
			return {};

		const auto bytes = base64_decode(clean);
		return std::string(bytes.begin(), bytes.end());
	}

	// A media type as the standard serialises one: its type and subtype in lower case, then each parameter with a
	// name, once. Nothing for one without a type and subtype.
	std::optional<std::string> normalise_media_type(const std::string_view text)
	{
		const auto semicolon = text.find(';');
		const auto essence = trim(text.substr(0, semicolon));
		const auto slash = essence.find('/');
		if (slash == std::string_view::npos || !is_token(essence.substr(0, slash)) ||
		    !is_token(essence.substr(slash + 1)))
			return {};

		std::string result;
		for (const auto c : essence) result.push_back(ascii_lower(c));

		std::vector<std::string> names;
		auto rest = semicolon == std::string_view::npos ? std::string_view() : text.substr(semicolon + 1);

		while (!rest.empty())
		{
			const auto end = rest.find(';');
			const auto parameter = trim(rest.substr(0, end));
			rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);

			const auto equals = parameter.find('=');
			if (equals == std::string_view::npos) continue;

			const auto name_text = parameter.substr(0, equals);
			const auto value = parameter.substr(equals + 1);
			if (!is_token(name_text) || value.empty()) continue;

			std::string name;
			for (const auto c : name_text) name.push_back(ascii_lower(c));
			if (std::ranges::find(names, name) != names.end()) continue;

			result += std::format(";{}={}", name, value);
			names.push_back(std::move(name));
		}

		return result;
	}
}

std::optional<platform::data_url> platform::parse_data_url(const std::string_view url)
{
	if (!starts_with_nocase(url, "data:")) return {};

	auto input = url.substr(5);
	if (const auto hash = input.find('#'); hash != std::string_view::npos) input = input.substr(0, hash);

	const auto comma = input.find(',');
	if (comma == std::string_view::npos) return {};

	std::string media_type(trim(input.substr(0, comma)));
	auto data = percent_decode(input.substr(comma + 1));

	// ";base64" ends the media type, perhaps with spaces before it, and is no part of it.
	const std::string_view marked = media_type;
	if (marked.size() >= 6 && starts_with_nocase(marked.substr(marked.size() - 6), "base64"))
	{
		auto rest = marked.substr(0, marked.size() - 6);
		while (rest.ends_with(' ')) rest.remove_suffix(1);

		if (rest.ends_with(';'))
		{
			auto decoded = forgiving_base64_decode(data);
			if (!decoded) return {};
			data = std::move(*decoded);
			media_type = std::string(rest.substr(0, rest.size() - 1));
		}
	}

	if (media_type.starts_with(';')) media_type.insert(0, "text/plain");

	data_url result;
	result.media_type = normalise_media_type(media_type).value_or("text/plain;charset=US-ASCII");
	result.data = std::move(data);
	return result;
}

platform::web_response platform::fetch(const std::string_view url, const web_params& headers)
{
	web_response result;

	if (starts_with_nocase(url, "data:"))
	{
		auto parsed = parse_data_url(url);
		if (!parsed) return result;

		result.status_code = 200;
		result.content_type = std::move(parsed->media_type);
		result.body = std::move(parsed->data);
		result.url = std::string(url);
		return result;
	}

	const auto secure = starts_with_nocase(url, "https://");
	if (!secure && !starts_with_nocase(url, "http://")) return result;

	auto rest = url.substr(secure ? 8 : 7);
	if (const auto hash = rest.find('#'); hash != std::string_view::npos) rest = rest.substr(0, hash);

	const auto authority_end = rest.find_first_of("/?");
	auto host = rest.substr(0, authority_end);
	std::string_view port_text;

	// An IPv6 address is bracketed so that its colons are not taken for the port's.
	if (host.starts_with('['))
	{
		const auto close = host.find(']');
		if (close == std::string_view::npos) return result;
		const auto after = host.substr(close + 1);
		if (!after.empty() && !after.starts_with(':')) return result;
		port_text = after.empty() ? after : after.substr(1);
		host = host.substr(1, close - 1);
	}
	else if (const auto colon = host.rfind(':'); colon != std::string_view::npos)
	{
		port_text = host.substr(colon + 1);
		host = host.substr(0, colon);
	}

	auto port = 0;
	if (!port_text.empty())
	{
		const auto parsed = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
		if (parsed.ec != std::errc{} || parsed.ptr != port_text.data() + port_text.size() || port <= 0 || port > 65535)
			return result;
	}

	const auto host_handle = connect_to_host(host, secure, port);
	if (!host_handle) return result;

	// What a request line cannot carry - a space, a control, a byte past ASCII - is percent-encoded, as a browser
	// encodes it in a URL typed or written into a page.
	web_request request;
	const auto path = authority_end == std::string_view::npos ? std::string_view("/") : rest.substr(authority_end);
	if (path.starts_with('?')) request.path = "/";
	for (const auto c : path)
	{
		const auto byte = static_cast<unsigned char>(c);
		if (byte <= 0x20 || byte >= 0x7F) request.path += std::format("%{:02X}", byte);
		else request.path.push_back(c);
	}
	request.headers = headers;

	result = send_request(host_handle, request);
	if (result.status_code != 0 && result.url.empty()) result.url = std::string(url);
	return result;
}
