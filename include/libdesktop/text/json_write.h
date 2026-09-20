// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: JSON written as it is built, into storage the caller passes: a tool's structured answer, a set of counters.
// It writes the bytes RapidJSON's Writer writes - the same commas and colons, the same escapes, the same spelling of
// every number - and it never allocates. Where RapidJSON's writer grows without limit, this one has two bounds: a
// document that does not fit its storage finishes with DD_TOO_SMALL, and nesting deeper than TXT_JSON_WRITER_MAX_DEPTH
// finishes with DD_LIMIT. A call out of order is a caller bug and stops the program (LD_CHECK): a key outside an object
// or where a value is due, a value where a key is due, a key where a value is due, a second root value, an end with
// nothing open or one that does not match the innermost level, an object ended on a key with no value, and a finish
// with an object or array still open. RapidJSON asserts many of these, in debug builds only, and silently accepts a key
// outside an object or in an array, a string where a key is due, and a key where a value is due; it also returns an
// unfinished document without complaint. Malformed input is a status: raw JSON holding a NUL byte is refused with
// DD_INVALID_ARGUMENT, where RapidJSON asserts it. C17 that also compiles as C++.

#ifndef LIBDESKTOP_TEXT_JSON_WRITE_H
#define LIBDESKTOP_TEXT_JSON_WRITE_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The most objects and arrays open at once. A deeper nesting finishes with DD_LIMIT. */
enum
{
	TXT_JSON_WRITER_MAX_DEPTH = 128
};

/* One open object or array: the values it holds so far, a key and its value counting as two, and whether it is an
   array. */
typedef struct txt_json_level
{
	size_t values;
	bool in_array;
} txt_json_level;

/* A document being written. Its fields belong to the writer: a caller uses the functions below and never the fields. */
typedef struct txt_json_writer
{
	dd_writer document; /* the storage, written from its start; what does not fit is dropped */
	size_t length;      /* the bytes the document takes so far, those that did not fit too */
	size_t depth;       /* the objects and arrays open now, those past the limit counted too */
	bool has_root;      /* a root value has been started */
	dd_status fault;    /* what stopped the document: DD_OK, DD_LIMIT or DD_INVALID_ARGUMENT */
	txt_json_level levels[TXT_JSON_WRITER_MAX_DEPTH]; /* the open levels; those past the limit are not kept */
} txt_json_writer;

/* Starts a document in storage. The writer keeps a view of storage, which must outlive every call made on w.
   Writes w. */
void txt_json_writer_init(txt_json_writer* w, dd_slice_u8 storage);

/* Opens an object as the next value. Writes w. */
void txt_json_writer_object(txt_json_writer* w);

/* Closes the innermost object. Writes w. */
void txt_json_writer_end_object(txt_json_writer* w);

/* Opens an array as the next value. Writes w. */
void txt_json_writer_array(txt_json_writer* w);

/* Closes the innermost array. Writes w. */
void txt_json_writer_end_array(txt_json_writer* w);

/* The name of the next member of an object. The next value in that object is its value. Reads key, writes w. */
void txt_json_writer_key(txt_json_writer* w, dd_string key);

/* A string value, its bytes escaped as RapidJSON's writer escapes them: the quote and the backslash, \b \f \n \r \t,
   and \u00XX for every other control character. Every other byte is copied as it is - '/', DEL and the bytes of 0x80
   and above included - and the text is not checked as UTF-8. Reads value, writes w. */
void txt_json_writer_text(txt_json_writer* w, dd_string value);

/* A number value, spelled as RapidJSON's writer spells a double. A number that is not finite has no JSON spelling and
   is written as null. Writes w. */
void txt_json_writer_number(txt_json_writer* w, double value);

/* An integer value in decimal, from the most negative int64 to the most positive. Writes w. */
void txt_json_writer_integer(txt_json_writer* w, int64_t value);

/* The value true or false. Writes w. */
void txt_json_writer_boolean(txt_json_writer* w, bool value);

/* The value null. Writes w. */
void txt_json_writer_null(txt_json_writer* w);

/* A value that is JSON already. Its bytes are copied as they are, as RapidJSON's RawValue copies them, and nothing
   checks that they hold one well-formed value. Bytes holding a NUL are not JSON: the document then finishes with
   DD_INVALID_ARGUMENT, and those bytes are not copied. Reads json, writes w. */
void txt_json_writer_raw(txt_json_writer* w, dd_string json);

/* A member written at once: its key, then its value as text, number, integer or boolean. These are the named helpers
   a JSON writer offers. Reads key and value, writes w. */
void txt_json_writer_member_text(txt_json_writer* w, dd_string key, dd_string value);
void txt_json_writer_member_number(txt_json_writer* w, dd_string key, double value);
void txt_json_writer_member_integer(txt_json_writer* w, dd_string key, int64_t value);
void txt_json_writer_member_boolean(txt_json_writer* w, dd_string key, bool value);

/* The bytes the document takes so far, those that did not fit included, so a caller whose storage was short learns how
   much it needs: a document of n bytes writes length n. It is exact unless the document stopped at the nesting limit,
   after which the writer stops counting. Reads w. */
size_t txt_json_writer_length(const txt_json_writer* w);

/* Ends the document and answers its status. DD_OK means the document is whole and fit, and text holds it: a view of the
   storage, valid as long as the storage is. Otherwise the status names what stopped the document - DD_LIMIT first,
   then DD_INVALID_ARGUMENT, then DD_TOO_SMALL when the storage was short - and text holds the bytes that fitted, which
   are a prefix of the document and not a document. Reads w, writes text. */
dd_status txt_json_writer_finish(const txt_json_writer* w, dd_string* text);

#ifdef __cplusplus
}
#endif

#endif
