// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the kinds a press or a drag sets: buttons in every style - push, icon, toggle, split, menu, flat and link -
// checks, radios, switches and sliders. A press is performed where the pointer is let go of over the control; Enter
// and Space perform it once however long they are held. A button with a command runs it, and shows its command's
// state - disabled, checked; a toggle, a check, a radio, a switch and a slider write their value into their state
// before the view hears it.

#include "controls_internal.h"

#include <math.h>

enum
{
	BUTTON_TEXT = 256,  /* the bytes of a button's label once its & is read */
	RADIO_CHOICES = 32, /* the choices a radio lays out */
	SLIDER_PAGE = 10    /* the steps Page Up and Page Down take */
};

/* ---- Shared ------------------------------------------------------------------------------------------------- */

/* a and b mixed channel by channel, t of the way to b. */
static ui_color buttons_mix(ui_color a, ui_color b, float t)
{
	uint32_t out = 0;
	for (uint32_t shift = 0; shift < 32; shift += 8)
	{
		float x = (float)((a >> shift) & 0xFFu);
		float y = (float)((b >> shift) & 0xFFu);
		float v = x + (y - x) * ui_clampf(t, 0.0f, 1.0f);
		out |= ((uint32_t)(v + 0.5f) & 0xFFu) << shift;
	}
	return out;
}

static float linear_channel(uint32_t byte)
{
	const float v = (float)(byte & 255u) / 255.0f;
	return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

static float luminance(ui_color color)
{
	return 0.2126f * linear_channel(color) + 0.7152f * linear_channel(color >> 8) +
	       0.0722f * linear_channel(color >> 16);
}

ui_color ui_button_ink(const ui_ctx* c, ui_color ground, ui_color ink, bool disabled)
{
	const ui_color bg = buttons_mix(c->backdrop, ground, (float)(ground >> 24) / 255.0f) | 0xFF000000u;
	const float back = luminance(bg) + 0.05f;
	const float front = luminance(buttons_mix(bg, ink, (float)(ink >> 24) / 255.0f)) + 0.05f;
	if (ui_maxf(back, front) >= 3.0f * ui_minf(back, front))
	{
		return ink;
	}
	const ui_color target = back / 0.05f > 1.05f / back ? 0xFF000000u : 0xFFFFFFFFu;
	if (disabled)
	{
		/* Keep disabled commands muted without losing the 3:1 icon contrast floor. */
		for (int i = 4; i < 10; ++i)
		{
			const ui_color muted = buttons_mix(bg, target, (float)i * 0.1f);
			const float level = luminance(muted) + 0.05f;
			if (ui_maxf(back, level) >= 3.0f * ui_minf(back, level))
			{
				return muted;
			}
		}
	}
	return target;
}

static void buttons_live(ui_control* control, uint32_t bits, bool on)
{
	uint32_t live = control->live;
	live = on ? (live | bits) : (live & ~bits);
	control->live = (uint16_t)live;
}

static bool buttons_pressed(const ui_ctx* c, const ui_control* control)
{
	return (ui_ctx_pressed(c) || (control->live & UI_PRESSED) != 0) && ui_ctx_hot(c);
}

static bool buttons_activates(const ui_input* in)
{
	return ui_key_plain(in) && (in->key == UI_KEY_ENTER || in->key == UI_KEY_SPACE);
}

/* A row's label with its & read: the text shown, in storage. */
static dd_string buttons_label(const ui_ctx* c, const ui_def* d, dd_slice_u8 storage)
{
	dd_string raw = d->buffer != 0 ? ui_def_text(c, d) : dd_string_make(NULL, 0);
	if (raw.len == 0)
	{
		raw = ui_def_label(c, d);
	}
	return ui_mnemonic_parse(raw, storage).text;
}

/* A copy in the scratch arena of what a snapshot's entry names, which must outlive the kind's call. */
static dd_string buttons_keep(const ui_ctx* c, dd_string text)
{
	return dd_arena_string(c->scratch, text);
}

static float buttons_text_width(ui_ctx* c, dd_string text)
{
	return text.len != 0 ? ui_text_size(c, UI_FACE_BODY, text, INFINITY, false).width : 0.0f;
}

/* Text in the body face on one line, centred across box's height. */
static void buttons_text(ui_paint* p, ld_rectf box, dd_string text, ui_color color, uint32_t justify)
{
	ui_ctx* c = ui_paint_base(p);
	float line = ui_text_line_height(c, UI_FACE_BODY);
	if (text.len == 0 || box.width <= 0.0f)
	{
		return;
	}
	(void)ui_paint_text(p, ui_rectf(box.x, box.y + (box.height - line) * 0.5f, box.width, line), UI_FACE_BODY, text,
	                    color, justify, false);
}

/* A row of a kind a template may hold, with no state there and one everywhere else. */
static const char* buttons_check_state(const ui_check* k, const char* missing)
{
	if (!k->in_template && k->defs[k->row].state == 0)
	{
		return missing;
	}
	return NULL;
}

/* ---- UI_BUTTON ---------------------------------------------------------------------------------------------- */

static uint32_t button_icon(const ui_ctx* c, const ui_def* d, const ui_button_state* s)
{
	if (ui_def_restoring(c, d))
	{
		return d->restore_icon;
	}
	if (s != NULL && s->icon != 0)
	{
		return s->icon;
	}
	if (d->icon != 0)
	{
		return d->icon;
	}
	return d->command != 0 ? ui_ctx_command_icon(c, d->command) : 0;
}

static bool button_disabled(ui_ctx* c, const ui_def* d)
{
	return ui_ctx_disabled(c) || (d->command != 0 && !ui_ctx_command_enabled(c, d->command));
}

/* Down: a toggle's own state, or the checked state of the command a button runs. */
static bool button_checked(const ui_ctx* c, const ui_def* d, const ui_button_state* s)
{
	if (d->command != 0)
	{
		return (ui_ctx_command_state(c, d->command) & UI_COMMAND_CHECKED) != 0;
	}
	return d->style == UI_BUTTON_TOGGLE && s->checked != 0;
}

/* The width of a split button's arrow, and of a menu button's chevron. */
static float button_arrow(const ui_ctx* c)
{
	return (float)c->theme->metrics.icon + 2.0f * (float)c->theme->metrics.unit;
}

static float button_chevron(const ui_ctx* c)
{
	return (float)c->theme->metrics.icon * 0.75f;
}

/* A split button's arrow, at its right. */
static ld_rectf button_arrow_rect(const ui_ctx* c, ld_rectf b)
{
	float w = ui_minf(button_arrow(c), b.width);
	return ui_rectf(b.x + b.width - w, b.y, w, b.height);
}

static const char* button_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style > UI_BUTTON_LINK)
	{
		return "a button's style is a UI_BUTTON_*";
	}
	if ((d->style == UI_BUTTON_SPLIT || d->style == UI_BUTTON_MENU) && d->group == 0)
	{
		return "a split or menu button names its menu in group";
	}
	if (d->restore_icon != 0 && (d->style != UI_BUTTON_ICON || d->command != UI_CMD_MAXIMISE || d->buffer != 0))
	{
		return "restore_icon needs a UI_BUTTON_ICON with UI_CMD_MAXIMISE and no text buffer";
	}
	return NULL;
}

static bool button_icon_only(const ui_def* d, const ui_button_state* s)
{
	const uint64_t flags = s != NULL ? s->control.flags : d->flags;
	return d->style == UI_BUTTON_ICON || (flags & UI_BUTTON_ICON_ONLY) != 0;
}

static void button_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void button_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_metrics* m = &c->theme->metrics;
	const bool compact = button_icon_only(d, state);
	if (compact && d->style != UI_BUTTON_SPLIT)
	{
		*out = ui_sizef((float)m->control, (float)m->control);
		return;
	}
	uint8_t storage[BUTTON_TEXT];
	dd_string text = compact ? dd_string_make(NULL, 0) : buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	uint32_t icon = button_icon(c, d, state);
	float text_w = buttons_text_width(c, text);
	float icon_w = icon != 0 ? (float)m->icon : 0.0f;
	float width;
	(void)avail;
	if (text.len == 0 && d->style != UI_BUTTON_SPLIT && d->style != UI_BUTTON_MENU)
	{
		*out = ui_sizef((float)m->control, (float)m->control);
		return;
	}
	if (d->style == UI_BUTTON_LINK)
	{
		*out = ui_sizef(text_w, ui_text_line_height(c, UI_FACE_BODY) + 2.0f * (float)m->pad_y);
		return;
	}
	width = 2.0f * (float)m->pad_x + icon_w + (icon != 0 && text.len != 0 ? (float)m->gap : 0.0f) + text_w;
	if (d->style == UI_BUTTON_SPLIT)
	{
		width += button_arrow(c);
	}
	else if (d->style == UI_BUTTON_MENU)
	{
		width += (float)m->gap + button_chevron(c);
	}
	*out = ui_sizef(width, (float)m->control);
}

/* An icon and a label, side by side, centred in area. */
static void button_content(ui_paint* p, ld_rectf area, uint32_t icon, ui_face face, dd_string text, ui_color color)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_metrics* m = &c->theme->metrics;
	float icon_w = icon != 0 ? (float)m->icon : 0.0f;
	float gap = icon != 0 && text.len != 0 ? (float)m->gap : 0.0f;
	float text_w = buttons_text_width(c, text);
	float x = ui_maxf(area.x, area.x + (area.width - icon_w - gap - text_w) * 0.5f);
	if (icon != 0)
	{
		ui_paint_icon(p, ui_rectf(x, area.y, icon_w, area.height), icon, face, color);
		x += icon_w + gap;
	}
	buttons_text(p, ui_rectf(x, area.y, area.x + area.width - x, area.height), text, color, UI_JUSTIFY_START);
}

static void button_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	ui_button_state* s = (ui_button_state*)state;
	uint8_t storage[BUTTON_TEXT];
	dd_string text;
	ld_rectf b;
	ld_rectf body;
	bool disabled;
	bool hot;
	bool pressed;
	bool checked;
	bool open;
	bool primary;
	bool flat;
	const bool compact = button_icon_only(d, s);
	float radius = (float)t->metrics.radius;
	ui_color ground = 0;
	ui_color ink;
	if (s == NULL)
	{
		return;
	}
	b = s->control.bounds;
	text = compact ? dd_string_make(NULL, 0) : buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	disabled = button_disabled(c, d);
	hot = ui_ctx_hot(c) && !disabled;
	pressed = buttons_pressed(c, &s->control) && !disabled;
	checked = button_checked(c, d, s);
	open = ui_popup_is_open(c);
	primary = (s->control.flags & UI_PRIMARY) != 0;
	flat = d->style == UI_BUTTON_FLAT || (compact && d->style != UI_BUTTON_SPLIT);
	ink = t->button_text;
	if (d->style == UI_BUTTON_LINK)
	{
		ink = ui_button_ink(c, 0, disabled ? t->text_disabled : t->link, disabled);
		buttons_text(p, b, text, ink, UI_JUSTIFY_START);
		if (hot)
		{
			float y = b.y + b.height * 0.5f + ui_text_line_height(c, UI_FACE_BODY) * 0.5f;
			float w = ui_minf(b.width, buttons_text_width(c, text));
			ui_paint_line(p, ui_pointf(b.x, y), ui_pointf(b.x + w, y), 1.0f, ink);
		}
		ui_paint_focus_ring(p, b, radius);
		return;
	}
	if (primary || checked)
	{
		ground = pressed ? buttons_mix(t->accent, 0xFF000000u, 0.15f) : (hot ? t->accent_hover : t->accent);
		ink = t->accent_text;
	}
	else if (pressed || open)
	{
		ground = t->button_pressed;
	}
	else if (hot)
	{
		ground = t->button_hover;
	}
	else if (!flat)
	{
		ground = t->button;
	}
	if (disabled)
	{
		ground = ui_ctrl_color_fade(ground, 0.5f);
		ink = t->text_disabled;
	}
	ink = ui_button_ink(c, ground, ink, disabled);
	ui_paint_round(p, b, radius, ground);
	if (!flat && !primary && !checked)
	{
		ui_paint_border(p, b, (float)t->metrics.border, radius, hot ? t->border_hover : t->border);
	}
	body = b;
	if (d->style == UI_BUTTON_SPLIT)
	{
		ld_rectf arrow = button_arrow_rect(c, b);
		body.width -= arrow.width;
		if ((hot && s->arrow != 0) || open)
		{
			ui_paint_round(p, arrow, radius, open ? t->button_pressed : t->button_hover);
		}
		ui_paint_rect(p,
		              ui_rectf(arrow.x, b.y + (float)t->metrics.unit, (float)t->metrics.border,
		                       ui_maxf(0.0f, b.height - 2.0f * (float)t->metrics.unit)),
		              primary || checked ? ui_ctrl_color_fade(t->accent_text, 0.5f) : t->border);
		const ui_color arrow_ink = (hot && s->arrow != 0) || open
		                               ? ui_button_ink(c, open ? t->button_pressed : t->button_hover, ink, disabled)
		                               : ink;
		ui_paint_chevron(p, ui_rectf_inset(arrow, (float)t->metrics.unit * 1.5f), UI_BOTTOM, arrow_ink);
	}
	else if (d->style == UI_BUTTON_MENU && !compact)
	{
		float w = button_chevron(c);
		ld_rectf chevron = ui_rectf(b.x + b.width - (float)t->metrics.pad_x - w, b.y + (b.height - w) * 0.5f, w, w);
		body.width = ui_maxf(0.0f, chevron.x - b.x);
		ui_paint_chevron(p, chevron, open ? UI_TOP : UI_BOTTOM, ink);
	}
	const bool caption = d->style == UI_BUTTON_ICON && d->icon == 0 && s->icon == 0 &&
	                     (d->command == UI_CMD_MINIMISE || d->command == UI_CMD_MAXIMISE || d->command == UI_CMD_CLOSE);
	button_content(p, body, button_icon(c, d, s), caption ? UI_FACE_SMALL_ICONS : UI_FACE_ICONS, text, ink);
	ui_paint_focus_ring(p, b, radius);
}

static void button_open_menu(ui_input_ctx* ic, const ui_def* d, ui_button_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	if (ui_popup_is_open(c))
	{
		ui_popup_close(c);
		ui_ctx_dirty(c);
		return;
	}
	ui_ctx_dirty(c);
	if (ui_popup_menu(ic, d->group, s->control.bounds, 0) != DD_OK)
	{
		return; /* the window's popups are all open, or the tables lack the menu: nothing shows */
	}
}

/* What a press means: a menu button's menu, a toggle's other state, or the button's command or press. */
static void button_perform(ui_input_ctx* ic, const ui_def* d, ui_button_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	if (d->style == UI_BUTTON_MENU)
	{
		button_open_menu(ic, d, s);
		return;
	}
	if (d->command != 0)
	{
		ui_emit_command(ic, d->command, 0);
		return;
	}
	if (d->style == UI_BUTTON_TOGGLE)
	{
		s->checked = s->checked != 0 ? 0 : 1;
		ui_ctx_dirty(c);
		(void)ui_emit_value(ic, UI_EV_TOGGLE, 0, s->checked);
		return;
	}
	(void)ui_emit(ic, UI_EV_PRESS, 0);
}

static bool button_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_button_state* s = (ui_button_state*)state;
	bool disabled = button_disabled(c, d);
	bool menus = d->style == UI_BUTTON_MENU || d->style == UI_BUTTON_SPLIT;
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE:
		if (d->style == UI_BUTTON_SPLIT)
		{
			uint8_t arrow = ld_rectf_contains(button_arrow_rect(c, s->control.bounds), in->at) ? 1 : 0;
			if (arrow != s->arrow)
			{
				s->arrow = arrow;
				ui_ctx_dirty(c);
			}
		}
		if (d->style == UI_BUTTON_LINK && !disabled)
		{
			ui_input_cursor(ic, UI_CURSOR_LINK);
		}
		return ui_input_captured(ic);
	case UI_IN_POINTER_DOWN:
		if (in->button != UI_POINTER_LEFT || disabled)
		{
			return false;
		}
		if ((s->control.flags & UI_NO_FOCUS) == 0)
		{
			ui_input_focus(ic);
		}
		if (d->style == UI_BUTTON_MENU ||
		    (d->style == UI_BUTTON_SPLIT && ld_rectf_contains(button_arrow_rect(c, s->control.bounds), in->at)))
		{
			button_open_menu(ic, d, s);
			return true;
		}
		/* A split button's menu, open as its body is pressed, closes. */
		ui_popup_close(c);
		ui_input_capture(ic);
		buttons_live(&s->control, UI_PRESSED, true);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_UP:
	{
		bool inside = ui_ctx_contains(c, in->at);
		if (in->button != UI_POINTER_LEFT || !ui_input_captured(ic))
		{
			return false;
		}
		ui_input_release(ic);
		buttons_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		if (inside && !disabled)
		{
			button_perform(ic, d, s);
		}
		return true;
	}
	case UI_IN_CAPTURE_LOST:
		buttons_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_KEY_DOWN:
		if (disabled)
		{
			return false;
		}
		if (buttons_activates(in))
		{
			if ((in->mods & UI_MOD_REPEAT) == 0)
			{
				button_perform(ic, d, s);
			}
			return true;
		}
		if (menus && ((in->key == UI_KEY_DOWN && (in->mods & UI_MOD_ALT) != 0) ||
		              (in->key == UI_KEY_F1 + 3 && ui_key_plain(in)) ||
		              (d->style == UI_BUTTON_MENU && in->key == UI_KEY_DOWN && ui_key_plain(in))))
		{
			button_open_menu(ic, d, s);
			return true;
		}
		return false;
	default: return false;
	}
}

static void button_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                         const ui_choice* choice)
{
	(void)d;
	(void)state;
	(void)news;
	(void)row;
	(void)choice;
	ui_ctx_dirty(ui_input_base(ic));
}

static void button_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_button_state* s = (const ui_button_state*)state;
	uint8_t storage[BUTTON_TEXT];
	dd_string text = buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	if (s == NULL)
	{
		return;
	}
	if (text.len != 0)
	{
		node->name = buttons_keep(c, text);
	}
	node->command = d->command;
	node->actions |= UI_CAN_PRESS;
	switch (d->style)
	{
	case UI_BUTTON_TOGGLE:
		node->role = UI_ROLE_TOGGLE_BUTTON;
		node->state |= UI_STATE_CHECKABLE;
		node->actions |= UI_CAN_TOGGLE;
		break;
	case UI_BUTTON_SPLIT:
		node->role = UI_ROLE_SPLIT_BUTTON;
		node->state |= UI_STATE_EXPANDABLE;
		node->actions |= UI_CAN_EXPAND;
		break;
	case UI_BUTTON_MENU:
		node->role = UI_ROLE_MENU_BUTTON;
		node->state |= UI_STATE_EXPANDABLE;
		node->actions |= UI_CAN_EXPAND;
		break;
	case UI_BUTTON_LINK: node->role = UI_ROLE_LINK; break;
	default: node->role = UI_ROLE_BUTTON; break;
	}
	if (button_checked(c, d, s))
	{
		node->state |= UI_STATE_CHECKABLE | UI_STATE_CHECKED;
		node->value = 1.0;
	}
	if (ui_popup_is_open(c))
	{
		node->state |= UI_STATE_EXPANDED;
	}
	if ((s->control.flags & UI_PRIMARY) != 0)
	{
		node->state |= UI_STATE_PRIMARY;
	}
	if (d->command != 0 && !ui_ctx_command_enabled(c, d->command))
	{
		node->state |= UI_STATE_DISABLED;
	}
}

static dd_status button_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_button_state* s = (ui_button_state*)state;
	if (button_disabled(c, d))
	{
		return DD_ACCESS_DENIED;
	}
	switch (action->kind)
	{
	case UI_DO_PRESS: button_perform(ic, d, s); return DD_OK;
	case UI_DO_TOGGLE:
	{
		bool now;
		bool want;
		if (d->style != UI_BUTTON_TOGGLE)
		{
			return DD_UNSUPPORTED;
		}
		if (!isfinite(action->number))
		{
			return DD_INVALID_ARGUMENT;
		}
		now = button_checked(c, d, s);
		want = action->number < 0.0 ? !now : action->number != 0.0;
		if (want != now)
		{
			button_perform(ic, d, s);
		}
		return DD_OK;
	}
	case UI_DO_EXPAND:
	case UI_DO_COLLAPSE:
		if (d->style != UI_BUTTON_MENU && d->style != UI_BUTTON_SPLIT)
		{
			return DD_UNSUPPORTED;
		}
		if (ui_popup_is_open(c) != (action->kind == UI_DO_EXPAND))
		{
			button_open_menu(ic, d, s);
		}
		return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

static const ui_kind_ops button_ops = {
	.kind = UI_BUTTON,
	.state_size = sizeof(ui_button_state),
	.state_align = _Alignof(ui_button_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS,
	.role = UI_ROLE_BUTTON,
	.check = button_check,
	.update = button_update,
	.measure = button_measure,
	.paint = button_paint,
	.input = button_input,
	.popup = button_popup,
	.snapshot = button_snapshot,
	.act = button_act,
};

const ui_kind_ops* ui_ops_button(void)
{
	return &button_ops;
}

/* ---- UI_CHECK ----------------------------------------------------------------------------------------------- */

static uint8_t check_value(const ui_ctx* c, const ui_def* d, const ui_check_state* s)
{
	if (d->command != 0)
	{
		return (ui_ctx_command_state(c, d->command) & UI_COMMAND_CHECKED) != 0 ? (uint8_t)UI_CHECK_ON
		                                                                       : (uint8_t)UI_CHECK_OFF;
	}
	return s->value;
}

static bool check_disabled(ui_ctx* c, const ui_def* d)
{
	return ui_ctx_disabled(c) || (d->command != 0 && !ui_ctx_command_enabled(c, d->command));
}

static ld_rectf check_box(const ui_ctx* c, ld_rectf b)
{
	float size = ui_minf((float)c->theme->metrics.check, b.height);
	return ui_rectf(b.x, b.y + (b.height - size) * 0.5f, size, size);
}

static const char* check_check(const ui_check* k)
{
	return buttons_check_state(k, "a check needs a state");
}

static void check_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_check_state* s = (ui_check_state*)state;
	(void)c;
	(void)d;
	if (s != NULL && s->value > UI_CHECK_MIXED)
	{
		s->value = UI_CHECK_ON;
	}
}

static void check_update(ui_ctx* c, const ui_def* d, void* state)
{
	check_init(c, d, state);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void check_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_metrics* m = &c->theme->metrics;
	uint8_t storage[BUTTON_TEXT];
	dd_string text = buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	float box = (float)m->check;
	(void)state;
	(void)avail;
	*out = ui_sizef(box + (text.len != 0 ? (float)m->gap + buttons_text_width(c, text) : 0.0f),
	                ui_maxf(box, ui_text_line_height(c, UI_FACE_BODY)));
}

static void check_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_check_state* s = (const ui_check_state*)state;
	uint8_t storage[BUTTON_TEXT];
	dd_string text;
	ld_rectf b;
	ld_rectf box;
	bool disabled;
	bool hot;
	uint8_t value;
	float radius;
	if (s == NULL)
	{
		return;
	}
	b = s->control.bounds;
	box = check_box(c, b);
	text = buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	disabled = check_disabled(c, d);
	hot = ui_ctx_hot(c) && !disabled;
	value = check_value(c, d, s);
	radius = ui_minf((float)t->metrics.radius, box.width * 0.25f);
	if (value == UI_CHECK_OFF)
	{
		ui_paint_round(p, box, radius, disabled ? ui_ctrl_color_fade(t->edit, 0.5f) : t->edit);
		ui_paint_border(p, box, (float)t->metrics.border, radius,
		                disabled ? t->text_disabled : (hot ? t->border_hover : t->border));
	}
	else
	{
		ui_color ground = hot ? t->accent_hover : t->accent;
		ui_color mark = disabled ? t->text_disabled : t->accent_text;
		ld_rectf inner = ui_rectf_inset(box, box.width * 0.2f);
		ui_paint_round(p, box, radius, disabled ? ui_ctrl_color_fade(ground, 0.4f) : ground);
		if (value == UI_CHECK_MIXED)
		{
			float y = box.y + box.height * 0.5f;
			ui_paint_line(p, ui_pointf(inner.x, y), ui_pointf(inner.x + inner.width, y),
			              ui_maxf(1.5f, box.height / 8.0f), mark);
		}
		else
		{
			ui_paint_tick(p, inner, mark);
		}
	}
	if (text.len != 0)
	{
		float x = box.x + box.width + (float)t->metrics.gap;
		buttons_text(p, ui_rectf(x, b.y, b.x + b.width - x, b.height), text, disabled ? t->text_disabled : t->text,
		             UI_JUSTIFY_START);
	}
	ui_paint_focus_ring(p, b, radius);
}

static void check_toggle(ui_input_ctx* ic, const ui_def* d, ui_check_state* s)
{
	if (d->command != 0)
	{
		ui_emit_command(ic, d->command, 0);
		return;
	}
	s->value = s->value == UI_CHECK_ON ? (uint8_t)UI_CHECK_OFF : (uint8_t)UI_CHECK_ON;
	ui_ctx_dirty(ui_input_base(ic));
	(void)ui_emit_value(ic, UI_EV_TOGGLE, 0, s->value);
}

static bool check_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_check_state* s = (ui_check_state*)state;
	if (s == NULL || (check_disabled(c, d) && in->kind != UI_IN_CAPTURE_LOST))
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
		if (in->button != UI_POINTER_LEFT)
		{
			return false;
		}
		if ((s->control.flags & UI_NO_FOCUS) == 0)
		{
			ui_input_focus(ic);
		}
		ui_input_capture(ic);
		buttons_live(&s->control, UI_PRESSED, true);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_UP:
	{
		bool inside = ui_ctx_contains(c, in->at);
		if (in->button != UI_POINTER_LEFT || !ui_input_captured(ic))
		{
			return false;
		}
		ui_input_release(ic);
		buttons_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		if (inside)
		{
			check_toggle(ic, d, s);
		}
		return true;
	}
	case UI_IN_CAPTURE_LOST:
		buttons_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_KEY_DOWN:
		if (ui_key_plain(in) && in->key == UI_KEY_SPACE)
		{
			if ((in->mods & UI_MOD_REPEAT) == 0)
			{
				check_toggle(ic, d, s);
			}
			return true;
		}
		return false;
	default: return false;
	}
}

static void check_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_check_state* s = (const ui_check_state*)state;
	uint8_t storage[BUTTON_TEXT];
	dd_string text = buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	uint8_t value;
	if (s == NULL)
	{
		return;
	}
	value = check_value(c, d, s);
	if (text.len != 0)
	{
		node->name = buttons_keep(c, text);
	}
	node->command = d->command;
	node->state |= UI_STATE_CHECKABLE;
	if (value == UI_CHECK_ON)
	{
		node->state |= UI_STATE_CHECKED;
	}
	else if (value == UI_CHECK_MIXED)
	{
		node->state |= UI_STATE_MIXED;
	}
	if (check_disabled(c, d))
	{
		node->state |= UI_STATE_DISABLED;
	}
	node->value = (double)value;
	node->min = 0.0;
	node->max = 2.0;
	node->actions |= UI_CAN_TOGGLE | UI_CAN_PRESS;
}

static dd_status check_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_check_state* s = (ui_check_state*)state;
	if (check_disabled(c, d))
	{
		return DD_ACCESS_DENIED;
	}
	if (action->kind == UI_DO_PRESS)
	{
		check_toggle(ic, d, s);
		return DD_OK;
	}
	if (action->kind == UI_DO_TOGGLE)
	{
		uint8_t want;
		if (!isfinite(action->number))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (action->number < 0.0)
		{
			check_toggle(ic, d, s);
			return DD_OK;
		}
		if (!(action->number <= 2.0))
		{
			return DD_INVALID_ARGUMENT;
		}
		want = action->number >= 1.5 ? (uint8_t)UI_CHECK_MIXED
		                             : (action->number >= 0.5 ? (uint8_t)UI_CHECK_ON : (uint8_t)UI_CHECK_OFF);
		if (want == check_value(c, d, s))
		{
			return DD_OK;
		}
		if (d->command != 0)
		{
			ui_emit_command(ic, d->command, 0);
			return DD_OK;
		}
		s->value = want;
		ui_ctx_dirty(c);
		(void)ui_emit_value(ic, UI_EV_TOGGLE, 0, s->value);
		return DD_OK;
	}
	return DD_UNSUPPORTED;
}

static const ui_kind_ops check_ops = {
	.kind = UI_CHECK,
	.state_size = sizeof(ui_check_state),
	.state_align = _Alignof(ui_check_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_TEMPLATE | UI_KIND_HOVER | UI_KIND_PRESS,
	.role = UI_ROLE_CHECK_BOX,
	.check = check_check,
	.init = check_init,
	.update = check_update,
	.measure = check_measure,
	.paint = check_paint,
	.input = check_input,
	.snapshot = check_snapshot,
	.act = check_act,
};

const ui_kind_ops* ui_ops_check(void)
{
	return &check_ops;
}

/* ---- UI_RADIO ----------------------------------------------------------------------------------------------- */

/* Where each choice lies: its dot and its label, the whole of it hit. */
typedef struct radio_layout
{
	uint32_t count;
	uint32_t ids[RADIO_CHOICES];
	uint32_t rows[RADIO_CHOICES];
	ld_rectf cells[RADIO_CHOICES];
	float width; /* what they take, from the radio's corner */
	float height;
} radio_layout;

static float radio_row(ui_ctx* c)
{
	return ui_maxf((float)c->theme->metrics.check, ui_text_line_height(c, UI_FACE_BODY)) +
	       (float)c->theme->metrics.unit;
}

static void radio_lay(ui_ctx* c, const ui_def* d, ld_rectf b, radio_layout* out)
{
	const ui_metrics* m = &c->theme->metrics;
	float row = radio_row(c);
	float x = b.x;
	float y = b.y;
	out->count = 0;
	out->width = 0.0f;
	out->height = 0.0f;
	for (uint32_t n = 0; n < d->children && out->count < RADIO_CHOICES; ++n)
	{
		uint32_t r = ui_def_child(ui_def_list_make(c->defs, c->count), c->row, n);
		uint8_t storage[BUTTON_TEXT];
		dd_string text;
		float w;
		if (r >= c->count)
		{
			break;
		}
		text = buttons_label(c, &c->defs[r], dd_slice_u8_make(storage, sizeof storage));
		w = (float)m->check + (text.len != 0 ? (float)m->gap + buttons_text_width(c, text) : 0.0f);
		out->ids[out->count] = c->defs[r].id;
		out->rows[out->count] = r;
		if (d->style == UI_RADIO_ROW)
		{
			if (out->count != 0)
			{
				x += 3.0f * (float)m->gap;
			}
			out->cells[out->count] = ui_rectf(x, y, w, row);
			x += w;
			out->width = x - b.x;
			out->height = row;
		}
		else
		{
			out->cells[out->count] = ui_rectf(x, y, ui_maxf(w, b.width), row);
			y += row;
			out->width = ui_maxf(out->width, w);
			out->height = y - b.y;
		}
		++out->count;
	}
}

static uint32_t radio_index(const radio_layout* lay, uint32_t id)
{
	for (uint32_t i = 0; i < lay->count; ++i)
	{
		if (lay->ids[i] == id)
		{
			return i;
		}
	}
	return lay->count;
}

static uint32_t radio_at(const radio_layout* lay, ld_pointf at)
{
	for (uint32_t i = 0; i < lay->count; ++i)
	{
		if (ld_rectf_contains(lay->cells[i], at))
		{
			return i;
		}
	}
	return lay->count;
}

static bool radio_choice_disabled(const ui_ctx* c, const radio_layout* lay, uint32_t i)
{
	return (c->defs[lay->rows[i]].flags & UI_DISABLED) != 0;
}

static const char* radio_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style > UI_RADIO_ROW)
	{
		return "a radio's style is UI_RADIO_COLUMN or UI_RADIO_ROW";
	}
	for (uint32_t n = 0; n < d->children; ++n)
	{
		uint32_t r = ui_def_child(ui_def_list_make(k->defs, k->count), k->row, n);
		if (r >= k->count || k->defs[r].kind != UI_LABEL || k->defs[r].id == 0)
		{
			return "a radio's choices are UI_LABEL rows, each with its id";
		}
	}
	return NULL;
}

static void radio_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void radio_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	radio_layout lay;
	(void)state;
	(void)avail;
	radio_lay(c, d, ui_rectf(0.0f, 0.0f, 0.0f, 0.0f), &lay);
	*out = ui_sizef(lay.width, lay.height);
}

static void radio_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_radio_state* s = (const ui_radio_state*)state;
	radio_layout lay;
	bool disabled;
	if (s == NULL)
	{
		return;
	}
	disabled = ui_ctx_disabled(c);
	radio_lay(c, d, s->control.bounds, &lay);
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		ld_rectf cell = lay.cells[i];
		float size = ui_minf((float)t->metrics.check, cell.height);
		ld_rectf dot = ui_rectf(cell.x, cell.y + (cell.height - size) * 0.5f, size, size);
		bool off = disabled || radio_choice_disabled(c, &lay, i);
		bool hot = !off && ui_ctx_hot(c) && s->hot == lay.ids[i];
		bool chosen = s->value == lay.ids[i];
		uint8_t storage[BUTTON_TEXT];
		dd_string text = buttons_label(c, &c->defs[lay.rows[i]], dd_slice_u8_make(storage, sizeof storage));
		float x = dot.x + dot.width + (float)t->metrics.gap;
		ui_paint_part(p, (uint64_t)i + 1, cell);
		if (chosen)
		{
			ui_color ground = hot ? t->accent_hover : t->accent;
			ui_paint_ellipse(p, dot, off ? ui_ctrl_color_fade(ground, 0.4f) : ground);
			ui_paint_dot(p, ui_rectf_inset(dot, size * 0.3f), off ? t->text_disabled : t->accent_text);
		}
		else
		{
			ui_paint_ellipse(p, dot, off ? t->text_disabled : (hot ? t->border_hover : t->border));
			ui_paint_ellipse(p, ui_rectf_inset(dot, (float)t->metrics.border), t->edit);
		}
		buttons_text(p, ui_rectf(x, cell.y, cell.x + cell.width - x, cell.height), text,
		             off ? t->text_disabled : t->text, UI_JUSTIFY_START);
		if (s->focus == lay.ids[i] || (s->focus == 0 && (chosen || (s->value == 0 && i == 0))))
		{
			ui_paint_focus_ring(p, cell, (float)t->metrics.radius);
		}
	}
}

/* Chooses choice i: it takes the ring, and the view hears UI_EV_SELECT where the choice changed. */
static void radio_choose(ui_input_ctx* ic, ui_radio_state* s, const radio_layout* lay, uint32_t i)
{
	ui_ctx* c = ui_input_base(ic);
	uint32_t id = lay->ids[i];
	s->focus = id;
	ui_ctx_dirty(c);
	if (s->value == id)
	{
		return;
	}
	s->value = id;
	(void)ui_emit_value(ic, UI_EV_SELECT, 0, (int64_t)id);
}

/* The enabled choice step places from i, round from one end to the other; lay->count for none. */
static uint32_t radio_step(const ui_ctx* c, const radio_layout* lay, uint32_t i, int32_t step)
{
	uint32_t at = i < lay->count ? i : 0;
	for (uint32_t tries = 0; tries < lay->count; ++tries)
	{
		at = step < 0 ? (at == 0 ? lay->count - 1 : at - 1) : (at + 1 >= lay->count ? 0 : at + 1);
		if (!radio_choice_disabled(c, lay, at))
		{
			return at;
		}
	}
	return lay->count;
}

static bool radio_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_radio_state* s = (ui_radio_state*)state;
	radio_layout lay;
	if (s == NULL || (ui_ctx_disabled(c) && in->kind != UI_IN_CAPTURE_LOST))
	{
		return false;
	}
	if (in->kind == UI_IN_CAPTURE_LOST)
	{
		buttons_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		return true;
	}
	radio_lay(c, d, s->control.bounds, &lay);
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE:
	{
		uint32_t i = radio_at(&lay, in->at);
		uint32_t hot = i < lay.count ? lay.ids[i] : 0;
		if (hot != s->hot)
		{
			s->hot = hot;
			ui_ctx_dirty(c);
		}
		return ui_input_captured(ic);
	}
	case UI_IN_POINTER_DOWN:
	{
		uint32_t i = radio_at(&lay, in->at);
		if (in->button != UI_POINTER_LEFT || i >= lay.count || radio_choice_disabled(c, &lay, i))
		{
			return false;
		}
		if ((s->control.flags & UI_NO_FOCUS) == 0)
		{
			ui_input_focus(ic);
		}
		s->hot = lay.ids[i];
		s->focus = lay.ids[i];
		ui_input_capture(ic);
		buttons_live(&s->control, UI_PRESSED, true);
		ui_ctx_dirty(c);
		return true;
	}
	case UI_IN_POINTER_UP:
	{
		uint32_t i = radio_at(&lay, in->at);
		if (in->button != UI_POINTER_LEFT || !ui_input_captured(ic))
		{
			return false;
		}
		ui_input_release(ic);
		buttons_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		if (i < lay.count && lay.ids[i] == s->focus && !radio_choice_disabled(c, &lay, i))
		{
			radio_choose(ic, s, &lay, i);
		}
		return true;
	}
	case UI_IN_KEY_DOWN:
	{
		uint32_t from = radio_index(&lay, s->focus != 0 ? s->focus : s->value);
		uint32_t to = lay.count;
		if (!ui_key_plain(in) || lay.count == 0)
		{
			return false;
		}
		switch (in->key)
		{
		case UI_KEY_UP:
		case UI_KEY_LEFT: to = radio_step(c, &lay, from, -1); break;
		case UI_KEY_DOWN:
		case UI_KEY_RIGHT: to = radio_step(c, &lay, from < lay.count ? from : lay.count - 1, 1); break;
		case UI_KEY_HOME: to = radio_step(c, &lay, lay.count - 1, 1); break;
		case UI_KEY_END: to = radio_step(c, &lay, 0, -1); break;
		case UI_KEY_SPACE:
			to = from < lay.count && !radio_choice_disabled(c, &lay, from) ? from
			                                                               : radio_step(c, &lay, lay.count - 1, 1);
			break;
		default: return false;
		}
		if (to < lay.count)
		{
			radio_choose(ic, s, &lay, to);
		}
		return true;
	}
	default: return false;
	}
}

static void radio_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_radio_state* s = (const ui_radio_state*)state;
	radio_layout lay;
	if (s == NULL)
	{
		return;
	}
	node->value = (double)s->value;
	node->actions |= UI_CAN_SELECT;
	radio_lay(c, d, s->control.bounds, &lay);
	for (uint32_t i = 0; i < lay.count; ++i)
	{
		ui_snapshot_entry choice;
		uint8_t storage[BUTTON_TEXT];
		memset(&choice, 0, sizeof choice);
		choice.key = lay.ids[i];
		choice.role = UI_ROLE_RADIO;
		choice.name = buttons_keep(c,
		                           buttons_label(c, &c->defs[lay.rows[i]], dd_slice_u8_make(storage, sizeof storage)));
		choice.bounds = lay.cells[i];
		choice.state = UI_STATE_CHECKABLE | UI_STATE_FOCUSABLE;
		choice.actions = UI_CAN_SELECT | UI_CAN_PRESS;
		choice.value = s->value == lay.ids[i] ? 1.0 : 0.0;
		if (s->value == lay.ids[i])
		{
			choice.state |= UI_STATE_CHECKED | UI_STATE_SELECTED;
		}
		if (radio_choice_disabled(c, &lay, i))
		{
			choice.state |= UI_STATE_DISABLED;
		}
		(void)ui_snapshot_add(sc, &choice);
	}
}

static dd_status radio_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_radio_state* s = (ui_radio_state*)state;
	radio_layout lay;
	uint32_t i;
	uint64_t id;
	if (action->kind != UI_DO_SELECT && action->kind != UI_DO_PRESS)
	{
		return DD_UNSUPPORTED;
	}
	id = action->key;
	if (id == 0 && action->number >= 1.0 && action->number <= 4294967295.0)
	{
		id = (uint64_t)action->number;
	}
	if (id == 0 || id > UINT32_MAX)
	{
		return DD_NOT_FOUND;
	}
	radio_lay(c, d, s->control.bounds, &lay);
	i = radio_index(&lay, (uint32_t)id);
	if (i >= lay.count)
	{
		return DD_NOT_FOUND;
	}
	if (radio_choice_disabled(c, &lay, i))
	{
		return DD_ACCESS_DENIED;
	}
	radio_choose(ic, s, &lay, i);
	return DD_OK;
}

static const ui_kind_ops radio_ops = {
	.kind = UI_RADIO,
	.state_size = sizeof(ui_radio_state),
	.state_align = _Alignof(ui_radio_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_CHOICES | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS,
	.role = UI_ROLE_RADIO_GROUP,
	.check = radio_check,
	.update = radio_update,
	.measure = radio_measure,
	.paint = radio_paint,
	.input = radio_input,
	.snapshot = radio_snapshot,
	.act = radio_act,
};

const ui_kind_ops* ui_ops_radio(void)
{
	return &radio_ops;
}

/* ---- UI_ONOFF ----------------------------------------------------------------------------------------------- */

static const double onoff_travel = 0.15; /* seconds the knob takes from one end to the other */

static ld_rectf onoff_track(const ui_ctx* c, ld_rectf b)
{
	float w = ui_minf((float)c->theme->metrics.onoff_width, b.width);
	float h = ui_minf((float)c->theme->metrics.onoff_height, b.height);
	return ui_rectf(b.x, b.y + (b.height - h) * 0.5f, w, h);
}

static void onoff_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_onoff_state* s = (ui_onoff_state*)state;
	(void)d;
	if (s->value > 1)
	{
		s->value = 1;
	}
	s->knob = (float)s->value;
	s->moved_at = 0.0;
	ui_ctx_dirty(c);
}

static void onoff_update(ui_ctx* c, const ui_def* d, void* state)
{
	onoff_init(c, d, state);
	ui_ctx_relayout(c);
}

static void onoff_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_metrics* m = &c->theme->metrics;
	uint8_t storage[BUTTON_TEXT];
	dd_string text = buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	(void)state;
	(void)avail;
	*out = ui_sizef((float)m->onoff_width + (text.len != 0 ? (float)m->gap + buttons_text_width(c, text) : 0.0f),
	                ui_maxf((float)m->onoff_height, ui_text_line_height(c, UI_FACE_BODY)));
}

static void onoff_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	ui_onoff_state* s = (ui_onoff_state*)state;
	uint8_t storage[BUTTON_TEXT];
	dd_string text;
	ld_rectf track;
	ld_rectf knob;
	float along;
	float inset;
	float size;
	bool disabled;
	bool hot;
	ui_color ground;
	ui_color mark;
	if (s == NULL)
	{
		return;
	}
	disabled = ui_ctx_disabled(c);
	hot = ui_ctx_hot(c) && !disabled;
	track = onoff_track(c, s->control.bounds);
	along = ui_transition_at(c, s->moved_at, onoff_travel, UI_CURVE_EASE_OUT);
	s->knob = s->value != 0 ? along : 1.0f - along;
	if (along < 1.0f)
	{
		ui_paint_want(p, c->now + 1.0 / 60.0);
	}
	ground = buttons_mix(t->edit, hot ? t->accent_hover : t->accent, s->knob);
	mark = buttons_mix(hot ? t->text : t->text_muted, t->accent_text, s->knob);
	if (disabled)
	{
		ground = ui_ctrl_color_fade(ground, 0.4f);
		mark = t->text_disabled;
	}
	ui_paint_round(p, track, track.height * 0.5f, ground);
	if (s->knob < 1.0f)
	{
		ui_paint_border(p, track, (float)t->metrics.border, track.height * 0.5f,
		                ui_ctrl_color_fade(hot ? t->border_hover : t->border, 1.0f - s->knob));
	}
	inset = ui_maxf(2.0f, track.height * 0.2f);
	size = track.height - 2.0f * inset;
	knob = ui_rectf(track.x + inset + (track.width - 2.0f * inset - size) * s->knob, track.y + inset, size, size);
	ui_paint_ellipse(p, knob, mark);
	text = buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	if (text.len != 0)
	{
		ld_rectf b = s->control.bounds;
		float x = track.x + track.width + (float)t->metrics.gap;
		buttons_text(p, ui_rectf(x, b.y, b.x + b.width - x, b.height), text, disabled ? t->text_disabled : t->text,
		             UI_JUSTIFY_START);
	}
	ui_paint_focus_ring(p, track, track.height * 0.5f);
}

static void onoff_set(ui_input_ctx* ic, ui_onoff_state* s, uint8_t value)
{
	ui_ctx* c = ui_input_base(ic);
	if (s->value == value)
	{
		return;
	}
	s->value = value;
	s->moved_at = c->now;
	ui_ctx_dirty(c);
	(void)ui_emit_value(ic, UI_EV_TOGGLE, 0, value);
}

static bool onoff_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_onoff_state* s = (ui_onoff_state*)state;
	(void)d;
	if (ui_ctx_disabled(c) && in->kind != UI_IN_CAPTURE_LOST)
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
		if (in->button != UI_POINTER_LEFT)
		{
			return false;
		}
		if ((s->control.flags & UI_NO_FOCUS) == 0)
		{
			ui_input_focus(ic);
		}
		ui_input_capture(ic);
		buttons_live(&s->control, UI_PRESSED, true);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_UP:
	{
		bool inside = ui_ctx_contains(c, in->at);
		if (in->button != UI_POINTER_LEFT || !ui_input_captured(ic))
		{
			return false;
		}
		ui_input_release(ic);
		buttons_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		if (inside)
		{
			onoff_set(ic, s, (uint8_t)(s->value != 0 ? 0 : 1));
		}
		return true;
	}
	case UI_IN_CAPTURE_LOST:
		buttons_live(&s->control, UI_PRESSED, false);
		ui_ctx_dirty(c);
		return true;
	case UI_IN_KEY_DOWN:
		if (!ui_key_plain(in))
		{
			return false;
		}
		if (in->key == UI_KEY_SPACE || in->key == UI_KEY_ENTER)
		{
			if ((in->mods & UI_MOD_REPEAT) == 0)
			{
				onoff_set(ic, s, (uint8_t)(s->value != 0 ? 0 : 1));
			}
			return true;
		}
		if (in->key == UI_KEY_LEFT || in->key == UI_KEY_RIGHT)
		{
			onoff_set(ic, s, (uint8_t)(in->key == UI_KEY_RIGHT ? 1 : 0));
			return true;
		}
		return false;
	default: return false;
	}
}

static void onoff_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_onoff_state* s = (const ui_onoff_state*)state;
	uint8_t storage[BUTTON_TEXT];
	dd_string text = buttons_label(c, d, dd_slice_u8_make(storage, sizeof storage));
	if (text.len != 0)
	{
		node->name = buttons_keep(c, text);
	}
	node->state |= UI_STATE_CHECKABLE;
	if (s->value != 0)
	{
		node->state |= UI_STATE_CHECKED;
	}
	node->value = (double)s->value;
	node->min = 0.0;
	node->max = 1.0;
	node->actions |= UI_CAN_TOGGLE | UI_CAN_PRESS;
}

static dd_status onoff_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_onoff_state* s = (ui_onoff_state*)state;
	(void)d;
	if (action->kind == UI_DO_PRESS)
	{
		onoff_set(ic, s, (uint8_t)(s->value != 0 ? 0 : 1));
		return DD_OK;
	}
	if (action->kind == UI_DO_TOGGLE)
	{
		if (!isfinite(action->number))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (action->number < 0.0)
		{
			onoff_set(ic, s, (uint8_t)(s->value != 0 ? 0 : 1));
			return DD_OK;
		}
		onoff_set(ic, s, (uint8_t)(action->number >= 0.5 ? 1 : 0));
		return DD_OK;
	}
	return DD_UNSUPPORTED;
}

static const ui_kind_ops onoff_ops = {
	.kind = UI_ONOFF,
	.state_size = sizeof(ui_onoff_state),
	.state_align = _Alignof(ui_onoff_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS,
	.role = UI_ROLE_SWITCH,
	.init = onoff_init,
	.update = onoff_update,
	.measure = onoff_measure,
	.paint = onoff_paint,
	.input = onoff_input,
	.snapshot = onoff_snapshot,
	.act = onoff_act,
};

const ui_kind_ops* ui_ops_onoff(void)
{
	return &onoff_ops;
}

/* ---- UI_SLIDER ---------------------------------------------------------------------------------------------- */

static void slider_range(const ui_def* d, double* lo, double* hi)
{
	*lo = d->min;
	*hi = d->max;
	if (!(*hi > *lo))
	{
		*lo = 0.0;
		*hi = 1.0;
	}
}

/* A value held to the range and put on a step. */
static double slider_snap(const ui_def* d, double value)
{
	double lo;
	double hi;
	slider_range(d, &lo, &hi);
	if (!isfinite(value))
	{
		value = lo;
	}
	value = ui_clampd(value, lo, hi);
	if (d->step > 0.0)
	{
		value = ui_clampd(lo + floor((value - lo) / d->step + 0.5) * d->step, lo, hi);
	}
	return value;
}

/* The step a key takes: the row's, or a hundredth of the range. */
static double slider_key_step(const ui_def* d)
{
	double lo;
	double hi;
	slider_range(d, &lo, &hi);
	return d->step > 0.0 ? d->step : (hi - lo) / 100.0;
}

static bool slider_vertical(const ui_def* d)
{
	return d->style == UI_SLIDER_VERTICAL;
}

/* Where the thumb's centre runs, along the slider's axis: from the end that is min to the end that is max. */
static void slider_track_ends(const ui_ctx* c, const ui_def* d, ld_rectf b, float* from, float* to)
{
	float half = d->style == UI_SLIDER_TIMELINE ? 0.0f : (float)c->theme->metrics.slider_thumb * 0.5f;
	if (slider_vertical(d))
	{
		*from = b.y + b.height - half;
		*to = b.y + half;
	}
	else
	{
		*from = b.x + half;
		*to = b.x + b.width - half;
	}
}

static float slider_place(const ui_ctx* c, const ui_def* d, ld_rectf b, double value)
{
	double lo;
	double hi;
	float from;
	float to;
	slider_range(d, &lo, &hi);
	slider_track_ends(c, d, b, &from, &to);
	return from + (to - from) * (float)((value - lo) / (hi - lo));
}

static double slider_value_at(const ui_ctx* c, const ui_def* d, ld_rectf b, float along)
{
	double lo;
	double hi;
	float from;
	float to;
	float t;
	slider_range(d, &lo, &hi);
	slider_track_ends(c, d, b, &from, &to);
	t = to != from ? ui_clampf((along - from) / (to - from), 0.0f, 1.0f) : 0.0f;
	return slider_snap(d, lo + (hi - lo) * (double)t);
}

static ld_rectf slider_thumb(const ui_ctx* c, const ui_def* d, ld_rectf b, double value)
{
	float size = (float)c->theme->metrics.slider_thumb;
	float at = slider_place(c, d, b, value);
	if (slider_vertical(d))
	{
		return ui_rectf(b.x + (b.width - size) * 0.5f, at - size * 0.5f, size, size);
	}
	return ui_rectf(at - size * 0.5f, b.y + (b.height - size) * 0.5f, size, size);
}

static const char* slider_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style > UI_SLIDER_TIMELINE)
	{
		return "a slider's style is horizontal, vertical or timeline";
	}
	if (!isfinite(d->min) || !isfinite(d->max) || ((d->min != 0.0 || d->max != 0.0) && !(d->max > d->min)))
	{
		return "a slider's max is above its min";
	}
	if (!isfinite(d->step) || !(d->step >= 0.0))
	{
		return "a slider's step is not negative";
	}
	return NULL;
}

static void slider_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_slider_state* s = (ui_slider_state*)state;
	s->value = slider_snap(d, s->value);
	s->dragging = 0;
	ui_ctx_dirty(c);
}

static void slider_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_slider_state* s = (ui_slider_state*)state;
	s->value = slider_snap(d, s->value);
	ui_ctx_dirty(c);
}

static void slider_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	float across = (float)c->theme->metrics.control;
	float along = across * 6.0f;
	(void)state;
	(void)avail;
	*out = slider_vertical(d) ? ui_sizef(across, along) : ui_sizef(along, across);
}

static void slider_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_slider_state* s = (const ui_slider_state*)state;
	ld_rectf b;
	ld_rectf track;
	ld_rectf filled;
	ld_rectf thumb;
	float thick = (float)t->metrics.slider_track;
	float from;
	float to;
	float at;
	bool disabled;
	bool hot;
	ui_color fill;
	if (s == NULL)
	{
		return;
	}
	b = s->control.bounds;
	disabled = ui_ctx_disabled(c);
	hot = (ui_ctx_hot(c) || s->dragging != 0) && !disabled;
	slider_track_ends(c, d, b, &from, &to);
	at = slider_place(c, d, b, s->value);
	fill = disabled ? t->text_disabled : (hot ? t->accent_hover : t->fill);
	if (d->style == UI_SLIDER_TIMELINE)
	{
		const bool pair = s->track_fraction[0] > 0.0f && s->track_fraction[1] > 0.0f;
		const int rows = pair ? 2 : 1;
		thick = (float)t->metrics.slider_track * (hot ? 2.5f : 1.75f);
		const float y = b.y + (b.height - (float)rows * thick - (float)(rows - 1) * 2.0f) * 0.5f;
		for (int i = 0; i < rows; ++i)
		{
			const float width = (to - from) * (pair ? ui_clampf(s->track_fraction[i], 0.0f, 1.0f) : 1.0f);
			const float top = y + (float)i * (thick + 2.0f);
			ui_paint_round(p, ui_rectf(from, top, width, thick), thick * 0.5f, t->track);
			ui_paint_round(p, ui_rectf(from, top, ui_clampf(at - from, 0.0f, width), thick), thick * 0.5f, fill);
		}
		if (hot && s->dragging == 0)
		{
			const float x = ui_clampf(s->pointer_at, from, to);
			ui_paint_round(p, ui_rectf(x - 1.0f, y - 2.0f, 2.0f, (float)rows * thick + (float)(rows - 1) * 2.0f + 4.0f),
			               1.0f, t->text);
		}
		ui_paint_focus_ring(p, b, 2.0f);
		return;
	}
	if (slider_vertical(d))
	{
		float x = b.x + (b.width - thick) * 0.5f;
		track = ui_rectf(x, to, thick, from - to);
		filled = ui_rectf(x, at, thick, from - at);
	}
	else
	{
		float y = b.y + (b.height - thick) * 0.5f;
		track = ui_rectf(from, y, to - from, thick);
		filled = ui_rectf(from, y, at - from, thick);
	}
	ui_paint_round(p, track, thick * 0.5f, t->track);
	ui_paint_round(p, filled, thick * 0.5f, fill);
	thumb = slider_thumb(c, d, b, s->value);
	ui_paint_ellipse(p, thumb, disabled ? t->text_disabled : t->border);
	ui_paint_ellipse(p, ui_rectf_inset(thumb, (float)t->metrics.border), t->thumb);
	ui_paint_ellipse(p, ui_rectf_inset(thumb, thumb.width * (s->dragging != 0 ? 0.3f : (hot ? 0.2f : 0.26f))), fill);
	ui_paint_focus_ring(p, ui_rectf_inset(thumb, -2.0f), thumb.width * 0.5f + 2.0f);
}

/* The slider moved to value by the user: the view hears UI_EV_CHANGE, and UI_EV_COMMIT where the change is done. */
static void slider_move(ui_input_ctx* ic, const ui_def* d, ui_slider_state* s, double value, bool done)
{
	ui_ctx* c = ui_input_base(ic);
	value = slider_snap(d, value);
	if (value != s->value)
	{
		s->value = value;
		ui_ctx_dirty(c);
		(void)ui_emit_number(ic, UI_EV_CHANGE, 0, value);
	}
	if (done)
	{
		(void)ui_emit_number(ic, UI_EV_COMMIT, 0, s->value);
	}
}

static bool slider_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_slider_state* s = (ui_slider_state*)state;
	ld_rectf b = s->control.bounds;
	double step = slider_key_step(d);
	double lo;
	double hi;
	slider_range(d, &lo, &hi);
	if (ui_ctx_disabled(c) && in->kind != UI_IN_CAPTURE_LOST)
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
	{
		ld_rectf thumb = slider_thumb(c, d, b, s->value);
		float along = slider_vertical(d) ? in->at.y : in->at.x;
		if (in->button != UI_POINTER_LEFT)
		{
			return false;
		}
		if ((s->control.flags & UI_NO_FOCUS) == 0)
		{
			ui_input_focus(ic);
		}
		s->grab = 0.0f;
		s->grab_value = s->value;
		s->dragging = 1;
		if (d->style != UI_SLIDER_TIMELINE && ld_rectf_contains(ui_rectf_inset(thumb, -2.0f), in->at))
		{
			s->grab = along - slider_place(c, d, b, s->value);
		}
		else
		{
			slider_move(ic, d, s, slider_value_at(c, d, b, along), false);
		}
		ui_input_capture(ic);
		ui_ctx_dirty(c);
		return true;
	}
	case UI_IN_POINTER_MOVE:
		if (s->dragging == 0)
		{
			if (d->style == UI_SLIDER_TIMELINE)
			{
				s->pointer_at = in->at.x;
				ui_ctx_dirty(c);
				ui_event e = {.type = UI_EV_POINTER, .in.input = *in};
				e.in.input.item_fraction = b.width > 0.0f ? ui_clampf((in->at.x - b.x) / b.width, 0.0f, 1.0f) : 0.0f;
				(void)ui_emit_event(ic, &e);
			}
			return false;
		}
		slider_move(ic, d, s, slider_value_at(c, d, b, (slider_vertical(d) ? in->at.y : in->at.x) - s->grab), false);
		return true;
	case UI_IN_POINTER_UP:
		if (in->button != UI_POINTER_LEFT || s->dragging == 0)
		{
			return false;
		}
		s->dragging = 0;
		ui_input_release(ic);
		ui_ctx_dirty(c);
		slider_move(ic, d, s, s->value, true);
		return true;
	case UI_IN_CAPTURE_LOST:
		if (s->dragging != 0)
		{
			s->dragging = 0;
			ui_ctx_dirty(c);
			slider_move(ic, d, s, s->value, true);
		}
		return true;
	case UI_IN_POINTER_LEAVE:
		if (d->style == UI_SLIDER_TIMELINE)
		{
			const ui_event e = {.type = UI_EV_POINTER, .in.input = *in};
			(void)ui_emit_event(ic, &e);
		}
		return false;
	case UI_IN_WHEEL:
		if ((d->style != UI_SLIDER_TIMELINE && !ui_ctx_focused(c)) || in->delta.y == 0.0f)
		{
			return false;
		}
		if (d->style == UI_SLIDER_TIMELINE && s->wheel_step > 0.0)
		{
			step = s->wheel_step;
		}
		slider_move(ic, d, s, s->value + (in->delta.y < 0.0f ? step : -step), true);
		return true;
	case UI_IN_KEY_DOWN:
	{
		double value = s->value;
		if (!ui_key_plain(in))
		{
			return false;
		}
		switch (in->key)
		{
		case UI_KEY_LEFT:
		case UI_KEY_DOWN: value -= step; break;
		case UI_KEY_RIGHT:
		case UI_KEY_UP: value += step; break;
		case UI_KEY_PAGE_DOWN: value -= step * (double)SLIDER_PAGE; break;
		case UI_KEY_PAGE_UP: value += step * (double)SLIDER_PAGE; break;
		case UI_KEY_HOME: value = lo; break;
		case UI_KEY_END: value = hi; break;
		default: return false;
		}
		slider_move(ic, d, s, value, true);
		return true;
	}
	default: return false;
	}
}

static void slider_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_slider_state* s = (const ui_slider_state*)state;
	double lo;
	double hi;
	(void)sc;
	slider_range(d, &lo, &hi);
	node->value = s->value;
	node->min = lo;
	node->max = hi;
	node->actions |= UI_CAN_SET_VALUE;
}

static dd_status slider_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_slider_state* s = (ui_slider_state*)state;
	if (action->kind != UI_DO_SET_VALUE)
	{
		return DD_UNSUPPORTED;
	}
	if (!isfinite(action->number))
	{
		return DD_INVALID_ARGUMENT;
	}
	slider_move(ic, d, s, action->number, true);
	return DD_OK;
}

static const ui_kind_ops slider_ops = {
	.kind = UI_SLIDER,
	.state_size = sizeof(ui_slider_state),
	.state_align = _Alignof(ui_slider_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS | UI_KIND_WHEEL,
	.role = UI_ROLE_SLIDER,
	.check = slider_check,
	.init = slider_init,
	.update = slider_update,
	.measure = slider_measure,
	.paint = slider_paint,
	.input = slider_input,
	.snapshot = slider_snapshot,
	.act = slider_act,
};

const ui_kind_ops* ui_ops_slider(void)
{
	return &slider_ops;
}
