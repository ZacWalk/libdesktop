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
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' ||
	       c == '-' || c == '_';
}

static bool txt_base64_is_space(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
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
	return c == '+' || c == '-' ? 62 : 63;
}

/* The alphabet characters of text, whatever else it holds. */
static size_t txt_base64_char_count(const dd_string text)
{
	size_t n = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		n += txt_base64_is_char(text.p[i]) ? 1 : 0;
	}
	return n;
}

/* Whether text is well-formed base64 by txt_base64_decode's rule. */
static bool txt_base64_well_formed(const dd_string text)
{
	size_t chars = 0;
	size_t pad = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (txt_base64_is_space(c))
		{
			continue;
		}
		if (c == '=')
		{
			++pad;
		}
		else if (pad != 0 || !txt_base64_is_char(c))
		{
			return false;
		}
		else
		{
			++chars;
		}
	}
	const size_t partial = chars % 4;
	return partial != 1 && (pad == 0 || (partial != 0 && partial + pad == 4));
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
	return txt_base64_bytes_for(txt_base64_char_count(text));
}

static void txt_base64_put_group(const dd_slice_u8 out, size_t* o, uint32_t group, const size_t k)
{
	group <<= 6 * (4 - k);
	txt_base64_put(out, o, (uint8_t)(group >> 16));
	if (k >= 3)
	{
		txt_base64_put(out, o, (uint8_t)(group >> 8));
	}
	if (k == 4)
	{
		txt_base64_put(out, o, (uint8_t)group);
	}
}

dd_status txt_base64_decode(const dd_string text, const dd_slice_u8 out, size_t* written)
{
	LD_CHECK(written != NULL);
	if (!txt_base64_well_formed(text))
	{
		*written = 0;
		return DD_INVALID_ARGUMENT;
	}
	const size_t need = txt_base64_decoded_size(text);
	if (need > out.len)
	{
		*written = need;
		return DD_TOO_SMALL;
	}

	size_t o = 0;
	uint32_t group = 0;
	size_t k = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (!txt_base64_is_char(text.p[i]))
		{
			continue;
		}
		group = (group << 6) | txt_base64_value(text.p[i]);
		if (++k == 4)
		{
			txt_base64_put_group(out, &o, group, k);
			group = 0;
			k = 0;
		}
	}
	if (k >= 2)
	{
		txt_base64_put_group(out, &o, group, k);
	}

	*written = o;
	return DD_OK;
}
