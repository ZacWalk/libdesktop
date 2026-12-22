// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the base64 suite. The RFC 4648 vectors, a corpus of valid and invalid text with its decoded bytes, round
// trips of every length and of random bytes, the sizes the functions report, and what a too-small output leaves.

#include "text_tests.h"

#include <string.h>

/* The base64 text of bytes into out, which must be the size the size function names. */
static dd_string b64_encode(dd_test* t, const dd_view_u8 bytes, const dd_slice_u8 out)
{
	size_t written = 0;
	const size_t size = txt_base64_encoded_size(bytes.len);
	if (!DD_EXPECT(t, size <= out.len) ||
	    !DD_EXPECT_OK(t, txt_base64_encode(bytes, dd_slice_u8_make(out.p, size), &written)))
	{
		return dd_string_make(NULL, 0);
	}
	DD_EXPECT_EQ_U64(t, size, written);
	return dd_string_make(out.p, written);
}

/* The bytes text decodes to into out, which must be the size the size function names. */
static dd_view_u8 b64_decode(dd_test* t, const dd_string text, const dd_slice_u8 out)
{
	size_t written = 0;
	const size_t size = txt_base64_decoded_size(text);
	if (!DD_EXPECT(t, size <= out.len) ||
	    !DD_EXPECT_OK(t, txt_base64_decode(text, dd_slice_u8_make(out.p, size), &written)))
	{
		return dd_view_u8_make(NULL, 0);
	}
	DD_EXPECT_EQ_U64(t, size, written);
	return dd_view_u8_make(out.p, written);
}

static void the_rfc_4648_vectors_encode_and_decode(dd_test* t)
{
	static const struct
	{
		dd_string plain;
		dd_string encoded;
	} vectors[] = {
		{DD_STR(""), DD_STR("")},
		{DD_STR("f"), DD_STR("Zg==")},
		{DD_STR("fo"), DD_STR("Zm8=")},
		{DD_STR("foo"), DD_STR("Zm9v")},
		{DD_STR("foob"), DD_STR("Zm9vYg==")},
		{DD_STR("fooba"), DD_STR("Zm9vYmE=")},
		{DD_STR("foobar"), DD_STR("Zm9vYmFy")},
	};
	uint8_t out[64];
	for (size_t i = 0; i < sizeof vectors / sizeof vectors[0]; ++i)
	{
		const dd_string encoded = b64_encode(t, dd_string_bytes(vectors[i].plain), dd_slice_u8_make(out, sizeof out));
		DD_EXPECT_BYTES(t, dd_string_bytes(vectors[i].encoded), dd_string_bytes(encoded));
		const dd_view_u8 decoded = b64_decode(t, vectors[i].encoded, dd_slice_u8_make(out, sizeof out));
		DD_EXPECT_BYTES(t, dd_string_bytes(vectors[i].plain), decoded);
	}
	DD_EXPECT_BYTES(t, dd_string_bytes((dd_string)DD_STR("f")),
	                b64_decode(t, (dd_string)DD_STR("Zg"), dd_slice_u8_make(out, sizeof out)));
	DD_EXPECT_BYTES(t, dd_string_bytes((dd_string)DD_STR("fo")),
	                b64_decode(t, (dd_string)DD_STR("Zm8"), dd_slice_u8_make(out, sizeof out)));
}

/* Decoding reads both alphabets in groups of four, passing over white space; a last group of two or three gives one or
   two bytes, and may be padded. */
static void a_corpus_of_valid_text_decodes_to_its_bytes(dd_test* t)
{
	static const struct
	{
		dd_string text;
		dd_string bytes;
	} cases[] = {
		{DD_STR(""), DD_STR("")},
		{DD_STR("Zg=="), DD_STR("f")},
		{DD_STR("Zm8="), DD_STR("fo")},
		{DD_STR("Zm9vYmF"), DD_STR("fooba")},
		{DD_STR("Zm9vYm"), DD_STR("foob")},
		{DD_STR("Zm 9v"), DD_STR("foo")},
		{DD_STR("Zm9v\n"), DD_STR("foo")},
		{DD_STR("Zm9v\r\nYmFy\r\n"), DD_STR("foobar")},
		{DD_STR("\tZg = =\n"), DD_STR("f")},
		{DD_STR("   "), DD_STR("")},
		{DD_STR("+/=="), DD_STR("\xFB")},
		{DD_STR("+/+/"), DD_STR("\xFB\xFF\xBF")},
		{DD_STR("-_-_"), DD_STR("\xFB\xFF\xBF")},
		{DD_STR("----"), DD_STR("\xFB\xEF\xBE")},
		{DD_STR("____"), DD_STR("\xFF\xFF\xFF")},
		{DD_STR("Zh=="), DD_STR("f")},
		{DD_STR("Zm9vYmFyYmF6cXV4"), DD_STR("foobarbazqux")},
		{DD_STR("Zm9vYmFyYmF6cXV"), DD_STR("foobarbazqu")},
	};
	uint8_t out[64];
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		DD_EXPECT_EQ_U64(t, cases[i].bytes.len, txt_base64_decoded_size(cases[i].text));
		DD_EXPECT_BYTES(t, dd_string_bytes(cases[i].bytes),
		                b64_decode(t, cases[i].text, dd_slice_u8_make(out, sizeof out)));
	}
}

/* Text that is not base64 is refused whole, not decoded up to the fault. */
static void text_that_is_not_base64_is_refused(dd_test* t)
{
	static const dd_string cases[] = {
		DD_STR("Z"),
		DD_STR("ZZZZZ"),
		DD_STR("Zm9v="),
		DD_STR("Zm9=v"),
		DD_STR("="),
		DD_STR("=="),
		DD_STR("a=b"),
		DD_STR("Zm9v!"),
		DD_STR("Zm9v\xFF"),
		DD_STR("Zm9v\x80YmFy"),
		DD_STR("Zm9v\0YmFy"),
		DD_STR("\0"),
		DD_STR("\xC3\xBF\xC3\xBF"),
		DD_STR("Zg==="),
		DD_STR("Zm8=="),
		DD_STR("Zg==Zg=="),
		DD_STR("Zg\v=="),
		DD_STR("Zm9v.YmFy"),
	};
	uint8_t out[64];
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		memset(out, 0xAA, sizeof out);
		size_t written = 0x5EED;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 txt_base64_decode(cases[i], dd_slice_u8_make(out, sizeof out), &written));
		DD_EXPECT_EQ_U64(t, 0, written);
		DD_EXPECT_EQ_U64(t, 0xAA, out[0]);
	}
}

static void every_length_and_random_bytes_round_trip(dd_test* t)
{
	uint8_t data[320];
	uint8_t text[512];
	uint8_t back[320] = {0};
	for (size_t length = 0; length < 64; ++length)
	{
		for (size_t i = 0; i < length; ++i)
		{
			data[i] = (uint8_t)((i * 61u + 7u) & 0xFF);
		}
		const dd_string encoded = b64_encode(t, dd_view_u8_make(data, length), dd_slice_u8_make(text, sizeof text));
		DD_EXPECT_EQ_U64(t, (length + 2) / 3 * 4, encoded.len);
		DD_EXPECT_BYTES(t, dd_view_u8_make(data, length), b64_decode(t, encoded, dd_slice_u8_make(back, sizeof back)));
	}
	txt_rng rng = {0x2545F4914F6CDD1D};
	for (size_t length = 0; length <= 300; ++length)
	{
		for (size_t i = 0; i < length; ++i)
		{
			data[i] = (uint8_t)txt_rng_below(&rng, 256);
		}
		const dd_string encoded = b64_encode(t, dd_view_u8_make(data, length), dd_slice_u8_make(text, sizeof text));
		DD_EXPECT_BYTES(t, dd_view_u8_make(data, length), b64_decode(t, encoded, dd_slice_u8_make(back, sizeof back)));
	}
	for (size_t i = 0; i < 256; ++i)
	{
		data[i] = (uint8_t)i;
	}
	const dd_string all = b64_encode(t, dd_view_u8_make(data, 256), dd_slice_u8_make(text, sizeof text));
	DD_EXPECT_BYTES(t, dd_view_u8_make(data, 256), b64_decode(t, all, dd_slice_u8_make(back, sizeof back)));
	DD_EXPECT_STR(t, "TQ==", b64_encode(t, dd_string_bytes((dd_string)DD_STR("M")), dd_slice_u8_make(text, 8)));
	DD_EXPECT_STR(t, "TWE=", b64_encode(t, dd_string_bytes((dd_string)DD_STR("Ma")), dd_slice_u8_make(text, 8)));
	DD_EXPECT_STR(t, "TWFu", b64_encode(t, dd_string_bytes((dd_string)DD_STR("Man")), dd_slice_u8_make(text, 8)));
	DD_EXPECT_STR(t, "", b64_encode(t, dd_view_u8_make(NULL, 0), dd_slice_u8_make(text, 8)));
}

static void a_too_small_output_writes_nothing_and_says_what_it_needs(dd_test* t)
{
	uint8_t small[16];
	size_t written = 0x5EED;
	memset(small, 0xAA, sizeof small);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_base64_decode((dd_string)DD_STR("Zm9vYmFy"), dd_slice_u8_make(small, 5), &written));
	DD_EXPECT_EQ_U64(t, 6, written);
	DD_EXPECT_EQ_U64(t, 0xAA, small[0]);

	written = 0x5EED;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_base64_encode(dd_string_bytes((dd_string)DD_STR("foob")), dd_slice_u8_make(small, 7),
	                                   &written));
	DD_EXPECT_EQ_U64(t, 8, written);
	DD_EXPECT_EQ_U64(t, 0xAA, small[0]);

	for (size_t length = 0; length <= 30; ++length)
	{
		DD_EXPECT_EQ_U64(t, (length + 2) / 3 * 4, txt_base64_encoded_size(length));
	}
	DD_EXPECT_EQ_U64(t, SIZE_MAX, txt_base64_encoded_size(SIZE_MAX));
}

static const dd_test_case base64_cases[] = {
	{"the_rfc_4648_vectors_encode_and_decode", the_rfc_4648_vectors_encode_and_decode},
	{"a_corpus_of_valid_text_decodes_to_its_bytes", a_corpus_of_valid_text_decodes_to_its_bytes},
	{"text_that_is_not_base64_is_refused", text_that_is_not_base64_is_refused},
	{"every_length_and_random_bytes_round_trip", every_length_and_random_bytes_round_trip},
	{"a_too_small_output_writes_nothing_and_says_what_it_needs",
     a_too_small_output_writes_nothing_and_says_what_it_needs},
};

const dd_test_suite txt_base64_suite = {"text.base64", base64_cases, sizeof base64_cases / sizeof base64_cases[0]};
