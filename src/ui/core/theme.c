// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the theme's defaults, dark and light, a theme's zeros resolved to them, and what a label's style sets its
// text in.

#include "core.h"

/* The code view's colours, dark, by txt_style in its order, 0xAABBGGRR. */
static const ui_color dark_code[UI_CODE_STYLES] = {0xFF222222, 0xFF333333, 0xFF222222, 0xFF1E1E1E, 0xFFDEDEDE,
                                                   0xFF2C2C2C, 0xFF585858, 0xFFFFFFFF, 0xFF000080, 0xFF6464FF,
                                                   0xFFD69C56, 0xFF55996A, 0xFFA8CEB5, 0xFFD4D4D4, 0xFF7891CE,
                                                   0xFFC086C5, 0xFFC086C5, 0xFFB0C94E, 0xFFAADCDC, 0xFFFEDC9C,
                                                   0xFFFFC14F, 0xFF7DBAD7, 0xFFFFC864, 0xFFFFB48C, 0xFFFFA0B4,
                                                   0xFFFFFFFF, 0xFFB4DCB4, 0xFF7DBAD7, 0xFFFFB464, 0xFF787878,
                                                   0xFF505050, 0xFF64C8C8, 0xFFDEDEDE};

/* The same, light. */
static const ui_color light_code[UI_CODE_STYLES] = {0xFFF3F3F3, 0xFFE8E8E8, 0xFFF3F3F3, 0xFFFFFFFF, 0xFF1E1E1E,
                                                    0xFFF0F0F0, 0xFFF5D7B3, 0xFF000000, 0xFFC0C0FF, 0xFF2020C0,
                                                    0xFFC03000, 0xFF208020, 0xFF586E09, 0xFF333333, 0xFF1515A3,
                                                    0xFF800080, 0xFF8F00AF, 0xFF7F7F26, 0xFF26677F, 0xFF801000,
                                                    0xFF8F4F00, 0xFF2266EE, 0xFFA05000, 0xFFB06010, 0xFFC07020,
                                                    0xFF000000, 0xFF305030, 0xFF2266EE, 0xFFC06000, 0xFF8A8A8A,
                                                    0xFFB0B0B0, 0xFF808000, 0xFF333333};

static const ui_color series_colours[UI_SERIES] = {0xFFF0A040, 0xFF50C050, 0xFF4080F0, 0xFFC060C0,
                                                   0xFF40C0E0, 0xFFE0E040, 0xFF8080FF, 0xFFA0A0A0};

static void default_metrics(ui_metrics* m)
{
	memset(m, 0, sizeof *m);
	m->unit = 4;
	m->control = 28;
	m->row = 24;
	m->pad_x = 10;
	m->pad_y = 4;
	m->gap = 6;
	m->radius = 4;
	m->border = 1;
	m->ring = 2;
	m->icon = 16;
	m->icon_large = 24;
	m->check = 16;
	m->onoff_width = 36;
	m->onoff_height = 20;
	m->slider_thumb = 16;
	m->slider_track = 4;
	m->progress = 4;
	m->scroll_bar = 12;
	m->scroll_thumb = 24;
	m->splitter = 5;
	m->split_min = 24;
	m->tab = 32;
	m->tab_width = 200;
	m->menu_pad = 4;
	m->menu_width = 160;
	m->tooltip_width = 300;
	m->tile = 160;
	m->tile_gap = 8;
	m->section = 28;
	m->minimap = 72;
	m->indent = 16;
	m->header = 28;
	m->column_min = 32;
	m->gutter = 16;
	m->caret = 1;
	m->shadow = 8;
	m->arrow = 8;
	m->dialog_width = 420;
	m->dialog_pad = 20;
	m->drag = 4;
	m->tooltip_delay = 500;
	m->blink = 530;
	m->transition = 150;
	m->type_ahead = 1000;
	m->submenu_delay = 300;
	m->double_click = 500;
}

static void dark_theme(ui_theme* t)
{
	t->dark = 1;
	t->ground = 0xFF1E1E1E;
	t->panel = 0xFF262626;
	t->raised = 0xFF2D2D2D;
	t->text = 0xFFE6E6E6;
	t->text_muted = 0xFF9A9A9A;
	t->text_disabled = 0xFF6A6A6A;
	t->accent = 0xFFB5782A;
	t->accent_hover = 0xFFC88A3A;
	t->accent_text = 0xFFFFFFFF;
	t->button = 0xFF3A3A3A;
	t->button_hover = 0xFF484848;
	t->button_pressed = 0xFF2A2A2A;
	t->button_text = 0xFFE6E6E6;
	t->border = 0xFF5A5A5A;
	t->border_hover = 0xFF7A7A7A;
	t->focus_ring = 0xFFE0A050;
	t->divider = 0x40FFFFFF;
	t->selection = 0xFF7A4F1F;
	t->selection_text = 0xFFFFFFFF;
	t->selection_inactive = 0xFF4A4A4A;
	t->hover = 0xFF333333;
	t->edit = 0xFF252525;
	t->edit_text = 0xFFE6E6E6;
	t->placeholder = 0xFF7A7A7A;
	t->caret = 0xFFE6E6E6;
	t->link = 0xFFF0B060;
	t->error = 0xFF5050F0;
	t->warning = 0xFF30B0F0;
	t->success = 0xFF50C050;
	t->info = 0xFFE0A050;
	t->popup = 0xFF2B2B2B;
	t->popup_text = 0xFFE6E6E6;
	t->popup_border = 0xFF4A4A4A;
	t->tooltip = 0xFF333333;
	t->tooltip_text = 0xFFEEEEEE;
	t->scrim = 0x66000000;
	t->shadow = 0x80000000;
	t->scroll_track = 0x30FFFFFF;
	t->scroll_thumb = 0x80FFFFFF;
	t->scroll_thumb_hover = 0xB0FFFFFF;
	t->header = 0xFF2B2B2B;
	t->header_text = 0xFFCCCCCC;
	t->section = 0xFF252525;
	t->section_text = 0xFFCCCCCC;
	t->match = 0xFF3CAAFF;
	t->find = 0x80008CDC;
	t->current_line = 0xFF262626;
	t->gutter = 0xFF1E1E1E;
	t->gutter_text = 0xFF787878;
	t->minimap = 0x20FFFFFF;
	t->minimap_view = 0x30FFFFFF;
	t->added = 0x3050C050;
	t->removed = 0x305050F0;
	t->changed = 0x3030B0F0;
	t->track = 0xFF4A4A4A;
	t->fill = 0xFFB5782A;
	t->thumb = 0xFFE6E6E6;
	t->check = 0xFFFFFFFF;
	t->badge = 0xFF5A5A5A;
	t->badge_text = 0xFFFFFFFF;
	t->rating = 0xFF30C0FF;
	t->chart_grid = 0x20FFFFFF;
	t->chart_axis = 0xFF7A7A7A;
	t->chart_up = 0xFF50C050;
	t->chart_down = 0xFF5050F0;
	t->chrome = 0xFF666666;
	memcpy(t->series, series_colours, sizeof t->series);
	memcpy(t->code, dark_code, sizeof t->code);
}

static void light_theme(ui_theme* t)
{
	t->dark = 0;
	t->ground = 0xFFFFFFFF;
	t->panel = 0xFFF3F3F3;
	t->raised = 0xFFFFFFFF;
	t->text = 0xFF1E1E1E;
	t->text_muted = 0xFF6A6A6A;
	t->text_disabled = 0xFFA0A0A0;
	t->accent = 0xFFD47800;
	t->accent_hover = 0xFFE88A10;
	t->accent_text = 0xFFFFFFFF;
	t->button = 0xFFE8E8E8;
	t->button_hover = 0xFFDADADA;
	t->button_pressed = 0xFFCCCCCC;
	t->button_text = 0xFF1E1E1E;
	t->border = 0xFFBDBDBD;
	t->border_hover = 0xFF8A8A8A;
	t->focus_ring = 0xFFD47800;
	t->divider = 0x20000000;
	t->selection = 0xFFF5D7B3;
	t->selection_text = 0xFF000000;
	t->selection_inactive = 0xFFE0E0E0;
	t->hover = 0xFFF0F0F0;
	t->edit = 0xFFFFFFFF;
	t->edit_text = 0xFF1E1E1E;
	t->placeholder = 0xFF8A8A8A;
	t->caret = 0xFF000000;
	t->link = 0xFFC06000;
	t->error = 0xFF2020C0;
	t->warning = 0xFF0080E0;
	t->success = 0xFF209020;
	t->info = 0xFFD47800;
	t->popup = 0xFFFFFFFF;
	t->popup_text = 0xFF1E1E1E;
	t->popup_border = 0xFFBDBDBD;
	t->tooltip = 0xFFF8F8F8;
	t->tooltip_text = 0xFF1E1E1E;
	t->scrim = 0x40000000;
	t->shadow = 0x40000000;
	t->scroll_track = 0x18000000;
	t->scroll_thumb = 0x60000000;
	t->scroll_thumb_hover = 0x90000000;
	t->header = 0xFFF3F3F3;
	t->header_text = 0xFF333333;
	t->section = 0xFFF3F3F3;
	t->section_text = 0xFF333333;
	t->match = 0xFF0080FF;
	t->find = 0x6000D0FF;
	t->current_line = 0xFFF7F7F7;
	t->gutter = 0xFFFFFFFF;
	t->gutter_text = 0xFF9A9A9A;
	t->minimap = 0x18000000;
	t->minimap_view = 0x20000000;
	t->added = 0x3050C050;
	t->removed = 0x305050F0;
	t->changed = 0x3030B0F0;
	t->track = 0xFFD0D0D0;
	t->fill = 0xFFD47800;
	t->thumb = 0xFFFFFFFF;
	t->check = 0xFFFFFFFF;
	t->badge = 0xFFDADADA;
	t->badge_text = 0xFF1E1E1E;
	t->rating = 0xFF00A0F0;
	t->chart_grid = 0x18000000;
	t->chart_axis = 0xFF8A8A8A;
	t->chart_up = 0xFF209020;
	t->chart_down = 0xFF2020C0;
	t->chrome = 0xFFE2E2E2;
	memcpy(t->series, series_colours, sizeof t->series);
	memcpy(t->code, light_code, sizeof t->code);
}

void ui_theme_defaults(bool dark, ui_theme* out)
{
	memset(out, 0, sizeof *out);
	if (dark)
	{
		dark_theme(out);
	}
	else
	{
		light_theme(out);
	}
	default_metrics(&out->metrics);
}

/* Every colour of a theme is a 32-bit field before the metrics, and every metric a 16-bit one, so
   each is resolved by its offset. */
_Static_assert(offsetof(ui_theme, ground) < offsetof(ui_theme, metrics),
               "ui_theme colors must precede ui_theme.metrics");
_Static_assert((offsetof(ui_theme, metrics) - offsetof(ui_theme, ground)) % sizeof(ui_color) == 0,
               "ui_theme color range must be a whole multiple of ui_color");
_Static_assert(offsetof(ui_theme, chrome) + sizeof(ui_color) == offsetof(ui_theme, metrics),
               "ui_theme.chrome must immediately precede ui_theme.metrics with no padding");
_Static_assert(sizeof(ui_metrics) % sizeof(uint16_t) == 0 && _Alignof(ui_metrics) == _Alignof(uint16_t),
               "ui_metrics must consist strictly of packed uint16_t fields");

void ui_theme_resolve(const ui_theme* theme, ui_theme* out)
{
	ui_theme d;
	ui_theme in = *theme;
	size_t off;
	ui_theme_defaults(in.dark != 0, &d);
	for (off = offsetof(ui_theme, ground); off < offsetof(ui_theme, metrics); off += sizeof(ui_color))
	{
		ui_color v;
		memcpy(&v, (const uint8_t*)&in + off, sizeof v);
		if (v == 0)
		{
			memcpy(&v, (const uint8_t*)&d + off, sizeof v);
		}
		memcpy((uint8_t*)&in + off, &v, sizeof v);
	}
	for (off = 0; off < sizeof(ui_metrics); off += sizeof(uint16_t))
	{
		uint16_t v;
		memcpy(&v, (const uint8_t*)&in.metrics + off, sizeof v);
		if (v == 0)
		{
			memcpy(&v, (const uint8_t*)&d.metrics + off, sizeof v);
		}
		memcpy((uint8_t*)&in.metrics + off, &v, sizeof v);
	}
	*out = in;
}

ui_face ui_text_style_face(uint32_t style)
{
	switch (style)
	{
	case UI_TEXT_SMALL:
	case UI_TEXT_BADGE: return UI_FACE_SMALL;
	case UI_TEXT_HEADING: return UI_FACE_TITLE;
	case UI_TEXT_MEGA: return UI_FACE_MEGA;
	case UI_TEXT_CODE: return UI_FACE_CODE;
	default: return UI_FACE_BODY;
	}
}

ui_color ui_text_style_color(const ui_theme* theme, uint32_t style)
{
	switch (style)
	{
	case UI_TEXT_MUTED:
	case UI_TEXT_SMALL: return theme->text_muted;
	case UI_TEXT_LINK: return theme->link;
	case UI_TEXT_ERROR: return theme->error;
	case UI_TEXT_BADGE: return theme->badge_text;
	default: return theme->text;
	}
}
