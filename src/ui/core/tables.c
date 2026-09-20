// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's tables - strings, commands and their state, menus - with ui's own commands where the
// tables do not word them, keys as names and text, and mnemonics.

#include "core.h"

#include <stdio.h>

/* ---- Translated messages -------------------------------------------------------------------------------------- */

static const ui_messages english_messages = {
	.keyboard_alt = DD_STR("alt"),
	.keyboard_meta = DD_STR("cmd"),
	.keyboard_backspace = DD_STR("backspace"),
	.keyboard_control = DD_STR("ctrl"),
	.keyboard_del = DD_STR("del"),
	.keyboard_down = DD_STR("down"),
	.keyboard_end = DD_STR("end"),
	.keyboard_enter = DD_STR("enter"),
	.keyboard_escape = DD_STR("escape"),
	.keyboard_f1 = DD_STR("F1"),
	.keyboard_f2 = DD_STR("F2"),
	.keyboard_f3 = DD_STR("F3"),
	.keyboard_f4 = DD_STR("F4"),
	.keyboard_f5 = DD_STR("F5"),
	.keyboard_f6 = DD_STR("F6"),
	.keyboard_f7 = DD_STR("F7"),
	.keyboard_f8 = DD_STR("F8"),
	.keyboard_f9 = DD_STR("F9"),
	.keyboard_f10 = DD_STR("F10"),
	.keyboard_f11 = DD_STR("F11"),
	.keyboard_f12 = DD_STR("F12"),
	.keyboard_home = DD_STR("home"),
	.keyboard_insert = DD_STR("insert"),
	.keyboard_left = DD_STR("left"),
	.keyboard_next = DD_STR("page-down"),
	.keyboard_oem_4 = DD_STR("["),
	.keyboard_oem_6 = DD_STR("]"),
	.keyboard_oem_minus = DD_STR("-"),
	.keyboard_oem_plus = DD_STR("+"),
	.keyboard_prior = DD_STR("page-up"),
	.keyboard_right = DD_STR("right"),
	.keyboard_shift = DD_STR("shift"),
	.keyboard_space = DD_STR("space"),
	.keyboard_tab = DD_STR("tab"),
	.keyboard_up = DD_STR("up"),
	.menu_undo = DD_STR("Undo"),
	.menu_cut = DD_STR("Cut"),
	.menu_copy = DD_STR("Copy"),
	.menu_paste = DD_STR("Paste"),
	.menu_delete = DD_STR("Delete"),
	.menu_select_all = DD_STR("Select All"),
};

static const ui_messages* volatile installed_messages = NULL;

void ui_messages_install(const ui_messages* m)
{
	installed_messages = m;
}

const ui_messages* ui_messages_text(void)
{
	const ui_messages* m = installed_messages;
	return m != NULL ? m : &english_messages;
}

static dd_string message_or(dd_string m, dd_string fallback)
{
	return m.len != 0 ? m : fallback;
}

/* ---- ui's own commands ---------------------------------------------------------------------------------------- */

static const ui_command builtin_commands[] = {
	{.id = UI_CMD_CUT,
     .text = DD_STR("Cu&t"),
     .name = DD_STR("cut"),
     .keys = {UI_MOD_CTRL | 'X', UI_MOD_SHIFT | UI_KEY_DELETE}},
	{.id = UI_CMD_COPY,
     .text = DD_STR("&Copy"),
     .name = DD_STR("copy"),
     .keys = {UI_MOD_CTRL | 'C', UI_MOD_CTRL | UI_KEY_INSERT}},
	{.id = UI_CMD_PASTE,
     .text = DD_STR("&Paste"),
     .name = DD_STR("paste"),
     .keys = {UI_MOD_CTRL | 'V', UI_MOD_SHIFT | UI_KEY_INSERT}},
	{.id = UI_CMD_DELETE, .text = DD_STR("&Delete"), .name = DD_STR("delete"), .keys = {UI_KEY_DELETE}},
	{.id = UI_CMD_SELECT_ALL, .text = DD_STR("Select &All"), .name = DD_STR("select_all"), .keys = {UI_MOD_CTRL | 'A'}},
	{.id = UI_CMD_UNDO, .text = DD_STR("&Undo"), .name = DD_STR("undo"), .keys = {UI_MOD_CTRL | 'Z'}},
	{.id = UI_CMD_REDO,
     .text = DD_STR("&Redo"),
     .name = DD_STR("redo"),
     .keys = {UI_MOD_CTRL | 'Y', UI_MOD_CTRL | UI_MOD_SHIFT | 'Z'}},
	{.id = UI_CMD_FIND, .text = DD_STR("&Find..."), .name = DD_STR("find"), .keys = {UI_MOD_CTRL | 'F'}},
	{.id = UI_CMD_FIND_NEXT, .text = DD_STR("Find &Next"), .name = DD_STR("find_next"), .keys = {UI_KEY_F1 + 2}},
	{.id = UI_CMD_FIND_PREVIOUS,
     .text = DD_STR("Find &Previous"),
     .name = DD_STR("find_previous"),
     .keys = {UI_MOD_SHIFT | (UI_KEY_F1 + 2)}},
	{.id = UI_CMD_REPLACE, .text = DD_STR("&Replace..."), .name = DD_STR("replace"), .keys = {UI_MOD_CTRL | 'H'}},
	{.id = UI_CMD_RENAME, .text = DD_STR("Re&name"), .name = DD_STR("rename"), .keys = {UI_KEY_F1 + 1}},
	{.id = UI_CMD_ZOOM_IN,
     .text = DD_STR("Zoom &In"),
     .name = DD_STR("zoom_in"),
     .keys = {UI_MOD_CTRL | UI_KEY_EQUALS, UI_MOD_CTRL | UI_KEY_ADD}},
	{.id = UI_CMD_ZOOM_OUT,
     .text = DD_STR("Zoom &Out"),
     .name = DD_STR("zoom_out"),
     .keys = {UI_MOD_CTRL | UI_KEY_MINUS, UI_MOD_CTRL | UI_KEY_SUBTRACT}},
	{.id = UI_CMD_ZOOM_RESET,
     .text = DD_STR("&Actual Size"),
     .name = DD_STR("zoom_reset"),
     .keys = {UI_MOD_CTRL | '0', UI_MOD_CTRL | UI_KEY_NUMPAD_0}},
	{.id = UI_CMD_CONTEXT_MENU,
     .text = DD_STR("Context &Menu"),
     .name = DD_STR("context_menu"),
     .keys = {UI_KEY_APPS, UI_MOD_SHIFT | (UI_KEY_F1 + 9)}},
	{.id = UI_CMD_NEXT_VIEW, .text = DD_STR("Next &Pane"), .name = DD_STR("next_view"), .keys = {UI_KEY_F1 + 5}},
	{.id = UI_CMD_MINIMISE, .text = DD_STR("Mi&nimise"), .name = DD_STR("minimise"), .icon = 0xE921},
	{.id = UI_CMD_MAXIMISE, .text = DD_STR("Ma&ximise"), .name = DD_STR("maximise"), .icon = 0xE922},
	{.id = UI_CMD_CLOSE, .text = DD_STR("&Close"), .name = DD_STR("close"), .icon = 0xE8BB},
	{.id = UI_CMD_MORE, .text = DD_STR("More"), .name = DD_STR("more"), .icon = 0xE712},
};

static const ui_command* builtin_command(uint32_t id)
{
	size_t i;
	for (i = 0; i < sizeof builtin_commands / sizeof builtin_commands[0]; ++i)
	{
		if (builtin_commands[i].id == id)
		{
			return &builtin_commands[i];
		}
	}
	return NULL;
}

/* ---- The tables ----------------------------------------------------------------------------------------------- */

dd_string ui_app_string(const ui_app_def* tables, uint32_t id)
{
	if (tables == NULL || tables->strings == NULL || id == 0 || id >= tables->string_count)
	{
		return dd_string_make(NULL, 0);
	}
	return tables->strings[id];
}

/* The index of command id in the tables, or the count. */
static uint32_t command_index(const ui_app_def* tables, uint32_t id)
{
	uint32_t i;
	if (tables == NULL || tables->commands == NULL)
	{
		return 0;
	}
	for (i = 0; i < tables->command_count; ++i)
	{
		if (tables->commands[i].id == id)
		{
			return i;
		}
	}
	return tables->command_count;
}

const ui_command* ui_app_command(const ui_app_def* tables, uint32_t id)
{
	uint32_t i;
	if (id == 0)
	{
		return NULL;
	}
	i = command_index(tables, id);
	if (tables != NULL && tables->commands != NULL && i < tables->command_count)
	{
		return &tables->commands[i];
	}
	return builtin_command(id);
}

uint8_t ui_app_command_state(const ui_app_def* tables, uint32_t id)
{
	uint32_t i = command_index(tables, id);
	if (tables == NULL || tables->command_states == NULL || tables->commands == NULL || i >= tables->command_count)
	{
		return 0;
	}
	return tables->command_states[i];
}

const ui_menu* ui_app_menu(const ui_app_def* tables, uint32_t id)
{
	uint32_t i;
	if (tables == NULL || tables->menus == NULL || id == 0)
	{
		return NULL;
	}
	for (i = 0; i < tables->menu_count; ++i)
	{
		if (tables->menus[i].id == id)
		{
			return &tables->menus[i];
		}
	}
	return NULL;
}

dd_string ui_ctx_string(const ui_ctx* c, uint32_t id)
{
	return ui_app_string(c->tables, id);
}

const ui_command* ui_ctx_command(const ui_ctx* c, uint32_t id)
{
	return ui_app_command(c->tables, id);
}

uint8_t ui_ctx_command_state(const ui_ctx* c, uint32_t id)
{
	return ui_app_command_state(c->tables, id);
}

static dd_string builtin_command_text(const ui_command* own)
{
	const ui_messages* m = ui_messages_text();
	switch (own->id)
	{
	case UI_CMD_CUT: return message_or(m->menu_cut, own->text);
	case UI_CMD_COPY: return message_or(m->menu_copy, own->text);
	case UI_CMD_PASTE: return message_or(m->menu_paste, own->text);
	case UI_CMD_DELETE: return message_or(m->menu_delete, own->text);
	case UI_CMD_SELECT_ALL: return message_or(m->menu_select_all, own->text);
	case UI_CMD_UNDO: return message_or(m->menu_undo, own->text);
	default: return own->text;
	}
}

dd_string ui_ctx_command_text(const ui_ctx* c, uint32_t id)
{
	const ui_command* command = ui_app_command(c->tables, id);
	if (command == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	if (command->label != 0)
	{
		return ui_app_string(c->tables, command->label);
	}
	if (command->text.len == 0)
	{
		const ui_command* own = builtin_command(id);
		if (own != NULL)
		{
			return builtin_command_text(own);
		}
	}
	if (command == builtin_command(id))
	{
		return builtin_command_text(command);
	}
	return command->text;
}

uint32_t ui_ctx_command_icon(const ui_ctx* c, uint32_t id)
{
	const ui_command* command = ui_app_command(c->tables, id);
	if (command == NULL)
	{
		return 0;
	}
	if (command->icon == 0)
	{
		const ui_command* own = builtin_command(id);
		return own != NULL ? own->icon : 0;
	}
	return command->icon;
}

bool ui_ctx_command_enabled(ui_ctx* c, uint32_t id)
{
	const ui_command* command = ui_app_command(c->tables, id);
	uint8_t state = ui_app_command_state(c->tables, id);
	if (command == NULL || (state & (UI_COMMAND_DISABLED | UI_COMMAND_HIDDEN)) != 0)
	{
		return false;
	}
	if (id >= (uint32_t)UI_CMD_FIRST && id <= (uint32_t)UI_CMD_LAST)
	{
		return ui_core_can_run(c->window, id);
	}
	return true;
}

const ui_menu* ui_ctx_menu(const ui_ctx* c, uint32_t id)
{
	return ui_app_menu(c->tables, id);
}

/* The keys a command is run by, the tables' or, for one of ui's own the tables leave unkeyed, its standard ones. */
const uint16_t* ui_core_command_keys(const ui_app_def* tables, uint32_t id)
{
	const ui_command* command = ui_app_command(tables, id);
	if (command == NULL)
	{
		return NULL;
	}
	if (command->keys[0] == 0 && command->chord == 0)
	{
		const ui_command* own = builtin_command(id);
		if (own != NULL)
		{
			return own->keys;
		}
	}
	return command->keys;
}

_Static_assert((UI_CMD_LAST - UI_CMD_FIRST) < 32, "builtin command override bitmask fits in uint32_t");

/* The command a chord runs: an application's first, then ui's own; 0 for none. A chord's first key is answered with
   UI_CHORD_FIRST in *first, its second awaited. */
uint32_t ui_core_command_for_key(const ui_app_def* tables, uint16_t chord, uint16_t pending, bool* first)
{
	uint32_t i;
	size_t b;
	uint32_t builtin_overridden = 0;
	*first = false;
	if (tables != NULL && tables->commands != NULL)
	{
		for (i = 0; i < tables->command_count; ++i)
		{
			const ui_command* command = &tables->commands[i];
			size_t k;
			uint8_t state = tables->command_states != NULL ? tables->command_states[i] : 0;
			if (command->id >= (uint32_t)UI_CMD_FIRST && command->id <= (uint32_t)UI_CMD_LAST)
			{
				if ((state & (UI_COMMAND_DISABLED | UI_COMMAND_HIDDEN)) != 0 || command->keys[0] != 0 ||
				    command->chord != 0)
				{
					builtin_overridden |= 1u << (command->id - (uint32_t)UI_CMD_FIRST);
				}
			}
			if ((state & (UI_COMMAND_DISABLED | UI_COMMAND_HIDDEN)) != 0)
			{
				continue;
			}
			if (command->chord != 0)
			{
				if (pending == 0 && command->chord == chord)
				{
					*first = true;
					return command->id;
				}
				if (pending != command->chord)
				{
					continue;
				}
			}
			else if (pending != 0)
			{
				continue;
			}
			for (k = 0; k < UI_COMMAND_KEYS && command->keys[k] != 0; ++k)
			{
				if (command->keys[k] == chord)
				{
					return command->id;
				}
			}
		}
	}
	if (pending != 0)
	{
		return 0;
	}
	for (b = 0; b < sizeof builtin_commands / sizeof builtin_commands[0]; ++b)
	{
		const ui_command* own = &builtin_commands[b];
		size_t k;
		if ((builtin_overridden & (1u << (own->id - (uint32_t)UI_CMD_FIRST))) != 0)
		{
			continue;
		}
		for (k = 0; k < UI_COMMAND_KEYS && own->keys[k] != 0; ++k)
		{
			if (own->keys[k] == chord)
			{
				return own->id;
			}
		}
	}
	return 0;
}

/* ---- Keys ----------------------------------------------------------------------------------------------------- */

typedef struct key_name
{
	uint16_t key;
	dd_string name;
} key_name;

static const key_name key_names[] = {
	{UI_KEY_ENTER, DD_STR("enter")},
	{UI_KEY_ESCAPE, DD_STR("escape")},
	{UI_KEY_SPACE, DD_STR("space")},
	{UI_KEY_TAB, DD_STR("tab")},
	{UI_KEY_BACKSPACE, DD_STR("backspace")},
	{UI_KEY_DELETE, DD_STR("delete")},
	{UI_KEY_INSERT, DD_STR("insert")},
	{UI_KEY_LEFT, DD_STR("left")},
	{UI_KEY_RIGHT, DD_STR("right")},
	{UI_KEY_UP, DD_STR("up")},
	{UI_KEY_DOWN, DD_STR("down")},
	{UI_KEY_HOME, DD_STR("home")},
	{UI_KEY_END, DD_STR("end")},
	{UI_KEY_PAGE_UP, DD_STR("page-up")},
	{UI_KEY_PAGE_DOWN, DD_STR("page-down")},
	{UI_KEY_APPS, DD_STR("apps")},
	{UI_KEY_COMMA, DD_STR("comma")},
	{UI_KEY_PERIOD, DD_STR("period")},
	{UI_KEY_SLASH, DD_STR("slash")},
	{UI_KEY_SEMICOLON, DD_STR("semicolon")},
	{UI_KEY_QUOTE, DD_STR("quote")},
	{UI_KEY_LEFT_BRACKET, DD_STR("left-bracket")},
	{UI_KEY_RIGHT_BRACKET, DD_STR("right-bracket")},
	{UI_KEY_BACKSLASH, DD_STR("backslash")},
	{UI_KEY_GRAVE, DD_STR("grave")},
	{UI_KEY_MINUS, DD_STR("minus")},
	{UI_KEY_EQUALS, DD_STR("equals")},
	{UI_KEY_EQUALS, DD_STR("plus")},
	{UI_KEY_SHIFT, DD_STR("shift")},
	{UI_KEY_CONTROL, DD_STR("ctrl")},
	{UI_KEY_ALT, DD_STR("alt")},
	{UI_KEY_PAUSE, DD_STR("pause")},
	{UI_KEY_CAPS_LOCK, DD_STR("caps-lock")},
	{UI_KEY_NUM_LOCK, DD_STR("num-lock")},
	{UI_KEY_SCROLL_LOCK, DD_STR("scroll-lock")},
	{UI_KEY_ADD, DD_STR("add")},
	{UI_KEY_SUBTRACT, DD_STR("subtract")},
	{UI_KEY_MULTIPLY, DD_STR("multiply")},
	{UI_KEY_DIVIDE, DD_STR("divide")},
	{UI_KEY_DECIMAL, DD_STR("decimal")},
};

static uint8_t lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

static bool same_word(dd_string a, dd_string b)
{
	size_t i;
	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		if (lower(a.p[i]) != lower(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

/* A key's name: a letter or a digit itself, upper case; f1 to f12; numpad0 to numpad9; or a name of the table. Writes
   into storage, which holds at least 16 bytes. */
dd_string ui_core_key_name(uint16_t key, dd_slice_u8 storage)
{
	size_t i;
	uint16_t k = (uint16_t)(key & UI_KEY_MASK);
	if (storage.len < 16)
	{
		return dd_string_make(NULL, 0);
	}
	if ((k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9'))
	{
		storage.p[0] = (uint8_t)k;
		return dd_string_make(storage.p, 1);
	}
	if (k >= UI_KEY_F1 && k <= UI_KEY_F12)
	{
		int n = snprintf((char*)storage.p, storage.len, "f%d", (int)(k - UI_KEY_F1 + 1));
		size_t len = n > 0 ? ((size_t)n < storage.len ? (size_t)n : storage.len - 1) : 0;
		return dd_string_make(storage.p, len);
	}
	if (k >= UI_KEY_NUMPAD_0 && k <= UI_KEY_NUMPAD_0 + 9)
	{
		int n = snprintf((char*)storage.p, storage.len, "numpad%d", (int)(k - UI_KEY_NUMPAD_0));
		size_t len = n > 0 ? ((size_t)n < storage.len ? (size_t)n : storage.len - 1) : 0;
		return dd_string_make(storage.p, len);
	}
	for (i = 0; i < sizeof key_names / sizeof key_names[0]; ++i)
	{
		if (key_names[i].key == k)
		{
			return key_names[i].name;
		}
	}
	return dd_string_make(NULL, 0);
}

/* The key a name names, as ui_core_key_name names it, without regard to case. */
bool ui_core_key_from_name(dd_string name, uint16_t* key)
{
	size_t i;
	if (name.len == 1)
	{
		uint8_t c = name.p[0];
		if (c >= 'a' && c <= 'z')
		{
			c = (uint8_t)(c - 32);
		}
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
		{
			*key = c;
			return true;
		}
	}
	if (name.len >= 2 && name.len <= 3 && lower(name.p[0]) == 'f')
	{
		uint32_t n = 0;
		for (i = 1; i < name.len; ++i)
		{
			if (name.p[i] < '0' || name.p[i] > '9')
			{
				n = 0;
				break;
			}
			n = n * 10 + (uint32_t)(name.p[i] - '0');
		}
		if (n >= 1 && n <= 12)
		{
			*key = (uint16_t)(UI_KEY_F1 + n - 1);
			return true;
		}
	}
	if (name.len == 7 && same_word(dd_string_make(name.p, 6), dd_string_cstr("numpad")) && name.p[6] >= '0' &&
	    name.p[6] <= '9')
	{
		*key = (uint16_t)(UI_KEY_NUMPAD_0 + (name.p[6] - '0'));
		return true;
	}
	for (i = 0; i < sizeof key_names / sizeof key_names[0]; ++i)
	{
		if (same_word(key_names[i].name, name))
		{
			*key = key_names[i].key;
			return true;
		}
	}
	return false;
}

static void add_text(ld_string_buf* b, const char* s)
{
	ld_string_buf_add(b, dd_string_cstr(s));
}

static dd_string key_display_name(uint16_t chord, dd_slice_u8 storage)
{
	const ui_messages* m = ui_messages_text();
	uint16_t k = (uint16_t)(chord & UI_KEY_MASK);
	dd_string word = dd_string_make(NULL, 0);
	switch (k)
	{
	case UI_KEY_ENTER: word = m->keyboard_enter; break;
	case UI_KEY_ESCAPE: word = m->keyboard_escape; break;
	case UI_KEY_SPACE: word = m->keyboard_space; break;
	case UI_KEY_TAB: word = m->keyboard_tab; break;
	case UI_KEY_BACKSPACE: word = m->keyboard_backspace; break;
	case UI_KEY_DELETE: word = m->keyboard_del; break;
	case UI_KEY_INSERT: word = m->keyboard_insert; break;
	case UI_KEY_LEFT: word = m->keyboard_left; break;
	case UI_KEY_RIGHT: word = m->keyboard_right; break;
	case UI_KEY_UP: word = m->keyboard_up; break;
	case UI_KEY_DOWN: word = m->keyboard_down; break;
	case UI_KEY_HOME: word = m->keyboard_home; break;
	case UI_KEY_END: word = m->keyboard_end; break;
	case UI_KEY_PAGE_UP: word = m->keyboard_prior; break;
	case UI_KEY_PAGE_DOWN: word = m->keyboard_next; break;
	case UI_KEY_SHIFT: word = m->keyboard_shift; break;
	case UI_KEY_CONTROL: word = m->keyboard_control; break;
	case UI_KEY_ALT: word = m->keyboard_alt; break;
	case UI_KEY_LEFT_BRACKET: word = m->keyboard_oem_4; break;
	case UI_KEY_RIGHT_BRACKET: word = m->keyboard_oem_6; break;
	case UI_KEY_MINUS: word = m->keyboard_oem_minus; break;
	case UI_KEY_EQUALS: word = m->keyboard_oem_plus; break;
	case UI_KEY_F1: word = m->keyboard_f1; break;
	case UI_KEY_F1 + 1: word = m->keyboard_f2; break;
	case UI_KEY_F1 + 2: word = m->keyboard_f3; break;
	case UI_KEY_F1 + 3: word = m->keyboard_f4; break;
	case UI_KEY_F1 + 4: word = m->keyboard_f5; break;
	case UI_KEY_F1 + 5: word = m->keyboard_f6; break;
	case UI_KEY_F1 + 6: word = m->keyboard_f7; break;
	case UI_KEY_F1 + 7: word = m->keyboard_f8; break;
	case UI_KEY_F1 + 8: word = m->keyboard_f9; break;
	case UI_KEY_F1 + 9: word = m->keyboard_f10; break;
	case UI_KEY_F1 + 10: word = m->keyboard_f11; break;
	case UI_KEY_F12: word = m->keyboard_f12; break;
	default: break;
	}
	if (word.len != 0)
	{
		return word;
	}
	return ui_core_key_name(chord, storage);
}

dd_string ui_key_text(uint16_t chord, dd_slice_u8 storage)
{
	const ui_messages* m = ui_messages_text();
	ld_string_buf b = ld_string_buf_make(storage);
	uint8_t name[16];
	/* The modifiers in the order Windows writes them: ctrl, alt, shift, then cmd. */
	if ((chord & UI_MOD_CTRL) != 0)
	{
		ld_string_buf_add(&b, message_or(m->keyboard_control, english_messages.keyboard_control));
		add_text(&b, "+");
	}
	if ((chord & UI_MOD_ALT) != 0)
	{
		ld_string_buf_add(&b, message_or(m->keyboard_alt, english_messages.keyboard_alt));
		add_text(&b, "+");
	}
	if ((chord & UI_MOD_SHIFT) != 0)
	{
		ld_string_buf_add(&b, message_or(m->keyboard_shift, english_messages.keyboard_shift));
		add_text(&b, "+");
	}
	if ((chord & UI_MOD_META) != 0)
	{
		ld_string_buf_add(&b, message_or(m->keyboard_meta, english_messages.keyboard_meta));
		add_text(&b, "+");
	}
	ld_string_buf_add(&b, key_display_name(chord, dd_slice_u8_make(name, sizeof name)));
	return ld_string_buf_text(&b);
}

dd_string ui_command_keys_text(const ui_command* command, dd_slice_u8 storage)
{
	ld_string_buf b = ld_string_buf_make(storage);
	uint8_t one[48];
	const uint16_t* keys = command->keys;
	if (command->keys[0] == 0 && command->chord == 0)
	{
		const ui_command* own = builtin_command(command->id);
		if (own != NULL)
		{
			keys = own->keys;
		}
	}
	if (command->chord != 0)
	{
		ld_string_buf_add(&b, ui_key_text(command->chord, dd_slice_u8_make(one, sizeof one)));
		add_text(&b, " ");
	}
	if (keys[0] != 0)
	{
		ld_string_buf_add(&b, ui_key_text(keys[0], dd_slice_u8_make(one, sizeof one)));
	}
	return ld_string_buf_text(&b);
}

ui_mnemonic ui_mnemonic_parse(dd_string label, dd_slice_u8 storage)
{
	ui_mnemonic m;
	ld_string_buf b = ld_string_buf_make(storage);
	size_t i = 0;
	memset(&m, 0, sizeof m);
	m.offset = UINT32_MAX;
	while (i < label.len)
	{
		uint8_t c = label.p[i];
		if (c == '&' && i + 1 < label.len)
		{
			if (label.p[i + 1] == '&')
			{
				ld_string_buf_add(&b, dd_string_make(label.p + i, 1));
				i += 2;
				continue;
			}
			if (m.key == 0)
			{
				uint8_t k = label.p[i + 1];
				if (k >= 'a' && k <= 'z')
				{
					k = (uint8_t)(k - 32);
				}
				if ((k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9'))
				{
					m.key = k;
					m.offset = (uint32_t)b.len;
				}
			}
			i += 1;
			continue;
		}
		ld_string_buf_add(&b, dd_string_make(label.p + i, 1));
		i += 1;
	}
	m.text = ld_string_buf_text(&b);
	if (m.offset == UINT32_MAX)
	{
		m.offset = (uint32_t)m.text.len;
	}
	return m;
}

void ui_commands_changed(ui_window* w)
{
	uint32_t i;
	for (i = 0; i < w->view_cap; ++i)
	{
		if (w->views[i] != NULL)
		{
			ui_core_dirty(w, w->views[i]);
		}
	}
}
