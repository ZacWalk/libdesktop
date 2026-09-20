// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_FORM: the fields of a struct the application binds, each a row - its label, and a check, a number typed
// or stepped or slid, a text, a choice or a colour - laid out in a column that scrolls, under the headings of their
// groups. A field is written into the struct, and the view hears UI_EV_CHANGE with its index, only once its value
// passes its checks: inside the struct, of the size its type takes, inside its range, a text that fits its bytes with
// its zero after it and is UTF-8, a choice it offers, and the view's own answer to UI_Q_VALIDATE. A refused value is
// shown refused and never written. The agent lists the fields and sets them through the same checks.

#include "controls_internal.h"

#include "libdesktop/text/number.h"

#include <float.h>
#include <math.h>
#include <stdio.h>

enum
{
	FORM_TEXT = 128,             /* a value's text, for showing and for the snapshot */
	FORM_NAME = 128,             /* a label with its mnemonic taken out */
	FORM_MIN_BUFFER = 32,        /* the least the definition's buffer holds: a number's text as it is typed */
	FORM_MULTILINE_ROWS = 3,     /* the lines a text of lines shows */
	FORM_KEY_F2 = UI_KEY_F1 + 1, /* begins typing in the field with the keyboard */
	FORM_KEY_F4 = UI_KEY_F1 + 3  /* opens a choice's list */
};

static const float form_pad = 8.0f;           /* round the fields, in dips */
static const float form_min_control = 120.0f; /* the least a field's control is wide */
static const float form_slider_value = 56.0f; /* the room right of a slider for its value */
static const float form_swatch = 18.0f;       /* a colour's swatch */
static const float form_label_share = 0.45f;  /* the most of the width the labels take */

/* ---- What a field is ------------------------------------------------------------------------------------------ */

/* How a field is worked. */
typedef enum form_kind
{
	FORM_CHECK = 0,
	FORM_NUMBER,
	FORM_SLIDER,
	FORM_TEXT_FIELD,
	FORM_CHOICE,
	FORM_COLOR
} form_kind;

static bool form_signed(uint16_t type)
{
	return type == (uint16_t)UI_TYPE_I32 || type == (uint16_t)UI_TYPE_I64;
}

static bool form_unsigned(uint16_t type)
{
	return type == (uint16_t)UI_TYPE_U8 || type == (uint16_t)UI_TYPE_U16 || type == (uint16_t)UI_TYPE_U32 ||
	       type == (uint16_t)UI_TYPE_U64;
}

static bool form_float(uint16_t type)
{
	return type == (uint16_t)UI_TYPE_F32 || type == (uint16_t)UI_TYPE_F64;
}

static bool form_numeric(uint16_t type)
{
	return form_signed(type) || form_unsigned(type) || form_float(type);
}

/* The bytes a type takes in the struct; 0 for a text, which takes its size. */
static uint32_t form_type_size(uint16_t type)
{
	switch (type)
	{
	case UI_TYPE_U8:
	case UI_TYPE_BOOL: return 1;
	case UI_TYPE_U16: return 2;
	case UI_TYPE_U32:
	case UI_TYPE_I32:
	case UI_TYPE_F32:
	case UI_TYPE_COLOR: return 4;
	case UI_TYPE_U64:
	case UI_TYPE_I64:
	case UI_TYPE_F64: return 8;
	default: return 0;
	}
}

static bool form_has_choices(const ui_form_field* field)
{
	return field->choice_count != 0 && field->choices != NULL;
}

static form_kind form_kind_of(const ui_form_field* field)
{
	if (form_has_choices(field))
	{
		return FORM_CHOICE;
	}
	if (field->type == (uint16_t)UI_TYPE_BOOL)
	{
		return FORM_CHECK;
	}
	if (field->type == (uint16_t)UI_TYPE_COLOR)
	{
		return FORM_COLOR;
	}
	if (field->type == (uint16_t)UI_TYPE_CHARS)
	{
		return FORM_TEXT_FIELD;
	}
	return (field->flags & (uint16_t)UI_FORM_SLIDER) != 0 ? FORM_SLIDER : FORM_NUMBER;
}

/* Kinds whose value is typed into the definition's buffer. */
static bool form_typed(form_kind kind)
{
	return kind == FORM_NUMBER || kind == FORM_SLIDER || kind == FORM_TEXT_FIELD || kind == FORM_COLOR;
}

static bool form_writable(const ui_form_field* field)
{
	return (field->flags & (uint16_t)(UI_FORM_DISABLED | UI_FORM_READ_ONLY)) == 0;
}

static bool form_inside(const ui_form_field* field, dd_slice_u8 data)
{
	size_t end;
	return field->size != 0 && dd_add_size(field->at, field->size, &end) && end <= data.len;
}

static const ui_form_field* form_field(const ui_form_state* f, uint32_t index)
{
	return f->form.fields != NULL && index < f->form.field_count ? &f->form.fields[index] : NULL;
}

/* ---- Numbers -------------------------------------------------------------------------------------------------- */

/* A number as each kind of type holds it. */
typedef struct form_number
{
	int64_t i;
	uint64_t u;
	double d;
} form_number;

/* The range a number is held to: the field's, where min is less than max, else its type's own. */
static void form_range(const ui_form_field* field, double* lo, double* hi)
{
	if (field->min < field->max)
	{
		*lo = field->min;
		*hi = field->max;
		return;
	}
	switch (field->type)
	{
	case UI_TYPE_U8:
		*lo = 0.0;
		*hi = 255.0;
		break;
	case UI_TYPE_U16:
		*lo = 0.0;
		*hi = 65535.0;
		break;
	case UI_TYPE_U32:
		*lo = 0.0;
		*hi = 4294967295.0;
		break;
	case UI_TYPE_U64:
		*lo = 0.0;
		*hi = 18446744073709551615.0;
		break;
	case UI_TYPE_I32:
		*lo = -2147483648.0;
		*hi = 2147483647.0;
		break;
	case UI_TYPE_I64:
		*lo = -9223372036854775808.0;
		*hi = 9223372036854775807.0;
		break;
	case UI_TYPE_F32:
		*lo = -(double)FLT_MAX;
		*hi = (double)FLT_MAX;
		break;
	default:
		*lo = -DBL_MAX;
		*hi = DBL_MAX;
		break;
	}
}

/* The number in a field's bytes; false where its size is not its type's. */
static bool form_load_number(const ui_form_field* field, const uint8_t* p, form_number* out)
{
	memset(out, 0, sizeof *out);
	if (field->size != form_type_size(field->type))
	{
		return false;
	}
	switch (field->type)
	{
	case UI_TYPE_U8: out->u = p[0]; break;
	case UI_TYPE_U16:
	{
		uint16_t v;
		memcpy(&v, p, sizeof v);
		out->u = v;
		break;
	}
	case UI_TYPE_U32:
	{
		uint32_t v;
		memcpy(&v, p, sizeof v);
		out->u = v;
		break;
	}
	case UI_TYPE_U64: memcpy(&out->u, p, sizeof out->u); break;
	case UI_TYPE_I32:
	{
		int32_t v;
		memcpy(&v, p, sizeof v);
		out->i = v;
		break;
	}
	case UI_TYPE_I64: memcpy(&out->i, p, sizeof out->i); break;
	case UI_TYPE_F32:
	{
		float v;
		memcpy(&v, p, sizeof v);
		out->d = (double)v;
		break;
	}
	case UI_TYPE_F64: memcpy(&out->d, p, sizeof out->d); break;
	default: return false;
	}
	if (form_signed(field->type))
	{
		out->d = (double)out->i;
	}
	else if (form_unsigned(field->type))
	{
		out->d = (double)out->u;
	}
	return true;
}

/* Exact integer bounds for a signed field, intersecting its type limits with [min, max] when min < max. */
static bool form_i64_bounds(const ui_form_field* field, int64_t* lo_out, int64_t* hi_out)
{
	int64_t lo = field->type == (uint16_t)UI_TYPE_I32 ? (int64_t)INT32_MIN : INT64_MIN;
	int64_t hi = field->type == (uint16_t)UI_TYPE_I32 ? (int64_t)INT32_MAX : INT64_MAX;
	if (field->min < field->max)
	{
		const double dlo = ceil(field->min);
		const double dhi = floor(field->max);
		if (dlo > dhi || dlo >= 9223372036854775808.0 || dhi < -9223372036854775808.0)
		{
			return false;
		}
		{
			const int64_t flo = dlo <= -9223372036854775808.0 ? INT64_MIN : (int64_t)dlo;
			const int64_t fhi = dhi >= 9223372036854775808.0 ? INT64_MAX : (int64_t)dhi;
			if (flo > lo)
			{
				lo = flo;
			}
			if (fhi < hi)
			{
				hi = fhi;
			}
		}
	}
	if (lo > hi)
	{
		return false;
	}
	*lo_out = lo;
	*hi_out = hi;
	return true;
}

/* Exact integer bounds for an unsigned field, intersecting its type limits with [min, max] when min < max. */
static bool form_u64_bounds(const ui_form_field* field, uint64_t* lo_out, uint64_t* hi_out)
{
	uint64_t lo = 0;
	uint64_t hi = UINT64_MAX;
	switch (field->type)
	{
	case UI_TYPE_U8: hi = UINT8_MAX; break;
	case UI_TYPE_U16: hi = UINT16_MAX; break;
	case UI_TYPE_U32: hi = UINT32_MAX; break;
	default: break;
	}
	if (field->min < field->max)
	{
		const double dlo = ceil(field->min);
		const double dhi = floor(field->max);
		if (dlo > dhi || dhi < 0.0 || dlo >= 18446744073709551616.0)
		{
			return false;
		}
		{
			const uint64_t flo = dlo <= 0.0 ? 0u : (uint64_t)dlo;
			const uint64_t fhi = dhi >= 18446744073709551616.0 ? UINT64_MAX : (uint64_t)dhi;
			if (flo > lo)
			{
				lo = flo;
			}
			if (fhi < hi)
			{
				hi = fhi;
			}
		}
	}
	if (lo > hi)
	{
		return false;
	}
	*lo_out = lo;
	*hi_out = hi;
	return true;
}

/* Whether a number lies in what its type holds and in the field's range. */
static bool form_number_fits(const ui_form_field* field, const form_number* n)
{
	if (form_signed(field->type))
	{
		int64_t lo_i = 0;
		int64_t hi_i = 0;
		return form_i64_bounds(field, &lo_i, &hi_i) && n->i >= lo_i && n->i <= hi_i;
	}
	if (form_unsigned(field->type))
	{
		uint64_t lo_u = 0;
		uint64_t hi_u = 0;
		return form_u64_bounds(field, &lo_u, &hi_u) && n->u >= lo_u && n->u <= hi_u;
	}
	if (field->type == (uint16_t)UI_TYPE_F32 && !(fabs(n->d) <= (double)FLT_MAX))
	{
		return false;
	}
	if (form_float(field->type) && !isfinite(n->d))
	{
		return false;
	}
	if (!(field->min < field->max))
	{
		return true;
	}
	{
		double lo;
		double hi;
		form_range(field, &lo, &hi);
		return n->d >= lo && n->d <= hi;
	}
}

/* Writes a number that fits into the field's bytes. */
static void form_store_number(const ui_form_field* field, uint8_t* p, const form_number* n)
{
	switch (field->type)
	{
	case UI_TYPE_U8: p[0] = (uint8_t)n->u; break;
	case UI_TYPE_U16:
	{
		const uint16_t v = (uint16_t)n->u;
		memcpy(p, &v, sizeof v);
		break;
	}
	case UI_TYPE_U32:
	{
		const uint32_t v = (uint32_t)n->u;
		memcpy(p, &v, sizeof v);
		break;
	}
	case UI_TYPE_U64: memcpy(p, &n->u, sizeof n->u); break;
	case UI_TYPE_I32:
	{
		const int32_t v = (int32_t)n->i;
		memcpy(p, &v, sizeof v);
		break;
	}
	case UI_TYPE_I64: memcpy(p, &n->i, sizeof n->i); break;
	case UI_TYPE_F32:
	{
		const float v = (float)n->d;
		memcpy(p, &v, sizeof v);
		break;
	}
	case UI_TYPE_F64: memcpy(p, &n->d, sizeof n->d); break;
	default: break;
	}
}

/* text with the spaces and tabs at its ends taken off. */
static dd_string form_trim(dd_string text)
{
	size_t lo = 0;
	size_t hi = text.len;
	while (lo < hi && (text.p[lo] == ' ' || text.p[lo] == '\t'))
	{
		lo += 1;
	}
	while (hi > lo && (text.p[hi - 1] == ' ' || text.p[hi - 1] == '\t'))
	{
		hi -= 1;
	}
	return dd_string_make(text.p + lo, hi - lo);
}

/* Decimal digits from *pos, at least one, whose value does not pass limit. */
static bool form_digits(dd_string s, size_t* pos, uint64_t limit, uint64_t* out)
{
	uint64_t value = 0;
	size_t i = *pos;
	if (i >= s.len || s.p[i] < '0' || s.p[i] > '9')
	{
		return false;
	}
	for (; i < s.len && s.p[i] >= '0' && s.p[i] <= '9'; ++i)
	{
		const uint64_t digit = (uint64_t)(s.p[i] - '0');
		if (value > (limit - digit) / 10u)
		{
			return false;
		}
		value = value * 10u + digit;
	}
	*pos = i;
	*out = value;
	return true;
}

/* The number a text says for a type: an integer's sign and digits, a float's decimal, spaces round it ignored. */
static bool form_parse_number(uint16_t type, dd_string text, form_number* out)
{
	memset(out, 0, sizeof *out);
	text = form_trim(text);
	if (text.len == 0)
	{
		return false;
	}
	if (form_signed(type))
	{
		size_t pos = 0;
		bool negative = false;
		uint64_t magnitude = 0;
		if (text.p[0] == '-' || text.p[0] == '+')
		{
			negative = text.p[0] == '-';
			pos = 1;
		}
		if (!form_digits(text, &pos, negative ? UINT64_C(1) << 63 : (uint64_t)INT64_MAX, &magnitude) || pos != text.len)
		{
			return false;
		}
		if (negative)
		{
			out->i = magnitude == UINT64_C(1) << 63 ? INT64_MIN : -(int64_t)magnitude;
		}
		else
		{
			out->i = (int64_t)magnitude;
		}
		out->d = (double)out->i;
		return true;
	}
	if (form_unsigned(type))
	{
		size_t pos = text.p[0] == '+' ? 1u : 0u;
		if (!form_digits(text, &pos, UINT64_MAX, &out->u) || pos != text.len)
		{
			return false;
		}
		out->d = (double)out->u;
		return true;
	}
	if (form_float(type))
	{
		double value = 0.0;
		if (text.p[0] == '+')
		{
			text = dd_string_make(text.p + 1, text.len - 1);
		}
		if (!txt_number_parse_double(text, &value) || !isfinite(value))
		{
			return false;
		}
		if (type == (uint16_t)UI_TYPE_F32)
		{
			/* A float takes the nearest float to what was typed, and refuses what no float holds. */
			if (!(fabs(value) <= (double)FLT_MAX))
			{
				return false;
			}
			value = (double)(float)value;
		}
		out->d = value;
		return true;
	}
	return false;
}

/* A number as an edit shows it: an integer's digits; a float with the fewest decimals that read back as its value. */
static dd_string form_format_number(uint16_t type, const form_number* n, dd_slice_u8 storage)
{
	dd_string text = dd_string_make(NULL, 0);
	if (form_signed(type))
	{
		return txt_number_int64_text(n->i, storage, &text) == DD_OK ? text : dd_string_make(NULL, 0);
	}
	if (form_unsigned(type))
	{
		return txt_number_uint64_text(n->u, storage, &text) == DD_OK ? text : dd_string_make(NULL, 0);
	}
	if (form_float(type) && isfinite(n->d))
	{
		const bool single = type == (uint16_t)UI_TYPE_F32;
		int32_t decimals;
		for (decimals = 0; decimals <= 17; ++decimals)
		{
			double back = 0.0;
			if (txt_number_double_text(n->d, decimals, storage, &text) != DD_OK || text.len == 0)
			{
				break;
			}
			if (txt_number_parse_double(text, &back) &&
			    (single ? fabs(back) <= (double)FLT_MAX && (float)back == (float)n->d : back == n->d))
			{
				return text;
			}
		}
		{
			/* Too large or too small for a fixed form that fits: the shortest the C library writes exactly. */
			const int written = snprintf((char*)storage.p, storage.len, "%.17g", n->d);
			if (written > 0 && (size_t)written < storage.len)
			{
				return dd_string_make(storage.p, (size_t)written);
			}
		}
	}
	return dd_string_make(NULL, 0);
}

/* ---- Integers of any width: a check's, a choice's ------------------------------------------------------------- */

/* A field's integer as a signed value, whatever its width and sign; false for a field that holds none. */
static bool form_load_integer(const ui_form_field* field, const uint8_t* p, int64_t* out)
{
	form_number n;
	if (field->type == (uint16_t)UI_TYPE_BOOL)
	{
		*out = p[0] != 0 ? 1 : 0;
		return field->size == 1;
	}
	if (!form_signed(field->type) && !form_unsigned(field->type))
	{
		return false;
	}
	if (!form_load_number(field, p, &n))
	{
		return false;
	}
	*out = form_signed(field->type) ? n.i : (int64_t)n.u;
	return true;
}

/* Writes an integer the field's type holds; false, writing nothing, where it does not. */
static bool form_store_integer(const ui_form_field* field, uint8_t* p, int64_t value)
{
	form_number n;
	memset(&n, 0, sizeof n);
	if (field->type == (uint16_t)UI_TYPE_BOOL)
	{
		if (field->size != 1)
		{
			return false;
		}
		p[0] = (uint8_t)(value != 0 ? 1 : 0);
		return true;
	}
	if (field->size != form_type_size(field->type))
	{
		return false;
	}
	if (form_signed(field->type))
	{
		n.i = value;
	}
	else if (form_unsigned(field->type))
	{
		if (value < 0)
		{
			return false;
		}
		n.u = (uint64_t)value;
	}
	else
	{
		return false;
	}
	n.d = form_signed(field->type) ? (double)n.i : (double)n.u;
	if (!form_number_fits(field, &n))
	{
		return false;
	}
	form_store_number(field, p, &n);
	return true;
}

/* The choice a field holds, by its index; UINT32_MAX for none. */
static uint32_t form_choice_of(const ui_form_field* field, const uint8_t* p)
{
	int64_t value = 0;
	uint32_t i;
	if (!form_load_integer(field, p, &value))
	{
		return UINT32_MAX;
	}
	for (i = 0; i < field->choice_count; ++i)
	{
		if (field->choices[i].value == value)
		{
			return i;
		}
	}
	return UINT32_MAX;
}

/* ---- Colours and texts ---------------------------------------------------------------------------------------- */

/* A text field's text: its bytes up to the first zero. */
static dd_string form_load_text(const ui_form_field* field, const uint8_t* p)
{
	const uint8_t* zero = (const uint8_t*)memchr(p, 0, field->size);
	return dd_string_make(p, zero != NULL ? (size_t)(zero - p) : field->size);
}

/* Whether a text may be written into a field: UTF-8, no zero in it, and room for it and its zero. */
static bool form_text_fits(const ui_form_field* field, dd_string text)
{
	size_t needed;
	return txt_utf8_valid(text) && (text.len == 0 || memchr(text.p, 0, text.len) == NULL) &&
	       dd_add_size(text.len, 1, &needed) && needed <= field->size;
}

/* A choice's words. */
static dd_string form_choice_text(const ui_ctx* c, const ui_form_choice* choice)
{
	return choice->label != 0 ? ui_ctx_string(c, choice->label) : choice->text;
}

/* A field's value as text: what its edit shows, what the snapshot reads. */
static dd_string form_value_text(const ui_ctx* c, const ui_form_state* f, uint32_t index, dd_slice_u8 storage)
{
	const ui_form_field* field = form_field(f, index);
	const uint8_t* p;
	if (field == NULL || !form_inside(field, f->form.data))
	{
		return dd_string_make(NULL, 0);
	}
	p = f->form.data.p + field->at;
	switch (form_kind_of(field))
	{
	case FORM_CHECK: return dd_string_cstr(p[0] != 0 ? "true" : "false");
	case FORM_CHOICE:
	{
		const uint32_t choice = form_choice_of(field, p);
		return choice != UINT32_MAX ? form_choice_text(c, &field->choices[choice]) : dd_string_make(NULL, 0);
	}
	case FORM_TEXT_FIELD: return form_load_text(field, p);
	case FORM_COLOR:
	{
		uint32_t color;
		memcpy(&color, p, sizeof color);
		return ui_ctrl_hex_color_format(color, false, storage);
	}
	case FORM_NUMBER:
	case FORM_SLIDER:
	{
		form_number n;
		if (!form_load_number(field, p, &n))
		{
			return dd_string_make(NULL, 0);
		}
		return form_format_number(field->type, &n, storage);
	}
	}
	return dd_string_make(NULL, 0);
}

/* A field's value as a number: a check's 0 or 1, a choice's index, a number's value. */
static double form_value_number(const ui_form_state* f, uint32_t index)
{
	const ui_form_field* field = form_field(f, index);
	const uint8_t* p;
	form_number n;
	if (field == NULL || !form_inside(field, f->form.data))
	{
		return 0.0;
	}
	p = f->form.data.p + field->at;
	switch (form_kind_of(field))
	{
	case FORM_CHECK: return p[0] != 0 ? 1.0 : 0.0;
	case FORM_CHOICE:
	{
		const uint32_t choice = form_choice_of(field, p);
		return choice != UINT32_MAX ? (double)choice : -1.0;
	}
	case FORM_COLOR:
	{
		uint32_t color;
		memcpy(&color, p, sizeof color);
		return (double)color;
	}
	case FORM_NUMBER:
	case FORM_SLIDER: return form_load_number(field, p, &n) ? n.d : 0.0;
	case FORM_TEXT_FIELD: return 0.0;
	}
	return 0.0;
}

/* ---- Writing the struct --------------------------------------------------------------------------------------- */

static bool form_equal_words(dd_string a, dd_string b)
{
	size_t i;
	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		uint8_t x = a.p[i];
		uint8_t y = b.p[i];
		x = x >= 'A' && x <= 'Z' ? (uint8_t)(x - 'A' + 'a') : x;
		y = y >= 'A' && y <= 'Z' ? (uint8_t)(y - 'A' + 'a') : y;
		if (x != y)
		{
			return false;
		}
	}
	return true;
}

/* A check's state as words say it: true, yes, on, 1 - or false, no, off, 0 - in any case. */
static bool form_parse_bool(dd_string text, bool* out)
{
	static const char* const yes[] = {"true", "yes", "on", "1"};
	static const char* const no[] = {"false", "no", "off", "0"};
	size_t i;
	text = form_trim(text);
	for (i = 0; i < sizeof yes / sizeof yes[0]; ++i)
	{
		if (form_equal_words(text, dd_string_cstr(yes[i])))
		{
			*out = true;
			return true;
		}
		if (form_equal_words(text, dd_string_cstr(no[i])))
		{
			*out = false;
			return true;
		}
	}
	return false;
}

/* The choice words name - its words with the & of their mnemonic taken out, in any case - or its value's digits;
   UINT32_MAX for none. */
static uint32_t form_find_choice(const ui_ctx* c, const ui_form_field* field, dd_string text)
{
	uint8_t storage[FORM_NAME];
	form_number n;
	uint32_t i;
	text = form_trim(text);
	for (i = 0; i < field->choice_count; ++i)
	{
		const ui_mnemonic words = ui_mnemonic_parse(form_choice_text(c, &field->choices[i]),
		                                            dd_slice_u8_make(storage, sizeof storage));
		if (form_equal_words(words.text, text))
		{
			return i;
		}
	}
	if (form_parse_number((uint16_t)UI_TYPE_I64, text, &n))
	{
		for (i = 0; i < field->choice_count; ++i)
		{
			if (field->choices[i].value == n.i)
			{
				return i;
			}
		}
	}
	return UINT32_MAX;
}

/* Whether the view takes text for field index (UI_Q_VALIDATE); unanswered, it does. */
static bool form_view_accepts(ui_ctx* c, uint32_t index, dd_string text)
{
	const ui_reply* answer = NULL;
	ui_event q;
	memset(&q, 0, sizeof q);
	q.type = (uint16_t)UI_Q_VALIDATE;
	q.item = (uint64_t)index;
	q.in.text = text;
	if (ui_query(c, &q, &answer) != UI_ANSWERED || answer == NULL)
	{
		return true;
	}
	return ui_answer_bool(answer, true);
}

/* Writes what text says into field index - a number in its range, a text that fits with its zero, a colour, a check's
   word, a choice's words or value - where the view accepts it too. Whether it was written: nothing is, otherwise. */
static bool form_write_text(ui_ctx* c, ui_form_state* f, uint32_t index, dd_string text)
{
	const ui_form_field* field = form_field(f, index);
	uint8_t* p;
	if (field == NULL || !form_writable(field) || !form_inside(field, f->form.data))
	{
		return false;
	}
	p = f->form.data.p + field->at;
	switch (form_kind_of(field))
	{
	case FORM_CHECK:
	{
		bool value = false;
		if (!form_parse_bool(text, &value) || field->size != 1 || !form_view_accepts(c, index, text))
		{
			return false;
		}
		return form_store_integer(field, p, value ? 1 : 0);
	}
	case FORM_CHOICE:
	{
		const uint32_t choice = form_find_choice(c, field, text);
		int64_t old = 0;
		if (choice == UINT32_MAX || !form_load_integer(field, p, &old) || !form_view_accepts(c, index, text))
		{
			return false;
		}
		return form_store_integer(field, p, field->choices[choice].value);
	}
	case FORM_TEXT_FIELD:
		if (!form_text_fits(field, text) || !form_view_accepts(c, index, text))
		{
			return false;
		}
		if (text.len != 0)
		{
			memmove(p, text.p, text.len);
		}
		memset(p + text.len, 0, field->size - text.len);
		return true;
	case FORM_COLOR:
	{
		ui_color color = 0;
		if (field->size != 4 || !ui_ctrl_hex_color_parse(text, &color) || !form_view_accepts(c, index, text))
		{
			return false;
		}
		memcpy(p, &color, sizeof color);
		return true;
	}
	case FORM_NUMBER:
	case FORM_SLIDER:
	{
		form_number n;
		if (field->size != form_type_size(field->type) || !form_parse_number(field->type, text, &n) ||
		    !form_number_fits(field, &n) || !form_view_accepts(c, index, text))
		{
			return false;
		}
		form_store_number(field, p, &n);
		return true;
	}
	}
	return false;
}

/* value held to field's range and on its step from its range's start - a whole number for an integer type. */
static double form_hold(const ui_form_field* field, double value)
{
	double lo;
	double hi;
	form_range(field, &lo, &hi);
	value = ui_clampd(value, lo, hi);
	if (field->step > 0.0)
	{
		const double from = field->min < field->max ? field->min : 0.0;
		value = ui_clampd(from + floor((value - from) / field->step + 0.5) * field->step, lo, hi);
	}
	if (!form_float(field->type))
	{
		value = floor(value + 0.5);
	}
	return value;
}

/* A number as each kind of type holds it, from a value already held to the field's range. */
static form_number form_number_of(uint16_t type, double value)
{
	form_number n;
	memset(&n, 0, sizeof n);
	n.d = value;
	if (form_signed(type))
	{
		n.i = value >= 9223372036854775808.0 ? INT64_MAX
		                                     : (value <= -9223372036854775808.0 ? INT64_MIN : (int64_t)value);
		n.d = (double)n.i;
	}
	else if (form_unsigned(type))
	{
		n.u = value >= 18446744073709551616.0 ? UINT64_MAX : (value <= 0.0 ? 0u : (uint64_t)value);
		n.d = (double)n.u;
	}
	return n;
}

/* Writes a number into field index - held to its range and its step; a check's nonzero; a choice's value; a colour -
   where the view accepts its text. Whether it was written. */
static bool form_write_value(ui_ctx* c, ui_form_state* f, uint32_t index, double value)
{
	const ui_form_field* field = form_field(f, index);
	uint8_t storage[FORM_TEXT];
	uint8_t* p;
	if (field == NULL || !form_writable(field) || !form_inside(field, f->form.data) || !isfinite(value))
	{
		return false;
	}
	p = f->form.data.p + field->at;
	switch (form_kind_of(field))
	{
	case FORM_CHECK:
		if (field->size != 1 || !form_view_accepts(c, index, dd_string_cstr(value != 0.0 ? "true" : "false")))
		{
			return false;
		}
		return form_store_integer(field, p, value != 0.0 ? 1 : 0);
	case FORM_CHOICE:
	{
		uint32_t i;
		for (i = 0; i < field->choice_count; ++i)
		{
			if ((double)field->choices[i].value == value)
			{
				const dd_string words = form_choice_text(c, &field->choices[i]);
				return form_view_accepts(c, index, words) && form_store_integer(field, p, field->choices[i].value);
			}
		}
		return false;
	}
	case FORM_COLOR:
	{
		uint32_t color;
		if (field->size != 4 || value < 0.0 || value > 4294967295.0 || floor(value) != value)
		{
			return false;
		}
		color = (uint32_t)value;
		if (!form_view_accepts(c, index,
		                       ui_ctrl_hex_color_format(color, false, dd_slice_u8_make(storage, sizeof storage))))
		{
			return false;
		}
		memcpy(p, &color, sizeof color);
		return true;
	}
	case FORM_NUMBER:
	case FORM_SLIDER:
	{
		const form_number n = form_number_of(field->type, form_hold(field, value));
		const dd_string text = form_format_number(field->type, &n, dd_slice_u8_make(storage, sizeof storage));
		if (field->size != form_type_size(field->type) || !form_number_fits(field, &n) ||
		    !form_view_accepts(c, index, text))
		{
			return false;
		}
		form_store_number(field, p, &n);
		return true;
	}
	case FORM_TEXT_FIELD: return false;
	}
	return false;
}

/* ---- Where the fields lie ------------------------------------------------------------------------------------- */

/* The fields laid out, in the view's dips. */
typedef struct form_layout
{
	ui_ctx* ctx;
	ld_rectf bounds;   /* the control */
	float x;           /* the rows' left */
	float top;         /* the first row's top, scrolled */
	float width;       /* the rows' width */
	float label_width; /* the labels' column */
	float control_x;   /* the controls' column */
	float control_width;
	float row;     /* a row's height */
	float tall;    /* a text of lines' row */
	float heading; /* a group's heading */
	float gap;     /* between label and control */
	float row_gap;
	float content; /* every row's height, the pad round them included */
	float natural; /* the width the rows ask */
} form_layout;

/* One field's row: its group's heading above it, its label and its control. */
typedef struct form_row
{
	ld_rectf heading; /* empty: none */
	ld_rectf row;
	ld_rectf label;
	ld_rectf control;
} form_row;

/* A field's label with its mnemonic's & taken out, in storage; its name where it has no words. */
static ui_mnemonic form_label(const ui_ctx* c, const ui_form_field* field, dd_slice_u8 storage)
{
	dd_string text = field->label != 0 ? ui_ctx_string(c, field->label) : field->text;
	if (text.len == 0)
	{
		text = field->name;
	}
	return ui_mnemonic_parse(text, storage);
}

static bool form_multiline(const ui_form_field* field)
{
	return field->type == (uint16_t)UI_TYPE_CHARS && (field->flags & (uint16_t)UI_FORM_MULTILINE) != 0;
}

/* The body font, + 1: what the widest label was measured in; 0 is none. */
static uint32_t form_font_tag(ui_ctx* c)
{
	return (uint32_t)ui_font(c, UI_FACE_BODY) + 1u;
}

static form_row form_row_next(const form_layout* fl, const ui_form_field* field, float* y);

static form_layout form_lay_out_ex(ui_ctx* c, ui_form_state* f, const ld_sizef* avail, bool arranging)
{
	const bool need_natural = avail != NULL;
	const ui_metrics* m = &c->theme->metrics;
	uint8_t storage[FORM_NAME];
	form_layout fl;
	float widest = 0.0f;
	float checks = 0.0f;
	const uint32_t tag = form_font_tag(c);
	const bool have_cached = !need_natural && f->label_width <= 0.0f && tag != 0 && f->widest_font == tag;
	const bool measure_widest = need_natural || (f->label_width <= 0.0f && !have_cached);
	uint32_t i;
	memset(&fl, 0, sizeof fl);
	fl.ctx = c;
	fl.bounds = ui_ctx_control(c)->bounds;
	fl.row = (float)m->control;
	fl.gap = (float)m->gap;
	fl.row_gap = c->defs[c->row].gap != 0 ? (float)c->defs[c->row].gap : fl.gap;
	fl.heading = ui_maxf((float)m->section, ui_text_line_height(c, UI_FACE_TITLE) + (float)m->gap);
	fl.tall = ui_maxf(fl.row,
	                  ui_text_line_height(c, UI_FACE_BODY) * (float)FORM_MULTILINE_ROWS + 2.0f * (float)m->pad_y);
	if (have_cached)
	{
		widest = f->widest;
	}
	for (i = 0; measure_widest && i < f->form.field_count && f->form.fields != NULL; ++i)
	{
		const ui_form_field* field = &f->form.fields[i];
		const bool is_check = form_kind_of(field) == FORM_CHECK;
		if (!is_check || need_natural)
		{
			const ui_mnemonic label = form_label(c, field, dd_slice_u8_make(storage, sizeof storage));
			const float width = ui_text_size(c, UI_FACE_BODY, label.text, INFINITY, false).width;
			if (is_check)
			{
				checks = ui_maxf(checks, (float)m->check + (float)m->gap + width);
			}
			else
			{
				widest = ui_maxf(widest, width);
			}
		}
	}
	if (measure_widest)
	{
		f->widest = widest;
		f->widest_font = tag;
	}
	const float labels = f->label_width > 0.0f ? f->label_width : (widest > 0.0f ? widest + fl.gap * 2.0f : 0.0f);
	fl.natural = ui_maxf(labels + form_min_control, checks) + 2.0f * form_pad;
	if (avail != NULL)
	{
		fl.bounds.width = ui_minf(fl.natural, avail->width);
		fl.bounds.height = avail->height;
	}
	fl.x = fl.bounds.x + form_pad;
	fl.top = fl.bounds.y + form_pad - (float)f->scroll.offset.y;
	fl.width = ui_maxf(0.0f, fl.bounds.width - 2.0f * form_pad);
	fl.content = (float)f->scroll.content.height;
	if (!need_natural && !arranging && fl.content > fl.bounds.height + 0.5f)
	{
		fl.width = ui_maxf(0.0f, fl.width - (float)m->scroll_bar);
	}
	for (int pass = 0; pass < 2; ++pass)
	{
		fl.label_width = f->label_width > 0.0f ? labels : ui_minf(labels, fl.width * form_label_share);
		fl.control_x = fl.x + fl.label_width;
		fl.control_width = ui_maxf(0.0f, fl.width - fl.label_width);
		if (!need_natural && !arranging)
		{
			break;
		}
		float y = 0.0f;
		for (i = 0; i < f->form.field_count && f->form.fields != NULL; ++i)
		{
			(void)form_row_next(&fl, &f->form.fields[i], &y);
		}
		fl.content = 2.0f * form_pad + (i == 0 ? 0.0f : y - fl.row_gap);
		if (pass != 0 || fl.content <= fl.bounds.height + 0.5f)
		{
			break;
		}
		/* A scrollbar narrows the labels and may wrap another line. */
		fl.width = ui_maxf(0.0f, fl.width - (float)m->scroll_bar);
	}
	return fl;
}

static form_layout form_lay_out(ui_ctx* c, ui_form_state* f)
{
	return form_lay_out_ex(c, f, NULL, false);
}

/* The row of a field whose top is at *y, which moves on past it. */
static form_row form_row_next(const form_layout* fl, const ui_form_field* field, float* y)
{
	form_row r;
	ui_ctx* c = fl->ctx;
	const bool check = form_kind_of(field) == FORM_CHECK;
	const float indent = (float)c->theme->metrics.check + fl->gap;
	const float width = ui_maxf(0.0f, check ? fl->width - indent : fl->label_width - fl->gap);
	uint8_t storage[FORM_NAME];
	const ui_mnemonic label = form_label(c, field, dd_slice_u8_make(storage, sizeof storage));
	const float text = width > 0.0f && label.text.len != 0
	                       ? ui_text_size(c, UI_FACE_BODY, label.text, width, true).height
	                       : ui_text_line_height(c, UI_FACE_BODY);
	const float height = ui_maxf(text, form_multiline(field) ? fl->tall : fl->row);
	memset(&r, 0, sizeof r);
	if (field->group != 0)
	{
		const float title = ui_text_size(c, UI_FACE_TITLE, ui_ctx_string(c, field->group), fl->width, true).height;
		r.heading = ui_rectf(fl->x, *y, fl->width, ui_maxf(fl->heading, title + fl->gap));
		*y += r.heading.height;
	}
	r.row = ui_rectf(fl->x, *y, fl->width, height);
	r.label = ui_rectf(fl->x + (check ? indent : 0.0f), *y + (height - text) * 0.5f, width, text);
	r.control = check ? r.row : ui_rectf(fl->control_x, *y, fl->control_width, height);
	*y += height + fl->row_gap;
	return r;
}

/* The row of field index. */
static form_row form_row_of(const form_layout* fl, const ui_form_state* f, uint32_t index)
{
	form_row r;
	float y = fl->top;
	uint32_t i;
	memset(&r, 0, sizeof r);
	for (i = 0; i <= index && i < f->form.field_count; ++i)
	{
		r = form_row_next(fl, &f->form.fields[i], &y);
	}
	return r;
}

/* The field whose row holds a point of the view - its heading's too - or UINT32_MAX. */
static uint32_t form_hit(const form_layout* fl, const ui_form_state* f, ld_pointf at, form_row* out)
{
	float y = fl->top;
	uint32_t i;
	for (i = 0; i < f->form.field_count; ++i)
	{
		const form_row r = form_row_next(fl, &f->form.fields[i], &y);
		if (ld_rectf_contains(r.row, at))
		{
			*out = r;
			return i;
		}
		if (r.row.y > at.y)
		{
			break;
		}
	}
	return UINT32_MAX;
}

/* Where a typed field's text lies in its control, as painted and as the pointer finds it. */
static ld_rectf form_text_box(const ui_ctx* c, const ui_form_field* field, const form_row* r)
{
	const ui_metrics* m = &c->theme->metrics;
	ld_rectf box = r->control;
	if (form_kind_of(field) == FORM_COLOR)
	{
		box.width = ui_maxf(0.0f, box.width - form_swatch - (float)m->gap);
	}
	else if (form_kind_of(field) == FORM_SLIDER)
	{
		box.x = r->control.x + ui_maxf(0.0f, r->control.width - form_slider_value);
		box.width = ui_minf(form_slider_value, r->control.width);
	}
	box.x += (float)m->pad_x;
	box.width = ui_maxf(0.0f, box.width - 2.0f * (float)m->pad_x);
	box.y += (float)m->pad_y;
	box.height = ui_maxf(0.0f, box.height - 2.0f * (float)m->pad_y);
	return box;
}

/* A slider's track in its control. */
static ld_rectf form_track(const ui_ctx* c, const form_row* r)
{
	const float tall = (float)c->theme->metrics.slider_track;
	return ui_rectf(r->control.x, r->row.y + (r->row.height - tall) * 0.5f,
	                ui_maxf(0.0f, r->control.width - form_slider_value), tall);
}

static ld_rectf form_slider_value_box(const form_row* r)
{
	return ui_rectf(r->control.x + ui_maxf(0.0f, r->control.width - form_slider_value), r->control.y,
	                ui_minf(form_slider_value, r->control.width), r->control.height);
}

static uint32_t form_line_flags(const ui_form_field* field)
{
	uint32_t flags = 0;
	if (form_multiline(field))
	{
		flags |= (uint32_t)UI_LINE_MULTILINE;
	}
	if ((field->flags & (uint16_t)UI_FORM_PASSWORD) != 0)
	{
		flags |= (uint32_t)UI_LINE_PASSWORD;
	}
	if (!form_writable(field))
	{
		flags |= (uint32_t)UI_LINE_READ_ONLY;
	}
	if (form_numeric(field->type))
	{
		flags |= (uint32_t)UI_LINE_NUMERIC;
	}
	return flags;
}

/* ---- Drawing -------------------------------------------------------------------------------------------------- */

static void form_paint_field(ui_paint* p, ui_ctx* c, ui_form_state* f, dd_slice_u8 buffer, uint32_t index,
                             const form_row* r, bool focused)
{
	const ui_theme* th = c->theme;
	const ui_metrics* m = &th->metrics;
	const ui_form_field* field = &f->form.fields[index];
	const form_kind kind = form_kind_of(field);
	const bool disabled = (field->flags & (uint16_t)UI_FORM_DISABLED) != 0 || ui_ctx_disabled(c);
	const bool inside = form_inside(field, f->form.data);
	const ui_color text_color = disabled ? th->text_disabled : th->text;
	const bool has_focus = focused && f->focus == index + 1;
	const float radius = (float)m->radius;
	const float line = ui_text_line_height(c, UI_FACE_BODY);
	const float text_y = r->row.y + (r->row.height - line) * 0.5f;
	uint8_t name_storage[FORM_NAME];
	uint8_t storage[FORM_TEXT];
	const ui_mnemonic label = form_label(c, field, dd_slice_u8_make(name_storage, sizeof name_storage));
	if (r->label.width > 0.0f)
	{
		ui_paint_text(p, r->label, UI_FACE_BODY, label.text, text_color, (uint32_t)UI_JUSTIFY_START, true);
	}
	switch (kind)
	{
	case FORM_CHECK:
	{
		const float side = (float)m->check;
		const ld_rectf box = ui_rectf(r->row.x, r->label.y + (line - side) * 0.5f, side, side);
		const uint8_t checked = (inside && f->form.data.p[field->at] != 0) ? UI_CHECK_ON : UI_CHECK_OFF;
		ui_ctrl_paint_check_box(p, box, checked, disabled, f->hot == index + 1 && !disabled);
		if (has_focus)
		{
			ui_paint_focus_ring(p, box, ui_minf(radius, box.width * 0.25f));
		}
		break;
	}
	case FORM_CHOICE:
	{
		const uint32_t choice = inside ? form_choice_of(field, f->form.data.p + field->at) : UINT32_MAX;
		const dd_string chosen = choice != UINT32_MAX ? form_choice_text(c, &field->choices[choice])
		                                              : dd_string_make(NULL, 0);
		const ui_mnemonic words = ui_mnemonic_parse(chosen, dd_slice_u8_make(storage, sizeof storage));
		const float arrow = 12.0f;
		ui_paint_round(p, r->control, radius, f->hot == index + 1 && !disabled ? th->button_hover : th->button);
		ui_paint_text(p,
		              ui_rectf(r->control.x + (float)m->pad_x, text_y,
		                       ui_maxf(0.0f, r->control.width - 2.0f * (float)m->pad_x - arrow), line),
		              UI_FACE_BODY, words.text, disabled ? th->text_disabled : th->button_text,
		              (uint32_t)UI_JUSTIFY_START, false);
		ui_paint_chevron(p,
		                 ui_rectf(r->control.x + r->control.width - (float)m->pad_x - arrow,
		                          r->row.y + (r->row.height - arrow) * 0.5f, arrow, arrow),
		                 (uint32_t)UI_BOTTOM, text_color);
		if (has_focus)
		{
			ui_paint_focus_ring(p, r->control, radius);
		}
		break;
	}
	case FORM_SLIDER:
	{
		const ld_rectf track = form_track(c, r);
		const ld_rectf value_box = form_slider_value_box(r);
		const ld_rectf value_text = form_text_box(c, field, r);
		const float thumb = (float)m->slider_thumb;
		const bool editing = f->editing == index + 1;
		const bool invalid = f->invalid == index + 1;
		double lo;
		double hi;
		float share = 0.0f;
		form_range(field, &lo, &hi);
		if (hi > lo)
		{
			share = ui_clampf((float)((form_value_number(f, index) - lo) / (hi - lo)), 0.0f, 1.0f);
		}
		ui_ctrl_paint_bar(p, track, share, disabled ? th->text_disabled : th->fill);
		ui_paint_ellipse(p,
		                 ui_rectf(track.x + track.width * share - thumb * 0.5f,
		                          track.y + track.height * 0.5f - thumb * 0.5f, thumb, thumb),
		                 th->thumb);
		ui_ctrl_paint_entry_frame(p, th, value_box, false, disabled, editing && has_focus, false, invalid, false);
		if (editing)
		{
			ui_line_paint(p, &f->edit, buffer, value_text, UI_FACE_BODY, form_line_flags(field), th->edit_text,
			              field->cue);
		}
		else
		{
			ui_paint_text(p, value_text, UI_FACE_BODY,
			              form_value_text(c, f, index, dd_slice_u8_make(storage, sizeof storage)), text_color,
			              (uint32_t)UI_JUSTIFY_END, false);
		}
		if (has_focus)
		{
			ui_paint_focus_ring(p, ui_rectf_inset(editing ? value_box : track, -4.0f), 4.0f);
		}
		break;
	}
	case FORM_NUMBER:
	case FORM_TEXT_FIELD:
	case FORM_COLOR:
	{
		const bool editing = f->editing == index + 1;
		const bool invalid = f->invalid == index + 1;
		const ld_rectf box = form_text_box(c, field, r);
		ui_ctrl_paint_entry_frame(p, th, r->control, false, disabled, has_focus, false, invalid, false);
		if (kind == FORM_COLOR && inside)
		{
			uint32_t color;
			const ld_rectf swatch = ui_rectf(r->control.x + r->control.width - form_swatch - (float)m->pad_y,
			                                 r->row.y + (r->row.height - form_swatch) * 0.5f, form_swatch, form_swatch);
			memcpy(&color, f->form.data.p + field->at, sizeof color);
			ui_paint_rect(p, swatch, color);
			ui_paint_border(p, swatch, 1.0f, 0.0f, th->border);
		}
		if (editing)
		{
			ui_line_paint(p, &f->edit, buffer, box, UI_FACE_BODY, form_line_flags(field), th->edit_text, field->cue);
		}
		else
		{
			dd_string value = form_value_text(c, f, index, dd_slice_u8_make(storage, sizeof storage));
			uint8_t dots[FORM_TEXT];
			if (value.len == 0)
			{
				ui_paint_text(p, box, UI_FACE_BODY, field->cue, th->placeholder, (uint32_t)UI_JUSTIFY_START, false);
			}
			else
			{
				if ((field->flags & (uint16_t)UI_FORM_PASSWORD) != 0)
				{
					value = ui_password_dots(value, dd_slice_u8_make(dots, sizeof dots));
				}
				ui_paint_text(p, box, UI_FACE_BODY, value, disabled ? th->text_disabled : th->edit_text,
				              (uint32_t)UI_JUSTIFY_START, form_multiline(field));
			}
		}
		break;
	}
	}
}

static void form_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_form_state* f = state;
	const ui_theme* th = c->theme;
	const form_layout fl = form_lay_out(c, f);
	const dd_slice_u8 buffer = ui_def_buffer(c, d);
	const bool focused = ui_ctx_focused(c);
	const float bottom = fl.bounds.y + fl.bounds.height;
	float y = fl.top;
	uint32_t i;
	ui_scroller_paint(p, &f->scroll, fl.bounds);
	for (i = 0; i < f->form.field_count && f->form.fields != NULL; ++i)
	{
		const ui_form_field* field = &f->form.fields[i];
		const form_row r = form_row_next(&fl, field, &y);
		if ((ld_rectf_is_empty(r.heading) ? r.row.y : r.heading.y) > bottom)
		{
			break;
		}
		if (r.row.y + r.row.height < fl.bounds.y)
		{
			continue;
		}
		if (!ld_rectf_is_empty(r.heading))
		{
			/* A group's heading is set in the title face, as a label's heading is, so it reads as a title. */
			ui_paint_text(p,
			              ui_rectf(r.heading.x, r.heading.y + fl.gap * 0.5f, r.heading.width,
			                       r.heading.height - fl.gap),
			              UI_FACE_TITLE, ui_ctx_string(c, field->group), th->section_text, (uint32_t)UI_JUSTIFY_START,
			              true);
			ui_paint_line(p, ui_pointf(r.heading.x, r.heading.y + r.heading.height - 1.0f),
			              ui_pointf(r.heading.x + r.heading.width, r.heading.y + r.heading.height - 1.0f), 1.0f,
			              th->divider);
		}
		form_paint_field(p, c, f, buffer, i, &r, focused);
	}
}

/* ---- Editing -------------------------------------------------------------------------------------------------- */

/* Writes choice row of field index - its value, where the view accepts its words. Whether it was written. */
static bool form_write_choice(ui_ctx* c, ui_form_state* f, uint32_t index, uint32_t row)
{
	const ui_form_field* field = form_field(f, index);
	if (field == NULL || !form_has_choices(field) || row >= field->choice_count || !form_writable(field) ||
	    !form_inside(field, f->form.data) || !form_view_accepts(c, index, form_choice_text(c, &field->choices[row])))
	{
		return false;
	}
	return form_store_integer(field, f->form.data.p + field->at, field->choices[row].value);
}

/* The struct's value of field index as the line's whole text, in the definition's buffer. False when the edit buffer
   cannot hold a text field's value without silently truncating it. */
static bool form_load_edit(ui_ctx* c, ui_form_state* f, dd_slice_u8 buffer, uint32_t index)
{
	uint8_t storage[FORM_TEXT];
	const ui_form_field* field = form_field(f, index);
	const dd_string text = form_value_text(c, f, index, dd_slice_u8_make(storage, sizeof storage));
	if (buffer.len == 0)
	{
		return false;
	}
	if (field != NULL && form_kind_of(field) == FORM_TEXT_FIELD && text.len >= buffer.len)
	{
		return false;
	}
	{
		size_t n = text.len < buffer.len - 1 ? text.len : buffer.len - 1;
		while (n > 0 && n < text.len && (text.p[n] & 0xC0u) == 0x80u)
		{
			n -= 1;
		}
		if (n != 0)
		{
			memmove(buffer.p, text.p, n);
		}
		buffer.p[n] = 0;
		ui_line_reset(&f->edit, buffer);
	}
	return true;
}

/* Whether the line's text says what the struct holds already: the same text, number or colour. */
static bool form_edit_current(ui_ctx* c, const ui_form_state* f, dd_slice_u8 buffer)
{
	const uint32_t index = f->editing - 1;
	const ui_form_field* field = form_field(f, index);
	const dd_string typed = ui_line_text(&f->edit, buffer);
	uint8_t storage[FORM_TEXT];
	if (field == NULL || !form_inside(field, f->form.data))
	{
		return false;
	}
	switch (form_kind_of(field))
	{
	case FORM_TEXT_FIELD: return dd_string_eq(typed, form_load_text(field, f->form.data.p + field->at));
	case FORM_NUMBER:
	case FORM_SLIDER:
	{
		form_number a;
		form_number b;
		return form_parse_number(field->type, typed, &a) && form_load_number(field, f->form.data.p + field->at, &b) &&
		       a.i == b.i && a.u == b.u && a.d == b.d;
	}
	case FORM_COLOR:
	{
		ui_color a = 0;
		uint32_t b;
		memcpy(&b, f->form.data.p + field->at, sizeof b);
		return ui_ctrl_hex_color_parse(typed, &a) && a == b;
	}
	case FORM_CHECK:
	case FORM_CHOICE:
		return dd_string_eq(typed, form_value_text(c, f, index, dd_slice_u8_make(storage, sizeof storage)));
	}
	return false;
}

static bool form_begin_edit(ui_ctx* c, ui_form_state* f, dd_slice_u8 buffer, uint32_t index, bool select_all)
{
	if (!form_load_edit(c, f, buffer, index))
	{
		return false;
	}
	f->editing = index + 1;
	f->invalid = 0;
	if (select_all)
	{
		f->edit.anchor = 0;
		f->edit.caret = f->edit.len;
	}
	return true;
}

static void form_place_ime(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f)
{
	if (f->editing != 0)
	{
		const uint32_t index = f->editing - 1;
		const ui_form_field* field = form_field(f, index);
		if (field != NULL)
		{
			const form_layout fl = form_lay_out(c, f);
			const form_row r = form_row_of(&fl, f, index);
			ui_line_ime(ic, &f->edit, ui_def_buffer(c, d), form_text_box(c, field, &r), UI_FACE_BODY,
			            form_line_flags(field));
		}
	}
}

/* Ends typing in the field being edited. What was typed was written as it passed, so what shows now is the struct's: a
   refused text gives way to the last value that passed. */
static void form_end_edit(ui_ctx* c, ui_form_state* f)
{
	if (f->open != 0 && f->open == f->editing)
	{
		ui_popup_close(c);
		f->open = 0;
	}
	f->editing = 0;
	f->invalid = 0;
}

/* A path's folders, completed as it is typed: the view's answer to UI_Q_COMPLETIONS in a list below the field. */
static void form_complete(ui_input_ctx* ic, ui_ctx* c, ui_form_state* f, dd_string text, const form_row* r)
{
	const uint32_t index = f->editing - 1;
	const ui_reply* answer = NULL;
	ui_event q;
	size_t count;
	size_t i;
	memset(&q, 0, sizeof q);
	q.type = (uint16_t)UI_Q_COMPLETIONS;
	q.item = (uint64_t)index;
	q.in.text = text;
	if (ui_query(c, &q, &answer) != UI_ANSWERED || answer == NULL || ui_answer_choices(answer) == 0)
	{
		if (f->open != 0)
		{
			ui_popup_close(c);
			f->open = 0;
		}
		return;
	}
	count = ui_answer_choices(answer);
	if (f->open != 0)
	{
		ui_popup_close(c);
		f->open = 0;
	}
	if (ui_popup_list(ic, r->control, 0) != DD_OK)
	{
		return;
	}
	f->open = f->editing;
	for (i = 0; i < count; ++i)
	{
		const ui_choice choice = ui_answer_choice(answer, i);
		if (ui_popup_add(ic, &choice) != DD_OK)
		{
			break;
		}
	}
}

/* What was typed, written where it passes, and the view hears UI_EV_CHANGE; refused, the field shows it so. */
static void form_typed_change(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f)
{
	const dd_slice_u8 buffer = ui_def_buffer(c, d);
	const uint32_t index = f->editing - 1;
	const ui_form_field* field = form_field(f, index);
	const dd_string text = ui_line_text(&f->edit, buffer);
	if (field == NULL)
	{
		return;
	}
	if (form_write_text(c, f, index, text))
	{
		f->invalid = 0;
		(void)ui_emit(ic, (uint16_t)UI_EV_CHANGE, (uint64_t)index);
	}
	else
	{
		f->invalid = f->editing;
	}
	if ((field->flags & (uint16_t)UI_FORM_FOLDER) != 0 && field->type == (uint16_t)UI_TYPE_CHARS)
	{
		const form_layout fl = form_lay_out(c, f);
		const form_row r = form_row_of(&fl, f, index);
		form_complete(ic, c, f, text, &r);
	}
	ui_ctx_dirty(c);
}

/* Keeps field index's row in view. */
static void form_reveal_field(ui_ctx* c, ui_form_state* f, uint32_t index)
{
	const form_layout fl = form_lay_out(c, f);
	const form_row r = form_row_of(&fl, f, index);
	const ld_rectf top = ld_rectf_is_empty(r.heading) ? r.row : r.heading;
	const float y = top.y - fl.bounds.y + (float)f->scroll.offset.y - form_pad;
	(void)ui_scroller_reveal(&f->scroll,
	                         ui_rectf(0.0f, y, r.row.width, r.row.y + r.row.height - top.y + 2.0f * form_pad));
}

/* The keyboard to field index; typing begins at once in a field typed into, its text selected. */
static void form_focus_field(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, uint32_t index,
                             bool by_keyboard)
{
	const ui_form_field* field = form_field(f, index);
	if (field == NULL)
	{
		return;
	}
	if (f->editing != 0 && f->editing != index + 1)
	{
		form_end_edit(c, f);
	}
	f->focus = index + 1;
	if (by_keyboard && form_typed(form_kind_of(field)) && form_kind_of(field) != FORM_SLIDER &&
	    (field->flags & (uint16_t)UI_FORM_DISABLED) == 0)
	{
		(void)form_begin_edit(c, f, ui_def_buffer(c, d), index, true);
	}
	form_reveal_field(c, f, index);
	form_place_ime(ic, c, d, f);
	ui_ctx_dirty(c);
}

/* The next field the keyboard stops at from index, delta 1 on or -1 back, past disabled ones; UINT32_MAX past the ends.
   From UINT32_MAX: the first, or the last. */
static uint32_t form_next_field(const ui_form_state* f, uint32_t index, int32_t delta)
{
	uint32_t i = index;
	uint32_t steps;
	for (steps = 0; steps < f->form.field_count; ++steps)
	{
		if (i == UINT32_MAX)
		{
			i = delta > 0 ? 0 : f->form.field_count - 1;
		}
		else if (delta > 0)
		{
			i = i + 1 < f->form.field_count ? i + 1 : UINT32_MAX;
		}
		else
		{
			i = i > 0 ? i - 1 : UINT32_MAX;
		}
		if (i == UINT32_MAX)
		{
			return UINT32_MAX;
		}
		if ((f->form.fields[i].flags & (uint16_t)UI_FORM_DISABLED) == 0)
		{
			return i;
		}
	}
	return UINT32_MAX;
}

/* The field whose label's mnemonic is key, or UINT32_MAX. */
static uint32_t form_mnemonic(const ui_ctx* c, const ui_form_state* f, uint16_t key)
{
	uint8_t storage[FORM_NAME];
	uint32_t i;
	for (i = 0; i < f->form.field_count; ++i)
	{
		const ui_mnemonic label = form_label(c, &f->form.fields[i], dd_slice_u8_make(storage, sizeof storage));
		if (label.key != 0 && label.key == key && (f->form.fields[i].flags & (uint16_t)UI_FORM_DISABLED) == 0)
		{
			return i;
		}
	}
	return UINT32_MAX;
}

/* A written change: the view hears it, and the field being typed into shows what was written. */
static void form_written(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, uint32_t index)
{
	if (f->editing == index + 1)
	{
		if (!form_load_edit(c, f, ui_def_buffer(c, d), index))
		{
			form_end_edit(c, f);
		}
		else
		{
			f->invalid = 0;
		}
	}
	ui_ctx_dirty(c);
	(void)ui_emit(ic, (uint16_t)UI_EV_CHANGE, (uint64_t)index);
}

/* A number's step up (1) or down (-1): its step, or one, exact for integer types. */
static bool form_step_number(ui_ctx* c, ui_form_state* f, uint32_t index, int32_t direction)
{
	const ui_form_field* field = form_field(f, index);
	const double step = field != NULL && field->step > 0.0 ? field->step : 1.0;
	if (field == NULL || !form_writable(field) || !form_inside(field, f->form.data))
	{
		return false;
	}
	if ((form_signed(field->type) || form_unsigned(field->type)) && step >= 1.0 && step < 18446744073709551616.0 &&
	    floor(step) == step)
	{
		uint8_t* p = f->form.data.p + field->at;
		uint8_t storage[FORM_TEXT];
		form_number cur;
		form_number next;
		const uint64_t delta = (uint64_t)step;
		if (!form_load_number(field, p, &cur))
		{
			return false;
		}
		memset(&next, 0, sizeof next);
		if (form_signed(field->type))
		{
			int64_t lo = 0;
			int64_t hi = 0;
			int64_t v = cur.i;
			if (!form_i64_bounds(field, &lo, &hi))
			{
				return false;
			}
			if (direction > 0)
			{
				if (cur.i >= hi)
				{
					v = hi;
				}
				else
				{
					const uint64_t room = (uint64_t)hi - (uint64_t)cur.i;
					v = delta >= room ? hi : (int64_t)((uint64_t)cur.i + delta);
				}
				if (v < lo)
				{
					v = lo;
				}
			}
			else
			{
				if (cur.i <= lo)
				{
					v = lo;
				}
				else
				{
					const uint64_t room = (uint64_t)cur.i - (uint64_t)lo;
					v = delta >= room ? lo : (int64_t)((uint64_t)cur.i - delta);
				}
				if (v > hi)
				{
					v = hi;
				}
			}
			if (v == cur.i)
			{
				return false;
			}
			next.i = v;
			next.d = (double)v;
		}
		else
		{
			uint64_t lo = 0;
			uint64_t hi = 0;
			uint64_t v = cur.u;
			if (!form_u64_bounds(field, &lo, &hi))
			{
				return false;
			}
			if (direction > 0)
			{
				v = cur.u >= hi ? hi : (delta >= hi - cur.u ? hi : cur.u + delta);
				if (v < lo)
				{
					v = lo;
				}
			}
			else
			{
				v = cur.u <= lo ? lo : (delta >= cur.u - lo ? lo : cur.u - delta);
				if (v > hi)
				{
					v = hi;
				}
			}
			if (v == cur.u)
			{
				return false;
			}
			next.u = v;
			next.d = (double)v;
		}
		if (!form_number_fits(field, &next) ||
		    !form_view_accepts(c, index,
		                       form_format_number(field->type, &next, dd_slice_u8_make(storage, sizeof storage))))
		{
			return false;
		}
		form_store_number(field, p, &next);
		return true;
	}
	{
		const double before = form_value_number(f, index);
		return form_write_value(c, f, index, before + step * (double)direction) &&
		       form_value_number(f, index) != before;
	}
}

/* A slider's value under x. */
static void form_slide(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, uint32_t index,
                       const form_row* r, float x)
{
	const ui_form_field* field = form_field(f, index);
	const ld_rectf track = form_track(c, r);
	const double before = form_value_number(f, index);
	double lo;
	double hi;
	if (field == NULL || track.width <= 0.0f)
	{
		return;
	}
	form_range(field, &lo, &hi);
	if (!(hi > lo))
	{
		return;
	}
	if (form_write_value(c, f, index, lo + (double)ui_clampf((x - track.x) / track.width, 0.0f, 1.0f) * (hi - lo)) &&
	    form_value_number(f, index) != before)
	{
		form_written(ic, c, d, f, index);
	}
	ui_ctx_dirty(c);
}

/* A choice's list, below its control. */
static void form_open_choices(ui_input_ctx* ic, ui_form_state* f, uint32_t index, const form_row* r)
{
	ui_ctx* c = ui_input_base(ic);
	const ui_form_field* field = form_field(f, index);
	uint32_t current;
	uint32_t i;
	if (field == NULL || !form_writable(field) || !form_inside(field, f->form.data))
	{
		return;
	}
	current = form_choice_of(field, f->form.data.p + field->at);
	if (ui_popup_list(ic, r->control, current != UINT32_MAX ? current + 1 : 0) != DD_OK)
	{
		return;
	}
	f->open = index + 1;
	for (i = 0; i < field->choice_count; ++i)
	{
		ui_choice row;
		memset(&row, 0, sizeof row);
		row.text = form_choice_text(c, &field->choices[i]);
		row.item = (uint64_t)i;
		if (i == current)
		{
			row.flags = (uint32_t)UI_CHOICE_CHECKED;
		}
		if (ui_popup_add(ic, &row) != DD_OK)
		{
			break;
		}
	}
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

static bool form_press(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, const ui_input* in)
{
	const form_layout fl = form_lay_out(c, f);
	const dd_slice_u8 buffer = ui_def_buffer(c, d);
	const ui_form_field* field;
	form_row r;
	uint32_t index;
	if (ui_scroller_input(ic, &f->scroll, fl.bounds, in))
	{
		ui_ctx_dirty(c);
		return true;
	}
	if (in->button != (uint16_t)UI_POINTER_LEFT)
	{
		return false;
	}
	ui_input_focus(ic);
	memset(&r, 0, sizeof r);
	index = form_hit(&fl, f, in->at, &r);
	if (index == UINT32_MAX)
	{
		form_end_edit(c, f);
		ui_ctx_dirty(c);
		return true;
	}
	field = &f->form.fields[index];
	if ((field->flags & (uint16_t)UI_FORM_DISABLED) != 0)
	{
		return true;
	}
	if (f->editing != 0 && f->editing != index + 1)
	{
		form_end_edit(c, f);
	}
	f->focus = index + 1;
	switch (form_kind_of(field))
	{
	case FORM_CHECK:
		if (form_inside(field, f->form.data) &&
		    form_write_value(c, f, index, f->form.data.p[field->at] != 0 ? 0.0 : 1.0))
		{
			form_written(ic, c, d, f, index);
		}
		break;
	case FORM_CHOICE: form_open_choices(ic, f, index, &r); break;
	case FORM_SLIDER:
		if (form_writable(field))
		{
			if (ld_rectf_contains(form_slider_value_box(&r), in->at))
			{
				if (f->editing != index + 1 && !form_begin_edit(c, f, buffer, index, false))
				{
					break;
				}
				(void)ui_line_input(ic, &f->edit, buffer, ui_def_extra(c, d), form_text_box(c, field, &r), UI_FACE_BODY,
				                    form_line_flags(field), in);
				if (f->edit.selecting != 0)
				{
					ui_input_capture(ic);
				}
			}
			else
			{
				if (f->editing == index + 1)
				{
					form_end_edit(c, f);
				}
				f->dragging = index + 1;
				ui_input_capture(ic);
				form_slide(ic, c, d, f, index, &r, in->at.x);
			}
		}
		break;
	case FORM_NUMBER:
	case FORM_TEXT_FIELD:
	case FORM_COLOR:
		if (f->editing != index + 1 && !form_begin_edit(c, f, buffer, index, false))
		{
			break;
		}
		(void)ui_line_input(ic, &f->edit, buffer, ui_def_extra(c, d), form_text_box(c, field, &r), UI_FACE_BODY,
		                    form_line_flags(field), in);
		if (f->edit.selecting != 0)
		{
			ui_input_capture(ic);
		}
		break;
	}
	ui_ctx_dirty(c);
	return true;
}

static bool form_move(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, const ui_input* in)
{
	const form_layout fl = form_lay_out(c, f);
	form_row r;
	uint32_t index;
	memset(&r, 0, sizeof r);
	if (ui_scroller_input(ic, &f->scroll, fl.bounds, in))
	{
		ui_ctx_dirty(c);
		return true;
	}
	if (f->dragging != 0)
	{
		r = form_row_of(&fl, f, f->dragging - 1);
		form_slide(ic, c, d, f, f->dragging - 1, &r, in->at.x);
		return true;
	}
	if (f->editing != 0 && f->edit.selecting != 0)
	{
		const ui_form_field* field = form_field(f, f->editing - 1);
		r = form_row_of(&fl, f, f->editing - 1);
		if (field != NULL)
		{
			(void)ui_line_input(ic, &f->edit, ui_def_buffer(c, d), ui_def_extra(c, d), form_text_box(c, field, &r),
			                    UI_FACE_BODY, form_line_flags(field), in);
		}
		ui_ctx_dirty(c);
		return true;
	}
	index = form_hit(&fl, f, in->at, &r);
	if ((index == UINT32_MAX ? 0u : index + 1) != f->hot)
	{
		f->hot = index == UINT32_MAX ? 0u : index + 1;
		ui_ctx_dirty(c);
	}
	const bool over_text = index != UINT32_MAX && form_typed(form_kind_of(&f->form.fields[index])) &&
	                       (form_kind_of(&f->form.fields[index]) != FORM_SLIDER ||
	                        ld_rectf_contains(form_slider_value_box(&r), in->at));
	if (over_text)
	{
		ui_input_cursor(ic, UI_CURSOR_TEXT);
	}
	else
	{
		ui_input_cursor(ic, UI_CURSOR_ARROW);
	}
	return true;
}

static bool form_release(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, const ui_input* in)
{
	const form_layout fl = form_lay_out(c, f);
	if (ui_scroller_input(ic, &f->scroll, fl.bounds, in))
	{
		ui_ctx_dirty(c);
		return true;
	}
	if (f->dragging != 0)
	{
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return true;
		}
		f->dragging = 0;
		ui_input_release(ic);
		ui_ctx_dirty(c);
		return true;
	}
	if (f->editing != 0 && f->edit.selecting != 0)
	{
		const ui_form_field* field;
		form_row r;
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return true;
		}
		field = form_field(f, f->editing - 1);
		r = form_row_of(&fl, f, f->editing - 1);
		if (field != NULL)
		{
			(void)ui_line_input(ic, &f->edit, ui_def_buffer(c, d), ui_def_extra(c, d), form_text_box(c, field, &r),
			                    UI_FACE_BODY, form_line_flags(field), in);
		}
		f->edit.selecting = 0;
		ui_input_release(ic);
		ui_ctx_dirty(c);
		return true;
	}
	if (ui_input_captured(ic))
	{
		ui_input_release(ic);
	}
	return false;
}

/* Keys while a field types: a number's step, the line's own, and what the line passes on. */
static bool form_key_typing(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, const ui_input* in)
{
	const uint32_t index = f->editing - 1;
	const ui_form_field* field = form_field(f, index);
	const form_layout fl = form_lay_out(c, f);
	const form_row r = form_row_of(&fl, f, index);
	uint32_t did;
	if (field == NULL)
	{
		return false;
	}
	if ((form_kind_of(field) == FORM_NUMBER || form_kind_of(field) == FORM_SLIDER) && ui_key_plain(in) &&
	    (in->key == (uint16_t)UI_KEY_UP || in->key == (uint16_t)UI_KEY_DOWN))
	{
		if (form_step_number(c, f, index, in->key == (uint16_t)UI_KEY_UP ? 1 : -1))
		{
			form_written(ic, c, d, f, index);
		}
		return true;
	}
	did = ui_line_input(ic, &f->edit, ui_def_buffer(c, d), ui_def_extra(c, d), form_text_box(c, field, &r),
	                    UI_FACE_BODY, form_line_flags(field), in);
	if ((did & (uint32_t)UI_LINE_CHANGED) != 0)
	{
		form_typed_change(ic, c, d, f);
	}
	if ((did & (uint32_t)(UI_LINE_COMMIT | UI_LINE_CANCEL)) != 0)
	{
		/* Enter and Escape end the typing and go on, to the view's default and cancel buttons. */
		form_end_edit(c, f);
		ui_ctx_dirty(c);
		return false;
	}
	if ((did & (uint32_t)UI_LINE_TAKEN) != 0)
	{
		ui_ctx_dirty(c);
		return true;
	}
	return false;
}

/* Keys to a field that is not typing: a check's Space, a choice's list and steps, a slider's steps, a number's, and
   typing begun in a field typed into. */
static bool form_key_field(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, const ui_input* in)
{
	const uint32_t index = f->focus - 1;
	const ui_form_field* field = form_field(f, index);
	const uint16_t key = in->key;
	if (field == NULL || !ui_key_plain(in) || (field->flags & (uint16_t)UI_FORM_DISABLED) != 0)
	{
		return false;
	}
	switch (form_kind_of(field))
	{
	case FORM_CHECK:
		if (key != (uint16_t)UI_KEY_SPACE || !form_inside(field, f->form.data))
		{
			return false;
		}
		if (form_write_value(c, f, index, f->form.data.p[field->at] != 0 ? 0.0 : 1.0))
		{
			form_written(ic, c, d, f, index);
		}
		return true;
	case FORM_CHOICE:
	{
		const uint32_t current = form_inside(field, f->form.data) ? form_choice_of(field, f->form.data.p + field->at)
		                                                          : UINT32_MAX;
		uint32_t next;
		if (key == (uint16_t)UI_KEY_SPACE || key == (uint16_t)FORM_KEY_F4)
		{
			const form_layout fl = form_lay_out(c, f);
			const form_row r = form_row_of(&fl, f, index);
			form_open_choices(ic, f, index, &r);
			return true;
		}
		if (key != (uint16_t)UI_KEY_UP && key != (uint16_t)UI_KEY_DOWN)
		{
			return false;
		}
		if (current == UINT32_MAX)
		{
			next = 0;
		}
		else if (key == (uint16_t)UI_KEY_UP)
		{
			next = current > 0 ? current - 1 : current;
		}
		else
		{
			next = current + 1 < field->choice_count ? current + 1 : current;
		}
		if (next != current && form_write_choice(c, f, index, next))
		{
			form_written(ic, c, d, f, index);
		}
		return true;
	}
	case FORM_SLIDER:
	{
		double lo;
		double hi;
		double value;
		if (key == (uint16_t)UI_KEY_LEFT || key == (uint16_t)UI_KEY_DOWN)
		{
			if (form_step_number(c, f, index, -1))
			{
				form_written(ic, c, d, f, index);
			}
			return true;
		}
		if (key == (uint16_t)UI_KEY_RIGHT || key == (uint16_t)UI_KEY_UP)
		{
			if (form_step_number(c, f, index, 1))
			{
				form_written(ic, c, d, f, index);
			}
			return true;
		}
		form_range(field, &lo, &hi);
		if (key == (uint16_t)UI_KEY_HOME)
		{
			value = lo;
		}
		else if (key == (uint16_t)UI_KEY_END)
		{
			value = hi;
		}
		else
		{
			break;
		}
		if (form_value_number(f, index) != value && form_write_value(c, f, index, value))
		{
			form_written(ic, c, d, f, index);
		}
		return true;
	}
	case FORM_NUMBER:
		if (key == (uint16_t)UI_KEY_UP || key == (uint16_t)UI_KEY_DOWN)
		{
			if (form_step_number(c, f, index, key == (uint16_t)UI_KEY_UP ? 1 : -1))
			{
				form_written(ic, c, d, f, index);
			}
			return true;
		}
		break;
	case FORM_TEXT_FIELD:
	case FORM_COLOR: break;
	}
	/* Moving, deleting, or F2: typing begins where the caret is, at the end. */
	if (key == (uint16_t)UI_KEY_ENTER || key == (uint16_t)UI_KEY_ESCAPE || key == (uint16_t)UI_KEY_TAB ||
	    key == (uint16_t)UI_KEY_UP || key == (uint16_t)UI_KEY_DOWN || !form_writable(field))
	{
		return false;
	}
	if (!form_begin_edit(c, f, ui_def_buffer(c, d), index, false))
	{
		return false;
	}
	if (key == (uint16_t)FORM_KEY_F2)
	{
		form_place_ime(ic, c, d, f);
		ui_ctx_dirty(c);
		return true;
	}
	return form_key_typing(ic, c, d, f, in);
}

static bool form_key(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_form_state* f, const ui_input* in)
{
	const uint16_t mods = (uint16_t)(in->mods & (uint16_t)UI_MOD_MASK);
	if (mods == (uint16_t)UI_MOD_ALT)
	{
		/* Alt and a label's marked letter take the keyboard to its field. */
		const uint32_t index = form_mnemonic(c, f, (uint16_t)(in->key & (uint16_t)UI_KEY_MASK));
		if (index == UINT32_MAX)
		{
			return false;
		}
		form_focus_field(ic, c, d, f, index, true);
		return true;
	}
	if (f->open != 0 && ui_popup_is_open(c) && ui_key_plain(in))
	{
		/* The keys that work its list stay with the field. */
		switch (in->key)
		{
		case UI_KEY_DOWN: return ui_popup_step(ic, 1);
		case UI_KEY_UP: return ui_popup_step(ic, -1);
		case UI_KEY_ENTER: return ui_popup_choose(ic);
		case UI_KEY_ESCAPE:
			ui_popup_close(c);
			f->open = 0;
			return true;
		default: break;
		}
	}
	if (in->key == (uint16_t)UI_KEY_TAB && (mods & (uint16_t)(UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_META)) == 0)
	{
		const uint32_t from = f->focus != 0 ? f->focus - 1 : UINT32_MAX;
		const uint32_t next = form_next_field(f, from, (mods & (uint16_t)UI_MOD_SHIFT) != 0 ? -1 : 1);
		if (next == UINT32_MAX)
		{
			/* Past its last field the keyboard goes on to the next control. */
			form_end_edit(c, f);
			ui_ctx_dirty(c);
			return false;
		}
		form_focus_field(ic, c, d, f, next, true);
		return true;
	}
	if (f->editing != 0)
	{
		return form_key_typing(ic, c, d, f, in);
	}
	return form_key_field(ic, c, d, f, in);
}

static bool form_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_form_state* f = state;
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN: return form_press(ic, c, d, f, in);
	case UI_IN_POINTER_MOVE: return form_move(ic, c, d, f, in);
	case UI_IN_POINTER_UP: return form_release(ic, c, d, f, in);
	case UI_IN_POINTER_LEAVE:
		if (f->hot != 0)
		{
			f->hot = 0;
			ui_ctx_dirty(c);
		}
		return false;
	case UI_IN_CAPTURE_LOST:
	{
		const form_layout fl = form_lay_out(c, f);
		f->dragging = 0;
		f->edit.selecting = 0;
		(void)ui_scroller_input(ic, &f->scroll, fl.bounds, in);
		ui_ctx_dirty(c);
		return true;
	}
	case UI_IN_WHEEL:
	{
		const form_layout fl = form_lay_out(c, f);
		if (!ui_scroller_input(ic, &f->scroll, fl.bounds, in))
		{
			return false;
		}
		ui_ctx_dirty(c);
		return true;
	}
	case UI_IN_KEY_DOWN: return form_key(ic, c, d, f, in);
	case UI_IN_TEXT:
	case UI_IN_COMPOSE:
	{
		const ui_form_field* field = f->focus != 0 ? form_field(f, f->focus - 1) : NULL;
		if (f->editing == 0)
		{
			/* Typing into a field not yet typing replaces its text. */
			if (field == NULL || !form_typed(form_kind_of(field)) || !form_writable(field) ||
			    !form_begin_edit(c, f, ui_def_buffer(c, d), f->focus - 1, true))
			{
				return false;
			}
		}
		return form_key_typing(ic, c, d, f, in);
	}
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			form_end_edit(c, f);
			f->dragging = 0;
			ui_ctx_dirty(c);
		}
		else if (f->focus == 0)
		{
			const uint32_t first = form_next_field(f, UINT32_MAX, 1);
			f->focus = first != UINT32_MAX ? first + 1 : 0u;
			ui_ctx_dirty(c);
		}
		else if (f->editing != 0)
		{
			form_place_ime(ic, c, d, f);
		}
		return false;
	default: return false;
	}
}

/* ui's own commands on the field typing: cut, copy, paste, undo and the rest. */
static bool form_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_form_state* f = state;
	const ui_form_field* field = f->editing != 0 ? form_field(f, f->editing - 1) : NULL;
	uint32_t did;
	if (field == NULL)
	{
		return false;
	}
	did = ui_line_command(ic, &f->edit, ui_def_buffer(c, d), ui_def_extra(c, d), form_line_flags(field), command, run);
	if (!run)
	{
		return did != 0;
	}
	if ((did & (uint32_t)UI_LINE_CHANGED) != 0)
	{
		form_typed_change(ic, c, d, f);
	}
	if (did != 0)
	{
		ui_ctx_dirty(c);
	}
	return did != 0;
}

/* A choice chosen from its list, or a path's completion. */
static void form_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                       const ui_choice* choice)
{
	ui_ctx* c = ui_input_base(ic);
	ui_form_state* f = state;
	const uint32_t index = f->open != 0 ? f->open - 1 : UINT32_MAX;
	const ui_form_field* field = form_field(f, index);
	switch (news)
	{
	case UI_POPUP_CHOSEN:
		f->open = 0;
		if (field == NULL)
		{
			break;
		}
		if (form_kind_of(field) == FORM_CHOICE)
		{
			if (form_write_choice(c, f, index, row))
			{
				form_written(ic, c, d, f, index);
			}
		}
		else if (choice != NULL && f->editing == index + 1)
		{
			ui_line_set(&f->edit, ui_def_buffer(c, d), ui_def_extra(c, d), choice->text);
			form_typed_change(ic, c, d, f);
		}
		break;
	case UI_POPUP_DISMISSED: f->open = 0; break;
	default: break;
	}
	ui_ctx_dirty(c);
}

/* ---- The snapshot and the agent ------------------------------------------------------------------------------- */

static uint32_t form_role(form_kind kind)
{
	switch (kind)
	{
	case FORM_CHECK: return (uint32_t)UI_ROLE_CHECK_BOX;
	case FORM_NUMBER: return (uint32_t)UI_ROLE_SPIN_BOX;
	case FORM_SLIDER: return (uint32_t)UI_ROLE_SLIDER;
	case FORM_TEXT_FIELD: return (uint32_t)UI_ROLE_EDIT;
	case FORM_CHOICE: return (uint32_t)UI_ROLE_COMBO_BOX;
	case FORM_COLOR: return (uint32_t)UI_ROLE_COLOR_WELL;
	}
	return (uint32_t)UI_ROLE_EDIT;
}

/* Each field as a node below the form's: its label as its name, its value, its range, its state, and what the agent
   may do to it - by the key of its index and one. A password's text is never given. */
static void form_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	ui_form_state* f = state;
	const form_layout fl = form_lay_out(c, f);
	const bool focused = ui_ctx_focused(c);
	float y = fl.top;
	uint32_t i;
	(void)d;
	node->value = (double)f->form.field_count;
	if (fl.content > fl.bounds.height + 0.5f)
	{
		node->state |= (uint64_t)UI_STATE_SCROLLABLE;
		node->actions |= (uint64_t)UI_CAN_SCROLL;
	}
	for (i = 0; i < f->form.field_count && f->form.fields != NULL; ++i)
	{
		const ui_form_field* field = &f->form.fields[i];
		const form_row r = form_row_next(&fl, field, &y);
		const form_kind kind = form_kind_of(field);
		uint8_t name_storage[FORM_NAME];
		uint8_t text_storage[FORM_TEXT];
		const ui_mnemonic label = form_label(c, field, dd_slice_u8_make(name_storage, sizeof name_storage));
		ui_snapshot_entry entry;
		memset(&entry, 0, sizeof entry);
		entry.key = (uint64_t)i + 1;
		entry.name = label.text;
		entry.hint = field->name;
		entry.role = form_role(kind);
		entry.bounds = kind == FORM_CHECK ? r.row : r.control;
		entry.value = form_value_number(f, i);
		entry.state = (uint64_t)UI_STATE_FOCUSABLE;
		entry.actions = (uint64_t)UI_CAN_FOCUS;
		if ((field->flags & (uint16_t)UI_FORM_PASSWORD) != 0)
		{
			entry.state |= (uint64_t)UI_STATE_PASSWORD;
		}
		else
		{
			entry.text = form_value_text(c, f, i, dd_slice_u8_make(text_storage, sizeof text_storage));
		}
		if (kind == FORM_NUMBER || kind == FORM_SLIDER)
		{
			form_range(field, &entry.min, &entry.max);
		}
		else if (kind == FORM_CHOICE)
		{
			entry.min = 0.0;
			entry.max = (double)field->choice_count - 1.0;
		}
		if (kind == FORM_CHECK)
		{
			entry.state |= (uint64_t)UI_STATE_CHECKABLE;
			if (entry.value != 0.0)
			{
				entry.state |= (uint64_t)UI_STATE_CHECKED;
			}
		}
		if (form_multiline(field))
		{
			entry.state |= (uint64_t)UI_STATE_MULTILINE;
		}
		if ((field->flags & (uint16_t)UI_FORM_DISABLED) != 0)
		{
			entry.state |= (uint64_t)UI_STATE_DISABLED;
		}
		if ((field->flags & (uint16_t)UI_FORM_READ_ONLY) != 0)
		{
			entry.state |= (uint64_t)UI_STATE_READ_ONLY;
		}
		if (f->invalid == i + 1)
		{
			entry.state |= (uint64_t)UI_STATE_INVALID;
		}
		if (focused && f->focus == i + 1)
		{
			entry.state |= (uint64_t)UI_STATE_FOCUSED;
		}
		if (r.row.y + r.row.height <= fl.bounds.y || r.row.y >= fl.bounds.y + fl.bounds.height)
		{
			entry.state |= (uint64_t)UI_STATE_OFFSCREEN;
		}
		if (form_writable(field))
		{
			switch (kind)
			{
			case FORM_CHECK: entry.actions |= (uint64_t)(UI_CAN_TOGGLE | UI_CAN_SET_TEXT | UI_CAN_SET_VALUE); break;
			case FORM_CHOICE: entry.actions |= (uint64_t)(UI_CAN_SELECT | UI_CAN_SET_TEXT | UI_CAN_SET_VALUE); break;
			case FORM_NUMBER:
			case FORM_SLIDER:
			case FORM_COLOR: entry.actions |= (uint64_t)(UI_CAN_SET_TEXT | UI_CAN_SET_VALUE); break;
			case FORM_TEXT_FIELD: entry.actions |= (uint64_t)UI_CAN_SET_TEXT; break;
			}
		}
		if (!ui_snapshot_add(sc, &entry))
		{
			break;
		}
	}
}

/* The agent's actions on a field, named by its index and one, through the checks a person's typing passes: a check
   toggled or set, a text set, a value held to the field's range and step, a choice selected by its value; and the
   form scrolled. */
static dd_status form_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_form_state* f = state;
	const uint32_t index = action->key != 0 && action->key <= (uint64_t)f->form.field_count
	                           ? (uint32_t)(action->key - 1)
	                           : UINT32_MAX;
	const ui_form_field* field = form_field(f, index);
	bool written = false;
	if (action->key == 0)
	{
		if (action->kind == (uint32_t)UI_DO_SCROLL)
		{
			if (ui_scroller_by(&f->scroll, action->delta))
			{
				ui_ctx_dirty(c);
			}
			return DD_OK;
		}
		return DD_UNSUPPORTED;
	}
	if (field == NULL)
	{
		return DD_NOT_FOUND;
	}
	switch (action->kind)
	{
	case UI_DO_FOCUS:
	case UI_DO_SCROLL:
		ui_input_focus(ic);
		form_focus_field(ic, c, d, f, index, action->kind == (uint32_t)UI_DO_FOCUS);
		return DD_OK;
	case UI_DO_TOGGLE:
	{
		bool now;
		if (form_kind_of(field) != FORM_CHECK)
		{
			return DD_UNSUPPORTED;
		}
		if (!form_writable(field) || !form_inside(field, f->form.data))
		{
			return DD_ACCESS_DENIED;
		}
		now = action->number < 0.0 ? f->form.data.p[field->at] == 0 : action->number != 0.0;
		written = form_write_value(c, f, index, now ? 1.0 : 0.0);
		break;
	}
	case UI_DO_SET_TEXT:
		if (!form_writable(field))
		{
			return DD_ACCESS_DENIED;
		}
		written = form_write_text(c, f, index, action->text);
		break;
	case UI_DO_SET_VALUE:
	case UI_DO_SELECT:
		if (action->kind == (uint32_t)UI_DO_SELECT && form_kind_of(field) != FORM_CHOICE)
		{
			return DD_UNSUPPORTED;
		}
		if (form_kind_of(field) == FORM_TEXT_FIELD)
		{
			return DD_UNSUPPORTED;
		}
		if (!form_writable(field))
		{
			return DD_ACCESS_DENIED;
		}
		written = form_write_value(c, f, index, action->number);
		break;
	default: return DD_UNSUPPORTED;
	}
	if (!written)
	{
		return DD_INVALID_ARGUMENT;
	}
	form_written(ic, c, d, f, index);
	return DD_OK;
}

/* ---- The rest of its life ------------------------------------------------------------------------------------- */

static const char* form_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->capacity < (uint32_t)FORM_MIN_BUFFER)
	{
		return "a form's buffer holds what is typed into a field: at least 32 bytes";
	}
	return NULL;
}

/* Whether a struct and its table are bound as bind.h says: each field of a type a form shows, inside the struct, the
   size its type takes, its choices of an integer type, its numbers finite. */
static dd_status form_check_fields(const ui_form* form)
{
	uint32_t i;
	if ((form->field_count != 0 && form->fields == NULL) || (form->data.len != 0 && form->data.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	for (i = 0; i < form->field_count; ++i)
	{
		const ui_form_field* field = &form->fields[i];
		const bool known = field->type == (uint16_t)UI_TYPE_BOOL || field->type == (uint16_t)UI_TYPE_CHARS ||
		                   field->type == (uint16_t)UI_TYPE_COLOR || form_numeric(field->type);
		if (!known || !form_inside(field, form->data))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (field->type != (uint16_t)UI_TYPE_CHARS && field->size != form_type_size(field->type))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (field->choice_count != 0 &&
		    (field->choices == NULL || !(form_signed(field->type) || form_unsigned(field->type))))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (!isfinite(field->min) || !isfinite(field->max) || !isfinite(field->step) || field->step < 0.0)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	return DD_OK;
}

/* The application wrote the struct: the field typing shows it, unless what is typed says it already. */
static void form_reread(ui_ctx* c, const ui_def* d, ui_form_state* f)
{
	const dd_slice_u8 buffer = ui_def_buffer(c, d);
	if (f->editing != 0 && f->editing <= f->form.field_count && !form_edit_current(c, f, buffer))
	{
		if (!form_load_edit(c, f, buffer, f->editing - 1))
		{
			form_end_edit(c, f);
		}
		else
		{
			f->invalid = 0;
		}
	}
}

static void form_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_form_state* f = state;
	(void)c;
	(void)d;
	f->editing = 0;
	f->invalid = 0;
	f->hot = 0;
	f->dragging = 0;
	f->open = 0;
	f->widest_font = 0;
	if (f->focus > f->form.field_count)
	{
		f->focus = 0;
	}
}

static void form_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_form_state* f = state;
	f->widest_font = 0;
	form_reread(c, d, f);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void form_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	const form_layout fl = form_lay_out_ex(ui_layout_base(l), (ui_form_state*)state, &avail, false);
	(void)d;
	*out = ui_sizef(ui_minf(fl.natural, avail.width), ui_minf(fl.content, avail.height));
}

static void form_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	ui_form_state* f = state;
	const form_layout fl = form_lay_out_ex(ui_layout_base(l), f, NULL, true);
	(void)d;
	ui_scroller_set(&f->scroll, ui_sizef(bounds.width, fl.content), ui_sizef(bounds.width, bounds.height),
	                (uint8_t)UI_AXIS_Y);
}

static dd_status form_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_form_state* f = state;
	switch (bound->kind)
	{
	case UI_BOUND_NONE:
		form_end_edit(c, f);
		if (f->open != 0)
		{
			ui_popup_close(c);
		}
		memset(&f->form, 0, sizeof f->form);
		f->focus = 0;
		f->hot = 0;
		f->dragging = 0;
		f->open = 0;
		f->widest_font = 0;
		ui_ctx_relayout(c);
		return DD_OK;
	case UI_BOUND_FORM:
	{
		const dd_status status = form_check_fields(&bound->as.form);
		if (status != DD_OK)
		{
			return status;
		}
		if (f->open != 0)
		{
			ui_popup_close(c);
			f->open = 0;
		}
		f->form = bound->as.form;
		f->dragging = 0;
		f->invalid = 0;
		f->widest_font = 0;
		if (f->focus > f->form.field_count)
		{
			f->focus = 0;
		}
		if (f->hot > f->form.field_count)
		{
			f->hot = 0;
		}
		if (f->editing > f->form.field_count)
		{
			f->editing = 0;
		}
		form_reread(c, d, f);
		ui_ctx_relayout(c);
		return DD_OK;
	}
	case UI_BOUND_RECORDS:
	case UI_BOUND_TEXT:
	case UI_BOUND_DOCUMENT:
	case UI_BOUND_DIFF:
	case UI_BOUND_BYTES:
	case UI_BOUND_PIXELS: return DD_INVALID_ARGUMENT;
	}
	return DD_INVALID_ARGUMENT;
}

/* The application wrote a field - key its index and one, 0 every one - itself. */
static void form_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_form_state* f = state;
	if (key == 0 || key == (uint64_t)f->editing)
	{
		form_reread(c, d, f);
	}
	ui_ctx_dirty(c);
}

static void form_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_form_state* f = state;
	(void)d;
	if (key != 0 && key <= (uint64_t)f->form.field_count)
	{
		form_reveal_field(c, f, (uint32_t)(key - 1));
		ui_ctx_dirty(c);
	}
}

static void form_close(ui_ctx* c, const ui_def* d, void* state)
{
	ui_form_state* f = state;
	(void)d;
	form_end_edit(c, f);
	if (f->open != 0)
	{
		ui_popup_close(c);
		f->open = 0;
	}
	f->dragging = 0;
}

static const ui_kind_ops form_ops = {
	.kind = (uint32_t)UI_FORM,
	.state_size = (uint32_t)sizeof(ui_form_state),
	.state_align = (uint32_t)_Alignof(ui_form_state),
	.flags = (uint32_t)(UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_BUFFER | UI_KIND_BINDS | UI_KIND_TEXT_INPUT |
                        UI_KIND_WHEEL | UI_KIND_HOVER),
	.role = (uint32_t)UI_ROLE_FORM,
	.check = form_check,
	.init = form_init,
	.update = form_update,
	.measure = form_measure,
	.arrange = form_arrange,
	.paint = form_paint,
	.input = form_input,
	.command = form_command,
	.popup = form_popup,
	.bind = form_bind,
	.changed = form_changed,
	.reveal = form_reveal,
	.snapshot = form_snapshot,
	.act = form_act,
	.close = form_close,
};

const ui_kind_ops* ui_ops_form(void)
{
	return &form_ops;
}
