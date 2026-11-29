// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the two web clients share over libcurl - the synchronous one in web.cpp and the asynchronous
// session in async_web.cpp: libcurl's start, the text a header may carry, and the policy every transfer is made under.

#pragma once

#include <curl/curl.h>

#include <cstdint>
#include <optional>
#include <string_view>

namespace platform::posix_detail
{
	// libcurl's global state, made once before the first handle exists; false where libcurl did not start.
	bool curl_ready();

	// No control character, which would end the line and let the value begin another header.
	bool header_value(std::string_view text);

	// A decimal length and nothing else.
	std::optional<uint64_t> parse_length(std::string_view text);

	// This machine's own name or loopback address, which no proxy can reach for it.
	bool is_loopback_host(std::string_view host);

	// The user agent, and the policy every transfer is made under, synchronous or not: redirects followed to ten but
	// never from a secure host to an insecure address, TLS 1.2 or later checked against the system's authorities, the
	// environment's proxy except for this machine, and an end to a transfer that does not connect or moves no data.
	// error is libcurl's error buffer for the handle. False where libcurl refused an option: a request is never sent
	// with part of its settings.
	bool apply_transfer_policy(CURL* easy, bool secure, bool loopback, const char* user_agent, char* error);
}
