// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system's menu bar, where the system has one for every window (macOS's). After each pass the backend is
// told the menu of the window the system shows it for - the active application window, the window an active dialog
// belongs to, else the first that opened - whenever that window or its menu changed; what is chosen in it comes back as
// PF_EV_MENU and is run by that window's ui as its own menu bar's row would be.

#include "pf_internal.h"

#include <string.h>

/* The application window whose menu the bar shows. */
static pf_window* menu_window(void)
{
	pf_window* first = NULL;
	for (uint32_t i = 0; i < PF_MAX_WINDOWS; ++i)
	{
		pf_window* w = pf.windows[i];
		if (w == NULL || w->closing || w->native == NULL || w->kind == PF_WINDOW_POPUP)
		{
			continue;
		}
		if (w->active)
		{
			pf_window* app = w;
			while (app->kind != PF_WINDOW_APP && app->owner != NULL)
			{
				app = app->owner;
			}
			return app;
		}
		if (w->kind == PF_WINDOW_APP && (first == NULL || w->seq < first->seq))
		{
			first = w;
		}
	}
	return first;
}

void pf_global_menu_update(void)
{
	if (pf.global_menu == NULL)
	{
		return;
	}
	pf_window* w = menu_window();
	if (w == NULL || w->ui == NULL)
	{
		return;
	}
	const dd_arena_mark mark = dd_arena_save(&pf.pass);
	pf_menu_bar bar;
	memset(&bar, 0, sizeof bar);
	pf_ui_menu_bar(w, &pf.pass, &bar);
	if (w->seq != pf.menu_window_seq || bar.version != pf.menu_version)
	{
		pf.menu_window_seq = w->seq;
		pf.menu_version = bar.version;
		pf.global_menu(w->native, &bar);
	}
	dd_arena_restore(&pf.pass, mark);
}

void pf_test_global_menu(pf_global_menu_fn hook)
{
	pf.global_menu = hook;
	pf.menu_window_seq = 0;
	pf.menu_version = 0;
}
