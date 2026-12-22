// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: bindings - records, texts, documents, diffs, bytes, cells, pixels and forms handed to the kind that shows
// them, records checked first as bind.h says; and what the kinds read records by: positions in the order, keys, state
// bytes, sections, and each field as a number, as text and as a person reads it.

#include "core.h"

#include <inttypes.h>
#include <stdio.h>

/* ---- Handing a binding to its kind ---------------------------------------------------------------------------- */

dd_status ui_core_bind(ui_view* view, uint32_t id, const ui_bound* bound)
{
	uint32_t row = ui_core_find(view, id);
	const ui_def* d;
	ui_kind kind;
	const ui_kind_ops* ops;
	void* state;
	ui_window* w = view->window;
	ui_ctx c;
	ui_theme unshown;
	dd_status st;
	bool changed;
	if (row >= view->count)
	{
		return DD_NOT_FOUND;
	}
	d = &view->def[row];
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		return DD_INVALID_ARGUMENT;
	}
	ops = ui_kind_ops_of(kind);
	state = ui_core_state((uint8_t*)view, d);
	if (ops == NULL || ops->bind == NULL || (ops->flags & UI_KIND_BINDS) == 0 || state == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (w != NULL)
	{
		ui_core_begin(w);
		ui_core_ctx(w, view, row, ui_core_block(view), 0, &c);
	}
	else
	{
		/* A view not shown yet: its kind keeps the binding, with no window to draw in, measuring what it must by the
		   default metrics and no fonts. */
		memset(&c, 0, sizeof c);
		ui_theme_defaults(false, &unshown);
		c.theme = &unshown;
		c.view = view;
		c.defs = view->def;
		c.count = view->count;
		c.row = row;
		c.base = (uint8_t*)view;
		c.base_size = view->size;
		c.state = state;
		c.scale = 1.0f;
	}
	st = ops->bind(&c, d, state, bound);
	changed = st == DD_OK;
	if (st != DD_OK && bound->kind != UI_BOUND_NONE)
	{
		/* A refused binding lets go of the one before: the application rebinds after it rebuilds, so what that one
		   held may be freed already. */
		ui_bound none;
		memset(&none, 0, sizeof none);
		none.kind = UI_BOUND_NONE;
		changed = ops->bind(&c, d, state, &none) == DD_OK;
	}
	if (w != NULL)
	{
		if (changed)
		{
			ui_control* control = (ui_control*)state;
			control->live |= (uint16_t)(UI_DIRTY | UI_RELAYOUT);
			ui_core_relayout_control(w, view, row);
			ui_core_access(w, view, (uint32_t)UI_ACCESS_STRUCTURE, id);
		}
		ui_core_end(w);
	}
	return st;
}

/* ---- Checking records ----------------------------------------------------------------------------------------- */

/* The bytes a field takes in its record; 0 for one that takes none, and false for a type that is none. */
static bool field_size(const ui_field* f, size_t* size)
{
	switch (f->type)
	{
	case UI_TYPE_U8:
	case UI_TYPE_BOOL: *size = 1; return true;
	case UI_TYPE_U16: *size = 2; return true;
	case UI_TYPE_U32:
	case UI_TYPE_I32:
	case UI_TYPE_F32:
	case UI_TYPE_TEXT_ID:
	case UI_TYPE_COLOR: *size = 4; return true;
	case UI_TYPE_U64:
	case UI_TYPE_I64:
	case UI_TYPE_F64:
	case UI_TYPE_TIME:
	case UI_TYPE_BYTES:
	case UI_TYPE_DURATION:
	case UI_TYPE_WH32: *size = 8; return true;
	case UI_TYPE_REF: *size = sizeof(dd_ref); return true;
	case UI_TYPE_STRING: *size = sizeof(dd_string); return true;
	case UI_TYPE_CHARS: *size = f->size; return f->size != 0;
	case UI_TYPE_QUERY: *size = 0; return true;
	default: return false;
	}
}

static bool integer_type(uint16_t type)
{
	switch (type)
	{
	case UI_TYPE_U8:
	case UI_TYPE_U16:
	case UI_TYPE_U32:
	case UI_TYPE_U64:
	case UI_TYPE_I32:
	case UI_TYPE_I64: return true;
	default: return false;
	}
}

/* A template's rows: a subtree of layout kinds and the kinds a template allows, with no state, each field one the
   binding has. */
static bool template_ok(const ui_template* t, uint32_t field_count)
{
	uint32_t row;
	if (t->def == NULL || t->count == 0 || ui_def_next(ui_def_list_make(t->def, t->count), 0) != t->count)
	{
		return false;
	}
	for (row = 0; row < t->count; ++row)
	{
		const ui_def* d = &t->def[row];
		ui_kind kind;
		const ui_kind_ops* ops;
		bool box;
		if (!ui_kind_from_u16(d->kind, &kind))
		{
			return false;
		}
		ops = ui_kind_ops_of(kind);
		box = kind == UI_ROW || kind == UI_COLUMN || kind == UI_GRID || kind == UI_DOCK;
		if (ops == NULL || (!box && (ops->flags & UI_KIND_TEMPLATE) == 0) || d->state != 0 || d->buffer != 0 ||
		    d->extra != 0 || d->field > field_count)
		{
			return false;
		}
		if (box || ops->check == NULL)
		{
			continue;
		}
		{
			ui_check k;
			k.defs = t->def;
			k.count = t->count;
			k.row = row;
			k.base_size = 0;
			k.in_template = true;
			k.in_repeat = false;
			if (ops->check(&k) != NULL)
			{
				return false;
			}
		}
	}
	return true;
}

static bool details_ok(const ui_binding* b, const ui_section* section)
{
	const ui_tiles_details* d = section->details;
	if (d == NULL)
	{
		return true;
	}
	if (section->key == 0 || section->detail_template == 0 || d->columns == NULL || d->count == 0 ||
	    d->count >= UI_TEMPLATE_ROWS || d->sort_field > b->field_count)
	{
		return false;
	}
	const ui_template* t = &b->templates[section->detail_template - 1];
	const ui_def* root = t->def;
	const bool weighted = (d->flags & UI_TILES_DETAILS_WEIGHTED) != 0;
	uint32_t children = 0;
	uint32_t fills = 0;
	bool resize = false;
	for (uint32_t i = 0; i < d->count; ++i)
	{
		const ui_tiles_detail_column* col = &d->columns[i];
		if (col->key == 0 || col->field == 0 || col->field > b->field_count || col->children == 0 ||
		    (weighted && (col->weight == 0 || (col->flags & (UI_TILES_DETAIL_FILL | UI_TILES_DETAIL_RESIZE)) != 0)) ||
		    (col->flags & (UI_TILES_DETAIL_FILL | UI_TILES_DETAIL_RESIZE)) ==
		        (UI_TILES_DETAIL_FILL | UI_TILES_DETAIL_RESIZE))
		{
			return false;
		}
		for (uint32_t j = 0; j < i; ++j)
		{
			if (d->columns[j].key == col->key || d->columns[j].field == col->field)
			{
				return false;
			}
		}
		children += col->children;
		fills += (col->flags & UI_TILES_DETAIL_FILL) != 0 ? 1u : 0u;
		resize = resize || (col->flags & UI_TILES_DETAIL_RESIZE) != 0;
	}
	return t->count <= UI_TEMPLATE_ROWS && root->kind == UI_ROW && children == root->children && fills <= 1 &&
	       (!resize || fills == 1);
}

bool ui_binding_live(const ui_binding* b)
{
	for (uint32_t i = 0; i < UI_BINDING_TAGS; ++i)
	{
		if (b->tags[i].at != NULL && *b->tags[i].at != b->tags[i].value)
		{
			return false;
		}
	}
	return true;
}

static dd_status binding_check(const ui_binding* b, bool order);

dd_status ui_binding_check(const ui_binding* b)
{
	return binding_check(b, true);
}

/* Checks b, its order only where order is true. */
static dd_status binding_check(const ui_binding* b, bool order)
{
	uint32_t i;
	uint32_t positions;
	bool key = false;
	/* Before anything is read: a dead tag means the records, order or sections are freed or moved. */
	if (!ui_binding_live(b))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (b->count != 0 && (b->records == NULL || b->stride == 0))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (b->fields == NULL || b->field_count == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (i = 0; i < b->field_count; ++i)
	{
		const ui_field* f = &b->fields[i];
		size_t size;
		size_t end;
		if (!field_size(f, &size) || !dd_add_size(f->at, size, &end) || (b->count != 0 && end > b->stride))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (f->use == UI_USE_KEY)
		{
			if (!integer_type(f->type))
			{
				return DD_INVALID_ARGUMENT;
			}
			key = true;
		}
		if (f->use == UI_USE_STATE && f->type != UI_TYPE_U8)
		{
			return DD_INVALID_ARGUMENT;
		}
		if (f->type == UI_TYPE_REF && b->base == NULL)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	if (!key)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (b->base != NULL && b->base->tag != b->generation)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (b->order != NULL && order)
	{
		for (i = 0; i < b->order_count; ++i)
		{
			if (b->order[i] >= b->count)
			{
				return DD_INVALID_ARGUMENT;
			}
		}
	}
	if (b->count != 0 && b->ring_first >= b->count)
	{
		return DD_INVALID_ARGUMENT;
	}
	positions = ui_binding_count(b);
	if (b->section_count != 0)
	{
		uint32_t at = 0;
		if (b->sections == NULL)
		{
			return DD_INVALID_ARGUMENT;
		}
		for (i = 0; i < b->section_count; ++i)
		{
			if (b->sections[i].first != at || b->sections[i].count > positions - at ||
			    b->sections[i].detail_template > b->template_count)
			{
				return DD_INVALID_ARGUMENT;
			}
			at += b->sections[i].count;
		}
		if (at != positions)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	if (b->template_count != 0)
	{
		if (b->templates == NULL)
		{
			return DD_INVALID_ARGUMENT;
		}
		for (i = 0; i < b->template_count; ++i)
		{
			if (!template_ok(&b->templates[i], b->field_count))
			{
				return DD_INVALID_ARGUMENT;
			}
		}
	}
	for (i = 0; i < b->section_count; ++i)
	{
		if (!details_ok(b, &b->sections[i]))
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	return DD_OK;
}

/* ---- Positions, records and fields ---------------------------------------------------------------------------- */

static uint32_t binding_record_unchecked(const ui_binding* b, uint32_t position)
{
	if (b->order != NULL)
	{
		return position < b->order_count ? b->order[position] : UINT32_MAX;
	}
	return position < b->count ? position : UINT32_MAX;
}

static uint8_t* binding_at_unchecked(const ui_binding* b, uint32_t record)
{
	uint64_t at;
	if (record >= b->count || b->records == NULL)
	{
		return NULL;
	}
	/* ring_first is below count, as the binding's check holds it: one subtraction, not a division, per record */
	at = (uint64_t)b->ring_first + record;
	if (at >= b->count)
	{
		at -= b->count;
	}
	return (uint8_t*)b->records + at * b->stride;
}

uint32_t ui_binding_count(const ui_binding* b)
{
	LD_CHECK(ui_binding_live(b));
	return b->order != NULL ? b->order_count : b->count;
}

uint32_t ui_binding_record(const ui_binding* b, uint32_t position)
{
	LD_CHECK(ui_binding_live(b));
	return binding_record_unchecked(b, position);
}

uint8_t* ui_binding_at(const ui_binding* b, uint32_t record)
{
	LD_CHECK(ui_binding_live(b));
	return binding_at_unchecked(b, record);
}

const ui_field* ui_binding_field(const ui_binding* b, uint32_t use, uint32_t n)
{
	uint32_t i;
	for (i = 0; i < b->field_count; ++i)
	{
		if (b->fields[i].use == use)
		{
			if (n == 0)
			{
				return &b->fields[i];
			}
			n -= 1;
		}
	}
	return NULL;
}

uint32_t ui_binding_field_index(const ui_binding* b, const ui_field* f)
{
	if (f == NULL || f < b->fields || f >= b->fields + b->field_count)
	{
		return UINT32_MAX;
	}
	return (uint32_t)(f - b->fields);
}

uint64_t ui_field_u64(const ui_field* f, const uint8_t* record)
{
	const uint8_t* at = record + f->at;
	switch (f->type)
	{
	case UI_TYPE_U8:
	case UI_TYPE_BOOL: return at[0];
	case UI_TYPE_U16:
	{
		uint16_t v;
		memcpy(&v, at, sizeof v);
		return v;
	}
	case UI_TYPE_U32:
	case UI_TYPE_TEXT_ID:
	case UI_TYPE_COLOR:
	{
		uint32_t v;
		memcpy(&v, at, sizeof v);
		return v;
	}
	case UI_TYPE_U64:
	case UI_TYPE_BYTES:
	{
		uint64_t v;
		memcpy(&v, at, sizeof v);
		return v;
	}
	case UI_TYPE_WH32:
	{
		uint32_t wh[2];
		memcpy(wh, at, sizeof wh);
		return (uint64_t)wh[0] | (uint64_t)wh[1] << 32;
	}
	case UI_TYPE_I32:
	case UI_TYPE_I64:
	case UI_TYPE_TIME:
	case UI_TYPE_DURATION: return (uint64_t)ui_field_i64(f, record);
	case UI_TYPE_F32:
	case UI_TYPE_F64:
	{
		double v = ui_field_f64(f, record);
		return v > 0.0 && v < 1.8e19 ? (uint64_t)v : 0;
	}
	default: return 0;
	}
}

int64_t ui_field_i64(const ui_field* f, const uint8_t* record)
{
	const uint8_t* at = record + f->at;
	switch (f->type)
	{
	case UI_TYPE_I32:
	{
		int32_t v;
		memcpy(&v, at, sizeof v);
		return v;
	}
	case UI_TYPE_I64:
	case UI_TYPE_TIME:
	case UI_TYPE_DURATION:
	{
		int64_t v;
		memcpy(&v, at, sizeof v);
		return v;
	}
	case UI_TYPE_F32:
	case UI_TYPE_F64:
	{
		double v = ui_field_f64(f, record);
		return v > -9.2e18 && v < 9.2e18 ? (int64_t)v : 0;
	}
	case UI_TYPE_U8:
	case UI_TYPE_BOOL:
	case UI_TYPE_U16:
	case UI_TYPE_U32:
	case UI_TYPE_U64:
	case UI_TYPE_BYTES:
	case UI_TYPE_TEXT_ID:
	case UI_TYPE_COLOR: return (int64_t)ui_field_u64(f, record);
	default: return 0;
	}
}

double ui_field_f64(const ui_field* f, const uint8_t* record)
{
	const uint8_t* at = record + f->at;
	switch (f->type)
	{
	case UI_TYPE_F32:
	{
		float v;
		memcpy(&v, at, sizeof v);
		return (double)v;
	}
	case UI_TYPE_F64:
	{
		double v;
		memcpy(&v, at, sizeof v);
		return v;
	}
	case UI_TYPE_I32:
	case UI_TYPE_I64:
	case UI_TYPE_TIME:
	case UI_TYPE_DURATION: return (double)ui_field_i64(f, record);
	case UI_TYPE_U8:
	case UI_TYPE_BOOL:
	case UI_TYPE_U16:
	case UI_TYPE_U32:
	case UI_TYPE_U64:
	case UI_TYPE_BYTES:
	case UI_TYPE_TEXT_ID:
	case UI_TYPE_COLOR: return (double)ui_field_u64(f, record);
	default: return 0.0;
	}
}

dd_string ui_field_string(const ui_ctx* c, const ui_binding* b, const ui_field* f, const uint8_t* record)
{
	const uint8_t* at = record + f->at;
	switch (f->type)
	{
	case UI_TYPE_REF:
	{
		dd_ref r;
		memcpy(&r, at, sizeof r);
		if (b->base == NULL)
		{
			return dd_string_make(NULL, 0);
		}
		LD_CHECK(b->base->tag == b->generation);
		return dd_block_string(b->base, r);
	}
	case UI_TYPE_STRING:
	{
		dd_string s;
		memcpy(&s, at, sizeof s);
		return s;
	}
	case UI_TYPE_CHARS:
	{
		const uint8_t* zero = (const uint8_t*)memchr(at, 0, f->size);
		return dd_string_make(at, zero != NULL ? (size_t)(zero - at) : f->size);
	}
	case UI_TYPE_TEXT_ID:
	{
		uint32_t id;
		memcpy(&id, at, sizeof id);
		return c != NULL ? ui_app_string(c->tables, id) : dd_string_make(NULL, 0);
	}
	default: return dd_string_make(NULL, 0);
	}
}

uint64_t ui_record_key(const ui_binding* b, const uint8_t* record)
{
	const ui_field* f = ui_binding_field(b, UI_USE_KEY, 0);
	return f != NULL && record != NULL ? ui_field_u64(f, record) : 0;
}

uint8_t ui_record_state(const ui_binding* b, const uint8_t* record)
{
	const ui_field* f = ui_binding_field(b, UI_USE_STATE, 0);
	return f != NULL && record != NULL ? record[f->at] : 0;
}

void ui_record_set_state(const ui_binding* b, uint8_t* record, uint8_t state)
{
	const ui_field* f = ui_binding_field(b, UI_USE_STATE, 0);
	if (f != NULL && record != NULL)
	{
		record[f->at] = state;
	}
}

uint32_t ui_binding_find(const ui_binding* b, uint64_t key, uint32_t hint)
{
	const ui_field* f = ui_binding_field(b, UI_USE_KEY, 0);
	const uint32_t n = ui_binding_count(b);
	const uint32_t from = hint < n ? hint : 0;
	uint32_t d;
	if (key == 0 || f == NULL)
	{
		return UINT32_MAX;
	}
	/* Outward from the hint, a step each way in turn: a record near where it was is found at once.
	   ui_binding_count above has already verified ui_binding_live(b) once for this call. */
	for (d = 0; (uint64_t)from + d < n || d <= from; ++d)
	{
		const uint8_t* r;
		if ((uint64_t)from + d < n)
		{
			r = binding_at_unchecked(b, binding_record_unchecked(b, from + d));
			if (r != NULL && ui_field_u64(f, r) == key)
			{
				return from + d;
			}
		}
		if (d != 0 && d <= from)
		{
			r = binding_at_unchecked(b, binding_record_unchecked(b, from - d));
			if (r != NULL && ui_field_u64(f, r) == key)
			{
				return from - d;
			}
		}
	}
	return UINT32_MAX;
}

ui_binding_reader ui_binding_read(const ui_binding* b)
{
	ui_binding_reader r;
	LD_CHECK(ui_binding_live(b));
	r.binding = b;
	r.key = ui_binding_field(b, UI_USE_KEY, 0);
	r.state = ui_binding_field(b, UI_USE_STATE, 0);
	r.count = b->records != NULL ? b->count : 0;
	r.positions = b->records == NULL ? 0 : b->order != NULL ? b->order_count : b->count;
	return r;
}

uint8_t* ui_reader_at(const ui_binding_reader* r, uint32_t position)
{
	return binding_at_unchecked(r->binding, binding_record_unchecked(r->binding, position));
}

uint8_t* ui_reader_record(const ui_binding_reader* r, uint32_t record)
{
	return binding_at_unchecked(r->binding, record);
}

uint64_t ui_reader_key(const ui_binding_reader* r, const uint8_t* record)
{
	return r->key != NULL && record != NULL ? ui_field_u64(r->key, record) : 0;
}

uint8_t ui_reader_state(const ui_binding_reader* r, const uint8_t* record)
{
	return r->state != NULL && record != NULL ? record[r->state->at] : 0;
}

void ui_reader_set_state(const ui_binding_reader* r, uint8_t* record, uint8_t state)
{
	if (r->state != NULL && record != NULL)
	{
		record[r->state->at] = state;
	}
}

uint32_t ui_binding_section(const ui_binding* b, uint32_t position)
{
	uint32_t lo = 0;
	uint32_t hi = b->section_count;
	LD_CHECK(ui_binding_live(b));
	if (b->sections == NULL || b->section_count == 0)
	{
		return UINT32_MAX;
	}
	while (lo < hi)
	{
		uint32_t mid = lo + (hi - lo) / 2;
		const ui_section* s = &b->sections[mid];
		if (position < s->first)
		{
			hi = mid;
		}
		else if (position >= s->first + s->count)
		{
			lo = mid + 1;
		}
		else
		{
			return mid;
		}
	}
	return UINT32_MAX;
}

/* ---- A field as a person reads it ----------------------------------------------------------------------------- */

static void add_cstr(ld_string_buf* out, const char* s)
{
	ld_string_buf_add(out, dd_string_cstr(s));
}

static void add_i64(ld_string_buf* out, int64_t v)
{
	if (v < 0)
	{
		add_cstr(out, "-");
		ld_string_buf_add_u64(out, v == INT64_MIN ? (uint64_t)INT64_MAX + 1u : (uint64_t)-v);
		return;
	}
	ld_string_buf_add_u64(out, (uint64_t)v);
}

void ui_field_format(ui_ctx* c, const ui_binding* b, const ui_field* f, const uint8_t* record, uint64_t key,
                     ld_string_buf* out)
{
	bool percent = (f->flags & UI_FIELD_PERCENT) != 0;
	switch (f->type)
	{
	case UI_TYPE_U8:
	case UI_TYPE_U16:
	case UI_TYPE_U32:
	case UI_TYPE_U64:
		if (percent)
		{
			ui_format_number((double)ui_field_u64(f, record) * 100.0, f->digits, out);
			add_cstr(out, "%");
			return;
		}
		ld_string_buf_add_u64(out, ui_field_u64(f, record));
		return;
	case UI_TYPE_I32:
	case UI_TYPE_I64:
		if (percent)
		{
			ui_format_number((double)ui_field_i64(f, record) * 100.0, f->digits, out);
			add_cstr(out, "%");
			return;
		}
		add_i64(out, ui_field_i64(f, record));
		return;
	case UI_TYPE_F32:
	case UI_TYPE_F64:
		ui_format_number(ui_field_f64(f, record) * (percent ? 100.0 : 1.0), f->digits, out);
		if (percent)
		{
			add_cstr(out, "%");
		}
		return;
	case UI_TYPE_BOOL: add_cstr(out, record[f->at] != 0 ? "Yes" : "No"); return;
	case UI_TYPE_REF:
	case UI_TYPE_STRING:
	case UI_TYPE_CHARS:
	case UI_TYPE_TEXT_ID: ld_string_buf_add(out, ui_field_string(c, b, f, record)); return;
	case UI_TYPE_WH32:
	{
		uint32_t wh[2];
		memcpy(wh, record + f->at, sizeof wh);
		ld_string_buf_add_u64(out, wh[0]);
		add_cstr(out, " x ");
		ld_string_buf_add_u64(out, wh[1]);
		return;
	}
	case UI_TYPE_TIME: ui_format_time(c, ui_field_i64(f, record), UI_TIME_DATE_TIME, out); return;
	case UI_TYPE_BYTES: ui_format_bytes(ui_field_u64(f, record), out); return;
	case UI_TYPE_DURATION: ui_format_duration(ui_field_i64(f, record), out); return;
	case UI_TYPE_COLOR:
	{
		char hex[16];
		uint32_t v = (uint32_t)ui_field_u64(f, record);
		(void)snprintf(hex, sizeof hex, "#%02" PRIX32 "%02" PRIX32 "%02" PRIX32, v & 0xFFu, (v >> 8) & 0xFFu,
		               (v >> 16) & 0xFFu);
		add_cstr(out, hex);
		return;
	}
	case UI_TYPE_QUERY:
	{
		dd_string text;
		uint32_t index = ui_binding_field_index(b, f);
		if (c != NULL && ui_query_text(c, (uint16_t)UI_Q_CELL, key, (int64_t)index, &text))
		{
			ld_string_buf_add(out, text);
		}
		return;
	}
	default: return;
	}
}

/* ---- What the application calls ------------------------------------------------------------------------------- */

/* A binding refused before its kind sees it lets go of the one before, as ui_core_bind does for one its kind refuses. */
static dd_status refused(ui_view* view, uint32_t id, dd_status st)
{
	ui_unbind(view, id);
	return st;
}

static ui_order_checked order_seen(const ui_binding* b)
{
	ui_order_checked seen;
	memset(&seen, 0, sizeof seen);
	seen.order = b->order;
	seen.tag_at = b->tags[1].at;
	seen.tag = b->tags[1].value;
	seen.order_count = b->order_count;
	seen.count = b->count;
	return seen;
}

/* Whether w checked the same order lately: a video's or a log's records bound again each frame, under the order they
   had, are not walked each time. */
static bool order_checked(const ui_window* w, const ui_order_checked* seen)
{
	if (w == NULL || seen->order == NULL)
	{
		return false;
	}
	for (uint32_t i = 0; i < UI_ORDERS_CHECKED; ++i)
	{
		const ui_order_checked* o = &w->orders_checked[i];
		if (o->order == seen->order && o->tag_at == seen->tag_at && o->tag == seen->tag &&
		    o->order_count == seen->order_count && o->count == seen->count)
		{
			return true;
		}
	}
	return false;
}

dd_status ui_bind(ui_view* view, uint32_t id, ui_binding binding)
{
	ui_bound bound;
	dd_status st;
	if (ui_core_find(view, id) >= view->count)
	{
		return DD_NOT_FOUND;
	}
	const ui_order_checked seen = order_seen(&binding);
	const bool check_order = !order_checked(view->window, &seen);
	st = binding_check(&binding, check_order);
	if (st != DD_OK)
	{
		return refused(view, id, st);
	}
	if (check_order && view->window != NULL && seen.order != NULL)
	{
		ui_window* w = view->window;
		w->orders_checked[w->orders_checked_next] = seen;
		w->orders_checked_next = (w->orders_checked_next + 1) % UI_ORDERS_CHECKED;
	}
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_RECORDS;
	bound.as.records = binding;
	return ui_core_bind(view, id, &bound);
}

void ui_unbind(ui_view* view, uint32_t id)
{
	ui_bound bound;
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_NONE;
	(void)ui_core_bind(view, id, &bound);
}

void ui_changed(ui_view* view, uint32_t id, uint64_t key)
{
	uint32_t row = ui_core_find(view, id);
	ui_window* w = view->window;
	const ui_def* d;
	ui_kind kind;
	const ui_kind_ops* ops;
	ui_control* control;
	if (row >= view->count || w == NULL)
	{
		return;
	}
	d = &view->def[row];
	control = ui_core_control((uint8_t*)view, d);
	if (!ui_kind_from_u16(d->kind, &kind) || control == NULL)
	{
		return;
	}
	ops = ui_kind_ops_of(kind);
	ui_core_begin(w);
	if (ops != NULL && ops->changed != NULL)
	{
		ui_ctx c;
		ui_core_ctx(w, view, row, ui_core_block(view), 0, &c);
		ops->changed(&c, d, control, key);
	}
	control->live |= (uint16_t)UI_DIRTY;
	ui_core_dirty(w, view);
	ui_core_end(w);
}

void ui_changed_selection(ui_view* view, uint32_t id)
{
	uint32_t row = ui_core_find(view, id);
	ui_window* w = view->window;
	const ui_def* d;
	ui_kind kind;
	const ui_kind_ops* ops;
	ui_control* control;
	if (row >= view->count || w == NULL)
	{
		return;
	}
	d = &view->def[row];
	control = ui_core_control((uint8_t*)view, d);
	if (!ui_kind_from_u16(d->kind, &kind) || control == NULL)
	{
		return;
	}
	ops = ui_kind_ops_of(kind);
	if (ops == NULL || ops->selection == NULL)
	{
		ui_changed(view, id, 0);
		return;
	}
	ui_core_begin(w);
	{
		ui_ctx c;
		ui_core_ctx(w, view, row, ui_core_block(view), 0, &c);
		ops->selection(&c, d, control);
	}
	control->live |= (uint16_t)UI_DIRTY;
	ui_core_dirty(w, view);
	ui_core_end(w);
}

dd_status ui_bind_text(ui_view* view, uint32_t id, dd_string text, uint32_t generation)
{
	ui_bound bound;
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_TEXT;
	bound.generation = generation;
	bound.as.text = text;
	return ui_core_bind(view, id, &bound);
}

dd_status ui_bind_document(ui_view* view, uint32_t id, ui_document document)
{
	ui_bound bound;
	if (ui_core_find(view, id) >= view->count)
	{
		return DD_NOT_FOUND;
	}
	if (document.buffer == NULL || (document.range_count != 0 && document.ranges == NULL) ||
	    (document.mark_count != 0 && document.marks == NULL) ||
	    (document.annotation_count != 0 && document.annotations == NULL))
	{
		return refused(view, id, DD_INVALID_ARGUMENT);
	}
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_DOCUMENT;
	bound.as.document = document;
	return ui_core_bind(view, id, &bound);
}

dd_status ui_bind_diff(ui_view* view, uint32_t id, ui_diff diff)
{
	ui_bound bound;
	if (ui_core_find(view, id) >= view->count)
	{
		return DD_NOT_FOUND;
	}
	if (diff.left == NULL || diff.right == NULL || (diff.hunk_count != 0 && diff.hunks == NULL))
	{
		return refused(view, id, DD_INVALID_ARGUMENT);
	}
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_DIFF;
	bound.as.diff = diff;
	return ui_core_bind(view, id, &bound);
}

dd_status ui_bind_bytes(ui_view* view, uint32_t id, ui_bytes bytes)
{
	ui_bound bound;
	if (ui_core_find(view, id) >= view->count)
	{
		return DD_NOT_FOUND;
	}
	if (bytes.bytes.len != 0 && bytes.bytes.p == NULL)
	{
		return refused(view, id, DD_INVALID_ARGUMENT);
	}
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_BYTES;
	bound.as.bytes = bytes;
	return ui_core_bind(view, id, &bound);
}

dd_status ui_bind_cells(ui_view* view, uint32_t id, ui_cells cells)
{
	ui_bound bound;
	size_t need;
	if (ui_core_find(view, id) >= view->count)
	{
		return DD_NOT_FOUND;
	}
	if (!dd_mul_size((size_t)cells.columns * 2u, cells.rows, &need) || cells.cells.len < need ||
	    (cells.palette.len != 0 && cells.palette.len < 16))
	{
		return refused(view, id, DD_INVALID_ARGUMENT);
	}
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_CELLS;
	bound.as.cells = cells;
	return ui_core_bind(view, id, &bound);
}

dd_status ui_bind_pixels(ui_view* view, uint32_t id, ui_pixels pixels)
{
	ui_bound bound;
	size_t min_stride = 0;
	size_t total_size = 0;
	if (ui_core_find(view, id) >= view->count)
	{
		return DD_NOT_FOUND;
	}
	if (pixels.image.pixels == NULL || (uint32_t)pixels.image.format >= (uint32_t)DD_PIXEL_FORMAT_COUNT ||
	    !dd_image_layout(pixels.image.format, pixels.image.width, pixels.image.height, &min_stride, &total_size) ||
	    pixels.image.stride < (ptrdiff_t)min_stride ||
	    (dd_pixel_is_planar(pixels.image.format) && pixels.image.chroma != NULL &&
	     pixels.image.chroma_stride < (ptrdiff_t)min_stride))
	{
		return refused(view, id, DD_INVALID_ARGUMENT);
	}
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_PIXELS;
	bound.as.pixels = pixels;
	return ui_core_bind(view, id, &bound);
}

dd_status ui_bind_form(ui_view* view, uint32_t id, ui_form form)
{
	ui_bound bound;
	uint32_t i;
	if (ui_core_find(view, id) >= view->count)
	{
		return DD_NOT_FOUND;
	}
	if (form.field_count != 0 && form.fields == NULL)
	{
		return refused(view, id, DD_INVALID_ARGUMENT);
	}
	for (i = 0; i < form.field_count; ++i)
	{
		const ui_form_field* f = &form.fields[i];
		size_t end;
		if (!dd_add_size(f->at, f->size, &end) || end > form.data.len || (f->choice_count != 0 && f->choices == NULL))
		{
			return refused(view, id, DD_INVALID_ARGUMENT);
		}
	}
	memset(&bound, 0, sizeof bound);
	bound.kind = UI_BOUND_FORM;
	bound.as.form = form;
	return ui_core_bind(view, id, &bound);
}
