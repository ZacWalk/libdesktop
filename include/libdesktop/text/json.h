// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: JSON read from text a program does not trust, two ways. The reader is a stream: a cursor the caller owns
// that answers one token a call - a value, a key, an object or array opening or closing, the end - and allocates
// nothing. The parser builds on it a tree kept whole, as one packed block (dd.h's dd_pack), read through checked
// accessors. Both accept and refuse what RapidJSON's reader does with its default flags, with the same messages and
// offsets; the one difference is that a document nested deeper than TXT_JSON_MAX_DEPTH is refused. C17 that also
// compiles as C++.

#ifndef LIBDESKTOP_TEXT_JSON_H
#define LIBDESKTOP_TEXT_JSON_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The most arrays and objects open at once in a document. A deeper document is refused with DD_LIMIT, which bounds the
   reader and keeps a hostile document from exhausting anything. */
enum
{
	TXT_JSON_MAX_DEPTH = 512
};

/* The kind of a value. */
typedef enum txt_json_kind
{
	TXT_JSON_NULL,
	TXT_JSON_FALSE,
	TXT_JSON_TRUE,
	TXT_JSON_OBJECT,
	TXT_JSON_ARRAY,
	TXT_JSON_STRING,
	TXT_JSON_NUMBER
} txt_json_kind;

enum
{
	TXT_JSON_KIND_COUNT = 7
};

/* ---- The stream ------------------------------------------------------------------------------------------------ */

/* What a token is. A value's tokens come in document order: an object is OBJECT, then a KEY and its value for each
   member, then END_OBJECT; an array is ARRAY, its elements, then END_ARRAY. END follows the root value. */
typedef enum txt_json_token_kind
{
	TXT_JSON_TOKEN_NULL,
	TXT_JSON_TOKEN_FALSE,
	TXT_JSON_TOKEN_TRUE,
	TXT_JSON_TOKEN_OBJECT,
	TXT_JSON_TOKEN_ARRAY,
	TXT_JSON_TOKEN_STRING,
	TXT_JSON_TOKEN_NUMBER,
	TXT_JSON_TOKEN_KEY,
	TXT_JSON_TOKEN_END_OBJECT,
	TXT_JSON_TOKEN_END_ARRAY,
	TXT_JSON_TOKEN_END
} txt_json_token_kind;

/* A number's value and the ways it can be read: as RapidJSON answers IsInt, IsInt64, IsUint64 and IsDouble. */
typedef struct txt_json_number
{
	double value;   /* as RapidJSON's GetDouble gives it: a double's own value, an integer converted to the nearest */
	int64_t i64;    /* exact, when is_int64 */
	uint64_t u64;   /* exact, when is_uint64 */
	bool is_int;    /* an integer in int32_t's range */
	bool is_int64;  /* an integer in int64_t's range */
	bool is_uint64; /* an integer in uint64_t's range */
	bool is_double; /* it has a fraction or an exponent, or it is an integer beyond 64 bits */
} txt_json_number;

/* One token. Only the fields its kind names are meaningful. Views lie in the text being read. */
typedef struct txt_json_token
{
	txt_json_token_kind kind;
	size_t offset;          /* where it begins in the text: its first byte, a string's opening quote */
	size_t depth;           /* the objects and arrays open around it: 0 for the root and END */
	dd_string raw;          /* STRING and KEY: the bytes between the quotes, escapes as written; NUMBER: its text */
	size_t text_len;        /* STRING and KEY: the bytes of its text once the escapes are decoded */
	txt_json_number number; /* NUMBER */
} txt_json_token;

/* A cursor over a document. Its fields belong to the reader: a caller uses the functions below and never the fields. */
typedef struct txt_json_reader
{
	dd_string text;
	size_t pos;
	size_t depth;
	uint32_t step;
	dd_status fault;     /* DD_OK until a read fails; then every read answers it again */
	const char* message; /* the failure's words: a static string */
	size_t fault_offset;
	bool fault_located;
	size_t empty_close; /* the offset of the bracket that closes an empty object or array, while its END is due */
	uint8_t open[TXT_JSON_MAX_DEPTH]; /* for each open level: 1 an object, 0 an array */
} txt_json_reader;

/* Starts reading text, which holds one JSON value between optional whitespace and must outlive the reader. Writes r. */
void txt_json_reader_init(txt_json_reader* r, dd_string text);

/* The next token of the document, into *token. Text after the root value is refused, except whitespace and what begins
   with a NUL byte, which RapidJSON takes as the end of the text; text inside strings is not checked as UTF-8. A
   malformed document is DD_INVALID_ARGUMENT, and one nested deeper than TXT_JSON_MAX_DEPTH is DD_LIMIT; error (when not
   null) then says "<message> at offset <n>", the words and offset RapidJSON gives. After a failure every read answers
   the same; after END, every read answers END again. On failure *token is untouched. Reads and writes r. */
dd_status txt_json_read(txt_json_reader* r, txt_json_token* token, dd_error* error);

/* The text of a STRING or KEY token, its escapes decoded, written to the start of out with its length in *len: it is
   token->text_len bytes, and DD_TOO_SMALL, writing nothing to out, when out is shorter. Any other token is a caller's
   bug, and stops the program. Reads the text the token lies in. */
dd_status txt_json_token_text(const txt_json_token* token, dd_slice_u8 out, size_t* len);

/* ---- The packed tree --------------------------------------------------------------------------------------------- */

/* The packed tree's identity, in its block's header. */
enum
{
	TXT_JSON_MAGIC = 0x4E4F534A, /* "JSON" */
	TXT_JSON_VERSION = 3
};

/* A value of a tree, by its index among the tree's values. TXT_JSON_NONE is no value. */
typedef uint32_t txt_json_node;
static const txt_json_node TXT_JSON_NONE = UINT32_MAX;

/* A parsed document: one packed block, which begins with this struct. It holds no pointer, and is read through the
   accessors below, which check every index against it. nodes are its values, 24 bytes each; children the indices of
   the values arrays and objects hold, an object's keys and values in pairs; strings follow, each with a zero byte;
   index holds, for each object of eight members or more, its members' positions in the order of their keys. */
typedef struct txt_json
{
	dd_block block;
	uint32_t root;
	uint32_t zero;
	dd_span nodes;
	dd_span children;
	dd_span index;
} txt_json;

/* Parses text into a tree, as txt_json_read reads it, with the same failures and words. The draft is built in scratch,
   which is restored to its mark on success and failure alike: a fixed scratch too small for it is DD_TOO_SMALL, and one
   that cannot grow DD_NO_MEMORY, both without an offset. The tree is packed as pack says (dd.h): into its buffer, else
   from its allocator, else DD_TOO_SMALL with pack->needed the size. The tree keeps its own copy of what it needs from
   text. Writes *out only on success, and then pack->allocated says whether it goes back with dd_block_free. */
dd_status txt_json_parse(dd_string text, dd_arena* scratch, dd_pack* pack, const txt_json** out, dd_error* error);

/* The accessors below read doc, and take any node of it or TXT_JSON_NONE, which txt_json_find answers for a missing
   member. A value of another kind than an accessor reads, or TXT_JSON_NONE, is a document's choice and not a caller's
   bug: the accessor answers an empty string, 0, false or TXT_JSON_NONE, so a document the program does not trust never
   stops it. What stops the program is a caller's bug: a node that is not doc's, or an index past a count. */

/* The root value of doc. */
txt_json_node txt_json_root(const txt_json* doc);

/* The kind of value node is; TXT_JSON_NULL for TXT_JSON_NONE. */
txt_json_kind txt_json_kind_of(const txt_json* doc, txt_json_node node);

/* The text of a string node, with its escapes decoded, or the empty string for any other node. It is valid as long as
   doc is, and a zero byte follows it. */
dd_string txt_json_string(const txt_json* doc, txt_json_node node);

/* Whether node is a string: then *out is its text, as txt_json_string gives it; otherwise *out is empty. */
bool txt_json_get_string(const txt_json* doc, txt_json_node node, dd_string* out);

/* Whether node is true or false: then *out is its value; otherwise *out is false. */
bool txt_json_get_bool(const txt_json* doc, txt_json_node node, bool* out);

/* Whether a number node is an int: its value lies in int32_t's range. False for any other node. */
bool txt_json_is_int(const txt_json* doc, txt_json_node node);

/* Whether a number node is an integer in uint64_t's range. False for any other node. */
bool txt_json_is_uint64(const txt_json* doc, txt_json_node node);

/* Whether a number node is an integer in int64_t's range. False for any other node. */
bool txt_json_is_int64(const txt_json* doc, txt_json_node node);

/* Whether a number node is a double: it has a fraction or an exponent, or it is an integer beyond 64 bits, below
   -2^63 or above 2^64 - 1. False for any other node. */
bool txt_json_is_double(const txt_json* doc, txt_json_node node);

/* The value of a number node that txt_json_is_int64 accepts, exactly; 0 for any other node. */
int64_t txt_json_get_int64(const txt_json* doc, txt_json_node node);

/* The value of a number node that txt_json_is_uint64 accepts, exactly; 0 for any other node. */
uint64_t txt_json_get_uint64(const txt_json* doc, txt_json_node node);

/* The value of a number node as a double, as RapidJSON's GetDouble gives it: a double node's own value, bit for bit,
   and an integer converted to the nearest double; 0 for any other node. */
double txt_json_get_double(const txt_json* doc, txt_json_node node);

/* The number of members of an object node, duplicate keys included; 0 for any other node. */
size_t txt_json_member_count(const txt_json* doc, txt_json_node object);

/* The key of member index of an object node, in the order the document gives them. It is valid as long as doc is. Index
   must be below txt_json_member_count, which is 0 for any other node. */
dd_string txt_json_member_key(const txt_json* doc, txt_json_node object, size_t index);

/* The value of member index of an object node. Index must be below txt_json_member_count. */
txt_json_node txt_json_member_value(const txt_json* doc, txt_json_node object, size_t index);

/* The value of the first member of an object node whose key is key, byte for byte, as RapidJSON's FindMember finds it;
   TXT_JSON_NONE when no member has that key or node is not an object. An object of eight members or more is searched
   through its index, in time logarithmic in its members. Reads key. */
txt_json_node txt_json_find(const txt_json* doc, txt_json_node object, dd_string key);

/* The number of elements of an array node; 0 for any other node. */
size_t txt_json_element_count(const txt_json* doc, txt_json_node array);

/* Element index of an array node. Index must be below txt_json_element_count. */
txt_json_node txt_json_element(const txt_json* doc, txt_json_node array, size_t index);

#ifdef __cplusplus
}
#endif

#endif
