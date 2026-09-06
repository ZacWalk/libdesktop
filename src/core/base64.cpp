// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Base64 encoding and decoding. Provides conversion between binary data
// and base64 text representation for web APIs and data serialization.

#include "libdesktop/core.h"
#include "libdesktop/core/base64.h"

static constexpr auto base64_chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static constexpr uint8_t base64_char_index[256] = {0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
                                                   0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
                                                   0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  62, 63, 62, 62, 63,
                                                   52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 0,  0,  0,  0,  0,  0,
                                                   0,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14,
                                                   15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 0,  0,  0,  0,  63,
                                                   0,  26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
                                                   41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51};

static bool is_base64(const uint8_t c)
{
	return isalnum(c) || c == '+' || c == '/';
}

std::string base64_encode(const uint8_t* bytes_to_encode, const size_t len)
{
	if (!bytes_to_encode || len == 0) return {};

	const size_t out_len = ((len + 2) / 3) * 4;
	std::string ret;
	ret.resize_and_overwrite(out_len, [bytes_to_encode, len](char* dst, const size_t cap) noexcept
	{
		char* out = dst;
		size_t i = 0;
		for (; i + 3 <= len; i += 3)
		{
			const uint32_t v = (static_cast<uint32_t>(bytes_to_encode[i]) << 16) |
			                   (static_cast<uint32_t>(bytes_to_encode[i + 1]) << 8) |
			                   static_cast<uint32_t>(bytes_to_encode[i + 2]);
			*out++ = base64_chars[(v >> 18) & 0x3f];
			*out++ = base64_chars[(v >> 12) & 0x3f];
			*out++ = base64_chars[(v >> 6) & 0x3f];
			*out++ = base64_chars[v & 0x3f];
		}

		if (const size_t rem = len - i; rem == 1)
		{
			const uint32_t v = static_cast<uint32_t>(bytes_to_encode[i]) << 16;
			*out++ = base64_chars[(v >> 18) & 0x3f];
			*out++ = base64_chars[(v >> 12) & 0x3f];
			*out++ = '=';
			*out++ = '=';
		}
		else if (rem == 2)
		{
			const uint32_t v = (static_cast<uint32_t>(bytes_to_encode[i]) << 16) |
			                   (static_cast<uint32_t>(bytes_to_encode[i + 1]) << 8);
			*out++ = base64_chars[(v >> 18) & 0x3f];
			*out++ = base64_chars[(v >> 12) & 0x3f];
			*out++ = base64_chars[(v >> 6) & 0x3f];
			*out++ = '=';
		}

		return std::min(static_cast<size_t>(out - dst), cap);
	});

	return ret;
}

std::vector<uint8_t> base64_decode(const char* encoded_string, size_t in_len)
{
	auto i = 0;
	size_t in_ = 0;
	uint8_t char_array_4[4], char_array_3[3];

	std::vector<uint8_t> result;
	if (!encoded_string || in_len == 0) return result;
	result.reserve((in_len / 4) * 3);

	while (in_len-- && encoded_string[in_] != '=' && is_base64(static_cast<uint8_t>(encoded_string[in_])))
	{
		char_array_4[i++] = encoded_string[in_];
		in_++;
		if (i == 4)
		{
			for (i = 0; i < 4; i++)
			{
				char_array_4[i] = base64_char_index[char_array_4[i]];
			}

			char_array_3[0] = (char_array_4[0] << 2) + ((char_array_4[1] & 0x30) >> 4);
			char_array_3[1] = ((char_array_4[1] & 0xf) << 4) + ((char_array_4[2] & 0x3c) >> 2);
			char_array_3[2] = ((char_array_4[2] & 0x3) << 6) + char_array_4[3];

			for (i = 0; i < 3; i++) result.emplace_back(char_array_3[i]);
			i = 0;
		}
	}

	if (i)
	{
		for (int j = i; j < 4; j++) char_array_4[j] = 0;

		for (int j = 0; j < 4; j++) char_array_4[j] = base64_char_index[char_array_4[j]];

		char_array_3[0] = (char_array_4[0] << 2) + ((char_array_4[1] & 0x30) >> 4);
		char_array_3[1] = ((char_array_4[1] & 0xf) << 4) + ((char_array_4[2] & 0x3c) >> 2);
		char_array_3[2] = ((char_array_4[2] & 0x3) << 6) + char_array_4[3];

		for (int j = 0; j < i - 1; j++) result.emplace_back(char_array_3[j]);
	}

	return result;
}
