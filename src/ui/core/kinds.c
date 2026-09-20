// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the kinds and the rows: the dispatch over every kind, walking a definition's rows and their blocks, what a
// row says and holds, the checks a view passes when it is shown, and its controls' start.

#include "core.h"

#include <inttypes.h>
#include <stdio.h>

const ui_kind_ops* ui_kind_ops_of(ui_kind kind)
{
	switch (kind)
	{
	case UI_ROW:
	case UI_COLUMN:
	case UI_GRID:
	case UI_DOCK: return ui_ops_box();
	case UI_SPLIT: return ui_ops_split();
	case UI_SWITCH: return ui_ops_switch();
	case UI_SCROLL: return ui_ops_scroll();
	case UI_REPEAT: return ui_ops_repeat();
	case UI_LABEL: return ui_ops_label();
	case UI_MARKDOWN: return ui_ops_markdown();
	case UI_ICON: return ui_ops_icon();
	case UI_PICTURE: return ui_ops_picture();
	case UI_SEPARATOR: return ui_ops_separator();
	case UI_SPACER: return ui_ops_spacer();
	case UI_BUTTON: return ui_ops_button();
	case UI_CHECK: return ui_ops_check();
	case UI_RADIO: return ui_ops_radio();
	case UI_ONOFF: return ui_ops_onoff();
	case UI_SLIDER: return ui_ops_slider();
	case UI_PROGRESS: return ui_ops_progress();
	case UI_EDIT: return ui_ops_edit();
	case UI_TEXT_AREA: return ui_ops_text_area();
	case UI_NUMBER: return ui_ops_number();
	case UI_DROPDOWN: return ui_ops_dropdown();
	case UI_COLOR: return ui_ops_color();
	case UI_TABS: return ui_ops_tabs();
	case UI_BREADCRUMB: return ui_ops_breadcrumb();
	case UI_COMMANDS: return ui_ops_commands();
	case UI_MENU_BAR: return ui_ops_menu_bar();
	case UI_MENU: return ui_ops_menu();
	case UI_LIST: return ui_ops_list();
	case UI_TABLE: return ui_ops_table();
	case UI_TILES: return ui_ops_tiles();
	case UI_TREE: return ui_ops_tree();
	case UI_PROPERTIES: return ui_ops_properties();
	case UI_TRANSCRIPT: return ui_ops_transcript();
	case UI_CODE: return ui_ops_code();
	case UI_DIFF: return ui_ops_diff();
	case UI_HEX: return ui_ops_hex();
	case UI_CELLS: return ui_ops_cells();
	case UI_VIEWER: return ui_ops_viewer();
	case UI_VIDEO: return ui_ops_video();
	case UI_FRAMEBUFFER: return ui_ops_framebuffer();
	case UI_CHART: return ui_ops_chart();
	case UI_FORM: return ui_ops_form();
	case UI_CANVAS: return ui_ops_canvas();
	}
	return NULL;
}

/* The ops of a row, which its view's checks have proved has a kind. */
static const ui_kind_ops* row_ops(const ui_def* d)
{
	ui_kind kind;
	LD_CHECK(ui_kind_from_u16(d->kind, &kind));
	return ui_kind_ops_of(kind);
}

/* ---- Rows ----------------------------------------------------------------------------------------------------- */

/* A list's rows as a row's number: a definition holds no more than a uint32_t counts. */
static uint32_t rows_of(ui_def_list defs)
{
	LD_CHECK(defs.len <= UINT32_MAX);
	return (uint32_t)defs.len;
}

uint32_t ui_def_next(ui_def_list defs, uint32_t row)
{
	const uint32_t count = rows_of(defs);
	uint32_t next;
	uint32_t pending;
	if (row >= count)
	{
		return count;
	}
	next = row + 1;
	pending = defs.p[row].children;
	while (pending > 0 && next < count)
	{
		pending -= 1;
		pending += defs.p[next].children;
		next += 1;
	}
	return next;
}

uint32_t ui_def_child(ui_def_list defs, uint32_t row, uint32_t n)
{
	const uint32_t count = rows_of(defs);
	uint32_t child;
	uint32_t i;
	if (row >= count || n >= defs.p[row].children)
	{
		return count;
	}
	child = row + 1;
	for (i = 0; i < n && child < count; ++i)
	{
		child = ui_def_next(defs, child);
	}
	return child < count ? child : count;
}

uint32_t ui_def_choice(ui_def_list defs, uint32_t row, uint32_t id)
{
	const uint32_t count = rows_of(defs);
	uint32_t child;
	uint32_t i;
	if (row >= count)
	{
		return count;
	}
	child = row + 1;
	for (i = 0; i < defs.p[row].children && child < count; ++i)
	{
		if (defs.p[child].id == id)
		{
			return child;
		}
		child = ui_def_next(defs, child);
	}
	return count;
}

bool ui_core_window_maximised(ui_window* w)
{
	const ui_host* host = w->config.host;
	return host->window_state != NULL && (host->window_state(host->ctx, w) & UI_WINDOW_MAXIMISED) != 0;
}

bool ui_def_restoring(const ui_ctx* c, const ui_def* d)
{
	return d->restore_icon != 0 && ui_core_window_maximised(c->window);
}

dd_string ui_def_label(const ui_ctx* c, const ui_def* d)
{
	if (ui_def_restoring(c, d))
	{
		return dd_string_cstr("Restore");
	}
	if (d->label != 0)
	{
		return ui_app_string(c->tables, d->label);
	}
	if (d->text.len != 0)
	{
		return d->text;
	}
	if (d->command != 0)
	{
		return ui_ctx_command_text(c, d->command);
	}
	return dd_string_make(NULL, 0);
}

dd_slice_u8 ui_def_buffer(const ui_ctx* c, const ui_def* d)
{
	if (d->buffer == 0 || c->base == NULL)
	{
		return dd_slice_u8_make(NULL, 0);
	}
	return dd_slice_u8_make(c->base + d->buffer, d->capacity);
}

dd_slice_u8 ui_def_extra(const ui_ctx* c, const ui_def* d)
{
	if (d->extra == 0 || c->base == NULL)
	{
		return dd_slice_u8_make(NULL, 0);
	}
	return dd_slice_u8_make(c->base + d->extra, d->extra_capacity);
}

dd_string ui_def_text(const ui_ctx* c, const ui_def* d)
{
	dd_slice_u8 b = ui_def_buffer(c, d);
	const uint8_t* zero;
	if (b.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	zero = (const uint8_t*)memchr(b.p, 0, b.len);
	return dd_string_make(b.p, zero != NULL ? (size_t)(zero - b.p) : b.len);
}

dd_string ui_def_shown_text(const ui_ctx* c, const ui_def* d, dd_string bound)
{
	if (bound.len != 0)
	{
		return bound;
	}
	if (d->buffer != 0)
	{
		return ui_def_text(c, d);
	}
	return ui_def_label(c, d);
}

void* ui_def_state(const ui_ctx* c, uint32_t row)
{
	if (row >= c->count || c->defs[row].state == 0 || c->base == NULL)
	{
		return NULL;
	}
	return c->base + c->defs[row].state;
}

void* ui_core_state(uint8_t* base, const ui_def* d)
{
	return d->state != 0 && base != NULL ? base + d->state : NULL;
}

ui_control* ui_core_control(uint8_t* base, const ui_def* d)
{
	return (ui_control*)ui_core_state(base, d);
}

bool ui_core_choices(const ui_def* d)
{
	return (row_ops(d)->flags & UI_KIND_CHOICES) != 0;
}

uint32_t ui_core_repeat_capacity(const ui_def* d)
{
	return d->stride != 0 ? d->extra_capacity / d->stride : 0;
}

/* A repeat's element rows name offsets of its first element, from the block's start, so element i is the block moved
   on by i strides. */
uint8_t* ui_core_repeat_base(uint8_t* base, const ui_def* d, uint32_t element)
{
	return base + (size_t)element * (size_t)d->stride;
}

dd_slice_u8 ui_core_block_at(ui_view* view, uint8_t* base)
{
	uint8_t* block = (uint8_t*)view;
	LD_CHECK(base >= block && base <= block + view->size);
	return dd_slice_u8_make(base, view->size - (size_t)(base - block));
}

dd_slice_u8 ui_core_block(ui_view* view)
{
	return dd_slice_u8_make((uint8_t*)view, view->size);
}

dd_slice_u8 ui_core_repeat_block(dd_slice_u8 base, const ui_def* d, uint32_t element)
{
	const size_t by = (size_t)element * (size_t)d->stride;
	LD_CHECK(by <= base.len);
	return dd_slice_u8_make(base.p + by, base.len - by);
}

uint32_t ui_core_find(const ui_view* view, uint32_t id)
{
	uint32_t row;
	if (id == 0)
	{
		return view->count;
	}
	for (row = 0; row < view->count; ++row)
	{
		if (view->def[row].id == id)
		{
			return row;
		}
	}
	return view->count;
}

uint32_t ui_core_repeat_of(const ui_view* view, uint32_t row)
{
	uint32_t r;
	uint32_t found = UINT32_MAX;
	for (r = 0; r < row && r < view->count; ++r)
	{
		if (view->def[r].kind == (uint16_t)UI_REPEAT && row < ui_def_next(ui_def_list_make(view->def, view->count), r))
		{
			found = r;
		}
	}
	return found;
}

const ui_def* ui_def_find(const ui_view* view, uint32_t id)
{
	uint32_t row = ui_core_find(view, id);
	return row < view->count ? &view->def[row] : NULL;
}

void* ui_state(ui_view* view, uint32_t id)
{
	const ui_def* d = ui_def_find(view, id);
	return d != NULL && d->state != 0 ? (uint8_t*)view + d->state : NULL;
}

/* ---- Walking every control ------------------------------------------------------------------------------------ */

static void each_rows(ui_view* view, uint32_t first, uint32_t end, dd_slice_u8 base, uint32_t element,
                      ui_core_each_fn* fn, void* ctx)
{
	uint32_t row = first;
	while (row < end)
	{
		const ui_def* d = &view->def[row];
		if (d->state != 0)
		{
			fn(ctx, view, row, base, element);
		}
		if (d->kind == (uint16_t)UI_REPEAT)
		{
			uint32_t sub_end = ui_def_next(ui_def_list_make(view->def, view->count), row);
			uint32_t capacity = ui_core_repeat_capacity(d);
			uint32_t e;
			for (e = 0; e < capacity; ++e)
			{
				each_rows(view, row + 1, sub_end, ui_core_repeat_block(base, d, e), e + 1, fn, ctx);
			}
			row = sub_end;
			continue;
		}
		if (ui_core_choices(d))
		{
			row = ui_def_next(ui_def_list_make(view->def, view->count), row);
			continue;
		}
		row += 1;
	}
}

void ui_core_each(ui_view* view, ui_core_each_fn* fn, void* ctx)
{
	each_rows(view, 0, view->count, ui_core_block(view), 0, fn, ctx);
}

/* ---- Checks --------------------------------------------------------------------------------------------------- */

/* Whether [offset, offset + size) lies in [low, high). */
static bool inside(uint32_t offset, size_t size, size_t low, size_t high)
{
	size_t end;
	return offset >= low && dd_add_size(offset, size, &end) && end <= high;
}

/* What a row of a walk lies in: the view's block, a repeat's first element, or a list of choices. */
typedef struct check_frame
{
	uint32_t end;
	size_t low;
	size_t high;
	bool repeat;
	bool choices;
} check_frame;

static void check_fail(const char* what)
{
	ld_trap(what, __FILE__, __LINE__);
}

/* Stops the program for an id on two rows, first and second, naming the id, the rows and the view: by its name, else by
   its slot. */
static void check_fail_id(const ui_view* view, uint32_t slot, uint32_t id, uint32_t first, uint32_t second)
{
	char what[192];
	const dd_string name = view->name;
	if (name.p != NULL && name.len != 0)
	{
		(void)snprintf(what, sizeof what, "id %" PRIu32 " is on two rows of view \"%.*s\": %" PRIu32 " and %" PRIu32,
		               id, (int)(name.len < 80 ? name.len : 80), (const char*)name.p, first, second);
	}
	else if (slot != (uint32_t)UI_NO_SLOT)
	{
		(void)snprintf(what, sizeof what,
		               "id %" PRIu32 " is on two rows of the view in slot %" PRIu32 ": %" PRIu32 " and %" PRIu32, id,
		               slot, first, second);
	}
	else
	{
		(void)snprintf(what, sizeof what, "id %" PRIu32 " is on two rows of a popup's view: %" PRIu32 " and %" PRIu32,
		               id, first, second);
	}
	check_fail(what);
}

void ui_core_check_view(const ui_view* view, uint32_t slot)
{
	check_frame stack[UI_MAX_DEPTH + 1];
	uint32_t depth = 0;
	uint32_t row;
	const ui_def* defs = view->def;
	uint32_t count = view->count;
	LD_CHECK(defs != NULL && count > 0);
	LD_CHECK(view->size >= sizeof(ui_view));
	if (ui_def_next(ui_def_list_make(defs, count), 0) != count)
	{
		check_fail("a view's first row must hold every row: its children's counts and the view's count disagree");
	}
	{
		/* The children's counts must not run past the definition. */
		uint32_t pending = 1;
		for (row = 0; row < count; ++row)
		{
			if (pending == 0)
			{
				check_fail("a view's rows run past its first row's subtree");
			}
			pending -= 1;
			pending += defs[row].children;
		}
		if (pending != 0)
		{
			check_fail("a view's children's counts run past its rows");
		}
	}
	for (row = 0; row < count; ++row)
	{
		const ui_def* d = &defs[row];
		ui_kind kind;
		const ui_kind_ops* ops;
		size_t low = sizeof(ui_view);
		size_t high = view->size;
		bool repeat = false;
		bool choices = false;
		uint32_t k;
		while (depth > 0 && stack[depth - 1].end <= row)
		{
			depth -= 1;
		}
		if (depth > 0)
		{
			low = stack[depth - 1].low;
			high = stack[depth - 1].high;
			repeat = stack[depth - 1].repeat;
			choices = stack[depth - 1].choices;
		}
		if (!ui_kind_from_u16(d->kind, &kind))
		{
			check_fail("a view's row names no kind");
		}
		ops = ui_kind_ops_of(kind);
		LD_CHECK(ops != NULL);
		if (kind != UI_ROW && kind != UI_COLUMN && kind != UI_GRID && kind != UI_DOCK)
		{
			LD_CHECK(ops->kind == (uint32_t)kind);
		}
		if (d->id != 0)
		{
			for (k = 0; k < row; ++k)
			{
				if (defs[k].id == d->id)
				{
					check_fail_id(view, slot, d->id, k, row);
				}
			}
		}
		if (choices)
		{
			if (d->kind != (uint16_t)UI_LABEL || d->children != 0 || d->state != 0 || d->buffer != 0)
			{
				check_fail("a choice is a UI_LABEL row with no children, state or buffer");
			}
			continue;
		}
		if ((ops->flags & UI_KIND_STATE) != 0 && d->state == 0)
		{
			check_fail("a row of this kind needs a state");
		}
		if (d->state != 0)
		{
			if (ops->state_size == 0)
			{
				check_fail("a row names a state for a kind that keeps none");
			}
			if (!inside(d->state, ops->state_size, low, high))
			{
				check_fail("a row's state does not lie inside its block, after the view's header");
			}
			if (ops->state_align > 1 && d->state % ops->state_align != 0)
			{
				check_fail("a row's state is not aligned as its kind's state must be");
			}
		}
		if (d->buffer != 0 ? (d->capacity == 0 || !inside(d->buffer, d->capacity, low, high)) : d->capacity != 0)
		{
			check_fail("a row's buffer does not lie inside its block");
		}
		if ((ops->flags & UI_KIND_BUFFER) != 0 && d->buffer == 0)
		{
			check_fail("a row of this kind needs a buffer");
		}
		if (d->extra != 0 ? (d->extra_capacity == 0 || !inside(d->extra, d->extra_capacity, low, high))
		                  : d->extra_capacity != 0)
		{
			check_fail("a row's extra buffer does not lie inside its block");
		}
		if ((ops->flags & (UI_KIND_CONTAINER | UI_KIND_CHOICES)) == 0 && d->children != 0)
		{
			check_fail("a row of a kind that holds nothing has children");
		}
		if (kind == UI_SPLIT && d->children != 2)
		{
			check_fail("a split holds two children");
		}
		if ((kind == UI_SCROLL || kind == UI_REPEAT) && d->children != 1)
		{
			check_fail("a scroll and a repeat hold one child");
		}
		if (kind == UI_REPEAT && (d->extra == 0 || d->stride == 0 || d->extra_capacity < d->stride))
		{
			check_fail("a repeat names its array, as extra, and the stride of its elements");
		}
		if (repeat && kind == UI_REPEAT)
		{
			check_fail("a repeat may not hold a repeat");
		}
		if (ops->check != NULL)
		{
			ui_check k2;
			const char* why;
			k2.defs = defs;
			k2.count = count;
			k2.row = row;
			k2.base_size = high;
			k2.in_template = false;
			k2.in_repeat = repeat;
			why = ops->check(&k2);
			if (why != NULL)
			{
				check_fail(why);
			}
		}
		if (d->children != 0)
		{
			if (depth >= UI_MAX_DEPTH)
			{
				check_fail("a view nests deeper than UI_MAX_DEPTH");
			}
			stack[depth].end = ui_def_next(ui_def_list_make(defs, count), row);
			stack[depth].low = low;
			stack[depth].high = high;
			stack[depth].repeat = repeat;
			stack[depth].choices = (ops->flags & UI_KIND_CHOICES) != 0;
			if (kind == UI_REPEAT)
			{
				stack[depth].low = d->extra;
				stack[depth].high = (size_t)d->extra + d->stride;
				stack[depth].repeat = true;
			}
			depth += 1;
		}
	}
}

/* ---- The start of a view's controls --------------------------------------------------------------------------- */

typedef struct init_walk
{
	ui_window* w;
} init_walk;

static void init_control(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 block, uint32_t element)
{
	uint8_t* base = block.p;
	init_walk* walk = (init_walk*)ctx;
	const ui_def* d = &view->def[row];
	const ui_kind_ops* ops = row_ops(d);
	ui_control* control = ui_core_control(base, d);
	ui_ctx c;
	uint64_t kept;
	if (control == NULL)
	{
		return;
	}
	kept = control->flags & (uint64_t)(UI_HIDDEN | UI_DISABLED | UI_READ_ONLY);
	memset(&control->bounds, 0, sizeof control->bounds);
	memset(&control->from, 0, sizeof control->from);
	memset(&control->drawn, 0, sizeof control->drawn);
	control->hash = 0;
	control->start = 0.0;
	control->opacity = 1.0f;
	control->flags = d->flags | kept;
	control->live = (uint16_t)(UI_DIRTY | UI_RELAYOUT);
	control->motion = 0;
	control->row = row;
	if (ops->init != NULL)
	{
		ui_core_ctx(walk->w, view, row, block, element, &c);
		ops->init(&c, d, control);
	}
}

void ui_core_init_view(ui_window* w, ui_view* view)
{
	init_walk walk;
	walk.w = w;
	ui_core_each(view, init_control, &walk);
}

void ui_core_ctx(ui_window* w, ui_view* view, uint32_t row, dd_slice_u8 base, uint32_t element, ui_ctx* out)
{
	memset(out, 0, sizeof *out);
	out->window = w;
	out->view = view;
	out->defs = view->def;
	out->count = view->count;
	out->row = row;
	out->base = base.p;
	out->base_size = base.len;
	out->state = row < view->count ? ui_core_state(base.p, &view->def[row]) : NULL;
	out->theme = &w->theme;
	out->host = w->config.host;
	out->tables = w->config.tables;
	out->scratch = w->config.scratch;
	out->scale = view->scale > 0.0f ? view->scale : w->scale;
	out->element = element;
	out->now = w->now;
	out->via = (uint16_t)UI_VIA_NONE;
}

/* ---- What a control is now ------------------------------------------------------------------------------------ */

ui_control* ui_ctx_control(const ui_ctx* c)
{
	return (ui_control*)c->state;
}

bool ui_ctx_focused(const ui_ctx* c)
{
	const ui_control* control = ui_ctx_control(c);
	return control != NULL && (control->live & UI_FOCUSED) != 0;
}

bool ui_ctx_hot(const ui_ctx* c)
{
	const ui_control* control = ui_ctx_control(c);
	return control != NULL && (control->live & UI_HOT) != 0;
}

bool ui_ctx_pressed(const ui_ctx* c)
{
	const ui_control* control = ui_ctx_control(c);
	return control != NULL && (control->live & UI_PRESSED) != 0;
}

bool ui_ctx_disabled(const ui_ctx* c)
{
	const ui_control* control = ui_ctx_control(c);
	if (control != NULL && ((control->flags & UI_DISABLED) != 0 || (control->live & UI_LIVE_DISABLED_UP) != 0))
	{
		return true;
	}
	return c->window != NULL && c->view != NULL && c->view->surface == 0 && ui_core_modal(c->window);
}

bool ui_ctx_window_active(const ui_ctx* c)
{
	return c->window != NULL && (c->window->flags & UI_WIN_ACTIVE) != 0;
}

bool ui_ctx_contains(const ui_ctx* c, ld_pointf at)
{
	const ui_control* control = ui_ctx_control(c);
	return control != NULL && ld_rectf_contains(control->bounds, at);
}

/* A control's own popup is drawn again with it. */
static void dirty_custom(ui_ctx* c, const ui_control* control)
{
	if (control != NULL && (control->live & UI_OPEN) != 0)
	{
		ui_popup_rt* p = ui_core_popup_custom_of(c->window, c->view, c->row, c->element);
		if (p != NULL && p->view != NULL)
		{
			ui_core_dirty(c->window, p->view);
		}
	}
}

void ui_ctx_dirty(ui_ctx* c)
{
	ui_control* control = ui_ctx_control(c);
	if (control != NULL)
	{
		control->live |= (uint16_t)UI_DIRTY;
	}
	if (c->window != NULL && c->view != NULL)
	{
		if (control != NULL && c->defs == c->view->def && ui_core_draws_alone(c->view, c->row))
		{
			ui_core_dirty_alone(c->window, c->view);
		}
		else
		{
			ui_core_dirty(c->window, c->view);
		}
		dirty_custom(c, control);
	}
}

void ui_ctx_relayout(ui_ctx* c)
{
	ui_control* control = ui_ctx_control(c);
	if (control != NULL)
	{
		control->live |= (uint16_t)(UI_RELAYOUT | UI_DIRTY);
	}
	if (c->window != NULL && c->view != NULL)
	{
		/* A row of the view's own, not a template's nor an element's: where it measures as it did, it alone is arranged
		   again. */
		if (c->defs == c->view->def && c->base == (uint8_t*)c->view && c->element == 0)
		{
			ui_core_relayout_control(c->window, c->view, c->row);
		}
		else
		{
			ui_core_relayout(c->window, c->view);
		}
		dirty_custom(c, control);
	}
}

void ui_ctx_wake(ui_ctx* c, double at)
{
	ui_control* control = ui_ctx_control(c);
	if (control != NULL)
	{
		control->live |= (uint16_t)UI_LIVE_TICK;
		if (c->view != NULL && c->defs == c->view->def)
		{
			ui_core_animate(c->window, c->view, c->row, c->base, c->element);
		}
		else if (c->window != NULL)
		{
			c->window->animating_over = true;
		}
	}
	if (c->window != NULL)
	{
		ui_core_wake(c->window, at);
	}
}

/* ---- Hashes --------------------------------------------------------------------------------------------------- */

uint64_t ui_hash_bytes(uint64_t seed, dd_view_u8 bytes)
{
	uint64_t h = seed != 0 ? seed : UINT64_C(0xCBF29CE484222325);
	size_t i = 0;
	uint64_t tail = 0;
	for (; i + 8 <= bytes.len; i += 8)
	{
		uint64_t v;
		memcpy(&v, bytes.p + i, sizeof v);
		h = ui_core_mix(h, v);
	}
	if (i < bytes.len)
	{
		memcpy(&tail, bytes.p + i, bytes.len - i);
	}
	/* The length, with the last bytes, keeps "a" and "a\0" apart. */
	h = ui_core_mix(h, tail);
	return ui_core_mix(h, (uint64_t)bytes.len);
}

uint64_t ui_hash_u64(uint64_t seed, uint64_t value)
{
	return ui_core_mix(seed != 0 ? seed : UINT64_C(0xCBF29CE484222325), value);
}
