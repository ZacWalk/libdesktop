// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Text conversions: URLs, charsets and code pages to UTF-8, UTF-16 and the ANSI code page, and Unicode
// normalisation.

#pragma once

#include "libdesktop/core.h"

namespace platform
{
	// URL resolution follows the legacy Windows URL helper for ordinary HTTP/file URLs. The base and
	// result are UTF-8; an empty result means the platform could not resolve the input.
	std::string resolve_url(std::string_view base, std::string_view relative);

	// Returns a Windows/IANA-compatible numeric code page. Zero means an unknown label; UTF-8 is
	// 65001 on Windows and Linux even though Linux performs conversion through iconv names.
	uint32_t charset_to_codepage(std::string_view charset);

	// Converts bytes from codepage to UTF-8. Code page zero and UTF-8 leave bytes unchanged. The
	// Linux backend guarantees UTF-8, Latin-1 and the iconv encodings installed by the host.
	std::string transcode_to_utf8(std::string_view bytes, uint32_t codepage);

	// Percent-encodes bytes other than RFC 3986's unreserved characters.
	std::string url_encode(std::string_view input);
}

namespace platform
{
	// The operating system's own UTF-16 conversion. Nothing in the app calls these: core::utf16_to_utf8
	// and core::utf8_to_utf16 are the conversions it uses, and these exist so a test can check those
	// against an implementation we did not write.
	std::string utf16_to_utf8(std::wstring_view text);
	std::wstring utf8_to_utf16(std::string_view text);

	std::string utf8_to_a(std::string_view utf8);

	// Canonical Unicode composition (NFC). Used to make text that differs only in
	// normalization form (e.g. Korean Hangul as precomposed syllables vs decomposed
	// conjoining jamo) compare and search as equal. ASCII input is returned as-is.
	std::string normalize_nfc(std::string_view text);
}
