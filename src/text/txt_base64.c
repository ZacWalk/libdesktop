// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: base64 written and read. Letters and digits are ASCII's, so no locale is consulted.

#include "libdesktop/text/base64.h"

static const uint8_t txt_base64_alphabet[65] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static bool txt_base64_is_char(const uint8_t c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
}

static uint32_t txt_base64_value(const uint8_t c)
{
	if (c >= 'A' && c <= 'Z')
	{
		return (uint32_t)(c - 'A');
	}
	if (c >= 'a' && c <= 'z')
	{
		return (uint32_t)(c - 'a') + 26;
	}
	if (c >= '0' && c <= '9')
	{
		return (uint32_t)(c - '0') + 52;
	}
	return c == '+' ? 62 : 63;
}

/* The characters the decoder reads: those before the first '=' or the first byte outside the alphabet. */
static size_t txt_base64_read_count(const dd_string text)
{
	size_t n = 0;
	while (n < text.len && text.p[n] != '=' && txt_base64_is_char(text.p[n]))
	{
		++n;
	}
	return n;
}

static size_t txt_base64_bytes_for(const size_t chars)
{
	return (chars / 4) * 3 + (chars % 4 == 0 ? 0 : chars % 4 - 1);
}

static void txt_base64_put(const dd_slice_u8 out, size_t* at, const uint8_t c)
{
	LD_CHECK(*at < out.len);
	out.p[(*at)++] = c;
}

size_t txt_base64_encoded_size(const size_t len)
{
	const size_t groups = len / 3 + (len % 3 != 0 ? 1 : 0);
	size_t size;
	if (!dd_mul_size(groups, 4, &size))
	{
		return SIZE_MAX;
	}
	return size;
}

dd_status txt_base64_encode(const dd_view_u8 bytes, const dd_slice_u8 out, size_t* written)
{
	LD_CHECK(written != NULL);
	const size_t size = txt_base64_encoded_size(bytes.len);
	if (size == SIZE_MAX)
	{
		return DD_TOO_LARGE;
	}
	if (size > out.len)
	{
		*written = size;
		return DD_TOO_SMALL;
	}

	size_t o = 0;
	size_t i = 0;
	for (; i + 3 <= bytes.len; i += 3)
	{
		const uint32_t v = ((uint32_t)bytes.p[i] << 16) | ((uint32_t)bytes.p[i + 1] << 8) | bytes.p[i + 2];
		txt_base64_put(out, &o, (uint8_t)txt_base64_alphabet[(v >> 18) & 0x3f]);
		txt_base64_put(out, &o, (uint8_t)txt_base64_alphabet[(v >> 12) & 0x3f]);
		txt_base64_put(out, &o, (uint8_t)txt_base64_alphabet[(v >> 6) & 0x3f]);
		txt_base64_put(out, &o, (uint8_t)txt_base64_alphabet[v & 0x3f]);
	}

	const size_t rem = bytes.len - i;
	if (rem != 0)
	{
		const uint32_t v = rem == 1 ? (uint32_t)bytes.p[i] << 16
		                            : ((uint32_t)bytes.p[i] << 16) | ((uint32_t)bytes.p[i + 1] << 8);
		txt_base64_put(out, &o, (uint8_t)txt_base64_alphabet[(v >> 18) & 0x3f]);
		txt_base64_put(out, &o, (uint8_t)txt_base64_alphabet[(v >> 12) & 0x3f]);
		txt_base64_put(out, &o, (uint8_t)(rem == 2 ? txt_base64_alphabet[(v >> 6) & 0x3f] : '='));
		txt_base64_put(out, &o, (uint8_t)'=');
	}

	*written = o;
	return DD_OK;
}

size_t txt_base64_decoded_size(const dd_string text)
{
	return txt_base64_bytes_for(txt_base64_read_count(text));
}

dd_status txt_base64_decode(const dd_string text, const dd_slice_u8 out, size_t* written)
{
	LD_CHECK(written != NULL);
	const size_t n = txt_base64_read_count(text);
	const size_t need = txt_base64_bytes_for(n);
	if (need > out.len)
	{
		*written = need;
		return DD_TOO_SMALL;
	}

	size_t o = 0;
	for (size_t i = 0; i < n; i += 4)
	{
		const size_t k = n - i < 4 ? n - i : 4;
		uint32_t group = 0;
		for (size_t j = 0; j < 4; ++j)
		{
			group <<= 6;
			if (j < k)
			{
				group |= txt_base64_value(text.p[i + j]);
			}
		}
		if (k >= 2)
		{
			txt_base64_put(out, &o, (uint8_t)(group >> 16));
		}
		if (k >= 3)
		{
			txt_base64_put(out, &o, (uint8_t)(group >> 8));
		}
		if (k == 4)
		{
			txt_base64_put(out, &o, (uint8_t)group);
		}
	}

	*written = o;
	return DD_OK;
}
