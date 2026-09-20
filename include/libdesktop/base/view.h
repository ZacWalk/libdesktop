// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the checked accessors of dd.h's views and slices - each element type the layers use - and of its strings,
// which stop the program on an index out of range or on a view whose null pointer claims elements, and a bounded buffer
// to build text in. C17 that also compiles as C++.

#ifndef LIBDESKTOP_BASE_VIEW_H
#define LIBDESKTOP_BASE_VIEW_H

#include "dd.h"
#include "libdesktop/base/check.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Views and slices --------------------------------------------------------------------------------------- */

/* A view is read-only and a slice writable. C cannot say "the same struct, read-only", so they are two types. */

/* ---- Accessors of views and slices -------------------------------------------------------------------------- */

static inline dd_view_u8 ld_view_u8_make(const uint8_t* p, size_t len)
{
	dd_view_u8 v;
	LD_CHECK(p != NULL || len == 0);
	v.p = p;
	v.len = len;
	return v;
}

/* [off, off + len) of v. */
static inline dd_view_u8 ld_view_u8_sub(dd_view_u8 v, size_t off, size_t len)
{
	dd_view_u8 r;
	LD_CHECK((v.p != NULL || v.len == 0) && off <= v.len && len <= v.len - off);
	r.p = v.p != NULL ? v.p + off : NULL;
	r.len = len;
	return r;
}

/* Everything from off to the end. */
static inline dd_view_u8 ld_view_u8_from(dd_view_u8 v, size_t off)
{
	LD_CHECK(off <= v.len);
	return ld_view_u8_sub(v, off, v.len - off);
}

static inline uint8_t ld_view_u8_at(dd_view_u8 v, size_t i)
{
	LD_CHECK(v.p != NULL && i < v.len);
	return v.p[i];
}

static inline dd_slice_u8 ld_slice_u8_make(uint8_t* p, size_t len)
{
	dd_slice_u8 s;
	LD_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_slice_u8 ld_slice_u8_sub(dd_slice_u8 s, size_t off, size_t len)
{
	dd_slice_u8 r;
	LD_CHECK((s.p != NULL || s.len == 0) && off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_u8 ld_slice_u8_view(dd_slice_u8 s)
{
	dd_view_u8 v;
	LD_CHECK(s.p != NULL || s.len == 0);
	v.p = s.p;
	v.len = s.len;
	return v;
}

/* Copies all of src to the start of dst, which must be large enough. */
static inline void ld_slice_u8_copy(dd_slice_u8 dst, dd_view_u8 src)
{
	LD_CHECK((src.p != NULL || src.len == 0) && (dst.p != NULL || dst.len == 0) && src.len <= dst.len);
	if (src.len != 0)
	{
		memmove(dst.p, src.p, src.len);
	}
}

static inline void ld_slice_u8_fill(dd_slice_u8 dst, uint8_t value)
{
	LD_CHECK(dst.p != NULL || dst.len == 0);
	if (dst.len != 0)
	{
		memset(dst.p, value, dst.len);
	}
}

static inline dd_view_u16 ld_view_u16_make(const uint16_t* p, size_t len)
{
	dd_view_u16 v;
	LD_CHECK(p != NULL || len == 0);
	v.p = p;
	v.len = len;
	return v;
}

static inline dd_view_u16 ld_view_u16_sub(dd_view_u16 v, size_t off, size_t len)
{
	dd_view_u16 r;
	LD_CHECK((v.p != NULL || v.len == 0) && off <= v.len && len <= v.len - off);
	r.p = v.p != NULL ? v.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_u16 ld_view_u16_from(dd_view_u16 v, size_t off)
{
	LD_CHECK(off <= v.len);
	return ld_view_u16_sub(v, off, v.len - off);
}

static inline uint16_t ld_view_u16_at(dd_view_u16 v, size_t i)
{
	LD_CHECK(v.p != NULL && i < v.len);
	return v.p[i];
}

static inline dd_slice_u16 ld_slice_u16_make(uint16_t* p, size_t len)
{
	dd_slice_u16 s;
	LD_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_slice_u16 ld_slice_u16_sub(dd_slice_u16 s, size_t off, size_t len)
{
	dd_slice_u16 r;
	LD_CHECK((s.p != NULL || s.len == 0) && off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_u16 ld_slice_u16_view(dd_slice_u16 s)
{
	dd_view_u16 v;
	LD_CHECK(s.p != NULL || s.len == 0);
	v.p = s.p;
	v.len = s.len;
	return v;
}

static inline void ld_slice_u16_copy(dd_slice_u16 dst, dd_view_u16 src)
{
	LD_CHECK((src.p != NULL || src.len == 0) && (dst.p != NULL || dst.len == 0) && src.len <= dst.len);
	if (src.len != 0)
	{
		memmove(dst.p, src.p, src.len * sizeof src.p[0]);
	}
}

static inline void ld_slice_u16_fill(dd_slice_u16 dst, uint16_t value)
{
	LD_CHECK(dst.p != NULL || dst.len == 0);
	for (size_t i = 0; i < dst.len; ++i)
	{
		dst.p[i] = value;
	}
}

static inline dd_view_u32 ld_view_u32_make(const uint32_t* p, size_t len)
{
	dd_view_u32 v;
	LD_CHECK(p != NULL || len == 0);
	v.p = p;
	v.len = len;
	return v;
}

static inline dd_view_u32 ld_view_u32_sub(dd_view_u32 v, size_t off, size_t len)
{
	dd_view_u32 r;
	LD_CHECK((v.p != NULL || v.len == 0) && off <= v.len && len <= v.len - off);
	r.p = v.p != NULL ? v.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_u32 ld_view_u32_from(dd_view_u32 v, size_t off)
{
	LD_CHECK(off <= v.len);
	return ld_view_u32_sub(v, off, v.len - off);
}

static inline uint32_t ld_view_u32_at(dd_view_u32 v, size_t i)
{
	LD_CHECK(v.p != NULL && i < v.len);
	return v.p[i];
}

static inline dd_slice_u32 ld_slice_u32_make(uint32_t* p, size_t len)
{
	dd_slice_u32 s;
	LD_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_slice_u32 ld_slice_u32_sub(dd_slice_u32 s, size_t off, size_t len)
{
	dd_slice_u32 r;
	LD_CHECK((s.p != NULL || s.len == 0) && off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_u32 ld_slice_u32_view(dd_slice_u32 s)
{
	dd_view_u32 v;
	LD_CHECK(s.p != NULL || s.len == 0);
	v.p = s.p;
	v.len = s.len;
	return v;
}

static inline void ld_slice_u32_copy(dd_slice_u32 dst, dd_view_u32 src)
{
	LD_CHECK((src.p != NULL || src.len == 0) && (dst.p != NULL || dst.len == 0) && src.len <= dst.len);
	if (src.len != 0)
	{
		memmove(dst.p, src.p, src.len * sizeof src.p[0]);
	}
}

static inline void ld_slice_u32_fill(dd_slice_u32 dst, uint32_t value)
{
	LD_CHECK(dst.p != NULL || dst.len == 0);
	for (size_t i = 0; i < dst.len; ++i)
	{
		dst.p[i] = value;
	}
}

static inline dd_view_i32 ld_view_i32_make(const int32_t* p, size_t len)
{
	dd_view_i32 v;
	LD_CHECK(p != NULL || len == 0);
	v.p = p;
	v.len = len;
	return v;
}

static inline dd_view_i32 ld_view_i32_sub(dd_view_i32 v, size_t off, size_t len)
{
	dd_view_i32 r;
	LD_CHECK((v.p != NULL || v.len == 0) && off <= v.len && len <= v.len - off);
	r.p = v.p != NULL ? v.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_i32 ld_view_i32_from(dd_view_i32 v, size_t off)
{
	LD_CHECK(off <= v.len);
	return ld_view_i32_sub(v, off, v.len - off);
}

static inline int32_t ld_view_i32_at(dd_view_i32 v, size_t i)
{
	LD_CHECK(v.p != NULL && i < v.len);
	return v.p[i];
}

static inline dd_slice_i32 ld_slice_i32_make(int32_t* p, size_t len)
{
	dd_slice_i32 s;
	LD_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_slice_i32 ld_slice_i32_sub(dd_slice_i32 s, size_t off, size_t len)
{
	dd_slice_i32 r;
	LD_CHECK((s.p != NULL || s.len == 0) && off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_i32 ld_slice_i32_view(dd_slice_i32 s)
{
	dd_view_i32 v;
	LD_CHECK(s.p != NULL || s.len == 0);
	v.p = s.p;
	v.len = s.len;
	return v;
}

static inline void ld_slice_i32_copy(dd_slice_i32 dst, dd_view_i32 src)
{
	LD_CHECK((src.p != NULL || src.len == 0) && (dst.p != NULL || dst.len == 0) && src.len <= dst.len);
	if (src.len != 0)
	{
		memmove(dst.p, src.p, src.len * sizeof src.p[0]);
	}
}

static inline void ld_slice_i32_fill(dd_slice_i32 dst, int32_t value)
{
	LD_CHECK(dst.p != NULL || dst.len == 0);
	for (size_t i = 0; i < dst.len; ++i)
	{
		dst.p[i] = value;
	}
}

static inline dd_view_f32 ld_view_f32_make(const float* p, size_t len)
{
	dd_view_f32 v;
	LD_CHECK(p != NULL || len == 0);
	v.p = p;
	v.len = len;
	return v;
}

static inline dd_view_f32 ld_view_f32_sub(dd_view_f32 v, size_t off, size_t len)
{
	dd_view_f32 r;
	LD_CHECK((v.p != NULL || v.len == 0) && off <= v.len && len <= v.len - off);
	r.p = v.p != NULL ? v.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_f32 ld_view_f32_from(dd_view_f32 v, size_t off)
{
	LD_CHECK(off <= v.len);
	return ld_view_f32_sub(v, off, v.len - off);
}

static inline float ld_view_f32_at(dd_view_f32 v, size_t i)
{
	LD_CHECK(v.p != NULL && i < v.len);
	return v.p[i];
}

static inline dd_slice_f32 ld_slice_f32_make(float* p, size_t len)
{
	dd_slice_f32 s;
	LD_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_slice_f32 ld_slice_f32_sub(dd_slice_f32 s, size_t off, size_t len)
{
	dd_slice_f32 r;
	LD_CHECK((s.p != NULL || s.len == 0) && off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_f32 ld_slice_f32_view(dd_slice_f32 s)
{
	dd_view_f32 v;
	LD_CHECK(s.p != NULL || s.len == 0);
	v.p = s.p;
	v.len = s.len;
	return v;
}

static inline void ld_slice_f32_copy(dd_slice_f32 dst, dd_view_f32 src)
{
	LD_CHECK((src.p != NULL || src.len == 0) && (dst.p != NULL || dst.len == 0) && src.len <= dst.len);
	if (src.len != 0)
	{
		memmove(dst.p, src.p, src.len * sizeof src.p[0]);
	}
}

static inline void ld_slice_f32_fill(dd_slice_f32 dst, float value)
{
	LD_CHECK(dst.p != NULL || dst.len == 0);
	for (size_t i = 0; i < dst.len; ++i)
	{
		dst.p[i] = value;
	}
}

/* ---- Text --------------------------------------------------------------------------------------------------- */

/* UTF-8 bytes with a length. Never relies on a terminator; where a system needs one, the caller makes it. */

/* A read-only list of text: a command line, an environment's variables. */

/* A string literal as a string in initialiser form, so it stands in a static table or a descriptor's field:
   { .text = DD_STR("Save") }. */

static inline dd_string ld_string_make(const uint8_t* p, size_t len)
{
	dd_string s;
	LD_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_string ld_string_sub(dd_string s, size_t off, size_t len)
{
	dd_string r;
	LD_CHECK((s.p != NULL || s.len == 0) && off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_string ld_view_string_make(const dd_string* p, size_t len)
{
	dd_view_string v;
	LD_CHECK(p != NULL || len == 0);
	v.p = p;
	v.len = len;
	return v;
}

static inline dd_view_string ld_view_string_sub(dd_view_string v, size_t off, size_t len)
{
	dd_view_string r;
	LD_CHECK((v.p != NULL || v.len == 0) && off <= v.len && len <= v.len - off);
	r.p = v.p != NULL ? v.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_string ld_view_string_from(dd_view_string v, size_t off)
{
	LD_CHECK(off <= v.len);
	return ld_view_string_sub(v, off, v.len - off);
}

static inline dd_string ld_view_string_at(dd_view_string v, size_t i)
{
	LD_CHECK(v.p != NULL && i < v.len);
	return v.p[i];
}

static inline dd_slice_string ld_slice_string_make(dd_string* p, size_t len)
{
	dd_slice_string s;
	LD_CHECK(p != NULL || len == 0);
	s.p = p;
	s.len = len;
	return s;
}

static inline dd_slice_string ld_slice_string_sub(dd_slice_string s, size_t off, size_t len)
{
	dd_slice_string r;
	LD_CHECK((s.p != NULL || s.len == 0) && off <= s.len && len <= s.len - off);
	r.p = s.p != NULL ? s.p + off : NULL;
	r.len = len;
	return r;
}

static inline dd_view_string ld_slice_string_view(dd_slice_string s)
{
	dd_view_string v;
	LD_CHECK(s.p != NULL || s.len == 0);
	v.p = s.p;
	v.len = s.len;
	return v;
}

static inline void ld_slice_string_copy(dd_slice_string dst, dd_view_string src)
{
	LD_CHECK((src.p != NULL || src.len == 0) && (dst.p != NULL || dst.len == 0) && src.len <= dst.len);
	if (src.len != 0)
	{
		memmove(dst.p, src.p, src.len * sizeof src.p[0]);
	}
}

static inline void ld_slice_string_fill(dd_slice_string dst, dd_string value)
{
	LD_CHECK(dst.p != NULL || dst.len == 0);
	for (size_t i = 0; i < dst.len; ++i)
	{
		dst.p[i] = value;
	}
}

/* Text built into a caller's storage. What does not fit is cut, at the start of the UTF-8 sequence that would not fit
   whole, and `truncated` says so; nothing is added after the cut. p[len] is always 0, so the text can be handed to the
   system as it is. */
typedef struct ld_string_buf
{
	uint8_t* p;
	size_t len;
	size_t cap; /* the most text it holds: the storage's size less the terminator */
	bool truncated;
} ld_string_buf;

static inline ld_string_buf ld_string_buf_make(dd_slice_u8 storage)
{
	ld_string_buf b;
	LD_CHECK(storage.p != NULL || storage.len == 0);
	b.p = storage.len != 0 ? storage.p : NULL; /* no room even for the terminator: nothing is ever written */
	b.len = 0;
	b.cap = storage.len != 0 ? storage.len - 1 : 0;
	b.truncated = false;
	if (b.p != NULL)
	{
		b.p[0] = 0;
	}
	return b;
}

static inline void ld_string_buf_add(ld_string_buf* b, dd_string s)
{
	LD_CHECK(b != NULL && (s.p != NULL || s.len == 0));
	size_t const room = b->cap - b->len;
	size_t take = b->truncated ? 0 : s.len;
	if (take > room)
	{
		b->truncated = true;
		/* A continuation byte at the cut means the sequence it belongs to began before it: leave that one out. */
		size_t cut = room;
		for (size_t back = 0; back < 3 && cut != 0 && cut < s.len && (s.p[cut] & 0xC0u) == 0x80u; ++back)
		{
			--cut;
		}
		take = cut < s.len && (s.p[cut] & 0xC0u) == 0x80u ? room : cut;
	}
	if (take != 0)
	{
		memcpy(b->p + b->len, s.p, take);
	}
	b->len += take;
	if (b->p != NULL)
	{
		b->p[b->len] = 0;
	}
}

static inline void ld_string_buf_add_u64(ld_string_buf* b, uint64_t value)
{
	uint8_t digits[20];
	size_t n = 0;
	do
	{
		digits[sizeof digits - 1 - n] = (uint8_t)('0' + value % 10);
		value /= 10;
		++n;
	} while (value != 0);
	ld_string_buf_add(b, ld_string_make(digits + sizeof digits - n, n));
}

static inline dd_string ld_string_buf_text(const ld_string_buf* b)
{
	return ld_string_make(b->p, b->len);
}

#ifdef __cplusplus
}
#endif

#endif
