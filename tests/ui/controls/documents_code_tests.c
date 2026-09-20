// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 3's code view suite: a text buffer typed into, undone and redone, selected, cut, copied and pasted,
// composed by the IME; its find bar's own search and the bound matches it steps through; its gutter of numbers and
// marks, its annotations, its decorations and minimap; links followed in a document that navigates; huge virtual text
// asked for a line at a time; completions by query; the agent's actions and the snapshot.

#include "ui_tests.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern const dd_test_suite ui_documents_code_suite;

/* ---- Helpers -------------------------------------------------------------------------------------------------- */

enum
{
	ID_CODE = 1
};

typedef struct code_node
{
	bool found;
	ui_snapshot_node node;
	char name[128];
	char text[2048];
	char hint[128];
} code_node;

/* The code view's node - or, given a name, the first node of role so named. */
static code_node code_find(ui_test_fixture* fx, const ui_view* view, uint32_t role, const char* name)
{
	code_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	const ui_snapshot_node* n;
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	n = name != NULL ? ui_test_node(s, role, name) : ui_test_node_of(s, view->index, ID_CODE);
	if (n != NULL)
	{
		out.found = true;
		out.node = *n;
		ui_test_keep(s, n->name, (ui_test_chars){out.name, sizeof out.name});
		ui_test_keep(s, n->text, (ui_test_chars){out.text, sizeof out.text});
		ui_test_keep(s, n->hint, (ui_test_chars){out.hint, sizeof out.hint});
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

static ui_action code_action(const ui_view* view, uint32_t kind)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_TEST;
	a.view = view->index;
	a.id = ID_CODE;
	return a;
}

static dd_string code_clipboard(const ui_test_fixture* fx)
{
	return dd_string_make(fx->host.clipboard, fx->host.clipboard_len);
}

static void code_set_clipboard(ui_test_fixture* fx, const char* text)
{
	const size_t n = strlen(text);
	memcpy(fx->host.clipboard, text, n);
	fx->host.clipboard_len = n;
	fx->host.clipboard_has = true;
}

static dd_string code_last_text(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->text : dd_string_cstr("(none heard)");
}

static uint64_t code_last_item(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->item : UINT64_MAX;
}

static dd_string code_line(const txt_buffer* b, size_t index)
{
	return index < txt_buffer_line_count(b) ? txt_buffer_line(b, index) : dd_string_cstr("(no such line)");
}

static bool code_at(txt_location at, int32_t x, int32_t y)
{
	return at.x == x && at.y == y;
}

typedef struct code_view
{
	ui_view view;
	ui_code_state code;
	char find[64];
} code_view;

static const ui_def code_defs[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_CODE,
     .id = ID_CODE,
     .state = offsetof(code_view, code),
     .grow = 1,
     .buffer = offsetof(code_view, find),
     .capacity = sizeof(((code_view*)0)->find)},
};

static void code_init(code_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = code_defs;
	v->view.count = (uint32_t)(sizeof code_defs / sizeof code_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("code");
}

/* A fixture showing v, its recorder answering queries by answer where it is given one. */
static ui_test_fixture* code_show(dd_test* t, code_view* v, ui_test_answer_fn* answer)
{
	ld_size size = {640, 480};
	ui_test_fixture* fx = ui_test_begin(t, NULL, size, 1.0f);
	if (fx == NULL)
	{
		return NULL;
	}
	fx->heard.answer = answer;
	ui_test_activate(&fx->window, true);
	if (!DD_EXPECT_OK(t, ui_test_show(fx, &v->view)))
	{
		ui_test_end(fx);
		return NULL;
	}
	return fx;
}

/* The ranges a document is bound with: the test's array, and how many of them. */
typedef struct range_list
{
	const ui_text_range* p;
	size_t len;
} range_list;

static const range_list no_ranges = {NULL, 0};

/* Binds b with flags and ranges, as a C++ document, and draws a frame. */
static bool code_bind(ui_test_fixture* fx, code_view* v, txt_buffer* b, uint32_t flags, range_list ranges)
{
	ui_document doc;
	LD_CHECK(ranges.len <= UINT32_MAX);
	memset(&doc, 0, sizeof doc);
	doc.buffer = b;
	doc.language = (uint32_t)TXT_LANG_CPP;
	doc.flags = flags;
	doc.ranges = ranges.p;
	doc.range_count = (uint32_t)ranges.len;
	if (!DD_EXPECT_OK(fx->t, ui_bind_document(&v->view, ID_CODE, doc)))
	{
		return false;
	}
	(void)ui_test_frame(&fx->window);
	return true;
}

/* A buffer of the test's tally holding text, bound to a code view shown in a fixture; the buffer in *out, given back
   by code_end after the fixture. */
static ui_test_fixture* code_begin(dd_test* t, code_view* v, const char* text, uint32_t flags, txt_buffer** out)
{
	txt_buffer_config config;
	ui_test_fixture* fx;
	*out = NULL;
	code_init(v);
	config.alloc = t->alloc;
	if (!DD_EXPECT_OK(t, txt_buffer_create(&config, t->alloc, out)))
	{
		*out = NULL;
		return NULL;
	}
	if (!DD_EXPECT_OK(t, txt_buffer_set_text(*out, dd_string_cstr(text))))
	{
		txt_buffer_destroy(*out, t->alloc);
		*out = NULL;
		return NULL;
	}
	fx = code_show(t, v, NULL);
	if (fx == NULL || !code_bind(fx, v, *out, flags, no_ranges))
	{
		ui_test_end(fx);
		txt_buffer_destroy(*out, t->alloc);
		*out = NULL;
		return NULL;
	}
	return fx;
}

static void code_end(dd_test* t, ui_test_fixture* fx, txt_buffer* b)
{
	ui_test_end(fx);
	txt_buffer_destroy(b, t->alloc);
}

/* ---- Editing -------------------------------------------------------------------------------------------------- */

static void test_code_types_and_undoes(dd_test* t)
{
	code_view v;
	txt_buffer* b;
	ui_test_fixture* fx = code_begin(t, &v, "int a;\nint b;\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_CODE));
	(void)ui_test_type(&fx->window, "x");
	DD_EXPECT_STR(t, "xint a;", code_line(b, 0));
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_CHANGE) >= 1);
	/* An edit from line 0 on: item 1. */
	DD_EXPECT_EQ_U64(t, 1, code_last_item(&fx->heard, UI_EV_CHANGE));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 4, txt_buffer_line_count(b));
	DD_EXPECT_STR(t, "x", code_line(b, 0));
	DD_EXPECT_STR(t, "int a;", code_line(b, 1));
	(void)ui_test_key(&fx->window, 'Z', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "xint a;", code_line(b, 0));
	(void)ui_test_key(&fx->window, 'Z', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "int a;", code_line(b, 0));
	(void)ui_test_key(&fx->window, 'Y', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "xint a;", code_line(b, 0));
	/* Typed control characters are their keys' to do. */
	(void)ui_test_type(&fx->window, "\t\r");
	DD_EXPECT_EQ_U64(t, 3, txt_buffer_line_count(b));
	code_end(t, fx, b);
}

static void test_code_selection_and_clipboard(dd_test* t)
{
	code_view v;
	txt_buffer* b;
	txt_selection sel;
	const ui_test_heard* h;
	ui_test_fixture* fx = code_begin(t, &v, "one\ntwo\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_CODE));
	(void)ui_test_key(&fx->window, UI_KEY_END, UI_MOD_SHIFT);
	sel = txt_buffer_selection(b);
	DD_EXPECT(t, code_at(sel.start, 0, 0) && code_at(sel.end, 3, 0));
	h = ui_test_last(&fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, h != NULL))
	{
		/* The caret's line + 1, and its place as line << 32 | byte. */
		DD_EXPECT_EQ_U64(t, 1, h->item);
		DD_EXPECT_EQ_U64(t, 3, (uint64_t)h->value);
	}
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "one", code_clipboard(fx));
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'X', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "one\r\ntwo\r\n", code_clipboard(fx));
	DD_EXPECT_EQ_U64(t, 1, txt_buffer_line_count(b));
	code_set_clipboard(fx, "pasted\r\ntext");
	(void)ui_test_key(&fx->window, 'V', UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 2, txt_buffer_line_count(b));
	DD_EXPECT_STR(t, "pasted", code_line(b, 0));
	DD_EXPECT_STR(t, "text", code_line(b, 1));
	code_end(t, fx, b);
}

static void test_code_ime_composition(dd_test* t)
{
	code_view v;
	txt_buffer* b;
	ui_input in;
	ui_test_fixture* fx = code_begin(t, &v, "int a;\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_CODE));
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_COMPOSE;
	in.via = (uint16_t)UI_VIA_KEY;
	in.text = dd_string_cstr("ka");
	in.value = 2;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 1, v.code.composing);
	DD_EXPECT_STR(t, "kaint a;", code_line(b, 0));
	/* The provisional text goes; what the IME commits stays. */
	(void)ui_test_type(&fx->window, "\xE3\x81\x8B");
	in.text = dd_string_make(NULL, 0);
	in.value = 0;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 0, v.code.composing);
	DD_EXPECT_STR(t, "\xE3\x81\x8Bint a;", code_line(b, 0));
	(void)ui_test_key(&fx->window, 'Z', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "int a;", code_line(b, 0));
	code_end(t, fx, b);
}

/* ---- Find ----------------------------------------------------------------------------------------------------- */

static void test_code_finds_its_text(dd_test* t)
{
	code_view v;
	txt_buffer* b;
	txt_selection sel;
	code_node n;
	ui_test_fixture* fx = code_begin(t, &v, "alpha beta\ngamma beta\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_CODE));
	(void)ui_test_key(&fx->window, 'F', UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 2, v.code.find_open);
	(void)ui_test_type(&fx->window, "beta");
	DD_EXPECT_STR(t, "beta", dd_string_cstr(v.find));
	/* item 0: the find bar's text changed. */
	DD_EXPECT_EQ_U64(t, 0, code_last_item(&fx->heard, UI_EV_CHANGE));
	sel = txt_buffer_selection(b);
	DD_EXPECT(t, code_at(sel.start, 6, 0) && code_at(sel.end, 10, 0));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	sel = txt_buffer_selection(b);
	DD_EXPECT(t, code_at(sel.start, 6, 1) && code_at(sel.end, 10, 1));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, UI_MOD_SHIFT);
	sel = txt_buffer_selection(b);
	DD_EXPECT(t, code_at(sel.start, 6, 0));
	(void)ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 2), 0);
	sel = txt_buffer_selection(b);
	DD_EXPECT(t, code_at(sel.start, 6, 1));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.code.find_height > 0.0f);
	n = code_find(fx, &v.view, 0, NULL);
	DD_EXPECT_STR(t, "beta", dd_string_cstr(n.hint));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 0, v.code.find_open);
	/* Typing goes to the text again. */
	(void)ui_test_type(&fx->window, "!");
	DD_EXPECT_STR(t, "gamma !", code_line(b, 1));
	code_end(t, fx, b);
}

static void test_code_steps_bound_matches(dd_test* t)
{
	static const ui_text_range matches[] = {
		{.from = {1, 0}, .to = {3, 0}, .kind = UI_RANGE_MATCH, .value = 1},
		{.from = {0, 2}, .to = {2, 2}, .kind = UI_RANGE_MATCH, .value = 2},
	};
	code_view v;
	txt_buffer* b;
	txt_selection sel;
	ui_test_fixture* fx = code_begin(t, &v, "abcabc\nxyz\nabq\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	if (!code_bind(fx, &v, b, 0, (range_list){matches, 2}))
	{
		code_end(t, fx, b);
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_CODE));
	(void)ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 2), 0);
	sel = txt_buffer_selection(b);
	DD_EXPECT(t, code_at(sel.start, 1, 0) && code_at(sel.end, 3, 0));
	DD_EXPECT_EQ_U64(t, 1, v.code.match);
	(void)ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 2), 0);
	sel = txt_buffer_selection(b);
	DD_EXPECT(t, code_at(sel.start, 0, 2) && code_at(sel.end, 2, 2));
	DD_EXPECT_EQ_U64(t, 2, v.code.match);
	/* Past the last it wraps to the first; Shift+F3 goes back. */
	(void)ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 2), 0);
	DD_EXPECT_EQ_U64(t, 1, v.code.match);
	(void)ui_test_key(&fx->window, (uint16_t)(UI_KEY_F1 + 2), UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, 2, v.code.match);
	/* Ranges out of order are refused. */
	{
		static const ui_text_range unsorted[] = {
			{.from = {0, 2}, .to = {2, 2}, .kind = UI_RANGE_MATCH},
			{.from = {1, 0}, .to = {3, 0}, .kind = UI_RANGE_MATCH},
		};
		ui_document doc;
		memset(&doc, 0, sizeof doc);
		doc.buffer = b;
		doc.ranges = unsorted;
		doc.range_count = 2;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_document(&v.view, ID_CODE, doc));
	}
	code_end(t, fx, b);
}

/* ---- The gutter and decorations ------------------------------------------------------------------------------- */

static void test_code_gutter_marks_and_annotations(dd_test* t)
{
	static const ui_gutter_mark marks[] = {{.line = 1, .value = 77}};
	static const ui_annotation notes[] = {{.line = 2, .text = DD_STR("note"), .value = 99}};
	code_view v;
	txt_buffer* b;
	ui_document doc;
	ld_rectf r;
	txt_selection sel;
	code_node n;
	ui_test_fixture* fx = code_begin(t, &v, "zero\none\ntwo\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	memset(&doc, 0, sizeof doc);
	doc.buffer = b;
	doc.flags = UI_DOC_NUMBERS;
	doc.marks = marks;
	doc.mark_count = 1;
	doc.annotations = notes;
	doc.annotation_count = 1;
	DD_EXPECT_OK(t, ui_bind_document(&v.view, ID_CODE, doc));
	(void)ui_test_frame(&fx->window);
	/* Two digits' room and a column's margin, beside the marks' 16. */
	DD_EXPECT_NEAR(t, 3.0 * (double)v.code.cell_width, (double)v.code.numbers, 0.01);
	DD_EXPECT_NEAR(t, 16.0 + (double)v.code.numbers, (double)v.code.gutter, 0.01);
	DD_EXPECT_EQ_U64(t, 5, v.code.rows);
	r = ui_test_rect(&v.view, ID_CODE);
	/* Rows: line 0, line 1, the note, line 2. */
	(void)ui_test_click(&fx->window, r.x + 4.0f, r.y + v.code.row_height * 1.5f);
	DD_EXPECT_EQ_U64(t, 77, code_last_item(&fx->heard, UI_EV_PRESS));
	(void)ui_test_click(&fx->window, r.x + v.code.gutter + 30.0f, r.y + v.code.row_height * 2.5f);
	DD_EXPECT_EQ_U64(t, 99, code_last_item(&fx->heard, UI_EV_PRESS));
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_PRESS));
	/* The gutter beside a line without a mark selects the line. */
	(void)ui_test_click(&fx->window, r.x + 4.0f, r.y + v.code.row_height * 0.5f);
	sel = txt_buffer_selection(b);
	DD_EXPECT(t, code_at(sel.start, 0, 0) && code_at(sel.end, 0, 1));
	n = code_find(fx, &v.view, (uint32_t)UI_ROLE_TEXT, "note");
	if (DD_EXPECT(t, n.found))
	{
		DD_EXPECT_EQ_U64(t, 99, n.node.key);
		DD_EXPECT_NEAR(t, 3.0, n.node.value, 0.0);
	}
	code_end(t, fx, b);
}

static void test_code_decorations_and_minimap(dd_test* t)
{
	static const ui_text_range found[] = {
		{.from = {4, 0}, .to = {9, 0}, .kind = UI_RANGE_ERROR, .value = 1},
		{.from = {4, 1}, .to = {8, 1}, .kind = UI_RANGE_REVIEW, .value = 2},
		{.from = {4, 2}, .to = {9, 2}, .kind = UI_RANGE_WARNING, .value = 3},
	};
	code_view v;
	txt_buffer* b;
	uint64_t plain;
	ui_test_fixture* fx = code_begin(t, &v, "int alpha;\nint beta;\nint gamma;\n", UI_DOC_MINIMAP, &b);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_NEAR(t, 72.0, (double)v.code.map_width, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.code.gutter, 0.01);
	plain = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	if (code_bind(fx, &v, b, UI_DOC_MINIMAP, (range_list){found, 3}))
	{
		DD_EXPECT(t, plain != ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	}
	code_end(t, fx, b);
}

static void test_code_follows_links_where_it_navigates(dd_test* t)
{
	static const ui_text_range links[] = {{.from = {0, 0}, .to = {5, 0}, .kind = UI_RANGE_LINK, .value = 5}};
	code_view v;
	txt_buffer* b;
	ld_rectf r;
	ui_action a;
	code_node n;
	ui_test_fixture* fx = code_begin(t, &v, "alpha beta\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	if (!code_bind(fx, &v, b, UI_DOC_NAVIGATE, (range_list){links, 1}))
	{
		code_end(t, fx, b);
		return;
	}
	r = ui_test_rect(&v.view, ID_CODE);
	/* The text begins half a cell, rounded down, past the gutter: the third glyph is "p". */
	(void)ui_test_click(&fx->window, r.x + v.code.gutter + 4.0f + 2.5f * v.code.cell_width,
	                    r.y + v.code.row_height * 0.5f);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_LINK));
	DD_EXPECT_EQ_U64(t, 5, code_last_item(&fx->heard, UI_EV_LINK));
	DD_EXPECT_STR(t, "alpha", code_last_text(&fx->heard, UI_EV_LINK));
	/* A document that navigates is read-only. */
	DD_EXPECT(t, ui_focus(&v.view, ID_CODE));
	(void)ui_test_type(&fx->window, "x");
	DD_EXPECT_STR(t, "alpha beta", code_line(b, 0));
	n = code_find(fx, &v.view, 0, NULL);
	DD_EXPECT(t, (n.node.state & UI_STATE_READ_ONLY) != 0);
	a = code_action(&v.view, (uint32_t)UI_DO_PRESS);
	a.key = 5;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_LINK));
	a.key = 6;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	code_end(t, fx, b);
}

static uint32_t code_answer_link(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)ctx;
	(void)view;
	if (e->type != UI_Q_CODE_LINK || e->in.code_link.style == TXT_STYLE_CODE_COMMENT || e->in.code_link.at.x >= 5)
	{
		return UI_DEFAULT;
	}
	ui_reply_code_link(reply, (txt_selection){{0, e->in.code_link.at.y}, {5, e->in.code_link.at.y}});
	return UI_ANSWERED;
}

static void test_code_queries_links_at_the_pointer_and_caret(dd_test* t)
{
	code_view v;
	txt_buffer* b;
	ui_test_fixture* fx = code_begin(t, &v, "alpha beta\n/* comment\nalpha */\n", UI_DOC_NAVIGATE | UI_DOC_QUERY_LINKS,
	                                 &b);
	if (fx == NULL)
	{
		return;
	}
	fx->heard.answer = code_answer_link;
	const ld_rectf r = ui_test_rect(&v.view, ID_CODE);
	const float x = r.x + 4.0f + 4.75f * v.code.cell_width;
	const float y = r.y + v.code.row_height * 0.5f;
	(void)ui_test_move(&fx->window, x, y);
	DD_EXPECT(t, code_at(v.code.queried_link.end, 5, 0));
	(void)ui_test_click(&fx->window, x, y);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_LINK));
	DD_EXPECT_STR(t, "alpha", code_last_text(&fx->heard, UI_EV_LINK));
	DD_EXPECT(t, code_at(txt_buffer_cursor(b), 4, 0));
	DD_EXPECT(t, code_at(v.code.queried_link.end, 0, 0));

	txt_buffer_set_cursor(b, (txt_location){2, 2});
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_LINK));
	txt_buffer_set_cursor(b, (txt_location){2, 0});
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_LINK));

	if (code_bind(fx, &v, b, UI_DOC_QUERY_LINKS, no_ranges))
	{
		(void)ui_test_click(&fx->window, x, y);
		DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_LINK));
	}
	code_end(t, fx, b);
}

/* ---- Virtual text and completion ------------------------------------------------------------------------------ */

static void test_code_range_tooltips(dd_test* t)
{
	static const ui_text_range found[] = {{.from = {4, 0}, .to = {9, 0}, .kind = UI_RANGE_ERROR, .value = 42}};
	code_view v;
	txt_buffer* b;
	ld_rectf r;
	ui_test_fixture* fx = code_begin(t, &v, "int alpha;\nint beta;\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	if (!code_bind(fx, &v, b, 0, (range_list){found, 1}))
	{
		code_end(t, fx, b);
		return;
	}
	fx->heard.tooltip = dd_string_cstr("undeclared");
	r = ui_test_rect(&v.view, ID_CODE);
	/* Resting on the squiggle under "alpha" asks for its tooltip by the range's value. */
	(void)ui_test_move(&fx->window, r.x + 4.0f + 6.5f * v.code.cell_width, r.y + v.code.row_height * 0.5f);
	ui_test_advance(&fx->window, 1.0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_TOOLTIP) >= 1);
	DD_EXPECT_EQ_U64(t, 42, code_last_item(&fx->heard, UI_Q_TOOLTIP));
	code_end(t, fx, b);
}

/* Virtual text: line n is "line n". */
static uint32_t code_answer_line(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	char text[32];
	int n;
	(void)ctx;
	(void)view;
	if (e->type != (uint16_t)UI_Q_LINE)
	{
		return UI_DEFAULT;
	}
	n = snprintf(text, sizeof text, "line %" PRIu64, e->item);
	(void)ui_reply_text(reply, dd_string_make((const uint8_t*)text, n > 0 ? (size_t)n : 0));
	return UI_ANSWERED;
}

static void test_code_virtual_lines(dd_test* t)
{
	code_view v;
	ui_test_fixture* fx;
	code_node n;
	ui_action a;
	code_init(&v);
	v.code.virtual_lines = 1000;
	fx = code_show(t, &v, code_answer_line);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_LINE) > 0);
	n = code_find(fx, &v.view, 0, NULL);
	DD_EXPECT(t, strncmp(n.text, "line 0\nline 1\nline 2", 20) == 0);
	DD_EXPECT(t, (n.node.state & UI_STATE_READ_ONLY) != 0);
	DD_EXPECT(t, ui_focus(&v.view, ID_CODE));
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, 1, v.code.virtual_line);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 2, code_last_item(&fx->heard, UI_EV_OPEN));
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "line 1", code_clipboard(fx));
	(void)ui_test_key(&fx->window, UI_KEY_END, UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 999, v.code.virtual_line);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.code.first_line > 900);
	a = code_action(&v.view, (uint32_t)UI_DO_SELECT);
	a.key = 500;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 499, v.code.virtual_line);
	a.key = 1001;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

static void test_code_asks_for_completions(dd_test* t)
{
	static const ui_choice choices[] = {
		{.text = DD_STR("alpha"), .detail = DD_STR("word")},
		{.text = DD_STR("alpine"), .detail = DD_STR("word")},
	};
	code_view v;
	txt_buffer* b;
	ui_test_fixture* fx = code_begin(t, &v, "\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	fx->heard.choices = choices;
	fx->heard.choice_count = 2;
	DD_EXPECT(t, ui_focus(&v.view, ID_CODE));
	(void)ui_test_type(&fx->window, "al");
	(void)ui_test_key(&fx->window, UI_KEY_SPACE, UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_Q_COMPLETIONS));
	DD_EXPECT_STR(t, "al", code_last_text(&fx->heard, UI_Q_COMPLETIONS));
	DD_EXPECT_EQ_U64(t, 1, code_last_item(&fx->heard, UI_Q_COMPLETIONS));
	DD_EXPECT(t, v.code.completion != 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, fx->host.popup_opens >= 1);
	/* Typing a word's letters asks again; Enter takes the first completion in place of the word. */
	(void)ui_test_type(&fx->window, "p");
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_Q_COMPLETIONS));
	DD_EXPECT_STR(t, "alp", code_last_text(&fx->heard, UI_Q_COMPLETIONS));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_STR(t, "alpha", code_line(b, 0));
	DD_EXPECT_EQ_U64(t, 2, txt_buffer_line_count(b));
	DD_EXPECT_EQ_U64(t, 0, v.code.completion);
	code_end(t, fx, b);
}

/* ---- The agent ------------------------------------------------------------------------------------------------ */

static void test_code_by_the_agent(dd_test* t)
{
	code_view v;
	txt_buffer* b;
	ui_action a;
	code_node n;
	txt_location caret;
	ui_test_fixture* fx = code_begin(t, &v, "first\nsecond\nthird\n", 0, &b);
	if (fx == NULL)
	{
		return;
	}
	a = code_action(&v.view, (uint32_t)UI_DO_SET_TEXT);
	a.text = dd_string_cstr("one\r\ntwo");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 2, txt_buffer_line_count(b));
	DD_EXPECT_STR(t, "one", code_line(b, 0));
	DD_EXPECT_STR(t, "two", code_line(b, 1));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	a = code_action(&v.view, (uint32_t)UI_DO_SELECT);
	a.key = 2;
	a.number = 2.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	caret = txt_buffer_cursor(b);
	DD_EXPECT(t, code_at(caret, 2, 1));
	DD_EXPECT_EQ_U64(t, 2, code_last_item(&fx->heard, UI_EV_SELECT));
	a.key = 9;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	n = code_find(fx, &v.view, 0, NULL);
	if (DD_EXPECT(t, n.found))
	{
		DD_EXPECT_STR(t, "one\ntwo", dd_string_cstr(n.text));
		DD_EXPECT_NEAR(t, 2.0, n.node.value, 0.0);
		DD_EXPECT_EQ_U64(t, UI_ROLE_DOCUMENT, n.node.role);
		DD_EXPECT(t, (n.node.actions & (UI_CAN_SET_TEXT | UI_CAN_SELECT | UI_CAN_SCROLL)) ==
		                 (UI_CAN_SET_TEXT | UI_CAN_SELECT | UI_CAN_SCROLL));
	}
	a = code_action(&v.view, (uint32_t)UI_DO_CONTEXT);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 2, code_last_item(&fx->heard, UI_EV_CONTEXT));
	/* Read-only, it refuses the text. */
	v.code.control.flags |= UI_READ_ONLY;
	ui_update(&v.view, ID_CODE);
	a = code_action(&v.view, (uint32_t)UI_DO_SET_TEXT);
	a.text = dd_string_cstr("no");
	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, ui_window_act(fx->window.w, &a));
	DD_EXPECT_STR(t, "one", code_line(b, 0));
	code_end(t, fx, b);
}

static void test_code_scrolls_long_documents(dd_test* t)
{
	char text[2048];
	size_t used = 0;
	uint32_t i;
	code_view v;
	txt_buffer* b;
	ui_action a;
	ui_test_fixture* fx;
	ld_rectf r;
	for (i = 0; i < 200 && used + 16 < sizeof text; ++i)
	{
		const int w = snprintf(text + used, sizeof text - used, "x = %" PRIu32 ";\n", i);
		used += w > 0 ? (size_t)w : 0;
	}
	fx = code_begin(t, &v, text, UI_DOC_NUMBERS, &b);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 0, v.code.first_line);
	r = ui_test_rect(&v.view, ID_CODE);
	(void)ui_test_wheel(&fx->window, r.x + r.width * 0.5f, r.y + r.height * 0.5f, 0.0f, 10.0f * v.code.row_height);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 10, v.code.first_line);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_VIEW) >= 1);
	a = code_action(&v.view, (uint32_t)UI_DO_SCROLL);
	a.key = 150;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.code.first_line <= 149 && v.code.first_line + v.code.lines_shown >= 150);
	a.key = 500;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	/* The application's reveal shows a line too. */
	ui_reveal(&v.view, ID_CODE, 1);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, v.code.first_line);
	code_end(t, fx, b);
}

static void test_code_golden(dd_test* t)
{
	static const ui_text_range found[] = {{.from = {4, 1}, .to = {8, 1}, .kind = UI_RANGE_ERROR, .value = 1}};
	code_view v;
	txt_buffer* b;
	ui_test_fixture* fx = code_begin(t, &v, "#include <stdio.h>\nint main(void)\n{\n\treturn \"text\" == 0;\n}\n",
	                                 UI_DOC_NUMBERS, &b);
	if (fx == NULL)
	{
		return;
	}
	if (code_bind(fx, &v, b, UI_DOC_NUMBERS | UI_DOC_MINIMAP | UI_DOC_CURRENT, (range_list){found, 1}))
	{
		(void)ui_test_golden(t, "documents_code", ui_test_pixels(&fx->window, 0));
	}
	code_end(t, fx, b);
}

static const dd_test_case code_cases[] = {
	{"code_types_and_undoes", test_code_types_and_undoes},
	{"code_selection_and_clipboard", test_code_selection_and_clipboard},
	{"code_ime_composition", test_code_ime_composition},
	{"code_finds_its_text", test_code_finds_its_text},
	{"code_steps_bound_matches", test_code_steps_bound_matches},
	{"code_gutter_marks_and_annotations", test_code_gutter_marks_and_annotations},
	{"code_decorations_and_minimap", test_code_decorations_and_minimap},
	{"code_follows_links_where_it_navigates", test_code_follows_links_where_it_navigates},
	{"code_queries_links_at_the_pointer_and_caret", test_code_queries_links_at_the_pointer_and_caret},
	{"code_range_tooltips", test_code_range_tooltips},
	{"code_virtual_lines", test_code_virtual_lines},
	{"code_asks_for_completions", test_code_asks_for_completions},
	{"code_by_the_agent", test_code_by_the_agent},
	{"code_scrolls_long_documents", test_code_scrolls_long_documents},
	{"code_golden", test_code_golden},
};

const dd_test_suite ui_documents_code_suite = {"documents_code", code_cases, sizeof code_cases / sizeof code_cases[0]};
