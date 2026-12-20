// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the windows' suite, as every backend has them: the commands, full screen, where a window opens and what it
// keeps of its place, dialogs and presentations and what owns them, the least size, several windows at once, and the
// popups a window's ui opens - a dialog of its own - as native windows of their own, which go with their owner.

#include "platform_tests.h"

#include "pf_internal.h"

#include <math.h>
#include <string.h>

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static ld_rect rect_of(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	ld_rect r;
	r.left = left;
	r.top = top;
	r.right = right;
	r.bottom = bottom;
	return r;
}

static pf_window_info info_of(uint64_t key)
{
	pf_window_info info;
	memset(&info, 0, sizeof info);
	(void)pf_window_get(key, &info);
	return info;
}

static int32_t scaled(int32_t logical, double scale)
{
	return (int32_t)lround((double)logical * scale);
}

/* ---- Commands --------------------------------------------------------------------------------------------------- */

static void test_commands(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	pf_window_info info = info_of(PT_MAIN);
	const ld_size restored = info.size;
	DD_EXPECT(t, !info.maximised && !info.minimised && !info.fullscreen);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_MAXIMISE));
	DD_EXPECT(t, info_of(PT_MAIN).maximised);
	pt_pump_for(&f, 40);
	DD_EXPECT(t, info_of(PT_MAIN).size.width > restored.width);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_MAXIMISE));
	DD_EXPECT(t, !info_of(PT_MAIN).maximised);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_MINIMISE));
	info = info_of(PT_MAIN);
	DD_EXPECT(t, info.minimised && info.occluded);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_RESTORE));
	info = info_of(PT_MAIN);
	DD_EXPECT(t, !info.minimised && !info.occluded);
	pt_pump_for(&f, 40);
	info = info_of(PT_MAIN);
	DD_EXPECT_EQ_I64(t, restored.width, info.size.width);
	DD_EXPECT_EQ_I64(t, restored.height, info.size.height);
	DD_EXPECT_OK(t, pf_window_set_title(PT_MAIN, dd_string_cstr("A new title")));
	DD_EXPECT_OK(t, pf_window_set_title(PT_MAIN, dd_string_cstr("T\xc3\xadtulo \xe6\x97\xa5\xe6\x9c\xac")));
	DD_EXPECT_OK(t, pf_window_set_size(PT_MAIN, size_of(400, 250)));
	pt_pump_for(&f, 40);
	info = info_of(PT_MAIN);
	DD_EXPECT_EQ_I64(t, scaled(400, info.scale), info.size.width);
	DD_EXPECT_EQ_I64(t, scaled(250, info.scale), info.size.height);
	/* The window's ui is told its new size in pixels. */
	DD_EXPECT(t, pt_count(&f, UI_EV_RESIZED) >= 1);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_window_set_size(PT_MAIN, size_of(0, 10)));
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_HIDE));
	DD_EXPECT(t, !info_of(PT_MAIN).visible);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_SHOW));
	DD_EXPECT(t, info_of(PT_MAIN).visible);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_command(99, PF_CMD_SHOW));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_window_command(PT_MAIN, (pf_command)99));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* The monitor a window's frame is mostly on: the one its centre is in, else the primary. */
static pf_monitor monitor_of(ld_rect bounds)
{
	pf_monitor monitors[16];
	pf_monitor_slice slice;
	slice.p = monitors;
	slice.len = 16;
	size_t count = 0;
	(void)pf_monitors(slice, &count);
	const int32_t x = (bounds.left + bounds.right) / 2;
	const int32_t y = (bounds.top + bounds.bottom) / 2;
	for (size_t i = 0; i < count && i < 16; ++i)
	{
		const ld_rect b = monitors[i].bounds;
		if (x >= b.left && x < b.right && y >= b.top && y < b.bottom)
		{
			return monitors[i];
		}
	}
	return monitors[0];
}

static void test_full_screen_toggles(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	const ld_size before = info_of(PT_MAIN).size;
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_FULLSCREEN));
	pt_pump_for(&f, 60);
	pf_window_info info = info_of(PT_MAIN);
	DD_EXPECT(t, info.fullscreen);
	const pf_monitor m = monitor_of(info.bounds);
	DD_EXPECT_EQ_I64(t, m.bounds.right - m.bounds.left, info.size.width);
	DD_EXPECT_EQ_I64(t, m.bounds.bottom - m.bounds.top, info.size.height);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_FULLSCREEN));
	pt_pump_for(&f, 60);
	info = info_of(PT_MAIN);
	DD_EXPECT(t, !info.fullscreen);
	DD_EXPECT_EQ_I64(t, before.width, info.size.width);
	DD_EXPECT_EQ_I64(t, before.height, info.size.height);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- Where a window is ------------------------------------------------------------------------------------------ */

static void test_placement_in_and_out(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("placed");
	desc.size = size_of(400, 300);
	desc.min_size = size_of(64, 64);
	desc.flags = PF_WINDOW_DRAWN_CAPTION;
	desc.placement.valid = true;
	desc.placement.bounds = rect_of(120, 140, 760, 520);
	DD_EXPECT_OK(t, pt_open_desc(&f, 1, &desc));
	DD_EXPECT(t, pt_wait_frames(&f, 1, 1));
	pf_window_info info = info_of(1);
	DD_EXPECT_EQ_I64(t, 120, info.bounds.left);
	DD_EXPECT_EQ_I64(t, 140, info.bounds.top);
	DD_EXPECT_EQ_I64(t, 760, info.bounds.right);
	DD_EXPECT_EQ_I64(t, 520, info.bounds.bottom);
	DD_EXPECT(t, info.placement.valid && !info.placement.maximised);
	DD_EXPECT_EQ_I64(t, 120, info.placement.bounds.left);
	DD_EXPECT_EQ_I64(t, 520, info.placement.bounds.bottom);
	/* Opened maximised, it remembers where it returns to. */
	pf_window_desc big = desc;
	big.title = dd_string_cstr("maximised");
	big.flags = PF_WINDOW_DRAWN_CAPTION | PF_WINDOW_MAXIMISED;
	big.placement.bounds = rect_of(200, 210, 800, 600);
	big.placement.maximised = true;
	DD_EXPECT_OK(t, pt_open_desc(&f, 2, &big));
	DD_EXPECT(t, pt_wait_frames(&f, 2, 1));
	info = info_of(2);
	DD_EXPECT(t, info.maximised);
	DD_EXPECT(t, info.placement.maximised);
	DD_EXPECT_EQ_I64(t, 200, info.placement.bounds.left);
	DD_EXPECT_EQ_I64(t, 210, info.placement.bounds.top);
	DD_EXPECT_EQ_I64(t, 800, info.placement.bounds.right);
	DD_EXPECT_EQ_I64(t, 600, info.placement.bounds.bottom);
	DD_EXPECT_OK(t, pf_window_command(2, PF_CMD_RESTORE));
	pt_pump_for(&f, 40);
	info = info_of(2);
	DD_EXPECT(t, !info.maximised);
	DD_EXPECT_EQ_I64(t, 600, info.size.width);
	DD_EXPECT_EQ_I64(t, 390, info.size.height);
	DD_EXPECT_OK(t, pf_window_close(1));
	DD_EXPECT_OK(t, pf_window_close(2));
	(void)pt_end(&f);
}

typedef struct screens
{
	pf_monitor all[16];
	size_t count;
	ld_rect extent; /* the union of every screen's bounds */
} screens;

static void screens_get(screens* s)
{
	memset(s, 0, sizeof *s);
	pf_monitor_slice slice;
	slice.p = s->all;
	slice.len = 16;
	(void)pf_monitors(slice, &s->count);
	if (s->count > 16)
	{
		s->count = 16;
	}
	for (size_t i = 0; i < s->count; ++i)
	{
		s->extent = i == 0 ? s->all[0].bounds : ld_rect_union(s->extent, s->all[i].bounds);
	}
}

static bool in_a_work_area(const screens* s, ld_rect r)
{
	for (size_t i = 0; i < s->count; ++i)
	{
		const ld_rect m = s->all[i].work;
		if (r.left >= m.left && r.top >= m.top && r.right <= m.right && r.bottom <= m.bottom)
		{
			return true;
		}
	}
	return false;
}

static pf_placement saved_at(int32_t left, int32_t top, int32_t width, int32_t height, bool maximised)
{
	pf_placement p;
	memset(&p, 0, sizeof p);
	p.bounds = rect_of(left, top, left + width, top + height);
	p.maximised = maximised;
	p.valid = true;
	return p;
}

/* A window the user would see, opened hidden: made and placed as any is, never shown. */
static dd_status open_hidden(uint64_t key, pf_placement placement, uint32_t flags)
{
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("placed");
	desc.size = size_of(400, 300);
	desc.min_size = size_of(64, 64);
	desc.flags = PF_WINDOW_HIDDEN | flags;
	desc.placement = placement;
	return pf_window_open(key, &desc);
}

static void test_placement_keeps_to_the_screens(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	screens s;
	screens_get(&s);
	if (!DD_EXPECT(t, s.count >= 1))
	{
		(void)pt_end(&f);
		return;
	}
	const ld_rect work = s.all[0].work;
	const int32_t work_width = work.right - work.left;
	const int32_t work_height = work.bottom - work.top;
	const pf_placement none = {0};
	/* With no place saved it opens in the middle of the primary screen's work area, at the size asked for. */
	DD_EXPECT_OK(t, open_hidden(1, none, 0));
	pf_window_info info = info_of(1);
	const int32_t width = info.bounds.right - info.bounds.left;
	const int32_t height = info.bounds.bottom - info.bounds.top;
	DD_EXPECT_EQ_I64(t, (work.left + work.right) / 2 - width / 2, info.bounds.left);
	DD_EXPECT_EQ_I64(t, (work.top + work.bottom) / 2 - height / 2, info.bounds.top);
	DD_EXPECT_EQ_I64(t, scaled(400, info.scale), info.size.width);
	DD_EXPECT_EQ_I64(t, scaled(300, info.scale), info.size.height);
	DD_EXPECT(t, !info.visible);
	/* No larger than the work area, whatever size it asks for. */
	pf_window_desc huge;
	memset(&huge, 0, sizeof huge);
	huge.title = dd_string_cstr("huge");
	huge.size = size_of(100000, 100000);
	huge.flags = PF_WINDOW_HIDDEN;
	DD_EXPECT_OK(t, pf_window_open(2, &huge));
	info = info_of(2);
	DD_EXPECT_EQ_I64(t, work.left, info.bounds.left);
	DD_EXPECT_EQ_I64(t, work.top, info.bounds.top);
	DD_EXPECT_EQ_I64(t, work.right, info.bounds.right);
	DD_EXPECT_EQ_I64(t, work.bottom, info.bounds.bottom);
	/* A place that suits the screens is where it opens, whole. */
	DD_EXPECT_OK(t, open_hidden(3, saved_at(work.left + 37, work.top + 23, 640, 400, false), 0));
	info = info_of(3);
	DD_EXPECT_EQ_I64(t, work.left + 37, info.bounds.left);
	DD_EXPECT_EQ_I64(t, work.top + 23, info.bounds.top);
	DD_EXPECT_EQ_I64(t, 640, info.bounds.right - info.bounds.left);
	DD_EXPECT_EQ_I64(t, 400, info.bounds.bottom - info.bounds.top);
	DD_EXPECT_EQ_I64(t, work.left + 37, info.placement.bounds.left);
	/* One saved where there is no screen now comes back inside a work area, at its size. */
	DD_EXPECT_OK(t, open_hidden(4, saved_at(s.extent.left - 5000, s.extent.top - 5000, 640, 400, false), 0));
	info = info_of(4);
	DD_EXPECT(t, in_a_work_area(&s, info.bounds));
	DD_EXPECT_EQ_I64(t, 640, info.bounds.right - info.bounds.left);
	DD_EXPECT_EQ_I64(t, 400, info.bounds.bottom - info.bounds.top);
	/* One larger than the work area it is nearest is held to it. */
	DD_EXPECT_OK(t, open_hidden(5, saved_at(work.left, work.top, work_width + 300, work_height + 200, false), 0));
	info = info_of(5);
	DD_EXPECT_EQ_I64(t, work.left, info.bounds.left);
	DD_EXPECT_EQ_I64(t, work.top, info.bounds.top);
	DD_EXPECT_EQ_I64(t, work.right, info.bounds.right);
	DD_EXPECT_EQ_I64(t, work.bottom, info.bounds.bottom);
	/* One of which only a sliver is on a screen is brought in. */
	DD_EXPECT_OK(t, open_hidden(6, saved_at(s.extent.left - 640 + 20, s.extent.top - 400 + 10, 640, 400, false), 0));
	info = info_of(6);
	DD_EXPECT(t, in_a_work_area(&s, info.bounds));
	DD_EXPECT_EQ_I64(t, 640, info.bounds.right - info.bounds.left);
	/* Opened maximised, it is the place it returns to that is brought in. */
	DD_EXPECT_OK(t, open_hidden(7, saved_at(s.extent.left - 5000, s.extent.top - 5000, 640, 400, true),
	                            PF_WINDOW_MAXIMISED));
	info = info_of(7);
	DD_EXPECT(t, info.placement.maximised);
	DD_EXPECT(t, in_a_work_area(&s, info.placement.bounds));
	DD_EXPECT_EQ_I64(t, 640, info.placement.bounds.right - info.placement.bounds.left);
	/* A window nobody sees is where it is asked to be: its place is no one's to keep. */
	DD_EXPECT_OK(t, open_hidden(8, saved_at(s.extent.left - 640 + 20, s.extent.top - 400 + 10, 640, 400, false),
	                            PF_WINDOW_OFFSCREEN));
	info = info_of(8);
	DD_EXPECT_EQ_I64(t, s.extent.left - 640 + 20, info.bounds.left);
	DD_EXPECT_EQ_I64(t, s.extent.top - 400 + 10, info.bounds.top);
	DD_EXPECT_EQ_I64(t, 640, info.bounds.right - info.bounds.left);
	DD_EXPECT_EQ_I64(t, 400, info.bounds.bottom - info.bounds.top);
	for (uint64_t key = 1; key <= 8; ++key)
	{
		DD_EXPECT_OK(t, pf_window_close(key));
	}
	/* A place on a secondary screen restores there. */
	for (size_t i = 0; i < s.count; ++i)
	{
		if (s.all[i].primary)
		{
			continue;
		}
		const ld_rect area = s.all[i].work;
		const int32_t w = area.right - area.left;
		const int32_t h = area.bottom - area.top;
		if (w < 400 || h < 300)
		{
			continue;
		}
		const pf_placement secondary = saved_at(area.left + (w - 360) / 2, area.top + (h - 260) / 2, 360, 260, false);
		DD_EXPECT_OK(t, open_hidden(1, secondary, 0));
		info = info_of(1);
		DD_EXPECT_EQ_I64(t, secondary.bounds.left, info.placement.bounds.left);
		DD_EXPECT_EQ_I64(t, secondary.bounds.top, info.placement.bounds.top);
		DD_EXPECT_OK(t, pf_window_close(1));
		const pf_placement too_wide = saved_at(area.left, area.top, w + 1, 260, true);
		DD_EXPECT_OK(t, open_hidden(2, too_wide, 0));
		info = info_of(2);
		DD_EXPECT(t, info.placement.maximised);
		DD_EXPECT_EQ_I64(t, area.left, info.placement.bounds.left);
		DD_EXPECT_EQ_I64(t, area.top, info.placement.bounds.top);
		DD_EXPECT_EQ_I64(t, area.right, info.placement.bounds.right);
		DD_EXPECT_OK(t, pf_window_close(2));
	}
	pt_pump_for(&f, 10);
	(void)pt_end(&f);
}

/* An application window is never smaller than 640 by 320 unless its description names a least of its own. */
static void test_the_least_size(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("small");
	desc.size = size_of(500, 250);
	desc.flags = PF_WINDOW_HIDDEN;
	DD_EXPECT_OK(t, pf_window_open(1, &desc));
	pf_window_info info = info_of(1);
	DD_EXPECT_EQ_I64(t, scaled(640, info.scale), info.size.width);
	DD_EXPECT_EQ_I64(t, scaled(320, info.scale), info.size.height);
	desc.size = size_of(500, 400);
	desc.min_size = size_of(300, 200);
	DD_EXPECT_OK(t, pf_window_open(2, &desc));
	info = info_of(2);
	DD_EXPECT_EQ_I64(t, scaled(500, info.scale), info.size.width);
	DD_EXPECT_EQ_I64(t, scaled(400, info.scale), info.size.height);
	DD_EXPECT_OK(t, pf_window_close(1));
	DD_EXPECT_OK(t, pf_window_close(2));
	pt_pump_for(&f, 10);
	(void)pt_end(&f);
}

/* ---- What owns what --------------------------------------------------------------------------------------------- */

static void test_a_dialog_goes_with_its_owner(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, 1, 0, size_of(480, 300)));
	pf_window_desc dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.title = dd_string_cstr("dialog");
	dialog.size = size_of(300, 200);
	dialog.min_size = size_of(64, 64);
	dialog.kind = PF_WINDOW_DIALOG;
	dialog.owner = 1;
	dialog.flags = PF_WINDOW_MODAL;
	DD_EXPECT_OK(t, pt_open_desc(&f, 3, &dialog));
	DD_EXPECT(t, pt_wait_frames(&f, 3, 1));
	DD_EXPECT_OK(t, pf_window_close(3));
	pt_pump_for(&f, 20);
	/* One that names no owner is the first window's, and goes with it. */
	dialog.owner = PF_NO_WINDOW;
	dialog.flags = 0;
	DD_EXPECT_OK(t, pt_open_desc(&f, 4, &dialog));
	DD_EXPECT(t, pt_wait_frames(&f, 4, 1));
	DD_EXPECT_OK(t, pf_window_close(1));
	pt_pump_for(&f, 30);
	DD_EXPECT(t, !pf_window_exists(1));
	DD_EXPECT(t, !pf_window_exists(4));
	(void)pt_end(&f);
}

static void test_a_presentation_is_where_it_is_put(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, 1, 0, size_of(480, 300)));
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("slides");
	desc.kind = PF_WINDOW_PRESENTATION;
	desc.owner = 1;
	desc.placement.valid = true;
	desc.placement.bounds = rect_of(200, 220, 520, 440);
	DD_EXPECT_OK(t, pt_open_desc(&f, 2, &desc));
	DD_EXPECT(t, pt_wait_frames(&f, 2, 1));
	const pf_window_info info = info_of(2);
	DD_EXPECT_EQ_I64(t, 320, info.size.width);
	DD_EXPECT_EQ_I64(t, 220, info.size.height);
	DD_EXPECT(t, info.frames >= 1);
	DD_EXPECT_OK(t, pf_window_close(1));
	pt_pump_for(&f, 30);
	DD_EXPECT(t, !pf_window_exists(2));
	(void)pt_end(&f);
}

static void test_several_windows_draw_independently(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	for (uint64_t key = 1; key <= 6; ++key)
	{
		DD_EXPECT_OK(t, pt_open(&f, key, 0, size_of(240 + (int32_t)key * 10, 160)));
	}
	for (uint64_t key = 1; key <= 6; ++key)
	{
		DD_EXPECT(t, pf_window_native(key) != NULL);
		DD_EXPECT(t, pt_frames(key) >= 1);
	}
	/* What changes in one window's view draws that window alone. */
	pt_settle(&f);
	uint64_t before[7];
	for (uint64_t key = 1; key <= 6; ++key)
	{
		before[key] = pt_frames(key);
	}
	ui_update(&pt_view_of(&f, 3)->view, PT_ID_CANVAS);
	DD_EXPECT(t, pt_wait_frames(&f, 3, before[3] + 1));
	pt_settle(&f);
	for (uint64_t key = 1; key <= 6; ++key)
	{
		if (key != 3)
		{
			DD_EXPECT_EQ_U64(t, before[key], pt_frames(key));
		}
	}
	for (uint64_t key = 1; key <= 6; ++key)
	{
		DD_EXPECT_OK(t, pf_window_close(key));
		pt_pump_for(&f, 5);
		DD_EXPECT(t, !pf_window_exists(key));
	}
	(void)pt_end(&f);
}

static void test_dark_caption(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_set_dark_caption(PT_MAIN, true));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	DD_EXPECT_OK(t, pf_window_set_dark_caption(PT_MAIN, true));
	DD_EXPECT_OK(t, pf_window_set_dark_caption(PT_MAIN, false));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- The popups a window's ui opens ----------------------------------------------------------------------------- */

/* The open popup of window key, the n-th from 0 in the order they opened, or null. */
static pf_window* popup_of(uint64_t key, uint32_t n)
{
	pf_window* owner = pf_window_find(key);
	uint32_t found = 0;
	for (uint32_t i = 0; owner != NULL; ++i)
	{
		pf_window* p = pf_window_at(i);
		if (p == NULL)
		{
			break;
		}
		if (p->kind == PF_WINDOW_POPUP && p->owner == owner && !p->closing)
		{
			if (found == n)
			{
				return p;
			}
			++found;
		}
	}
	return NULL;
}

static bool dialog_framed(pt_fixture* f, void* ctx)
{
	(void)f;
	const pf_window* p = popup_of(*(const uint64_t*)ctx, 0);
	return p != NULL && p->framed && p->frames >= 1;
}

static void test_a_ui_dialog_is_a_window_of_its_own(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_forget(&f);
	pt_view* dialog = pt_show_dialog(&f, PT_MAIN, UI_DIALOG_MODAL);
	if (!DD_EXPECT(t, dialog != NULL))
	{
		(void)pt_end(&f);
		return;
	}
	uint64_t key = PT_MAIN;
	DD_EXPECT(t, pt_pump_until(&f, dialog_framed, &key, PT_PATIENCE_MS));
	pf_window* p = popup_of(PT_MAIN, 0);
	if (DD_EXPECT(t, p != NULL))
	{
		DD_EXPECT(t, p->native != NULL);
		DD_EXPECT(t, p->popup_id != 0);
		DD_EXPECT_EQ_U64(t, p->popup_id, dialog->view.surface);
		DD_EXPECT(t, p->owner_disabled);
		DD_EXPECT(t, !ld_rect_is_empty(p->bounds_in_owner));
	}
	DD_EXPECT(t, ui_view_shown(&dialog->view));
	/* The owner's screenshot holds the dialog where it lies. */
	const pf_window_info info = info_of(PT_MAIN);
	DD_EXPECT(t, info.frames >= 1);
	/* Closed by its view, the native window goes. */
	ui_view_close(&dialog->view);
	pt_pump_for(&f, 30);
	DD_EXPECT(t, popup_of(PT_MAIN, 0) == NULL);
	DD_EXPECT(t, !ui_view_shown(&dialog->view));
	/* One left open goes with its owner, its view told. */
	pt_view* again = pt_show_dialog(&f, PT_MAIN, 0);
	DD_EXPECT(t, again != NULL);
	DD_EXPECT(t, pt_pump_until(&f, dialog_framed, &key, PT_PATIENCE_MS));
	const uint32_t closed = pt_count(&f, UI_EV_CLOSED);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	pt_pump_for(&f, 30);
	DD_EXPECT(t, pt_count(&f, UI_EV_CLOSED) >= closed + 2);
	(void)pt_end(&f);
}

typedef struct popup_chrome_view
{
	ui_view view;
	ui_box_state caption;
	ui_button_state close;
} popup_chrome_view;

static const ui_def popup_chrome_defs[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_ROW,
     .children = 1,
     .pad = 12,
     .height = 56,
     .flags = UI_CAPTION,
     .state = offsetof(popup_chrome_view, caption)},
	{.kind = UI_BUTTON,
     .id = PT_ID_BUTTON,
     .width = 32,
     .text = DD_STR("Close"),
     .state = offsetof(popup_chrome_view, close)},
};

static void test_ui_dialog_caption_hit(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	ui_window* w = pf_window_ui(PT_MAIN);
	if (!DD_EXPECT(t, w != NULL))
	{
		(void)pt_end(&f);
		return;
	}
	uint64_t key = PT_MAIN;
	for (uint32_t variant = 0; variant < 2; ++variant)
	{
		const bool drawn = variant == 0;
		popup_chrome_view dialog = {
			.view = {.def = popup_chrome_defs,
		             .count = sizeof popup_chrome_defs / sizeof *popup_chrome_defs,
		             .size = sizeof dialog},
		};
		const ui_dialog_desc desc = {.title = DD_STR("A dialog"),
		                             .size = {240.0f, 160.0f},
		                             .flags = UI_DIALOG_RESIZABLE | (drawn ? (uint32_t)UI_DIALOG_DRAWN_CAPTION : 0u)};
		if (!DD_EXPECT_OK(t, ui_dialog_show(w, &dialog.view, NULL, NULL, &desc)))
		{
			break;
		}
		DD_EXPECT(t, pt_pump_until(&f, dialog_framed, &key, PT_PATIENCE_MS));
		pf_window* p = popup_of(PT_MAIN, 0);
		if (DD_EXPECT(t, p != NULL && p->native != NULL))
		{
			DD_EXPECT_EQ_U64(t, dialog.view.surface, p->popup_id);
			DD_EXPECT(t, ((p->flags & PF_WINDOW_DRAWN_CAPTION) != 0) == drawn);
			const double scale = (double)dialog.view.scale;
			const int32_t middle = p->client.width / 2;
			const ld_rectf button = dialog.close.control.bounds;
			const ld_point close = {
				scaled((int32_t)(button.x + button.width * 0.5f), scale),
				scaled((int32_t)(button.y + button.height * 0.5f), scale),
			};
			DD_EXPECT_EQ_U64(t, drawn ? PF_HIT_CAPTION : PF_HIT_CLIENT,
			                 pf_core_hit(p, (ld_point){middle, scaled(24, scale)}));
			DD_EXPECT_EQ_U64(t, PF_HIT_CLIENT, pf_core_hit(p, close));
			DD_EXPECT_EQ_U64(t, PF_HIT_CLIENT, pf_core_hit(p, (ld_point){middle, scaled(100, scale)}));
			DD_EXPECT_EQ_U64(t, drawn ? PF_HIT_RESIZE_TOP : PF_HIT_CLIENT, pf_core_hit(p, (ld_point){middle, 1}));
		}
		ui_view_close(&dialog.view);
		pt_pump_for(&f, 30);
		DD_EXPECT(t, popup_of(PT_MAIN, 0) == NULL);
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* Input the system gives a popup's window reaches the owner's ui, as the popup's surface, in the popup's pixels. */
static void test_input_to_a_popup_reaches_its_view(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_view* dialog = pt_show_dialog(&f, PT_MAIN, 0);
	if (!DD_EXPECT(t, dialog != NULL))
	{
		(void)pt_end(&f);
		return;
	}
	uint64_t key = PT_MAIN;
	DD_EXPECT(t, pt_pump_until(&f, dialog_framed, &key, PT_PATIENCE_MS));
	pf_window* p = popup_of(PT_MAIN, 0);
	const ui_control* c = (const ui_control*)ui_state(&dialog->view, PT_ID_BUTTON);
	if (!DD_EXPECT(t, p != NULL && c != NULL))
	{
		(void)pt_end(&f);
		return;
	}
	const float scale = dialog->view.scale > 0.0f ? dialog->view.scale : 1.0f;
	ld_point at;
	at.x = (int32_t)((dialog->view.bounds.x + c->bounds.x + c->bounds.width * 0.5f) * scale);
	at.y = (int32_t)((dialog->view.bounds.y + c->bounds.y + c->bounds.height * 0.5f) * scale);
	pt_forget(&f);
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_INPUT;
	e.input.at = at;
	e.input.kind = PF_IN_POINTER_MOVE;
	(void)pf_core_event(p, &e);
	e.input.kind = PF_IN_POINTER_DOWN;
	e.input.button = PF_BUTTON_LEFT;
	e.input.clicks = 1;
	(void)pf_core_event(p, &e);
	e.input.kind = PF_IN_POINTER_UP;
	(void)pf_core_event(p, &e);
	pt_pump_for(&f, 10);
	const pt_heard* press = pt_last(&f, UI_EV_PRESS);
	if (DD_EXPECT(t, press != NULL))
	{
		DD_EXPECT_EQ_U64(t, PT_ID_BUTTON, press->id);
		DD_EXPECT_EQ_U64(t, UI_VIA_POINTER, press->via);
	}
	/* The dialog's view heard it, not the owner's. */
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_PRESS));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* The system closing a popup's window - its close box, Alt+F4 - tells the owner's ui, which closes the view. */
static void test_a_popup_closed_by_the_system(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	DD_EXPECT_OK(t, pt_begin(&f, NULL));
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_view* dialog = pt_show_dialog(&f, PT_MAIN, 0);
	uint64_t key = PT_MAIN;
	DD_EXPECT(t, dialog != NULL && pt_pump_until(&f, dialog_framed, &key, PT_PATIENCE_MS));
	pf_window* p = popup_of(PT_MAIN, 0);
	if (DD_EXPECT(t, p != NULL))
	{
		pf_event e;
		memset(&e, 0, sizeof e);
		e.kind = PF_EV_CLOSE;
		(void)pf_core_event(p, &e);
		pt_pump_for(&f, 30);
		DD_EXPECT(t, popup_of(PT_MAIN, 0) == NULL);
		DD_EXPECT(t, dialog != NULL && !ui_view_shown(&dialog->view));
		DD_EXPECT(t, pf_window_exists(PT_MAIN));
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static const dd_test_case cases[] = {
	{"commands", test_commands},
	{"full_screen", test_full_screen_toggles},
	{"placement", test_placement_in_and_out},
	{"placement_screens", test_placement_keeps_to_the_screens},
	{"least_size", test_the_least_size},
	{"dialog_owner", test_a_dialog_goes_with_its_owner},
	{"presentation", test_a_presentation_is_where_it_is_put},
	{"several", test_several_windows_draw_independently},
	{"dark_caption", test_dark_caption},
	{"ui_dialog", test_a_ui_dialog_is_a_window_of_its_own},
	{"ui_dialog_caption_hit", test_ui_dialog_caption_hit},
	{"popup_input", test_input_to_a_popup_reaches_its_view},
	{"popup_closed_by_the_system", test_a_popup_closed_by_the_system},
};

const dd_test_suite pt_window_suite = {"platform_window", cases, sizeof cases / sizeof cases[0]};
