// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the JSON writer over the storage a caller gives it: where each comma, colon and bracket goes, the escapes of
// text, and the literals. It follows RapidJSON's Writer. The numbers are
// spelled by txt_json_dtoa.c.

#include "libdesktop/text/json_write.h"
#include "libdesktop/text/number.h"

#include "txt_internal.h"

#include <math.h>

/* The most bytes a finite double is spelled in: RapidJSON's buffer for it. */
enum
{
	TXT_JSON_DOUBLE_BYTES = 25,
};

/* What a byte is written as after a backslash, or 0 for a byte written as it is: RapidJSON's table, row by row. */
// clang-format off
static const uint8_t txt_json_escapes[256] = {
	'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'b', 't', 'n', 'u', 'f', 'r', 'u', 'u', /* 00 */
	'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', 'u', /* 10 */
	  0,   0, '"',   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* 20 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* 30 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* 40 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,'\\',   0,   0,   0, /* 50 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* 60 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* 70 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* 80 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* 90 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* A0 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* B0 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* C0 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* D0 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* E0 */
	  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0, /* F0 */
};
// clang-format on

static const uint8_t txt_json_hex_digits[16] = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};

/* Writes bytes into the storage, counting them whether or not they fit. */
static void txt_json_put(txt_json_writer* w, const dd_view_u8 bytes)
{
	dd_write_bytes(&w->document, bytes);
	w->length += bytes.len;
}

static void txt_json_put_byte(txt_json_writer* w, const uint8_t byte)
{
	txt_json_put(w, ld_view_u8_make(&byte, 1));
}

static void txt_json_put_cstr(txt_json_writer* w, const char* text)
{
	txt_json_put(w, dd_string_bytes(dd_string_cstr(text)));
}

/* Past the nesting limit nothing more is placed or written: the document cannot be whole, so only the open levels are
   still counted, which keeps a caller's ends checked. */
static bool txt_json_stopped(const txt_json_writer* w)
{
	return w->fault == DD_LIMIT;
}

/* Places a key or a value in the innermost level, with the comma or colon before it, as RapidJSON's Prefix does. */
static void txt_json_place(txt_json_writer* w, const bool key)
{
	if (w->depth == 0)
	{
		LD_CHECK(!key);
		LD_CHECK(!w->has_root);
		w->has_root = true;
		return;
	}
	LD_CHECK(w->depth <= TXT_JSON_WRITER_MAX_DEPTH);
	txt_json_level* level = &w->levels[w->depth - 1];
	if (level->in_array)
	{
		LD_CHECK(!key);
		if (level->values != 0)
		{
			txt_json_put_byte(w, ',');
		}
	}
	else if (level->values % 2 == 0)
	{
		LD_CHECK(key);
		if (level->values != 0)
		{
			txt_json_put_byte(w, ',');
		}
	}
	else
	{
		LD_CHECK(!key);
		txt_json_put_byte(w, ':');
	}
	++level->values;
}

/* Places the next value. Answers false, with nothing placed, once the document has stopped. */
static bool txt_json_begin_value(txt_json_writer* w)
{
	if (txt_json_stopped(w))
	{
		return false;
	}
	txt_json_place(w, false);
	return true;
}

static void txt_json_open(txt_json_writer* w, const bool in_array)
{
	if (txt_json_stopped(w))
	{
		++w->depth;
		return;
	}
	txt_json_place(w, false);
	if (w->depth == TXT_JSON_WRITER_MAX_DEPTH)
	{
		w->fault = DD_LIMIT;
		++w->depth;
		return;
	}
	txt_json_level* level = &w->levels[w->depth];
	level->values = 0;
	level->in_array = in_array;
	++w->depth;
	txt_json_put_byte(w, in_array ? '[' : '{');
}

static void txt_json_close(txt_json_writer* w, const bool in_array)
{
	LD_CHECK(w->depth > 0);
	if (!txt_json_stopped(w))
	{
		const txt_json_level* level = &w->levels[w->depth - 1];
		LD_CHECK(level->in_array == in_array);
		LD_CHECK(in_array || level->values % 2 == 0);
		txt_json_put_byte(w, in_array ? ']' : '}');
	}
	--w->depth;
}

/* A string quoted, with each byte the table escapes written as its escape and every run of other bytes copied whole. */
static void txt_json_put_string(txt_json_writer* w, const dd_string text)
{
	const dd_view_u8 bytes = dd_string_bytes(text);
	txt_json_put_byte(w, '"');
	size_t plain = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t escape = txt_json_escapes[text.p[i]];
		if (escape == 0)
		{
			continue;
		}
		txt_json_put(w, ld_view_u8_sub(bytes, plain, i - plain));
		txt_json_put_byte(w, '\\');
		txt_json_put_byte(w, escape);
		if (escape == 'u')
		{
			txt_json_put_byte(w, '0');
			txt_json_put_byte(w, '0');
			txt_json_put_byte(w, txt_json_hex_digits[text.p[i] >> 4]);
			txt_json_put_byte(w, txt_json_hex_digits[text.p[i] & 0xF]);
		}
		plain = i + 1;
	}
	txt_json_put(w, ld_view_u8_sub(bytes, plain, text.len - plain));
	txt_json_put_byte(w, '"');
}

void txt_json_writer_init(txt_json_writer* w, const dd_slice_u8 storage)
{
	*w = (txt_json_writer){.document = dd_writer_make(storage)};
}

void txt_json_writer_object(txt_json_writer* w)
{
	txt_json_open(w, false);
}

void txt_json_writer_end_object(txt_json_writer* w)
{
	txt_json_close(w, false);
}

void txt_json_writer_array(txt_json_writer* w)
{
	txt_json_open(w, true);
}

void txt_json_writer_end_array(txt_json_writer* w)
{
	txt_json_close(w, true);
}

void txt_json_writer_key(txt_json_writer* w, const dd_string key)
{
	if (txt_json_stopped(w))
	{
		return;
	}
	txt_json_place(w, true);
	txt_json_put_string(w, key);
}

void txt_json_writer_text(txt_json_writer* w, const dd_string value)
{
	if (txt_json_begin_value(w))
	{
		txt_json_put_string(w, value);
	}
}

void txt_json_writer_number(txt_json_writer* w, const double value)
{
	if (!txt_json_begin_value(w))
	{
		return;
	}
	if (!isfinite(value))
	{
		txt_json_put_cstr(w, "null");
		return;
	}
	uint8_t spelling[TXT_JSON_DOUBLE_BYTES];
	const dd_slice_u8 out = dd_slice_of(spelling, sizeof spelling);
	const size_t n = txt_json_format_double(value, out);
	txt_json_put(w, ld_view_u8_sub(ld_slice_u8_view(out), 0, n));
}

void txt_json_writer_integer(txt_json_writer* w, const int64_t value)
{
	if (!txt_json_begin_value(w))
	{
		return;
	}
	uint8_t digits[TXT_NUMBER_INTEGER_TEXT_MAX];
	dd_string text;
	const dd_status status = txt_number_int64_text(value, dd_slice_of(digits, sizeof digits), &text);
	LD_CHECK(status == DD_OK);
	txt_json_put(w, ld_view_u8_make(text.p, text.len));
}

void txt_json_writer_boolean(txt_json_writer* w, const bool value)
{
	if (txt_json_begin_value(w))
	{
		txt_json_put_cstr(w, value ? "true" : "false");
	}
}

void txt_json_writer_null(txt_json_writer* w)
{
	if (txt_json_begin_value(w))
	{
		txt_json_put_cstr(w, "null");
	}
}

void txt_json_writer_raw(txt_json_writer* w, const dd_string json)
{
	if (!txt_json_begin_value(w))
	{
		return;
	}
	/* RapidJSON asserts here. Raw JSON often comes from outside the program, so a NUL is refused as malformed input. */
	for (size_t i = 0; i < json.len; ++i)
	{
		if (json.p[i] == 0)
		{
			w->fault = DD_INVALID_ARGUMENT;
			return;
		}
	}
	txt_json_put(w, dd_string_bytes(json));
}

void txt_json_writer_member_text(txt_json_writer* w, const dd_string key, const dd_string value)
{
	txt_json_writer_key(w, key);
	txt_json_writer_text(w, value);
}

void txt_json_writer_member_number(txt_json_writer* w, const dd_string key, const double value)
{
	txt_json_writer_key(w, key);
	txt_json_writer_number(w, value);
}

void txt_json_writer_member_integer(txt_json_writer* w, const dd_string key, const int64_t value)
{
	txt_json_writer_key(w, key);
	txt_json_writer_integer(w, value);
}

void txt_json_writer_member_boolean(txt_json_writer* w, const dd_string key, const bool value)
{
	txt_json_writer_key(w, key);
	txt_json_writer_boolean(w, value);
}

size_t txt_json_writer_length(const txt_json_writer* w)
{
	return w->length;
}

dd_status txt_json_writer_finish(const txt_json_writer* w, dd_string* text)
{
	LD_CHECK(w->depth == 0);
	*text = ld_string_make(w->document.out.p, w->document.pos);
	if (w->fault != DD_OK)
	{
		return w->fault;
	}
	return w->document.failed ? DD_TOO_SMALL : DD_OK;
}
