// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 3's suites - the documents - gathered for ui's test program, and two of them here: Markdown, its
// blocks laid out, its links followed by the pointer and the agent, its text selected and copied, its bound text and
// its snapshot; and the text area, typed line by line, undone, copied and pasted, composed by the IME, committed as
// the keyboard leaves it, and set by the agent. The code view's suite is in documents_code_tests.c, the diff's in
// documents_diff_tests.c, the hex view's and the character cells' in documents_bytes_tests.c.

#include "ui_tests.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern const dd_test_suite ui_documents_code_suite;
extern const dd_test_suite ui_documents_diff_suite;
extern const dd_test_suite ui_documents_hex_suite;

/* ---- Helpers -------------------------------------------------------------------------------------------------- */

enum
{
	ID_MD = 1,
	ID_TA,
	ID_TA2
};

/* A node of the snapshot, copied with its strings, so the snapshot can be given back at once. */
typedef struct doc_node
{
	bool found;
	ui_snapshot_node node;
	char name[128];
	char text[1024];
} doc_node;

/* The node of control id of view - or, given a name, the first node of role so named. */
static doc_node doc_find(ui_test_fixture* fx, const ui_view* view, uint32_t id, uint32_t role, const char* name)
{
	doc_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	const ui_snapshot_node* n;
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	n = name != NULL ? ui_test_node(s, role, name) : ui_test_node_of(s, view->index, id);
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

static ui_action doc_action(const ui_view* view, uint32_t kind, uint32_t id)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_TEST;
	a.view = view->index;
	a.id = id;
	return a;
}

static ui_test_fixture* doc_begin(dd_test* t, ui_view* view)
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

static dd_string doc_clipboard(const ui_test_fixture* fx)
{
	return dd_string_make(fx->host.clipboard, fx->host.clipboard_len);
}

static void doc_set_clipboard(ui_test_fixture* fx, const char* text)
{
	const size_t n = strlen(text);
	memcpy(fx->host.clipboard, text, n);
	fx->host.clipboard_len = n;
	fx->host.clipboard_has = true;
}

static dd_string doc_last_text(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->text : dd_string_cstr("(none heard)");
}

static uint64_t doc_last_item(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->item : UINT64_MAX;
}

static bool doc_compose(ui_test_fixture* fx, const char* text, int64_t caret)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_COMPOSE;
	in.via = (uint16_t)UI_VIA_KEY;
	in.text = dd_string_cstr(text);
	in.value = caret;
	return ui_test_input(&fx->window, &in);
}

/* ---- Markdown ------------------------------------------------------------------------------------------------- */

typedef struct md_view
{
	ui_view view;
	ui_markdown_state md;
	char source[512];
} md_view;

static const ui_def md_defs[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_MARKDOWN,
     .id = ID_MD,
     .state = offsetof(md_view, md),
     .flags = UI_FOCUSABLE,
     .buffer = offsetof(md_view, source),
     .capacity = sizeof(((md_view*)0)->source)},
};

static void md_init(md_view* v, const char* source)
{
	memset(v, 0, sizeof *v);
	v->view.def = md_defs;
	v->view.count = (uint32_t)(sizeof md_defs / sizeof md_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("markdown");
	(void)snprintf(v->source, sizeof v->source, "%s", source);
}

static void test_markdown_lays_out_blocks(dd_test* t)
{
	static const char blocks[] = "# Heading\n\nA paragraph.\n\n- one\n- two\n\n> quoted\n\n```\nint x = 1;\n```\n\n"
								 "---\n\n| a | b |\n|---|---|\n| 1 | 2 |";
	md_view v;
	ui_test_fixture* fx;
	ld_rectf one;
	ld_rectf many;
	uint64_t plain;
	md_init(&v, "Just a line");
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	one = ui_test_rect(&v.view, ID_MD);
	DD_EXPECT_NEAR(t, 640.0, (double)one.width, 0.5);
	DD_EXPECT(t, one.height >= 16.0f && one.height < 48.0f);
	plain = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	(void)snprintf(v.source, sizeof v.source, "%s", blocks);
	ui_update(&v.view, ID_MD);
	(void)ui_test_frame(&fx->window);
	many = ui_test_rect(&v.view, ID_MD);
	/* A heading, a paragraph, two items, a quote, a fenced line, a rule and a table's two rows, each a line or more. */
	DD_EXPECT(t, many.height > one.height + 28.0f + 16.0f * 6.0f);
	DD_EXPECT(t, plain != ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	ui_test_end(fx);
}

static void test_markdown_follows_links(dd_test* t)
{
	md_view v;
	ui_test_fixture* fx;
	doc_node link;
	ui_action a;
	md_init(&v, "See [the docs](https://example.com/docs) now");
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	link = doc_find(fx, &v.view, 0, (uint32_t)UI_ROLE_LINK, "the docs");
	if (DD_EXPECT(t, link.found))
	{
		const float y = (float)link.node.y + (float)link.node.height * 0.5f;
		DD_EXPECT_STR(t, "https://example.com/docs", dd_string_cstr(link.text));
		DD_EXPECT_EQ_U64(t, 1, link.node.key);
		/* "See " is four glyphs of 8 pixels: the link's text begins at 32. */
		(void)ui_test_click(&fx->window, (float)link.node.x + 44.0f, y);
		DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_LINK));
		DD_EXPECT_EQ_U64(t, 1, doc_last_item(&fx->heard, UI_EV_LINK));
		DD_EXPECT_STR(t, "https://example.com/docs", doc_last_text(&fx->heard, UI_EV_LINK));
		/* A press on the words before it follows nothing. */
		(void)ui_test_click(&fx->window, (float)link.node.x + 4.0f, y);
		DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_LINK));
	}
	a = doc_action(&v.view, (uint32_t)UI_DO_PRESS, ID_MD);
	a.key = 1;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_LINK));
	{
		const ui_test_heard* h = ui_test_last(&fx->heard, UI_EV_LINK);
		if (DD_EXPECT(t, h != NULL))
		{
			DD_EXPECT_EQ_U64(t, UI_VIA_TEST, h->via);
		}
	}
	a.key = 2;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

/* The first click follows the link; the second selects the word under it, and does not follow it again. */
static void test_markdown_double_click_follows_once(dd_test* t)
{
	md_view v;
	ui_test_fixture* fx;
	doc_node link;
	md_init(&v, "See [the docs](https://example.com/docs) now");
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	link = doc_find(fx, &v.view, 0, (uint32_t)UI_ROLE_LINK, "the docs");
	if (DD_EXPECT(t, link.found))
	{
		(void)ui_test_double_click(&fx->window, (float)link.node.x + 44.0f,
		                           (float)link.node.y + (float)link.node.height * 0.5f);
		DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_LINK));
		(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
		DD_EXPECT_STR(t, "the", doc_clipboard(fx));
	}
	ui_test_end(fx);
}

static void test_markdown_link_tooltip(dd_test* t)
{
	md_view v;
	ui_test_fixture* fx;
	doc_node link;
	md_init(&v, "See [the docs](https://example.com/docs) now");
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	fx->heard.tooltip = dd_string_cstr("https://example.com/docs");
	link = doc_find(fx, &v.view, 0, (uint32_t)UI_ROLE_LINK, "the docs");
	if (DD_EXPECT(t, link.found))
	{
		/* Resting on a link asks for its tooltip by the link's number. */
		(void)ui_test_move(&fx->window, (float)link.node.x + 44.0f,
		                   (float)link.node.y + (float)link.node.height * 0.5f);
		ui_test_advance(&fx->window, 1.0);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_TOOLTIP) >= 1);
		DD_EXPECT_EQ_U64(t, 1, doc_last_item(&fx->heard, UI_Q_TOOLTIP));
	}
	ui_test_end(fx);
}

static void test_markdown_selects_and_copies(dd_test* t)
{
	md_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	ld_pointf from;
	ld_pointf to;
	md_init(&v, "Hello world");
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_MD);
	from.x = r.x + 1.0f;
	from.y = r.y + r.height * 0.5f;
	to.x = r.x + 5.0f * 8.0f + 1.0f;
	to.y = from.y;
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT_EQ_U64(t, 0, v.md.anchor);
	DD_EXPECT_EQ_U64(t, 5, v.md.caret);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "Hello", doc_clipboard(fx));
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "Hello world", doc_clipboard(fx));
	ui_test_end(fx);
}

static void test_markdown_bound_text_and_snapshot(dd_test* t)
{
	static const char bound[] = "## Bound\n\nFrom the application.";
	md_view v;
	ui_test_fixture* fx;
	doc_node n;
	md_init(&v, "Its own text");
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = doc_find(fx, &v.view, ID_MD, 0, NULL);
	if (DD_EXPECT(t, n.found))
	{
		DD_EXPECT_STR(t, "Its own text", dd_string_cstr(n.text));
		DD_EXPECT_EQ_U64(t, UI_ROLE_DOCUMENT, n.node.role);
		DD_EXPECT(t, (n.node.state & UI_STATE_READ_ONLY) != 0);
	}
	DD_EXPECT_OK(t, ui_bind_text(&v.view, ID_MD, dd_string_cstr(bound), 1));
	(void)ui_test_frame(&fx->window);
	n = doc_find(fx, &v.view, ID_MD, 0, NULL);
	DD_EXPECT_STR(t, bound, dd_string_cstr(n.text));
	ui_unbind(&v.view, ID_MD);
	(void)ui_test_frame(&fx->window);
	n = doc_find(fx, &v.view, ID_MD, 0, NULL);
	DD_EXPECT_STR(t, "Its own text", dd_string_cstr(n.text));
	ui_test_end(fx);
}

static void test_markdown_golden(dd_test* t)
{
	md_view v;
	ui_test_fixture* fx;
	md_init(&v, "# Title\n\nSome **bold**, *italic* and `code` with [a link](https://example.com).\n\n- one\n- two\n\n"
	            "```\nint x = 1;\n```\n\n| a | b |\n|---|---|\n| 1 | 2 |");
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_golden(t, "documents_markdown", ui_test_pixels(&fx->window, 0));
	ui_test_end(fx);
}

static const dd_test_case markdown_cases[] = {
	{"markdown_lays_out_blocks", test_markdown_lays_out_blocks},
	{"markdown_follows_links", test_markdown_follows_links},
	{"markdown_double_click_follows_once", test_markdown_double_click_follows_once},
	{"markdown_link_tooltip", test_markdown_link_tooltip},
	{"markdown_selects_and_copies", test_markdown_selects_and_copies},
	{"markdown_bound_text_and_snapshot", test_markdown_bound_text_and_snapshot},
	{"markdown_golden", test_markdown_golden},
};

static const dd_test_suite markdown_suite = {"documents_markdown", markdown_cases,
                                             sizeof markdown_cases / sizeof markdown_cases[0]};

/* ---- The text area -------------------------------------------------------------------------------------------- */

typedef struct ta_view
{
	ui_view view;
	ui_edit_state ta;
	ui_edit_state ta2;
	char text[1024];
	char text2[64];
	uint8_t undo[1024];
} ta_view;

static const ui_def ta_defs[] = {
	{.kind = UI_COLUMN, .children = 2, .gap = 8},
	{.kind = UI_EDIT,
     .id = ID_TA,
     .style = UI_EDIT_MULTILINE,
     .state = offsetof(ta_view, ta),
     .height = 120,
     .buffer = offsetof(ta_view, text),
     .capacity = sizeof(((ta_view*)0)->text),
     .extra = offsetof(ta_view, undo),
     .extra_capacity = sizeof(((ta_view*)0)->undo),
     .text = DD_STR("Notes")},
	{.kind = UI_EDIT,
     .id = ID_TA2,
     .style = UI_EDIT_MULTILINE,
     .state = offsetof(ta_view, ta2),
     .buffer = offsetof(ta_view, text2),
     .capacity = sizeof(((ta_view*)0)->text2)},
};

static void ta_init(ta_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = ta_defs;
	v->view.count = (uint32_t)(sizeof ta_defs / sizeof ta_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("text area");
}

static void test_text_area_types_lines_and_commits(dd_test* t)
{
	ta_view v;
	ui_test_fixture* fx;
	ta_init(&v);
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_TA));
	(void)ui_test_type(&fx->window, "one");
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	(void)ui_test_type(&fx->window, "two");
	DD_EXPECT_STR(t, "one\ntwo", dd_string_cstr(v.text));
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_CHANGE) >= 3);
	DD_EXPECT_STR(t, "one\ntwo", doc_last_text(&fx->heard, UI_EV_CHANGE));
	/* Enter alone made a line; Ctrl+Enter commits. */
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMIT));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT_STR(t, "one\ntwo", doc_last_text(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT_STR(t, "one\ntwo", dd_string_cstr(v.text));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CANCEL));
	ui_test_end(fx);
}

static void test_text_area_undo_and_redo(dd_test* t)
{
	ta_view v;
	ui_test_fixture* fx;
	ta_init(&v);
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_TA));
	(void)ui_test_type(&fx->window, "abc");
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	(void)ui_test_type(&fx->window, "def");
	(void)ui_test_key(&fx->window, 'Z', UI_MOD_CTRL);
	DD_EXPECT(t, strcmp(v.text, "abc\ndef") != 0);
	(void)ui_test_key(&fx->window, 'Y', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "abc\ndef", dd_string_cstr(v.text));
	DD_EXPECT_STR(t, "abc\ndef", doc_last_text(&fx->heard, UI_EV_CHANGE));
	ui_test_end(fx);
}

static void test_text_area_clipboard(dd_test* t)
{
	ta_view v;
	ui_test_fixture* fx;
	ta_init(&v);
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_TA));
	(void)ui_test_type(&fx->window, "hello");
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "hello", doc_clipboard(fx));
	doc_set_clipboard(fx, "two\nlines");
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'V', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "two\nlines", dd_string_cstr(v.text));
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'X', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "", dd_string_cstr(v.text));
	DD_EXPECT_STR(t, "two\nlines", doc_clipboard(fx));
	ui_test_end(fx);
}

static void test_text_area_ime_composition(dd_test* t)
{
	ta_view v;
	ui_test_fixture* fx;
	ta_init(&v);
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_TA));
	(void)ui_test_type(&fx->window, "a ");
	(void)doc_compose(fx, "ni", 2);
	DD_EXPECT_EQ_U64(t, 2, v.ta.line.compose_len);
	(void)ui_test_type(&fx->window, "\xE4\xBD\xA0");
	(void)doc_compose(fx, "", 0);
	DD_EXPECT_STR(t, "a \xE4\xBD\xA0", dd_string_cstr(v.text));
	DD_EXPECT_EQ_U64(t, 0, v.ta.line.compose_len);
	ui_test_end(fx);
}

static void test_text_area_commits_as_the_keyboard_leaves(dd_test* t)
{
	ta_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	ta_init(&v);
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_TA));
	(void)ui_test_type(&fx->window, "draft");
	DD_EXPECT(t, ui_focus(&v.view, ID_TA2));
	h = ui_test_last(&fx->heard, UI_EV_COMMIT);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_TA, h->id);
		DD_EXPECT_STR(t, "draft", h->text);
	}
	/* Left unchanged, it commits nothing. */
	DD_EXPECT(t, ui_focus(&v.view, ID_TA));
	DD_EXPECT(t, ui_focus(&v.view, ID_TA2));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

static void test_text_area_by_the_agent(dd_test* t)
{
	ta_view v;
	ui_test_fixture* fx;
	ui_action a;
	doc_node n;
	char lines[512];
	size_t used = 0;
	uint32_t i;
	ta_init(&v);
	fx = doc_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = doc_action(&v.view, (uint32_t)UI_DO_SET_TEXT, ID_TA);
	a.text = dd_string_cstr("set by\nthe agent");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_STR(t, "set by\nthe agent", dd_string_cstr(v.text));
	DD_EXPECT_STR(t, "set by\nthe agent", doc_last_text(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_STR(t, "set by\nthe agent", doc_last_text(&fx->heard, UI_EV_COMMIT));
	n = doc_find(fx, &v.view, ID_TA, 0, NULL);
	if (DD_EXPECT(t, n.found))
	{
		DD_EXPECT_EQ_U64(t, UI_ROLE_EDIT, n.node.role);
		DD_EXPECT_STR(t, "set by\nthe agent", dd_string_cstr(n.text));
		DD_EXPECT(t, (n.node.state & UI_STATE_MULTILINE) != 0);
		DD_EXPECT(t, (n.node.actions & UI_CAN_SET_TEXT) != 0);
	}
	/* Forty lines in a 120-dip area scroll. */
	for (i = 0; i < 40 && used + 4 < sizeof lines; ++i)
	{
		const int w = snprintf(lines + used, sizeof lines - used, "%" PRIu32 "\n", i);
		used += w > 0 ? (size_t)w : 0;
	}
	a.text = dd_string_make((const uint8_t*)lines, used);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	n = doc_find(fx, &v.view, ID_TA, 0, NULL);
	DD_EXPECT(t, (n.node.state & UI_STATE_SCROLLABLE) != 0);
	a = doc_action(&v.view, (uint32_t)UI_DO_SCROLL, ID_TA);
	a.delta.y = 100.0f;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_NEAR(t, 100.0, (double)v.ta.scroll.offset.y, 0.5);
	/* Read-only, it refuses. */
	v.ta.control.flags |= UI_READ_ONLY;
	ui_update(&v.view, ID_TA);
	a = doc_action(&v.view, (uint32_t)UI_DO_SET_TEXT, ID_TA);
	a.text = dd_string_cstr("no");
	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

static const dd_test_case text_area_cases[] = {
	{"text_area_types_lines_and_commits", test_text_area_types_lines_and_commits},
	{"text_area_undo_and_redo", test_text_area_undo_and_redo},
	{"text_area_clipboard", test_text_area_clipboard},
	{"text_area_ime_composition", test_text_area_ime_composition},
	{"text_area_commits_as_the_keyboard_leaves", test_text_area_commits_as_the_keyboard_leaves},
	{"text_area_by_the_agent", test_text_area_by_the_agent},
};

static const dd_test_suite text_area_suite = {"documents_text_area", text_area_cases,
                                              sizeof text_area_cases / sizeof text_area_cases[0]};

/* ---- The family ----------------------------------------------------------------------------------------------- */

const dd_test_suite* const* ui_family_documents_suites(size_t* count)
{
	static const dd_test_suite* const suites[] = {
		&markdown_suite, &text_area_suite, &ui_documents_code_suite, &ui_documents_diff_suite, &ui_documents_hex_suite,
	};
	*count = sizeof suites / sizeof suites[0];
	return suites;
}
