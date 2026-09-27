// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the settings store (settings.h). The entries of a file-backed or overlay store are one block's: sorted by key
// in a table of records, their keys and values in the block's arena, so a value is set without allocating. A file is read
// at open and rewritten whole when a value changes, through a staged file, in the format the application's INI files have
// always had: "[section]" lines, "name=value" lines with a line break written as DLE and a letter, a blank line after each
// section, and sections in name order.

#include "settings_internal.h"
#include "libdesktop/sys/settings.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>

enum
{
	SYS_SETTINGS_KEY_MAX = 1024,
	SYS_SETTINGS_FILE_LIMIT = 64 * 1024 * 1024,
	SYS_SETTINGS_DLE = 0x10,
	// How long a write waits for another process's write of the same file.
	SYS_SETTINGS_LOCK_WAIT_MS = 5000
};

static const char SYS_SETTINGS_LIST_PREFIX[] = "@list/1:";

static size_t align8(size_t n)
{
	return (n + 7) & ~(size_t)7;
}

size_t sys_settings_size(const sys_settings_config* config)
{
	size_t total = align8(sizeof(sys_settings));
	size_t entries = 0;
	if (config == NULL || !dd_mul_size(config->max_entries, sizeof(sys_settings_entry), &entries))
	{
		return 0;
	}
	if (!dd_add_size(total, align8(entries), &total))
	{
		return 0;
	}
	if (!dd_add_size(total, config->max_bytes, &total))
	{
		return 0;
	}
	return total;
}

dd_status sys_settings_make(dd_slice_u8 block, const sys_settings_config* config, uint32_t kind, dd_string path,
                            sys_settings** out)
{
	size_t need;
	sys_settings* s;
	if (config == NULL || out == NULL || path.len >= SYS_SETTINGS_PATH_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	need = sys_settings_size(config);
	if (need == 0 || block.p == NULL || block.len < need || ((uintptr_t)block.p & 7) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}

	memset(block.p, 0, need);
	s = (sys_settings*)(void*)block.p;
	s->magic = SYS_SETTINGS_MAGIC;
	s->kind = kind;
	s->typed = kind == SYS_SETTINGS_OVERLAY;
	s->lock = &s->lock_word;
	s->io_lock = &s->io_lock_word;
	s->alloc = config->alloc;
	s->entries = (sys_settings_entry*)(void*)(block.p + align8(sizeof(sys_settings)));
	s->max_entries = config->max_entries;
	s->arena = block.p + align8(sizeof(sys_settings)) + align8(config->max_entries * sizeof(sys_settings_entry));
	s->arena_cap = config->max_bytes;
	if (path.len != 0)
	{
		memcpy(s->path, path.p, path.len);
	}
	s->path_len = path.len;
	*out = s;
	return DD_OK;
}

// ---- Keys and the table ------------------------------------------------------------------------------------------

static bool make_key(dd_string section, dd_string name, uint8_t* buf, size_t cap, dd_string* key)
{
	if (section.len > cap || name.len > cap || section.len + 1 + name.len > cap)
	{
		return false;
	}
	if (section.len != 0)
	{
		memcpy(buf, section.p, section.len);
	}
	buf[section.len] = '/';
	if (name.len != 0)
	{
		memcpy(buf + section.len + 1, name.p, name.len);
	}
	*key = (dd_string){buf, section.len + 1 + name.len};
	return true;
}

// The section of a key: what comes before its first slash.
static dd_string section_of(dd_string key)
{
	size_t i = 0;
	while (i < key.len && key.p[i] != '/')
	{
		++i;
	}
	return (dd_string){key.p, i};
}

static dd_string ref_text(const sys_settings* s, dd_ref r)
{
	return (dd_string){s->arena + r.off, r.len};
}

static int compare_text(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int c = n != 0 ? memcmp(a.p, b.p, n) : 0;
	if (c != 0)
	{
		return c;
	}
	return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

// The index of key in the sorted table, or where it would go; found says which.
static size_t search(const sys_settings* s, dd_string key, bool* found)
{
	size_t lo = 0;
	size_t hi = s->count;
	*found = false;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const int c = compare_text(ref_text(s, s->entries[mid].key), key);
		if (c == 0)
		{
			*found = true;
			return mid;
		}
		if (c < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

static const sys_settings_entry* own_entry(const sys_settings* s, dd_string key)
{
	bool found = false;
	const size_t at = search(s, key, &found);
	return found ? &s->entries[at] : NULL;
}

static bool arena_fits(const sys_settings* s, size_t len)
{
	return len <= UINT32_MAX && len <= s->arena_cap - s->arena_used;
}

static bool arena_take(sys_settings* s, size_t len, dd_ref* out)
{
	if (!arena_fits(s, len))
	{
		return false;
	}
	out->off = (uint32_t)s->arena_used;
	out->len = (uint32_t)len;
	s->arena_used += len;
	return true;
}

// The bytes the entries' keys and values take, which is what the arena holds once compacted.
static size_t arena_live(const sys_settings* s)
{
	size_t live = 0;
	for (size_t i = 0; i < s->count; ++i)
	{
		live += s->entries[i].key.len + s->entries[i].value.len;
	}
	return live;
}

// Whether len more bytes fit the arena, compacted if they must be.
static bool arena_could_fit(const sys_settings* s, size_t len)
{
	return arena_fits(s, len) || (len <= UINT32_MAX && len <= s->arena_cap - arena_live(s));
}

// Packs the keys and values to the front of the arena, in the order they lie, giving back the space of every value that
// outgrew its place and the slack of every value that shrank. Rare, so the next range is found by a scan of the table.
static void arena_compact(sys_settings* s)
{
	size_t cursor = 0;
	for (size_t i = 0; i < s->count; ++i)
	{
		sys_settings_entry* e = &s->entries[i];
		e->value_cap = e->value.len;
		if (e->value.len == 0)
		{
			e->value.off = 0;
		}
	}
	for (;;)
	{
		dd_ref* next = NULL;
		for (size_t i = 0; i < s->count; ++i)
		{
			dd_ref* refs[2] = {&s->entries[i].key, &s->entries[i].value};
			for (size_t j = 0; j < 2; ++j)
			{
				// What is already moved lies wholly below cursor; what is not lies at or above it.
				if (refs[j]->len != 0 && refs[j]->off >= cursor && (next == NULL || refs[j]->off < next->off))
				{
					next = refs[j];
				}
			}
		}
		if (next == NULL)
		{
			break;
		}
		if (next->off != cursor)
		{
			memmove(s->arena + cursor, s->arena + next->off, next->len);
			next->off = (uint32_t)cursor;
		}
		cursor += next->len;
	}
	s->arena_used = cursor;
}

// Takes len bytes of the arena, compacting it first when the free end is too short.
static bool arena_take_compacting(sys_settings* s, size_t len, dd_ref* out)
{
	if (!arena_fits(s, len) && arena_could_fit(s, len))
	{
		arena_compact(s);
	}
	return arena_take(s, len, out);
}

// Whether entry_store would store key with len bytes of value, compacting the arena as it would.
static bool has_room(const sys_settings* s, dd_string key, size_t len)
{
	bool found = false;
	const size_t at = search(s, key, &found);
	if (found)
	{
		return len <= s->entries[at].value_cap || arena_could_fit(s, len);
	}
	if (s->count >= s->max_entries || key.len > UINT32_MAX || len > UINT32_MAX)
	{
		return false;
	}
	return arena_could_fit(s, key.len + len);
}

// Stores a value under key, replacing any value it had: a value that fits its space is written there, else new space is
// taken, from the arena compacted when its free end is too short. False when the table or the arena is full.
static bool entry_store(sys_settings* s, dd_string key, sys_settings_value kind, dd_view_u8 value)
{
	const size_t len = value.len;
	bool found = false;
	const size_t at = search(s, key, &found);

	if (found)
	{
		sys_settings_entry* e = &s->entries[at];
		if (len > e->value_cap)
		{
			dd_ref room;
			if (!arena_take_compacting(s, len, &room))
			{
				return false;
			}
			e->value = room;
			e->value_cap = (uint32_t)len;
		}
		if (len != 0)
		{
			memcpy(s->arena + e->value.off, value.p, len);
		}
		e->value.len = (uint32_t)len;
		e->kind = (uint16_t)kind;
		return true;
	}

	if (s->count >= s->max_entries || !has_room(s, key, len))
	{
		return false;
	}
	dd_ref k;
	dd_ref v;
	if (!arena_take_compacting(s, key.len + len, &k))
	{
		return false;
	}
	k.len = (uint32_t)key.len;
	v.off = k.off + (uint32_t)key.len;
	v.len = (uint32_t)len;
	memcpy(s->arena + k.off, key.p, key.len);
	if (len != 0)
	{
		memcpy(s->arena + v.off, value.p, len);
	}
	memmove(&s->entries[at + 1], &s->entries[at], (s->count - at) * sizeof(sys_settings_entry));
	s->entries[at] = (sys_settings_entry){k, v, (uint32_t)len, (uint16_t)kind, 0};
	++s->count;
	return true;
}

// ---- Base64 ----------------------------------------------------------------------------------------------------------

static const char base64_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t base64_encoded_size(size_t n)
{
	return (n + 2) / 3 * 4;
}

static void base64_encode(const uint8_t* in, size_t n, uint8_t* out)
{
	size_t o = 0;
	for (size_t i = 0; i < n; i += 3)
	{
		const uint32_t a = in[i];
		const uint32_t b = i + 1 < n ? in[i + 1] : 0;
		const uint32_t c = i + 2 < n ? in[i + 2] : 0;
		const uint32_t v = a << 16 | b << 8 | c;
		out[o++] = (uint8_t)base64_alphabet[v >> 18 & 63];
		out[o++] = (uint8_t)base64_alphabet[v >> 12 & 63];
		out[o++] = i + 1 < n ? (uint8_t)base64_alphabet[v >> 6 & 63] : '=';
		out[o++] = i + 2 < n ? (uint8_t)base64_alphabet[v & 63] : '=';
	}
}

static int base64_value(uint8_t c)
{
	if (c >= 'A' && c <= 'Z')
	{
		return c - 'A';
	}
	if (c >= 'a' && c <= 'z')
	{
		return c - 'a' + 26;
	}
	if (c >= '0' && c <= '9')
	{
		return c - '0' + 52;
	}
	if (c == '+')
	{
		return 62;
	}
	if (c == '/')
	{
		return 63;
	}
	return -1;
}

// The number of bytes base64 text holds; written into out (of cap bytes) unless count_only. It stops at the first character
// that is neither base64 nor padding, as a lenient reader does.
static size_t base64_decode(dd_string text, uint8_t* out, size_t cap, bool count_only)
{
	size_t n = 0;
	uint32_t acc = 0;
	int bits = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '=')
		{
			break;
		}
		const int v = base64_value(text.p[i]);
		if (v < 0)
		{
			break;
		}
		acc = (acc << 6 | (uint32_t)v) & 0xffffffu;
		bits += 6;
		if (bits >= 8)
		{
			bits -= 8;
			if (!count_only && n < cap)
			{
				out[n] = (uint8_t)(acc >> bits);
			}
			++n;
		}
	}
	return n;
}

// ---- JSON list encoding ----------------------------------------------------------------------------------------------

size_t sys_settings_base64_size(size_t n)
{
	return base64_encoded_size(n);
}

void sys_settings_base64_encode(const uint8_t* in, size_t n, uint8_t* out)
{
	base64_encode(in, n, out);
}

size_t sys_settings_base64_decode(dd_string text, uint8_t* out, size_t cap, bool count_only)
{
	return base64_decode(text, out, cap, count_only);
}

// ---- A list's JSON: an array of strings, escaped as the application's files hold them -------------------------------

typedef struct sys_json_out
{
	uint8_t* out; // null to count
	size_t cap;
	size_t len;
	bool overflow;
} sys_json_out;

static void json_put(sys_json_out* j, const void* data, size_t n)
{
	if (n > SIZE_MAX - j->len)
	{
		j->overflow = true;
		return;
	}
	if (j->out != NULL)
	{
		if (j->len + n <= j->cap)
		{
			memcpy(j->out + j->len, data, n);
		}
		else
		{
			j->overflow = true;
		}
	}
	j->len += n;
}

static void json_put_string(sys_json_out* j, dd_string text)
{
	static const char hex[] = "0123456789ABCDEF";
	json_put(j, "\"", 1);
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		switch (c)
		{
		case '"': json_put(j, "\\\"", 2); break;
		case '\\': json_put(j, "\\\\", 2); break;
		case '\b': json_put(j, "\\b", 2); break;
		case '\f': json_put(j, "\\f", 2); break;
		case '\n': json_put(j, "\\n", 2); break;
		case '\r': json_put(j, "\\r", 2); break;
		case '\t': json_put(j, "\\t", 2); break;
		default:
			if (c < 0x20)
			{
				const uint8_t u[6] = {'\\', 'u', '0', '0', (uint8_t)hex[c >> 4], (uint8_t)hex[c & 15]};
				json_put(j, u, sizeof u);
			}
			else
			{
				json_put(j, &c, 1);
			}
		}
	}
	json_put(j, "\"", 1);
}

// The list's text: the prefix and the array, written to out when it is not null. Returns its length.
static size_t list_text(dd_view_string items, uint8_t* out, size_t cap, bool* overflow)
{
	sys_json_out j = {out, cap, 0, false};
	json_put(&j, SYS_SETTINGS_LIST_PREFIX, sizeof SYS_SETTINGS_LIST_PREFIX - 1);
	json_put(&j, "[", 1);
	for (size_t i = 0; i < items.len; ++i)
	{
		if (i != 0)
		{
			json_put(&j, ",", 1);
		}
		json_put_string(&j, items.p[i]);
	}
	json_put(&j, "]", 1);
	if (overflow != NULL)
	{
		*overflow = j.overflow;
	}
	return j.len;
}

static int hex_digit(uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

static bool json_hex4(dd_string text, size_t at, uint32_t* code)
{
	if (text.len - at < 4)
	{
		return false;
	}
	uint32_t v = 0;
	for (size_t k = 0; k < 4; ++k)
	{
		const int h = hex_digit(text.p[at + k]);
		if (h < 0)
		{
			return false;
		}
		v = v << 4 | (uint32_t)h;
	}
	*code = v;
	return true;
}

// Writes code point code as UTF-8 at out (four bytes at most), returning its length.
static size_t utf8_put(uint32_t code, uint8_t* out)
{
	if (code < 0x80)
	{
		out[0] = (uint8_t)code;
		return 1;
	}
	if (code < 0x800)
	{
		out[0] = (uint8_t)(0xC0 | code >> 6);
		out[1] = (uint8_t)(0x80 | (code & 0x3F));
		return 2;
	}
	if (code < 0x10000)
	{
		out[0] = (uint8_t)(0xE0 | code >> 12);
		out[1] = (uint8_t)(0x80 | (code >> 6 & 0x3F));
		out[2] = (uint8_t)(0x80 | (code & 0x3F));
		return 3;
	}
	out[0] = (uint8_t)(0xF0 | code >> 18);
	out[1] = (uint8_t)(0x80 | (code >> 12 & 0x3F));
	out[2] = (uint8_t)(0x80 | (code >> 6 & 0x3F));
	out[3] = (uint8_t)(0x80 | (code & 0x3F));
	return 4;
}

// Reads the JSON string at *at, which must begin at its quote: as many of its UTF-8 bytes as out holds are written there,
// and *len is its length. False for malformed text.
static bool json_string(dd_string text, size_t* at, dd_slice_u8 out, size_t* len)
{
	size_t n = 0;
	if (*at >= text.len || text.p[*at] != '"')
	{
		return false;
	}
	++*at;
	while (*at < text.len && text.p[*at] != '"')
	{
		uint8_t bytes[4];
		size_t count = 1;
		uint8_t c = text.p[(*at)++];
		if (c < 0x20)
		{
			return false;
		}
		if (c != '\\')
		{
			bytes[0] = c;
		}
		else
		{
			if (*at >= text.len)
			{
				return false;
			}
			c = text.p[(*at)++];
			switch (c)
			{
			case '"':
			case '\\':
			case '/': bytes[0] = c; break;
			case 'b': bytes[0] = '\b'; break;
			case 'f': bytes[0] = '\f'; break;
			case 'n': bytes[0] = '\n'; break;
			case 'r': bytes[0] = '\r'; break;
			case 't': bytes[0] = '\t'; break;
			case 'u':
			{
				uint32_t code = 0;
				if (!json_hex4(text, *at, &code))
				{
					return false;
				}
				*at += 4;
				if (code >= 0xDC00 && code <= 0xDFFF)
				{
					return false;
				}
				if (code >= 0xD800 && code <= 0xDBFF)
				{
					uint32_t low = 0;
					if (text.len - *at < 2 || text.p[*at] != '\\' || text.p[*at + 1] != 'u')
					{
						return false;
					}
					if (!json_hex4(text, *at + 2, &low) || low < 0xDC00 || low > 0xDFFF)
					{
						return false;
					}
					*at += 6;
					code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
				}
				count = utf8_put(code, bytes);
				break;
			}
			default: return false;
			}
		}
		for (size_t k = 0; k < count; ++k)
		{
			if (n < out.len)
			{
				out.p[n] = bytes[k];
			}
			++n;
		}
	}
	if (*at >= text.len)
	{
		return false;
	}
	++*at;
	*len = n;
	return true;
}

static bool json_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Parses a list's text. Its count and the total of its strings' bytes are given as *count and *bytes. When items and
// strings are given (sized from a first call), each item is set to a copy in strings. False for text that is not a list.
static bool list_parse(dd_string text, size_t* count, size_t* bytes, dd_slice_string items, dd_slice_u8 strings)
{
	const size_t prefix = sizeof SYS_SETTINGS_LIST_PREFIX - 1;
	*count = 0;
	*bytes = 0;
	if (text.len < prefix || memcmp(text.p, SYS_SETTINGS_LIST_PREFIX, prefix) != 0)
	{
		return false;
	}
	const dd_string body = {text.p + prefix, text.len - prefix};

	size_t at = 0;
	while (at < body.len && json_space(body.p[at]))
	{
		++at;
	}
	if (at >= body.len || body.p[at] != '[')
	{
		return false;
	}
	++at;
	while (at < body.len && json_space(body.p[at]))
	{
		++at;
	}
	if (at < body.len && body.p[at] == ']')
	{
		++at;
	}
	else
	{
		for (;;)
		{
			while (at < body.len && json_space(body.p[at]))
			{
				++at;
			}
			size_t len = 0;
			const bool fill = strings.p != NULL && *bytes <= strings.len;
			const dd_slice_u8 room = fill ? ld_slice_u8_sub(strings, *bytes, strings.len - *bytes)
			                              : dd_slice_u8_make(NULL, 0);
			if (!json_string(body, &at, room, &len))
			{
				return false;
			}
			if (fill && *count < items.len)
			{
				items.p[*count] = (dd_string){room.p, len};
			}
			*bytes += len;
			++*count;
			while (at < body.len && json_space(body.p[at]))
			{
				++at;
			}
			if (at >= body.len)
			{
				return false;
			}
			if (body.p[at] == ']')
			{
				++at;
				break;
			}
			if (body.p[at] != ',')
			{
				return false;
			}
			++at;
		}
	}
	while (at < body.len && json_space(body.p[at]))
	{
		++at;
	}
	return at == body.len;
}

// ---- Numbers ---------------------------------------------------------------------------------------------------------

// A whole number as an INI file holds one: its digits, or a minus sign and digits. False for anything else, and for a
// magnitude beyond 64 bits.
static bool text_number(dd_string text, uint64_t* out, bool* negative)
{
	if (text.len == 0 || text.len > 21)
	{
		return false;
	}
	size_t i = 0;
	*negative = text.p[0] == '-';
	if (*negative)
	{
		i = 1;
	}
	if (i >= text.len)
	{
		return false;
	}
	uint64_t value = 0;
	for (; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9')
		{
			return false;
		}
		const uint64_t digit = c - '0';
		if (value > (UINT64_MAX - digit) / 10)
		{
			return false;
		}
		value = value * 10 + digit;
	}
	*out = value;
	return true;
}

static bool text_u32(dd_string text, uint32_t* out)
{
	uint64_t magnitude = 0;
	bool negative = false;
	if (!text_number(text, &magnitude, &negative))
	{
		return false;
	}
	if (negative)
	{
		// A minus sign is read as a signed 32-bit number, so the value must fit one.
		if (magnitude > 0x80000000u)
		{
			return false;
		}
		*out = 0u - (uint32_t)magnitude;
		return true;
	}
	if (magnitude > UINT32_MAX)
	{
		return false;
	}
	*out = (uint32_t)magnitude;
	return true;
}

static bool text_u64(dd_string text, uint64_t* out)
{
	uint64_t magnitude = 0;
	bool negative = false;
	if (!text_number(text, &magnitude, &negative))
	{
		return false;
	}
	if (negative && magnitude > 0x8000000000000000u)
	{
		return false;
	}
	*out = negative ? 0 - magnitude : magnitude;
	return true;
}

// The C library writes and reads numbers in the locale's decimal separator, which an application or a library it loads
// may have set to a comma with setlocale(LC_ALL, ""). The settings files hold a point whatever the locale, so the text
// is turned between the two here: the locale's separator, which may be more than a byte long, and '.'.
static dd_string locale_point(void)
{
	const struct lconv* conv = localeconv();
	const char* point = conv != NULL && conv->decimal_point != NULL && conv->decimal_point[0] != 0 ? conv->decimal_point
	                                                                                               : ".";
	return dd_string_cstr(point);
}

// The text in the locale's form as the file's, in place: the separator becomes '.'.
static size_t f64_to_file(char* text, size_t len, dd_string point)
{
	size_t out = 0;
	for (size_t i = 0; i < len;)
	{
		if (point.len != 0 && i + point.len <= len && memcmp(text + i, point.p, point.len) == 0)
		{
			text[out++] = '.';
			i += point.len;
		}
		else
		{
			text[out++] = text[i++];
		}
	}
	text[out] = 0;
	return out;
}

// Reads a number written with '.' whatever the locale: false unless all of text is the number.
static bool f64_parse(dd_string text, double* v)
{
	char local[512];
	const dd_string point = locale_point();
	size_t n = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const char c = (char)text.p[i];
		const size_t add = c == '.' ? point.len : 1;
		if (c == 0 || n + add >= sizeof local)
		{
			return false;
		}
		if (c == '.')
		{
			memcpy(local + n, point.p, point.len);
		}
		else
		{
			local[n] = c;
		}
		n += add;
	}
	if (n == 0)
	{
		return false;
	}
	local[n] = 0;
	char* end = NULL;
	const double parsed = strtod(local, &end);
	if (end == local || *end != 0)
	{
		return false;
	}
	*v = parsed;
	return true;
}

// The shortest text that reads back as v, the form the settings files hold. Zero where it does not fit cap.
static size_t f64_text(double v, char* out, size_t cap)
{
	const dd_string point = locale_point();
	for (int precision = 1; precision <= 17; ++precision)
	{
		const int n = snprintf(out, cap, "%.*g", precision, v);
		if (n <= 0 || (size_t)n >= cap)
		{
			return 0;
		}
		// Read back in the same locale it was written in, before the separator is turned.
		if (precision == 17 || strtod(out, NULL) == v)
		{
			return f64_to_file(out, (size_t)n, point);
		}
	}
	return 0;
}

enum
{
	SYS_U64_TEXT_CAP = 20
};

static size_t u64_text(uint64_t v, uint8_t* out)
{
	uint8_t digits[SYS_U64_TEXT_CAP];
	size_t n = 0;
	do
	{
		digits[n++] = (uint8_t)('0' + v % 10);
		v /= 10;
	} while (v != 0);
	for (size_t i = 0; i < n; ++i)
	{
		out[i] = digits[n - 1 - i];
	}
	return n;
}

// ---- The INI file ----------------------------------------------------------------------------------------------------

// A value as the file holds it: a line break and DLE are written as DLE and a letter, DLE itself as DLE DLE. Written to out
// when out is not null; the length is returned either way.
static size_t escape_value(dd_string value, uint8_t* out)
{
	size_t n = 0;
	for (size_t i = 0; i < value.len; ++i)
	{
		const uint8_t c = value.p[i];
		if (c == '\r' || c == '\n' || c == SYS_SETTINGS_DLE)
		{
			if (out != NULL)
			{
				out[n] = SYS_SETTINGS_DLE;
				out[n + 1] = c == '\r' ? 'r' : c == '\n' ? 'n' : SYS_SETTINGS_DLE;
			}
			n += 2;
		}
		else
		{
			if (out != NULL)
			{
				out[n] = c;
			}
			++n;
		}
	}
	return n;
}

// A value as read from the file, unescaped in place: an escape is never longer than what it stands for.
static size_t unescape_in_place(uint8_t* text, size_t len)
{
	size_t out = 0;
	for (size_t i = 0; i < len; ++i)
	{
		const uint8_t next = i + 1 < len ? text[i + 1] : 0;
		if (text[i] == SYS_SETTINGS_DLE && (next == 'r' || next == 'n' || next == SYS_SETTINGS_DLE))
		{
			text[out++] = next == 'r' ? '\r' : next == 'n' ? '\n' : SYS_SETTINGS_DLE;
			++i;
		}
		else
		{
			text[out++] = text[i];
		}
	}
	return out;
}

// One entry of the file to be written: its key ("section/name") and its text.
typedef struct sys_settings_line
{
	dd_string key;
	dd_string value;
} sys_settings_line;

// Writes the file's text for the lines, which are in key order: out gets it when not null, and the length is returned.
// Sections are written in name order, each followed by a blank line, and their entries in key order.
static size_t build_file(const sys_settings_line* lines, size_t count, uint8_t* out, size_t cap)
{
	size_t n = 0;
	bool have_last = false;
	dd_string last = {NULL, 0};

	for (;;)
	{
		// The next section by name: the smallest one after the last written.
		bool any = false;
		dd_string next = {NULL, 0};
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string section = section_of(lines[i].key);
			if (have_last && compare_text(section, last) <= 0)
			{
				continue;
			}
			if (!any || compare_text(section, next) < 0)
			{
				next = section;
				any = true;
			}
		}
		if (!any)
		{
			break;
		}

		if (out != NULL && n + next.len + 3 <= cap)
		{
			out[n] = '[';
			if (next.len != 0)
			{
				memcpy(out + n + 1, next.p, next.len);
			}
			out[n + 1 + next.len] = ']';
			out[n + 2 + next.len] = '\n';
		}
		n += next.len + 3;

		for (size_t i = 0; i < count; ++i)
		{
			const dd_string section = section_of(lines[i].key);
			if (compare_text(section, next) != 0)
			{
				continue;
			}
			const dd_string name = {lines[i].key.p + section.len + 1, lines[i].key.len - section.len - 1};
			const size_t escaped = escape_value(lines[i].value, NULL);
			if (out != NULL && n + name.len + 1 + escaped + 1 <= cap)
			{
				memcpy(out + n, name.p, name.len);
				out[n + name.len] = '=';
				escape_value(lines[i].value, out + n + name.len + 1);
				out[n + name.len + 1 + escaped] = '\n';
			}
			n += name.len + 1 + escaped + 1;
		}

		if (out != NULL && n < cap)
		{
			out[n] = '\n';
		}
		++n;
		last = next;
		have_last = true;
	}
	return n;
}

// The file's text for the table with pending merged in (replacing its key's value, or added), built in scratch.
static bool file_text(const sys_settings* s, const sys_settings_line* pending, dd_arena* scratch, dd_view_u8* out)
{
	sys_settings_line* lines = (sys_settings_line*)dd_arena_array(scratch, s->count + 1, sizeof *lines, 8);
	size_t count = 0;
	bool inserted = false;
	size_t size;
	uint8_t* text;
	if (lines == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < s->count; ++i)
	{
		const dd_string key = ref_text(s, s->entries[i].key);
		if (pending != NULL && !inserted)
		{
			const int c = compare_text(pending->key, key);
			if (c < 0)
			{
				lines[count++] = *pending;
				inserted = true;
			}
			else if (c == 0)
			{
				lines[count++] = *pending;
				inserted = true;
				continue;
			}
		}
		lines[count].key = key;
		lines[count].value = ref_text(s, s->entries[i].value);
		++count;
	}
	if (pending != NULL && !inserted)
	{
		lines[count++] = *pending;
	}
	size = build_file(lines, count, NULL, 0);
	text = (uint8_t*)dd_arena_alloc_uninit(scratch, size != 0 ? size : 1, 1);
	if (text == NULL)
	{
		return false;
	}
	(void)build_file(lines, count, text, size);
	*out = dd_view_u8_make(text, size);
	return true;
}

// Reads the lines of a file, each "name=value" under the section it follows, over what the store holds except a value set
// since the file was last written. The text is changed in place: a value is unescaped where it lies, which the reading
// never revisits.
static bool load_file(sys_settings* s, uint8_t* text, size_t len)
{
	size_t at = 0;
	dd_string section = {NULL, 0};

	while (at < len)
	{
		size_t end = at;
		while (end < len && text[end] != '\n')
		{
			++end;
		}
		size_t line_end = end;
		while (line_end > at && text[line_end - 1] == '\r')
		{
			--line_end;
		}
		uint8_t* line = text + at;
		const size_t n = line_end - at;
		at = end < len ? end + 1 : end;

		if (n == 0 || line[0] == ';' || line[0] == '#')
		{
			continue;
		}
		if (line[0] == '[' && line[n - 1] == ']' && n >= 2)
		{
			section = (dd_string){line + 1, n - 2};
			continue;
		}

		size_t equals = 0;
		while (equals < n && line[equals] != '=')
		{
			++equals;
		}
		if (equals == n)
		{
			continue;
		}

		uint8_t key_buf[SYS_SETTINGS_KEY_MAX];
		dd_string key;
		if (!make_key(section, (dd_string){line, equals}, key_buf, sizeof key_buf, &key))
		{
			return false;
		}
		const size_t value_len = unescape_in_place(line + equals + 1, n - equals - 1);
		const sys_settings_entry* own = own_entry(s, key);
		if (own != NULL && own->dirty != 0)
		{
			// Set here since the file was last written: this store's value wins over the file's.
			continue;
		}
		if (!entry_store(s, key, SYS_VALUE_TEXT, (dd_view_u8){line + equals + 1, value_len}))
		{
			return false;
		}
	}
	return true;
}

static dd_status load_ini(sys_settings* s, dd_error* error)
{
	dd_arena scratch;
	dd_slice_u8 bytes = {NULL, 0};
	dd_status status;
	if (s->root_created)
	{
		return DD_OK;
	}
	dd_arena_init_growable(&scratch, s->alloc, 64 * 1024);
	status = sys_app_read_file(sys_settings_path(s), SYS_SETTINGS_FILE_LIMIT, &scratch, &bytes, error);
	if (status == DD_OK && !load_file(s, bytes.p, bytes.len))
	{
		status = dd_fail(error, DD_LIMIT, dd_string_cstr("The settings file holds more than this store can keep."));
	}
	dd_arena_free(&scratch);
	return status;
}

// The sibling every writer of a store's file locks: its path with ".lock" added, which is never replaced or deleted, so
// each process that writes the file locks the same one. Zeroed (not locked) where it cannot be opened, or another holder
// keeps it past wait_ms.
static sys_file lock_file(const sys_settings* s, uint32_t wait_ms)
{
	static const char suffix[] = ".lock";
	uint8_t text[SYS_SETTINGS_PATH_MAX + sizeof suffix];
	const dd_string path = sys_settings_path(s);
	const sys_open_mode mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_OR_CREATE, SYS_SHARE_ALL, 0, false};
	sys_file file = {0};
	memcpy(text, path.p, path.len);
	memcpy(text + path.len, suffix, sizeof suffix - 1);
	if (sys_file_open(dd_string_make(text, path.len + sizeof suffix - 1), mode, &file, NULL) != DD_OK)
	{
		return file;
	}
	if (sys_file_lock(&file, true, wait_ms, NULL) != DD_OK)
	{
		sys_file_close(&file);
	}
	return file;
}

// Writes the file: what it holds now, read again under the lock every writer takes, with what is set here over it. So a
// value another process wrote since this store last read the file is kept, and a value set here wins. A writer that keeps
// the lock past the wait is not waited for longer: the value is written without it rather than lost. A file that holds
// more than the store can keep is not written over, which would drop what did not fit, and nor is one that is there but
// cannot be read: the values stay pending. The caller holds io_lock.
static dd_status flush_file(sys_settings* s, dd_error* error)
{
	if (!s->pending)
	{
		return DD_OK;
	}
	sys_file lock = lock_file(s, SYS_SETTINGS_LOCK_WAIT_MS);
	dd_arena scratch;
	dd_slice_u8 bytes = {NULL, 0};
	dd_view_u8 text = {NULL, 0};
	bool merged = true;
	bool built = false;
	dd_status status;
	dd_arena_init_growable(&scratch, s->alloc, 64 * 1024);
	dd_error unread;
	memset(&unread, 0, sizeof unread);
	status = sys_app_read_file(sys_settings_path(s), SYS_SETTINGS_FILE_LIMIT, &scratch, &bytes, &unread);
	if (status != DD_OK && status != DD_NOT_FOUND)
	{
		if (status == DD_TOO_SMALL)
		{
			status = dd_fail(error, DD_LIMIT, dd_string_cstr("The settings file holds more than this store can keep."));
		}
		else
		{
			sys_error_copy(error, &unread);
		}
		dd_arena_free(&scratch);
		sys_file_close(&lock);
		return status;
	}

	sys_mutex_lock_exclusive(s->lock);
	if (status == DD_OK)
	{
		merged = load_file(s, bytes.p, bytes.len);
	}
	if (merged)
	{
		built = file_text(s, NULL, &scratch, &text);
	}
	sys_mutex_unlock_exclusive(s->lock);

	if (!merged)
	{
		status = dd_fail(error, DD_LIMIT, dd_string_cstr("The settings file holds more than this store can keep."));
	}
	else if (!built)
	{
		status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("no scratch for the settings file's text"));
	}
	else
	{
		status = sys_app_write_file_atomic(sys_settings_path(s), text, error);
	}
	if (status == DD_OK)
	{
		sys_mutex_lock_exclusive(s->lock);
		for (size_t i = 0; i < s->count; ++i)
		{
			s->entries[i].dirty = 0;
		}
		s->pending = false;
		sys_mutex_unlock_exclusive(s->lock);
	}
	dd_arena_free(&scratch);
	sys_file_close(&lock);
	return status;
}

// Deletes the stages a writer that stopped part way left beside the file, under the writers' lock, so no stage of a
// write in progress is taken. A lock another process holds is not waited for: the next open sweeps.
static void sweep_stages(const sys_settings* s)
{
	sys_file lock = lock_file(s, 0);
	if (lock.native != 0)
	{
		sys_app_sweep_stages(sys_settings_path(s));
		sys_file_close(&lock);
	}
}

// ---- Openers ---------------------------------------------------------------------------------------------------------

dd_status sys_settings_open_ini(dd_slice_u8 block, const sys_settings_config* config, dd_string path,
                                sys_settings** out, dd_error* error)
{
	sys_settings* s = NULL;
	sys_file_info info;
	dd_error path_error = {0};
	dd_status status;
	if (config == NULL || config->alloc == NULL)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("an INI store needs an allocator for its scratch"));
	}
	status = sys_settings_make(block, config, SYS_SETTINGS_INI, path, &s);
	if (status != DD_OK)
	{
		return status;
	}
	status = sys_path_info(path, &info, &path_error);
	if (status != DD_OK && status != DD_NOT_FOUND)
	{
		if (error != NULL)
		{
			*error = path_error;
		}
		return status;
	}
	s->root_created = status == DD_NOT_FOUND;
	status = load_ini(s, error);
	if (status != DD_OK)
	{
		return status;
	}
	sweep_stages(s);
	*out = s;
	return DD_OK;
}

dd_status sys_settings_open_overlay(dd_slice_u8 block, const sys_settings_config* config, sys_settings* beneath,
                                    sys_settings** out)
{
	sys_settings* s = NULL;
	const dd_status status = sys_settings_make(block, config, SYS_SETTINGS_OVERLAY, dd_string_cstr(""), &s);
	if (status != DD_OK)
	{
		return status;
	}
	s->beneath = beneath;
	s->root_created = beneath == NULL || beneath->root_created;
	*out = s;
	return DD_OK;
}

dd_status sys_settings_open_registry(dd_slice_u8 block, const sys_settings_config* config, dd_string key,
                                     sys_settings** out, dd_error* error)
{
	return sys_settings_open_native(block, config, SYS_SETTINGS_REGISTRY, key, out, error);
}

dd_status sys_settings_open_profile(dd_slice_u8 block, const sys_settings_config* config, dd_string path,
                                    sys_settings** out, dd_error* error)
{
	return sys_settings_open_native(block, config, SYS_SETTINGS_PROFILE, path, out, error);
}

dd_status sys_settings_open_app(dd_slice_u8 block, const sys_settings_config* config, const sys_app* app,
                                sys_settings** out, dd_error* error)
{
	uint8_t folder_text[SYS_SETTINGS_PATH_MAX];
	dd_string folder = {NULL, 0};
	const dd_status status = sys_app_data_folder(app, (dd_slice_u8){folder_text, sizeof folder_text}, &folder, error);
	if (status != DD_OK)
	{
		return status;
	}
	return sys_settings_platform_open(block, config, app, folder, out, error);
}

bool sys_settings_root_created(const sys_settings* settings)
{
	return settings->root_created;
}

// ---- Reading ---------------------------------------------------------------------------------------------------------

static bool is_native(const sys_settings* s)
{
	return s->kind == SYS_SETTINGS_REGISTRY || s->kind == SYS_SETTINGS_PROFILE;
}

static uint32_t load_le32(const uint8_t* p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t load_le64(const uint8_t* p)
{
	return (uint64_t)load_le32(p) | (uint64_t)load_le32(p + 4) << 32;
}

static void store_le32(uint8_t* p, uint32_t v)
{
	for (int i = 0; i < 4; ++i)
	{
		p[i] = (uint8_t)(v >> (8 * i));
	}
}

static void store_le64(uint8_t* p, uint64_t v)
{
	for (int i = 0; i < 8; ++i)
	{
		p[i] = (uint8_t)(v >> (8 * i));
	}
}

static const uint8_t* entry_data(const sys_settings* layer, const sys_settings_entry* e)
{
	return layer->arena + e->value.off;
}

// A number an entry holds: a typed value of its width, or text, as an INI file holds every number.
static bool entry_u32(const sys_settings* layer, const sys_settings_entry* e, uint32_t* v)
{
	if (e->kind == SYS_VALUE_U32 && e->value.len == 4)
	{
		*v = load_le32(entry_data(layer, e));
		return true;
	}
	return e->kind == SYS_VALUE_TEXT && text_u32(ld_string_make(entry_data(layer, e), e->value.len), v);
}

static bool entry_u64(const sys_settings* layer, const sys_settings_entry* e, uint64_t* v)
{
	if (e->kind == SYS_VALUE_U64 && e->value.len == 8)
	{
		*v = load_le64(entry_data(layer, e));
		return true;
	}
	return e->kind == SYS_VALUE_TEXT && text_u64(ld_string_make(entry_data(layer, e), e->value.len), v);
}

// A number a store holds. A store answers from its own value first, and only where it holds none reads beneath it. Each
// layer is locked shared while it is inspected. A native store answers alone.
static bool get_number(const sys_settings* s, dd_string section, dd_string name, bool wide, uint64_t* v)
{
	uint8_t key_buf[SYS_SETTINGS_KEY_MAX];
	dd_string key;
	if (!make_key(section, name, key_buf, sizeof key_buf, &key))
	{
		return false;
	}

	for (const sys_settings* layer = s; layer != NULL; layer = layer->beneath)
	{
		sys_mutex_lock_shared(layer->lock);
		if (is_native(layer))
		{
			uint8_t bytes[8];
			size_t len = 0;
			const sys_settings_type type = wide ? SYS_SETTINGS_TYPE_U64 : SYS_SETTINGS_TYPE_U32;
			const dd_status st = sys_settings_native_get(layer, section, name, type, (dd_slice_u8){bytes, sizeof bytes},
			                                             &len);
			sys_mutex_unlock_shared(layer->lock);
			if (st != DD_OK)
			{
				return false;
			}
			*v = wide ? load_le64(bytes) : load_le32(bytes);
			return true;
		}
		const sys_settings_entry* e = own_entry(layer, key);
		if (e == NULL)
		{
			sys_mutex_unlock_shared(layer->lock);
			continue;
		}
		bool ok;
		if (wide)
		{
			ok = entry_u64(layer, e, v);
		}
		else
		{
			uint32_t narrow = 0;
			ok = entry_u32(layer, e, &narrow);
			if (ok)
			{
				*v = narrow;
			}
		}
		sys_mutex_unlock_shared(layer->lock);
		return ok;
	}
	return false;
}

// The value of a kind a store holds for a key. A native store reads by type and answers alone. A file or overlay answers
// from its own entry; where it holds none it reads beneath, locking each layer shared in turn. *needed is set to the size
// the value takes, so a caller can ask again with room. DD_NOT_FOUND when no store holds the value as the kind;
// DD_TOO_SMALL when storage cannot hold it.
static dd_status get_value(const sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                           sys_settings_value kind, dd_slice_u8 storage, dd_view_u8* value, size_t* needed)
{
	uint8_t key_buf[SYS_SETTINGS_KEY_MAX];
	dd_string key;
	if (!make_key(section, name, key_buf, sizeof key_buf, &key))
	{
		return DD_NOT_FOUND;
	}

	for (const sys_settings* layer = s; layer != NULL; layer = layer->beneath)
	{
		sys_mutex_lock_shared(layer->lock);
		if (is_native(layer))
		{
			size_t len = 0;
			const dd_status status = sys_settings_native_get(layer, section, name, type, storage, &len);
			sys_mutex_unlock_shared(layer->lock);
			if (needed != NULL)
			{
				*needed = len;
			}
			if (status == DD_TOO_SMALL)
			{
				return DD_TOO_SMALL;
			}
			if (status != DD_OK)
			{
				return DD_NOT_FOUND;
			}
			*value = (dd_view_u8){storage.p, len};
			return DD_OK;
		}
		const sys_settings_entry* e = own_entry(layer, key);
		if (e == NULL)
		{
			sys_mutex_unlock_shared(layer->lock);
			continue;
		}
		if (e->kind != (uint32_t)kind)
		{
			sys_mutex_unlock_shared(layer->lock);
			return DD_NOT_FOUND;
		}
		if (needed != NULL)
		{
			*needed = e->value.len;
		}
		if (e->value.len > storage.len)
		{
			sys_mutex_unlock_shared(layer->lock);
			return DD_TOO_SMALL;
		}
		if (e->value.len != 0)
		{
			memcpy(storage.p, entry_data(layer, e), e->value.len);
		}
		*value = (dd_view_u8){storage.p, e->value.len};
		sys_mutex_unlock_shared(layer->lock);
		return DD_OK;
	}
	return DD_NOT_FOUND;
}

bool sys_settings_get_bool(const sys_settings* settings, dd_string section, dd_string name, bool* value)
{
	uint64_t v = 0;
	const bool ok = get_number(settings, section, name, false, &v);
	if (ok)
	{
		*value = v != 0;
	}
	return ok;
}

bool sys_settings_get_u32(const sys_settings* settings, dd_string section, dd_string name, uint32_t* value)
{
	uint64_t v = 0;
	const bool ok = get_number(settings, section, name, false, &v);
	if (ok)
	{
		*value = (uint32_t)v;
	}
	return ok;
}

bool sys_settings_get_i32(const sys_settings* settings, dd_string section, dd_string name, int32_t* value)
{
	uint32_t v = 0;
	if (!sys_settings_get_u32(settings, section, name, &v))
	{
		return false;
	}
	*value = (int32_t)v;
	return true;
}

bool sys_settings_get_u64(const sys_settings* settings, dd_string section, dd_string name, uint64_t* value)
{
	return get_number(settings, section, name, true, value);
}

bool sys_settings_get_i64(const sys_settings* settings, dd_string section, dd_string name, int64_t* value)
{
	uint64_t v = 0;
	if (!sys_settings_get_u64(settings, section, name, &v))
	{
		return false;
	}
	*value = (int64_t)v;
	return true;
}

bool sys_settings_get_f64(const sys_settings* settings, dd_string section, dd_string name, double* value)
{
	uint8_t text[512];
	dd_view_u8 out = {NULL, 0};
	const dd_status status = get_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT,
	                                   (dd_slice_u8){text, sizeof text - 1}, &out, NULL);
	if (status != DD_OK || out.len == 0)
	{
		return false;
	}
	return f64_parse(dd_string_make(text, out.len), value);
}

dd_status sys_settings_get_text(const sys_settings* settings, dd_string section, dd_string name, dd_slice_u8 storage,
                                dd_string* value, size_t* needed)
{
	dd_view_u8 out = {NULL, 0};
	const dd_status status = get_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT, storage, &out,
	                                   needed);
	if (status == DD_OK)
	{
		*value = dd_string_of_bytes(out);
	}
	return status;
}

dd_status sys_settings_get_bytes(const sys_settings* settings, dd_string section, dd_string name, dd_slice_u8 storage,
                                 dd_view_u8* value, size_t* needed)
{
	uint8_t key_buf[SYS_SETTINGS_KEY_MAX];
	dd_string key;
	if (!make_key(section, name, key_buf, sizeof key_buf, &key))
	{
		return DD_NOT_FOUND;
	}

	for (const sys_settings* layer = settings; layer != NULL; layer = layer->beneath)
	{
		sys_mutex_lock_shared(layer->lock);
		if (is_native(layer))
		{
			size_t len = 0;
			const dd_status status = sys_settings_native_get(layer, section, name, SYS_SETTINGS_TYPE_BYTES, storage,
			                                                 &len);
			sys_mutex_unlock_shared(layer->lock);
			if (needed != NULL)
			{
				*needed = len;
			}
			if (status == DD_TOO_SMALL)
			{
				return DD_TOO_SMALL;
			}
			if (status != DD_OK)
			{
				return DD_NOT_FOUND;
			}
			*value = (dd_view_u8){storage.p, len};
			return DD_OK;
		}
		const sys_settings_entry* e = own_entry(layer, key);
		if (e == NULL)
		{
			sys_mutex_unlock_shared(layer->lock);
			continue;
		}
		if (layer->typed)
		{
			if (e->kind != SYS_VALUE_BYTES)
			{
				sys_mutex_unlock_shared(layer->lock);
				return DD_NOT_FOUND;
			}
			if (needed != NULL)
			{
				*needed = e->value.len;
			}
			if (e->value.len > storage.len)
			{
				sys_mutex_unlock_shared(layer->lock);
				return DD_TOO_SMALL;
			}
			if (e->value.len != 0)
			{
				memcpy(storage.p, entry_data(layer, e), e->value.len);
			}
			*value = (dd_view_u8){storage.p, e->value.len};
			sys_mutex_unlock_shared(layer->lock);
			return DD_OK;
		}
		// An INI layer (top-level or beneath an overlay) keeps bytes as base64 text.
		if (e->kind != SYS_VALUE_TEXT)
		{
			sys_mutex_unlock_shared(layer->lock);
			return DD_NOT_FOUND;
		}
		const dd_string text = dd_string_make(entry_data(layer, e), e->value.len);
		const size_t need = base64_decode(text, NULL, 0, true);
		if (needed != NULL)
		{
			*needed = need;
		}
		if (need > storage.len)
		{
			sys_mutex_unlock_shared(layer->lock);
			return DD_TOO_SMALL;
		}
		(void)base64_decode(text, storage.p, storage.len, false);
		*value = dd_view_u8_make(storage.p, need);
		sys_mutex_unlock_shared(layer->lock);
		return DD_OK;
	}
	return DD_NOT_FOUND;
}

dd_status sys_settings_get_list(const sys_settings* settings, dd_string section, dd_string name, dd_arena* arena,
                                dd_view_string* value)
{
	dd_view_u8 text = {NULL, 0};
	size_t need = 0;
	dd_status status = get_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT,
	                             (dd_slice_u8){NULL, 0}, &text, &need);
	for (int attempt = 0; status == DD_TOO_SMALL && attempt < 4; ++attempt)
	{
		// The text is copied into the arena first, so the list's strings can refer to it.
		uint8_t* copy = dd_arena_alloc_uninit(arena, need != 0 ? need : 1, 1);
		if (copy == NULL)
		{
			return DD_NO_MEMORY;
		}
		status = get_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT, (dd_slice_u8){copy, need},
		                   &text, &need);
	}
	if (status != DD_OK)
	{
		return status;
	}

	size_t count = 0;
	size_t bytes = 0;
	const dd_string body = ld_string_make(text.p, text.len);
	if (!list_parse(body, &count, &bytes, (dd_slice_string){NULL, 0}, dd_slice_u8_make(NULL, 0)))
	{
		return DD_INVALID_ARGUMENT;
	}
	dd_string* items = dd_arena_array(arena, count != 0 ? count : 1, sizeof(dd_string), 8);
	uint8_t* strings = dd_arena_alloc_uninit(arena, bytes != 0 ? bytes : 1, 1);
	if (items == NULL || strings == NULL)
	{
		return DD_NO_MEMORY;
	}
	(void)list_parse(body, &count, &bytes, (dd_slice_string){items, count}, dd_slice_u8_make(strings, bytes));
	*value = (dd_view_string){items, count};
	return DD_OK;
}

// ---- Writing ---------------------------------------------------------------------------------------------------------

// Whether a file's store already holds value under key, as its text.
static bool holds_text(const sys_settings* s, dd_string key, dd_view_u8 value)
{
	const sys_settings_entry* e = own_entry(s, key);
	return e != NULL && e->kind == SYS_VALUE_TEXT && e->value.len == value.len &&
	       (value.len == 0 || memcmp(s->arena + e->value.off, value.p, value.len) == 0);
}

// Stores one value under section and name: a native store by type, an overlay typed, and a file as its text, which is
// written to the file at once unless a batch is open (sys_settings_begin), or now asks for it even then. A value that does
// not fit is not stored, and the file is left as it was; one stored that could not be written is false, and stays to be
// written with the next, which may set the same value again. For file-backed stores, io_lock serialises writers while s->lock is only held to change the
// table, never across disk I/O.
static bool set_value(sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                      sys_settings_value kind, dd_view_u8 value, bool now)
{
	uint8_t key_buf[SYS_SETTINGS_KEY_MAX];
	dd_string key;
	if (!make_key(section, name, key_buf, sizeof key_buf, &key))
	{
		return false;
	}

	if (is_native(s))
	{
		sys_mutex_lock_exclusive(s->io_lock);
		const bool ok = sys_settings_native_set(s, section, name, type, value);
		sys_mutex_unlock_exclusive(s->io_lock);
		return ok;
	}
	if (s->typed)
	{
		sys_mutex_lock_exclusive(s->lock);
		const bool ok = has_room(s, key, value.len) && entry_store(s, key, kind, value);
		sys_mutex_unlock_exclusive(s->lock);
		return ok;
	}

	sys_mutex_lock_exclusive(s->io_lock);
	bool ok = true;
	sys_mutex_lock_exclusive(s->lock);
	// A value the store already holds is not written again, so the file is not restaged and replaced for nothing.
	if (!holds_text(s, key, value))
	{
		ok = s->alloc != NULL && has_room(s, key, value.len) && entry_store(s, key, SYS_VALUE_TEXT, value);
		if (ok)
		{
			bool found = false;
			const size_t at = search(s, key, &found);
			s->entries[at].dirty = 1;
			s->pending = true;
		}
	}
	sys_mutex_unlock_exclusive(s->lock);
	if (ok && (s->batch == 0 || now))
	{
		ok = flush_file(s, NULL) == DD_OK;
	}
	sys_mutex_unlock_exclusive(s->io_lock);
	return ok;
}

void sys_settings_begin(sys_settings* settings)
{
	sys_mutex_lock_exclusive(settings->io_lock);
	++settings->batch;
	sys_mutex_unlock_exclusive(settings->io_lock);
}

dd_status sys_settings_commit(sys_settings* settings, dd_error* error)
{
	dd_status status = DD_OK;
	sys_mutex_lock_exclusive(settings->io_lock);
	LD_CHECK(settings->batch != 0);
	--settings->batch;
	if (settings->batch == 0 && !is_native(settings) && !settings->typed)
	{
		status = flush_file(settings, error);
	}
	sys_mutex_unlock_exclusive(settings->io_lock);
	return status;
}

static bool set_u32(sys_settings* settings, dd_string section, dd_string name, uint32_t value, bool now)
{
	uint8_t bytes[4];
	uint8_t text[SYS_U64_TEXT_CAP];
	store_le32(bytes, value);
	const size_t n = u64_text(value, text);
	if (is_native(settings) || settings->typed)
	{
		return set_value(settings, section, name, SYS_SETTINGS_TYPE_U32, SYS_VALUE_U32, dd_view_of(bytes, sizeof bytes),
		                 now);
	}
	return set_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT, dd_view_u8_make(text, n), now);
}

bool sys_settings_set_u32(sys_settings* settings, dd_string section, dd_string name, uint32_t value)
{
	return set_u32(settings, section, name, value, false);
}

bool sys_settings_set_bool(sys_settings* settings, dd_string section, dd_string name, bool value)
{
	return sys_settings_set_u32(settings, section, name, value ? 1u : 0u);
}

bool sys_settings_set_i32(sys_settings* settings, dd_string section, dd_string name, int32_t value)
{
	return sys_settings_set_u32(settings, section, name, (uint32_t)value);
}

bool sys_settings_set_u64(sys_settings* settings, dd_string section, dd_string name, uint64_t value)
{
	uint8_t bytes[8];
	uint8_t text[SYS_U64_TEXT_CAP];
	store_le64(bytes, value);
	const size_t n = u64_text(value, text);
	if (is_native(settings) || settings->typed)
	{
		return set_value(settings, section, name, SYS_SETTINGS_TYPE_U64, SYS_VALUE_U64, dd_view_of(bytes, sizeof bytes),
		                 false);
	}
	return set_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT, dd_view_u8_make(text, n), false);
}

bool sys_settings_set_i64(sys_settings* settings, dd_string section, dd_string name, int64_t value)
{
	return sys_settings_set_u64(settings, section, name, (uint64_t)value);
}

bool sys_settings_set_f64(sys_settings* settings, dd_string section, dd_string name, double value)
{
	char text[64];
	const size_t n = f64_text(value, text, sizeof text);
	if (n == 0)
	{
		return false;
	}
	return sys_settings_set_text(settings, section, name, (dd_string){(const uint8_t*)text, n});
}

bool sys_settings_set_text(sys_settings* settings, dd_string section, dd_string name, dd_string value)
{
	return set_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT,
	                 dd_view_u8_make(value.p, value.len), false);
}

// Scratch for a value's text: from the store's allocator where it has one, else within buffer alone.
static void value_scratch(const sys_settings* s, dd_arena* arena, dd_slice_u8 buffer)
{
	if (s->alloc != NULL)
	{
		dd_arena_init_growable(arena, s->alloc, 4096);
	}
	else
	{
		dd_arena_init(arena, buffer);
	}
}

bool sys_settings_set_bytes(sys_settings* settings, dd_string section, dd_string name, dd_view_u8 value)
{
	uint8_t buffer[2048];
	dd_arena scratch;
	bool ok = false;
	if (is_native(settings) || settings->typed)
	{
		return set_value(settings, section, name, SYS_SETTINGS_TYPE_BYTES, SYS_VALUE_BYTES, value, false);
	}
	// A file keeps bytes as base64 text, encoded in scratch that is given back before the call returns; no bytes are no
	// text, which needs no scratch.
	const size_t n = base64_encoded_size(value.len);
	if (n == 0)
	{
		return set_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT, dd_view_u8_make(NULL, 0),
		                 false);
	}
	value_scratch(settings, &scratch, dd_slice_of(buffer, sizeof buffer));
	uint8_t* text = (uint8_t*)dd_arena_alloc_uninit(&scratch, n, 1);
	if (text != NULL)
	{
		base64_encode(value.p, value.len, text);
		ok = set_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT, dd_view_u8_make(text, n),
		               false);
	}
	dd_arena_free(&scratch);
	return ok;
}

bool sys_settings_set_list(sys_settings* settings, dd_string section, dd_string name, dd_view_string value)
{
	uint8_t buffer[2048];
	dd_arena scratch;
	bool overflow = false;
	size_t n;
	uint8_t* text;
	bool ok = false;
	value_scratch(settings, &scratch, dd_slice_of(buffer, sizeof buffer));
	n = list_text(value, NULL, 0, &overflow);
	text = (uint8_t*)dd_arena_alloc_uninit(&scratch, n != 0 ? n : 1, 1);
	if (text != NULL)
	{
		(void)list_text(value, text, n, &overflow);
		ok = set_value(settings, section, name, SYS_SETTINGS_TYPE_TEXT, SYS_VALUE_TEXT, dd_view_u8_make(text, n),
		               false);
	}
	dd_arena_free(&scratch);
	return ok;
}

// ---- Crash guards ----------------------------------------------------------------------------------------------------

static const char* guard_name(sys_crash_guard guard)
{
	return guard == SYS_GUARD_GPU_RENDER ? "gpu_render_active" : "hw_decode_active";
}

static uint32_t guard_failed_state[2];
static uint32_t guard_suppressed_state[2];

bool sys_guard_set(sys_settings* settings, sys_crash_guard guard, bool active)
{
	// The guard must reach the disk before the work it guards starts, so it is written even inside a batch.
	return set_u32(settings, dd_string_cstr("crash"), dd_string_cstr(guard_name(guard)), active ? 1u : 0u, true);
}

bool sys_guard_read(const sys_settings* settings, sys_crash_guard guard)
{
	bool active = false;
	return sys_settings_get_bool(settings, dd_string_cstr("crash"), dd_string_cstr(guard_name(guard)), &active) &&
	       active;
}

void sys_guard_fail(sys_crash_guard guard)
{
	sys_atomic_store_u32(&guard_failed_state[guard], 1);
}

bool sys_guard_failed(sys_crash_guard guard)
{
	return sys_atomic_load_u32(&guard_failed_state[guard]) != 0;
}

void sys_guard_suppress(sys_crash_guard guard, bool suppress)
{
	sys_atomic_store_u32(&guard_suppressed_state[guard], suppress ? 1u : 0u);
}

bool sys_guard_suppressed(sys_crash_guard guard)
{
	return sys_atomic_load_u32(&guard_suppressed_state[guard]) != 0;
}
