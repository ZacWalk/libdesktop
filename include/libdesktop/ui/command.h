// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's static tables - its strings by id, its commands, its menus - and its commands' state, an
// array it owns and updates. Menus, the menu bar, command bars, buttons, keys and chords, macOS's global menu and the
// agent all read the same tables, and running a command from any of them is the one event, UI_EV_COMMAND. C17 that
// also compiles as C++.

#ifndef LIBDESKTOP_UI_COMMAND_H
#define LIBDESKTOP_UI_COMMAND_H

#include "libdesktop/ui/types.h"
#include "libdesktop/ui/theme.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Commands ------------------------------------------------------------------------------------------------- */

enum
{
	UI_COMMAND_KEYS = 4 /* the keys one command is run by */
};

/* ui_command.flags: what the table says of a command. */
enum
{
	UI_COMMAND_CHECKABLE = 0x0001, /* a menu row and a button show whether it is checked */
	UI_COMMAND_RADIO = 0x0003,     /* one of a run of choices, its check a dot: test (flags & RADIO) == RADIO */
	UI_COMMAND_HIGHLIGHT = 0x0004, /* a command bar draws its button in the accent */
	UI_COMMAND_NO_REPEAT = 0x0008, /* its key held down does not run it again */
	UI_COMMAND_TEXT = 0x0010,      /* a command bar shows its text beside its icon */
	UI_COMMAND_OVERFLOW = 0x0020   /* a command bar puts it under "More" first */
};

/* What the application's state array says of a command now, a byte each: zero is enabled, unchecked and shown. */
enum
{
	UI_COMMAND_DISABLED = 0x01, /* dimmed, and its keys do nothing; why comes by UI_Q_WHY */
	UI_COMMAND_CHECKED = 0x02,
	UI_COMMAND_HIDDEN = 0x04 /* left out of menus and bars, and its keys do nothing */
};

/* The role a command plays in macOS's application menu, whatever its text says. */
typedef enum ui_command_role
{
	UI_COMMAND_ROLE_NONE = 0,
	UI_COMMAND_ROLE_QUIT,
	UI_COMMAND_ROLE_ABOUT,
	UI_COMMAND_ROLE_SETTINGS
} ui_command_role;

/* One command. A table of them is static data. Zero is the default of every field. */
typedef struct ui_command
{
	uint32_t id;    /* the application's, below UI_CMD_FIRST; a built-in UI_CMD_* to word or key one */
	uint32_t label; /* a string id of its text; 0: text */
	dd_string text; /* "&Open...": & marks the letter that runs it from its menu; && is one & */
	dd_string name; /* "file_open": what the agent and tests call it, lower case with _ */
	uint32_t tip;   /* a string id of what its tooltip says; 0: tooltip */
	uint32_t icon;  /* a code point of the icon font; 0: none */
	dd_string tooltip;
	uint16_t keys[UI_COMMAND_KEYS]; /* the chords that run it: UI_MOD_CTRL | 'O'; 0 ends them */
	uint16_t chord;                 /* the first of two chords pressed in turn - Ctrl+K of Ctrl+K Ctrl+O - whose
	                                   second is in keys */
	uint16_t flags;                 /* UI_COMMAND_* */
	uint32_t group;                 /* the command group it is in: what a UI_COMMANDS bar of that group shows */
	uint8_t tier;                   /* what the agent needs to run it: a ui_agent_tier (agent.h) */
	uint8_t role;                   /* ui_command_role */
	uint16_t reserved;
} ui_command;

/* ui's own commands, which the focused control runs - Copy in an edit, Find in a document - and which the application
   may list in its table, by these ids, to word them, key them or put them in its menus. A table that does not list one
   keeps its standard keys and words. Every id the application uses is below UI_CMD_FIRST. */
enum
{
	UI_CMD_FIRST = 0x7FFF0000,
	UI_CMD_CUT = UI_CMD_FIRST,
	UI_CMD_COPY,
	UI_CMD_PASTE,
	UI_CMD_DELETE,
	UI_CMD_SELECT_ALL,
	UI_CMD_UNDO,
	UI_CMD_REDO,
	UI_CMD_FIND,
	UI_CMD_FIND_NEXT,
	UI_CMD_FIND_PREVIOUS,
	UI_CMD_REPLACE,
	UI_CMD_RENAME,
	UI_CMD_ZOOM_IN,
	UI_CMD_ZOOM_OUT,
	UI_CMD_ZOOM_RESET,
	UI_CMD_CONTEXT_MENU,
	UI_CMD_NEXT_VIEW, /* F6: the keyboard to the next view in the window */
	UI_CMD_MINIMISE,  /* a drawn caption's buttons: the host does them (ui_host.window_command) */
	UI_CMD_MAXIMISE,  /* maximises, or restores a window that is maximised */
	UI_CMD_CLOSE,     /* asks the window to close: its views and its ui_window_fn are asked UI_Q_CLOSE */
	UI_CMD_MORE,      /* a command bar's overflow */
	UI_CMD_LAST = UI_CMD_MORE
};

/* ---- Menus ---------------------------------------------------------------------------------------------------- */

typedef enum ui_menu_entry_kind
{
	UI_MENU_COMMAND = 0, /* a row running `command` */
	UI_MENU_SEPARATOR,   /* a rule */
	UI_MENU_SUBMENU,     /* a row opening the menu `menu`, which it is worded by */
	UI_MENU_DYNAMIC,     /* rows the view answers UI_Q_MENU with, `command` the section's id: recent files */
	UI_MENU_HEADING      /* a title over the rows after it, worded by label or text */
} ui_menu_entry_kind;

/* One entry of a menu. A row is worded, iconed and keyed by its command unless label or text says otherwise. */
typedef struct ui_menu_entry
{
	uint16_t kind;    /* ui_menu_entry_kind */
	uint16_t flags;   /* reserved */
	uint32_t command; /* UI_MENU_COMMAND: the command; UI_MENU_DYNAMIC: the section's id */
	uint32_t menu;    /* UI_MENU_SUBMENU: the menu it opens */
	uint32_t label;   /* a string id; 0: text, or the command's */
	dd_string text;
} ui_menu_entry;

/* A menu: a context menu, a menu button's, a menu bar's title, or a menu bar itself - whose entries are submenus. A
   table of them is static data. */
typedef struct ui_menu
{
	uint32_t id;
	uint32_t label; /* a string id of its title; 0: text */
	dd_string text; /* "&File" */
	const ui_menu_entry* entries;
	uint32_t entry_count;
	uint32_t reserved;
} ui_menu;

/* ---- The application's tables --------------------------------------------------------------------------------- */

/* What every window of the application reads: static data the application gives platform once, which hands it to
   each window it makes (ui_window_config.tables). Everything outlives the windows; command_states is the
   application's to write. */
typedef struct ui_app_def
{
	dd_string name;           /* the application's name, as a person reads it */
	const dd_string* strings; /* strings[id] is string id; id 0 is none */
	uint32_t string_count;
	uint32_t command_count;
	const ui_command* commands;
	uint8_t* command_states; /* command_count bytes, UI_COMMAND_DISABLED and the rest, in the order of commands:
	                            written by the application, announced with ui_commands_changed. Null: all zero */
	const ui_menu* menus;
	uint32_t menu_count;
	uint32_t menu_bar;     /* the menu that is the menu bar, which macOS's global menu shows too; 0: none */
	const ui_theme* theme; /* null: the dark theme's defaults */
} ui_app_def;

/* String id of the tables; empty for 0 and for an id past the table. */
dd_string ui_app_string(const ui_app_def* tables, uint32_t id);

/* The command of this id, or null. */
const ui_command* ui_app_command(const ui_app_def* tables, uint32_t id);

/* The state byte of command id: what its states array says, 0 where there is none. */
uint8_t ui_app_command_state(const ui_app_def* tables, uint32_t id);

/* The menu of this id, or null. */
const ui_menu* ui_app_menu(const ui_app_def* tables, uint32_t id);

/* The application wrote its command states: the window draws what shows them again, and keys follow them. */
void ui_commands_changed(ui_window* w);

/* Runs command id as its menu row or its key would, for the focused view and then the window: the same UI_EV_COMMAND,
   via says how it came, item the record it is for. DD_NOT_FOUND for no such command, DD_ACCESS_DENIED for one that is
   disabled or hidden. */
dd_status ui_command_run(ui_window* w, uint32_t id, uint64_t item, uint16_t via);

/* Opens menu as a context menu at `at` - in the view's dips - for control id and record item: its rows' commands go to
   view as UI_EV_COMMAND with that item. DD_NOT_FOUND for no such menu, DD_LIMIT when the window's popups are all open,
   DD_INVALID_ARGUMENT for a view not shown. */
dd_status ui_menu_show(ui_view* view, uint32_t menu, uint32_t id, uint64_t item, ld_pointf at);

/* ---- Keys and words ------------------------------------------------------------------------------------------- */

/* One chord as `ctrl+shift+O`, written into storage and returned from it, cut where it does not fit. */
dd_string ui_key_text(uint16_t chord, dd_slice_u8 storage);

/* The keys a command shows - its chord and first key as `ctrl+K ctrl+O`, else its first key - written into storage. */
dd_string ui_command_keys_text(const ui_command* command, dd_slice_u8 storage);

/* A label read for its mnemonic: its text without the & that marks one, the key that runs it (an upper-case letter or
   a digit; 0 where none is marked), and where the marked character starts in the text, for the line under it. */
typedef struct ui_mnemonic
{
	dd_string text;
	uint16_t key;
	uint16_t reserved;
	uint32_t offset;
} ui_mnemonic;

/* The text is written into storage, cut where it does not fit. */
ui_mnemonic ui_mnemonic_parse(dd_string label, dd_slice_u8 storage);

#ifdef __cplusplus
}
#endif

#endif
