// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the JSON writer's suite: the bytes RapidJSON's Writer writes, spelled out by hand - escapes, members, raw
// JSON, integers, the doubles whose spelling is plain - and, for doubles whose shortest spelling only Grisu2 knows, the
// answers an earlier implementation's writer gave in golden/text_json_write.txt; then the writer's own rules: the
// storage it fills, the nesting it refuses, and the raw JSON it will not copy.

#include "text_tests.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static uint8_t jw_storage[1 << 16];
static uint8_t jw_expected[1 << 16];

typedef void jw_fn(txt_json_writer* w, const void* ctx);

/* What the writer answered: the status finish gave, the bytes it held - a view of jw_storage, good until the next
   write - and the length the document takes. */
typedef struct jw_result
{
	dd_status status;
	dd_string text;
	size_t length;
} jw_result;

static jw_result jw_write(jw_fn* fn, const void* ctx, const size_t capacity)
{
	static txt_json_writer w;
	txt_json_writer_init(&w, dd_slice_u8_make(jw_storage, capacity));
	fn(&w, ctx);
	jw_result r;
	r.text = dd_string_make(NULL, 0);
	r.status = txt_json_writer_finish(&w, &r.text);
	r.length = txt_json_writer_length(&w);
	return r;
}

static void jw_expect_document(dd_test* t, jw_fn* fn, const void* ctx, const dd_string expected)
{
	const jw_result r = jw_write(fn, ctx, sizeof jw_storage);
	DD_EXPECT_OK(t, r.status);
	DD_EXPECT_BYTES(t, dd_string_bytes(expected), dd_string_bytes(r.text));
	DD_EXPECT_EQ_U64(t, expected.len, r.length);
}

/* ---- Values, each in an array ------------------------------------------------------------------------------- */

typedef enum jw_kind
{
	JW_TEXT,
	JW_NUMBER,
	JW_INTEGER,
	JW_BOOLEAN,
	JW_NULL
} jw_kind;

typedef struct jw_value
{
	jw_kind kind;
	dd_string text;
	double number;
	int64_t integer;
	bool boolean;
} jw_value;

static void jw_write_value(txt_json_writer* w, const void* ctx)
{
	const jw_value* v = (const jw_value*)ctx;
	txt_json_writer_array(w);
	switch (v->kind)
	{
	case JW_TEXT: txt_json_writer_text(w, v->text); break;
	case JW_NUMBER: txt_json_writer_number(w, v->number); break;
	case JW_INTEGER: txt_json_writer_integer(w, v->integer); break;
	case JW_BOOLEAN: txt_json_writer_boolean(w, v->boolean); break;
	case JW_NULL: txt_json_writer_null(w); break;
	}
	txt_json_writer_end_array(w);
}

/* The value in an array, spelled. */
static void jw_expect_value(dd_test* t, const jw_value* v, const dd_string spelled)
{
	txt_str_out want = txt_str_out_make(dd_slice_u8_make(jw_expected, sizeof jw_expected));
	txt_str_out_byte(&want, '[');
	txt_str_out_add(&want, spelled);
	txt_str_out_byte(&want, ']');
	jw_expect_document(t, jw_write_value, v, txt_str_out_text(&want));
}

static void jw_expect_text(dd_test* t, const dd_string value, const dd_string spelled)
{
	const jw_value v = {JW_TEXT, value, 0.0, 0, false};
	jw_expect_value(t, &v, spelled);
}

static void jw_expect_number(dd_test* t, const double value, const char* spelled)
{
	const jw_value v = {JW_NUMBER, dd_string_make(NULL, 0), value, 0, false};
	jw_expect_value(t, &v, dd_string_cstr(spelled));
}

static void jw_expect_integer(dd_test* t, const int64_t value)
{
	char spelled[24];
	(void)snprintf(spelled, sizeof spelled, "%" PRId64, value);
	const jw_value v = {JW_INTEGER, dd_string_make(NULL, 0), 0.0, value, false};
	jw_expect_value(t, &v, dd_string_cstr(spelled));
}

/* A string as RapidJSON's Writer escapes it, between quotes: the quote and the backslash, \b \f \n \r \t, \u00XX in
   upper-case hex for every other control character, and every other byte as it is. */
static dd_string jw_escaped(const dd_string value, const dd_slice_u8 storage)
{
	static const char hex[] = "0123456789ABCDEF";
	txt_str_out out = txt_str_out_make(storage);
	txt_str_out_byte(&out, '"');
	for (size_t i = 0; i < value.len; ++i)
	{
		const uint8_t b = value.p[i];
		const char* const shorts = "\b\f\n\r\t";
		const char* const letters = "bfnrt";
		const char* found = b != 0 ? strchr(shorts, b) : NULL;
		if (b == '"' || b == '\\')
		{
			txt_str_out_byte(&out, '\\');
			txt_str_out_byte(&out, b);
		}
		else if (found != NULL)
		{
			txt_str_out_byte(&out, '\\');
			txt_str_out_byte(&out, (uint8_t)letters[found - shorts]);
		}
		else if (b < 0x20)
		{
			txt_str_out_add(&out, (dd_string)DD_STR("\\u00"));
			txt_str_out_byte(&out, (uint8_t)hex[b >> 4]);
			txt_str_out_byte(&out, (uint8_t)hex[b & 0x0F]);
		}
		else
		{
			txt_str_out_byte(&out, b);
		}
	}
	txt_str_out_byte(&out, '"');
	return txt_str_out_text(&out);
}

static void jw_expect_escaped(dd_test* t, const dd_string value)
{
	static uint8_t spelled[1 << 15];
	jw_expect_text(t, value, jw_escaped(value, dd_slice_u8_make(spelled, sizeof spelled)));
}

static void control_characters_are_escaped(dd_test* t)
{
	for (uint8_t c = 0; c < 0x20; ++c)
	{
		jw_expect_escaped(t, dd_string_make(&c, 1));
	}
	jw_expect_text(t, dd_string_cstr("\b"), dd_string_cstr("\"\\b\""));
	jw_expect_text(t, dd_string_cstr("\t"), dd_string_cstr("\"\\t\""));
	jw_expect_text(t, dd_string_cstr("\n"), dd_string_cstr("\"\\n\""));
	jw_expect_text(t, dd_string_cstr("\f"), dd_string_cstr("\"\\f\""));
	jw_expect_text(t, dd_string_cstr("\r"), dd_string_cstr("\"\\r\""));
	jw_expect_text(t, (dd_string)DD_STR("\0"), dd_string_cstr("\"\\u0000\""));
	jw_expect_text(t, dd_string_cstr("\x1F"), dd_string_cstr("\"\\u001F\""));
	jw_expect_text(t, dd_string_cstr("\x1B"), dd_string_cstr("\"\\u001B\""));
}

static void the_quote_and_backslash_are_escaped_and_the_slash_and_del_are_not(dd_test* t)
{
	jw_expect_text(t, dd_string_cstr("\""), dd_string_cstr("\"\\\"\""));
	jw_expect_text(t, dd_string_cstr("\\"), dd_string_cstr("\"\\\\\""));
	jw_expect_text(t, dd_string_cstr("/"), dd_string_cstr("\"/\""));
	jw_expect_text(t, dd_string_cstr("\x7F"), dd_string_cstr("\"\x7F\""));
	jw_expect_text(t, dd_string_cstr("\"\\/\x7F"), dd_string_cstr("\"\\\"\\\\/\x7F\""));
}

static void bytes_of_0x80_and_above_pass_through(dd_test* t)
{
	jw_expect_text(t, dd_string_cstr("\xC3\xA9"), dd_string_cstr("\"\xC3\xA9\""));
	jw_expect_text(t, dd_string_cstr("\xE2\x82\xAC"), dd_string_cstr("\"\xE2\x82\xAC\""));
	jw_expect_text(t, dd_string_cstr("\xE2\x80\xA8"), dd_string_cstr("\"\xE2\x80\xA8\""));
	jw_expect_text(t, dd_string_cstr("\xF0\x9F\x98\x80"), dd_string_cstr("\"\xF0\x9F\x98\x80\""));
	jw_expect_escaped(t, dd_string_cstr("\x80"));
	jw_expect_escaped(t, dd_string_cstr("\xFF"));
	jw_expect_escaped(t, (dd_string)DD_STR("\xC0\x80"));
	jw_expect_escaped(t, dd_string_cstr("\xED\xA0\x80"));
	uint8_t high[128];
	for (size_t b = 0x80; b <= 0xFF; ++b)
	{
		high[b - 0x80] = (uint8_t)b;
	}
	jw_expect_escaped(t, dd_string_make(high, sizeof high));
}

static void the_empty_string_and_long_strings_are_written(dd_test* t)
{
	static const size_t lengths[] = {1, 15, 16, 17, 31, 32, 33, 255, 256, 257, 4096};
	static uint8_t value[4096];
	jw_expect_text(t, dd_string_make(NULL, 0), dd_string_cstr("\"\""));
	for (size_t k = 0; k < sizeof lengths / sizeof lengths[0]; ++k)
	{
		for (size_t i = 0; i < lengths[k]; ++i)
		{
			value[i] = (uint8_t)(i % 256);
		}
		jw_expect_escaped(t, dd_string_make(value, lengths[k]));
	}
}

/* ---- Documents ---------------------------------------------------------------------------------------------- */

static dd_string jw_cstr(const char* text)
{
	return dd_string_cstr(text);
}

static void jw_nested_members(txt_json_writer* w, const void* ctx)
{
	(void)ctx;
	txt_json_writer_object(w);
	txt_json_writer_key(w, jw_cstr("list"));
	txt_json_writer_array(w);
	txt_json_writer_object(w);
	txt_json_writer_member_text(w, jw_cstr("a\"b"), jw_cstr("x\ny"));
	txt_json_writer_member_integer(w, jw_cstr("n"), -1);
	txt_json_writer_end_object(w);
	txt_json_writer_array(w);
	txt_json_writer_end_array(w);
	txt_json_writer_end_array(w);
	txt_json_writer_key(w, jw_cstr("empty"));
	txt_json_writer_object(w);
	txt_json_writer_end_object(w);
	txt_json_writer_key(w, jw_cstr("path"));
	txt_json_writer_text(w, jw_cstr("C:\\dir/x"));
	txt_json_writer_key(w, jw_cstr("flags"));
	txt_json_writer_array(w);
	txt_json_writer_boolean(w, true);
	txt_json_writer_boolean(w, false);
	txt_json_writer_null(w);
	txt_json_writer_end_array(w);
	txt_json_writer_key(w, jw_cstr("nested"));
	txt_json_writer_array(w);
	txt_json_writer_array(w);
	txt_json_writer_object(w);
	txt_json_writer_key(w, jw_cstr("deep\t"));
	txt_json_writer_text(w, jw_cstr("\x01"));
	txt_json_writer_end_object(w);
	txt_json_writer_end_array(w);
	txt_json_writer_end_array(w);
	txt_json_writer_end_object(w);
}

static void keys_and_values_nest_in_objects_and_arrays(dd_test* t)
{
	jw_expect_document(t, jw_nested_members, NULL,
	                   jw_cstr("{\"list\":[{\"a\\\"b\":\"x\\ny\",\"n\":-1},[]],\"empty\":{},\"path\":\"C:\\\\dir/x\","
	                           "\"flags\":[true,false,null],\"nested\":[[{\"deep\\t\":\"\\u0001\"}]]}"));
}

static void jw_structured_result(txt_json_writer* w, const void* ctx)
{
	(void)ctx;
	txt_json_writer_object(w);
	txt_json_writer_member_text(w, jw_cstr("name"), jw_cstr("a \"b\""));
	txt_json_writer_member_number(w, jw_cstr("nothing"), (double)NAN);
	txt_json_writer_member_integer(w, jw_cstr("count"), 3);
	txt_json_writer_key(w, jw_cstr("raw"));
	txt_json_writer_raw(w, jw_cstr("[1,2]"));
	txt_json_writer_key(w, jw_cstr("list"));
	txt_json_writer_array(w);
	txt_json_writer_boolean(w, true);
	txt_json_writer_null(w);
	txt_json_writer_end_array(w);
	txt_json_writer_end_object(w);
}

static void a_structured_mcp_result_is_written(dd_test* t)
{
	jw_expect_document(t, jw_structured_result, NULL,
	                   jw_cstr("{\"name\":\"a \\\"b\\\"\",\"nothing\":null,\"count\":3,"
	                           "\"raw\":[1,2],\"list\":[true,null]}"));
}

static void jw_raw_values(txt_json_writer* w, const void* ctx)
{
	(void)ctx;
	txt_json_writer_array(w);
	txt_json_writer_raw(w, jw_cstr("{ \"a\" : [1, 2.5e3, \"x\\u0041\"] }"));
	txt_json_writer_raw(w, jw_cstr("[]"));
	txt_json_writer_raw(w, jw_cstr("\"\xE2\x80\xA8\""));
	txt_json_writer_end_array(w);
}

static void jw_raw_members(txt_json_writer* w, const void* ctx)
{
	(void)ctx;
	txt_json_writer_object(w);
	txt_json_writer_key(w, jw_cstr("r"));
	txt_json_writer_raw(w, jw_cstr("null"));
	txt_json_writer_key(w, jw_cstr("s"));
	txt_json_writer_raw(w, jw_cstr("1"));
	txt_json_writer_end_object(w);
}

static void raw_json_is_copied_as_it_is(dd_test* t)
{
	jw_expect_document(t, jw_raw_values, NULL, jw_cstr("[{ \"a\" : [1, 2.5e3, \"x\\u0041\"] },[],\"\xE2\x80\xA8\"]"));
	jw_expect_document(t, jw_raw_members, NULL, jw_cstr("{\"r\":null,\"s\":1}"));
}

static void doubles_are_spelled_as_rapidjson_spells_them(dd_test* t)
{
	jw_expect_number(t, 0.0, "0.0");
	jw_expect_number(t, -0.0, "-0.0");
	jw_expect_number(t, 1.0, "1.0");
	jw_expect_number(t, 0.1, "0.1");
	jw_expect_number(t, 2.5, "2.5");
	jw_expect_number(t, 1e21, "1e21");
	jw_expect_number(t, 1e-7, "1e-7");
	jw_expect_number(t, 5e-324, "5e-324");
	jw_expect_number(t, 100.0, "100.0");
	jw_expect_number(t, 1e15, "1000000000000000.0");
}

/* Each record of golden/text_json_write.txt is a double, by its bits in hex, and the spelling an earlier
   implementation's writer gave it in an array: number <bits> <spelling>. */
static void doubles_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_json_write.txt", &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string tag = txt_golden_field(&record);
		if (!txt_golden_is(tag, "number"))
		{
			txt_diff_note(&diff, "a record with an unknown tag");
			continue;
		}
		const uint64_t bits = txt_golden_x64(txt_golden_field(&record));
		const dd_string spelled = txt_golden_field(&record);
		jw_value v = {JW_NUMBER, dd_string_make(NULL, 0), 0.0, 0, false};
		memcpy(&v.number, &bits, sizeof bits);
		const jw_result r = jw_write(jw_write_value, &v, sizeof jw_storage);
		const bool same = r.status == DD_OK && r.text.len == spelled.len + 2 &&
		                  memcmp(r.text.p + 1, spelled.p, spelled.len) == 0;
		if (!same)
		{
			char what[160];
			(void)snprintf(what, sizeof what, "%016" PRIx64 ": %.*s, golden %.*s", bits, (int)r.text.len,
			               (const char*)r.text.p, (int)spelled.len, (const char*)spelled.p);
			txt_diff_note(&diff, what);
		}
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static void jw_not_finite_members(txt_json_writer* w, const void* ctx)
{
	(void)ctx;
	txt_json_writer_object(w);
	txt_json_writer_member_number(w, jw_cstr("n"), (double)NAN);
	txt_json_writer_member_number(w, jw_cstr("i"), HUGE_VAL);
	txt_json_writer_end_object(w);
}

static void nan_and_the_infinities_are_written_as_null(dd_test* t)
{
	jw_expect_number(t, (double)NAN, "null");
	jw_expect_number(t, HUGE_VAL, "null");
	jw_expect_number(t, -HUGE_VAL, "null");
	jw_expect_document(t, jw_not_finite_members, NULL, jw_cstr("{\"n\":null,\"i\":null}"));
}

static void integers_are_written_in_decimal_at_every_digit_count(dd_test* t)
{
	jw_expect_integer(t, 0);
	jw_expect_integer(t, INT64_MIN);
	jw_expect_integer(t, INT64_MAX);
	jw_expect_integer(t, INT64_MIN + 1);
	jw_expect_integer(t, INT64_MAX - 1);
	jw_expect_integer(t, -1);
	jw_expect_integer(t, 9);
	jw_expect_integer(t, 10);
	int64_t power = 1;
	for (size_t k = 0; k <= 18; ++k)
	{
		const int64_t near[] = {power - 1, power, power + 1};
		for (size_t i = 0; i < 3; ++i)
		{
			jw_expect_integer(t, near[i]);
			jw_expect_integer(t, -near[i]);
		}
		if (k < 18)
		{
			power *= 10;
		}
	}
	const jw_value zero = {JW_INTEGER, dd_string_make(NULL, 0), 0.0, 0, false};
	jw_expect_value(t, &zero, jw_cstr("0"));
}

static void jw_named_members(txt_json_writer* w, const void* ctx)
{
	(void)ctx;
	txt_json_writer_object(w);
	txt_json_writer_member_text(w, jw_cstr("t"), jw_cstr("x"));
	txt_json_writer_member_number(w, jw_cstr("n"), 2.5);
	txt_json_writer_member_integer(w, jw_cstr("i"), -7);
	txt_json_writer_member_boolean(w, jw_cstr("b"), true);
	txt_json_writer_member_boolean(w, jw_cstr("f"), false);
	txt_json_writer_end_object(w);
}

static void booleans_null_and_named_members_are_written(dd_test* t)
{
	const jw_value yes = {JW_BOOLEAN, dd_string_make(NULL, 0), 0.0, 0, true};
	const jw_value no = {JW_BOOLEAN, dd_string_make(NULL, 0), 0.0, 0, false};
	const jw_value none = {JW_NULL, dd_string_make(NULL, 0), 0.0, 0, false};
	jw_expect_value(t, &yes, jw_cstr("true"));
	jw_expect_value(t, &no, jw_cstr("false"));
	jw_expect_value(t, &none, jw_cstr("null"));
	jw_expect_document(t, jw_named_members, NULL, jw_cstr("{\"t\":\"x\",\"n\":2.5,\"i\":-7,\"b\":true,\"f\":false}"));
}

static void jw_nothing(txt_json_writer* w, const void* ctx)
{
	(void)w;
	(void)ctx;
}

static void an_empty_document_is_an_empty_text(dd_test* t)
{
	const jw_result r = jw_write(jw_nothing, NULL, sizeof jw_storage);
	DD_EXPECT_OK(t, r.status);
	DD_EXPECT_EQ_U64(t, 0, r.text.len);
	DD_EXPECT_EQ_U64(t, 0, r.length);
}

static void jw_prefix_document(txt_json_writer* w, const void* ctx)
{
	(void)ctx;
	txt_json_writer_object(w);
	txt_json_writer_member_text(w, jw_cstr("name"), jw_cstr("a\"b\n"));
	txt_json_writer_key(w, jw_cstr("list"));
	txt_json_writer_array(w);
	txt_json_writer_integer(w, -12);
	txt_json_writer_number(w, 0.5);
	txt_json_writer_boolean(w, false);
	txt_json_writer_null(w);
	txt_json_writer_end_array(w);
	txt_json_writer_end_object(w);
}

static void the_storage_is_filled_and_too_small_keeps_the_prefix_that_fits(dd_test* t)
{
	const dd_string full = jw_cstr("{\"name\":\"a\\\"b\\n\",\"list\":[-12,0.5,false,null]}");
	jw_expect_document(t, jw_prefix_document, NULL, full);
	txt_diff diff = {0, {0}};
	for (size_t capacity = 0; capacity <= full.len; ++capacity)
	{
		const jw_result r = jw_write(jw_prefix_document, NULL, capacity);
		const bool ok = r.status == (capacity < full.len ? DD_TOO_SMALL : DD_OK) && r.text.len <= capacity &&
		                r.text.len <= full.len && (r.text.len == 0 || memcmp(r.text.p, full.p, r.text.len) == 0) &&
		                r.length == full.len && (capacity < full.len || r.text.len == full.len);
		if (!ok)
		{
			char what[64];
			(void)snprintf(what, sizeof what, "a storage of %zu bytes", capacity);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

static void jw_levels(txt_json_writer* w, const void* ctx)
{
	const size_t* shape = (const size_t*)ctx;
	const size_t depth = shape[0];
	const bool alternate = shape[1] != 0;
	for (size_t i = 0; i < depth; ++i)
	{
		if (alternate && i % 2 == 0)
		{
			txt_json_writer_object(w);
			txt_json_writer_key(w, jw_cstr("k"));
		}
		else
		{
			txt_json_writer_array(w);
		}
	}
	if (depth > TXT_JSON_WRITER_MAX_DEPTH)
	{
		txt_json_writer_text(w, jw_cstr("past the limit"));
	}
	for (size_t i = depth; i-- > 0;)
	{
		if (alternate && i % 2 == 0)
		{
			txt_json_writer_end_object(w);
		}
		else
		{
			txt_json_writer_end_array(w);
		}
	}
}

static void nesting_to_128_levels_is_written_and_deeper_is_dd_limit(dd_test* t)
{
	txt_str_out want = txt_str_out_make(dd_slice_u8_make(jw_expected, sizeof jw_expected));
	for (size_t i = 0; i < TXT_JSON_WRITER_MAX_DEPTH; ++i)
	{
		txt_str_out_byte(&want, '[');
	}
	for (size_t i = 0; i < TXT_JSON_WRITER_MAX_DEPTH; ++i)
	{
		txt_str_out_byte(&want, ']');
	}
	const size_t arrays[2] = {TXT_JSON_WRITER_MAX_DEPTH, 0};
	jw_expect_document(t, jw_levels, arrays, txt_str_out_text(&want));

	want = txt_str_out_make(dd_slice_u8_make(jw_expected, sizeof jw_expected));
	for (size_t i = 0; i < TXT_JSON_WRITER_MAX_DEPTH; ++i)
	{
		txt_str_out_add(&want, i % 2 == 0 ? jw_cstr("{\"k\":") : jw_cstr("["));
	}
	for (size_t i = TXT_JSON_WRITER_MAX_DEPTH; i-- > 0;)
	{
		txt_str_out_byte(&want, i % 2 == 0 ? '}' : ']');
	}
	const size_t alternating[2] = {TXT_JSON_WRITER_MAX_DEPTH, 1};
	jw_expect_document(t, jw_levels, alternating, txt_str_out_text(&want));

	const size_t deeper[2] = {TXT_JSON_WRITER_MAX_DEPTH + 1, 0};
	DD_EXPECT_STATUS(t, DD_LIMIT, jw_write(jw_levels, deeper, sizeof jw_storage).status);
}

static void jw_raw_with_nul(txt_json_writer* w, const void* ctx)
{
	(void)ctx;
	txt_json_writer_array(w);
	txt_json_writer_raw(w, (dd_string)DD_STR("[1,\0 2]"));
	txt_json_writer_integer(w, 3);
	txt_json_writer_end_array(w);
}

static void raw_json_holding_a_nul_is_dd_invalid_argument(dd_test* t)
{
	const jw_result r = jw_write(jw_raw_with_nul, NULL, sizeof jw_storage);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, r.status);
	DD_EXPECT(t, r.text.len == 0 || memchr(r.text.p, 0, r.text.len) == NULL);
}

static const dd_test_case json_write_cases[] = {
	{"control_characters_are_escaped", control_characters_are_escaped},
	{"the_quote_and_backslash_are_escaped_and_the_slash_and_del_are_not",
     the_quote_and_backslash_are_escaped_and_the_slash_and_del_are_not},
	{"bytes_of_0x80_and_above_pass_through", bytes_of_0x80_and_above_pass_through},
	{"the_empty_string_and_long_strings_are_written", the_empty_string_and_long_strings_are_written},
	{"keys_and_values_nest_in_objects_and_arrays", keys_and_values_nest_in_objects_and_arrays},
	{"a_structured_mcp_result_is_written", a_structured_mcp_result_is_written},
	{"raw_json_is_copied_as_it_is", raw_json_is_copied_as_it_is},
	{"doubles_are_spelled_as_rapidjson_spells_them", doubles_are_spelled_as_rapidjson_spells_them},
	{"doubles_match_the_golden_file", doubles_match_the_golden_file},
	{"nan_and_the_infinities_are_written_as_null", nan_and_the_infinities_are_written_as_null},
	{"integers_are_written_in_decimal_at_every_digit_count", integers_are_written_in_decimal_at_every_digit_count},
	{"booleans_null_and_named_members_are_written", booleans_null_and_named_members_are_written},
	{"an_empty_document_is_an_empty_text", an_empty_document_is_an_empty_text},
	{"the_storage_is_filled_and_too_small_keeps_the_prefix_that_fits",
     the_storage_is_filled_and_too_small_keeps_the_prefix_that_fits},
	{"nesting_to_128_levels_is_written_and_deeper_is_dd_limit",
     nesting_to_128_levels_is_written_and_deeper_is_dd_limit},
	{"raw_json_holding_a_nul_is_dd_invalid_argument", raw_json_holding_a_nul_is_dd_invalid_argument},
};

const dd_test_suite txt_json_write_suite = {"text.json_write", json_write_cases,
                                            sizeof json_write_cases / sizeof json_write_cases[0]};
