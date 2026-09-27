// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 1's entry suite: the edit - typing, undo, the clipboard, the IME, validation, completion, its search
// and password styles, its commit as the keyboard leaves it - the number, typed, spun and held, the dropdown, from its
// rows and from records, by the pointer, keys and type-ahead, and the colour and its picker; each by the agent too.

#include "ui_tests.h"

#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_plain_entry_suite;

/* ---- Helpers -------------------------------------------------------------------------------------------------- */

typedef struct entry_node
{
	bool found;
	ui_snapshot_node node;
	char name[128];
	char text[256];
	char hint[128];
} entry_node;

static void entry_keep(const ui_snapshot* s, dd_ref ref, dd_slice_u8 out)
{
	dd_string text = ui_snapshot_string(s, ref);
	size_t n = text.len < out.len - 1 ? text.len : out.len - 1;
	if (n != 0)
	{
		memcpy(out.p, text.p, n);
	}
	out.p[n] = 0;
}

static entry_node entry_find(ui_test_fixture* fx, const ui_view* view, uint32_t id, uint32_t role, const char* name)
{
	entry_node out;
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
		entry_keep(s, n->name, dd_slice_of(out.name, sizeof out.name));
		entry_keep(s, n->text, dd_slice_of(out.text, sizeof out.text));
		entry_keep(s, n->hint, dd_slice_of(out.hint, sizeof out.hint));
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

static bool entry_click_node(ui_test_fixture* fx, const entry_node* n)
{
	if (!n->found)
	{
		return false;
	}
	return ui_test_click_on(&fx->window, n->node.surface, (float)n->node.x + (float)n->node.width * 0.5f,
	                        (float)n->node.y + (float)n->node.height * 0.5f);
}

static const ui_test_popup* entry_popup(const ui_test_fixture* fx, uint32_t kind)
{
	for (size_t i = 0; i < UI_TEST_POPUPS; ++i)
	{
		if (fx->host.popups[i].open && fx->host.popups[i].kind == kind)
		{
			return &fx->host.popups[i];
		}
	}
	return NULL;
}

/* A press at (x0, y0) of a surface - a popup's pixels - moves to (x1, y1) in steps, and a release there. */
static void entry_drag_on(ui_test_fixture* fx, uint32_t surface, float x0, float y0, float x1, float y1, uint32_t steps)
{
	ui_input in;
	memset(&in, 0, sizeof in);
	in.via = UI_VIA_POINTER;
	in.surface = surface;
	in.button = UI_POINTER_LEFT;
	in.clicks = 1;
	in.at.x = x0;
	in.at.y = y0;
	in.kind = UI_IN_POINTER_MOVE;
	(void)ui_test_input(&fx->window, &in);
	in.kind = UI_IN_POINTER_DOWN;
	(void)ui_test_input(&fx->window, &in);
	for (uint32_t k = 1; k <= steps; ++k)
	{
		float f = (float)k / (float)steps;
		in.kind = UI_IN_POINTER_MOVE;
		in.at.x = x0 + (x1 - x0) * f;
		in.at.y = y0 + (y1 - y0) * f;
		(void)ui_test_input(&fx->window, &in);
	}
	in.kind = UI_IN_POINTER_UP;
	(void)ui_test_input(&fx->window, &in);
}

static ui_action entry_action(const ui_view* view, uint32_t kind, uint32_t id)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_TEST;
	a.view = view->index;
	a.id = id;
	return a;
}

static dd_string entry_last_text(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->text : dd_string_cstr("(none heard)");
}

static double entry_last_number(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->number : -1.0e300;
}

static int64_t entry_last_value(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->value : INT64_MIN;
}

static void entry_clipboard(ui_test_fixture* fx, const char* text)
{
	size_t n = strlen(text);
	memcpy(fx->host.clipboard, text, n);
	fx->host.clipboard_len = n;
	fx->host.clipboard_has = true;
}

/* ---- The view ------------------------------------------------------------------------------------------------- */

enum
{
	ID_NAME = 1,
	ID_SEARCH,
	ID_PATH,
	ID_PASSWORD,
	ID_REQUIRED,
	ID_NUMBER,
	ID_DROPDOWN,
	ID_APPLE,
	ID_BANANA,
	ID_CHERRY,
	ID_FRUIT,
	ID_COLOR
};

typedef struct entry_view
{
	ui_view view;
	ui_edit_state name;
	ui_edit_state search;
	ui_edit_state path;
	ui_edit_state password;
	ui_edit_state required;
	ui_number_state number;
	ui_dropdown_state dropdown;
	ui_dropdown_state fruit;
	ui_color_state color;
	char name_text[64];
	char search_text[64];
	char path_text[128];
	char password_text[32];
	char required_text[32];
	uint8_t name_undo[512];
} entry_view;

static const ui_def entry_defs[] = {
	{.kind = UI_COLUMN, .children = 9, .pad = 8, .gap = 6},
	{.kind = UI_EDIT,
     .id = ID_NAME,
     .state = offsetof(entry_view, name),
     .align = UI_ALIGN_START,
     .width = 240,
     .buffer = offsetof(entry_view, name_text),
     .capacity = sizeof(((entry_view*)0)->name_text),
     .extra = offsetof(entry_view, name_undo),
     .extra_capacity = sizeof(((entry_view*)0)->name_undo),
     .text = DD_STR("Name")},
	{.kind = UI_EDIT,
     .id = ID_SEARCH,
     .state = offsetof(entry_view, search),
     .align = UI_ALIGN_START,
     .width = 240,
     .style = UI_EDIT_SEARCH,
     .buffer = offsetof(entry_view, search_text),
     .capacity = sizeof(((entry_view*)0)->search_text),
     .text = DD_STR("Search")},
	{.kind = UI_EDIT,
     .id = ID_PATH,
     .state = offsetof(entry_view, path),
     .align = UI_ALIGN_START,
     .width = 240,
     .style = UI_EDIT_PATH,
     .buffer = offsetof(entry_view, path_text),
     .capacity = sizeof(((entry_view*)0)->path_text),
     .text = DD_STR("Folder")},
	{.kind = UI_EDIT,
     .id = ID_PASSWORD,
     .state = offsetof(entry_view, password),
     .align = UI_ALIGN_START,
     .width = 240,
     .flags = UI_PASSWORD,
     .buffer = offsetof(entry_view, password_text),
     .capacity = sizeof(((entry_view*)0)->password_text),
     .text = DD_STR("Password")},
	{.kind = UI_EDIT,
     .id = ID_REQUIRED,
     .state = offsetof(entry_view, required),
     .align = UI_ALIGN_START,
     .width = 240,
     .flags = UI_REQUIRED,
     .buffer = offsetof(entry_view, required_text),
     .capacity = sizeof(((entry_view*)0)->required_text),
     .text = DD_STR("Required")},
	{.kind = UI_NUMBER,
     .id = ID_NUMBER,
     .state = offsetof(entry_view, number),
     .align = UI_ALIGN_START,
     .width = 120,
     .min = 0.0,
     .max = 100.0,
     .step = 1.0,
     .text = DD_STR("Count")},
	{.kind = UI_DROPDOWN,
     .id = ID_DROPDOWN,
     .children = 3,
     .state = offsetof(entry_view, dropdown),
     .align = UI_ALIGN_START,
     .text = DD_STR("Fruit")},
	{.kind = UI_LABEL, .id = ID_APPLE, .text = DD_STR("Apple")},
	{.kind = UI_LABEL, .id = ID_BANANA, .text = DD_STR("Banana"), .flags = UI_DISABLED},
	{.kind = UI_LABEL, .id = ID_CHERRY, .text = DD_STR("Cherry")},
	{.kind = UI_DROPDOWN,
     .id = ID_FRUIT,
     .state = offsetof(entry_view, fruit),
     .align = UI_ALIGN_START,
     .text = DD_STR("Bound fruit")},
	{.kind = UI_COLOR,
     .id = ID_COLOR,
     .state = offsetof(entry_view, color),
     .align = UI_ALIGN_START,
     .text = DD_STR("Colour")},
};

static void entry_init(entry_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = entry_defs;
	v->view.count = (uint32_t)(sizeof entry_defs / sizeof entry_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("entry");
	v->dropdown.value = ID_APPLE;
	v->color.value = 0xFF0000FFu;
}

static ui_test_fixture* entry_begin(dd_test* t, ui_view* view)
{
	ld_size size = {640, 800};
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

static dd_string entry_buffer(const char* text)
{
	return dd_string_cstr(text);
}

/* ---- Edits ---------------------------------------------------------------------------------------------------- */

static void test_edit_types_and_commits(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_type(&fx->window, "abc");
	DD_EXPECT_STR(t, "abc", entry_buffer(v.name_text));
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_CHANGE) >= 1);
	DD_EXPECT_STR(t, "abc", entry_last_text(&fx->heard, UI_EV_CHANGE));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT_STR(t, "abc", entry_last_text(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

static void test_edit_undo_and_redo(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_type(&fx->window, "abc");
	(void)ui_test_key(&fx->window, 'Z', UI_MOD_CTRL);
	DD_EXPECT(t, strcmp(v.name_text, "abc") != 0);
	(void)ui_test_key(&fx->window, 'Y', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "abc", entry_buffer(v.name_text));
	DD_EXPECT_STR(t, "abc", entry_last_text(&fx->heard, UI_EV_CHANGE));
	ui_test_end(fx);
}

static void test_edit_clipboard(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_type(&fx->window, "hello");
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "hello", dd_string_make(fx->host.clipboard, fx->host.clipboard_len));
	entry_clipboard(fx, "world");
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'V', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "world", entry_buffer(v.name_text));
	DD_EXPECT_STR(t, "world", entry_last_text(&fx->heard, UI_EV_CHANGE));
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'X', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "", entry_buffer(v.name_text));
	DD_EXPECT_STR(t, "world", dd_string_make(fx->host.clipboard, fx->host.clipboard_len));
	ui_test_end(fx);
}

static void test_edit_ime_composition(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ui_input in;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	memset(&in, 0, sizeof in);
	in.kind = UI_IN_COMPOSE;
	in.via = UI_VIA_KEY;
	in.text = dd_string_cstr("ni");
	in.value = 2;
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_EQ_U64(t, 2, v.name.line.compose_len);
	in.kind = UI_IN_TEXT;
	in.text = dd_string_cstr("\xE4\xBD\xA0");
	in.value = 0;
	(void)ui_test_input(&fx->window, &in);
	in.kind = UI_IN_COMPOSE;
	in.text = dd_string_make(NULL, 0);
	(void)ui_test_input(&fx->window, &in);
	DD_EXPECT_STR(t, "\xE4\xBD\xA0", entry_buffer(v.name_text));
	DD_EXPECT_EQ_U64(t, 0, v.name.line.compose_len);
	ui_test_end(fx);
}

/* The keyboard coming to an edit turns the input method on at its caret, before any key, so that the first key typed
   may compose; the keyboard going to a control that takes no text turns it off. */
static void test_edit_ime_on_focus(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	fx->host.ime_on = false;
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	DD_EXPECT(t, fx->host.ime_on);
	r = ui_test_rect(&v.view, ID_NAME);
	DD_EXPECT(t, (float)fx->host.ime.left >= r.x && (float)fx->host.ime.right <= r.x + r.width);
	DD_EXPECT(t, (float)fx->host.ime.top >= r.y && (float)fx->host.ime.bottom <= r.y + r.height);
	DD_EXPECT(t, ui_focus(&v.view, ID_DROPDOWN));
	DD_EXPECT(t, !fx->host.ime_on);
	DD_EXPECT(t, ui_focus(&v.view, ID_NUMBER));
	DD_EXPECT(t, fx->host.ime_on);
	ui_test_end(fx);
}

static void test_edit_validation(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_node n;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_type(&fx->window, "bad");
	fx->heard.refuse_text = true;
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT(t, (v.name.control.live & UI_INVALID) != 0);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_VALIDATE) >= 1);
	n = entry_find(fx, &v.view, ID_NAME, 0, NULL);
	DD_EXPECT(t, (n.node.state & UI_STATE_INVALID) != 0);
	DD_EXPECT_STR(t, "refused", dd_string_cstr(n.hint));
	fx->heard.refuse_text = false;
	(void)ui_test_type(&fx->window, "x");
	DD_EXPECT(t, (v.name.control.live & UI_INVALID) == 0);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_STR(t, "badx", entry_last_text(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

static void test_edit_required(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_node n;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_REQUIRED));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT(t, (v.required.control.live & UI_INVALID) != 0);
	n = entry_find(fx, &v.view, ID_REQUIRED, 0, NULL);
	DD_EXPECT(t, (n.node.state & (UI_STATE_REQUIRED | UI_STATE_INVALID)) == (UI_STATE_REQUIRED | UI_STATE_INVALID));
	(void)ui_test_type(&fx->window, "a");
	DD_EXPECT(t, (v.required.control.live & UI_INVALID) == 0);
	ui_test_end(fx);
}

static void test_edit_escape_and_focus(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CANCEL));
	(void)ui_test_type(&fx->window, "abc");
	/* The keyboard leaving an edit it changed commits it. */
	DD_EXPECT(t, ui_focus(&v.view, ID_SEARCH));
	h = ui_test_last(&fx->heard, UI_EV_COMMIT);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_NAME, h->id);
		DD_EXPECT_STR(t, "abc", h->text);
	}
	/* Left unchanged, it commits nothing. */
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	DD_EXPECT(t, ui_focus(&v.view, ID_SEARCH));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	/* Changed and then cancelled, it commits nothing when the keyboard leaves. */
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_type(&fx->window, "d");
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_CANCEL));
	DD_EXPECT(t, ui_focus(&v.view, ID_SEARCH));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

static const ui_choice entry_completions[] = {
	{.text = DD_STR("alpha"), .detail = DD_STR("folder")},
	{.text = DD_STR("alpine"), .detail = DD_STR("folder")},
};

static const ui_choice entry_whole_completions[] = {
	{.text = DD_STR("alpha.txt"), .detail = DD_STR("file"), .flags = UI_CHOICE_WHOLE},
};

static void test_edit_completes_a_path(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	fx->heard.choices = entry_completions;
	fx->heard.choice_count = 2;
	DD_EXPECT(t, ui_focus(&v.view, ID_PATH));
	(void)ui_test_type(&fx->window, "al");
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_COMPLETIONS) >= 1);
	DD_EXPECT_STR(t, "al", entry_last_text(&fx->heard, UI_Q_COMPLETIONS));
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, 1, v.path.completion);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_STR(t, "alpha", entry_buffer(v.path_text));
	DD_EXPECT_STR(t, "alpha", entry_last_text(&fx->heard, UI_EV_CHANGE));
	/* A folder completes on; a whole completion commits. */
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMIT));
	fx->heard.choices = entry_whole_completions;
	fx->heard.choice_count = 1;
	(void)ui_test_type(&fx->window, ".");
	(void)ui_test_frame(&fx->window);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_STR(t, "alpha.txt", entry_last_text(&fx->heard, UI_EV_COMMIT));
	fx->heard.choices = entry_completions;
	/* With nothing to complete to, the list closes. */
	fx->heard.choice_count = 0;
	(void)ui_test_type(&fx->window, "z");
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) == NULL);
	ui_test_end(fx);
}

/* The presses of keys the view heard: each key it is given is heard pressed and released. */
static uint64_t entry_key_presses(const ui_test_recorder* r)
{
	uint64_t n = 0;
	for (uint32_t i = 0; i < r->count; ++i)
	{
		if (r->heard[i].type == (uint16_t)UI_EV_KEY &&
		    ((uint64_t)r->heard[i].value & 0xFFFFu) == (uint64_t)UI_IN_KEY_DOWN)
		{
			n += 1;
		}
	}
	return n;
}

/* Down asks for completions; with none from the view it goes on to it, as Up does, for a list of the view's own. */
static void test_edit_down_goes_on_without_completions(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_Q_COMPLETIONS));
	DD_EXPECT_EQ_U64(t, 2, entry_key_presses(&fx->heard));
	h = ui_test_last(&fx->heard, UI_EV_KEY);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_NAME, h->id);
	}
	/* Where the view completes the text, Down opens the list and stays with the edit. */
	fx->heard.choices = entry_completions;
	fx->heard.choice_count = 2;
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	DD_EXPECT_EQ_U64(t, 2, entry_key_presses(&fx->heard));
	ui_test_end(fx);
}

static const ui_choice entry_default_completions[] = {
	{.text = DD_STR("alpha"), .item = 7},
	{.text = DD_STR("alpine"), .item = 8, .flags = UI_CHOICE_DEFAULT},
};

static ui_action entry_expand(const ui_view* view, uint32_t id)
{
	return (ui_action){.kind = UI_DO_EXPAND, .via = UI_VIA_TEST, .view = view->index, .id = id};
}

/* Expanding an edit lists what its text completes to before a key is pressed; Enter takes the default row, and what the
   view hears names it. */
static void test_edit_expands_to_its_default(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ui_action expand;
	const ui_test_heard* h;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	expand = entry_expand(&v.view, ID_NAME);
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	DD_EXPECT_EQ_I64(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &expand));
	fx->heard.choices = entry_default_completions;
	fx->heard.choice_count = 2;
	DD_EXPECT_EQ_I64(t, DD_OK, ui_window_act(fx->window.w, &expand));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	h = ui_test_last(&fx->heard, UI_EV_COMMIT);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_STR(t, "alpine", h->text);
		DD_EXPECT_EQ_U64(t, 8, h->item);
	}
	ui_test_end(fx);
}

enum
{
	CMD_ENTRY_LAUNCH = 40
};

static const ui_command entry_launch_commands[] = {
	{.id = CMD_ENTRY_LAUNCH, .text = DD_STR("Launch"), .name = DD_STR("launch"), .tier = UI_AGENT_TIER_LAUNCH},
};

static const ui_app_def entry_launch_tables = {
	.name = DD_STR("Tiers"),
	.command_count = 1,
	.commands = entry_launch_commands,
};

/* A completion that stands for a command runs it as whoever chose the row: refused to an agent whose tiers do not grant
   it, and run for the user. */
static void test_edit_completion_keeps_the_agents_tiers(dd_test* t)
{
	for (uint32_t by_agent = 0; by_agent < 2; ++by_agent)
	{
		ld_size size = {640, 800};
		entry_view v;
		ui_test_fixture* fx;
		ui_action expand;
		entry_node row;
		const ui_test_heard* h;
		entry_init(&v);
		fx = ui_test_begin(t, &entry_launch_tables, size, 1.0f);
		if (fx == NULL)
		{
			return;
		}
		ui_test_activate(&fx->window, true);
		DD_EXPECT_OK(t, ui_test_show(fx, &v.view));
		ui_window_set_agent_tiers(fx->window.w, 1u << UI_AGENT_TIER_WRITE);
		fx->heard.choices = entry_default_completions;
		fx->heard.choice_count = 2;
		expand = entry_expand(&v.view, ID_NAME);
		DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
		DD_EXPECT_OK(t, ui_window_act(fx->window.w, &expand));
		(void)ui_test_frame(&fx->window);
		row = entry_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "alpha");
		if (DD_EXPECT(t, row.found))
		{
			if (by_agent != 0)
			{
				const ui_action press = {.kind = UI_DO_PRESS,
				                         .via = UI_VIA_AGENT,
				                         .view = row.node.view,
				                         .id = row.node.id,
				                         .key = row.node.key};
				DD_EXPECT_OK(t, ui_window_act(fx->window.w, &press));
			}
			else
			{
				DD_EXPECT(t, entry_click_node(fx, &row));
			}
		}
		h = ui_test_last(&fx->heard, UI_EV_COMMIT);
		if (DD_EXPECT(t, h != NULL))
		{
			DD_EXPECT_EQ_U64(t, 7, h->item);
			DD_EXPECT_STATUS(t, by_agent != 0 ? DD_ACCESS_DENIED : DD_OK,
			                 ui_command_run(fx->window.w, CMD_ENTRY_LAUNCH, 0, h->via));
		}
		ui_test_end(fx);
	}
}

typedef struct pick_view
{
	ui_view view;
	ui_edit_state pick;
	char text[32];
} pick_view;

static const ui_def pick_defs[] = {
	{.kind = UI_COLUMN, .children = 1, .pad = 8},
	{.kind = UI_EDIT,
     .id = ID_NAME,
     .state = offsetof(pick_view, pick),
     .width = 240,
     .style = UI_EDIT_PICK,
     .buffer = offsetof(pick_view, text),
     .capacity = sizeof(((pick_view*)0)->text),
     .text = DD_STR("Go to")},
};

/* A palette's completion commits without being marked whole, and one Escape cancels the edit with its list open. */
static void test_edit_pick_commits_and_cancels_at_once(dd_test* t)
{
	static pick_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	memset(&v, 0, sizeof v);
	v.view.def = pick_defs;
	v.view.count = (uint32_t)(sizeof pick_defs / sizeof pick_defs[0]);
	v.view.size = (uint32_t)sizeof v;
	v.view.name = dd_string_cstr("pick");
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	fx->heard.choices = entry_default_completions;
	fx->heard.choice_count = 2;
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_type(&fx->window, "al");
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) == NULL);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CANCEL));
	(void)ui_test_type(&fx->window, "p");
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	h = ui_test_last(&fx->heard, UI_EV_COMMIT);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, 8, h->item);
	}
	ui_test_end(fx);
}

static ld_rect entry_work_area(void* ctx, ui_window* w)
{
	(void)ctx;
	(void)w;
	return (ld_rect){0, 0, 640, 300};
}

/* A list too long for the screen opens scrolled to its default row. */
static void test_edit_opens_a_long_list_on_its_default(dd_test* t)
{
	enum
	{
		ROWS = 96,
		CHOSEN = 80,
	};
	static ui_choice rows[ROWS];
	entry_view v;
	ui_test_fixture* fx;
	ui_action expand;
	entry_node first;
	entry_node chosen;
	for (uint32_t i = 0; i < ROWS; ++i)
	{
		rows[i] = (ui_choice){.text = DD_STR("row"), .item = i + 1};
	}
	rows[CHOSEN].text = (dd_string)DD_STR("chosen");
	rows[CHOSEN].flags = UI_CHOICE_DEFAULT;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	fx->host.host.work_area = entry_work_area;
	fx->heard.choices = rows;
	fx->heard.choice_count = ROWS;
	expand = entry_expand(&v.view, ID_NAME);
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	DD_EXPECT_EQ_I64(t, DD_OK, ui_window_act(fx->window.w, &expand));
	(void)ui_test_frame(&fx->window);
	first = entry_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "row");
	chosen = entry_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "chosen");
	DD_EXPECT(t, first.found && (first.node.state & UI_STATE_OFFSCREEN) != 0);
	DD_EXPECT(t, chosen.found && (chosen.node.state & UI_STATE_OFFSCREEN) == 0);
	ui_test_end(fx);
}

/* A list longer than the room on either side of its edit is cut to that room, and never covers the edit. */
static void test_edit_long_list_leaves_the_edit(dd_test* t)
{
	static ui_choice rows[60];
	entry_view v;
	ui_test_fixture* fx;
	ui_action expand;
	const ui_test_popup* popup;
	ld_rectf edit;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	for (size_t i = 0; i < 60; ++i)
	{
		rows[i].text = dd_string_cstr("row");
	}
	fx->host.host.work_area = entry_work_area;
	fx->heard.choices = rows;
	fx->heard.choice_count = 60;
	expand = entry_expand(&v.view, ID_NAME);
	DD_EXPECT_EQ_I64(t, DD_OK, ui_window_act(fx->window.w, &expand));
	(void)ui_test_frame(&fx->window);
	popup = entry_popup(fx, UI_POPUP_LIST);
	edit = ui_test_rect(&v.view, ID_NAME);
	if (DD_EXPECT(t, popup != NULL))
	{
		DD_EXPECT(t, (float)popup->bounds.top >= edit.y + edit.height || (float)popup->bounds.bottom <= edit.y);
	}
	ui_test_end(fx);
}

static void test_edit_search_clears(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_SEARCH));
	(void)ui_test_type(&fx->window, "query");
	(void)ui_test_frame(&fx->window);
	r = ui_test_rect(&v.view, ID_SEARCH);
	/* The clear button: an icon's width, six dips in from the right. */
	(void)ui_test_click(&fx->window, r.x + r.width - 14.0f, r.y + r.height * 0.5f);
	DD_EXPECT_STR(t, "", entry_buffer(v.search_text));
	DD_EXPECT_STR(t, "", entry_last_text(&fx->heard, UI_EV_CHANGE));
	ui_test_end(fx);
}

static void test_edit_password_hides_its_text(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_node n;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	entry_clipboard(fx, "before");
	DD_EXPECT(t, ui_focus(&v.view, ID_PASSWORD));
	(void)ui_test_type(&fx->window, "secret");
	DD_EXPECT_STR(t, "secret", entry_buffer(v.password_text));
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "before", dd_string_make(fx->host.clipboard, fx->host.clipboard_len));
	n = entry_find(fx, &v.view, ID_PASSWORD, 0, NULL);
	DD_EXPECT(t, (n.node.state & UI_STATE_PASSWORD) != 0);
	DD_EXPECT_STR(t, "", dd_string_cstr(n.text));
	ui_test_end(fx);
}

static void test_edit_by_the_agent(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ui_action a;
	entry_node n;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = entry_action(&v.view, UI_DO_SET_TEXT, ID_NAME);
	a.text = dd_string_cstr("hello");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_STR(t, "hello", entry_buffer(v.name_text));
	DD_EXPECT_STR(t, "hello", entry_last_text(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_STR(t, "hello", entry_last_text(&fx->heard, UI_EV_COMMIT));
	n = entry_find(fx, &v.view, ID_NAME, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_EDIT, n.node.role);
	DD_EXPECT_STR(t, "hello", dd_string_cstr(n.text));
	DD_EXPECT(t, (n.node.actions & UI_CAN_SET_TEXT) != 0);
	fx->heard.refuse_text = true;
	a.text = dd_string_cstr("refused");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	ui_test_end(fx);
}

/* ---- Numbers -------------------------------------------------------------------------------------------------- */

static void test_number_spins(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_NUMBER);
	/* The spin buttons are the last 20 dips: up above, down below. */
	(void)ui_test_click(&fx->window, r.x + r.width - 8.0f, r.y + r.height * 0.25f);
	DD_EXPECT_NEAR(t, 1.0, v.number.value, 1e-9);
	DD_EXPECT_NEAR(t, 1.0, entry_last_number(&fx->heard, UI_EV_CHANGE), 1e-9);
	DD_EXPECT_NEAR(t, 1.0, entry_last_number(&fx->heard, UI_EV_COMMIT), 1e-9);
	DD_EXPECT_STR(t, "1", entry_buffer(v.number.text));
	(void)ui_test_click(&fx->window, r.x + r.width - 8.0f, r.y + r.height * 0.75f);
	(void)ui_test_click(&fx->window, r.x + r.width - 8.0f, r.y + r.height * 0.75f);
	/* Held to its range. */
	DD_EXPECT_NEAR(t, 0.0, v.number.value, 1e-9);
	ui_test_end(fx);
}

static void test_number_keys(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_init(&v);
	v.number.value = 95.0;
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_STR(t, "95", entry_buffer(v.number.text));
	DD_EXPECT(t, ui_focus(&v.view, ID_NUMBER));
	(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
	DD_EXPECT_NEAR(t, 96.0, v.number.value, 1e-9);
	(void)ui_test_key(&fx->window, UI_KEY_PAGE_UP, 0);
	DD_EXPECT_NEAR(t, 100.0, v.number.value, 1e-9);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_NEAR(t, 99.0, v.number.value, 1e-9);
	DD_EXPECT_EQ_U64(t, 3, ui_test_count(&fx->heard, UI_EV_COMMIT));
	ui_test_end(fx);
}

/* Tab into a field selects what it holds, so that typing replaces it; focus given by code leaves the caret alone. */
static void test_tab_selects_the_text(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_init(&v);
	(void)snprintf(v.search_text, sizeof v.search_text, "old");
	(void)snprintf(v.required_text, sizeof v.required_text, "here");
	v.number.value = 95.0;
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NAME));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	(void)ui_test_type(&fx->window, "new");
	DD_EXPECT_STR(t, "new", entry_buffer(v.search_text));
	DD_EXPECT(t, ui_focus(&v.view, ID_REQUIRED));
	DD_EXPECT_EQ_U64(t, v.required.line.anchor, v.required.line.caret);
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	(void)ui_test_type(&fx->window, "42");
	DD_EXPECT_STR(t, "42", entry_buffer(v.number.text));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, UI_MOD_SHIFT);
	DD_EXPECT_NEAR(t, 42.0, v.number.value, 1e-9);
	(void)ui_test_type(&fx->window, "back");
	DD_EXPECT_STR(t, "back", entry_buffer(v.required_text));
	ui_test_end(fx);
}

static void test_number_typed(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_node n;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_NUMBER));
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_type(&fx->window, "42");
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMIT));
	uint64_t keys = ui_test_count(&fx->heard, UI_EV_KEY);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_NEAR(t, 42.0, v.number.value, 1e-9);
	DD_EXPECT_NEAR(t, 42.0, entry_last_number(&fx->heard, UI_EV_COMMIT), 1e-9);
	/* Enter that set the number goes on to the view, its press and then its release, for what Enter does there. */
	DD_EXPECT_EQ_U64(t, keys + 2, ui_test_count(&fx->heard, UI_EV_KEY));
	/* What is not a number is refused and keeps Enter's press - only its release goes on - and Escape gives the
	   value back. */
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_type(&fx->window, "1e");
	keys = ui_test_count(&fx->heard, UI_EV_KEY);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, keys + 1, ui_test_count(&fx->heard, UI_EV_KEY));
	DD_EXPECT(t, (v.number.control.live & UI_INVALID) != 0);
	DD_EXPECT_NEAR(t, 42.0, v.number.value, 1e-9);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT_STR(t, "42", entry_buffer(v.number.text));
	DD_EXPECT(t, (v.number.control.live & UI_INVALID) == 0);
	n = entry_find(fx, &v.view, ID_NUMBER, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_SPIN_BOX, n.node.role);
	DD_EXPECT_NEAR(t, 42.0, n.node.value, 1e-9);
	DD_EXPECT_NEAR(t, 100.0, n.node.max, 1e-9);
	DD_EXPECT_STR(t, "42", dd_string_cstr(n.text));
	ui_test_end(fx);
}

static void test_number_held_repeats(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	float x;
	float y;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_NUMBER);
	x = r.x + r.width - 8.0f;
	y = r.y + r.height * 0.25f;
	(void)ui_test_move(&fx->window, x, y);
	(void)ui_test_down(&fx->window, x, y, UI_POINTER_LEFT, 1);
	DD_EXPECT_NEAR(t, 1.0, v.number.value, 1e-9);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CHANGE));
	ui_test_advance(&fx->window, 0.5);
	ui_test_advance(&fx->window, 0.1);
	DD_EXPECT(t, v.number.value >= 3.0);
	/* Each repeat is heard as it comes, from the tick that made it. */
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_CHANGE) >= 3);
	DD_EXPECT_NEAR(t, v.number.value, entry_last_number(&fx->heard, UI_EV_CHANGE), 1e-9);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_COMMIT));
	(void)ui_test_up(&fx->window, x, y, UI_POINTER_LEFT);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT_NEAR(t, v.number.value, entry_last_number(&fx->heard, UI_EV_COMMIT), 1e-9);
	ui_test_end(fx);
}

static void test_number_by_the_agent(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ui_action a;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = entry_action(&v.view, UI_DO_SET_VALUE, ID_NUMBER);
	a.number = 7.3;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_NEAR(t, 7.0, v.number.value, 1e-9);
	a.number = 500.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_NEAR(t, 100.0, v.number.value, 1e-9);
	a = entry_action(&v.view, UI_DO_SET_TEXT, ID_NUMBER);
	a.text = dd_string_cstr("12");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_NEAR(t, 12.0, v.number.value, 1e-9);
	a.text = dd_string_cstr("twelve");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	DD_EXPECT_NEAR(t, 12.0, v.number.value, 1e-9);
	ui_test_end(fx);
}

/* ---- Dropdowns ------------------------------------------------------------------------------------------------ */

static void test_dropdown_lists_and_chooses(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_node n;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = entry_find(fx, &v.view, ID_DROPDOWN, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_COMBO_BOX, n.node.role);
	DD_EXPECT_STR(t, "Apple", dd_string_cstr(n.text));
	(void)ui_test_click_control(&fx->window, &v.view, ID_DROPDOWN);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	n = entry_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Cherry");
	DD_EXPECT(t, entry_click_node(fx, &n));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, ID_CHERRY, v.dropdown.value);
	DD_EXPECT_EQ_I64(t, ID_CHERRY, entry_last_value(&fx->heard, UI_EV_SELECT));
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) == NULL);
	/* A choice that is disabled is listed, and not taken. */
	(void)ui_test_click_control(&fx->window, &v.view, ID_DROPDOWN);
	(void)ui_test_frame(&fx->window);
	n = entry_find(fx, &v.view, 0, UI_ROLE_MENU_ITEM, "Banana");
	DD_EXPECT(t, (n.node.state & UI_STATE_DISABLED) != 0);
	(void)entry_click_node(fx, &n);
	DD_EXPECT_EQ_U64(t, ID_CHERRY, v.dropdown.value);
	ui_test_end(fx);
}

static void test_dropdown_keys(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_DROPDOWN));
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, ID_CHERRY, v.dropdown.value);
	(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
	DD_EXPECT_EQ_U64(t, ID_APPLE, v.dropdown.value);
	(void)ui_test_key(&fx->window, UI_KEY_END, 0);
	DD_EXPECT_EQ_U64(t, ID_CHERRY, v.dropdown.value);
	DD_EXPECT_EQ_U64(t, 3, ui_test_count(&fx->heard, UI_EV_SELECT));
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) == NULL);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, UI_MOD_ALT);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) == NULL);
	ui_test_end(fx);
}

static void test_repeated_dropdown_chooses_its_own_row(dd_test* t)
{
	typedef struct repeated_entry
	{
		ui_view view;
		ui_repeat_state repeat;
		ui_dropdown_state dropdowns[2];
	} repeated_entry;
	static const ui_def defs[] = {
		{.kind = UI_REPEAT,
	     .children = 1,
	     .gap = 4,
	     .state = offsetof(repeated_entry, repeat),
	     .extra = offsetof(repeated_entry, dropdowns),
	     .extra_capacity = sizeof(((repeated_entry*)0)->dropdowns),
	     .stride = sizeof(ui_dropdown_state)},
		{.kind = UI_ROW, .children = 1},
		{.kind = UI_DROPDOWN, .id = ID_DROPDOWN, .children = 2, .state = offsetof(repeated_entry, dropdowns)},
		{.kind = UI_LABEL, .id = ID_APPLE, .text = DD_STR("Apple")},
		{.kind = UI_LABEL, .id = ID_CHERRY, .text = DD_STR("Cherry")},
	};
	repeated_entry v = {0};
	v.view.def = defs;
	v.view.count = (uint32_t)(sizeof defs / sizeof defs[0]);
	v.view.size = sizeof v;
	v.view.name = dd_string_cstr("repeated entry");
	v.repeat.count = 2;
	v.dropdowns[0].value = v.dropdowns[1].value = ID_APPLE;
	ui_test_fixture* fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	ld_rectf b = v.dropdowns[1].control.bounds;
	DD_EXPECT(t, ui_test_click(&fx->window, b.x + b.width * 0.5f, b.y + b.height * 0.5f));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	ui_update_view(&v.view);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, ID_APPLE, v.dropdowns[0].value);
	DD_EXPECT_EQ_U64(t, ID_CHERRY, v.dropdowns[1].value);
	ui_test_end(fx);
}

static void test_dropdown_type_ahead(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_DROPDOWN));
	(void)ui_test_type(&fx->window, "c");
	DD_EXPECT_EQ_U64(t, ID_CHERRY, v.dropdown.value);
	ui_test_advance(&fx->window, 2.0);
	(void)ui_test_type(&fx->window, "A");
	DD_EXPECT_EQ_U64(t, ID_APPLE, v.dropdown.value);
	ui_test_end(fx);
}

typedef struct entry_fruit
{
	uint64_t key;
	dd_string name;
	uint8_t state;
	uint8_t reserved[7];
} entry_fruit;

static const ui_field entry_fruit_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(entry_fruit, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(entry_fruit, name)},
};

static void test_dropdown_bound_records(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_fruit fruit[3];
	ui_binding b;
	ui_action a;
	const ui_test_heard* h;
	entry_node n;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	memset(fruit, 0, sizeof fruit);
	fruit[0].key = 10;
	fruit[0].name = dd_string_cstr("Damson");
	fruit[1].key = 20;
	fruit[1].name = dd_string_cstr("Elder");
	fruit[2].key = 30;
	fruit[2].name = dd_string_cstr("Fig");
	memset(&b, 0, sizeof b);
	b.fields = entry_fruit_fields;
	b.field_count = 2;
	b.records = fruit;
	b.count = 3;
	b.stride = (uint32_t)sizeof fruit[0];
	DD_EXPECT_OK(t, ui_bind(&v.view, ID_FRUIT, b));
	(void)ui_test_frame(&fx->window);
	a = entry_action(&v.view, UI_DO_SELECT, ID_FRUIT);
	a.key = 30;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	h = ui_test_last(&fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, 30, h->item);
		DD_EXPECT_EQ_I64(t, 2, h->value);
	}
	DD_EXPECT_EQ_U64(t, 30, v.fruit.key);
	n = entry_find(fx, &v.view, ID_FRUIT, 0, NULL);
	DD_EXPECT_STR(t, "Fig", dd_string_cstr(n.text));
	a.key = 99;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	ui_unbind(&v.view, ID_FRUIT);
	ui_test_end(fx);
}

/* ---- Colours -------------------------------------------------------------------------------------------------- */

static void test_color_shows_its_value(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	entry_node n;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = entry_find(fx, &v.view, ID_COLOR, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_COLOR_WELL, n.node.role);
	DD_EXPECT_STR(t, "#FF0000", dd_string_cstr(n.text));
	v.color.value = 0x800000FFu;
	ui_update(&v.view, ID_COLOR);
	(void)ui_test_frame(&fx->window);
	n = entry_find(fx, &v.view, ID_COLOR, 0, NULL);
	DD_EXPECT_STR(t, "#FF000080", dd_string_cstr(n.text));
	DD_EXPECT_NEAR(t, 0.0, (double)v.color.hue, 1e-3);
	DD_EXPECT_NEAR(t, 1.0, (double)v.color.saturation, 1e-3);
	ui_test_end(fx);
}

static void test_color_picks_and_restores(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	const ui_test_popup* pop;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_COLOR);
	(void)ui_test_frame(&fx->window);
	pop = entry_popup(fx, UI_POPUP_LIST);
	DD_EXPECT(t, (entry_find(fx, &v.view, ID_COLOR, 0, NULL).node.state & UI_STATE_EXPANDED) != 0);
	/* The picker is a popup of the control's own: the control keeps its row's height. */
	DD_EXPECT_NEAR(t, 28.0, (double)ui_test_rect(&v.view, ID_COLOR).height, 0.5);
	if (!DD_EXPECT(t, pop != NULL))
	{
		ui_test_end(fx);
		return;
	}
	(void)ui_test_golden(t, "plain_color_picker_dark", ui_test_pixels(&fx->window, pop->popup));
	/* Its field lies 8 dips in from the popup's edges, 200 wide and 150 high, across saturation and up brightness:
	   dragged from its top right, red as it was, to its bottom left, the colour goes to black. */
	entry_drag_on(fx, pop->popup, 206.0f, 10.0f, 10.0f, 156.0f, 4);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_CHANGE) >= 1);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_COMMIT));
	DD_EXPECT(t, (v.color.value & 0x00FFFFFFu) < 0x00101010u);
	/* The press in the picker left the keyboard with the colour: Escape puts back what it opened with. */
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0xFF0000FFu, v.color.value);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) == NULL);
	/* Opened again, its bar of hues - below the field and a 6-dip gap - is cyan at its middle; a press on the swatch
	   closes the picker and keeps what was picked. */
	(void)ui_test_click_control(&fx->window, &v.view, ID_COLOR);
	(void)ui_test_frame(&fx->window);
	pop = entry_popup(fx, UI_POPUP_LIST);
	if (DD_EXPECT(t, pop != NULL))
	{
		entry_drag_on(fx, pop->popup, 108.0f, 171.0f, 108.0f, 171.0f, 1);
		DD_EXPECT_EQ_U64(t, 0xFFFFFF00u, v.color.value);
		(void)ui_test_click_control(&fx->window, &v.view, ID_COLOR);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) == NULL);
		DD_EXPECT_EQ_U64(t, 0xFFFFFF00u, v.color.value);
	}
	ui_test_end(fx);
}

static void test_color_by_the_agent(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ui_action a;
	entry_init(&v);
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	a = entry_action(&v.view, UI_DO_SET_TEXT, ID_COLOR);
	a.text = dd_string_cstr("#00FF00");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 0xFF00FF00u, v.color.value);
	DD_EXPECT_EQ_I64(t, INT64_C(0xFF00FF00), entry_last_value(&fx->heard, UI_EV_COMMIT));
	a.text = dd_string_cstr("not a colour");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	a = entry_action(&v.view, UI_DO_SET_VALUE, ID_COLOR);
	a.number = (double)0x80FF0000u;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 0x80FF0000u, v.color.value);
	a = entry_action(&v.view, UI_DO_EXPAND, ID_COLOR);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	DD_EXPECT(t, (entry_find(fx, &v.view, ID_COLOR, 0, NULL).node.state & UI_STATE_EXPANDED) != 0);
	a = entry_action(&v.view, UI_DO_COLLAPSE, ID_COLOR);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) == NULL);
	/* A press opens and closes it as a click does. */
	a = entry_action(&v.view, UI_DO_PRESS, ID_COLOR);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, entry_popup(fx, UI_POPUP_LIST) != NULL);
	ui_test_end(fx);
}

static void test_light_edit_on_dark_toolbar(dd_test* t)
{
	ui_def defs[sizeof entry_defs / sizeof entry_defs[0]];
	entry_view v;
	entry_init(&v);
	memcpy(defs, entry_defs, sizeof defs);
	for (size_t i = 0; i < sizeof defs / sizeof defs[0]; ++i)
	{
		if (defs[i].id == ID_SEARCH)
		{
			defs[i].flags |= UI_EDIT_LIGHT;
		}
	}
	v.view.def = defs;
	ui_test_fixture* fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	const ld_rectf name = ui_test_rect(&v.view, ID_NAME);
	const ld_rectf search = ui_test_rect(&v.view, ID_SEARCH);
	DD_EXPECT_EQ_U64(t, 0xFFFFFFFFu,
	                 ui_test_pixel(&fx->window, 0, (int32_t)(search.x + search.width - 24), (int32_t)(search.y + 6)));
	DD_EXPECT_EQ_U64(t, 0xFF252525u,
	                 ui_test_pixel(&fx->window, 0, (int32_t)(name.x + name.width - 24), (int32_t)(name.y + 6)));
	ui_test_end(fx);
}

static void test_entry_golden(dd_test* t)
{
	entry_view v;
	ui_test_fixture* fx;
	ui_theme light;
	entry_init(&v);
	memcpy(v.name_text, "Ada", 4);
	v.number.value = 7.0;
	fx = entry_begin(t, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_golden(t, "plain_entry_dark", ui_test_pixels(&fx->window, 0));
	ui_theme_defaults(false, &light);
	ui_window_set_theme(fx->window.w, &light);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_golden(t, "plain_entry_light", ui_test_pixels(&fx->window, 0));
	ui_test_end(fx);
}

static const dd_test_case entry_cases[] = {
	{"edit_types_and_commits", test_edit_types_and_commits},
	{"edit_undo_and_redo", test_edit_undo_and_redo},
	{"edit_clipboard", test_edit_clipboard},
	{"edit_ime_composition", test_edit_ime_composition},
	{"edit_ime_on_focus", test_edit_ime_on_focus},
	{"edit_validation", test_edit_validation},
	{"edit_required", test_edit_required},
	{"edit_escape_and_focus", test_edit_escape_and_focus},
	{"edit_completes_a_path", test_edit_completes_a_path},
	{"edit_down_goes_on_without_completions", test_edit_down_goes_on_without_completions},
	{"edit_expands_to_its_default", test_edit_expands_to_its_default},
	{"edit_opens_a_long_list_on_its_default", test_edit_opens_a_long_list_on_its_default},
	{"edit_completion_keeps_the_agents_tiers", test_edit_completion_keeps_the_agents_tiers},
	{"edit_pick_commits_and_cancels_at_once", test_edit_pick_commits_and_cancels_at_once},
	{"edit_long_list_leaves_the_edit", test_edit_long_list_leaves_the_edit},
	{"edit_search_clears", test_edit_search_clears},
	{"edit_password_hides_its_text", test_edit_password_hides_its_text},
	{"edit_by_the_agent", test_edit_by_the_agent},
	{"number_spins", test_number_spins},
	{"number_keys", test_number_keys},
	{"tab_selects_the_text", test_tab_selects_the_text},
	{"number_typed", test_number_typed},
	{"number_held_repeats", test_number_held_repeats},
	{"number_by_the_agent", test_number_by_the_agent},
	{"dropdown_lists_and_chooses", test_dropdown_lists_and_chooses},
	{"dropdown_keys", test_dropdown_keys},
	{"repeated_dropdown_chooses_its_own_row", test_repeated_dropdown_chooses_its_own_row},
	{"dropdown_type_ahead", test_dropdown_type_ahead},
	{"dropdown_bound_records", test_dropdown_bound_records},
	{"color_shows_its_value", test_color_shows_its_value},
	{"color_picks_and_restores", test_color_picks_and_restores},
	{"color_by_the_agent", test_color_by_the_agent},
	{"light_edit_on_dark_toolbar", test_light_edit_on_dark_toolbar},
	{"entry_golden", test_entry_golden},
};

const dd_test_suite ui_plain_entry_suite = {"plain_entry", entry_cases, sizeof entry_cases / sizeof entry_cases[0]};
