// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: text encodings (encoding.h). Both ways between UTF-8 and UTF-16 are here, with the charset labels web pages use
// and the code page each names; Latin-1 is converted here, and any other code page goes to the system's converter
// (encoding_win.c on Windows; on POSIX systems it is left as it is, and reported as such by the caller's own test).

#include "app_internal.h"
#include "libdesktop/sys/encoding.h"

enum
{
	SYS_CODEPAGE_UTF8 = 65001,
	SYS_CODEPAGE_UTF16LE = 1200,
	SYS_CODEPAGE_UTF16BE = 1201,
	SYS_CODEPAGE_LATIN1 = 28591
};

// The UTF-8 sequence at text[*at]: its code point, advancing *at past it. A malformed byte is U+FFFD, one byte at a time.
static uint32_t utf8_decode(dd_string text, size_t* at)
{
	const uint8_t lead = text.p[*at];
	size_t need = 0;
	uint32_t code = 0;
	uint32_t minimum = 0;
	if (lead < 0x80)
	{
		++*at;
		return lead;
	}
	if (lead >= 0xC2 && lead <= 0xDF)
	{
		need = 1;
		code = lead & 0x1F;
		minimum = 0x80;
	}
	else if (lead >= 0xE0 && lead <= 0xEF)
	{
		need = 2;
		code = lead & 0x0F;
		minimum = 0x800;
	}
	else if (lead >= 0xF0 && lead <= 0xF4)
	{
		need = 3;
		code = lead & 0x07;
		minimum = 0x10000;
	}
	else
	{
		++*at;
		return 0xFFFD;
	}

	if (text.len - *at - 1 < need)
	{
		++*at;
		return 0xFFFD;
	}
	for (size_t k = 1; k <= need; ++k)
	{
		const uint8_t next = text.p[*at + k];
		if ((next & 0xC0) != 0x80)
		{
			++*at;
			return 0xFFFD;
		}
		code = code << 6 | (next & 0x3F);
	}
	if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
	{
		++*at;
		return 0xFFFD;
	}
	*at += need + 1;
	return code;
}

static size_t utf8_length(uint32_t code)
{
	return code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
}

static size_t utf8_write(uint32_t code, uint8_t* out)
{
	const size_t n = utf8_length(code);
	switch (n)
	{
	case 1: out[0] = (uint8_t)code; break;
	case 2:
		out[0] = (uint8_t)(0xC0 | code >> 6);
		out[1] = (uint8_t)(0x80 | (code & 0x3F));
		break;
	case 3:
		out[0] = (uint8_t)(0xE0 | code >> 12);
		out[1] = (uint8_t)(0x80 | (code >> 6 & 0x3F));
		out[2] = (uint8_t)(0x80 | (code & 0x3F));
		break;
	default:
		out[0] = (uint8_t)(0xF0 | code >> 18);
		out[1] = (uint8_t)(0x80 | (code >> 12 & 0x3F));
		out[2] = (uint8_t)(0x80 | (code >> 6 & 0x3F));
		out[3] = (uint8_t)(0x80 | (code & 0x3F));
		break;
	}
	return n;
}

dd_status sys_utf8_to_utf16(dd_string text, dd_arena* arena, dd_view_u16* units)
{
	size_t count = 0;
	for (size_t at = 0; at < text.len;)
	{
		const uint32_t code = utf8_decode(text, &at);
		count += code >= 0x10000 ? 2 : 1;
	}

	uint16_t* out = dd_arena_alloc_uninit(arena, (count != 0 ? count : 1) * sizeof(uint16_t), 2);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t at = 0; at < text.len;)
	{
		uint32_t code = utf8_decode(text, &at);
		if (code >= 0x10000)
		{
			code -= 0x10000;
			out[n++] = (uint16_t)(0xD800 + (code >> 10));
			out[n++] = (uint16_t)(0xDC00 + (code & 0x3FF));
		}
		else
		{
			out[n++] = (uint16_t)code;
		}
	}
	*units = (dd_view_u16){out, count};
	return DD_OK;
}

// The code point at units[*at], advancing *at; a lone surrogate is U+FFFD.
static uint32_t utf16_next(dd_view_u16 units, size_t* at)
{
	const uint32_t first = units.p[*at];
	++*at;
	if (first >= 0xD800 && first <= 0xDBFF)
	{
		if (*at < units.len && units.p[*at] >= 0xDC00 && units.p[*at] <= 0xDFFF)
		{
			const uint32_t second = units.p[*at];
			++*at;
			return 0x10000 + ((first - 0xD800) << 10) + (second - 0xDC00);
		}
		return 0xFFFD;
	}
	if (first >= 0xDC00 && first <= 0xDFFF)
	{
		return 0xFFFD;
	}
	return first;
}

dd_status sys_utf16_to_utf8(dd_view_u16 units, dd_arena* arena, dd_string* text)
{
	size_t bytes = 0;
	for (size_t at = 0; at < units.len;)
	{
		bytes += utf8_length(utf16_next(units, &at));
	}

	uint8_t* out = dd_arena_alloc_uninit(arena, bytes != 0 ? bytes : 1, 1);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t at = 0; at < units.len;)
	{
		n += utf8_write(utf16_next(units, &at), out + n);
	}
	*text = (dd_string){out, bytes};
	return DD_OK;
}

static uint8_t lower_ascii(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool equal_label(dd_string label, const char* name)
{
	const size_t n = strlen(name);
	if (label.len != n)
	{
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		if (lower_ascii(label.p[i]) != (uint8_t)name[i])
		{
			return false;
		}
	}
	return true;
}

uint32_t sys_charset_to_codepage(dd_string charset)
{
	static const struct
	{
		const char* name;
		uint32_t codepage;
	} table[] = {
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
	for (size_t i = 0; i < sizeof table / sizeof table[0]; ++i)
	{
		if (equal_label(charset, table[i].name))
		{
			return table[i].codepage;
		}
	}
	return 0;
}

// The system's converter for a code page other than the ones converted here: encoding_win.c, or the POSIX stand-in below.
dd_status sys_transcode_code_page(dd_view_u8 bytes, uint32_t codepage, dd_arena* arena, dd_string* text);

dd_status sys_transcode_to_utf8(dd_view_u8 bytes, uint32_t codepage, dd_arena* arena, dd_string* text)
{
	if (codepage == 0 || codepage == SYS_CODEPAGE_UTF8 || bytes.len == 0)
	{
		uint8_t* copy = dd_arena_alloc_uninit(arena, bytes.len != 0 ? bytes.len : 1, 1);
		if (copy == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (bytes.len != 0)
		{
			memcpy(copy, bytes.p, bytes.len);
		}
		*text = (dd_string){copy, bytes.len};
		return DD_OK;
	}

	if (codepage == SYS_CODEPAGE_UTF16LE || codepage == SYS_CODEPAGE_UTF16BE)
	{
		// The units are decoded from the bytes as the code page orders them; an odd last byte is left out.
		const size_t count = bytes.len / 2;
		const size_t high = codepage == SYS_CODEPAGE_UTF16LE ? 1 : 0;
		uint16_t* units = dd_arena_alloc_uninit(arena, (count != 0 ? count : 1) * sizeof(uint16_t), 2);
		if (units == NULL)
		{
			return DD_NO_MEMORY;
		}
		for (size_t i = 0; i < count; ++i)
		{
			units[i] = (uint16_t)(bytes.p[i * 2 + 1 - high] | bytes.p[i * 2 + high] << 8);
		}
		return sys_utf16_to_utf8((dd_view_u16){units, count}, arena, text);
	}

	if (codepage == SYS_CODEPAGE_LATIN1)
	{
		size_t bytes_out = 0;
		for (size_t i = 0; i < bytes.len; ++i)
		{
			bytes_out += utf8_length(bytes.p[i]);
		}
		uint8_t* out = dd_arena_alloc_uninit(arena, bytes_out, 1);
		if (out == NULL)
		{
			return DD_NO_MEMORY;
		}
		size_t n = 0;
		for (size_t i = 0; i < bytes.len; ++i)
		{
			n += utf8_write(bytes.p[i], out + n);
		}
		*text = (dd_string){out, bytes_out};
		return DD_OK;
	}

	return sys_transcode_code_page(bytes, codepage, arena, text);
}

dd_status sys_url_encode(dd_string text, dd_arena* arena, dd_string* encoded)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t bytes = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		                        c == '-' || c == '.' || c == '_' || c == '~';
		bytes += unreserved ? 1 : 3;
	}

	uint8_t* out = dd_arena_alloc_uninit(arena, bytes != 0 ? bytes : 1, 1);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		                        c == '-' || c == '.' || c == '_' || c == '~';
		if (unreserved)
		{
			out[n++] = c;
		}
		else
		{
			out[n++] = '%';
			out[n++] = (uint8_t)hex[c >> 4];
			out[n++] = (uint8_t)hex[c & 15];
		}
	}
	*encoded = (dd_string){out, bytes};
	return DD_OK;
}

// The text copied into arena as it is, with a terminator past its end.
static dd_status copy_text(dd_string text, dd_arena* arena, dd_string* out)
{
	uint8_t* copy = dd_arena_alloc_uninit(arena, text.len + 1, 1);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (text.len != 0)
	{
		memcpy(copy, text.p, text.len);
	}
	copy[text.len] = 0;
	*out = (dd_string){copy, text.len};
	return DD_OK;
}

dd_status sys_compose_hangul(dd_string text, dd_arena* arena, dd_string* composed)
{
	enum
	{
		L_BASE = 0x1100,
		V_BASE = 0x1161,
		T_BASE = 0x11A7,
		S_BASE = 0xAC00,
		L_COUNT = 19,
		V_COUNT = 21,
		T_COUNT = 28,
		N_COUNT = V_COUNT * T_COUNT
	};
	// A malformed byte becomes U+FFFD, three bytes for one: room for that, and the terminator.
	uint8_t* out = dd_arena_alloc_uninit(arena, text.len * 3 + 1, 1);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	size_t at = 0;
	uint32_t previous = 0;
	bool has_previous = false;
	while (at < text.len)
	{
		const uint32_t code = utf8_decode(text, &at);
		if (has_previous)
		{
			// A leading jamo followed by a vowel becomes the syllable that holds both.
			if (previous >= L_BASE && previous < L_BASE + L_COUNT && code >= V_BASE && code < V_BASE + V_COUNT)
			{
				previous = S_BASE + ((previous - L_BASE) * V_COUNT + (code - V_BASE)) * T_COUNT;
				continue;
			}
			// A syllable with no trailing consonant absorbs one that follows it.
			if (previous >= S_BASE && previous < S_BASE + L_COUNT * N_COUNT && (previous - S_BASE) % T_COUNT == 0 &&
			    code > T_BASE && code < T_BASE + T_COUNT)
			{
				previous += code - T_BASE;
				continue;
			}
			n += utf8_write(previous, out + n);
		}
		previous = code;
		has_previous = true;
	}
	if (has_previous)
	{
		n += utf8_write(previous, out + n);
	}
	out[n] = 0;
	*composed = (dd_string){out, n};
	return DD_OK;
}

dd_status sys_normalize_nfc(dd_string text, dd_arena* arena, dd_string* normalized)
{
	bool ascii = true;
	for (size_t i = 0; i < text.len && ascii; ++i)
	{
		ascii = text.p[i] < 0x80;
	}
	if (ascii)
	{
		return copy_text(text, arena, normalized);
	}
	const dd_status st = sys_normalize_system(text, arena, normalized);
	return st == DD_UNSUPPORTED ? copy_text(text, arena, normalized) : st;
}
