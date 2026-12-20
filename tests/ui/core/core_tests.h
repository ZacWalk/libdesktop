// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the core's suites share: a block of boxes, labels, buttons and an edit that each test lays out with a
// definition of its own, a callback that logs the order of what views hear and can close or swap views as it hears,
// and small builders.

#ifndef UI_CORE_TESTS_H
#define UI_CORE_TESTS_H

#include "ui_tests.h"
#include "ui_internal.h"
#include "core/core.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum
{
	CORE_BOXES = 8,
	CORE_LABELS = 4,
	CORE_BUTTONS = 4,
	CORE_ELEMENTS = 6,
	CORE_LOG = 64
};

/* One element of a repeat: a box and a label in it. */
typedef struct core_element
{
	ui_box_state box;
	ui_label_state label;
	char text[32];
} core_element;

/* A block every core test lays out as its own definition says. */
typedef struct core_view
{
	ui_view view;
	ui_box_state root;
	ui_box_state box[CORE_BOXES];
	ui_label_state label[CORE_LABELS];
	char text[CORE_LABELS][64];
	ui_button_state button[CORE_BUTTONS];
	ui_check_state check;
	ui_split_state split;
	ui_switch_state sw;
	ui_scroll_state scroll;
	ui_repeat_state repeat;
	core_element element[CORE_ELEMENTS];
	ui_edit_state edit;
	char edit_text[64];
	char edit_undo[256];
} core_view;

static inline void core_view_init(core_view* v, ui_def_list defs, const char* name)
{
	LD_CHECK(defs.len <= UINT32_MAX);
	memset(v, 0, sizeof *v);
	v->view.def = defs.p;
	v->view.count = (uint32_t)defs.len;
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr(name);
}

static inline ld_size core_size(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

/* What a logging callback heard, in order, across views: each entry the view's tag and the event. */
typedef struct core_log
{
	uint32_t count;
	char tag[CORE_LOG];
	uint16_t type[CORE_LOG];
	uint32_t id[CORE_LOG];
	/* What it does as it hears a press: close its own view, or swap swap_in into slot swap_slot. */
	ui_view* close_on_press;
	ui_view* swap_in;
	uint32_t swap_slot;
	bool closed_inside; /* the closing view was no longer shown once ui_view_close returned */
} core_log;

/* Logs what a view hears, by its name's first letter, and acts on a press as the log says. */
static inline uint32_t core_logged(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	core_log* log = (core_log*)app;
	(void)reply;
	if (log->count < CORE_LOG)
	{
		log->tag[log->count] = view->name.len != 0 ? (char)view->name.p[0] : '?';
		log->type[log->count] = e->type;
		log->id[log->count] = e->id;
		log->count += 1;
	}
	if (e->type == (uint16_t)UI_EV_PRESS || e->type == (uint16_t)UI_EV_COMMAND)
	{
		if (log->close_on_press == view)
		{
			ui_view_close(view);
			log->closed_inside = !ui_view_shown(view);
		}
		if (log->swap_in != NULL && view->window != NULL)
		{
			ui_view* in = log->swap_in;
			log->swap_in = NULL;
			(void)ui_window_set_view(view->window, log->swap_slot, in, core_logged, log);
		}
	}
	return UI_DEFAULT;
}

/* The index in the log of the first event of type from a view tagged tag, at or after from; CORE_LOG for none. */
static inline uint32_t core_find(const core_log* log, char tag, uint16_t type, uint32_t from)
{
	uint32_t i;
	for (i = from; i < log->count; ++i)
	{
		if (log->tag[i] == tag && log->type[i] == type)
		{
			return i;
		}
	}
	return CORE_LOG;
}

/* A fixture of size pixels at scale 1 showing view through the fixture's recorder; null, with the test failed. */
static inline ui_test_fixture* core_begin(dd_test* t, const ui_app_def* tables, ui_view* view, int32_t width,
                                          int32_t height)
{
	ui_test_fixture* fx = ui_test_begin(t, tables, core_size(width, height), 1.0f);
	if (fx == NULL)
	{
		return NULL;
	}
	if (view != NULL && !DD_EXPECT_OK(t, ui_test_show(fx, view)))
	{
		ui_test_end(fx);
		return NULL;
	}
	return fx;
}

/* An arrangement of one slot, number 0, filling the window. */
static inline ui_slot_list core_one_slot(void)
{
	static const ui_slot slots[1] = {{0, UI_FILL, {0, 0, 0, 0}, 0, 0, 0}};
	ui_slot_list list = {slots, 1};
	return list;
}

/* A control's bounds in its view's dips, through its state. */
static inline ld_rectf core_bounds(const void* state)
{
	return ((const ui_control*)state)->bounds;
}

#endif
