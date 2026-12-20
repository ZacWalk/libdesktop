// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's window for the core's suites: its navigation bar, its items in tiles over 100,000 synthetic
// records in sections, its status bar, the tables they share, and the application that shows them in three slots -
// which the Diffractor suite tests and the generic suite walks.

#ifndef UI_DIFFRACTOR_TESTS_H
#define UI_DIFFRACTOR_TESTS_H

#include "core_tests.h"

enum
{
	DFX_RECORDS = 100000,
	DFX_SECTIONS = 100,
	DFX_CMD_BACK = 1,
	DFX_CMD_FORWARD,
	DFX_CMD_UP,
	DFX_CMD_SORT,
	DFX_CMD_MINIMAP,
	DFX_GROUP_VIEW = 1,
	DFX_ID_NAV = 1,
	DFX_ID_BACK,
	DFX_ID_FORWARD,
	DFX_ID_UP,
	DFX_ID_PATH,
	DFX_ID_SEARCH,
	DFX_ID_COMMANDS,
	DFX_ID_TILES = 20,
	DFX_ID_STATUS = 30,
	DFX_ID_COUNT,
	DFX_ID_SELECTION,
	DFX_ID_PROGRESS,
	DFX_ID_ZOOM,
	DFX_SLOT_NAV = 1,
	DFX_SLOT_ITEMS,
	DFX_SLOT_STATUS
};

/* A record of the folder shown: a picture's key, its size, its name and the tiles' byte. */
typedef struct dfx_item
{
	uint64_t key;
	uint32_t width;
	uint32_t height;
	char name[24];
	uint8_t state;
	uint8_t pad[7];
} dfx_item;

typedef struct dfx_nav
{
	ui_view view;
	ui_box_state row;
	ui_button_state back;
	ui_button_state forward;
	ui_button_state up;
	ui_breadcrumb_state path;
	char path_text[256];
	ui_crumb_item crumbs[4];
	ui_edit_state search;
	char search_text[64];
	ui_commands_state commands;
} dfx_nav;

typedef struct dfx_items
{
	ui_view view;
	ui_tiles_state tiles;
	char rename[64];
	char undo[256];
} dfx_items;

typedef struct dfx_status
{
	ui_view view;
	ui_box_state row;
	ui_label_state count;
	ui_label_state selection;
	char count_text[64];
	char selection_text[64];
	ui_progress_state progress;
	ui_slider_state zoom;
} dfx_status;

/* The application: its three views, its records and sections, and what its views heard. */
typedef struct dfx_app
{
	dd_test* t;
	ui_test_fixture* fx; /* its recorder hears the status bar */
	dfx_nav nav;
	dfx_items items;
	dfx_status status;
	ui_test_recorder nav_heard;
	dfx_item* records;
	ui_section sections[DFX_SECTIONS];
	char section_titles[DFX_SECTIONS][16];
	uint32_t selects;
	uint32_t selected;
	uint32_t ranges;
	uint32_t reserved;
	uint64_t opened;
} dfx_app;

extern const ui_app_def dfx_tables;

/* The window of 1280 by 800 pixels with its three views shown and the records bound, a frame drawn; the tiles'
   minimap shown where minimap says. Null, with the test failed and nothing held, where it cannot be made. */
dfx_app* dfx_begin(dd_test* t, bool minimap);
void dfx_end(dfx_app* a);

#endif
