// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: JSON read: a pull reader that answers one token a call, reading text as RapidJSON's reader does with its
// default flags, with a stack of open levels bounded by TXT_JSON_MAX_DEPTH; and the parser that builds on it a tree
// kept as one packed block: a flat array of node records, the children of objects and arrays, and the text of strings
// and keys, all read through checked accessors.

#include "libdesktop/text/json.h"
#include "txt_internal.h"

#include <float.h>
#include <stdio.h>
#include <string.h>

/* The classes a number answers to: the queries RapidJSON answers with IsInt, IsInt64, IsUint64 and IsDouble. */
enum
{
	TXT_JSON_CLASS_INT = 1,
	TXT_JSON_CLASS_INT64 = 2,
	TXT_JSON_CLASS_UINT64 = 4,
	TXT_JSON_CLASS_DOUBLE = 8,
};

/* One value. A number keeps its integer, or the bits of its double, in bits, and its classes in flags. A string keeps
   its text's place in first and count. An object and an array keep the run of their children in first and count, and an
   object's children are its keys and values in pairs. While a tree is drafted, a string keeps where its raw bytes start
   in the input in bits, their length in first and its decoded length in count. */
typedef struct txt_json_node_rec
{
	uint64_t bits;
	uint32_t kind;
	uint32_t flags;
	uint32_t first;
	uint32_t count;
} txt_json_node_rec;
_Static_assert(sizeof(txt_json_node_rec) == 24, "a node record is 24 bytes, with no padding");

_Static_assert(sizeof(txt_json) == 48, "the document's struct is 48 bytes, with no padding");

/* An object of this many members or more is given an index of its keys, so finding a member is a binary search. */
enum
{
	TXT_JSON_INDEX_MIN = 8
};

/* A position in the input. Peeking at the end, or at a NUL byte, answers 0, as RapidJSON's memory stream does. */
typedef struct txt_json_cursor
{
	dd_string in;
	size_t pos;
} txt_json_cursor;

/* Where the decoded bytes of a string go: a buffer while it has one and room, and always a count of the bytes. */
typedef struct txt_json_out
{
	uint8_t* p;
	size_t cap;
	size_t n;
} txt_json_out;

/* The failure a parse stops at: its status, its English message and, when located, the byte offset it happened at. */
typedef struct txt_json_fault
{
	dd_status status;
	const char* message;
	size_t offset;
	bool located;
} txt_json_fault;

/* The places a reader can be in: before the root; where a value, a key, or the colon after a key is due; after a value;
   at the close of an empty object or array, whose token is due; and done. RapidJSON's recursive reader keeps the same
   place on its call stack. */
typedef enum txt_json_step
{
	TXT_JSON_STEP_START,
	TXT_JSON_STEP_VALUE,
	TXT_JSON_STEP_KEY,
	TXT_JSON_STEP_COLON,
	TXT_JSON_STEP_AFTER,
	TXT_JSON_STEP_EMPTY,
	TXT_JSON_STEP_DONE,
} txt_json_step;

/* An open array or object of a tree being drafted: whether it is an object, and where its children begin among the
   pending values. */
typedef struct txt_json_frame
{
	bool is_object;
	size_t base;
} txt_json_frame;

/* The draft a parse builds in the scratch arena: growable arrays of nodes, pending values, children and open frames. */
typedef struct txt_json_build
{
	dd_arena* scratch;
	dd_string input;
	txt_json_node_rec* nodes;
	size_t node_count;
	size_t node_cap;
	uint32_t* pending;
	size_t pending_count;
	size_t pending_cap;
	uint32_t* children;
	size_t children_count;
	size_t children_cap;
	txt_json_frame* frames;
	size_t frame_count;
	size_t frame_cap;
} txt_json_build;

/* What the packer lays out: a complete draft. */
typedef struct txt_json_draft
{
	dd_string input;
	const txt_json_node_rec* nodes;
	size_t node_count;
	const uint32_t* children;
	size_t children_count;
	uint32_t root;
} txt_json_draft;

/* The powers of ten from 1e0 to 1e308, as literals, which the compiler rounds to the nearest double, as RapidJSON's
   table holds them. */
static const double txt_json_pow10_table[309] = {
	1e+0,   1e+1,   1e+2,   1e+3,   1e+4,   1e+5,   1e+6,   1e+7,   1e+8,   1e+9,   1e+10,  1e+11,  1e+12,  1e+13,
	1e+14,  1e+15,  1e+16,  1e+17,  1e+18,  1e+19,  1e+20,  1e+21,  1e+22,  1e+23,  1e+24,  1e+25,  1e+26,  1e+27,
	1e+28,  1e+29,  1e+30,  1e+31,  1e+32,  1e+33,  1e+34,  1e+35,  1e+36,  1e+37,  1e+38,  1e+39,  1e+40,  1e+41,
	1e+42,  1e+43,  1e+44,  1e+45,  1e+46,  1e+47,  1e+48,  1e+49,  1e+50,  1e+51,  1e+52,  1e+53,  1e+54,  1e+55,
	1e+56,  1e+57,  1e+58,  1e+59,  1e+60,  1e+61,  1e+62,  1e+63,  1e+64,  1e+65,  1e+66,  1e+67,  1e+68,  1e+69,
	1e+70,  1e+71,  1e+72,  1e+73,  1e+74,  1e+75,  1e+76,  1e+77,  1e+78,  1e+79,  1e+80,  1e+81,  1e+82,  1e+83,
	1e+84,  1e+85,  1e+86,  1e+87,  1e+88,  1e+89,  1e+90,  1e+91,  1e+92,  1e+93,  1e+94,  1e+95,  1e+96,  1e+97,
	1e+98,  1e+99,  1e+100, 1e+101, 1e+102, 1e+103, 1e+104, 1e+105, 1e+106, 1e+107, 1e+108, 1e+109, 1e+110, 1e+111,
	1e+112, 1e+113, 1e+114, 1e+115, 1e+116, 1e+117, 1e+118, 1e+119, 1e+120, 1e+121, 1e+122, 1e+123, 1e+124, 1e+125,
	1e+126, 1e+127, 1e+128, 1e+129, 1e+130, 1e+131, 1e+132, 1e+133, 1e+134, 1e+135, 1e+136, 1e+137, 1e+138, 1e+139,
	1e+140, 1e+141, 1e+142, 1e+143, 1e+144, 1e+145, 1e+146, 1e+147, 1e+148, 1e+149, 1e+150, 1e+151, 1e+152, 1e+153,
	1e+154, 1e+155, 1e+156, 1e+157, 1e+158, 1e+159, 1e+160, 1e+161, 1e+162, 1e+163, 1e+164, 1e+165, 1e+166, 1e+167,
	1e+168, 1e+169, 1e+170, 1e+171, 1e+172, 1e+173, 1e+174, 1e+175, 1e+176, 1e+177, 1e+178, 1e+179, 1e+180, 1e+181,
	1e+182, 1e+183, 1e+184, 1e+185, 1e+186, 1e+187, 1e+188, 1e+189, 1e+190, 1e+191, 1e+192, 1e+193, 1e+194, 1e+195,
	1e+196, 1e+197, 1e+198, 1e+199, 1e+200, 1e+201, 1e+202, 1e+203, 1e+204, 1e+205, 1e+206, 1e+207, 1e+208, 1e+209,
	1e+210, 1e+211, 1e+212, 1e+213, 1e+214, 1e+215, 1e+216, 1e+217, 1e+218, 1e+219, 1e+220, 1e+221, 1e+222, 1e+223,
	1e+224, 1e+225, 1e+226, 1e+227, 1e+228, 1e+229, 1e+230, 1e+231, 1e+232, 1e+233, 1e+234, 1e+235, 1e+236, 1e+237,
	1e+238, 1e+239, 1e+240, 1e+241, 1e+242, 1e+243, 1e+244, 1e+245, 1e+246, 1e+247, 1e+248, 1e+249, 1e+250, 1e+251,
	1e+252, 1e+253, 1e+254, 1e+255, 1e+256, 1e+257, 1e+258, 1e+259, 1e+260, 1e+261, 1e+262, 1e+263, 1e+264, 1e+265,
	1e+266, 1e+267, 1e+268, 1e+269, 1e+270, 1e+271, 1e+272, 1e+273, 1e+274, 1e+275, 1e+276, 1e+277, 1e+278, 1e+279,
	1e+280, 1e+281, 1e+282, 1e+283, 1e+284, 1e+285, 1e+286, 1e+287, 1e+288, 1e+289, 1e+290, 1e+291, 1e+292, 1e+293,
	1e+294, 1e+295, 1e+296, 1e+297, 1e+298, 1e+299, 1e+300, 1e+301, 1e+302, 1e+303, 1e+304, 1e+305, 1e+306, 1e+307,
	1e+308,
};

/* ---- The cursor ---------------------------------------------------------------------------------------------- */

static uint8_t txt_json_peek(const txt_json_cursor* c)
{
	return c->pos < c->in.len ? c->in.p[c->pos] : 0;
}

static uint8_t txt_json_take(txt_json_cursor* c)
{
	const uint8_t b = txt_json_peek(c);
	if (c->pos < c->in.len)
	{
		++c->pos;
	}
	return b;
}

static bool txt_json_consume(txt_json_cursor* c, uint8_t expect)
{
	if (txt_json_peek(c) != expect)
	{
		return false;
	}
	++c->pos;
	return true;
}

static bool txt_json_is_space(uint8_t b)
{
	return b == ' ' || b == '\n' || b == '\r' || b == '\t';
}

static bool txt_json_is_digit(uint8_t b)
{
	return b >= '0' && b <= '9';
}

static void txt_json_skip_space(txt_json_cursor* c)
{
	while (txt_json_is_space(txt_json_peek(c)))
	{
		++c->pos;
	}
}

/* ---- Faults ---------------------------------------------------------------------------------------------------- */

static bool txt_json_fail(txt_json_fault* f, dd_status status, const char* message, size_t offset)
{
	f->status = status;
	f->message = message;
	f->offset = offset;
	f->located = true;
	return false;
}

/* A failure of the scratch arena: too small when it is a fixed block, which cannot grow, out of memory otherwise. */
static bool txt_json_memory(const dd_arena* scratch, txt_json_fault* f)
{
	const bool fixed = scratch->chunk_size == 0;
	f->status = fixed ? DD_TOO_SMALL : DD_NO_MEMORY;
	f->message = fixed ? "scratch storage is too small for the document" : "out of memory";
	f->located = false;
	return false;
}

/* ---- Strings --------------------------------------------------------------------------------------------------- */

/* The byte a simple escape after a backslash stands for, or 0 for a byte that is not one of them. */
static uint8_t txt_json_escape(uint8_t e)
{
	switch (e)
	{
	case '"': return '"';
	case '\\': return '\\';
	case '/': return '/';
	case 'b': return '\b';
	case 'f': return '\f';
	case 'n': return '\n';
	case 'r': return '\r';
	case 't': return '\t';
	default: return 0;
	}
}

static void txt_json_put(txt_json_out* out, uint8_t b)
{
	if (out->p != NULL && out->n < out->cap)
	{
		out->p[out->n] = b;
	}
	++out->n;
}

/* The UTF-8 bytes of a code point, as RapidJSON's UTF-8 encoding writes them. */
static void txt_json_put_code_point(txt_json_out* out, uint32_t cp)
{
	if (cp <= 0x7F)
	{
		txt_json_put(out, (uint8_t)cp);
	}
	else if (cp <= 0x7FF)
	{
		txt_json_put(out, (uint8_t)(0xC0 | ((cp >> 6) & 0xFF)));
		txt_json_put(out, (uint8_t)(0x80 | (cp & 0x3F)));
	}
	else if (cp <= 0xFFFF)
	{
		txt_json_put(out, (uint8_t)(0xE0 | ((cp >> 12) & 0xFF)));
		txt_json_put(out, (uint8_t)(0x80 | ((cp >> 6) & 0x3F)));
		txt_json_put(out, (uint8_t)(0x80 | (cp & 0x3F)));
	}
	else
	{
		txt_json_put(out, (uint8_t)(0xF0 | ((cp >> 18) & 0xFF)));
		txt_json_put(out, (uint8_t)(0x80 | ((cp >> 12) & 0x3F)));
		txt_json_put(out, (uint8_t)(0x80 | ((cp >> 6) & 0x3F)));
		txt_json_put(out, (uint8_t)(0x80 | (cp & 0x3F)));
	}
}

/* The four hex digits of a \u escape. A bad digit is reported at the backslash that began the escape. */
static bool txt_json_hex4(txt_json_cursor* c, size_t escape_at, uint32_t* out, txt_json_fault* f)
{
	uint32_t cp = 0;
	for (int i = 0; i < 4; ++i)
	{
		const uint8_t b = txt_json_peek(c);
		uint32_t digit;
		if (txt_json_is_digit(b))
		{
			digit = (uint32_t)(b - '0');
		}
		else if (b >= 'A' && b <= 'F')
		{
			digit = (uint32_t)(b - 'A' + 10);
		}
		else if (b >= 'a' && b <= 'f')
		{
			digit = (uint32_t)(b - 'a' + 10);
		}
		else
		{
			return txt_json_fail(f, DD_INVALID_ARGUMENT, "Incorrect hex digit after \\u escape in string.", escape_at);
		}
		cp = cp * 16 + digit;
		++c->pos;
	}
	*out = cp;
	return true;
}

/* Reads a string whose opening quote has been taken, through its closing quote, as RapidJSON's string parser reads it:
   escapes are decoded, other bytes copied, and a control byte refused. The decoded bytes go to out, which counts them
   whether or not it has a buffer, and the cursor is left after the closing quote. */
static bool txt_json_scan_string(txt_json_cursor* c, txt_json_out* out, txt_json_fault* f)
{
	for (;;)
	{
		const uint8_t b = txt_json_peek(c);
		if (b == '\\')
		{
			const size_t escape_at = c->pos;
			uint32_t cp = 0;
			uint32_t low = 0;
			uint8_t simple;
			++c->pos;
			simple = txt_json_escape(txt_json_peek(c));
			if (simple != 0)
			{
				++c->pos;
				txt_json_put(out, simple);
			}
			else if (txt_json_peek(c) == 'u')
			{
				++c->pos;
				if (!txt_json_hex4(c, escape_at, &cp, f))
				{
					return false;
				}
				if (cp >= 0xD800 && cp <= 0xDFFF)
				{
					if (cp > 0xDBFF)
					{
						return txt_json_fail(f, DD_INVALID_ARGUMENT, "The surrogate pair in string is invalid.",
						                     escape_at);
					}
					if (!txt_json_consume(c, '\\') || !txt_json_consume(c, 'u'))
					{
						return txt_json_fail(f, DD_INVALID_ARGUMENT, "The surrogate pair in string is invalid.",
						                     escape_at);
					}
					if (!txt_json_hex4(c, escape_at, &low, f))
					{
						return false;
					}
					if (low < 0xDC00 || low > 0xDFFF)
					{
						return txt_json_fail(f, DD_INVALID_ARGUMENT, "The surrogate pair in string is invalid.",
						                     escape_at);
					}
					cp = (((cp - 0xD800) << 10) | (low - 0xDC00)) + 0x10000;
				}
				txt_json_put_code_point(out, cp);
			}
			else
			{
				return txt_json_fail(f, DD_INVALID_ARGUMENT, "Invalid escape character in string.", escape_at);
			}
		}
		else if (b == '"')
		{
			++c->pos;
			return true;
		}
		else if (b < 0x20)
		{
			if (b == 0)
			{
				return txt_json_fail(f, DD_INVALID_ARGUMENT, "Missing a closing quotation mark in string.", c->pos);
			}
			return txt_json_fail(f, DD_INVALID_ARGUMENT, "Invalid encoding in string.", c->pos);
		}
		else
		{
			++c->pos;
			txt_json_put(out, b);
		}
	}
}

/* Reads the rest of a literal whose first letter the caller has taken. A mismatch is reported at the byte that
   differs. */
static bool txt_json_scan_rest(txt_json_cursor* c, const char* rest, txt_json_fault* f)
{
	for (const char* r = rest; *r != '\0'; ++r)
	{
		if (!txt_json_consume(c, (uint8_t)*r))
		{
			return txt_json_fail(f, DD_INVALID_ARGUMENT, "Invalid value.", c->pos);
		}
	}
	return true;
}

/* ---- Numbers --------------------------------------------------------------------------------------------------- */

/* The classes of a number follow its value, however it was read, as RapidJSON's constructors give them. */
static uint32_t txt_json_unsigned_class(uint64_t value)
{
	uint32_t classes = TXT_JSON_CLASS_UINT64;
	if (value <= UINT64_C(0x7FFFFFFFFFFFFFFF))
	{
		classes |= TXT_JSON_CLASS_INT64;
	}
	if (value <= UINT32_C(0x7FFFFFFF))
	{
		classes |= TXT_JSON_CLASS_INT;
	}
	return classes;
}

static uint32_t txt_json_negative_class(int64_t value)
{
	uint32_t classes = TXT_JSON_CLASS_INT64;
	if (value >= INT32_MIN)
	{
		classes |= TXT_JSON_CLASS_INT;
	}
	return classes;
}

static double txt_json_pow10(int64_t n)
{
	LD_CHECK(n >= 0 && n <= 308);
	return txt_json_pow10_table[(size_t)n];
}

static double txt_json_fast_path(double significand, int64_t exp)
{
	if (exp < -308)
	{
		return 0.0;
	}
	if (exp >= 0)
	{
		return significand * txt_json_pow10(exp);
	}
	return significand / txt_json_pow10(-exp);
}

/* The normal-precision conversion of RapidJSON's reader. A power below -308 is applied in two steps, so that each step
   stays within the table of powers of ten. */
static double txt_json_strtod_normal(double d, int64_t p)
{
	if (p < -308)
	{
		d = txt_json_fast_path(d, -308);
		d = txt_json_fast_path(d, p + 308);
	}
	else
	{
		d = txt_json_fast_path(d, p);
	}
	return d;
}

static uint64_t txt_json_double_bits(double d)
{
	uint64_t bits;
	memcpy(&bits, &d, sizeof bits);
	return bits;
}

static double txt_json_bits_double(uint64_t bits)
{
	double d;
	memcpy(&d, &bits, sizeof d);
	return d;
}

static int64_t txt_json_bits_i64(uint64_t bits)
{
	if (bits <= UINT64_C(0x7FFFFFFFFFFFFFFF))
	{
		return (int64_t)bits;
	}
	return -(int64_t)(~bits) - 1;
}

/* Reads a number as RapidJSON's ParseNumber does with its default flags: an integer that fits 64 bits stays exact, and
   anything with a fraction or an exponent, or too large for 64 bits, is a double converted by the normal-precision
   algorithm. The grammar is strict: a leading zero ends the number, and a lone minus is invalid. */
static bool txt_json_scan_number(txt_json_cursor* c, uint64_t* bits, uint32_t* flags, txt_json_fault* f)
{
	const size_t start = c->pos;
	const bool minus = txt_json_consume(c, '-');
	uint32_t i = 0;
	uint64_t i64 = 0;
	bool use64 = false;
	bool use_double = false;
	int32_t significant = 0;
	int64_t exp_frac = 0;
	int64_t exp = 0;
	double d = 0.0;

	if (txt_json_peek(c) == '0')
	{
		++c->pos;
	}
	else if (txt_json_peek(c) >= '1' && txt_json_peek(c) <= '9')
	{
		i = (uint32_t)(txt_json_take(c) - '0');
		if (minus)
		{
			while (txt_json_is_digit(txt_json_peek(c)))
			{
				if (i > 214748364u || (i == 214748364u && txt_json_peek(c) > '8'))
				{
					i64 = i;
					use64 = true;
					break;
				}
				i = i * 10 + (uint32_t)(txt_json_take(c) - '0');
				++significant;
			}
		}
		else
		{
			while (txt_json_is_digit(txt_json_peek(c)))
			{
				if (i > 429496729u || (i == 429496729u && txt_json_peek(c) > '5'))
				{
					i64 = i;
					use64 = true;
					break;
				}
				i = i * 10 + (uint32_t)(txt_json_take(c) - '0');
				++significant;
			}
		}
	}
	else
	{
		return txt_json_fail(f, DD_INVALID_ARGUMENT, "Invalid value.", c->pos);
	}

	if (use64)
	{
		if (minus)
		{
			while (txt_json_is_digit(txt_json_peek(c)))
			{
				if (i64 > UINT64_C(0x0CCCCCCCCCCCCCCC) ||
				    (i64 == UINT64_C(0x0CCCCCCCCCCCCCCC) && txt_json_peek(c) > '8'))
				{
					d = (double)i64;
					use_double = true;
					break;
				}
				i64 = i64 * 10 + (uint64_t)(txt_json_take(c) - '0');
				++significant;
			}
		}
		else
		{
			while (txt_json_is_digit(txt_json_peek(c)))
			{
				if (i64 > UINT64_C(0x1999999999999999) ||
				    (i64 == UINT64_C(0x1999999999999999) && txt_json_peek(c) > '5'))
				{
					d = (double)i64;
					use_double = true;
					break;
				}
				i64 = i64 * 10 + (uint64_t)(txt_json_take(c) - '0');
				++significant;
			}
		}
	}

	if (use_double)
	{
		while (txt_json_is_digit(txt_json_peek(c)))
		{
			d = d * 10 + (double)(txt_json_take(c) - '0');
		}
	}

	if (txt_json_consume(c, '.'))
	{
		if (!txt_json_is_digit(txt_json_peek(c)))
		{
			return txt_json_fail(f, DD_INVALID_ARGUMENT, "Miss fraction part in number.", c->pos);
		}
		if (!use_double)
		{
			if (!use64)
			{
				i64 = i;
			}
			while (txt_json_is_digit(txt_json_peek(c)))
			{
				if (i64 > UINT64_C(0x001FFFFFFFFFFFFF))
				{
					break;
				}
				i64 = i64 * 10 + (uint64_t)(txt_json_take(c) - '0');
				--exp_frac;
				if (i64 != 0)
				{
					++significant;
				}
			}
			d = (double)i64;
			use_double = true;
		}
		while (txt_json_is_digit(txt_json_peek(c)))
		{
			if (significant < 17)
			{
				d = d * 10.0 + (double)(txt_json_take(c) - '0');
				--exp_frac;
				if (d > 0.0)
				{
					++significant;
				}
			}
			else
			{
				++c->pos;
			}
		}
	}

	if (txt_json_consume(c, 'e') || txt_json_consume(c, 'E'))
	{
		bool exp_minus = false;
		if (!use_double)
		{
			d = (double)(use64 ? i64 : i);
			use_double = true;
		}
		if (!txt_json_consume(c, '+'))
		{
			exp_minus = txt_json_consume(c, '-');
		}
		if (!txt_json_is_digit(txt_json_peek(c)))
		{
			return txt_json_fail(f, DD_INVALID_ARGUMENT, "Miss exponent in number.", c->pos);
		}
		exp = txt_json_take(c) - '0';
		if (exp_minus)
		{
			const int64_t max_exp = (exp_frac + 2147483639) / 10;
			while (txt_json_is_digit(txt_json_peek(c)))
			{
				exp = exp * 10 + (txt_json_take(c) - '0');
				if (exp > max_exp)
				{
					while (txt_json_is_digit(txt_json_peek(c)))
					{
						++c->pos;
					}
				}
			}
			exp = -exp;
		}
		else
		{
			const int64_t max_exp = 308 - exp_frac;
			while (txt_json_is_digit(txt_json_peek(c)))
			{
				exp = exp * 10 + (txt_json_take(c) - '0');
				if (exp > max_exp)
				{
					return txt_json_fail(f, DD_INVALID_ARGUMENT, "Number too big to be stored in double.", start);
				}
			}
		}
	}

	if (use_double)
	{
		d = txt_json_strtod_normal(d, exp + exp_frac);
		if (d > DBL_MAX)
		{
			return txt_json_fail(f, DD_INVALID_ARGUMENT, "Number too big to be stored in double.", start);
		}
		if (minus)
		{
			d = -d;
		}
		*bits = txt_json_double_bits(d);
		*flags = TXT_JSON_CLASS_DOUBLE;
		return true;
	}
	if (use64)
	{
		if (minus)
		{
			const int64_t value = i64 == UINT64_C(0x8000000000000000) ? INT64_MIN : -(int64_t)i64;
			*bits = (uint64_t)value;
			*flags = txt_json_negative_class(value);
		}
		else
		{
			*bits = i64;
			*flags = txt_json_unsigned_class(i64);
		}
	}
	else if (minus)
	{
		const int64_t value = -(int64_t)i;
		*bits = (uint64_t)value;
		*flags = value < 0 ? txt_json_negative_class(value) : txt_json_unsigned_class(0);
	}
	else
	{
		*bits = i;
		*flags = txt_json_unsigned_class(i);
	}
	return true;
}

/* ---- Decoding a checked string --------------------------------------------------------------------------------- */

/* The value of the four hex digits of a \u escape at raw[at], which a reader has checked. */
static uint32_t txt_json_hex_at(const dd_string raw, const size_t at)
{
	LD_CHECK(at <= raw.len && raw.len - at >= 4);
	uint32_t cp = 0;
	for (size_t k = 0; k < 4; ++k)
	{
		const uint8_t b = raw.p[at + k];
		uint32_t digit = 0;
		if (txt_json_is_digit(b))
		{
			digit = (uint32_t)(b - '0');
		}
		else if (b >= 'A' && b <= 'F')
		{
			digit = (uint32_t)(b - 'A' + 10);
		}
		else
		{
			LD_CHECK(b >= 'a' && b <= 'f');
			digit = (uint32_t)(b - 'a' + 10);
		}
		cp = cp * 16 + digit;
	}
	return cp;
}

/* Decodes raw - a string's bytes between its quotes, which a reader has checked - into out, as the reader counted them:
   escapes decoded, every other byte copied. */
static void txt_json_decode(const dd_string raw, txt_json_out* out)
{
	size_t i = 0;
	while (i < raw.len)
	{
		const uint8_t b = raw.p[i];
		if (b != '\\')
		{
			txt_json_put(out, b);
			++i;
			continue;
		}
		LD_CHECK(i + 1 < raw.len);
		const uint8_t simple = txt_json_escape(raw.p[i + 1]);
		if (simple != 0)
		{
			txt_json_put(out, simple);
			i += 2;
			continue;
		}
		LD_CHECK(raw.p[i + 1] == 'u');
		uint32_t cp = txt_json_hex_at(raw, i + 2);
		i += 6;
		if (cp >= 0xD800 && cp <= 0xDBFF)
		{
			LD_CHECK(i + 1 < raw.len && raw.p[i] == '\\' && raw.p[i + 1] == 'u');
			const uint32_t low = txt_json_hex_at(raw, i + 2);
			i += 6;
			cp = (((cp - 0xD800) << 10) | (low - 0xDC00)) + 0x10000;
		}
		txt_json_put_code_point(out, cp);
	}
}

/* ---- The reader ------------------------------------------------------------------------------------------------ */

static txt_json_step txt_json_step_of(const uint32_t value)
{
	LD_CHECK(value <= (uint32_t)TXT_JSON_STEP_DONE);
	return (txt_json_step)value;
}

static void txt_json_token_at(txt_json_token* t, const txt_json_token_kind kind, const size_t offset,
                              const size_t depth)
{
	memset(t, 0, sizeof *t);
	t->kind = kind;
	t->offset = offset;
	t->depth = depth;
}

/* A number token's value, from the bits and classes its scan found. */
static void txt_json_number_of(const uint64_t bits, const uint32_t flags, txt_json_number* n)
{
	n->is_int = (flags & TXT_JSON_CLASS_INT) != 0;
	n->is_int64 = (flags & TXT_JSON_CLASS_INT64) != 0;
	n->is_uint64 = (flags & TXT_JSON_CLASS_UINT64) != 0;
	n->is_double = (flags & TXT_JSON_CLASS_DOUBLE) != 0;
	n->i64 = n->is_int64 ? txt_json_bits_i64(bits) : 0;
	n->u64 = n->is_uint64 ? bits : 0;
	if (n->is_double)
	{
		n->value = txt_json_bits_double(bits);
	}
	else if (n->is_int64)
	{
		n->value = (double)n->i64;
	}
	else
	{
		n->value = (double)bits;
	}
}

/* The bits and classes a tree keeps of a number token. */
static void txt_json_number_bits(const txt_json_number* n, uint64_t* bits, uint32_t* flags)
{
	*flags = (n->is_int ? (uint32_t)TXT_JSON_CLASS_INT : 0u) | (n->is_int64 ? (uint32_t)TXT_JSON_CLASS_INT64 : 0u) |
	         (n->is_uint64 ? (uint32_t)TXT_JSON_CLASS_UINT64 : 0u) |
	         (n->is_double ? (uint32_t)TXT_JSON_CLASS_DOUBLE : 0u);
	if (n->is_double)
	{
		*bits = txt_json_double_bits(n->value);
	}
	else if (n->is_int64)
	{
		*bits = (uint64_t)n->i64;
	}
	else
	{
		*bits = n->u64;
	}
}

/* Before the root: RapidJSON's stream drops a byte-order mark by testing each of its three bytes in turn, not as one
   sequence, and then the whitespace. */
static bool txt_json_step_start(txt_json_cursor* c, txt_json_reader* r, txt_json_fault* f)
{
	if (txt_json_peek(c) == 0xEF)
	{
		++c->pos;
	}
	if (txt_json_peek(c) == 0xBB)
	{
		++c->pos;
	}
	if (txt_json_peek(c) == 0xBF)
	{
		++c->pos;
	}
	txt_json_skip_space(c);
	if (txt_json_peek(c) == 0)
	{
		return txt_json_fail(f, DD_INVALID_ARGUMENT, "The document is empty.", c->pos);
	}
	r->step = TXT_JSON_STEP_VALUE;
	return true;
}

/* A string value or key, whose opening quote is at the cursor: checked and counted, and answered as its raw bytes. */
static bool txt_json_string_token(txt_json_cursor* c, txt_json_reader* r, txt_json_token* t,
                                  const txt_json_token_kind kind, const txt_json_step next, txt_json_fault* f)
{
	const size_t quote = c->pos;
	txt_json_out count = {NULL, 0, 0};
	++c->pos;
	const size_t start = c->pos;
	if (!txt_json_scan_string(c, &count, f))
	{
		return false;
	}
	const size_t raw_len = c->pos - 1 - start;
	if (raw_len > UINT32_MAX)
	{
		return txt_json_fail(f, DD_LIMIT, "string is too long", quote);
	}
	txt_json_token_at(t, kind, quote, r->depth);
	t->raw = dd_string_make(c->in.p + start, raw_len);
	t->text_len = count.n;
	r->step = next;
	return true;
}

/* An object or an array opens, its bracket at the cursor. An empty one's close is answered by the next read. */
static bool txt_json_open_token(txt_json_cursor* c, txt_json_reader* r, txt_json_token* t, txt_json_fault* f)
{
	const bool is_object = txt_json_peek(c) == '{';
	const size_t at = c->pos;
	if (r->depth == TXT_JSON_MAX_DEPTH)
	{
		return txt_json_fail(f, DD_LIMIT, "document nested too deeply", at);
	}
	++c->pos;
	txt_json_token_at(t, is_object ? TXT_JSON_TOKEN_OBJECT : TXT_JSON_TOKEN_ARRAY, at, r->depth);
	r->open[r->depth] = is_object ? 1 : 0;
	r->depth += 1;
	txt_json_skip_space(c);
	if (txt_json_peek(c) == (is_object ? '}' : ']'))
	{
		r->empty_close = c->pos;
		++c->pos;
		r->step = TXT_JSON_STEP_EMPTY;
	}
	else
	{
		r->step = is_object ? TXT_JSON_STEP_KEY : TXT_JSON_STEP_VALUE;
	}
	return true;
}

static bool txt_json_literal_token(txt_json_cursor* c, txt_json_reader* r, txt_json_token* t, const char* rest,
                                   const txt_json_token_kind kind, txt_json_fault* f)
{
	const size_t at = c->pos;
	++c->pos;
	if (!txt_json_scan_rest(c, rest, f))
	{
		return false;
	}
	txt_json_token_at(t, kind, at, r->depth);
	r->step = TXT_JSON_STEP_AFTER;
	return true;
}

static bool txt_json_step_value(txt_json_cursor* c, txt_json_reader* r, txt_json_token* t, txt_json_fault* f)
{
	const size_t at = c->pos;
	uint64_t bits = 0;
	uint32_t flags = 0;
	switch (txt_json_peek(c))
	{
	case 'n': return txt_json_literal_token(c, r, t, "ull", TXT_JSON_TOKEN_NULL, f);
	case 't': return txt_json_literal_token(c, r, t, "rue", TXT_JSON_TOKEN_TRUE, f);
	case 'f': return txt_json_literal_token(c, r, t, "alse", TXT_JSON_TOKEN_FALSE, f);
	case '"': return txt_json_string_token(c, r, t, TXT_JSON_TOKEN_STRING, TXT_JSON_STEP_AFTER, f);
	case '{':
	case '[': return txt_json_open_token(c, r, t, f);
	default:
		if (!txt_json_scan_number(c, &bits, &flags, f))
		{
			return false;
		}
		txt_json_token_at(t, TXT_JSON_TOKEN_NUMBER, at, r->depth);
		t->raw = dd_string_make(c->in.p + at, c->pos - at);
		txt_json_number_of(bits, flags, &t->number);
		r->step = TXT_JSON_STEP_AFTER;
		return true;
	}
}

static bool txt_json_step_key(txt_json_cursor* c, txt_json_reader* r, txt_json_token* t, txt_json_fault* f)
{
	if (txt_json_peek(c) != '"')
	{
		return txt_json_fail(f, DD_INVALID_ARGUMENT, "Missing a name for object member.", c->pos);
	}
	return txt_json_string_token(c, r, t, TXT_JSON_TOKEN_KEY, TXT_JSON_STEP_COLON, f);
}

static bool txt_json_step_colon(txt_json_cursor* c, txt_json_reader* r, txt_json_fault* f)
{
	txt_json_skip_space(c);
	if (!txt_json_consume(c, ':'))
	{
		return txt_json_fail(f, DD_INVALID_ARGUMENT, "Missing a colon after a name of object member.", c->pos);
	}
	txt_json_skip_space(c);
	r->step = TXT_JSON_STEP_VALUE;
	return true;
}

/* What follows a complete value: a separator and the next member or element, a closing bracket, or the end of the text
   once the root is complete. *emitted says whether a token was answered. */
static bool txt_json_step_after(txt_json_cursor* c, txt_json_reader* r, txt_json_token* t, txt_json_fault* f,
                                bool* emitted)
{
	txt_json_skip_space(c);
	const size_t at = c->pos;
	*emitted = false;
	if (r->depth == 0)
	{
		if (txt_json_peek(c) != 0)
		{
			return txt_json_fail(f, DD_INVALID_ARGUMENT, "The document root must not be followed by other values.", at);
		}
		r->step = TXT_JSON_STEP_DONE;
		txt_json_token_at(t, TXT_JSON_TOKEN_END, at, 0);
		*emitted = true;
		return true;
	}
	const bool is_object = r->open[r->depth - 1] != 0;
	if (txt_json_consume(c, ','))
	{
		txt_json_skip_space(c);
		r->step = is_object ? TXT_JSON_STEP_KEY : TXT_JSON_STEP_VALUE;
		return true;
	}
	if (txt_json_consume(c, (uint8_t)(is_object ? '}' : ']')))
	{
		r->depth -= 1;
		txt_json_token_at(t, is_object ? TXT_JSON_TOKEN_END_OBJECT : TXT_JSON_TOKEN_END_ARRAY, at, r->depth);
		*emitted = true;
		return true;
	}
	return txt_json_fail(f, DD_INVALID_ARGUMENT,
	                     is_object ? "Missing a comma or '}' after an object member."
	                               : "Missing a comma or ']' after an array element.",
	                     at);
}

/* Moves r on to its next token, into t, or to its failure, in f. */
static bool txt_json_next(txt_json_reader* r, txt_json_token* t, txt_json_fault* f)
{
	txt_json_cursor c = {r->text, r->pos};
	bool ok = true;
	bool emitted = false;
	while (ok && !emitted)
	{
		switch (txt_json_step_of(r->step))
		{
		case TXT_JSON_STEP_START: ok = txt_json_step_start(&c, r, f); break;
		case TXT_JSON_STEP_VALUE:
			ok = txt_json_step_value(&c, r, t, f);
			emitted = ok;
			break;
		case TXT_JSON_STEP_KEY:
			ok = txt_json_step_key(&c, r, t, f);
			emitted = ok;
			break;
		case TXT_JSON_STEP_COLON: ok = txt_json_step_colon(&c, r, f); break;
		case TXT_JSON_STEP_AFTER: ok = txt_json_step_after(&c, r, t, f, &emitted); break;
		case TXT_JSON_STEP_EMPTY:
			r->depth -= 1;
			txt_json_token_at(t, r->open[r->depth] != 0 ? TXT_JSON_TOKEN_END_OBJECT : TXT_JSON_TOKEN_END_ARRAY,
			                  r->empty_close, r->depth);
			r->step = TXT_JSON_STEP_AFTER;
			emitted = true;
			break;
		case TXT_JSON_STEP_DONE:
			txt_json_token_at(t, TXT_JSON_TOKEN_END, c.pos, 0);
			emitted = true;
			break;
		}
	}
	r->pos = c.pos;
	return ok;
}

static void txt_json_set_error(dd_error* error, const txt_json_fault* f)
{
	if (error == NULL)
	{
		return;
	}
	error->status = f->status;
	if (f->located)
	{
		(void)snprintf(error->text, sizeof error->text, "%s at offset %zu", f->message, f->offset);
	}
	else
	{
		(void)snprintf(error->text, sizeof error->text, "%s", f->message);
	}
}

void txt_json_reader_init(txt_json_reader* r, const dd_string text)
{
	LD_CHECK(r != NULL);
	memset(r, 0, sizeof *r);
	r->text = text;
	r->step = TXT_JSON_STEP_START;
	r->fault = DD_OK;
}

dd_status txt_json_read(txt_json_reader* r, txt_json_token* token, dd_error* error)
{
	LD_CHECK(r != NULL && token != NULL);
	txt_json_fault f = {DD_OK, NULL, 0, false};
	if (r->fault == DD_OK)
	{
		txt_json_token t;
		if (txt_json_next(r, &t, &f))
		{
			*token = t;
			return DD_OK;
		}
		r->fault = f.status;
		r->message = f.message;
		r->fault_offset = f.offset;
		r->fault_located = f.located;
	}
	f.status = r->fault;
	f.message = r->message;
	f.offset = r->fault_offset;
	f.located = r->fault_located;
	txt_json_set_error(error, &f);
	return r->fault;
}

dd_status txt_json_token_text(const txt_json_token* token, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(token != NULL && len != NULL);
	LD_CHECK(token->kind == TXT_JSON_TOKEN_STRING || token->kind == TXT_JSON_TOKEN_KEY);
	*len = token->text_len;
	if (token->text_len > out.len)
	{
		return DD_TOO_SMALL;
	}
	if (token->text_len == token->raw.len)
	{
		if (token->text_len != 0)
		{
			memcpy(out.p, token->raw.p, token->text_len);
		}
		return DD_OK;
	}
	txt_json_out o = {out.p, out.len, 0};
	txt_json_decode(token->raw, &o);
	LD_CHECK(o.n == token->text_len);
	return DD_OK;
}

/* ---- The draft of a tree ----------------------------------------------------------------------------------------- */

/* Makes room for need elements in a growable array of the scratch arena, doubling it when that is less. The arena
   copies the array unless it is the newest allocation, so the answer may differ from items. Null means the arena
   refused, and the capacity changes only on success. */
static void* txt_json_grow(dd_arena* scratch, void* items, size_t* cap, size_t need, size_t size, size_t align)
{
	size_t to = *cap * 2;
	size_t old_bytes = 0;
	size_t new_bytes = 0;
	if (need <= *cap)
	{
		return items;
	}
	if (to < need)
	{
		to = need;
	}
	if (to < 16)
	{
		to = 16;
	}
	if (!dd_mul_size(*cap, size, &old_bytes) || !dd_mul_size(to, size, &new_bytes))
	{
		return NULL;
	}
	items = dd_arena_grow(scratch, items, old_bytes, new_bytes, align);
	if (items != NULL)
	{
		*cap = to;
	}
	return items;
}

static bool txt_json_add_node(txt_json_build* b, txt_json_node_rec rec, size_t at, uint32_t* index, txt_json_fault* f)
{
	void* grown;
	if (b->node_count >= UINT32_MAX)
	{
		return txt_json_fail(f, DD_LIMIT, "document has too many values", at);
	}
	grown = txt_json_grow(b->scratch, b->nodes, &b->node_cap, b->node_count + 1, sizeof(txt_json_node_rec), 8);
	if (grown == NULL)
	{
		return txt_json_memory(b->scratch, f);
	}
	b->nodes = grown;
	b->nodes[b->node_count] = rec;
	*index = (uint32_t)b->node_count;
	++b->node_count;
	return true;
}

static bool txt_json_add_pending(txt_json_build* b, uint32_t node, txt_json_fault* f)
{
	void* grown = txt_json_grow(b->scratch, b->pending, &b->pending_cap, b->pending_count + 1, sizeof(uint32_t), 4);
	if (grown == NULL)
	{
		return txt_json_memory(b->scratch, f);
	}
	b->pending = grown;
	b->pending[b->pending_count] = node;
	++b->pending_count;
	return true;
}

static bool txt_json_open_frame(txt_json_build* b, bool is_object, txt_json_fault* f)
{
	void* grown = txt_json_grow(b->scratch, b->frames, &b->frame_cap, b->frame_count + 1, sizeof(txt_json_frame), 8);
	if (grown == NULL)
	{
		return txt_json_memory(b->scratch, f);
	}
	b->frames = grown;
	b->frames[b->frame_count].is_object = is_object;
	b->frames[b->frame_count].base = b->pending_count;
	++b->frame_count;
	return true;
}

static txt_json_node_rec txt_json_leaf(txt_json_kind kind, uint32_t flags, uint64_t bits)
{
	txt_json_node_rec rec = {bits, (uint32_t)kind, flags, 0, 0};
	return rec;
}

/* Adds a completed value to the draft and makes it pending for its container, or for the root. */
static bool txt_json_complete(txt_json_build* b, txt_json_node_rec rec, size_t at, txt_json_fault* f)
{
	uint32_t index = 0;
	if (!txt_json_add_node(b, rec, at, &index, f))
	{
		return false;
	}
	return txt_json_add_pending(b, index, f);
}

/* Closes the innermost container: its pending children become a run of the draft's children, and the container
   becomes a pending value of its own. */
static bool txt_json_close_frame(txt_json_build* b, size_t at, txt_json_fault* f)
{
	LD_CHECK(b->frame_count > 0);
	const txt_json_frame frame = b->frames[b->frame_count - 1];
	const size_t items = b->pending_count - frame.base;
	txt_json_node_rec rec = txt_json_leaf(frame.is_object ? TXT_JSON_OBJECT : TXT_JSON_ARRAY, 0, 0);

	if (items != 0)
	{
		void* grown;
		if (items > UINT32_MAX - b->children_count)
		{
			return txt_json_fail(f, DD_LIMIT, "document has too many values", at);
		}
		grown = txt_json_grow(b->scratch, b->children, &b->children_cap, b->children_count + items, sizeof(uint32_t),
		                      4);
		if (grown == NULL)
		{
			return txt_json_memory(b->scratch, f);
		}
		b->children = grown;
		memcpy(b->children + b->children_count, b->pending + frame.base, items * sizeof(uint32_t));
	}
	rec.first = (uint32_t)b->children_count;
	rec.count = (uint32_t)(frame.is_object ? items / 2 : items);
	b->children_count += items;
	b->pending_count = frame.base;
	--b->frame_count;
	return txt_json_complete(b, rec, at, f);
}

/* Adds one token to the draft. A string's node keeps, until it is packed, where its raw bytes start in the input in
   bits, their length in first and its decoded length in count. */
static bool txt_json_draft_token(txt_json_build* b, const txt_json_token* t, txt_json_fault* f)
{
	switch (t->kind)
	{
	case TXT_JSON_TOKEN_NULL: return txt_json_complete(b, txt_json_leaf(TXT_JSON_NULL, 0, 0), t->offset, f);
	case TXT_JSON_TOKEN_FALSE: return txt_json_complete(b, txt_json_leaf(TXT_JSON_FALSE, 0, 0), t->offset, f);
	case TXT_JSON_TOKEN_TRUE: return txt_json_complete(b, txt_json_leaf(TXT_JSON_TRUE, 0, 0), t->offset, f);
	case TXT_JSON_TOKEN_STRING:
	case TXT_JSON_TOKEN_KEY:
	{
		const uint64_t start = t->raw.len != 0 ? (uint64_t)(t->raw.p - b->input.p) : 0;
		txt_json_node_rec rec = txt_json_leaf(TXT_JSON_STRING, 0, start);
		LD_CHECK(t->raw.len <= UINT32_MAX && t->text_len <= t->raw.len);
		rec.first = (uint32_t)t->raw.len;
		rec.count = (uint32_t)t->text_len;
		return txt_json_complete(b, rec, t->offset, f);
	}
	case TXT_JSON_TOKEN_NUMBER:
	{
		uint64_t bits = 0;
		uint32_t flags = 0;
		txt_json_number_bits(&t->number, &bits, &flags);
		return txt_json_complete(b, txt_json_leaf(TXT_JSON_NUMBER, flags, bits), t->offset, f);
	}
	case TXT_JSON_TOKEN_OBJECT: return txt_json_open_frame(b, true, f);
	case TXT_JSON_TOKEN_ARRAY: return txt_json_open_frame(b, false, f);
	case TXT_JSON_TOKEN_END_OBJECT:
	case TXT_JSON_TOKEN_END_ARRAY: return txt_json_close_frame(b, t->offset, f);
	case TXT_JSON_TOKEN_END: return true;
	}
	return true;
}

/* Reads the document once to count its values and depth, and makes the draft's arrays that size, so they are made once
   rather than doubled through the scratch arena, which would abandon each smaller copy. A malformed document fails here
   as it would while drafting. */
static bool txt_json_size_draft(txt_json_build* b, const dd_string text, txt_json_fault* f)
{
	txt_json_reader r;
	txt_json_reader_init(&r, text);
	size_t values = 0;
	size_t depth = 0;
	size_t deepest = 0;
	for (;;)
	{
		txt_json_token t;
		if (!txt_json_next(&r, &t, f))
		{
			return false;
		}
		switch (t.kind)
		{
		case TXT_JSON_TOKEN_OBJECT:
		case TXT_JSON_TOKEN_ARRAY:
			++depth;
			deepest = depth > deepest ? depth : deepest;
			break;
		case TXT_JSON_TOKEN_END_OBJECT:
		case TXT_JSON_TOKEN_END_ARRAY:
			--depth;
			++values;
			break;
		case TXT_JSON_TOKEN_NULL:
		case TXT_JSON_TOKEN_FALSE:
		case TXT_JSON_TOKEN_TRUE:
		case TXT_JSON_TOKEN_STRING:
		case TXT_JSON_TOKEN_KEY:
		case TXT_JSON_TOKEN_NUMBER: ++values; break;
		case TXT_JSON_TOKEN_END: break;
		}
		if (t.kind == TXT_JSON_TOKEN_END)
		{
			break;
		}
	}
	if (values > UINT32_MAX)
	{
		return true;
	}
	// Every value but the root is a child of one container, and pending of one at a time.
	b->nodes = txt_json_grow(b->scratch, NULL, &b->node_cap, values, sizeof(txt_json_node_rec), 8);
	b->children = txt_json_grow(b->scratch, NULL, &b->children_cap, values, sizeof(uint32_t), 4);
	b->pending = txt_json_grow(b->scratch, NULL, &b->pending_cap, values, sizeof(uint32_t), 4);
	b->frames = txt_json_grow(b->scratch, NULL, &b->frame_cap, deepest, sizeof(txt_json_frame), 8);
	if (b->nodes == NULL || b->children == NULL || b->pending == NULL || (deepest != 0 && b->frames == NULL))
	{
		return txt_json_memory(b->scratch, f);
	}
	return true;
}

/* ---- Packing --------------------------------------------------------------------------------------------------- */

/* Packs the decoded text of a string: its bytes, then the zero byte that the ref does not count. While measuring, only
   the size is reserved; while writing, the text is decoded straight into the block. */
static dd_ref txt_json_pack_text(dd_packer* p, const dd_string input, const uint64_t start, const uint32_t raw_len,
                                 const uint32_t len)
{
	dd_ref r = dd_pack_space(p, (size_t)len + 1, 1);
	r.len = len;
	uint8_t* dst = (uint8_t*)dd_packer_at(p, r);
	if (dst != NULL)
	{
		LD_CHECK(start <= input.len && raw_len <= input.len - (size_t)start);
		if (raw_len == len)
		{
			if (len != 0)
			{
				memcpy(dst, input.p + (size_t)start, len);
			}
		}
		else
		{
			txt_json_out out = {dst, len, 0};
			txt_json_decode(ld_string_sub(input, (size_t)start, raw_len), &out);
			LD_CHECK(out.n == len);
		}
	}
	return r;
}

/* An object's index while it is written: its members' positions, and the text of their keys in the block. */
typedef struct txt_json_index_sort
{
	uint32_t* members;
	const uint8_t* base;
	const txt_json_node_rec* nodes;
	const uint32_t* keys; /* the object's children: key, value, key, value */
} txt_json_index_sort;

/* Whether member a's key sorts before member b's: by length, then bytes, then place. */
static bool txt_json_index_before(const txt_json_index_sort* s, const uint32_t a, const uint32_t b)
{
	const txt_json_node_rec* ka = &s->nodes[s->keys[2 * (size_t)a]];
	const txt_json_node_rec* kb = &s->nodes[s->keys[2 * (size_t)b]];
	if (ka->count != kb->count)
	{
		return ka->count < kb->count;
	}
	const int c = ka->count != 0 ? memcmp(s->base + ka->first, s->base + kb->first, ka->count) : 0;
	return c != 0 ? c < 0 : a < b;
}

static void txt_json_index_sift(const txt_json_index_sort* s, size_t root, const size_t n)
{
	for (;;)
	{
		size_t child = 2 * root + 1;
		if (child >= n)
		{
			return;
		}
		if (child + 1 < n && txt_json_index_before(s, s->members[child], s->members[child + 1]))
		{
			++child;
		}
		if (!txt_json_index_before(s, s->members[root], s->members[child]))
		{
			return;
		}
		const uint32_t t = s->members[root];
		s->members[root] = s->members[child];
		s->members[child] = t;
		root = child;
	}
}

/* Sorts an object's index in place, with no scratch: a heap sort, whose order is total because place breaks ties. */
static void txt_json_index_sort_members(const txt_json_index_sort* s, const size_t n)
{
	for (size_t i = 0; i < n; ++i)
	{
		s->members[i] = (uint32_t)i;
	}
	for (size_t i = n / 2; i-- > 0;)
	{
		txt_json_index_sift(s, i, n);
	}
	for (size_t end = n; end-- > 1;)
	{
		const uint32_t t = s->members[0];
		s->members[0] = s->members[end];
		s->members[end] = t;
		txt_json_index_sift(s, 0, end);
	}
}

/* Lays out a tree. Its struct comes first, as the packer requires; the nodes, the children, the text and the objects'
   indexes follow. */
static void txt_json_layout(dd_packer* p, const void* draft_ptr)
{
	const txt_json_draft* d = (const txt_json_draft*)draft_ptr;
	const dd_ref doc_ref = dd_pack_space(p, sizeof(txt_json), 8);
	const dd_span nodes_span = dd_pack_array(p, d->node_count, sizeof(txt_json_node_rec), 8);
	const dd_span children_span = dd_pack_array(p, d->children_count, sizeof(uint32_t), 4);
	txt_json_node_rec* nodes = (txt_json_node_rec*)dd_packer_records(p, nodes_span);
	uint32_t* children = (uint32_t*)dd_packer_records(p, children_span);
	txt_json* doc = (txt_json*)dd_packer_at(p, doc_ref);

	size_t index_count = 0;
	for (size_t i = 0; i < d->node_count; ++i)
	{
		txt_json_node_rec rec = d->nodes[i];
		if (rec.kind == (uint32_t)TXT_JSON_STRING)
		{
			const dd_ref text = txt_json_pack_text(p, d->input, rec.bits, rec.first, rec.count);
			rec.bits = 0;
			rec.first = text.off;
			rec.count = text.len;
		}
		else if (rec.kind == (uint32_t)TXT_JSON_OBJECT && rec.count >= TXT_JSON_INDEX_MIN)
		{
			rec.bits = index_count;
			index_count += rec.count;
		}
		if (nodes != NULL)
		{
			nodes[i] = rec;
		}
	}
	const dd_span index_span = dd_pack_array(p, index_count, sizeof(uint32_t), 4);
	uint32_t* index = (uint32_t*)dd_packer_records(p, index_span);
	if (children != NULL)
	{
		memcpy(children, d->children, d->children_count * sizeof(uint32_t));
	}
	if (index != NULL && nodes != NULL && children != NULL)
	{
		for (size_t i = 0; i < d->node_count; ++i)
		{
			const txt_json_node_rec* rec = &nodes[i];
			if (rec->kind == (uint32_t)TXT_JSON_OBJECT && rec->count >= TXT_JSON_INDEX_MIN)
			{
				const txt_json_index_sort s = {index + rec->bits, p->base, nodes, children + rec->first};
				txt_json_index_sort_members(&s, rec->count);
			}
		}
	}
	if (doc != NULL)
	{
		doc->root = d->root;
		doc->zero = 0;
		doc->nodes = nodes_span;
		doc->children = children_span;
		doc->index = index_span;
	}
}

/* ---- Parsing --------------------------------------------------------------------------------------------------- */

static void txt_json_pack_failed(const dd_status status, txt_json_fault* f)
{
	f->status = status;
	f->located = false;
	switch (status)
	{
	case DD_TOO_SMALL: f->message = "the buffer is too small for the document"; break;
	case DD_NO_MEMORY: f->message = "out of memory"; break;
	case DD_TOO_LARGE: f->message = "the document is too large to pack"; break;
	case DD_OK:
	case DD_INVALID_ARGUMENT:
	case DD_UNSUPPORTED:
	case DD_MALFORMED:
	case DD_TRUNCATED:
	case DD_LIMIT:
	case DD_NOT_FOUND:
	case DD_EXISTS:
	case DD_ACCESS_DENIED:
	case DD_IS_DIRECTORY:
	case DD_NOT_DIRECTORY:
	case DD_NOT_EMPTY:
	case DD_CHANGED:
	case DD_IO:
	case DD_REFUSED:
	case DD_CANCELLED:
	case DD_TIMEOUT: f->message = "the document could not be packed"; break;
	}
}

dd_status txt_json_parse(const dd_string text, dd_arena* scratch, dd_pack* pack, const txt_json** out, dd_error* error)
{
	LD_CHECK(scratch != NULL && pack != NULL && out != NULL);
	const txt_arena_guard guard = txt_arena_save(scratch);
	txt_json_build b;
	memset(&b, 0, sizeof b);
	b.scratch = scratch;
	b.input = text;
	txt_json_reader r;
	txt_json_reader_init(&r, text);
	txt_json_fault f = {DD_OK, NULL, 0, false};

	bool ok = txt_json_size_draft(&b, text, &f);
	while (ok)
	{
		txt_json_token t;
		if (!txt_json_next(&r, &t, &f) || !txt_json_draft_token(&b, &t, &f))
		{
			ok = false;
			break;
		}
		if (t.kind == TXT_JSON_TOKEN_END)
		{
			break;
		}
	}

	const txt_json* doc = NULL;
	if (ok)
	{
		LD_CHECK(b.frame_count == 0 && b.pending_count == 1);
		const txt_json_draft draft = {text, b.nodes, b.node_count, b.children, b.children_count, b.pending[0]};
		const dd_block* block = NULL;
		const dd_status st = dd_pack_make(txt_json_layout, &draft, TXT_JSON_MAGIC, TXT_JSON_VERSION, pack, &block);
		if (st == DD_OK)
		{
			doc = (const txt_json*)block;
		}
		else
		{
			txt_json_pack_failed(st, &f);
		}
	}
	txt_arena_restore(scratch, guard);
	if (doc == NULL)
	{
		txt_json_set_error(error, &f);
		return f.status;
	}
	*out = doc;
	return DD_OK;
}

/* ---- Accessors ------------------------------------------------------------------------------------------------- */

static txt_json_kind txt_json_kind_from(const uint32_t value)
{
	LD_CHECK(value < (uint32_t)TXT_JSON_KIND_COUNT);
	return (txt_json_kind)value;
}

static const txt_json_node_rec* txt_json_rec(const txt_json* doc, txt_json_node node)
{
	size_t count = 0;
	const txt_json_node_rec* recs;
	LD_CHECK(doc != NULL);
	recs = (const txt_json_node_rec*)dd_block_array(&doc->block, doc->nodes, sizeof(txt_json_node_rec), 8, &count);
	LD_CHECK(recs != NULL && node < count);
	return &recs[node];
}

// The record of node when it is a value of kind; null for TXT_JSON_NONE or a value of another kind, which a document
// the program does not trust decides, so neither is a caller's bug.
static const txt_json_node_rec* txt_json_rec_of(const txt_json* doc, txt_json_node node, txt_json_kind kind)
{
	LD_CHECK(doc != NULL);
	if (node == TXT_JSON_NONE)
	{
		return NULL;
	}
	const txt_json_node_rec* rec = txt_json_rec(doc, node);
	return rec->kind == (uint32_t)kind ? rec : NULL;
}

static txt_json_node txt_json_child(const txt_json* doc, size_t pos)
{
	size_t count = 0;
	const uint32_t* children = (const uint32_t*)dd_block_array(&doc->block, doc->children, sizeof(uint32_t), 4, &count);
	LD_CHECK(children != NULL && pos < count);
	return children[pos];
}

txt_json_node txt_json_root(const txt_json* doc)
{
	LD_CHECK(doc != NULL);
	return doc->root;
}

txt_json_kind txt_json_kind_of(const txt_json* doc, txt_json_node node)
{
	LD_CHECK(doc != NULL);
	return node == TXT_JSON_NONE ? TXT_JSON_NULL : txt_json_kind_from(txt_json_rec(doc, node)->kind);
}

static const txt_json_node_rec* txt_json_number_rec(const txt_json* doc, txt_json_node node, uint32_t flag)
{
	const txt_json_node_rec* rec = txt_json_rec_of(doc, node, TXT_JSON_NUMBER);
	return rec != NULL && (rec->flags & flag) != 0 ? rec : NULL;
}

dd_string txt_json_string(const txt_json* doc, txt_json_node node)
{
	dd_string s = {0};
	(void)txt_json_get_string(doc, node, &s);
	return s;
}

bool txt_json_get_string(const txt_json* doc, txt_json_node node, dd_string* out)
{
	LD_CHECK(out != NULL);
	const txt_json_node_rec* rec = txt_json_rec_of(doc, node, TXT_JSON_STRING);
	if (rec == NULL)
	{
		*out = ld_string_make((const uint8_t*)"", 0);
		return false;
	}
	if (rec->count == 0)
	{
		const dd_ref nul = {rec->first, 1};
		const dd_view_u8 b = dd_block_bytes(&doc->block, nul);
		LD_CHECK(b.len == 1 && b.p[0] == 0);
		*out = ld_string_make(b.p, 0);
		return true;
	}
	const dd_ref text = {rec->first, rec->count};
	const dd_string s = dd_block_string(&doc->block, text);
	LD_CHECK(s.p != NULL);
	*out = s;
	return true;
}

bool txt_json_is_int(const txt_json* doc, txt_json_node node)
{
	return txt_json_number_rec(doc, node, TXT_JSON_CLASS_INT) != NULL;
}

bool txt_json_is_uint64(const txt_json* doc, txt_json_node node)
{
	return txt_json_number_rec(doc, node, TXT_JSON_CLASS_UINT64) != NULL;
}

bool txt_json_is_int64(const txt_json* doc, txt_json_node node)
{
	return txt_json_number_rec(doc, node, TXT_JSON_CLASS_INT64) != NULL;
}

bool txt_json_is_double(const txt_json* doc, txt_json_node node)
{
	return txt_json_number_rec(doc, node, TXT_JSON_CLASS_DOUBLE) != NULL;
}

int64_t txt_json_get_int64(const txt_json* doc, txt_json_node node)
{
	const txt_json_node_rec* rec = txt_json_number_rec(doc, node, TXT_JSON_CLASS_INT64);
	return rec != NULL ? txt_json_bits_i64(rec->bits) : 0;
}

uint64_t txt_json_get_uint64(const txt_json* doc, txt_json_node node)
{
	const txt_json_node_rec* rec = txt_json_number_rec(doc, node, TXT_JSON_CLASS_UINT64);
	return rec != NULL ? rec->bits : 0;
}

double txt_json_get_double(const txt_json* doc, txt_json_node node)
{
	const txt_json_node_rec* rec = txt_json_rec_of(doc, node, TXT_JSON_NUMBER);
	if (rec == NULL)
	{
		return 0.0;
	}
	if ((rec->flags & TXT_JSON_CLASS_DOUBLE) != 0)
	{
		return txt_json_bits_double(rec->bits);
	}
	if ((rec->flags & TXT_JSON_CLASS_INT64) != 0)
	{
		return (double)txt_json_bits_i64(rec->bits);
	}
	return (double)rec->bits;
}

bool txt_json_get_bool(const txt_json* doc, txt_json_node node, bool* out)
{
	LD_CHECK(out != NULL);
	const txt_json_kind kind = txt_json_kind_of(doc, node);
	*out = kind == TXT_JSON_TRUE;
	return kind == TXT_JSON_TRUE || kind == TXT_JSON_FALSE;
}

size_t txt_json_member_count(const txt_json* doc, txt_json_node object)
{
	const txt_json_node_rec* rec = txt_json_rec_of(doc, object, TXT_JSON_OBJECT);
	return rec != NULL ? rec->count : 0;
}

dd_string txt_json_member_key(const txt_json* doc, txt_json_node object, size_t index)
{
	const txt_json_node_rec* rec = txt_json_rec_of(doc, object, TXT_JSON_OBJECT);
	LD_CHECK(rec != NULL && index < rec->count);
	return txt_json_string(doc, txt_json_child(doc, (size_t)rec->first + 2 * index));
}

txt_json_node txt_json_member_value(const txt_json* doc, txt_json_node object, size_t index)
{
	const txt_json_node_rec* rec = txt_json_rec_of(doc, object, TXT_JSON_OBJECT);
	LD_CHECK(rec != NULL && index < rec->count);
	return txt_json_child(doc, (size_t)rec->first + 2 * index + 1);
}

/* The text of key node k, which the packed tree holds with a zero byte after it. */
static dd_string txt_json_key_text(const txt_json* doc, const txt_json_node_rec* recs, size_t node_count, uint32_t k)
{
	LD_CHECK(k < node_count && recs[k].kind == (uint32_t)TXT_JSON_STRING);
	if (recs[k].count == 0)
	{
		return ld_string_make((const uint8_t*)"", 0);
	}
	const dd_ref text = {recs[k].first, recs[k].count};
	const dd_string s = dd_block_string(&doc->block, text);
	LD_CHECK(s.p != NULL);
	return s;
}

/* Orders keys by length, then bytes: the order of an object's index. */
static int txt_json_key_order(const dd_string a, const dd_string b)
{
	if (a.len != b.len)
	{
		return a.len < b.len ? -1 : 1;
	}
	return a.len != 0 ? memcmp(a.p, b.p, a.len) : 0;
}

txt_json_node txt_json_find(const txt_json* doc, txt_json_node object, dd_string key)
{
	const txt_json_node_rec* obj = txt_json_rec_of(doc, object, TXT_JSON_OBJECT);
	if (obj == NULL || obj->count == 0)
	{
		return TXT_JSON_NONE;
	}
	size_t node_count = 0;
	const txt_json_node_rec* recs = (const txt_json_node_rec*)dd_block_array(&doc->block, doc->nodes,
	                                                                         sizeof(txt_json_node_rec), 8, &node_count);
	size_t child_count = 0;
	const uint32_t* children = (const uint32_t*)dd_block_array(&doc->block, doc->children, sizeof(uint32_t), 4,
	                                                           &child_count);
	LD_CHECK(children != NULL && (size_t)obj->first <= child_count &&
	         (size_t)obj->count <= (child_count - (size_t)obj->first) / 2);
	const size_t base = obj->first;

	if (obj->count >= TXT_JSON_INDEX_MIN)
	{
		// The index orders the members by key, and equal keys by their place, so the first of them is the document's.
		size_t index_count = 0;
		const uint32_t* index = (const uint32_t*)dd_block_array(&doc->block, doc->index, sizeof(uint32_t), 4,
		                                                        &index_count);
		LD_CHECK(index != NULL && obj->bits <= index_count && obj->count <= index_count - obj->bits);
		const uint32_t* members = index + obj->bits;
		size_t lo = 0;
		size_t hi = obj->count;
		while (lo < hi)
		{
			const size_t mid = lo + (hi - lo) / 2;
			LD_CHECK(members[mid] < obj->count);
			const dd_string k = txt_json_key_text(doc, recs, node_count, children[base + 2 * (size_t)members[mid]]);
			if (txt_json_key_order(k, key) < 0)
			{
				lo = mid + 1;
			}
			else
			{
				hi = mid;
			}
		}
		if (lo < obj->count)
		{
			LD_CHECK(members[lo] < obj->count);
			const size_t m = members[lo];
			if (txt_json_key_order(txt_json_key_text(doc, recs, node_count, children[base + 2 * m]), key) == 0)
			{
				return children[base + 2 * m + 1];
			}
		}
		return TXT_JSON_NONE;
	}

	for (size_t i = 0; i < obj->count; ++i)
	{
		if (txt_json_key_order(txt_json_key_text(doc, recs, node_count, children[base + 2 * i]), key) == 0)
		{
			return children[base + 2 * i + 1];
		}
	}
	return TXT_JSON_NONE;
}

size_t txt_json_element_count(const txt_json* doc, txt_json_node array)
{
	const txt_json_node_rec* rec = txt_json_rec_of(doc, array, TXT_JSON_ARRAY);
	return rec != NULL ? rec->count : 0;
}

txt_json_node txt_json_element(const txt_json* doc, txt_json_node array, size_t index)
{
	const txt_json_node_rec* rec = txt_json_rec_of(doc, array, TXT_JSON_ARRAY);
	LD_CHECK(rec != NULL && index < rec->count);
	return txt_json_child(doc, (size_t)rec->first + index);
}
