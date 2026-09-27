// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 3's diff suite: two buffers and their hunks, side by side and unified, as rows; the changes stepped
// through by F7, F3 and Alt+Down; rows of a side selected and copied; a row opened; the bar between the sides dragged;
// the bindings refused; the agent's actions and the snapshot.

#include "ui_tests.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_documents_diff_suite;

enum
{
	ID_DIFF = 1
};

/* "a b c d" against "a B c d e": a line changed, two the same, one added. */
static const ui_hunk diff_hunks[] = {
	{.left_first = 0, .left_count = 1, .right_first = 0, .right_count = 1, .kind = UI_HUNK_SAME},
	{.left_first = 1, .left_count = 1, .right_first = 1, .right_count = 1, .kind = UI_HUNK_CHANGED},
	{.left_first = 2, .left_count = 2, .right_first = 2, .right_count = 2, .kind = UI_HUNK_SAME},
	{.left_first = 4, .left_count = 0, .right_first = 4, .right_count = 1, .kind = UI_HUNK_ADDED},
};

typedef struct diff_view
{
	ui_view view;
	ui_diff_state diff;
} diff_view;

static const ui_def diff_defs[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_DIFF, .id = ID_DIFF, .state = offsetof(diff_view, diff), .grow = 1},
};

typedef struct diff_run
{
	ui_test_fixture* fx;
	txt_buffer* left;
	txt_buffer* right;
} diff_run;

typedef struct diff_node
{
	bool found;
	ui_snapshot_node node;
	char name[128];
	char text[1024];
} diff_node;

/* The diff's node - or, given a name, the first node of role so named. */
static diff_node diff_find(ui_test_fixture* fx, const ui_view* view, uint32_t role, const char* name)
{
	diff_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	const ui_snapshot_node* n;
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	n = name != NULL ? ui_test_node(s, role, name) : ui_test_node_of(s, view->index, ID_DIFF);
	if (n != NULL)
	{
		out.found = true;
		out.node = *n;
		ui_test_keep(s, n->name, (ui_test_chars){out.name, sizeof out.name});
		ui_test_keep(s, n->text, (ui_test_chars){out.text, sizeof out.text});
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

static ui_action diff_action(const ui_view* view, uint32_t kind)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_TEST;
	a.view = view->index;
	a.id = ID_DIFF;
	return a;
}

static uint64_t diff_last_item(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->item : UINT64_MAX;
}

static int64_t diff_last_value(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->value : INT64_MIN;
}

static txt_buffer* diff_buffer(dd_test* t, const char* text)
{
	txt_buffer_config config = {.alloc = NULL};
	txt_buffer* b = NULL;
	config.alloc = t->alloc;
	if (!DD_EXPECT_OK(t, txt_buffer_create(&config, t->alloc, &b)))
	{
		return NULL;
	}
	if (!DD_EXPECT_OK(t, txt_buffer_set_text(b, dd_string_cstr(text))))
	{
		txt_buffer_destroy(b, t->alloc);
		return NULL;
	}
	return b;
}

static void diff_end(dd_test* t, diff_run* run)
{
	ui_test_end(run->fx);
	txt_buffer_destroy(run->left, t->alloc);
	txt_buffer_destroy(run->right, t->alloc);
	memset(run, 0, sizeof *run);
}

/* The diff of "a b c d" and "a B c d e" shown, unified where it says; false, with nothing held, where it failed. */
static bool diff_begin(dd_test* t, diff_view* v, bool unified, diff_run* run)
{
	ld_size size = {640, 480};
	ui_diff diff;
	memset(run, 0, sizeof *run);
	memset(v, 0, sizeof *v);
	v->view.def = diff_defs;
	v->view.count = (uint32_t)(sizeof diff_defs / sizeof diff_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("diff");
	v->diff.unified = unified ? 1 : 0;
	run->left = diff_buffer(t, "a\nb\nc\nd");
	run->right = diff_buffer(t, "a\nB\nc\nd\ne");
	run->fx = run->left != NULL && run->right != NULL ? ui_test_begin(t, NULL, size, 1.0f) : NULL;
	if (run->fx == NULL)
	{
		diff_end(t, run);
		return false;
	}
	ui_test_activate(&run->fx->window, true);
	memset(&diff, 0, sizeof diff);
	diff.left = run->left;
	diff.right = run->right;
	diff.hunks = diff_hunks;
	diff.hunk_count = (uint32_t)(sizeof diff_hunks / sizeof diff_hunks[0]);
	diff.generation = 1;
	if (!DD_EXPECT_OK(t, ui_test_show(run->fx, &v->view)) || !DD_EXPECT_OK(t, ui_bind_diff(&v->view, ID_DIFF, diff)))
	{
		diff_end(t, run);
		return false;
	}
	(void)ui_test_frame(&run->fx->window);
	return true;
}

/* ---- The tests ------------------------------------------------------------------------------------------------ */

static void test_diff_rows_and_hunks(dd_test* t)
{
	diff_view v;
	diff_run run;
	diff_node n;
	if (!diff_begin(t, &v, false, &run))
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 5, v.diff.rows);
	n = diff_find(run.fx, &v.view, 0, NULL);
	if (DD_EXPECT(t, n.found))
	{
		DD_EXPECT_STR(t, "a | a\nb | B\nc | c\nd | d\n | e", dd_string_cstr(n.text));
		DD_EXPECT_EQ_U64(t, UI_ROLE_DOCUMENT, n.node.role);
		DD_EXPECT(t, (n.node.state & UI_STATE_READ_ONLY) != 0);
	}
	/* Each change is a node the agent can select, by its hunk + 1. */
	n = diff_find(run.fx, &v.view, (uint32_t)UI_ROLE_LIST_ITEM, "changed -2,1 +2,1");
	if (DD_EXPECT(t, n.found))
	{
		DD_EXPECT_EQ_U64(t, 2, n.node.key);
	}
	n = diff_find(run.fx, &v.view, (uint32_t)UI_ROLE_LIST_ITEM, "added -5,0 +5,1");
	if (DD_EXPECT(t, n.found))
	{
		DD_EXPECT_EQ_U64(t, 4, n.node.key);
	}
	diff_end(t, &run);
}

static void test_diff_steps_between_changes(dd_test* t)
{
	diff_view v;
	diff_run run;
	const uint16_t f7 = (uint16_t)(UI_KEY_F1 + 6);
	if (!diff_begin(t, &v, false, &run))
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_DIFF));
	(void)ui_test_key(&run.fx->window, f7, 0);
	DD_EXPECT_EQ_U64(t, 1, v.diff.caret_row);
	DD_EXPECT_EQ_U64(t, 2, v.diff.hunk);
	DD_EXPECT_EQ_U64(t, 2, diff_last_item(&run.fx->heard, UI_EV_SELECT));
	(void)ui_test_key(&run.fx->window, f7, 0);
	DD_EXPECT_EQ_U64(t, 4, v.diff.caret_row);
	DD_EXPECT_EQ_U64(t, 4, v.diff.hunk);
	/* Past the last change, the first again; Shift+F7 goes back. */
	(void)ui_test_key(&run.fx->window, f7, 0);
	DD_EXPECT_EQ_U64(t, 1, v.diff.caret_row);
	(void)ui_test_key(&run.fx->window, f7, UI_MOD_SHIFT);
	DD_EXPECT_EQ_U64(t, 4, v.diff.caret_row);
	/* Find Next is the next change too, and so is Alt+Down. */
	(void)ui_test_key(&run.fx->window, (uint16_t)(UI_KEY_F1 + 2), 0);
	DD_EXPECT_EQ_U64(t, 1, v.diff.caret_row);
	(void)ui_test_key(&run.fx->window, UI_KEY_DOWN, UI_MOD_ALT);
	DD_EXPECT_EQ_U64(t, 4, v.diff.caret_row);
	(void)ui_test_key(&run.fx->window, UI_KEY_HOME, 0);
	DD_EXPECT_EQ_U64(t, 0, v.diff.caret_row);
	DD_EXPECT_EQ_U64(t, 1, v.diff.hunk);
	diff_end(t, &run);
}

static void test_diff_unified(dd_test* t)
{
	diff_view v;
	diff_run run;
	diff_node n;
	if (!diff_begin(t, &v, true, &run))
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 6, v.diff.rows);
	n = diff_find(run.fx, &v.view, 0, NULL);
	DD_EXPECT_STR(t, "  a\n- b\n+ B\n  c\n  d\n+ e", dd_string_cstr(n.text));
	/* The added line is the last row. */
	DD_EXPECT(t, ui_focus(&v.view, ID_DIFF));
	(void)ui_test_key(&run.fx->window, UI_KEY_END, 0);
	(void)ui_test_key(&run.fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 5, diff_last_item(&run.fx->heard, UI_EV_OPEN));
	DD_EXPECT_EQ_I64(t, 1, diff_last_value(&run.fx->heard, UI_EV_OPEN));
	diff_end(t, &run);
}

static void test_diff_selects_and_copies_a_side(dd_test* t)
{
	diff_view v;
	diff_run run;
	const ui_test_heard* h;
	if (!diff_begin(t, &v, false, &run))
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_DIFF));
	(void)ui_test_key(&run.fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_key(&run.fx->window, UI_KEY_TAB, 0);
	DD_EXPECT_EQ_U64(t, 1, v.diff.side);
	(void)ui_test_key(&run.fx->window, UI_KEY_DOWN, UI_MOD_SHIFT);
	h = ui_test_last(&run.fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, h != NULL))
	{
		/* The caret's row, from the anchor's at 1. */
		DD_EXPECT_EQ_U64(t, 2, (uint64_t)h->value);
	}
	(void)ui_test_key(&run.fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "B\r\nc", dd_string_make(run.fx->host.clipboard, run.fx->host.clipboard_len));
	(void)ui_test_key(&run.fx->window, UI_KEY_TAB, 0);
	(void)ui_test_key(&run.fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "b\r\nc", dd_string_make(run.fx->host.clipboard, run.fx->host.clipboard_len));
	diff_end(t, &run);
}

static void test_diff_pointer_opens_and_drags(dd_test* t)
{
	diff_view v;
	diff_run run;
	ld_rectf r;
	ld_pointf from;
	ld_pointf to;
	if (!diff_begin(t, &v, false, &run))
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_DIFF);
	/* Row 3 of the right side: "d", in the same hunk as "c". */
	(void)ui_test_click(&run.fx->window, r.x + r.width * 0.75f, r.y + v.diff.row_height * 3.5f);
	DD_EXPECT_EQ_U64(t, 3, v.diff.caret_row);
	DD_EXPECT_EQ_U64(t, 1, v.diff.side);
	DD_EXPECT_EQ_U64(t, 3, diff_last_item(&run.fx->heard, UI_EV_SELECT));
	(void)ui_test_double_click(&run.fx->window, r.x + r.width * 0.75f, r.y + v.diff.row_height * 3.5f);
	DD_EXPECT_EQ_U64(t, 4, diff_last_item(&run.fx->heard, UI_EV_OPEN));
	DD_EXPECT_EQ_I64(t, 1, diff_last_value(&run.fx->heard, UI_EV_OPEN));
	(void)ui_test_right_click(&run.fx->window, r.x + r.width * 0.25f, r.y + v.diff.row_height * 1.5f);
	DD_EXPECT_EQ_U64(t, 2, diff_last_item(&run.fx->heard, UI_EV_CONTEXT));
	/* The bar between the sides, at the middle, drags the split. */
	from.x = r.x + r.width * 0.5f;
	from.y = r.y + v.diff.row_height * 2.5f;
	const uint32_t idle = ui_test_pixel(&run.fx->window, 0, 320, 240);
	(void)ui_test_move(&run.fx->window, from.x, from.y);
	(void)ui_test_frame(&run.fx->window);
	DD_EXPECT(t, idle != ui_test_pixel(&run.fx->window, 0, 320, 240));
	(void)ui_test_move(&run.fx->window, from.x + 12.0f, from.y);
	(void)ui_test_frame(&run.fx->window);
	DD_EXPECT_EQ_U64(t, idle, ui_test_pixel(&run.fx->window, 0, 320, 240));
	to.x = r.x + r.width * 0.25f;
	to.y = from.y;
	(void)ui_test_drag(&run.fx->window, from, to, 4);
	DD_EXPECT_NEAR(t, 0.25, (double)v.diff.split, 0.02);
	diff_end(t, &run);
}

static void test_diff_minimap(dd_test* t)
{
	for (uint8_t mode = 0; mode < 2; ++mode)
	{
		diff_view v;
		diff_run run;
		if (!diff_begin(t, &v, mode != 0, &run)) return;
		v.diff.minimap = 1;
		ui_update(&v.view, ID_DIFF);
		(void)ui_test_frame(&run.fx->window);
		/* With every row visible, the replacement and unchanged rows still differ on the map. */
		DD_EXPECT(t, ui_test_pixel(&run.fx->window, 0, 620, 2) != ui_test_pixel(&run.fx->window, 0, 620, 0));
		ui_test_resize(&run.fx->window, (ld_size){640, (int32_t)(v.diff.row_height * 2.0f)}, 1.0f);
		(void)ui_test_frame(&run.fx->window);
		const ld_rectf r = ui_test_rect(&v.view, ID_DIFF);
		const ld_pointf bottom = {r.x + r.width - 20.0f, r.y + r.height - 1.0f};
		(void)ui_test_click(&run.fx->window, bottom.x, bottom.y);
		DD_EXPECT_NEAR(t, v.diff.scroll.content.height - (double)v.diff.scroll.viewport.height, v.diff.scroll.offset.y,
		               0.01);
		DD_EXPECT_EQ_U64(t, mode != 0 ? 5 : 4, diff_last_item(&run.fx->heard, UI_EV_VIEW));
		(void)ui_test_drag(&run.fx->window, bottom, (ld_pointf){r.x + 30.0f, r.y}, 4);
		DD_EXPECT_NEAR(t, 0.0, v.diff.scroll.offset.y, 0.01);
		DD_EXPECT_EQ_U64(t, 0, v.diff.caret_row);
		DD_EXPECT_EQ_U64(t, UINT64_MAX, diff_last_item(&run.fx->heard, UI_EV_SELECT));
		diff_end(t, &run);
	}
}

/* The map colours each side's text as the diff does: a comment opened on one line colours the next, and closes. */
static void test_diff_minimap_colors_syntax(dd_test* t)
{
#define WIDE_LINE                                                                                                      \
	"abcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdefghij"
	static const ui_hunk same[] = {
		{.left_first = 0, .left_count = 4, .right_first = 0, .right_count = 4, .kind = UI_HUNK_SAME}};
	for (uint8_t mode = 0; mode < 2; ++mode)
	{
		diff_view v;
		diff_run run;
		if (!diff_begin(t, &v, mode != 0, &run)) return;
		DD_EXPECT_OK(t, txt_buffer_set_text(run.left, dd_string_cstr("/*\n" WIDE_LINE "\n*/\n" WIDE_LINE)));
		DD_EXPECT_OK(t, txt_buffer_set_text(run.right, dd_string_cstr("/*\n" WIDE_LINE "\n*/\n" WIDE_LINE)));
		v.diff.minimap = 1;
		DD_EXPECT_OK(t, ui_bind_diff(&v.view, ID_DIFF,
		                             (ui_diff){.left = run.left,
		                                       .right = run.right,
		                                       .hunks = same,
		                                       .hunk_count = 1,
		                                       .language = (uint32_t)TXT_LANG_CPP,
		                                       .generation = 2}));
		(void)ui_test_frame(&run.fx->window);
		const uint32_t comment = ui_test_pixel(&run.fx->window, 0, 620, 2);
		const uint32_t name = ui_test_pixel(&run.fx->window, 0, 620, 6);
		const uint32_t empty = ui_test_pixel(&run.fx->window, 0, 620, 7);
		DD_EXPECT(t, comment != name && comment != empty && name != empty);
		diff_end(t, &run);
	}
#undef WIDE_LINE
}

/* The bar's thumb and track, and a selection dragged past the end, scroll as the wheel does: the view hears it. */
static void test_diff_pointer_scrolls_tell_the_view(dd_test* t)
{
	diff_view v;
	diff_run run;
	if (!diff_begin(t, &v, false, &run))
	{
		return;
	}
	ui_test_window* w = &run.fx->window;
	const ui_test_recorder* heard = &run.fx->heard;
	ui_test_resize(w, (ld_size){640, (int32_t)(v.diff.row_height * 2.0f)}, 1.0f);
	(void)ui_test_frame(w);
	const ld_rectf r = ui_test_rect(&v.view, ID_DIFF);
	const ld_pointf top = {r.x + r.width - 3.0f, r.y + 3.0f};
	const ld_pointf bottom = {top.x, r.y + r.height - 2.0f};
	const ld_pointf text = {r.x + r.width * 0.25f, top.y};
	(void)ui_test_drag(w, top, (ld_pointf){top.x, r.y + r.height * 4.0f}, 4);
	(void)ui_test_frame(w);
	DD_EXPECT(t, v.diff.first_row >= 2);
	DD_EXPECT_EQ_U64(t, (uint64_t)v.diff.first_row + 1, diff_last_item(heard, UI_EV_VIEW));

	(void)ui_test_drag(w, bottom, (ld_pointf){top.x, r.y - r.height * 4.0f}, 4);
	(void)ui_test_frame(w);
	DD_EXPECT_EQ_U64(t, 0, v.diff.first_row);
	DD_EXPECT_EQ_U64(t, 1, diff_last_item(heard, UI_EV_VIEW));
	(void)ui_test_click(w, bottom.x, bottom.y);
	(void)ui_test_frame(w);
	DD_EXPECT(t, v.diff.first_row != 0);
	DD_EXPECT_EQ_U64(t, (uint64_t)v.diff.first_row + 1, diff_last_item(heard, UI_EV_VIEW));

	(void)ui_test_drag(w, text, (ld_pointf){text.x, r.y - 20.0f}, 6);
	(void)ui_test_frame(w);
	DD_EXPECT_EQ_U64(t, 0, v.diff.first_row);
	DD_EXPECT_EQ_U64(t, 1, diff_last_item(heard, UI_EV_VIEW));
	diff_end(t, &run);
}

static void test_diff_by_the_agent(dd_test* t)
{
	static const ui_hunk gap[] = {
		{.left_first = 0, .left_count = 1, .right_first = 0, .right_count = 1, .kind = UI_HUNK_SAME},
		{.left_first = 2, .left_count = 1, .right_first = 1, .right_count = 1, .kind = UI_HUNK_CHANGED},
	};
	diff_view v;
	diff_run run;
	ui_action a;
	ui_diff diff;
	if (!diff_begin(t, &v, false, &run))
	{
		return;
	}
	a = diff_action(&v.view, (uint32_t)UI_DO_SELECT);
	a.key = 4;
	DD_EXPECT_OK(t, ui_window_act(run.fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 4, v.diff.caret_row);
	DD_EXPECT_EQ_U64(t, 4, diff_last_item(&run.fx->heard, UI_EV_SELECT));
	a.key = 9;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(run.fx->window.w, &a));
	a = diff_action(&v.view, (uint32_t)UI_DO_SCROLL);
	a.delta.y = 16.0f;
	DD_EXPECT_OK(t, ui_window_act(run.fx->window.w, &a));
	a = diff_action(&v.view, (uint32_t)UI_DO_SET_TEXT);
	a.text = dd_string_cstr("no");
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, ui_window_act(run.fx->window.w, &a));
	/* Hunks that leave a gap are refused. */
	memset(&diff, 0, sizeof diff);
	diff.left = run.left;
	diff.right = run.right;
	diff.hunks = gap;
	diff.hunk_count = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_diff(&v.view, ID_DIFF, diff));
	diff_end(t, &run);
}

static void test_diff_horizontal_bar_reserves_vertical_gutter(dd_test* t)
{
	diff_view v;
	diff_run run;
	if (!diff_begin(t, &v, false, &run))
	{
		return;
	}
	static const char left[] = "a\n0123456789012345678901234567890123456789012345678901234567890123456789\nc\nd";
	static const char right[] = "a\n9876543210987654321098765432109876543210987654321098765432109876543210\nc\nd\ne";
	DD_EXPECT_OK(t, txt_buffer_set_text(run.left, dd_string_cstr(left)));
	DD_EXPECT_OK(t, txt_buffer_set_text(run.right, dd_string_cstr(right)));
	const ui_diff diff = {.left = run.left,
	                      .right = run.right,
	                      .hunks = diff_hunks,
	                      .hunk_count = (uint32_t)(sizeof diff_hunks / sizeof diff_hunks[0]),
	                      .generation = 2};
	DD_EXPECT_OK(t, ui_bind_diff(&v.view, ID_DIFF, diff));
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	const int32_t width = 240;
	const int32_t bar = (int32_t)theme.metrics.scroll_bar;
	for (uint8_t mode = 0; mode < 2; ++mode)
	{
		v.diff.unified = mode;
		ui_update(&v.view, ID_DIFF);
		(void)ui_test_frame(&run.fx->window);
		const int32_t height = (int32_t)ceil(v.diff.scroll.content.height);

		ui_test_resize(&run.fx->window, (ld_size){width, height + bar}, 1.0f);
		(void)ui_test_frame(&run.fx->window);
		DD_EXPECT(t, v.diff.scroll.content.width > (double)v.diff.scroll.viewport.width);
		DD_EXPECT(t, v.diff.scroll.content.height <= (double)v.diff.scroll.viewport.height);
		const float full = v.diff.scroll.viewport.width;
		const diff_node before = diff_find(run.fx, &v.view, UI_ROLE_LIST_ITEM, "changed -2,1 +2,1");
		DD_EXPECT(t, before.found);
		DD_EXPECT_EQ_I64(t, width, before.node.width);

		/* Only the horizontal bar makes the rows too tall. The hit/snapshot width and text both lose the gutter. */
		ui_test_resize(&run.fx->window, (ld_size){width, height}, 1.0f);
		(void)ui_test_frame(&run.fx->window);
		DD_EXPECT(t, v.diff.scroll.content.height <= (double)height);
		DD_EXPECT(t, v.diff.scroll.content.height > (double)v.diff.scroll.viewport.height);
		DD_EXPECT(t, v.diff.scroll.viewport.width < full);
		const diff_node after = diff_find(run.fx, &v.view, UI_ROLE_LIST_ITEM, "changed -2,1 +2,1");
		DD_EXPECT(t, after.found);
		DD_EXPECT_EQ_I64(t, width - bar, after.node.width);
	}
	diff_end(t, &run);
}

static void test_diff_golden(dd_test* t)
{
	diff_view v;
	diff_run run;
	if (!diff_begin(t, &v, false, &run))
	{
		return;
	}
	(void)ui_test_golden(t, "documents_diff_split", ui_test_pixels(&run.fx->window, 0));
	v.diff.unified = 1;
	ui_update(&v.view, ID_DIFF);
	(void)ui_test_frame(&run.fx->window);
	(void)ui_test_golden(t, "documents_diff_unified", ui_test_pixels(&run.fx->window, 0));
	diff_end(t, &run);
}

static const dd_test_case diff_cases[] = {
	{"diff_rows_and_hunks", test_diff_rows_and_hunks},
	{"diff_steps_between_changes", test_diff_steps_between_changes},
	{"diff_unified", test_diff_unified},
	{"diff_selects_and_copies_a_side", test_diff_selects_and_copies_a_side},
	{"diff_pointer_opens_and_drags", test_diff_pointer_opens_and_drags},
	{"diff_minimap", test_diff_minimap},
	{"diff_minimap_colors_syntax", test_diff_minimap_colors_syntax},
	{"diff_pointer_scrolls_tell_the_view", test_diff_pointer_scrolls_tell_the_view},
	{"diff_by_the_agent", test_diff_by_the_agent},
	{"diff_horizontal_bar_reserves_vertical_gutter", test_diff_horizontal_bar_reserves_vertical_gutter},
	{"diff_golden", test_diff_golden},
};

const dd_test_suite ui_documents_diff_suite = {"documents_diff", diff_cases, sizeof diff_cases / sizeof diff_cases[0]};
