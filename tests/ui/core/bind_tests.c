// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the bindings suite - what a binding must be, positions, keys and sections read through a ring and an
// order, fields as a person reads them, and texts bound and unbound.

#include "core_tests.h"

typedef struct rec
{
	uint64_t key;
	uint32_t wh[2];
	int64_t when;
	uint64_t bytes;
	int64_t ms;
	float share;
	uint32_t colour;
	char name[16];
	uint8_t state;
	uint8_t pad[7];
} rec;

/* The test's records, and how many of them a binding holds. */
typedef struct rec_slice
{
	rec* p;
	size_t len;
} rec_slice;

static const ui_field fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(rec, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(rec, name), .size = 16},
	{.use = UI_USE_ASPECT, .type = UI_TYPE_WH32, .at = offsetof(rec, wh)},
	{.use = UI_USE_TIME, .type = UI_TYPE_TIME, .at = offsetof(rec, when)},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_BYTES, .at = offsetof(rec, bytes)},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_DURATION, .at = offsetof(rec, ms)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F32, .at = offsetof(rec, share), .flags = UI_FIELD_PERCENT, .digits = 1},
	{.use = UI_USE_COLOR, .type = UI_TYPE_COLOR, .at = offsetof(rec, colour)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(rec, state)},
};

static ui_binding binding(rec_slice records)
{
	ui_binding b;
	LD_CHECK(records.len <= UINT32_MAX);
	memset(&b, 0, sizeof b);
	b.fields = fields;
	b.field_count = (uint32_t)(sizeof fields / sizeof fields[0]);
	b.records = records.p;
	b.count = (uint32_t)records.len;
	b.stride = (uint32_t)sizeof(rec);
	return b;
}

static void fill(rec_slice r)
{
	uint32_t i;
	LD_CHECK(r.len <= UINT32_MAX);
	memset(r.p, 0, sizeof(rec) * r.len);
	for (i = 0; i < r.len; ++i)
	{
		r.p[i].key = 100u + i;
		(void)snprintf(r.p[i].name, sizeof r.p[i].name, "rec %" PRIu32, i);
	}
}

static void test_binding_rules(dd_test* t)
{
	static const ui_field keyless[] = {
		{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(rec, name), .size = 16},
	};
	static const ui_field too_far[] = {
		{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = sizeof(rec)},
	};
	rec r[6];
	uint32_t order[3] = {2, 0, 5};
	uint32_t bad_order[2] = {1, 6};
	ui_section sections[2];
	ui_binding b;
	fill((rec_slice){r, 6});
	b = binding((rec_slice){r, 6});
	DD_EXPECT_OK(t, ui_binding_check(&b));
	b.fields = keyless;
	b.field_count = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_binding_check(&b));
	b.fields = too_far;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_binding_check(&b));
	b = binding((rec_slice){r, 6});
	b.order = bad_order;
	b.order_count = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_binding_check(&b));
	b.order = order;
	b.order_count = 3;
	DD_EXPECT_OK(t, ui_binding_check(&b));
	memset(sections, 0, sizeof sections);
	sections[0].first = 0;
	sections[0].count = 2;
	sections[1].first = 2;
	sections[1].count = 2;
	b.sections = sections;
	b.section_count = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_binding_check(&b));
	sections[1].count = 1;
	DD_EXPECT_OK(t, ui_binding_check(&b));
	b.ring_first = 6;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_binding_check(&b));
	/* A tag holds while its word does: the arrays it names are gone once the word moves on. */
	{
		uint32_t generation = 7;
		b = binding((rec_slice){r, 6});
		b.tags[0] = (ui_binding_tag){&generation, 7};
		b.tags[2] = (ui_binding_tag){&generation, 7};
		DD_EXPECT_OK(t, ui_binding_check(&b));
		generation = 8;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_binding_check(&b));
		b.tags[2].value = 8;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_binding_check(&b));
		b.tags[0].value = 8;
		DD_EXPECT_OK(t, ui_binding_check(&b));
	}
}

static void test_positions_keys_and_sections(dd_test* t)
{
	rec r[6];
	uint32_t order[3] = {2, 0, 5};
	ui_section sections[2];
	ui_binding b;
	fill((rec_slice){r, 6});
	b = binding((rec_slice){r, 6});
	DD_EXPECT_EQ_U64(t, 6, ui_binding_count(&b));
	DD_EXPECT_EQ_U64(t, 100, ui_record_key(&b, ui_binding_at(&b, 0)));
	b.ring_first = 4;
	DD_EXPECT_EQ_U64(t, 104, ui_record_key(&b, ui_binding_at(&b, 0)));
	DD_EXPECT_EQ_U64(t, 100, ui_record_key(&b, ui_binding_at(&b, 2)));
	b.ring_first = 0;
	b.order = order;
	b.order_count = 3;
	DD_EXPECT_EQ_U64(t, 3, ui_binding_count(&b));
	DD_EXPECT_EQ_U64(t, 5, ui_binding_record(&b, 2));
	DD_EXPECT_EQ_U64(t, 2, ui_binding_find(&b, 105, 0));
	DD_EXPECT_EQ_U64(t, 2, ui_binding_find(&b, 105, 2));
	DD_EXPECT_EQ_U64(t, UINT32_MAX, ui_binding_find(&b, 101, 0));
	memset(sections, 0, sizeof sections);
	sections[0].count = 1;
	sections[1].first = 1;
	sections[1].count = 2;
	b.sections = sections;
	b.section_count = 2;
	DD_EXPECT_EQ_U64(t, 0, ui_binding_section(&b, 0));
	DD_EXPECT_EQ_U64(t, 1, ui_binding_section(&b, 2));
	DD_EXPECT_EQ_U64(t, UINT32_MAX, ui_binding_section(&b, 3));
	ui_record_set_state(&b, ui_binding_at(&b, 5), UI_ITEM_SELECTED);
	DD_EXPECT_EQ_U64(t, UI_ITEM_SELECTED, ui_record_state(&b, ui_binding_at(&b, 5)));
	DD_EXPECT_EQ_U64(t, UI_ITEM_SELECTED, r[5].state);
}

/* The field of record as the binding formats it, in room. */
static dd_string format(ui_ctx* c, const ui_binding* b, uint32_t field, const rec* record, dd_slice_u8 room)
{
	ld_string_buf buf = ld_string_buf_make(room);
	ui_field_format(c, b, &b->fields[field], (const uint8_t*)record, record->key, &buf);
	return ld_string_buf_text(&buf);
}

static void test_fields_as_read(dd_test* t)
{
	ui_test_fixture* fx = core_begin(t, NULL, NULL, 200, 100);
	rec r[1];
	ui_binding b;
	ui_ctx c;
	uint8_t text[64];
	const dd_slice_u8 room = {text, sizeof text};
	core_view v;
	if (fx == NULL)
	{
		return;
	}
	fill((rec_slice){r, 1});
	r[0].wh[0] = 4000;
	r[0].wh[1] = 3000;
	r[0].when = 1700000000;
	r[0].bytes = 1536;
	r[0].ms = 3723000;
	r[0].share = 0.25f;
	r[0].colour = 0xFF332211u;
	b = binding((rec_slice){r, 1});
	core_view_init(&v, ui_def_list_make(NULL, 0), "fields");
	memset(&c, 0, sizeof c);
	c.window = fx->window.w;
	c.host = &fx->host.host;
	c.tables = &fx->window.tables;
	c.scratch = &fx->window.scratch;
	c.scale = 1.0f;
	DD_EXPECT_STR(t, "rec 0", format(&c, &b, 1, r, room));
	DD_EXPECT_STR(t, "4000 x 3000", format(&c, &b, 2, r, room));
	DD_EXPECT_STR(t, "@1700000000", format(&c, &b, 3, r, room));
	DD_EXPECT_STR(t, "1.5 KB", format(&c, &b, 4, r, room));
	DD_EXPECT_STR(t, "1:02:03", format(&c, &b, 5, r, room));
	DD_EXPECT_STR(t, "25.0%", format(&c, &b, 6, r, room));
	DD_EXPECT_STR(t, "#112233", format(&c, &b, 7, r, room));
	DD_EXPECT_EQ_U64(t, 4000, ui_field_u64(&b.fields[2], (const uint8_t*)r) & 0xFFFFFFFFu);
	DD_EXPECT_NEAR(t, 0.25, ui_field_f64(&b.fields[6], (const uint8_t*)r), 1e-6);
	DD_EXPECT(t, dd_string_eq(ui_field_string(&c, &b, &b.fields[1], (const uint8_t*)r), dd_string_cstr("rec 0")));
	ui_test_end(fx);
}

static void test_bind_text_and_errors(dd_test* t)
{
	static const ui_def def[] = {
		{.kind = UI_COLUMN, .children = 1, .state = offsetof(core_view, root)},
		{.kind = UI_LABEL,
	     .id = 5,
	     .flags = UI_WRAP,
	     .state = offsetof(core_view, label),
	     .buffer = offsetof(core_view, text),
	     .capacity = 64},
	};
	core_view v;
	ui_test_fixture* fx;
	rec r[2];
	dd_string long_text = dd_string_cstr("A long text the application owns, bound in place of the buffer.");
	core_view_init(&v, ui_def_list_make(def, 2), "bound");
	(void)snprintf(v.text[0], sizeof v.text[0], "buffer");
	fx = core_begin(t, NULL, &v.view, 300, 200);
	if (fx == NULL)
	{
		return;
	}
	fill((rec_slice){r, 2});
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_bind(&v.view, 99, binding((rec_slice){r, 2})));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind(&v.view, 5, binding((rec_slice){r, 2})));
	DD_EXPECT_OK(t, ui_bind_text(&v.view, 5, long_text, 1));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, dd_string_eq(v.label[0].bound, long_text));
	ui_unbind(&v.view, 5);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, v.label[0].bound.len);
	ui_test_end(fx);
}

static const dd_test_case bind_cases[] = {
	{"binding_rules", test_binding_rules},
	{"positions_keys_and_sections", test_positions_keys_and_sections},
	{"fields_as_read", test_fields_as_read},
	{"bind_text_and_errors", test_bind_text_and_errors},
};

const dd_test_suite ui_core_bind_suite = {"core_bind", bind_cases, sizeof bind_cases / sizeof bind_cases[0]};
