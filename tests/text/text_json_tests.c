// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the JSON reader's suite. The stream and the packed tree are held to RapidJSON's answers on the golden
// corpora of valid and invalid documents, kept in golden/text_json.txt: the outcome, the error text and offset, every
// string byte for byte, and every number's classes and bits. By hand: the nesting bound, the scratch arena, the
// lookups, large documents, the tokens of the stream, and the packed block - into the caller's buffer, from the
// allocator with each allocation refused, and read back from a copy.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static uint8_t json_text[1 << 19];
static uint8_t json_dump_a[1 << 16];
static uint8_t json_dump_b[1 << 16];

/* A document parsed with a growable scratch and a pack from the test's allocator, given back by json_release. */
typedef struct json_parsed
{
	const txt_json* doc;
	dd_status status;
	dd_error error;
	bool allocated;
} json_parsed;

static json_parsed json_parse(dd_test* t, const dd_string text)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_pack pack = dd_pack_alloc(t->alloc);
	json_parsed p;
	memset(&p, 0, sizeof p);
	p.status = txt_json_parse(text, &scratch, &pack, &p.doc, &p.error);
	p.allocated = p.status == DD_OK && pack.allocated;
	dd_arena_free(&scratch);
	return p;
}

static void json_release(dd_test* t, json_parsed* p)
{
	if (p->allocated)
	{
		dd_block_free(&p->doc->block, t->alloc);
	}
	p->doc = NULL;
	p->allocated = false;
}

static dd_string json_cstr(const char* text)
{
	return dd_string_cstr(text);
}

/* ---- The dump the golden file holds ------------------------------------------------------------------------- */

/* A value as one comma-separated list of items in document order: n, f and t for the literals; s and the hex of a
   string's decoded bytes; k and the hex of a key; o and a opening an object and an array, } and ] closing them; and a
   number as #, its IsInt, IsInt64, IsUint64 and IsDouble as 0 or 1, then :, the 16 hex digits of GetDouble's bits, and
   GetInt64 and GetUint64 in decimal, each after a colon, or - where the class does not hold. */
static void json_item(txt_str_out* out, const char* item)
{
	if (out->len != 0)
	{
		txt_str_out_byte(out, ',');
	}
	txt_str_out_add(out, json_cstr(item));
}

static void json_item_hex(txt_str_out* out, const char tag, const dd_string s)
{
	static const char digits[] = "0123456789abcdef";
	if (out->len != 0)
	{
		txt_str_out_byte(out, ',');
	}
	txt_str_out_byte(out, (uint8_t)tag);
	for (size_t i = 0; i < s.len; ++i)
	{
		txt_str_out_byte(out, (uint8_t)digits[s.p[i] >> 4]);
		txt_str_out_byte(out, (uint8_t)digits[s.p[i] & 0x0F]);
	}
}

static void json_item_number(txt_str_out* out, const txt_json_number* n)
{
	uint64_t bits = 0;
	memcpy(&bits, &n->value, sizeof bits);
	char i64[24] = "-";
	char u64[24] = "-";
	if (n->is_int64)
	{
		(void)snprintf(i64, sizeof i64, "%" PRId64, n->i64);
	}
	if (n->is_uint64)
	{
		(void)snprintf(u64, sizeof u64, "%" PRIu64, n->u64);
	}
	char item[96];
	(void)snprintf(item, sizeof item, "#%c%c%c%c:%016" PRIx64 ":%s:%s", n->is_int ? '1' : '0', n->is_int64 ? '1' : '0',
	               n->is_uint64 ? '1' : '0', n->is_double ? '1' : '0', bits, i64, u64);
	json_item(out, item);
}

static txt_json_number json_number_of(const txt_json* doc, const txt_json_node node)
{
	txt_json_number n;
	memset(&n, 0, sizeof n);
	n.is_int = txt_json_is_int(doc, node);
	n.is_int64 = txt_json_is_int64(doc, node);
	n.is_uint64 = txt_json_is_uint64(doc, node);
	n.is_double = txt_json_is_double(doc, node);
	n.value = txt_json_get_double(doc, node);
	n.i64 = n.is_int64 ? txt_json_get_int64(doc, node) : 0;
	n.u64 = n.is_uint64 ? txt_json_get_uint64(doc, node) : 0;
	return n;
}

static bool json_same(const dd_string a, const dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

/* Whether txt_json_find answers, for each member's key, the value of the first member with that key. */
static bool json_find_takes_the_first(const txt_json* doc, const txt_json_node object)
{
	const size_t count = txt_json_member_count(doc, object);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string key = txt_json_member_key(doc, object, i);
		size_t first = 0;
		while (!json_same(txt_json_member_key(doc, object, first), key))
		{
			++first;
		}
		if (txt_json_find(doc, object, key) != txt_json_member_value(doc, object, first))
		{
			return false;
		}
	}
	return true;
}

/* The dump of a tree's node; false where a lookup disagrees with the members. */
static bool json_dump_node(const txt_json* doc, const txt_json_node node, txt_str_out* out)
{
	bool ok = true;
	switch (txt_json_kind_of(doc, node))
	{
	case TXT_JSON_NULL: json_item(out, "n"); break;
	case TXT_JSON_FALSE: json_item(out, "f"); break;
	case TXT_JSON_TRUE: json_item(out, "t"); break;
	case TXT_JSON_STRING: json_item_hex(out, 's', txt_json_string(doc, node)); break;
	case TXT_JSON_NUMBER:
	{
		const txt_json_number n = json_number_of(doc, node);
		json_item_number(out, &n);
		break;
	}
	case TXT_JSON_OBJECT:
		json_item(out, "o");
		for (size_t i = 0; i < txt_json_member_count(doc, node); ++i)
		{
			json_item_hex(out, 'k', txt_json_member_key(doc, node, i));
			ok = json_dump_node(doc, txt_json_member_value(doc, node, i), out) && ok;
		}
		json_item(out, "}");
		ok = ok && json_find_takes_the_first(doc, node);
		break;
	case TXT_JSON_ARRAY:
		json_item(out, "a");
		for (size_t i = 0; i < txt_json_element_count(doc, node); ++i)
		{
			ok = json_dump_node(doc, txt_json_element(doc, node, i), out) && ok;
		}
		json_item(out, "]");
		break;
	}
	return ok;
}

/* The dump of the tokens the stream reads from text, up to END or the failure, which it answers with its words. */
static dd_status json_dump_stream(const dd_string text, txt_str_out* out, dd_error* error)
{
	static uint8_t decoded[4096];
	txt_json_reader r;
	txt_json_reader_init(&r, text);
	for (;;)
	{
		txt_json_token token;
		const dd_status status = txt_json_read(&r, &token, error);
		if (status != DD_OK)
		{
			return status;
		}
		size_t len = 0;
		switch (token.kind)
		{
		case TXT_JSON_TOKEN_NULL: json_item(out, "n"); break;
		case TXT_JSON_TOKEN_FALSE: json_item(out, "f"); break;
		case TXT_JSON_TOKEN_TRUE: json_item(out, "t"); break;
		case TXT_JSON_TOKEN_OBJECT: json_item(out, "o"); break;
		case TXT_JSON_TOKEN_ARRAY: json_item(out, "a"); break;
		case TXT_JSON_TOKEN_END_OBJECT: json_item(out, "}"); break;
		case TXT_JSON_TOKEN_END_ARRAY: json_item(out, "]"); break;
		case TXT_JSON_TOKEN_NUMBER: json_item_number(out, &token.number); break;
		case TXT_JSON_TOKEN_STRING:
		case TXT_JSON_TOKEN_KEY:
			if (txt_json_token_text(&token, dd_slice_u8_make(decoded, sizeof decoded), &len) != DD_OK)
			{
				return DD_TOO_SMALL;
			}
			json_item_hex(out, token.kind == TXT_JSON_TOKEN_KEY ? 'k' : 's', dd_string_make(decoded, len));
			break;
		case TXT_JSON_TOKEN_END: return DD_OK;
		}
	}
}

/* One record of the golden file against the tree and the stream. */
static void json_check_record(dd_test* t, txt_diff* diff, const bool accept, const dd_string doc_text,
                              const dd_string expected)
{
	char what[1024];
	const txt_hex_text shown = txt_hex_of(dd_string_bytes(doc_text));
	json_parsed p = json_parse(t, doc_text);
	txt_str_out tree = txt_str_out_make(dd_slice_u8_make(json_dump_a, sizeof json_dump_a));
	dd_error stream_error;
	memset(&stream_error, 0, sizeof stream_error);
	txt_str_out stream = txt_str_out_make(dd_slice_u8_make(json_dump_b, sizeof json_dump_b));
	const dd_status stream_status = json_dump_stream(doc_text, &stream, &stream_error);
	if (accept)
	{
		if (p.status != DD_OK || stream_status != DD_OK)
		{
			(void)snprintf(what, sizeof what, "%s: refused ('%s', '%s') where RapidJSON accepts", shown.text,
			               p.error.text, stream_error.text);
			txt_diff_note(diff, what);
		}
		else if (!json_dump_node(p.doc, txt_json_root(p.doc), &tree) || !txt_str_out_fits(&tree) ||
		         !json_same(txt_str_out_text(&tree), expected))
		{
			(void)snprintf(what, sizeof what, "%s: the tree differs", shown.text);
			txt_diff_note(diff, what);
		}
		else if (!txt_str_out_fits(&stream) || !json_same(txt_str_out_text(&stream), expected))
		{
			(void)snprintf(what, sizeof what, "%s: the stream differs", shown.text);
			txt_diff_note(diff, what);
		}
	}
	else if (p.status != DD_INVALID_ARGUMENT || !json_same(dd_string_cstr(p.error.text), expected) ||
	         stream_status != DD_INVALID_ARGUMENT || !json_same(dd_string_cstr(stream_error.text), expected))
	{
		(void)snprintf(what, sizeof what, "%s: '%s' and '%s' where RapidJSON says '%.*s'", shown.text, p.error.text,
		               stream_error.text, (int)expected.len, (const char*)expected.p);
		txt_diff_note(diff, what);
	}
	json_release(t, &p);
}

/* Each record of golden/text_json.txt is one document of the golden corpora - structure, strings, numbers, generated
   numbers, whitespace and trailing text - and RapidJSON's answer, the document in hex:
     accept <document> <dump>
     refuse <document> <hex of the error text> */
static void the_corpora_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_json.txt", &g))
	{
		return;
	}
	static uint8_t message[512];
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string tag = txt_golden_field(&record);
		size_t len = 0;
		if (!txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(json_text, sizeof json_text), &len))
		{
			txt_diff_note(&diff, "a record with malformed hex");
			continue;
		}
		const dd_string doc_text = dd_string_make(json_text, len);
		if (txt_golden_is(tag, "accept"))
		{
			json_check_record(t, &diff, true, doc_text, txt_golden_field(&record));
		}
		else if (txt_golden_is(tag, "refuse"))
		{
			size_t message_len = 0;
			if (!txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(message, sizeof message), &message_len))
			{
				txt_diff_note(&diff, "a refusal with malformed hex");
				continue;
			}
			json_check_record(t, &diff, false, doc_text, dd_string_make(message, message_len));
		}
		else
		{
			txt_diff_note(&diff, "a record with an unknown tag");
		}
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

/* ---- By hand ------------------------------------------------------------------------------------------------ */

static void a_valid_document_reads_its_fields(dd_test* t)
{
	json_parsed p = json_parse(t, json_cstr("{\"name\":\"libdesktop\",\"version\":23}"));
	if (!DD_EXPECT_OK(t, p.status))
	{
		return;
	}
	const txt_json_node root = txt_json_root(p.doc);
	const txt_json_node name = txt_json_find(p.doc, root, json_cstr("name"));
	if (DD_EXPECT(t, name != TXT_JSON_NONE && txt_json_kind_of(p.doc, name) == TXT_JSON_STRING))
	{
		DD_EXPECT_STR(t, "libdesktop", txt_json_string(p.doc, name));
	}
	const txt_json_node version = txt_json_find(p.doc, root, json_cstr("version"));
	DD_EXPECT(t, version != TXT_JSON_NONE && txt_json_is_int(p.doc, version));
	if (version != TXT_JSON_NONE)
	{
		DD_EXPECT_EQ_I64(t, 23, txt_json_get_int64(p.doc, version));
	}
	json_release(t, &p);
}

static void an_invalid_document_says_what_and_where(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_pack pack = dd_pack_alloc(t->alloc);
	static const txt_json untouched = {.root = 0};
	const txt_json* out = &untouched;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, txt_json_parse(json_cstr("{\"broken\": "), &scratch, &pack, &out, &error));
	DD_EXPECT(t, out == &untouched);
	DD_EXPECT_STR(t, "Invalid value. at offset 11", dd_string_cstr(error.text));
	DD_EXPECT(t, error.status == DD_INVALID_ARGUMENT);
	dd_arena_free(&scratch);
}

static void json_expect_int_member(dd_test* t, const txt_json* doc, const txt_json_node object, const char* key,
                                   const int64_t value)
{
	const txt_json_node node = txt_json_find(doc, object, json_cstr(key));
	if (DD_EXPECT(t, node != TXT_JSON_NONE && txt_json_is_int64(doc, node)))
	{
		DD_EXPECT_EQ_I64(t, value, txt_json_get_int64(doc, node));
	}
}

static void the_first_of_duplicate_keys_is_found(dd_test* t)
{
	json_parsed p = json_parse(t, (dd_string)DD_STR("{\"a\":1,\"b\":2,\"a\":3,\"\":4,\"a\\u0000\":5}"));
	if (!DD_EXPECT_OK(t, p.status))
	{
		return;
	}
	const txt_json_node root = txt_json_root(p.doc);
	DD_EXPECT_EQ_U64(t, 5, txt_json_member_count(p.doc, root));
	json_expect_int_member(t, p.doc, root, "a", 1);
	DD_EXPECT_STR(t, "a", txt_json_member_key(p.doc, root, 0));
	DD_EXPECT_STR(t, "b", txt_json_member_key(p.doc, root, 1));
	json_expect_int_member(t, p.doc, root, "", 4);
	const txt_json_node nul_key = txt_json_find(p.doc, root, (dd_string)DD_STR("a\0"));
	DD_EXPECT(t, nul_key != TXT_JSON_NONE && txt_json_get_int64(p.doc, nul_key) == 5);
	DD_EXPECT(t, txt_json_find(p.doc, root, json_cstr("missing")) == TXT_JSON_NONE);
	DD_EXPECT(t, txt_json_find(p.doc, root, (dd_string)DD_STR("a\0\0")) == TXT_JSON_NONE);
	json_release(t, &p);
}

static size_t json_append(size_t at, const char* text)
{
	const size_t n = strlen(text);
	if (at <= sizeof json_text && n <= sizeof json_text - at)
	{
		memcpy(json_text + at, text, n);
	}
	return at + n;
}

static void json_check_members(dd_test* t, const txt_json* doc, txt_diff* diff)
{
	const txt_json_node root = txt_json_root(doc);
	DD_EXPECT_EQ_U64(t, 2000, txt_json_member_count(doc, root));
	for (size_t i = 0; i < 2000 && i < txt_json_member_count(doc, root); ++i)
	{
		char key[16];
		(void)snprintf(key, sizeof key, "k%zu", i % 1500);
		const txt_json_node value = txt_json_member_value(doc, root, i);
		const txt_json_node found = txt_json_find(doc, root, json_cstr(key));
		if (!json_same(txt_json_member_key(doc, root, i), json_cstr(key)) || !txt_json_is_int(doc, value) ||
		    txt_json_get_int64(doc, value) != (int64_t)i || found == TXT_JSON_NONE ||
		    txt_json_get_int64(doc, found) != (int64_t)(i % 1500))
		{
			txt_diff_note(diff, key);
		}
	}
}

static void json_check_items(dd_test* t, const txt_json* doc, txt_diff* diff)
{
	const txt_json_node root = txt_json_root(doc);
	DD_EXPECT_EQ_U64(t, 5000, txt_json_element_count(doc, root));
	for (size_t i = 0; i < 5000 && i < txt_json_element_count(doc, root); ++i)
	{
		char name[32];
		(void)snprintf(name, sizeof name, "item\xC3\xA9%zu", i);
		const txt_json_node item = txt_json_element(doc, root, i);
		const txt_json_node id = txt_json_find(doc, item, json_cstr("id"));
		const txt_json_node text = txt_json_find(doc, item, json_cstr("name"));
		const txt_json_node ok = txt_json_find(doc, item, json_cstr("ok"));
		const txt_json_node v = txt_json_find(doc, item, json_cstr("v"));
		const bool fine = txt_json_member_count(doc, item) == 4 && id != TXT_JSON_NONE && text != TXT_JSON_NONE &&
		                  ok != TXT_JSON_NONE && v != TXT_JSON_NONE && txt_json_get_int64(doc, id) == (int64_t)i &&
		                  json_same(txt_json_string(doc, text), json_cstr(name)) &&
		                  txt_json_kind_of(doc, ok) == (i % 2 == 0 ? TXT_JSON_TRUE : TXT_JSON_NULL) &&
		                  txt_json_is_double(doc, v) && !txt_json_is_int64(doc, v) && !txt_json_is_uint64(doc, v) &&
		                  txt_json_get_double(doc, v) == (double)i * 1000.0 + 500.0;
		if (!fine)
		{
			txt_diff_note(diff, name);
		}
	}
}

static void large_documents_and_duplicate_keys_read(dd_test* t)
{
	size_t at = json_append(0, "{");
	for (size_t i = 0; i < 2000; ++i)
	{
		char member[40];
		(void)snprintf(member, sizeof member, "%s\"k%zu\":%zu", i == 0 ? "" : ",", i % 1500, i);
		at = json_append(at, member);
	}
	at = json_append(at, "}");
	txt_diff diff = {0, {0}};
	json_parsed p = json_parse(t, dd_string_make(json_text, at));
	if (DD_EXPECT_OK(t, p.status))
	{
		json_check_members(t, p.doc, &diff);
	}
	json_release(t, &p);

	at = json_append(0, "[");
	for (size_t i = 0; i < 5000; ++i)
	{
		char item[96];
		(void)snprintf(item, sizeof item, "%s{\"id\":%zu,\"name\":\"item\\u00e9%zu\",\"ok\":%s,\"v\":%zu.5e3}",
		               i == 0 ? "" : ",", i, i, i % 2 == 0 ? "true" : "null", i);
		at = json_append(at, item);
	}
	at = json_append(at, "]");
	if (!DD_EXPECT(t, at <= sizeof json_text))
	{
		return;
	}
	p = json_parse(t, dd_string_make(json_text, at));
	if (DD_EXPECT_OK(t, p.status))
	{
		json_check_items(t, p.doc, &diff);
	}
	json_release(t, &p);
	txt_diff_none(t, &diff);
}

/* Arrays, or objects of one member "a", nested depth deep around 1. */
static dd_string json_nested(const bool objects, const size_t depth)
{
	size_t at = 0;
	for (size_t i = 0; i < depth; ++i)
	{
		at = json_append(at, objects ? "{\"a\":" : "[");
	}
	at = json_append(at, "1");
	for (size_t i = 0; i < depth; ++i)
	{
		at = json_append(at, objects ? "}" : "]");
	}
	return dd_string_make(json_text, at);
}

static void nesting_to_the_bound_is_read(dd_test* t)
{
	for (size_t pass = 0; pass < 2; ++pass)
	{
		const bool objects = pass == 1;
		json_parsed p = json_parse(t, json_nested(objects, TXT_JSON_MAX_DEPTH));
		if (!DD_EXPECT_OK(t, p.status))
		{
			continue;
		}
		txt_json_node node = txt_json_root(p.doc);
		size_t depth = 0;
		while (txt_json_kind_of(p.doc, node) == (objects ? TXT_JSON_OBJECT : TXT_JSON_ARRAY))
		{
			node = objects ? txt_json_find(p.doc, node, json_cstr("a")) : txt_json_element(p.doc, node, 0);
			++depth;
		}
		DD_EXPECT_EQ_U64(t, TXT_JSON_MAX_DEPTH, depth);
		DD_EXPECT(t, txt_json_is_int(p.doc, node) && txt_json_get_int64(p.doc, node) == 1);
		json_release(t, &p);
	}
}

static void nesting_past_the_bound_is_refused_with_dd_limit(dd_test* t)
{
	json_parsed p = json_parse(t, json_nested(false, TXT_JSON_MAX_DEPTH + 1));
	DD_EXPECT_STATUS(t, DD_LIMIT, p.status);
	DD_EXPECT(t, p.doc == NULL);
	DD_EXPECT_STR(t, "document nested too deeply at offset 512", dd_string_cstr(p.error.text));

	p = json_parse(t, json_nested(true, TXT_JSON_MAX_DEPTH + 1));
	DD_EXPECT_STATUS(t, DD_LIMIT, p.status);
	DD_EXPECT_STR(t, "document nested too deeply at offset 2560", dd_string_cstr(p.error.text));

	txt_json_reader r;
	txt_json_reader_init(&r, json_nested(false, TXT_JSON_MAX_DEPTH + 1));
	txt_json_token token;
	size_t opened = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	while (txt_json_read(&r, &token, &error) == DD_OK && token.kind == TXT_JSON_TOKEN_ARRAY)
	{
		++opened;
	}
	DD_EXPECT_EQ_U64(t, TXT_JSON_MAX_DEPTH, opened);
	DD_EXPECT_STATUS(t, DD_LIMIT, txt_json_read(&r, &token, &error));
	DD_EXPECT_STR(t, "document nested too deeply at offset 512", dd_string_cstr(error.text));
}

static void the_scratch_is_given_back_and_the_output_left_alone_on_failure(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	const dd_arena_mark before = dd_arena_save(&scratch);
	dd_pack pack = dd_pack_alloc(t->alloc);
	static const txt_json untouched = {.root = 0};
	const txt_json* out = &untouched;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, txt_json_parse(json_cstr("[1,{\"a\":"), &scratch, &pack, &out, NULL));
	const dd_arena_mark after = dd_arena_save(&scratch);
	DD_EXPECT(t, out == &untouched);
	DD_EXPECT(t, after.used == before.used && after.chunks == before.chunks);

	if (DD_EXPECT_OK(t, txt_json_parse(json_cstr("[[1],[2],{\"a\":[3]}]"), &scratch, &pack, &out, NULL)))
	{
		const dd_arena_mark done = dd_arena_save(&scratch);
		DD_EXPECT(t, done.used == before.used && done.chunks == before.chunks);
		DD_EXPECT(t, pack.allocated);
		dd_block_free(&out->block, t->alloc);
	}
	scratch.failed = true;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, txt_json_parse(json_cstr("[1,2,3]"), &scratch, &pack, &out, NULL));
	DD_EXPECT(t, scratch.failed);
	dd_arena_free(&scratch);
}

static void a_fixed_scratch_too_small_is_dd_too_small(dd_test* t)
{
	_Alignas(8) uint8_t block[64] = {0};
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make(block, sizeof block));
	const dd_arena_mark before = dd_arena_save(&scratch);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const txt_json* out = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_json_parse(json_cstr("[1,2,3]"), &scratch, &pack, &out, &error));
	DD_EXPECT(t, out == NULL);
	DD_EXPECT_STR(t, "scratch storage is too small for the document", dd_string_cstr(error.text));
	DD_EXPECT_EQ_U64(t, before.used, dd_arena_save(&scratch).used);
}

/* The draft is sized once from the document, so a fixed scratch a little larger than the tree's records suffices: an
   array doubled through the arena would abandon each smaller copy and need about twice that. */
static void the_draft_is_sized_from_the_document(dd_test* t)
{
	size_t at = json_append(0, "[");
	for (size_t i = 0; i < 10000; ++i)
	{
		at = json_append(at, i == 0 ? "0" : ",0");
	}
	at = json_append(at, "]");
	static uint64_t block[(10001 * (24 + 4 + 4) + 4096) / 8];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make((uint8_t*)block, sizeof block));
	dd_pack pack = dd_pack_alloc(t->alloc);
	const txt_json* out = NULL;
	if (DD_EXPECT_OK(t, txt_json_parse(dd_string_make(json_text, at), &scratch, &pack, &out, NULL)))
	{
		DD_EXPECT_EQ_U64(t, 10000, txt_json_element_count(out, txt_json_root(out)));
		dd_block_free(&out->block, t->alloc);
	}
}

/* A value of another kind than an accessor reads, or a missing member, is the document's choice: the accessors answer
   an empty string, 0, false or no value, and never stop the program. */
static void a_value_of_another_kind_reads_as_empty(dd_test* t)
{
	json_parsed p = json_parse(t, json_cstr(
									  "{\"name\":5,\"n\":\"7\",\"list\":[1],\"obj\":{\"x\":1},\"t\":true,\"z\":null}"));
	if (!DD_EXPECT_OK(t, p.status))
	{
		return;
	}
	const txt_json* doc = p.doc;
	const txt_json_node root = txt_json_root(doc);
	const txt_json_node name = txt_json_find(doc, root, json_cstr("name"));
	const txt_json_node n = txt_json_find(doc, root, json_cstr("n"));
	const txt_json_node list = txt_json_find(doc, root, json_cstr("list"));
	const txt_json_node obj = txt_json_find(doc, root, json_cstr("obj"));
	const txt_json_node missing = txt_json_find(doc, root, json_cstr("missing"));
	DD_EXPECT(t, missing == TXT_JSON_NONE);

	dd_string s = json_cstr("unchanged");
	DD_EXPECT(t, !txt_json_get_string(doc, name, &s));
	DD_EXPECT(t, s.len == 0 && s.p != NULL && s.p[0] == 0);
	DD_EXPECT_EQ_U64(t, 0, txt_json_string(doc, name).len);
	DD_EXPECT_EQ_U64(t, 0, txt_json_string(doc, missing).len);
	DD_EXPECT(t, txt_json_get_string(doc, n, &s) && json_same(s, json_cstr("7")));

	DD_EXPECT_EQ_I64(t, 0, txt_json_get_int64(doc, n));
	DD_EXPECT_EQ_U64(t, 0, txt_json_get_uint64(doc, missing));
	DD_EXPECT(t, txt_json_get_double(doc, list) == 0.0);
	DD_EXPECT(t, !txt_json_is_int(doc, missing) && !txt_json_is_double(doc, n));
	DD_EXPECT_EQ_I64(t, 5, txt_json_get_int64(doc, name));

	DD_EXPECT_EQ_U64(t, 0, txt_json_member_count(doc, list));
	DD_EXPECT_EQ_U64(t, 0, txt_json_element_count(doc, obj));
	DD_EXPECT_EQ_U64(t, 0, txt_json_member_count(doc, missing));
	DD_EXPECT(t, txt_json_find(doc, list, json_cstr("x")) == TXT_JSON_NONE);
	DD_EXPECT(t, txt_json_find(doc, missing, json_cstr("x")) == TXT_JSON_NONE);
	DD_EXPECT(t, txt_json_kind_of(doc, missing) == TXT_JSON_NULL);

	bool b = true;
	DD_EXPECT(t, !txt_json_get_bool(doc, txt_json_find(doc, root, json_cstr("z")), &b) && !b);
	DD_EXPECT(t, txt_json_get_bool(doc, txt_json_find(doc, root, json_cstr("t")), &b) && b);
	DD_EXPECT(t, !txt_json_get_bool(doc, missing, &b) && !b);
	json_release(t, &p);
}

/* ---- The packed block --------------------------------------------------------------------------------------- */

static const char* const json_sample = "{\"a\":[1,-2.5,\"x\\u00e9\"],\"b\":{\"c\":true,\"d\":null},\"e\":\"\"}";

/* Whether doc holds json_sample. */
static bool json_holds_sample(const txt_json* doc)
{
	const txt_json_node root = txt_json_root(doc);
	const txt_json_node a = txt_json_find(doc, root, json_cstr("a"));
	const txt_json_node b = txt_json_find(doc, root, json_cstr("b"));
	const txt_json_node e = txt_json_find(doc, root, json_cstr("e"));
	const dd_string empty = e != TXT_JSON_NONE ? txt_json_string(doc, e) : dd_string_make(NULL, 0);
	return txt_json_member_count(doc, root) == 3 && a != TXT_JSON_NONE && b != TXT_JSON_NONE && e != TXT_JSON_NONE &&
	       txt_json_element_count(doc, a) == 3 && txt_json_get_int64(doc, txt_json_element(doc, a, 0)) == 1 &&
	       txt_json_get_double(doc, txt_json_element(doc, a, 1)) == -2.5 &&
	       json_same(txt_json_string(doc, txt_json_element(doc, a, 2)), json_cstr("x\xC3\xA9")) &&
	       txt_json_kind_of(doc, txt_json_find(doc, b, json_cstr("c"))) == TXT_JSON_TRUE &&
	       txt_json_kind_of(doc, txt_json_find(doc, b, json_cstr("d"))) == TXT_JSON_NULL && empty.len == 0 &&
	       empty.p != NULL && empty.p[0] == 0;
}

static void the_tree_packs_into_the_callers_buffer(dd_test* t)
{
	static uint64_t storage[512];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)storage, sizeof storage));
	pack.tag = 7;
	const txt_json* doc = NULL;
	if (DD_EXPECT_OK(t, txt_json_parse(json_cstr(json_sample), &scratch, &pack, &doc, NULL)))
	{
		DD_EXPECT(t, (const void*)doc == (const void*)storage);
		DD_EXPECT(t, !pack.allocated);
		DD_EXPECT_EQ_U64(t, doc->block.size, pack.needed);
		DD_EXPECT_EQ_U64(t, TXT_JSON_MAGIC, doc->block.magic);
		DD_EXPECT_EQ_U64(t, TXT_JSON_VERSION, doc->block.version);
		DD_EXPECT_EQ_U64(t, 7, doc->block.tag);
		DD_EXPECT(t, json_holds_sample(doc));
	}
	const size_t needed = pack.needed;

	static const txt_json untouched = {.root = 0};
	const txt_json* out = &untouched;
	dd_error error;
	memset(&error, 0, sizeof error);
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)storage, needed - 1));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_json_parse(json_cstr(json_sample), &scratch, &pack, &out, &error));
	DD_EXPECT_EQ_U64(t, needed, pack.needed);
	DD_EXPECT(t, out == &untouched);
	DD_EXPECT_STR(t, "the buffer is too small for the document", dd_string_cstr(error.text));

	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)storage + 4, sizeof storage - 4));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_json_parse(json_cstr(json_sample), &scratch, &pack, &out, NULL));

	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)storage, needed));
	DD_EXPECT_OK(t, txt_json_parse(json_cstr(json_sample), &scratch, &pack, &out, NULL));
	DD_EXPECT(t, (const void*)out == (const void*)storage && !pack.allocated);

	pack = dd_pack_alloc(t->alloc);
	if (DD_EXPECT_OK(t, txt_json_parse(json_cstr(json_sample), &scratch, &pack, &out, NULL)))
	{
		DD_EXPECT(t, pack.allocated && json_holds_sample(out));
		dd_block_free(&out->block, t->alloc);
	}
	dd_arena_free(&scratch);
}

static void a_copy_of_the_block_reads_alike(dd_test* t)
{
	static uint64_t storage[512];
	static uint64_t copy[512];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)storage, sizeof storage));
	const txt_json* doc = NULL;
	if (!DD_EXPECT_OK(t, txt_json_parse(json_cstr(json_sample), &scratch, &pack, &doc, NULL)))
	{
		dd_arena_free(&scratch);
		return;
	}
	const size_t size = doc->block.size;
	memcpy(copy, doc, size);
	memset(storage, 0xEE, sizeof storage);
	const dd_block* block = dd_block_check(dd_view_u8_make((const uint8_t*)copy, size), TXT_JSON_MAGIC,
	                                       TXT_JSON_VERSION);
	if (DD_EXPECT(t, block != NULL))
	{
		DD_EXPECT(t, json_holds_sample((const txt_json*)block));
	}
	DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy, size), TXT_JSON_MAGIC, TXT_JSON_VERSION + 1) ==
	                 NULL);
	DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy, size - 8), TXT_JSON_MAGIC, TXT_JSON_VERSION) ==
	                 NULL);
	dd_arena_free(&scratch);
}

/* A parse whose scratch chunks and block all come from alloc. */
static dd_status json_parse_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 256);
	dd_pack pack = dd_pack_alloc(alloc);
	const txt_json* doc = NULL;
	const dd_status status = txt_json_parse(json_cstr("{\"list\":[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16],"
	                                                  "\"names\":[\"a\",\"b\",\"c\",\"d\"],\"deep\":[[[[{}]]]]}"),
	                                        &scratch, &pack, &doc, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		dd_block_free(&doc->block, alloc);
	}
	return status;
}

static void every_refused_allocation_fails_cleanly(dd_test* t)
{
	dd_test_refuse_each(t, json_parse_through, NULL);
}

/* ---- The stream --------------------------------------------------------------------------------------------- */

typedef struct json_expected_token
{
	txt_json_token_kind kind;
	size_t offset;
	size_t depth;
	const char* raw;
	size_t text_len;
} json_expected_token;

static void the_stream_reads_tokens_in_document_order(dd_test* t)
{
	static const json_expected_token expected[] = {
		{TXT_JSON_TOKEN_OBJECT, 0, 0, NULL, 0},      {TXT_JSON_TOKEN_KEY, 1, 1, "a", 1},
		{TXT_JSON_TOKEN_ARRAY, 5, 1, NULL, 0},       {TXT_JSON_TOKEN_NUMBER, 6, 2, "1", 0},
		{TXT_JSON_TOKEN_STRING, 8, 2, "x\\n", 2},    {TXT_JSON_TOKEN_END_ARRAY, 13, 1, NULL, 0},
		{TXT_JSON_TOKEN_KEY, 15, 1, "b", 1},         {TXT_JSON_TOKEN_OBJECT, 19, 1, NULL, 0},
		{TXT_JSON_TOKEN_END_OBJECT, 20, 1, NULL, 0}, {TXT_JSON_TOKEN_END_OBJECT, 21, 0, NULL, 0},
		{TXT_JSON_TOKEN_END, 22, 0, NULL, 0},        {TXT_JSON_TOKEN_END, 22, 0, NULL, 0},
	};
	txt_json_reader r;
	txt_json_reader_init(&r, json_cstr("{\"a\":[1,\"x\\n\"],\"b\":{}}"));
	for (size_t i = 0; i < sizeof expected / sizeof expected[0]; ++i)
	{
		txt_json_token token;
		if (!DD_EXPECT_OK(t, txt_json_read(&r, &token, NULL)))
		{
			return;
		}
		const json_expected_token* e = &expected[i];
		DD_EXPECT_EQ_U64(t, e->kind, token.kind);
		DD_EXPECT_EQ_U64(t, e->offset, token.offset);
		DD_EXPECT_EQ_U64(t, e->depth, token.depth);
		if (e->raw != NULL)
		{
			DD_EXPECT_STR(t, e->raw, token.raw);
		}
		if (token.kind == TXT_JSON_TOKEN_STRING || token.kind == TXT_JSON_TOKEN_KEY)
		{
			DD_EXPECT_EQ_U64(t, e->text_len, token.text_len);
		}
		if (token.kind == TXT_JSON_TOKEN_NUMBER)
		{
			DD_EXPECT(t, token.number.is_int && token.number.is_int64 && token.number.is_uint64 &&
			                 !token.number.is_double && token.number.value == 1.0 && token.number.i64 == 1 &&
			                 token.number.u64 == 1);
		}
	}
}

static void a_failure_of_the_stream_is_sticky_and_leaves_the_token_alone(dd_test* t)
{
	txt_json_reader r;
	txt_json_reader_init(&r, json_cstr("[1,]"));
	txt_json_token token;
	DD_EXPECT_OK(t, txt_json_read(&r, &token, NULL));
	DD_EXPECT_OK(t, txt_json_read(&r, &token, NULL));
	DD_EXPECT_EQ_U64(t, TXT_JSON_TOKEN_NUMBER, token.kind);
	for (size_t i = 0; i < 2; ++i)
	{
		dd_error error;
		memset(&error, 0, sizeof error);
		memset(&token, 0xAB, sizeof token);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, txt_json_read(&r, &token, &error));
		DD_EXPECT_STR(t, "Invalid value. at offset 3", dd_string_cstr(error.text));
		DD_EXPECT_EQ_U64(t, 0xAB, ((const uint8_t*)&token)[0]);
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, txt_json_read(&r, &token, NULL));
}

static void a_token_text_too_long_for_the_slice_is_dd_too_small(dd_test* t)
{
	txt_json_reader r;
	txt_json_reader_init(&r, json_cstr("\"a\\u00e9\\n\""));
	txt_json_token token;
	if (!DD_EXPECT_OK(t, txt_json_read(&r, &token, NULL)))
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, TXT_JSON_TOKEN_STRING, token.kind);
	DD_EXPECT_EQ_U64(t, 4, token.text_len);
	uint8_t out[8];
	memset(out, 0x55, sizeof out);
	size_t len = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_json_token_text(&token, dd_slice_u8_make(out, 3), &len));
	DD_EXPECT_EQ_U64(t, 4, len);
	DD_EXPECT_EQ_U64(t, 0x55, out[0]);
	if (DD_EXPECT_OK(t, txt_json_token_text(&token, dd_slice_u8_make(out, 4), &len)))
	{
		DD_EXPECT_BYTES(t, dd_string_bytes((dd_string)DD_STR("a\xC3\xA9\n")), dd_view_u8_make(out, len));
	}
	DD_EXPECT_OK(t, txt_json_read(&r, &token, NULL));
	DD_EXPECT_EQ_U64(t, TXT_JSON_TOKEN_END, token.kind);
}

static const dd_test_case json_cases[] = {
	{"a_valid_document_reads_its_fields", a_valid_document_reads_its_fields},
	{"an_invalid_document_says_what_and_where", an_invalid_document_says_what_and_where},
	{"the_corpora_match_the_golden_file", the_corpora_match_the_golden_file},
	{"the_first_of_duplicate_keys_is_found", the_first_of_duplicate_keys_is_found},
	{"large_documents_and_duplicate_keys_read", large_documents_and_duplicate_keys_read},
	{"nesting_to_the_bound_is_read", nesting_to_the_bound_is_read},
	{"nesting_past_the_bound_is_refused_with_dd_limit", nesting_past_the_bound_is_refused_with_dd_limit},
	{"the_scratch_is_given_back_and_the_output_left_alone_on_failure",
     the_scratch_is_given_back_and_the_output_left_alone_on_failure},
	{"a_fixed_scratch_too_small_is_dd_too_small", a_fixed_scratch_too_small_is_dd_too_small},
	{"the_draft_is_sized_from_the_document", the_draft_is_sized_from_the_document},
	{"a_value_of_another_kind_reads_as_empty", a_value_of_another_kind_reads_as_empty},
	{"the_tree_packs_into_the_callers_buffer", the_tree_packs_into_the_callers_buffer},
	{"a_copy_of_the_block_reads_alike", a_copy_of_the_block_reads_alike},
	{"every_refused_allocation_fails_cleanly", every_refused_allocation_fails_cleanly},
	{"the_stream_reads_tokens_in_document_order", the_stream_reads_tokens_in_document_order},
	{"a_failure_of_the_stream_is_sticky_and_leaves_the_token_alone",
     a_failure_of_the_stream_is_sticky_and_leaves_the_token_alone},
	{"a_token_text_too_long_for_the_slice_is_dd_too_small", a_token_text_too_long_for_the_slice_is_dd_too_small},
};

const dd_test_suite txt_json_suite = {"text.json", json_cases, sizeof json_cases / sizeof json_cases[0]};
