// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 1's suites - plain, entry and navigation kinds - over the offscreen ui of ui_test_support.h, and the
// list ui_tests_main.c gathers them by. This file holds the plain kinds that show: labels and their links, selection
// and link style, icons, pictures asked of the view, separators and progress.

#include "ui_popup.h"
#include "ui_tests.h"

#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_plain_basic_suite;
extern const dd_test_suite ui_plain_buttons_suite;
extern const dd_test_suite ui_plain_entry_suite;
extern const dd_test_suite ui_plain_navigation_suite;
extern const dd_test_suite ui_plain_menu_suite;

const dd_test_suite* const* ui_family_plain_suites(size_t* count)
{
	static const dd_test_suite* const suites[] = {
		&ui_plain_basic_suite,      &ui_plain_buttons_suite, &ui_plain_entry_suite,
		&ui_plain_navigation_suite, &ui_plain_menu_suite,
	};
	*count = sizeof suites / sizeof suites[0];
	return suites;
}

/* ---- Helpers -------------------------------------------------------------------------------------------------- */

/* A node of the snapshot, copied with its strings, so the snapshot can be given back at once. */
typedef struct basic_node
{
	bool found;
	ui_snapshot_node node;
	char name[128];
	char text[256];
	char hint[128];
} basic_node;

static void basic_keep(const ui_snapshot* s, dd_ref ref, dd_slice_u8 out)
{
	dd_string text = ui_snapshot_string(s, ref);
	size_t n = text.len < out.len - 1 ? text.len : out.len - 1;
	if (n != 0)
	{
		memcpy(out.p, text.p, n);
	}
	out.p[n] = 0;
}

/* The node of control id of view, or the first of a role named name where name is not null. */
static basic_node basic_find(ui_test_fixture* fx, const ui_view* view, uint32_t id, uint32_t role, const char* name)
{
	basic_node out;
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
		basic_keep(s, n->name, dd_slice_of(out.name, sizeof out.name));
		basic_keep(s, n->text, dd_slice_of(out.text, sizeof out.text));
		basic_keep(s, n->hint, dd_slice_of(out.hint, sizeof out.hint));
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

static bool basic_click_node(ui_test_fixture* fx, const basic_node* n)
{
	if (!n->found)
	{
		return false;
	}
	return ui_test_click_on(&fx->window, n->node.surface, (float)n->node.x + (float)n->node.width * 0.5f,
	                        (float)n->node.y + (float)n->node.height * 0.5f);
}

/* A fixture of 640 by 480 at scale 1, active, showing view; null with the test failed. */
static ui_test_fixture* basic_begin(dd_test* t, const ui_app_def* tables, ui_view* view)
{
	ld_size size = {640, 480};
	ui_test_fixture* fx = ui_test_begin(t, tables, size, 1.0f);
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

static void basic_text(dd_slice_u8 buffer, const char* text)
{
	size_t n = strlen(text);
	if (n >= buffer.len)
	{
		n = buffer.len - 1;
	}
	memcpy(buffer.p, text, n);
	buffer.p[n] = 0;
}

/* ---- The view ------------------------------------------------------------------------------------------------- */

enum
{
	ID_LABEL = 1,
	ID_LITERAL,
	ID_BOUND,
	ID_LINKS,
	ID_SELECT,
	ID_LINK,
	ID_HEADING,
	ID_ICON,
	ID_PICTURE,
	ID_SEPARATOR,
	ID_PROGRESS,
	ID_RING,
	ID_BADGE
};

typedef struct basic_view
{
	ui_view view;
	ui_label_state label;
	ui_label_state literal;
	ui_label_state bound;
	ui_label_state links;
	ui_label_state select;
	ui_label_state link;
	ui_label_state heading;
	ui_icon_state icon;
	ui_picture_state picture;
	ui_separator_state separator;
	ui_progress_state progress;
	ui_progress_state ring;
	ui_label_state badge;
	char label_text[64];
	char bound_text[16];
	char links_text[64];
	char select_text[32];
	char badge_text[8];
} basic_view;

static const ui_def basic_defs[] = {
	{.kind = UI_COLUMN, .children = 13, .pad = 8, .gap = 4},
	{.kind = UI_LABEL,
     .id = ID_LABEL,
     .state = offsetof(basic_view, label),
     .buffer = offsetof(basic_view, label_text),
     .capacity = sizeof(((basic_view*)0)->label_text)},
	{.kind = UI_LABEL, .id = ID_LITERAL, .state = offsetof(basic_view, literal), .text = DD_STR("Literal")},
	{.kind = UI_LABEL,
     .id = ID_BOUND,
     .state = offsetof(basic_view, bound),
     .buffer = offsetof(basic_view, bound_text),
     .capacity = sizeof(((basic_view*)0)->bound_text)},
	{.kind = UI_LABEL,
     .id = ID_LINKS,
     .state = offsetof(basic_view, links),
     .align = UI_ALIGN_START,
     .buffer = offsetof(basic_view, links_text),
     .capacity = sizeof(((basic_view*)0)->links_text)},
	{.kind = UI_LABEL,
     .id = ID_SELECT,
     .state = offsetof(basic_view, select),
     .align = UI_ALIGN_START,
     .flags = UI_SELECTABLE | UI_FOCUSABLE,
     .buffer = offsetof(basic_view, select_text),
     .capacity = sizeof(((basic_view*)0)->select_text)},
	{.kind = UI_LABEL,
     .id = ID_LINK,
     .state = offsetof(basic_view, link),
     .align = UI_ALIGN_START,
     .style = UI_TEXT_LINK,
     .flags = UI_FOCUSABLE,
     .text = DD_STR("Open the folder")},
	{.kind = UI_LABEL,
     .id = ID_HEADING,
     .state = offsetof(basic_view, heading),
     .style = UI_TEXT_HEADING,
     .text = DD_STR("A heading")},
	{.kind = UI_ICON, .id = ID_ICON, .state = offsetof(basic_view, icon), .align = UI_ALIGN_START, .icon = 0xE001},
	{.kind = UI_PICTURE,
     .id = ID_PICTURE,
     .state = offsetof(basic_view, picture),
     .align = UI_ALIGN_START,
     .width = 32,
     .height = 32,
     .text = DD_STR("A picture")},
	{.kind = UI_SEPARATOR, .id = ID_SEPARATOR, .state = offsetof(basic_view, separator)},
	{.kind = UI_PROGRESS,
     .id = ID_PROGRESS,
     .state = offsetof(basic_view, progress),
     .align = UI_ALIGN_START,
     .width = 200,
     .height = 8},
	{.kind = UI_PROGRESS,
     .id = ID_RING,
     .state = offsetof(basic_view, ring),
     .align = UI_ALIGN_START,
     .style = UI_PROGRESS_RING},
	{.kind = UI_LABEL,
     .id = ID_BADGE,
     .state = offsetof(basic_view, badge),
     .align = UI_ALIGN_START,
     .style = UI_TEXT_BADGE,
     .buffer = offsetof(basic_view, badge_text),
     .capacity = sizeof(((basic_view*)0)->badge_text)},
};

static void basic_init(basic_view* v)
{
	memset(v, 0, sizeof *v);
	v->view.def = basic_defs;
	v->view.count = (uint32_t)(sizeof basic_defs / sizeof basic_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("basic");
	basic_text(dd_slice_of(v->label_text, sizeof v->label_text), "Buffer text");
	basic_text(dd_slice_of(v->bound_text, sizeof v->bound_text), "unbound");
	basic_text(dd_slice_of(v->links_text, sizeof v->links_text), "see https://example.com now");
	basic_text(dd_slice_of(v->select_text, sizeof v->select_text), "Select me");
	basic_text(dd_slice_of(v->badge_text, sizeof v->badge_text), "12");
	v->progress.value = 0.5;
}

/* ---- Labels --------------------------------------------------------------------------------------------------- */

static void test_label_text_sources(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	basic_node n;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	n = basic_find(fx, &v.view, ID_LABEL, 0, NULL);
	DD_EXPECT(t, n.found);
	DD_EXPECT_STR(t, "Buffer text", dd_string_cstr(n.text));
	DD_EXPECT_EQ_U64(t, UI_ROLE_TEXT, n.node.role);
	n = basic_find(fx, &v.view, ID_LITERAL, 0, NULL);
	DD_EXPECT_STR(t, "Literal", dd_string_cstr(n.text));
	DD_EXPECT_OK(t, ui_set_text(&v.view, ID_LABEL, dd_string_cstr("Changed")));
	(void)ui_test_frame(&fx->window);
	n = basic_find(fx, &v.view, ID_LABEL, 0, NULL);
	DD_EXPECT_STR(t, "Changed", dd_string_cstr(n.text));
	DD_EXPECT_OK(t, ui_bind_text(&v.view, ID_BOUND, dd_string_cstr("A long bound text"), 1));
	(void)ui_test_frame(&fx->window);
	n = basic_find(fx, &v.view, ID_BOUND, 0, NULL);
	DD_EXPECT_STR(t, "A long bound text", dd_string_cstr(n.text));
	ui_unbind(&v.view, ID_BOUND);
	(void)ui_test_frame(&fx->window);
	n = basic_find(fx, &v.view, ID_BOUND, 0, NULL);
	DD_EXPECT_STR(t, "unbound", dd_string_cstr(n.text));
	/* What the application changes is never reported back to it. */
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_CHANGE));
	ui_test_end(fx);
}

static void test_label_measures_its_text(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	/* The test engine sets body text 16 pixels high, each glyph 8 wide. */
	r = ui_test_rect(&v.view, ID_LINKS);
	DD_EXPECT_NEAR(t, 27.0 * 8.0, (double)r.width, 0.5);
	DD_EXPECT_NEAR(t, 16.0, (double)r.height, 0.5);
	r = ui_test_rect(&v.view, ID_BADGE);
	DD_EXPECT(t, r.width > 16.0f);
	ui_test_end(fx);
}

static void test_label_link_is_pressed(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	ld_rectf r;
	basic_node link;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	/* "see " is 32 pixels; the link runs from there. */
	r = ui_test_rect(&v.view, ID_LINKS);
	(void)ui_test_click(&fx->window, r.x + 32.0f + 20.0f, r.y + r.height * 0.5f);
	h = ui_test_last(&fx->heard, UI_EV_LINK);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_STR(t, "https://example.com", h->text);
		DD_EXPECT_EQ_U64(t, ID_LINKS, h->id);
	}
	/* Before it, the text is no link. */
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_click(&fx->window, r.x + 8.0f, r.y + r.height * 0.5f);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_LINK));
	link = basic_find(fx, &v.view, 0, UI_ROLE_LINK, "https://example.com");
	DD_EXPECT(t, link.found);
	DD_EXPECT(t, (link.node.actions & UI_CAN_PRESS) != 0);
	/* The link's node lies where the link is drawn. */
	DD_EXPECT(t, basic_click_node(fx, &link));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_LINK));
	ui_test_end(fx);
}

static void test_label_selects_and_copies(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	ld_pointf from;
	ld_pointf to;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_SELECT);
	from.x = r.x + 1.0f;
	from.y = r.y + r.height * 0.5f;
	to.x = r.x + 6.0f * 8.0f + 1.0f;
	to.y = from.y;
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT_EQ_U64(t, 0, v.select.anchor);
	DD_EXPECT_EQ_U64(t, 6, v.select.caret);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "Select", dd_string_make(fx->host.clipboard, fx->host.clipboard_len));
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "Select me", dd_string_make(fx->host.clipboard, fx->host.clipboard_len));
	ui_test_end(fx);
}

static void test_label_link_style_presses(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	basic_node n;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_LINK);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	DD_EXPECT(t, ui_focus(&v.view, ID_LINK));
	(void)ui_test_key(&fx->window, UI_KEY_ENTER, 0);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_PRESS));
	n = basic_find(fx, &v.view, ID_LINK, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_LINK, n.node.role);
	DD_EXPECT(t, (n.node.actions & UI_CAN_PRESS) != 0);
	n = basic_find(fx, &v.view, ID_HEADING, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_HEADING, n.node.role);
	ui_test_end(fx);
}

static void test_label_agent_presses_link(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	ui_action a;
	const ui_test_heard* h;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	memset(&a, 0, sizeof a);
	a.kind = UI_DO_PRESS;
	a.via = UI_VIA_TEST;
	a.view = v.view.index;
	a.id = ID_LINKS;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	h = ui_test_last(&fx->heard, UI_EV_LINK);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_STR(t, "https://example.com", h->text);
		DD_EXPECT_EQ_U64(t, UI_VIA_TEST, h->via);
	}
	a.id = ID_LINK;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	ui_test_end(fx);
}

/* ---- Icons, pictures and separators --------------------------------------------------------------------------- */

static void test_icon_is_its_size(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	basic_node n;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_ICON);
	DD_EXPECT_NEAR(t, 16.0, (double)r.width, 0.5);
	DD_EXPECT_NEAR(t, 16.0, (double)r.height, 0.5);
	n = basic_find(fx, &v.view, ID_ICON, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_IMAGE, n.node.role);
	ui_test_end(fx);
}

static void test_picture_asks_the_view(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	ld_size size = {4, 4};
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_PICTURE) >= 1);
	fx->heard.picture = ui_test_texture(&fx->host, 4, 4, 0xFFFF0000u);
	fx->heard.picture_size = size;
	ui_changed(&v.view, ID_PICTURE, 0);
	(void)ui_test_frame(&fx->window);
	r = ui_test_rect(&v.view, ID_PICTURE);
	DD_EXPECT_EQ_U64(t, 0xFFFF0000u,
	                 ui_test_pixel(&fx->window, 0, (int32_t)(r.x + r.width * 0.5f), (int32_t)(r.y + r.height * 0.5f)));
	ui_test_end(fx);
}

static void test_picture_waits_while_pending(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	uint32_t asked;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	fx->heard.pending = true;
	ui_changed(&v.view, ID_PICTURE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 1, v.picture.pending);
	asked = ui_test_count(&fx->heard, UI_Q_PICTURE);
	/* Pending, it is not asked again until the view says the picture changed. */
	ui_update(&v.view, ID_LABEL);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, asked, ui_test_count(&fx->heard, UI_Q_PICTURE));
	fx->heard.pending = false;
	ui_changed(&v.view, ID_PICTURE, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_PICTURE) > asked);
	DD_EXPECT_EQ_U64(t, 0, v.picture.pending);
	ui_test_end(fx);
}

static void test_picture_press(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	const ui_test_heard* h;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_click_control(&fx->window, &v.view, ID_PICTURE);
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_PRESS));
	h = ui_test_last(&fx->heard, UI_EV_PRESS);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_PICTURE, h->id);
	}
	ui_test_end(fx);
}

static void test_separator_draws_a_line(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	int32_t x;
	int32_t y;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_SEPARATOR);
	DD_EXPECT_NEAR(t, 9.0, (double)r.height, 0.5);
	DD_EXPECT(t, r.width > 100.0f);
	x = (int32_t)(r.x + r.width * 0.5f);
	y = (int32_t)(r.y + r.height * 0.5f);
	DD_EXPECT(t, ui_test_pixel(&fx->window, 0, x, y) != ui_test_pixel(&fx->window, 0, x, y - 3));
	ui_test_end(fx);
}

/* ---- Progress ------------------------------------------------------------------------------------------------- */

static void test_progress_fills_to_its_value(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	int32_t y;
	uint32_t filled;
	uint32_t empty;
	basic_node n;
	basic_init(&v);
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_PROGRESS);
	y = (int32_t)(r.y + r.height * 0.5f);
	filled = ui_test_pixel(&fx->window, 0, (int32_t)(r.x + r.width * 0.25f), y);
	empty = ui_test_pixel(&fx->window, 0, (int32_t)(r.x + r.width * 0.75f), y);
	DD_EXPECT(t, filled != empty);
	n = basic_find(fx, &v.view, ID_PROGRESS, 0, NULL);
	DD_EXPECT_EQ_U64(t, UI_ROLE_PROGRESS, n.node.role);
	DD_EXPECT_NEAR(t, 0.5, n.node.value, 1e-9);
	DD_EXPECT_NEAR(t, 1.0, n.node.max, 1e-9);
	v.progress.value = 1.0;
	ui_update(&v.view, ID_PROGRESS);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, filled, ui_test_pixel(&fx->window, 0, (int32_t)(r.x + r.width * 0.75f), y));
	ui_test_end(fx);
}

static void test_progress_indeterminate_moves(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	uint64_t before;
	basic_node n;
	basic_init(&v);
	v.progress.indeterminate = 1;
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	before = ui_test_image_hash(ui_test_pixels(&fx->window, 0));
	ui_test_advance(&fx->window, 0.4);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, before != ui_test_image_hash(ui_test_pixels(&fx->window, 0)));
	n = basic_find(fx, &v.view, ID_PROGRESS, 0, NULL);
	DD_EXPECT(t, (n.node.state & UI_STATE_BUSY) != 0);
	ui_test_end(fx);
}

static void test_a_hidden_animation_asks_for_no_wake(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	uint32_t wakes;
	basic_init(&v);
	v.progress.indeterminate = 1;
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	ui_test_advance(&fx->window, 0.1);
	wakes = fx->host.wakes;
	fx->host.now += 0.1;
	DD_EXPECT(t, ui_window_tick_hidden(fx->window.w, fx->host.now));
	DD_EXPECT_EQ_U64(t, wakes, fx->host.wakes);
	/* A timer still wakes it, at the timer's time and no sooner. */
	DD_EXPECT_OK(t, ui_view_timer(&v.view, 7, 500));
	fx->host.now += 0.1;
	DD_EXPECT(t, ui_window_tick_hidden(fx->window.w, fx->host.now));
	DD_EXPECT(t, fx->host.wake_at > fx->host.now + 0.3);
	DD_EXPECT_OK(t, ui_view_timer(&v.view, 7, 0));
	/* Seen again, the animation goes on and asks for its next frame. */
	ui_test_advance(&fx->window, 0.1);
	DD_EXPECT_NEAR(t, fx->host.now + 1.0 / 60.0, fx->host.wake_at, 0.001);
	ui_test_end(fx);
}

static void test_progress_ring_and_golden(dd_test* t)
{
	basic_view v;
	ui_test_fixture* fx;
	ld_rectf r;
	basic_init(&v);
	v.ring.value = 0.25;
	v.progress.failed = 1;
	fx = basic_begin(t, NULL, &v.view);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_RING);
	DD_EXPECT_NEAR(t, 24.0, (double)r.width, 0.5);
	DD_EXPECT_NEAR(t, 24.0, (double)r.height, 0.5);
	(void)ui_test_golden(t, "plain_basic_dark", ui_test_pixels(&fx->window, 0));
	ui_test_end(fx);
}

static const dd_test_case basic_cases[] = {
	{"label_text_sources", test_label_text_sources},
	{"label_measures_its_text", test_label_measures_its_text},
	{"label_link_is_pressed", test_label_link_is_pressed},
	{"label_selects_and_copies", test_label_selects_and_copies},
	{"label_link_style_presses", test_label_link_style_presses},
	{"label_agent_presses_link", test_label_agent_presses_link},
	{"icon_is_its_size", test_icon_is_its_size},
	{"picture_asks_the_view", test_picture_asks_the_view},
	{"picture_waits_while_pending", test_picture_waits_while_pending},
	{"picture_press", test_picture_press},
	{"separator_draws_a_line", test_separator_draws_a_line},
	{"progress_fills_to_its_value", test_progress_fills_to_its_value},
	{"progress_indeterminate_moves", test_progress_indeterminate_moves},
	{"a_hidden_animation_asks_for_no_wake", test_a_hidden_animation_asks_for_no_wake},
	{"progress_ring_and_golden", test_progress_ring_and_golden},
};

const dd_test_suite ui_plain_basic_suite = {"plain_basic", basic_cases, sizeof basic_cases / sizeof basic_cases[0]};
