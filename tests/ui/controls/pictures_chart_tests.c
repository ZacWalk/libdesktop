// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 4's chart suite: every style's layout and hit testing over bound records - a line, bars and a
// histogram, candles with their volume and overlay, a pie, a timeline in lanes, a spectrum - a ring buffer's order and
// a window that follows its newest record, zoom, pan and the minimap, fixed and logarithmic axes, what a binding must
// hold, and the snapshot and the agent's selecting and opening. Records are found where the snapshot says they lie.

#include "ui_tests.h"

#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_pictures_chart_suite;

enum
{
	ID_CHART = 1,
	CHART_TEST_RECORDS = 100
};

/* The records every chart here binds: one of each field a style reads. */
typedef struct sample
{
	uint64_t key;
	int64_t start;
	int64_t end;
	double value;
	double other;
	double open;
	double high;
	double low;
	double close;
	double volume;
	uint32_t color;
	uint32_t lane;
	uint8_t state;
	uint8_t reserved[7];
	char title[16];
} sample;

static const ui_field line_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(sample, key)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(sample, value), .text = DD_STR("Load")},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(sample, state)},
};

static const ui_field two_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(sample, key)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(sample, value), .text = DD_STR("Load")},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(sample, other), .text = DD_STR("Peak")},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(sample, state)},
};

static const ui_field candle_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(sample, key)},
	{.use = UI_USE_OPEN, .type = UI_TYPE_F64, .at = offsetof(sample, open)},
	{.use = UI_USE_HIGH, .type = UI_TYPE_F64, .at = offsetof(sample, high)},
	{.use = UI_USE_LOW, .type = UI_TYPE_F64, .at = offsetof(sample, low)},
	{.use = UI_USE_CLOSE, .type = UI_TYPE_F64, .at = offsetof(sample, close)},
	{.use = UI_USE_VOLUME, .type = UI_TYPE_F64, .at = offsetof(sample, volume)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(sample, value), .text = DD_STR("MA")},
};

static const ui_field pie_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(sample, key)},
	{.use = UI_USE_VALUE, .type = UI_TYPE_F64, .at = offsetof(sample, value)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(sample, title), .size = 16},
	{.use = UI_USE_COLOR, .type = UI_TYPE_COLOR, .at = offsetof(sample, color)},
};

static const ui_field timeline_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(sample, key)},
	{.use = UI_USE_TIME, .type = UI_TYPE_TIME, .at = offsetof(sample, start)},
	{.use = UI_USE_TIME, .type = UI_TYPE_TIME, .at = offsetof(sample, end)},
	{.use = UI_USE_GROUP, .type = UI_TYPE_U32, .at = offsetof(sample, lane)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(sample, title), .size = 16},
};

static const ui_field key_only_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(sample, key)},
};

typedef struct chart_view
{
	ui_view view;
	ui_chart_state chart;
} chart_view;

/* A view of one chart of style, its row in def, which outlives it. */
static void chart_view_init(chart_view* v, ui_def* def, uint16_t style, uint32_t flags)
{
	memset(def, 0, sizeof *def);
	def->kind = (uint16_t)UI_CHART;
	def->id = ID_CHART;
	def->state = (uint32_t)offsetof(chart_view, chart);
	def->style = style;
	def->flags = flags;
	memset(v, 0, sizeof *v);
	v->view.def = def;
	v->view.count = 1;
	v->view.size = sizeof *v;
}

/* A chart's fields: the test's array, and how many of them it binds. */
typedef struct field_list
{
	const ui_field* p;
	size_t len;
} field_list;

/* The records a chart is bound to: the test's array, and how many of them. */
typedef struct sample_slice
{
	sample* p;
	size_t len;
} sample_slice;

static ui_binding chart_binding(field_list fields, sample_slice records)
{
	ui_binding b;
	LD_CHECK(fields.len <= UINT32_MAX && records.len <= UINT32_MAX);
	memset(&b, 0, sizeof b);
	b.fields = fields.p;
	b.field_count = (uint32_t)fields.len;
	b.records = records.p;
	b.count = (uint32_t)records.len;
	b.stride = (uint32_t)sizeof(sample);
	return b;
}

static ui_test_fixture* chart_begin(dd_test* t, ui_view* view)
{
	ld_size size = {640, 480};
	ui_test_fixture* fx = ui_test_begin(t, NULL, size, 1.0f);
	if (fx == NULL)
	{
		return NULL;
	}
	ui_test_activate(&fx->window, true);
	if (!DD_EXPECT_OK(t, ui_test_show(fx, view)))
	{
		ui_test_end(fx);
		return NULL;
	}
	return fx;
}

static void chart_title(sample* s, const char* title)
{
	size_t n = strlen(title);
	if (n >= sizeof s->title)
	{
		n = sizeof s->title - 1;
	}
	memcpy(s->title, title, n);
	s->title[n] = 0;
}

/* A record's node as the snapshot gives it: its centre in the window's pixels, its name and its text. */
typedef struct chart_record_node
{
	bool found;
	ui_snapshot_node node;
	float x;
	float y;
	char name[64];
	char text[256];
} chart_record_node;

static const dd_slice_u64 no_keys = {NULL, 0};

/* The records the chart's node holds: their number, their keys in turn into keys, and the node of key into *out. */
static uint32_t chart_records(ui_test_fixture* fx, const ui_view* view, uint64_t key, chart_record_node* out,
                              dd_slice_u64 keys)
{
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	ui_snapshot_node_list nodes;
	const ui_snapshot_node* control;
	uint32_t n = 0;
	memset(out, 0, sizeof *out);
	if (s == NULL)
	{
		return 0;
	}
	nodes = ui_snapshot_nodes(s);
	control = ui_test_node_of(s, view->index, ID_CHART);
	if (control != NULL && nodes.p != NULL)
	{
		const size_t at = (size_t)(control - nodes.p);
		size_t i;
		for (i = at + 1; i < nodes.len && i <= at + control->children; ++i)
		{
			if ((size_t)nodes.p[i].parent != at)
			{
				continue;
			}
			if (n < keys.len)
			{
				keys.p[n] = nodes.p[i].key;
			}
			n += 1;
			if (nodes.p[i].key == key)
			{
				out->found = true;
				out->node = nodes.p[i];
				out->x = (float)nodes.p[i].x + (float)nodes.p[i].width * 0.5f;
				out->y = (float)nodes.p[i].y + (float)nodes.p[i].height * 0.5f;
				ui_test_keep(s, nodes.p[i].name, (ui_test_chars){out->name, sizeof out->name});
				ui_test_keep(s, nodes.p[i].text, (ui_test_chars){out->text, sizeof out->text});
			}
		}
	}
	dd_block_free(&s->block, fx->t->alloc);
	return n;
}

/* The chart's own node. */
static ui_snapshot_node chart_node(ui_test_fixture* fx, const ui_view* view, ui_test_chars text)
{
	ui_snapshot_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	memset(&out, 0, sizeof out);
	if (text.len != 0)
	{
		text.p[0] = 0;
	}
	if (s != NULL)
	{
		const ui_snapshot_node* n = ui_test_node_of(s, view->index, ID_CHART);
		if (n != NULL)
		{
			out = *n;
			ui_test_keep(s, n->text, text);
		}
		dd_block_free(&s->block, fx->t->alloc);
	}
	return out;
}

static uint32_t chart_argb(ui_color c)
{
	return (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu);
}

static dd_status chart_act(ui_test_fixture* fx, const ui_view* view, uint32_t kind, uint64_t key, float dx)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = (uint32_t)UI_VIA_TEST;
	a.view = view->index;
	a.id = ID_CHART;
	a.key = key;
	a.delta.x = dx;
	return ui_window_act(fx->window.w, &a);
}

static bool chart_ctrl_wheel(ui_test_fixture* fx, float x, float y, float dy)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_WHEEL;
	in.via = (uint16_t)UI_VIA_POINTER;
	in.at.x = x;
	in.at.y = y;
	in.delta.y = dy;
	in.mods = (uint16_t)UI_MOD_CTRL;
	return ui_test_input(&fx->window, &in);
}

/* ---- Styles --------------------------------------------------------------------------------------------------- */

/* A line: a record for each position, named by its position and read by its series' name; the record under the
   pointer is hot, and a press selects it in its state byte. */
static void chart_line(dd_test* t)
{
	static const double values[] = {1.0, 3.0, 2.0, 5.0, 4.0};
	sample records[5];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node node;
	chart_record_node low;
	chart_record_node high;
	uint64_t keys[8];
	const ui_test_heard* heard;
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 5; ++i)
	{
		records[i].key = (uint64_t)i + 1;
		records[i].value = values[i];
	}
	chart_view_init(&v, &def, (uint16_t)UI_CHART_LINE, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t,
	             ui_bind(&v.view, ID_CHART, chart_binding((field_list){line_fields, 3}, (sample_slice){records, 5})));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 5, chart_records(fx, &v.view, 3, &node, dd_slice_u64_make(keys, 8)));
	for (i = 0; i < 5; ++i)
	{
		DD_EXPECT_EQ_U64(t, (uint64_t)i + 1, keys[i]);
	}
	if (DD_EXPECT(t, node.found))
	{
		DD_EXPECT_STR(t, "3", dd_string_cstr(node.name));
		DD_EXPECT_STR(t, "Load 2", dd_string_cstr(node.text));
	}
	(void)chart_records(fx, &v.view, 1, &low, no_keys);
	(void)chart_records(fx, &v.view, 4, &high, no_keys);
	DD_EXPECT(t, high.y < low.y);
	DD_EXPECT(t, low.x < node.x && node.x < high.x);

	(void)ui_test_move(&fx->window, high.x, high.y);
	DD_EXPECT_EQ_U64(t, 4, v.chart.hot);
	(void)ui_test_frame(&fx->window);
	(void)chart_records(fx, &v.view, 2, &node, no_keys);
	(void)ui_test_click(&fx->window, node.x, node.y);
	heard = ui_test_last(&fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, heard != NULL))
	{
		DD_EXPECT_EQ_U64(t, 2, heard->item);
		DD_EXPECT_EQ_I64(t, 1, heard->value);
	}
	DD_EXPECT(t, (records[1].state & UI_ITEM_SELECTED) != 0);
	DD_EXPECT(t, (records[0].state & UI_ITEM_SELECTED) == 0);
	ui_test_end(fx);
}

static void chart_without_axes(dd_test* t)
{
	sample records[] = {{.key = 1, .value = 100.0}, {.key = 2, .value = 0.0}};
	chart_record_node end[2] = {0};
	for (uint32_t i = 0; i < 2; ++i)
	{
		chart_view v;
		ui_def def;
		chart_view_init(&v, &def, UI_CHART_AREA, i == 0 ? 0 : UI_CHART_HIDE_AXES);
		def.max = 100.0;
		ui_test_fixture* fx = chart_begin(t, &v.view);
		if (fx == NULL)
		{
			return;
		}
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_CHART,
		                        chart_binding((field_list){line_fields, 3}, (sample_slice){records, 2})));
		(void)ui_test_frame(&fx->window);
		(void)chart_records(fx, &v.view, 2, &end[i], no_keys);
		if (DD_EXPECT(t, end[i].found))
		{
			(void)ui_test_move(&fx->window, end[i].x - 2.0f, end[i].y - 2.0f);
			DD_EXPECT_EQ_U64(t, 2, v.chart.hot);
		}
		ui_test_end(fx);
	}
	DD_EXPECT(t, end[1].x > end[0].x && end[1].y > end[0].y);
}

/* Bars: two series side by side in each record's slot; a histogram's bars meet slot to slot, in the series' colour. */
static void chart_bars(dd_test* t)
{
	sample records[4];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node a;
	chart_record_node b;
	ui_theme theme;
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 4; ++i)
	{
		records[i].key = (uint64_t)i + 1;
		records[i].value = (double)(i + 1);
		records[i].other = (double)(i + 2);
	}
	ui_theme_defaults(true, &theme);
	chart_view_init(&v, &def, (uint16_t)UI_CHART_BAR, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_CHART, chart_binding((field_list){two_fields, 4}, (sample_slice){records, 4})));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 4, chart_records(fx, &v.view, 2, &a, no_keys));
	if (DD_EXPECT(t, a.found))
	{
		DD_EXPECT(t, strstr(a.text, "Load 2") != NULL && strstr(a.text, "Peak 3") != NULL);
		(void)ui_test_click(&fx->window, a.x, a.y);
		DD_EXPECT_EQ_U64(t, 2, v.chart.hot);
	}

	def.style = (uint16_t)UI_CHART_HISTOGRAM;
	ui_update(&v.view, ID_CHART);
	(void)ui_test_move(&fx->window, 1.0f, 1.0f);
	v.chart.hot = 0;
	(void)ui_test_frame(&fx->window);
	(void)chart_records(fx, &v.view, 2, &a, no_keys);
	(void)chart_records(fx, &v.view, 3, &b, no_keys);
	if (DD_EXPECT(t, a.found && b.found))
	{
		DD_EXPECT(t, a.node.x + a.node.width + 1 >= b.node.x && a.node.x + a.node.width <= b.node.x + 1);
		DD_EXPECT_EQ_U64(t, chart_argb(theme.series[0]),
		                 ui_test_pixel(&fx->window, 0, (int32_t)a.x, (int32_t)(a.y + (float)a.node.height * 0.25f)));
	}
	ui_test_end(fx);
}

/* Candles in the rising and the falling colour, read by their open, high, low and close, with their overlay; a binding
   without them is refused. */
static void chart_candles(dd_test* t)
{
	sample records[6];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node up;
	chart_record_node down;
	ui_theme theme;
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 6; ++i)
	{
		records[i].key = (uint64_t)i + 1;
		records[i].open = 10.0 + (double)i;
		records[i].close = records[i].open + ((i % 2) == 0 ? 1.0 : -1.0);
		records[i].high = (records[i].open > records[i].close ? records[i].open : records[i].close) + 1.0;
		records[i].low = (records[i].open < records[i].close ? records[i].open : records[i].close) - 1.0;
		records[i].volume = 100.0;
		records[i].value = 30.0;
	}
	ui_theme_defaults(true, &theme);
	chart_view_init(&v, &def, (uint16_t)UI_CHART_CANDLE, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 ui_bind(&v.view, ID_CHART,
	                         chart_binding((field_list){line_fields, 3}, (sample_slice){records, 6})));
	DD_EXPECT_OK(t,
	             ui_bind(&v.view, ID_CHART, chart_binding((field_list){candle_fields, 7}, (sample_slice){records, 6})));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 6, chart_records(fx, &v.view, 1, &up, no_keys));
	(void)chart_records(fx, &v.view, 2, &down, no_keys);
	if (DD_EXPECT(t, up.found && down.found))
	{
		DD_EXPECT(t, strstr(up.text, "open 10") != NULL);
		DD_EXPECT(t, strstr(up.text, "high 12") != NULL);
		DD_EXPECT(t, strstr(up.text, "low 9") != NULL);
		DD_EXPECT(t, strstr(up.text, "close 11") != NULL);
		DD_EXPECT(t, strstr(up.text, "MA 30") != NULL);
		/* The middle of high and low, 10.5, lies in each body. */
		DD_EXPECT_EQ_U64(t, chart_argb(theme.chart_up), ui_test_pixel(&fx->window, 0, (int32_t)up.x, (int32_t)up.y));
		DD_EXPECT_EQ_U64(t, chart_argb(theme.chart_down),
		                 ui_test_pixel(&fx->window, 0, (int32_t)down.x, (int32_t)down.y));
	}
	ui_test_end(fx);
}

static void chart_candle_gaps(dd_test* t)
{
	static const int64_t steps[] = {1, 300, 3600, 86400};
	static const int64_t offsets[] = {10, 11, 12, 13, 110};
	sample records[sizeof offsets / sizeof offsets[0]] = {0};
	ui_field fields[sizeof candle_fields / sizeof candle_fields[0]];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	memcpy(fields, candle_fields, sizeof fields);
	fields[sizeof fields / sizeof fields[0] - 1] = (ui_field){.use = UI_USE_TIME,
	                                                          .type = UI_TYPE_TIME,
	                                                          .at = offsetof(sample, start)};
	chart_view_init(&v, &def, (uint16_t)UI_CHART_CANDLE, UI_CHART_HIDE_AXES);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	for (size_t step = 0; step < sizeof steps / sizeof steps[0]; ++step)
	{
		chart_record_node a;
		chart_record_node b;
		v.chart.x_first = 0.0;
		v.chart.x_last = (double)(30 * steps[step]);
		for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; ++i)
		{
			records[i] = (sample){.key = i + 1,
			                      .start = offsets[i] * steps[step],
			                      .open = 10.0,
			                      .high = 16.0,
			                      .low = 8.0,
			                      .close = 14.0,
			                      .volume = 100.0};
		}
		DD_EXPECT_OK(t, ui_bind(&v.view, ID_CHART,
		                        chart_binding((field_list){fields, sizeof fields / sizeof fields[0]},
		                                      (sample_slice){records, sizeof records / sizeof records[0]})));
		(void)ui_test_frame(&fx->window);
		(void)chart_records(fx, &v.view, 2, &a, no_keys);
		(void)chart_records(fx, &v.view, 3, &b, no_keys);
		if (DD_EXPECT(t, a.found && b.found))
		{
			const ld_rectf bounds = v.chart.control.bounds;
			const int32_t gap = (int32_t)((a.x + b.x) * 0.5f);
			const int32_t candle_y = (int32_t)a.y;
			const int32_t volume_y = (int32_t)(bounds.y + bounds.height * 0.97f);
			const int32_t empty_x = (int32_t)(bounds.x + bounds.width * 0.96f);
			const uint32_t candle_bg = ui_test_pixel(&fx->window, 0, empty_x, candle_y);
			const uint32_t volume_bg = ui_test_pixel(&fx->window, 0, empty_x, volume_y);
			DD_EXPECT(t, a.node.x + a.node.width < b.node.x);
			DD_EXPECT(t, ui_test_pixel(&fx->window, 0, (int32_t)a.x, candle_y) != candle_bg);
			DD_EXPECT(t, ui_test_pixel(&fx->window, 0, (int32_t)a.x, volume_y) != volume_bg);
			DD_EXPECT_EQ_U64(t, candle_bg, ui_test_pixel(&fx->window, 0, gap, candle_y));
			DD_EXPECT_EQ_U64(t, volume_bg, ui_test_pixel(&fx->window, 0, gap, volume_y));
		}
	}
	ui_test_end(fx);
}

/* A pie: shares clockwise from the top in their records' colours, a legend beside it, the slice under a point found by
   its angle. */
static void chart_pie(dd_test* t)
{
	static const double values[] = {1.0, 1.0, 2.0};
	static const uint32_t colors[] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u}; /* red, green, blue as ui_colors */
	static const char* const titles[] = {"A", "B", "C"};
	sample records[3];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node node;
	const ui_test_heard* heard;
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 3; ++i)
	{
		records[i].key = (uint64_t)i + 1;
		records[i].value = values[i];
		records[i].color = colors[i];
		chart_title(&records[i], titles[i]);
	}
	chart_view_init(&v, &def, (uint16_t)UI_CHART_PIE, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_CHART, chart_binding((field_list){pie_fields, 4}, (sample_slice){records, 3})));
	(void)ui_test_frame(&fx->window);
	/* The pie in the square left of its legend: centre (240, 240), radius 230. */
	DD_EXPECT_EQ_U64(t, 0xFFFF0000u, ui_test_pixel(&fx->window, 0, 311, 169));
	DD_EXPECT_EQ_U64(t, 0xFF00FF00u, ui_test_pixel(&fx->window, 0, 311, 311));
	DD_EXPECT_EQ_U64(t, 0xFF0000FFu, ui_test_pixel(&fx->window, 0, 140, 240));
	DD_EXPECT_EQ_U64(t, 3, chart_records(fx, &v.view, 3, &node, no_keys));
	DD_EXPECT_STR(t, "C", dd_string_cstr(node.name));
	(void)ui_test_click(&fx->window, 311.0f, 169.0f);
	heard = ui_test_last(&fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, heard != NULL))
	{
		DD_EXPECT_EQ_U64(t, 1, heard->item);
	}
	(void)ui_test_move(&fx->window, 140.0f, 240.0f);
	DD_EXPECT_EQ_U64(t, 3, v.chart.hot);
	(void)ui_test_move(&fx->window, 600.0f, 20.0f);
	DD_EXPECT_EQ_U64(t, 0, v.chart.hot);
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, chart_act(fx, &v.view, UI_DO_SCROLL, 0, 10.0f));
	ui_test_end(fx);
}

/* A timeline: spans from their start to their end in their lanes; those outside the window of time are not listed. */
static void chart_timeline(dd_test* t)
{
	sample records[3];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node work;
	chart_record_node call;
	uint64_t keys[4];
	const ui_test_heard* heard;
	memset(records, 0, sizeof records);
	records[0].key = 1;
	records[0].start = 0;
	records[0].end = 100;
	chart_title(&records[0], "Work");
	records[1].key = 2;
	records[1].start = 50;
	records[1].end = 150;
	records[1].lane = 1;
	chart_title(&records[1], "Call");
	records[2].key = 3;
	records[2].start = 200;
	records[2].end = 300;
	chart_title(&records[2], "Rest");
	chart_view_init(&v, &def, (uint16_t)UI_CHART_TIMELINE, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 ui_bind(&v.view, ID_CHART,
	                         chart_binding((field_list){line_fields, 3}, (sample_slice){records, 3})));
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_CHART,
	                        chart_binding((field_list){timeline_fields, 5}, (sample_slice){records, 3})));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 3, chart_records(fx, &v.view, 1, &work, no_keys));
	(void)chart_records(fx, &v.view, 2, &call, no_keys);
	if (DD_EXPECT(t, work.found && call.found))
	{
		DD_EXPECT(t, work.node.y < call.node.y);
		DD_EXPECT(t, work.node.x < call.node.x);
		DD_EXPECT_STR(t, "Call", dd_string_cstr(call.name));
		(void)ui_test_click(&fx->window, call.x, call.y);
		heard = ui_test_last(&fx->heard, UI_EV_SELECT);
		if (DD_EXPECT(t, heard != NULL))
		{
			DD_EXPECT_EQ_U64(t, 2, heard->item);
		}
	}
	v.chart.x_first = 180.0;
	v.chart.x_last = 320.0;
	ui_update(&v.view, ID_CHART);
	DD_EXPECT_EQ_U64(t, 1, chart_records(fx, &v.view, 3, &work, dd_slice_u64_make(keys, 4)));
	DD_EXPECT_EQ_U64(t, 3, keys[0]);
	ui_test_end(fx);
}

/* A spectrum: a bar a level up from the foot, across the whole chart, and a level at rest a faint line. */
static void chart_spectrum(dd_test* t)
{
	static const double values[] = {0.0, 0.25, 0.5, 0.75, 1.0, 0.5, 0.0, 0.1};
	sample records[8];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node node;
	ui_theme theme;
	uint32_t ground;
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 8; ++i)
	{
		records[i].key = (uint64_t)i + 1;
		records[i].value = values[i];
	}
	ui_theme_defaults(true, &theme);
	chart_view_init(&v, &def, (uint16_t)UI_CHART_SPECTRUM, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	ground = ui_test_pixel(&fx->window, 0, 40, 240);
	DD_EXPECT_OK(t,
	             ui_bind(&v.view, ID_CHART, chart_binding((field_list){line_fields, 3}, (sample_slice){records, 8})));
	(void)ui_test_frame(&fx->window);
	/* Eight bars of 79 across 632 from x 4: the fifth, full, from x 320 to 399. */
	DD_EXPECT_EQ_U64(t, chart_argb(theme.series[0]), ui_test_pixel(&fx->window, 0, 360, 240));
	DD_EXPECT_EQ_U64(t, ground, ui_test_pixel(&fx->window, 0, 40, 240));
	DD_EXPECT_EQ_U64(t, 8, chart_records(fx, &v.view, 3, &node, no_keys));
	if (DD_EXPECT(t, node.found))
	{
		DD_EXPECT_NEAR(t, 236.0, (double)node.node.height, 1.0);
	}
	(void)ui_test_move(&fx->window, 360.0f, 240.0f);
	DD_EXPECT_EQ_U64(t, 5, v.chart.hot);
	ui_test_end(fx);
}

/* ---- Bound records -------------------------------------------------------------------------------------------- */

/* A ring buffer read oldest first from its first record; a sample taken moves it on; a window that follows keeps the
   newest record in view. */
static void chart_ring_buffer(dd_test* t)
{
	sample records[8];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node node;
	uint64_t keys[8];
	ui_binding b;
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 8; ++i)
	{
		records[i].key = 100 + (uint64_t)i;
		records[i].value = (double)i;
	}
	chart_view_init(&v, &def, (uint16_t)UI_CHART_LINE, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	b = chart_binding((field_list){line_fields, 3}, (sample_slice){records, 8});
	b.ring_first = 5;
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_CHART, b));
	DD_EXPECT_EQ_U64(t, 8, chart_records(fx, &v.view, 0, &node, dd_slice_u64_make(keys, 8)));
	DD_EXPECT_EQ_U64(t, 105, keys[0]);
	DD_EXPECT_EQ_U64(t, 107, keys[2]);
	DD_EXPECT_EQ_U64(t, 100, keys[3]);
	DD_EXPECT_EQ_U64(t, 104, keys[7]);

	records[5].key = 108;
	records[5].value = 8.0;
	v.chart.binding.ring_first = 6;
	ui_changed(&v.view, ID_CHART, 0);
	(void)chart_records(fx, &v.view, 0, &node, dd_slice_u64_make(keys, 8));
	DD_EXPECT_EQ_U64(t, 106, keys[0]);
	DD_EXPECT_EQ_U64(t, 108, keys[7]);

	v.chart.follow = 1;
	v.chart.x_first = 2.0;
	v.chart.x_last = 5.0;
	ui_update(&v.view, ID_CHART);
	DD_EXPECT_NEAR(t, 7.0, v.chart.x_last, 1e-9);
	DD_EXPECT_NEAR(t, 4.0, v.chart.x_first, 1e-9);
	ui_test_end(fx);
}

/* Control and the wheel zoom about the pointer, a drag pans held to the records, the minimap moves the window, Escape
   shows all again, and the arrows move the selection. */
static void chart_zoom_pan_minimap(dd_test* t)
{
	sample records[CHART_TEST_RECORDS];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	ld_pointf from = {300.0f, 200.0f};
	ld_pointf to = {400.0f, 200.0f};
	double before;
	double width;
	const ui_test_heard* heard;
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 100; ++i)
	{
		records[i].key = (uint64_t)i + 1;
		records[i].value = (double)(i % 10);
	}
	chart_view_init(&v, &def, (uint16_t)UI_CHART_LINE, UI_FOCUSABLE);
	v.chart.minimap = 1;
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t,
	             ui_bind(&v.view, ID_CHART, chart_binding((field_list){line_fields, 3}, (sample_slice){records, 100})));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, chart_ctrl_wheel(fx, 300.0f, 200.0f, -48.0f));
	width = v.chart.x_last - v.chart.x_first;
	DD_EXPECT_NEAR(t, 99.0 / 1.148698354997035, width, 0.01);
	DD_EXPECT(t, v.chart.x_first >= 0.0 && v.chart.x_last <= 99.0);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_VIEW) >= 1);

	before = v.chart.x_first;
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT(t, v.chart.x_first < before || v.chart.x_first == 0.0);
	DD_EXPECT_NEAR(t, width, v.chart.x_last - v.chart.x_first, 1e-6);
	to.x = 1300.0f;
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT_NEAR(t, 0.0, v.chart.x_first, 1e-9);
	DD_EXPECT_NEAR(t, width, v.chart.x_last, 1e-6);

	/* The minimap is the bottom 32 dips: a press at its right end moves the window to the end. */
	(void)ui_test_click(&fx->window, 630.0f, 460.0f);
	DD_EXPECT_NEAR(t, 99.0, v.chart.x_last, 1e-6);

	(void)ui_test_click(&fx->window, 300.0f, 200.0f);
	heard = ui_test_last(&fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, heard != NULL))
	{
		const int64_t at = heard->value;
		DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0));
		heard = ui_test_last(&fx->heard, UI_EV_SELECT);
		DD_EXPECT(t, heard != NULL && heard->value == at + 1);
	}
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_ESCAPE, 0));
	DD_EXPECT_NEAR(t, 0.0, v.chart.x_first, 1e-9);
	DD_EXPECT_NEAR(t, 0.0, v.chart.x_last, 1e-9);
	ui_test_end(fx);
}

/* An axis fixed by the definition maps linearly; a logarithmic one by decades. */
static void chart_scales(dd_test* t)
{
	static const double linear[] = {0.0, 5.0, 10.0};
	static const double decades[] = {1.0, 10.0, 100.0};
	sample records[3];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node a;
	chart_record_node b;
	chart_record_node c;
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 3; ++i)
	{
		records[i].key = (uint64_t)i + 1;
		records[i].value = linear[i];
	}
	chart_view_init(&v, &def, (uint16_t)UI_CHART_LINE, 0);
	def.min = 0.0;
	def.max = 10.0;
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t,
	             ui_bind(&v.view, ID_CHART, chart_binding((field_list){line_fields, 3}, (sample_slice){records, 3})));
	(void)chart_records(fx, &v.view, 1, &a, no_keys);
	(void)chart_records(fx, &v.view, 2, &b, no_keys);
	(void)chart_records(fx, &v.view, 3, &c, no_keys);
	DD_EXPECT_NEAR(t, (double)(a.y + c.y) * 0.5, (double)b.y, 1.0);

	def.max = 0.0;
	for (i = 0; i < 3; ++i)
	{
		records[i].value = decades[i];
	}
	v.chart.log_scale = 1;
	ui_update(&v.view, ID_CHART);
	(void)chart_records(fx, &v.view, 1, &a, no_keys);
	(void)chart_records(fx, &v.view, 2, &b, no_keys);
	(void)chart_records(fx, &v.view, 3, &c, no_keys);
	DD_EXPECT(t, c.y < b.y && b.y < a.y);
	DD_EXPECT_NEAR(t, (double)(a.y + c.y) * 0.5, (double)b.y, 1.0);
	ui_test_end(fx);
}

/* What a binding must hold for each style, an empty ring that has not yet sampled, and unbinding. */
static void chart_bind_rules(dd_test* t)
{
	sample records[4];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	chart_record_node node;
	ui_form form;
	memset(records, 0, sizeof records);
	records[0].key = 1;
	records[1].key = 2;
	chart_view_init(&v, &def, (uint16_t)UI_CHART_LINE, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 ui_bind(&v.view, ID_CHART,
	                         chart_binding((field_list){key_only_fields, 1}, (sample_slice){records, 2})));
	DD_EXPECT_OK(t,
	             ui_bind(&v.view, ID_CHART, chart_binding((field_list){line_fields, 3}, (sample_slice){records, 0})));
	DD_EXPECT_EQ_U64(t, 0, chart_records(fx, &v.view, 1, &node, no_keys));
	DD_EXPECT_OK(t,
	             ui_bind(&v.view, ID_CHART, chart_binding((field_list){line_fields, 3}, (sample_slice){records, 2})));
	DD_EXPECT_EQ_U64(t, 2, chart_records(fx, &v.view, 1, &node, no_keys));
	memset(&form, 0, sizeof form);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_form(&v.view, ID_CHART, form));
	ui_unbind(&v.view, ID_CHART);
	DD_EXPECT_EQ_U64(t, 0, chart_records(fx, &v.view, 1, &node, no_keys));
	DD_EXPECT_EQ_U64(t, 0, v.chart.binding.count);
	ui_test_end(fx);
}

/* The agent selects and opens records by key, through the events a press makes; the snapshot names the style and
   gives the count. */
static void chart_agent(dd_test* t)
{
	sample records[5];
	chart_view v;
	ui_def def;
	ui_test_fixture* fx;
	ui_snapshot_node node;
	chart_record_node record;
	const ui_test_heard* heard;
	char text[64];
	uint32_t i;
	memset(records, 0, sizeof records);
	for (i = 0; i < 5; ++i)
	{
		records[i].key = (uint64_t)i + 1;
		records[i].value = (double)i;
	}
	chart_view_init(&v, &def, (uint16_t)UI_CHART_LINE, 0);
	fx = chart_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t,
	             ui_bind(&v.view, ID_CHART, chart_binding((field_list){line_fields, 3}, (sample_slice){records, 5})));
	node = chart_node(fx, &v.view, (ui_test_chars){text, sizeof text});
	DD_EXPECT_EQ_U64(t, UI_ROLE_CHART, node.role);
	DD_EXPECT_STR(t, "line chart", dd_string_cstr(text));
	DD_EXPECT_NEAR(t, 5.0, node.value, 1e-9);
	DD_EXPECT(t, (node.actions & UI_CAN_SELECT) != 0);

	DD_EXPECT_OK(t, chart_act(fx, &v.view, UI_DO_SELECT, 3, 0.0f));
	heard = ui_test_last(&fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, heard != NULL))
	{
		DD_EXPECT_EQ_U64(t, 3, heard->item);
		DD_EXPECT_EQ_I64(t, 2, heard->value);
		DD_EXPECT_EQ_U64(t, UI_VIA_TEST, heard->via);
	}
	DD_EXPECT(t, (records[2].state & UI_ITEM_SELECTED) != 0);
	DD_EXPECT_OK(t, chart_act(fx, &v.view, UI_DO_SELECT, 4, 0.0f));
	DD_EXPECT(t, (records[2].state & UI_ITEM_SELECTED) == 0);
	DD_EXPECT(t, (records[3].state & UI_ITEM_SELECTED) != 0);
	(void)chart_records(fx, &v.view, 4, &record, no_keys);
	DD_EXPECT(t, record.found && (record.node.state & UI_STATE_SELECTED) != 0);
	DD_EXPECT_OK(t, chart_act(fx, &v.view, UI_DO_OPEN, 5, 0.0f));
	heard = ui_test_last(&fx->heard, UI_EV_OPEN);
	DD_EXPECT(t, heard != NULL && heard->item == 5);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, chart_act(fx, &v.view, UI_DO_SELECT, 99, 0.0f));
	DD_EXPECT_OK(t, chart_act(fx, &v.view, UI_DO_SCROLL, 2, 0.0f));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, chart_act(fx, &v.view, UI_DO_RENAME, 2, 0.0f));
	ui_test_end(fx);
}

static const dd_test_case chart_cases[] = {
	{"line", chart_line},
	{"without_axes", chart_without_axes},
	{"bars", chart_bars},
	{"candles", chart_candles},
	{"candle_gaps", chart_candle_gaps},
	{"pie", chart_pie},
	{"timeline", chart_timeline},
	{"spectrum", chart_spectrum},
	{"ring_buffer", chart_ring_buffer},
	{"zoom_pan_minimap", chart_zoom_pan_minimap},
	{"scales", chart_scales},
	{"bind_rules", chart_bind_rules},
	{"agent", chart_agent},
};

const dd_test_suite ui_pictures_chart_suite = {"pictures_chart", chart_cases,
                                               sizeof chart_cases / sizeof chart_cases[0]};
