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
extern const dd_test_suite ui_documents_cells_suite;

enum
{
	ID_HEX = 1,
	ID_CELLS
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

static dd_string bytes_last_text(const ui_test_recorder* r, uint16_t type)
{
	const ui_test_heard* h = ui_test_last(r, type);
	return h != NULL ? h->text : dd_string_cstr("(none heard)");
}

/* A ui_color, 0xAABBGGRR, as ui_test_pixel gives it: 0xAARRGGBB. */
static uint32_t bytes_argb(ui_color c)
{
	return (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu);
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
	{"hex_read_only", test_hex_read_only},
	{"hex_scrolls_with_its_parent", test_hex_scrolls_with_its_parent},
	{"hex_scrolls_far_precisely", test_hex_scrolls_far_precisely},
	{"hex_by_the_agent", test_hex_by_the_agent},
	{"hex_golden", test_hex_golden},
};

const dd_test_suite ui_documents_hex_suite = {"documents_hex", hex_cases, sizeof hex_cases / sizeof hex_cases[0]};

/* ---- The character cells -------------------------------------------------------------------------------------- */

typedef struct cells_view
{
	ui_view view;
	ui_cells_state cells;
	uint8_t screen[10 * 3 * 2];
	ui_color palette[16];
} cells_view;

static const ui_def cells_defs[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_CELLS, .id = ID_CELLS, .state = offsetof(cells_view, cells), .grow = 1},
};

/* Ten columns by three rows: "HELLO" white on blue; "DOS  C:\" grey on black, the cursor after "DOS"; a box's corner,
   edge and corner yellow on red, and a grey X that blinks. */
static void cells_fill(cells_view* v)
{
	static const char* const rows[3] = {"HELLO     ", "DOS  C:\\  ", "\xC9\xCD\xBB  X    "};
	static const uint8_t attrs[3] = {0x1F, 0x07, 0x4E};
	uint32_t r;
	uint32_t c;
	for (r = 0; r < 3; ++r)
	{
		for (c = 0; c < 10; ++c)
		{
			v->screen[(r * 10 + c) * 2] = (uint8_t)rows[r][c];
			v->screen[(r * 10 + c) * 2 + 1] = attrs[r];
		}
	}
	v->screen[(2 * 10 + 5) * 2 + 1] = 0x87;
}

static ui_cells cells_binding(cells_view* v, bool palette)
{
	ui_cells cs;
	memset(&cs, 0, sizeof cs);
	cs.cells = dd_view_u8_make(v->screen, sizeof v->screen);
	cs.columns = 10;
	cs.rows = 3;
	cs.cursor_x = 3;
	cs.cursor_y = 1;
	if (palette)
	{
		cs.palette.p = v->palette;
		cs.palette.len = 16;
	}
	return cs;
}

static ui_test_fixture* cells_begin(dd_test* t, cells_view* v, int32_t width, int32_t height)
{
	ui_test_fixture* fx;
	memset(v, 0, sizeof *v);
	v->view.def = cells_defs;
	v->view.count = (uint32_t)(sizeof cells_defs / sizeof cells_defs[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("screen");
	cells_fill(v);
	fx = bytes_begin(t, &v->view, width, height);
	if (fx == NULL)
	{
		return NULL;
	}
	if (!DD_EXPECT_OK(t, ui_bind_cells(&v->view, ID_CELLS, cells_binding(v, false))))
	{
		ui_test_end(fx);
		return NULL;
	}
	(void)ui_test_frame(&fx->window);
	return fx;
}

/* A point column cells across and row cells down from the grid's corner, in the window's pixels. */
static ld_pointf cells_point(const cells_view* v, float column, float row)
{
	ld_pointf p;
	p.x = v->view.bounds.x + v->cells.origin.x + column * v->cells.cell.width;
	p.y = v->view.bounds.y + v->cells.origin.y + row * v->cells.cell.height;
	return p;
}

static uint32_t cells_pixel(const ui_test_fixture* fx, ld_pointf p)
{
	return ui_test_pixel(&fx->window, 0, (int32_t)p.x, (int32_t)p.y);
}

static void cells_fit(ui_test_fixture* fx, cells_view* v, uint32_t fit)
{
	v->cells.fit = fit;
	ui_update(&v->view, ID_CELLS);
	(void)ui_test_frame(&fx->window);
}

static void test_cells_draws_attributes(dd_test* t)
{
	cells_view v;
	ui_test_fixture* fx = cells_begin(t, &v, 192, 96);
	if (fx == NULL)
	{
		return;
	}
	/* The grid of 9.6 by 16 dips fits twice over, exactly. */
	DD_EXPECT_EQ_U64(t, 200, v.cells.zoom);
	DD_EXPECT_NEAR(t, 19.2, (double)v.cells.cell.width, 0.01);
	DD_EXPECT_NEAR(t, 32.0, (double)v.cells.cell.height, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.cells.origin.x, 0.01);
	DD_EXPECT_NEAR(t, 0.0, (double)v.cells.origin.y, 0.01);
	/* A blank shows its attribute's background in the VGA's colours: blue, black, red. */
	DD_EXPECT_EQ_U64(t, 0xFF0000AAu, cells_pixel(fx, cells_point(&v, 7.5f, 0.5f)));
	DD_EXPECT_EQ_U64(t, 0xFF000000u, cells_pixel(fx, cells_point(&v, 8.5f, 1.5f)));
	DD_EXPECT_EQ_U64(t, 0xFFAA0000u, cells_pixel(fx, cells_point(&v, 3.5f, 2.5f)));
	DD_EXPECT_EQ_U64(t, bytes_argb(0xFF0000AAu), cells_pixel(fx, cells_point(&v, 4.5f, 2.5f)));
	ui_test_end(fx);
}

static void test_cells_fit_their_zoom(dd_test* t)
{
	cells_view v;
	ld_rectf r;
	ld_size small = {48, 24};
	ui_test_fixture* fx = cells_begin(t, &v, 640, 480);
	if (fx == NULL)
	{
		return;
	}
	r = ui_test_rect(&v.view, ID_CELLS);
	DD_EXPECT_NEAR(t, 640.0, (double)r.width, 0.5);
	DD_EXPECT_NEAR(t, 480.0, (double)r.height, 0.5);
	/* Six times the grid fits across, ten down: six, centred. */
	DD_EXPECT_EQ_U64(t, 600, v.cells.zoom);
	DD_EXPECT_NEAR(t, 57.6, (double)v.cells.cell.width, 0.01);
	DD_EXPECT_NEAR(t, 32.0, (double)v.cells.origin.x, 0.5);
	DD_EXPECT_NEAR(t, 96.0, (double)v.cells.origin.y, 0.5);
	cells_fit(fx, &v, UI_FIT_COVER);
	DD_EXPECT_EQ_U64(t, 1000, v.cells.zoom);
	cells_fit(fx, &v, UI_FIT_STRETCH);
	DD_EXPECT_EQ_U64(t, 667, v.cells.zoom);
	cells_fit(fx, &v, UI_FIT_INTEGER);
	DD_EXPECT_EQ_U64(t, 600, v.cells.zoom);
	/* Smaller than the grid, INTEGER keeps it whole and CONTAIN shrinks it. */
	ui_test_resize(&fx->window, small, 1.0f);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 100, v.cells.zoom);
	cells_fit(fx, &v, UI_FIT_CONTAIN);
	DD_EXPECT_EQ_U64(t, 50, v.cells.zoom);
	ui_test_end(fx);
}

static void test_cells_selects_and_copies(dd_test* t)
{
	static const char all[] = "HELLO\r\nDOS  C:\\\r\n\xE2\x95\x94\xE2\x95\x90\xE2\x95\x97  X";
	cells_view v;
	const ui_test_heard* h;
	ld_pointf word;
	ui_action a;
	ui_test_fixture* fx = cells_begin(t, &v, 192, 96);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_drag(&fx->window, cells_point(&v, 0.5f, 0.5f), cells_point(&v, 5.5f, 0.5f), 4);
	DD_EXPECT(t, v.cells.select_from == 0 && v.cells.select_to == 6);
	h = ui_test_last(&fx->heard, UI_EV_SELECT);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, 1, h->item);
		DD_EXPECT_EQ_U64(t, 6, (uint64_t)h->value);
	}
	(void)ui_test_frame(&fx->window);
	/* Selected cells show their colours swapped: the selected blank is white. */
	DD_EXPECT_EQ_U64(t, 0xFFFFFFFFu, cells_pixel(fx, cells_point(&v, 5.5f, 0.5f)));
	DD_EXPECT_EQ_U64(t, 0xFF0000AAu, cells_pixel(fx, cells_point(&v, 6.5f, 0.5f)));
	/* Copied a row at a time, its trailing blanks dropped, code page 437 as UTF-8. */
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, "HELLO", bytes_clipboard(fx));
	/* Ctrl+A is the program's; Select All is a command's. */
	ui_test_recorder_clear(&fx->heard);
	(void)ui_test_key(&fx->window, 'A', UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_KEY));
	DD_EXPECT(t, v.cells.select_from == 0 && v.cells.select_to == 6);
	a = bytes_action(&v.view, (uint32_t)UI_DO_PRESS, 0);
	a.command = (uint32_t)UI_CMD_SELECT_ALL;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, v.cells.select_from == 0 && v.cells.select_to == 30);
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_STR(t, all, bytes_clipboard(fx));
	word = cells_point(&v, 6.5f, 1.5f);
	(void)ui_test_double_click(&fx->window, word.x, word.y);
	DD_EXPECT(t, v.cells.select_from == 15 && v.cells.select_to == 18);
	(void)ui_test_key(&fx->window, UI_KEY_INSERT, UI_MOD_CTRL);
	DD_EXPECT_STR(t, "C:\\", bytes_clipboard(fx));
	(void)ui_test_key(&fx->window, UI_KEY_ESCAPE, 0);
	DD_EXPECT(t, v.cells.select_from == v.cells.select_to);
	DD_EXPECT_EQ_U64(t, 0, bytes_last_item(&fx->heard, UI_EV_SELECT));
	ui_test_end(fx);
}

static void test_cells_pass_keys_and_text(dd_test* t)
{
	cells_view v;
	const ui_test_heard* h;
	ui_test_fixture* fx = cells_begin(t, &v, 192, 96);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT(t, ui_focus(&v.view, ID_CELLS));
	ui_test_recorder_clear(&fx->heard);
	/* Every key the cells do not take is the program's, pressed and released. */
	(void)ui_test_key(&fx->window, 'Q', 0);
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&fx->heard, UI_EV_KEY));
	h = ui_test_last(&fx->heard, UI_EV_KEY);
	if (DD_EXPECT(t, h != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_CELLS, h->id);
		DD_EXPECT_EQ_U64(t, UI_IN_KEY_UP, (uint64_t)h->value & 0xFFFFu);
	}
	(void)ui_test_type(&fx->window, "dir");
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_TEXT));
	DD_EXPECT_STR(t, "dir", bytes_last_text(&fx->heard, UI_EV_TEXT));
	/* Ctrl+C with nothing selected is the program's too, and so is Tab, which moves no focus. */
	(void)ui_test_key(&fx->window, 'C', UI_MOD_CTRL);
	DD_EXPECT_EQ_U64(t, 4, ui_test_count(&fx->heard, UI_EV_KEY));
	(void)ui_test_key(&fx->window, UI_KEY_TAB, 0);
	DD_EXPECT_EQ_U64(t, 6, ui_test_count(&fx->heard, UI_EV_KEY));
	DD_EXPECT_EQ_U64(t, ID_CELLS, v.view.focus);
	ui_test_end(fx);
}

static void test_cells_cursor_blinks(dd_test* t)
{
	cells_view v;
	ui_cells moved;
	ld_pointf under;
	ui_test_fixture* fx = cells_begin(t, &v, 192, 96);
	if (fx == NULL)
	{
		return;
	}
	/* The cursor is an underline at the foot of its cell, in its cell's grey. */
	under = cells_point(&v, 3.5f, 2.0f);
	under.y -= 2.0f;
	DD_EXPECT_EQ_U64(t, 0xFFAAAAAAu, cells_pixel(fx, under));
	ui_test_advance(&fx->window, 0.6);
	ui_changed(&v.view, ID_CELLS, 0);
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0xFF000000u, cells_pixel(fx, under));
	/* Moved, it shows at once. */
	moved = cells_binding(&v, false);
	moved.cursor_x = 4;
	DD_EXPECT_OK(t, ui_bind_cells(&v.view, ID_CELLS, moved));
	(void)ui_test_frame(&fx->window);
	under = cells_point(&v, 4.5f, 2.0f);
	under.y -= 2.0f;
	DD_EXPECT_EQ_U64(t, 0xFFAAAAAAu, cells_pixel(fx, under));
	ui_test_end(fx);
}

static void test_cells_palette_and_bind_checks(dd_test* t)
{
	cells_view v;
	ui_cells bad;
	uint32_t i;
	ui_test_fixture* fx = cells_begin(t, &v, 192, 96);
	if (fx == NULL)
	{
		return;
	}
	for (i = 0; i < 16; ++i)
	{
		v.palette[i] = 0xFF000000u;
	}
	v.palette[1] = 0xFF00FF00u;
	DD_EXPECT_OK(t, ui_bind_cells(&v.view, ID_CELLS, cells_binding(&v, true)));
	(void)ui_test_frame(&fx->window);
	DD_EXPECT_EQ_U64(t, 0xFF00FF00u, cells_pixel(fx, cells_point(&v, 7.5f, 0.5f)));
	bad = cells_binding(&v, true);
	bad.palette.len = 3;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_cells(&v.view, ID_CELLS, bad));
	bad = cells_binding(&v, false);
	bad.cells.len = sizeof v.screen - 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_cells(&v.view, ID_CELLS, bad));
	bad = cells_binding(&v, false);
	bad.columns = 2000;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_cells(&v.view, ID_CELLS, bad));
	ui_test_end(fx);
}

static void test_cells_by_the_agent(dd_test* t)
{
	static const char screen[] = "HELLO\nDOS  C:\\\n\xE2\x95\x94\xE2\x95\x90\xE2\x95\x97  X";
	cells_view v;
	ui_action a;
	bytes_node n;
	ui_test_fixture* fx = cells_begin(t, &v, 192, 96);
	if (fx == NULL)
	{
		return;
	}
	a = bytes_action(&v.view, (uint32_t)UI_DO_SET_TEXT, ID_CELLS);
	a.text = dd_string_cstr("ver\r");
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_STR(t, "ver\r", bytes_last_text(&fx->heard, UI_EV_TEXT));
	{
		const ui_test_heard* h = ui_test_last(&fx->heard, UI_EV_TEXT);
		if (DD_EXPECT(t, h != NULL))
		{
			DD_EXPECT_EQ_U64(t, UI_VIA_TEST, h->via);
		}
	}
	a.text = dd_string_make(NULL, 0);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_window_act(fx->window.w, &a));
	a = bytes_action(&v.view, (uint32_t)UI_DO_SELECT, ID_CELLS);
	a.key = 11;
	a.number = 3.0;
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT(t, v.cells.select_from == 10 && v.cells.select_to == 13);
	DD_EXPECT_EQ_U64(t, 11, bytes_last_item(&fx->heard, UI_EV_SELECT));
	a.key = 31;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, ui_window_act(fx->window.w, &a));
	n = bytes_find(fx, &v.view, ID_CELLS);
	if (DD_EXPECT(t, n.found))
	{
		DD_EXPECT_STR(t, screen, dd_string_cstr(n.text));
		DD_EXPECT_EQ_U64(t, UI_ROLE_DOCUMENT, n.node.role);
		DD_EXPECT_NEAR(t, 3.0, n.node.value, 0.0);
		DD_EXPECT(t, (n.node.actions & (UI_CAN_SET_TEXT | UI_CAN_SELECT)) == (UI_CAN_SET_TEXT | UI_CAN_SELECT));
	}
	a = bytes_action(&v.view, (uint32_t)UI_DO_CONTEXT, ID_CELLS);
	DD_EXPECT_OK(t, ui_window_act(fx->window.w, &a));
	DD_EXPECT_EQ_U64(t, 1, ui_test_count(&fx->heard, UI_EV_CONTEXT));
	ui_test_end(fx);
}

static void test_cells_golden(dd_test* t)
{
	cells_view v;
	ui_test_fixture* fx = cells_begin(t, &v, 384, 192);
	if (fx == NULL)
	{
		return;
	}
	(void)ui_test_drag(&fx->window, cells_point(&v, 0.5f, 1.5f), cells_point(&v, 2.5f, 1.5f), 2);
	(void)ui_test_frame(&fx->window);
	(void)ui_test_golden(t, "documents_cells", ui_test_pixels(&fx->window, 0));
	ui_test_end(fx);
}

static const dd_test_case cells_cases[] = {
	{"cells_draws_attributes", test_cells_draws_attributes},
	{"cells_fit_their_zoom", test_cells_fit_their_zoom},
	{"cells_selects_and_copies", test_cells_selects_and_copies},
	{"cells_pass_keys_and_text", test_cells_pass_keys_and_text},
	{"cells_cursor_blinks", test_cells_cursor_blinks},
	{"cells_palette_and_bind_checks", test_cells_palette_and_bind_checks},
	{"cells_by_the_agent", test_cells_by_the_agent},
	{"cells_golden", test_cells_golden},
};

const dd_test_suite ui_documents_cells_suite = {"documents_cells", cells_cases,
                                                sizeof cells_cases / sizeof cells_cases[0]};
