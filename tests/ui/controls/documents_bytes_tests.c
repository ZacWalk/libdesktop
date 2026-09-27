// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 3's suites over bytes: the hex view - its rows of address, hexadecimal and text, bytes typed over
// in place and undone, the keys and the pointer moving and selecting, copying and pasting in either column, bytes
// that are read-only, the agent's actions - and the character cells of a text screen - their attributes' colours
// drawn, their zoom fitted, the pointer's selection copied as text, keys and text passed to the program, the cursor
// blinking, a palette of the application's, the agent's actions and the snapshot.

#include "ui_tests.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_documents_hex_suite;

enum
{
	ID_HEX = 1,
};

/* ---- Helpers -------------------------------------------------------------------------------------------------- */

typedef struct bytes_node
{
	bool found;
	ui_snapshot_node node;
	char text[1024];
} bytes_node;

static bytes_node bytes_find(ui_test_fixture* fx, const ui_view* view, uint32_t id)
{
	bytes_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	const ui_snapshot_node* n;
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	n = ui_test_node_of(s, view->index, id);
	if (n != NULL)
	{
		const dd_string text = ui_snapshot_string(s, n->text);
		const size_t len = text.len < sizeof out.text - 1 ? text.len : sizeof out.text - 1;
		out.found = true;
		out.node = *n;
		if (len != 0)
		{
			memcpy(out.text, text.p, len);
		}
		out.text[len] = 0;
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

static ui_action bytes_action(const ui_view* view, uint32_t kind, uint32_t id)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_TEST;
	a.view = view->index;
	a.id = id;
	return a;
}

static ui_test_fixture* bytes_begin(dd_test* t, ui_view* view, int32_t width, int32_t height)
{
	ld_size size;
	ui_test_fixture* fx;
	size.width = width;
	size.height = height;
	fx = ui_test_begin(t, NULL, size, 1.0f);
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

static dd_string bytes_clipboard(const ui_test_fixture* fx)
{
	return dd_string_make(fx->host.clipboard, fx->host.clipboard_len);
}

static void bytes_set_clipboard(ui_test_fixture* fx, const char* text)
{
	const size_t n = strlen(text);
	memcpy(fx->host.clipboard, text, n);
	fx->host.clipboard_len = n;
	fx->host.clipboard_has = true;
}

static uint64_t bytes_last_item(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->item : UINT64_MAX;
}

static int64_t bytes_last_value(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->value : INT64_MIN;
}

/* ---- The hex view --------------------------------------------------------------------------------------------- */

typedef struct hex_view
{
	ui_view view;
	ui_hex_state hex;
	uint8_t mem[64];
} hex_view;

static const ui_def hex_defs[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_HEX, .id = ID_HEX, .state = offsetof(hex_view, hex), .grow = 1},
};

/* "Hello, world!" and zeros, at 0xC000, shown and bound - writable where it says. */
static ui_test_fixture* hex_begin(dd_test* t, hex_view* v, bool writable)
{
	ui_test_fixture* fx;
	ui_bytes bytes;
	memset(v, 0, sizeof *v);
	v->view.def = hex_defs;
	v->view.count = (uint32_t)(sizeof hex_defs / sizeof hex_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("memory");
	memcpy(v->mem, "Hello, world!", 13);
	fx = bytes_begin(t, &v->view, 640, 480);
	if (fx == NULL)
	{
		return NULL;
	}
	memset(&bytes, 0, sizeof bytes);
	bytes.bytes = dd_slice_u8_make(v->mem, sizeof v->mem);
	bytes.base = 0xC000;
	bytes.flags = writable ? (uint32_t)UI_BYTES_WRITABLE : 0u;
	if (!DD_EXPECT_OK(t, ui_bind_bytes(&v->view, ID_HEX, bytes)))
	{
		ui_test_end(fx);
		return NULL;
	}
	(void)ui_test_frame(&fx->window);
	return fx;
}

static void test_hex_rows_and_snapshot(dd_test* t)
{
	hex_view v;
	bytes_node n;
	ui_test_fixture* fx = hex_begin(t, &v, true);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 4, v.hex.digits);
	n = bytes_find(fx, &v.view, ID_HEX);
	if (DD_EXPECT(t, n.found))
	{
		static const char row0[] = "C000  48 65 6C 6C 6F 2C 20 77  6F 72 6C 64 21 00 00 00  |Hello, world!...|\n";
		static const char row1[] = "C010  00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00  |................|";
		DD_EXPECT(t, strncmp(n.text, row0, sizeof row0 - 1) == 0);
		DD_EXPECT(t, strncmp(n.text + sizeof row0 - 1, row1, sizeof row1 - 1) == 0);
		DD_EXPECT_EQ_U64(t, UI_ROLE_DOCUMENT, n.node.role);
		DD_EXPECT(t, (n.node.state & UI_STATE_READ_ONLY) == 0);
		DD_EXPECT(t, (n.node.actions & (UI_CAN_SET_TEXT | UI_CAN_SET_VALUE)) == (UI_CAN_SET_TEXT | UI_CAN_SET_VALUE));
		DD_EXPECT_NEAR(t, 64.0, n.node.max, 0.0);
	}
	ui_test_end(fx);
}

static void test_hex_types_and_undoes(dd_test* t)
{
	hex_view v;
	ui_test_fixture* fx = hex_begin(t, &v, true);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_HEX));
	(void)ui_test_type(&fx->window, "7A");
	DD_EXPECT_EQ_U64(t, 0x7A, v.mem[0]);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_EQ_U64(t, 0, bytes_last_item(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_EQ_I64(t, 0x7A, bytes_last_value(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_EQ_U64(t, 1, v.hex.caret);
	/* Not a digit: nothing. */
	(void)ui_test_type(&fx->window, "g");
	DD_EXPECT_EQ_U64(t, 0x65, v.mem[1]);
	/* The byte's two digits are one step of undo. */
	(void)ui_test_key(&fx->window, 'Z', UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 0x48, v.mem[0]);
	DD_EXPECT_EQ_I64(t, 0x48, bytes_last_value(&fx->heard, UI_EV_CHANGE));
	(void)ui_test_key(&fx->window, 'Y', UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 0x7A, v.mem[0]);
	/* The low digit alone. */
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT_EQ_U64(t, 1, v.hex.nibble);
	(void)ui_test_type(&fx->window, "f");
	DD_EXPECT_EQ_U64(t, 0x7F, v.mem[0]);
	ui_test_end(fx);
}

static void test_hex_text_column(dd_test* t)
{
	hex_view v;
	ui_test_fixture* fx = hex_begin(t, &v, true);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_HEX));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT_EQ_U64(t, 1, v.hex.in_text);
	(void)ui_test_type(&fx->window, "Hi");
	DD_EXPECT(t, memcmp(v.mem, "Hillo", 5) == 0);
	/* "H" was already there: only the "i" changed a byte. */
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_EQ_U64(t, 1, bytes_last_item(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_EQ_I64(t, 'i', bytes_last_value(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_EQ_U64(t, 2, v.hex.caret);
	ui_test_end(fx);
}

static void test_hex_navigates_and_copies(dd_test* t)
{
	hex_view v;
	ui_test_fixture* fx = hex_begin(t, &v, true);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_HEX));
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT(t, v.hex.caret == 0 && v.hex.nibble == 1);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, 0);
	DD_EXPECT(t, v.hex.caret == 1 && v.hex.nibble == 0);
	(void)ui_test_key(&fx->window, UI_KEY_DOWN, 0);
	DD_EXPECT_EQ_U64(t, 17, v.hex.caret);
	(void)ui_test_key(&fx->window, UI_KEY_END, 0);
	DD_EXPECT_EQ_U64(t, 31, v.hex.caret);
	(void)ui_test_key(&fx->window, UI_KEY_HOME, 0);
	DD_EXPECT_EQ_U64(t, 16, v.hex.caret);
	(void)ui_test_key(&fx->window, UI_KEY_END, UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 63, v.hex.caret);
	(void)ui_test_key(&fx->window, UI_KEY_UP, 0);
	DD_EXPECT_EQ_U64(t, 47, v.hex.caret);
	(void)ui_test_key(&fx->window, UI_KEY_HOME, UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 0, v.hex.caret);
	(void)ui_test_key(&fx->window, UI_KEY_PAGE_DOWN, 0);
	DD_EXPECT_EQ_U64(t, 63, v.hex.caret);
	(void)ui_test_key(&fx->window, UI_KEY_HOME, UI_MOD_CTRL);
	/* Shift extends a byte at a time; a copy is as the caret's column shows the bytes. */
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, UI_MOD_SHIFT);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, UI_MOD_SHIFT);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, UI_MOD_SHIFT);
	DD_EXPECT(t, v.hex.anchor == 0 && v.hex.caret == 3);
	{
		const ui_test_heard* h = ui_test_last(&fx->heard, UI_EV_SELECT);
		if (DD_EXPECT(t, h != NULL))
		{
			DD_EXPECT_EQ_U64(t, 4, h->item);
			DD_EXPECT_EQ_U64(t, 3, (uint64_t)h->value);
		}
	}
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "48 65 6C", bytes_clipboard(fx));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "Hel", bytes_clipboard(fx));
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	DD_EXPECT(t, v.hex.anchor == 0 && v.hex.caret == 64);
	ui_test_end(fx);
}

static void test_hex_pastes(dd_test* t)
{
	hex_view v;
	ui_action a;
	ui_test_fixture* fx = hex_begin(t, &v, true);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_HEX));
	a = bytes_action(&v.view, (uint32_t)UI_DO_SELECT, ID_HEX);
	a.key = 5;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 4, v.hex.caret);
	bytes_set_clipboard(fx, "DE AD BE EF");
	(void)ui_test_key(&fx->window, 'V', UI_MOD_CTRL);
	DD_EXPECT(t, v.mem[4] == 0xDE && v.mem[5] == 0xAD && v.mem[6] == 0xBE && v.mem[7] == 0xEF);
	DD_EXPECT_EQ_U64(t, 4, ui_test_count(&fx->heard, UI_EV_CHANGE));
	DD_EXPECT_EQ_U64(t, 8, v.hex.caret);
	/* In the text column the clipboard's bytes go in as they are. */
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	bytes_set_clipboard(fx, "XYZ");
	(void)ui_test_key(&fx->window, 'V', UI_MOD_CTRL);
	DD_EXPECT(t, memcmp(v.mem + 8, "XYZ", 3) == 0);
	/* What spells no bytes changes none. */
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	bytes_set_clipboard(fx, "not hex");
	(void)ui_test_key(&fx->window, 'V', UI_MOD_CTRL);
	DD_EXPECT(t, memcmp(v.mem + 8, "XYZ", 3) == 0);
	ui_test_end(fx);
}

static void test_hex_pointer(dd_test* t)
{
	hex_view v;
	ld_rectf r;
	float cw;
	float pad;
	ld_pointf from;
	ld_pointf to;
	ui_test_fixture* fx = hex_begin(t, &v, true);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_HEX);
	cw = v.hex.cell_width;
	pad = (float)(int32_t)(cw * 0.5f);
	/* Columns: four of the address and two spaces, then three a byte; the text column after the bar at 56. */
	(void)ui_test_click(&fx->window, r.x + pad + (13.0f + 0.5f) * cw, r.y + v.hex.row_height * 0.5f);
	DD_EXPECT(t, v.hex.caret == 2 && v.hex.nibble == 1 && v.hex.in_text == 0);
	(void)ui_test_click(&fx->window, r.x + pad + (62.0f + 0.5f) * cw, r.y + v.hex.row_height * 1.5f);
	DD_EXPECT(t, v.hex.caret == 21 && v.hex.in_text == 1);
	from.x = r.x + pad + (6.0f + 0.5f) * cw;
	from.y = r.y + v.hex.row_height * 0.5f;
	to.x = r.x + pad + (15.0f + 0.5f) * cw;
	to.y = from.y;
	(void)ui_test_drag(&fx->window, from, to, 4);
	DD_EXPECT(t, v.hex.anchor == 0 && v.hex.caret == 4 && v.hex.in_text == 0);
	(void)ui_test_right_click(&fx->window, from.x, from.y);
	DD_EXPECT_EQ_U64(t, 1, bytes_last_item(&fx->heard, UI_EV_CONTEXT));
	ui_test_end(fx);
}

/* The bar's thumb and track, and a selection dragged past the end, scroll as the wheel does: the view hears it. */
static void test_hex_pointer_scrolls_tell_the_view(dd_test* t)
{
	hex_view v;
	ui_test_fixture* fx = hex_begin(t, &v, false);
	if (fx == NULL)
	{
		return;
	}
	ui_test_resize(&fx->window, (ld_size){800, (int32_t)(v.hex.row_height * 3.0f)}, 1.0f);
	(void)ui_test_frame(&fx->window);
	const ld_rectf r = ui_test_rect(&v.view, ID_HEX);
	const ld_pointf top = {r.x + r.width - 3.0f, r.y + 3.0f};
	const ld_pointf bottom = {top.x, r.y + r.height - 2.0f};
	const ld_pointf text = {r.x + r.width * 0.25f, top.y};
	(void)ui_test_drag(&fx->window, top, (ld_pointf){top.x, r.y + r.height * 4.0f}, 4);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.hex.first_row != 0);
	DD_EXPECT_EQ_U64(t, v.hex.first_row + 1u, bytes_last_item(&fx->heard, UI_EV_VIEW));

	(void)ui_test_drag(&fx->window, bottom, (ld_pointf){top.x, r.y - r.height * 4.0f}, 4);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, v.hex.first_row);
	DD_EXPECT_EQ_U64(t, 1, bytes_last_item(&fx->heard, UI_EV_VIEW));
	(void)ui_test_click(&fx->window, bottom.x, bottom.y);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.hex.first_row != 0);
	DD_EXPECT_EQ_U64(t, v.hex.first_row + 1u, bytes_last_item(&fx->heard, UI_EV_VIEW));

	(void)ui_test_drag(&fx->window, text, (ld_pointf){text.x, r.y - 20.0f}, 6);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0, v.hex.first_row);
	DD_EXPECT_EQ_U64(t, 1, bytes_last_item(&fx->heard, UI_EV_VIEW));
	ui_test_end(fx);
}

static void test_hex_read_only(dd_test* t)
{
	hex_view v;
	bytes_node n;
	ui_action a;
	ui_test_fixture* fx = hex_begin(t, &v, false);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_HEX));
	(void)ui_test_type(&fx->window, "00");
	DD_EXPECT_EQ_U64(t, 0x48, v.mem[0]);
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&fx->heard, UI_EV_CHANGE));
	n = bytes_find(fx, &v.view, ID_HEX);
	DD_EXPECT(t, (n.node.state & UI_STATE_READ_ONLY) != 0);
	DD_EXPECT(t, (n.node.actions & UI_CAN_SET_TEXT) == 0);
	a = bytes_action(&v.view, (uint32_t)UI_DO_SET_TEXT, ID_HEX);
	a.text = dd_string_cstr("00");
	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, ui_window_act(fx->window.w, &a));
	/* Still it moves, selects and copies. */
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, UI_MOD_SHIFT);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "48", bytes_clipboard(fx));
	ui_test_end(fx);
}

static void test_hex_by_the_agent(dd_test* t)
{
	hex_view v;
	ui_action a;
	ui_test_fixture* fx = hex_begin(t, &v, true);
	if (fx == NULL)
	{
		return;
	}
	a = bytes_action(&v.view, (uint32_t)UI_DO_SELECT, ID_HEX);
	a.key = 17;
	a.number = 4.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, v.hex.anchor == 16 && v.hex.caret == 20);
	DD_EXPECT_EQ_U64(t, 21, bytes_last_item(&fx->heard, UI_EV_SELECT));
	a = bytes_action(&v.view, (uint32_t)UI_DO_SET_TEXT, ID_HEX);
	a.text = dd_string_cstr("01 02");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, v.mem[16] == 1 && v.mem[17] == 2 && v.mem[18] == 0);
	DD_EXPECT_EQ_U64(t, 18, v.hex.caret);
	a.text = dd_string_cstr("zz");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	a = bytes_action(&v.view, (uint32_t)UI_DO_SET_VALUE, ID_HEX);
	a.number = 255.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 0xFF, v.mem[18]);
	a.number = 256.0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	a = bytes_action(&v.view, (uint32_t)UI_DO_SCROLL, ID_HEX);
	a.key = 64;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	a.key = 65;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	/* Bytes whose rows are too wide are refused. */
	{
		ui_bytes wide;
		memset(&wide, 0, sizeof wide);
		wide.bytes = dd_slice_u8_make(v.mem, sizeof v.mem);
		wide.row = 65;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_bytes(&v.view, ID_HEX, wide));
	}
	ui_test_end(fx);
}

static void test_hex_scrolls_with_its_parent(dd_test* t)
{
	typedef struct nested_hex_view
	{
		ui_view view;
		ui_scroll_state scroll;
		ui_hex_state hex;
	} nested_hex_view;
	static const ui_def defs[] = {
		{.kind = UI_SCROLL, .children = 1, .state = offsetof(nested_hex_view, scroll)},
		{.kind = UI_COLUMN, .children = 3},
		{.kind = UI_SPACER, .height = 40},
		{.kind = UI_HEX,
	     .id = ID_HEX,
	     .flags = UI_READ_ONLY | UI_SCROLL_CONTENT,
	     .state = offsetof(nested_hex_view, hex)},
		{.kind = UI_SPACER, .height = 60},
	};
	nested_hex_view v = {0};
	uint8_t bytes[512] = {0};
	v.view.def = defs;
	v.view.count = (uint32_t)(sizeof defs / sizeof defs[0]);
	v.view.size = (uint32_t)sizeof v;
	ui_test_fixture* fx = bytes_begin(t, &v.view, 210, 180);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, ui_bind_bytes(&v.view, ID_HEX, (ui_bytes){.bytes = dd_slice_u8_make(bytes, sizeof bytes)}));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.hex.control.bounds.height > 32.0f * v.hex.row_height);
	DD_EXPECT_NEAR(t, (double)(v.hex.control.bounds.height + 100.0f), (double)v.scroll.scroll.content.height, 0.01);
	DD_EXPECT(t, ui_test_wheel(&fx->window, 50, 100, 0, 100));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, 100.0, (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.hex.scroll.offset.y, 0.01);
	bytes_node n = bytes_find(fx, &v.view, ID_HEX);
	DD_EXPECT(t, n.found && (n.node.state & UI_STATE_SCROLLABLE) == 0 && strncmp(n.text, "0000", 4) != 0);
	ui_reveal(&v.view, ID_HEX, sizeof bytes);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)(v.scroll.scroll.content.height - 60.0 - (double)v.scroll.scroll.viewport.height),
	               (double)v.scroll.scroll.offset.y, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.hex.scroll.offset.y, 0.01);
	ui_test_end(fx);
}

static void test_hex_golden(dd_test* t)
{
	hex_view v;
	ui_test_fixture* fx = hex_begin(t, &v, true);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_HEX));
	(void)ui_test_type(&fx->window, "4A");
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, UI_MOD_SHIFT);
	(void)ui_test_key(&fx->window, UI_KEY_RIGHT, UI_MOD_SHIFT);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_golden(t, "documents_hex", ui_test_pixels(&fx->window, 0));
	ui_test_end(fx);
}

/* A byte a row through 24 MiB: far down, past where a float holds a row's dip, a wheel moves the view one row. */
static void test_hex_scrolls_far_precisely(dd_test* t)
{
	static uint8_t far_bytes[24u << 20];
	hex_view v;
	ui_bytes bytes;
	ui_test_fixture* fx;
	double before;
	uint64_t row;
	memset(&v, 0, sizeof v);
	v.view.def = hex_defs;
	v.view.count = (uint32_t)(sizeof hex_defs / sizeof hex_defs[0]);
	v.view.size = (uint32_t)sizeof v;
	v.view.name = dd_string_cstr("memory");
	fx = bytes_begin(t, &v.view, 640, 480);
	if (fx == NULL)
	{
		return;
	}
	memset(&bytes, 0, sizeof bytes);
	bytes.bytes = dd_slice_u8_make(far_bytes, sizeof far_bytes);
	bytes.row = 1;
	if (!DD_EXPECT_OK(t, ui_bind_bytes(&v.view, ID_HEX, bytes)))
	{
		ui_test_end(fx);
		return;
	}
	(void)ui_test_frame(&fx->window);
	DD_EXPECT(t, v.hex.scroll.content.height > 3.0e8);
	DD_EXPECT(t, ui_focus(&v.view, ID_HEX));
	(void)ui_test_key(&fx->window, UI_KEY_END, UI_MOD_CTRL);
	(void)ui_test_frame(&fx->window);
	row = v.hex.first_row;
	DD_EXPECT(t, row > 20000000u);
	before = v.hex.scroll.offset.y;
	DD_EXPECT_NEAR(t, (double)row * (double)v.hex.row_height, before, (double)v.hex.row_height);
	(void)ui_test_wheel(&fx->window, 100.0f, 100.0f, 0.0f, -v.hex.row_height);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_NEAR(t, (double)v.hex.row_height, fabs(v.hex.scroll.offset.y - before), 0.001);
	DD_EXPECT_EQ_U64(t, (uint64_t)(v.hex.scroll.offset.y / (double)v.hex.row_height) + 1u,
	                 bytes_last_item(&fx->heard, UI_EV_VIEW));
	DD_EXPECT_EQ_U64(t, row - 1u, (uint64_t)(v.hex.scroll.offset.y / (double)v.hex.row_height));
	ui_test_end(fx);
}

static const dd_test_case hex_cases[] = {
	{"hex_rows_and_snapshot", test_hex_rows_and_snapshot},
	{"hex_types_and_undoes", test_hex_types_and_undoes},
	{"hex_text_column", test_hex_text_column},
	{"hex_navigates_and_copies", test_hex_navigates_and_copies},
	{"hex_pastes", test_hex_pastes},
	{"hex_pointer", test_hex_pointer},
	{"hex_pointer_scrolls_tell_the_view", test_hex_pointer_scrolls_tell_the_view},
	{"hex_read_only", test_hex_read_only},
	{"hex_scrolls_with_its_parent", test_hex_scrolls_with_its_parent},
	{"hex_scrolls_far_precisely", test_hex_scrolls_far_precisely},
	{"hex_by_the_agent", test_hex_by_the_agent},
	{"hex_golden", test_hex_golden},
};

const dd_test_suite ui_documents_hex_suite = {"documents_hex", hex_cases, sizeof hex_cases / sizeof hex_cases[0]};
