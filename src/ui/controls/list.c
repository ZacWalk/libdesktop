// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the collections of rows. UI_LIST draws each record from a template - the built-in detail row, or the one
// the record's template field chooses - one height a grid lays out arithmetically, several heights a flow walks.
// UI_TABLE draws a column for its title and each of its UI_USE_COLUMN fields under headings that sort and are sized
// by dragging their edges. UI_TREE draws records with parent, depth and has-children fields, opened and closed by a
// bit of each record's state byte, a closed record's descendants walked past; a UI_TABLE bound with parent or depth
// fields is a tree's table, its first column indented and opened the same way. UI_PROPERTIES draws names and values
// in groups the user closes, bound straight onto packed properties. The selection, keys, band, rename and drops are
// the engine's (items.c).

#include "items.h"

#include "libdesktop/text/strings.h"

#include <math.h>
#include <string.h>

enum
{
	TREE_DEEPEST = 256, /* the most parents a tree's walk climbs: a deeper chain, or a loop, hides the record */
	TABLE_SLOTS = UI_TABLE_COLUMNS + 1,
	EDGE_GRAB = 4,        /* how near a column's edge a press takes it, in dips */
	NAMES_MEASURED = 512, /* the most names the properties measure for their column's width */
	COPY_ROOM = 65536     /* the most text the properties copy */
};

/* The bar's room at the right of rows that are taller than their area. */
static float bar_room(const ui_ctx* c)
{
	return (float)c->theme->metrics.scroll_bar;
}

/* Rows of one height as a grid of one column under the sections' headings. */
static void rows_grid(const ui_ctx* c, ui_items* it, ld_rectf area, float row, ui_items_geo* g)
{
	memset(g, 0, sizeof *g);
	g->binding = &it->binding;
	g->items = it;
	g->mode = UI_ITEMS_GRID;
	g->area = area;
	g->width = area.width;
	g->columns = 1;
	g->cell_width = area.width;
	g->cell_height = row;
	g->heading = it->binding.section_count != 0 ? (float)c->theme->metrics.section : 0.0f;
	g->offset = ui_scroller_offset(&it->scroll);
}

/* Takes the bar's room from the rows where they are taller than their area: as last laid out, where they were. */
static void rows_bar(const ui_ctx* c, const ui_items* it, ui_items_geo* g)
{
	const float extent = it->stale == 0 ? (float)it->scroll.content.height : ui_items_extent(g);
	if (extent > g->area.height && g->width > bar_room(c))
	{
		g->width -= bar_room(c);
		g->cell_width = g->width;
	}
}

/* Sets the scroller to the rows' extent, and works out what shows. */
static void rows_settle(ui_items_call* k, float extent)
{
	const uint8_t axes = (uint8_t)(k->items->scroll.axes != 0 ? k->items->scroll.axes : UI_AXIS_Y);
	ui_scroller_set(&k->items->scroll, ui_sizef(k->geo.width, extent), ui_sizef(k->geo.area.width, k->geo.area.height),
	                axes);
	k->geo.offset = ui_scroller_offset(&k->items->scroll);
	k->items->stale = 0;
	ui_items_range(k);
}

/* Lays rows out: the scroller set to their extent, what shows worked out. */
static void rows_arrange(ui_items_call* k)
{
	rows_settle(k, ui_items_extent(&k->geo));
}

static void rows_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	(void)d;
	(void)state;
	out->width = isinf(avail.width) ? 320.0f : avail.width;
	out->height = isinf(avail.height) ? (float)c->theme->metrics.row * 10.0f : avail.height;
}

static const char* rows_check(const ui_check* k)
{
	if (k->in_template)
	{
		return "a collection cannot be a template's row";
	}
	return NULL;
}

static void rows_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

/* A row's ground: its selection, the pointer over it, a drag over it, the keyboard's ring. */
static void paint_record_ground(ui_paint* p, ui_items_call* k, const ui_items_look* look, ld_rectf rect)
{
	ui_items_paint_ground(p, k, look, rect, 0.0f);
}

/* ---- UI_LIST -------------------------------------------------------------------------------------------------- */

typedef struct list_lines
{
	const ui_binding* binding;
	const ui_template* builtin;
	float row;     /* the built-in row's height, and a template's that names none */
	float heading; /* a section heading's; 0: none */
	bool links;
} list_lines;

typedef struct list_call
{
	ui_items_call k;
	list_lines lines;
} list_call;

/* A template's row height: its own, or the list's. */
static float template_row(const ui_template* t, float row)
{
	return t != NULL && t->height > 0 ? (float)t->height : row;
}

static float link_heading_height(const ui_section* s, float heading)
{
	return (s->flags & UI_SECTION_NO_HEADING) != 0 ? 0.0f : s->title.len != 0 ? heading : 8.0f;
}

static bool list_visit_link_headings(const ui_items_call* k, const ui_items_spot* spot, ui_items_visit_fn* fn,
                                     void* ctx)
{
	const ui_binding* b = &k->items->binding;
	uint32_t first = spot->section;
	while (first > 0 && b->sections[first - 1].first == spot->position && b->sections[first - 1].count == 0)
	{
		--first;
	}
	ui_items_spot part = *spot;
	for (uint32_t i = first; i <= spot->section; ++i)
	{
		part.section = i;
		part.rect.height = link_heading_height(&b->sections[i], k->geo.heading);
		if (part.rect.height > 0.0f && !fn(ctx, &part))
		{
			return false;
		}
		part.rect.y += part.rect.height;
	}
	return true;
}

static void list_line(void* ctx, uint32_t position, uint32_t* walk, ui_items_line* out)
{
	const list_lines* L = (const list_lines*)ctx;
	const ui_binding* b = L->binding;
	uint32_t section = *walk;
	out->heading = 0.0f;
	out->group = UINT32_MAX;
	out->depth = 0;
	const uint32_t count = b->order != NULL ? b->order_count : b->count;
	out->height = position < count ? template_row(ui_template_choose(b, position, L->builtin), L->row) : 0.0f;
	if (b->section_count != 0)
	{
		while (section + 1 < b->section_count && position >= b->sections[section].first + b->sections[section].count)
		{
			if (L->links && b->sections[section].first == position)
			{
				out->heading += link_heading_height(&b->sections[section], L->heading);
			}
			section += 1;
		}
		if (position == b->sections[section].first && L->heading > 0.0f)
		{
			out->heading += L->links ? link_heading_height(&b->sections[section], L->heading) : L->heading;
		}
		if ((b->sections[section].flags & UI_SECTION_COLLAPSED) != 0)
		{
			out->height = 0.0f;
		}
		out->group = section;
	}
	*walk = section;
}

/* The default row height: the theme's, or what the primary template asks for the first record. */
static float list_row(ui_ctx* c, const ui_list_state* s, float width)
{
	const ui_binding* b = &s->items.binding;
	const uint8_t* first = ui_binding_at(b, 0);
	float row = (float)c->theme->metrics.row;
	if (first != NULL)
	{
		const ui_template* tpl = b->templates != NULL && b->template_count != 0 ? &b->templates[0]
		                                                                        : ui_template_detail();
		const ld_sizef asked = ui_template_measure(c, tpl, b, first, width);
		row = ui_maxf(row, ceilf(asked.height));
	}
	return row;
}

static ld_rectf list_title(const ui_items_call* k, uint32_t position, ld_rectf cell)
{
	const ui_binding* b = &k->items->binding;
	ld_rectf out;
	if (ui_template_find(k->c, ui_template_choose(b, position, ui_template_detail()), b, ui_items_record(b, position),
	                     cell, UI_USE_TITLE, &out))
	{
		return out;
	}
	return cell;
}

static void rows_arrange_content(ui_items_call* k)
{
	const ld_sizef size = {k->geo.area.width, k->geo.area.height};
	ui_scroller_set(&k->items->scroll, size, size, 0);
	k->items->stale = 0;
	ui_items_range(k);
}

static void rows_reveal(ui_items_call* k, uint64_t key)
{
	if (key == 0 && k->parent_scroll)
	{
		const uint32_t focus = ui_items_find(k->items, k->items->focus);
		(void)ui_items_reveal_position(k, focus == UINT32_MAX ? ui_items_end(&k->geo, false) : focus);
	}
	else
	{
		ui_items_reveal(k, key);
	}
}

static void list_call_at(ui_ctx* c, ui_input_ctx* input, const ui_def* d, ui_list_state* s, ld_rectf area,
                         list_call* lc)
{
	ui_items_call* k = &lc->k;
	const ui_binding* b = &s->items.binding;
	const float row = list_row(c, s, area.width);
	bool uniform = true;
	uint32_t i;
	memset(lc, 0, sizeof *lc);
	k->c = c;
	k->input = input;
	k->d = d;
	k->control = &s->control;
	k->items = &s->items;
	k->kind = UI_LIST;
	k->role = UI_ROLE_LIST_ITEM;
	k->title = list_title;
	k->self = s;
	k->parent_scroll = (d->flags & UI_SCROLL_CONTENT) != 0;
	k->no_bar = k->parent_scroll;
	for (i = 0; b->templates != NULL && i < b->template_count; ++i)
	{
		if (template_row(&b->templates[i], row) != template_row(&b->templates[0], row))
		{
			uniform = false;
		}
	}
	s->row = b->templates != NULL && b->template_count != 0 ? template_row(&b->templates[0], row) : row;
	rows_grid(c, &s->items, area, s->row, &k->geo);
	const bool links = (s->control.flags & UI_LIST_LINKS) != 0;
	if (links)
	{
		k->link_headings = list_visit_link_headings;
	}
	if (!uniform || links)
	{
		lc->lines.binding = b;
		lc->lines.builtin = ui_template_detail();
		lc->lines.row = row;
		lc->lines.heading = k->geo.heading;
		lc->lines.links = links;
		k->geo.mode = UI_ITEMS_FLOW;
		k->geo.line = list_line;
		k->geo.line_ctx = &lc->lines;
		k->geo.walk = 0;
		k->geo.trailing_heading = links && b->section_count != 0 && b->sections[b->section_count - 1].count == 0 &&
		                          (b->order != NULL ? b->order_count : b->count) < UINT32_MAX;
	}
	if (k->parent_scroll)
	{
		k->geo.offset = (ld_pointf){0};
	}
	else if (s->split_rail.width > 0.0f)
	{
		k->track_inset = ui_clampf(ui_rail_seam(s->split_rail) - area.y, 0.0f, area.height);
		k->geo.width = ui_maxf(0.0f, area.width - s->split_rail.width);
		k->geo.cell_width = k->geo.width;
	}
	else
	{
		rows_bar(c, &s->items, &k->geo);
	}
}

static void list_call_make(ui_ctx* c, ui_input_ctx* input, const ui_def* d, ui_list_state* s, list_call* lc)
{
	list_call_at(c, input, d, s, s->control.bounds, lc);
}

static void list_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	rows_measure(l, d, state, avail, out);
	if ((d->flags & UI_SCROLL_CONTENT) != 0)
	{
		ui_list_state* s = state;
		list_call lc;
		list_call_at(ui_layout_base(l), NULL, d, s, ui_rectf(0.0f, 0.0f, out->width, 0.0f), &lc);
		const float row = lc.k.geo.mode == UI_ITEMS_FLOW ? lc.lines.row : lc.k.geo.cell_height;
		const float heading = lc.k.geo.heading;
		if (s->items.stale != 0 || s->measured_row != row || s->measured_heading != heading)
		{
			s->content_height = ui_items_extent(&lc.k.geo);
			s->measured_row = row;
			s->measured_heading = heading;
		}
		out->height = s->content_height;
	}
}

static void list_init(ui_ctx* c, const ui_def* d, void* state)
{
	list_call lc;
	list_call_make(c, NULL, d, (ui_list_state*)state, &lc);
	ui_items_init(&lc.k);
}

static void list_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	list_call lc;
	(void)bounds;
	list_call_make(ui_layout_base(l), NULL, d, (ui_list_state*)state, &lc);
	lc.k.layout = l;
	if (lc.k.parent_scroll)
	{
		rows_arrange_content(&lc.k);
		return;
	}
	rows_arrange(&lc.k);
}

typedef struct rows_walk
{
	ui_paint* p;
	ui_items_call* k;
	const ui_template* builtin;
} rows_walk;

static bool paint_heading_spot(ui_paint* p, ui_items_call* k, const ui_items_spot* spot)
{
	uint8_t store[160];
	ld_string_buf text = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	const ld_rectf rect = ui_items_to_view(&k->geo, spot->rect);
	const ui_items_heading h = ui_items_heading_at(k, spot, &text);
	ui_paint_part(p, ui_items_part(UI_ITEMS_PART_HEADING, ((uint64_t)spot->section << 32) | spot->position), rect);
	ui_items_paint_heading(p, k, rect, &h);
	return true;
}

static bool paint_link_heading(void* ctx, const ui_items_spot* spot)
{
	const rows_walk* w = ctx;
	const ui_items_call* k = w->k;
	const ui_section* s = &k->items->binding.sections[spot->section];
	const ld_rectf r = ui_items_to_view(&k->geo, spot->rect);
	ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_HEADING, ((uint64_t)spot->section << 32) | spot->position), r);
	ui_paint_rect(w->p, ui_rectf(r.x, r.y + 3.0f, r.width, 1.0f), k->c->theme->divider);
	if (s->title.len != 0)
	{
		ui_items_paint_line(w->p, ui_rectf(r.x + 4.0f, r.y + 4.0f, ui_maxf(0.0f, r.width - 8.0f), r.height - 4.0f),
		                    UI_FACE_BODY, s->title, k->c->theme->text_muted, UI_JUSTIFY_START);
	}
	return true;
}

static bool list_visit(void* ctx, const ui_items_spot* spot)
{
	rows_walk* w = (rows_walk*)ctx;
	ui_items_call* k = w->k;
	const ui_binding* b = &k->items->binding;
	const ld_rectf rect = ui_items_to_view(&k->geo, spot->rect);
	const uint8_t* record;
	uint64_t key;
	uint8_t state;
	ui_items_look look;
	if (spot->kind == UI_ITEMS_SPOT_HEADING)
	{
		if ((k->control->flags & UI_LIST_LINKS) != 0 && spot->section < b->section_count)
		{
			return list_visit_link_headings(k, spot, paint_link_heading, ctx);
		}
		return paint_heading_spot(w->p, k, spot);
	}
	record = ui_items_record(b, spot->position);
	key = ui_record_key(b, record);
	state = ui_record_state(b, record);
	look = ui_items_look_of(k, state, key);
	ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_RECORD, key), rect);
	paint_record_ground(w->p, k, &look, rect);
	ui_template_paint(w->p, ui_template_choose(b, spot->position, w->builtin), b, record, key, rect,
	                  look.selected ? (uint8_t)(state | UI_ITEM_SELECTED) : state);
	if (k->items->renaming == key)
	{
		ui_items_paint_rename(w->p, k, spot->position, rect);
	}
	return true;
}

/* Paints rows: what shows of them, clipped to their area, then the band and the bar. */
static void rows_paint(ui_paint* p, ui_items_call* k, ui_items_visit_fn* visit, const ui_template* builtin)
{
	rows_walk w;
	const bool clipped = ui_paint_clip_push(p, k->geo.area);
	ui_items_check_base(&k->items->binding);
	w.p = p;
	w.k = k;
	w.builtin = builtin;
	ui_items_visit(&k->geo, ui_items_viewport(k), visit, &w);
	ui_items_paint_band(p, k);
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
	if (!k->parent_scroll)
	{
		ui_paint_part(p, ui_items_part(UI_ITEMS_PART_BAR, 0), k->geo.area);
		ui_scroller_paint(p, &k->items->scroll, ui_items_scroll_bounds(k));
	}
}

static void list_paint(ui_paint* p, const ui_def* d, void* state)
{
	list_call lc;
	list_call_make(ui_paint_base(p), NULL, d, (ui_list_state*)state, &lc);
	rows_paint(p, &lc.k, list_visit, ui_template_detail());
}

/* A press on a section's heading opens or closes it, through the view: the sections are the application's. */
static bool heading_press(ui_items_call* k, const ui_input* in)
{
	ui_items_spot spot;
	if (in->kind != UI_IN_POINTER_DOWN || in->button != UI_POINTER_LEFT || k->items->renaming != 0 ||
	    !ld_rectf_contains(k->geo.area, in->at))
	{
		return false;
	}
	spot = ui_items_hit(&k->geo, ui_items_to_content(&k->geo, in->at));
	if (spot.kind != UI_ITEMS_SPOT_HEADING)
	{
		return false;
	}
	ui_input_focus(k->input);
	if ((k->control->flags & UI_LIST_LINKS) == 0 && k->heading == NULL &&
	    spot.section < k->items->binding.section_count)
	{
		const ui_section* section = &k->items->binding.sections[spot.section];
		if (section->key != 0)
		{
			const bool closed = (section->flags & UI_SECTION_COLLAPSED) != 0;
			(void)ui_emit(k->input, (uint16_t)(closed ? UI_EV_EXPAND : UI_EV_COLLAPSE), section->key);
		}
	}
	return true;
}

static bool list_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	list_call lc;
	list_call_make(ui_input_base(ic), ic, d, (ui_list_state*)state, &lc);
	if (heading_press(&lc.k, in))
	{
		return true;
	}
	return ui_items_input(&lc.k, in);
}

static bool list_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	list_call lc;
	list_call_make(ui_input_base(ic), ic, d, (ui_list_state*)state, &lc);
	return ui_items_command(&lc.k, command, run);
}

static bool list_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	list_call lc;
	list_call_make(c, NULL, d, (ui_list_state*)state, &lc);
	return ui_items_tick(&lc.k, now);
}

static dd_status list_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	(void)d;
	return ui_items_bind(c, &((ui_list_state*)state)->items, false, bound);
}

/* Every record changed: the keys indexed again, the selection counted again. */
static void items_changed_all(ui_items* it)
{
	ui_items_forget(it);
	ui_items_sync_selection(it);
}

static void rows_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	(void)d;
	if (key == 0)
	{
		items_changed_all(&((ui_list_state*)state)->items);
	}
	ui_ctx_dirty(c);
}

static void list_selection(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	ui_items_sync_selection(&((ui_list_state*)state)->items);
	ui_ctx_dirty(c);
}

static void list_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)c;
	(void)d;
	ui_items_close(&((ui_list_state*)state)->items);
}

static void list_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	list_call lc;
	list_call_make(c, NULL, d, (ui_list_state*)state, &lc);
	rows_reveal(&lc.k, key);
}

static void list_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	list_call lc;
	list_call_make(ui_snapshot_base(sc), NULL, d, (ui_list_state*)state, &lc);
	ui_items_snapshot(&lc.k, sc, node);
}

static dd_status list_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	list_call lc;
	list_call_make(ui_input_base(ic), ic, d, (ui_list_state*)state, &lc);
	return ui_items_act(&lc.k, action);
}

const ui_kind_ops* ui_ops_list(void)
{
	static const ui_kind_ops ops = {
		.kind = UI_LIST,
		.state_size = sizeof(ui_list_state),
		.state_align = _Alignof(ui_list_state),
		.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_WHEEL | UI_KIND_BINDS | UI_KIND_TEXT_INPUT,
		.role = UI_ROLE_LIST,
		.check = rows_check,
		.init = list_init,
		.update = rows_update,
		.measure = list_measure,
		.arrange = list_arrange,
		.paint = list_paint,
		.input = list_input,
		.command = list_command,
		.tick = list_tick,
		.bind = list_bind,
		.changed = rows_changed,
		.selection = list_selection,
		.close = list_close,
		.reveal = list_reveal,
		.snapshot = list_snapshot,
		.act = list_act,
	};
	return &ops;
}

/* ---- Trees ---------------------------------------------------------------------------------------------------- */

/* What a tree's walk reads of its binding: a UI_TREE's, and a UI_TABLE's whose records have parents or depths. A
   record shows where every record above it is open: climbed by its parents, or - by depth alone - walked past while a
   closed record's descendants follow it. */
typedef struct tree_lines
{
	const ui_binding* binding;
	const ui_field* parent;   /* each record's parent's index: what a record's ancestors are found by */
	const ui_field* depth;    /* each record's depth, records in depth-first order: what they are found by else */
	const ui_field* children; /* whether a record opens, though its children may not be bound */
	ui_ctx* ctx;
	const ui_field* value;
	const ui_field* lines;
	const ui_field* picture;
	float width;
	float row;
} tree_lines;

static void tree_lines_make(const ui_binding* b, float row, tree_lines* L)
{
	*L = (tree_lines){.binding = b};
	L->parent = ui_binding_field(b, UI_USE_PARENT, 0);
	L->depth = ui_binding_field(b, UI_USE_DEPTH, 0);
	L->children = ui_binding_field(b, UI_USE_HAS_CHILDREN, 0);
	L->row = row;
}

/* Whether a binding's records are a tree's: they have parents or depths. */
static bool tree_bound(const tree_lines* L)
{
	return L->parent != NULL || L->depth != NULL;
}

static float tree_value_width(const tree_lines* L)
{
	return ui_maxf(1.0f, L->width * 0.55f - (float)L->ctx->theme->metrics.pad_x);
}

static uint32_t tree_detail_lines(const tree_lines* L, const uint8_t* record)
{
	return L->lines != NULL && L->lines->type == UI_TYPE_U32 ? (uint32_t)ui_field_u64(L->lines, record) : 0;
}

static bool tree_picture(const tree_lines* L, const uint8_t* record)
{
	return L->picture != NULL && L->picture->type == UI_TYPE_WH32 && ui_field_u64(L->picture, record) != 0;
}

static dd_string tree_value(const tree_lines* L, const uint8_t* record)
{
	return txt_str_trim(ui_field_string(L->ctx, L->binding, L->value, record));
}

static float tree_detail_height(const tree_lines* L, const uint8_t* record)
{
	const uint32_t count = tree_detail_lines(L, record);
	if (count != 0)
	{
		return (float)count * ui_text_line_height(L->ctx, UI_FACE_CODE);
	}
	if (tree_picture(L, record))
	{
		return 180.0f;
	}
	const dd_string value = tree_value(L, record);
	return value.len != 0 ? ui_text_size(L->ctx, UI_FACE_BODY, value, tree_value_width(L), true).height : 0.0f;
}

/* The line of the record at position. walk holds the depth below which records hide, UINT32_MAX for none. */
static void tree_line_of(const tree_lines* L, uint32_t position, uint32_t* walk, ui_items_line* out)
{
	const ui_binding* b = L->binding;
	const uint8_t* record = ui_items_record(b, position);
	uint32_t depth = 0;
	bool shows = true;
	out->heading = 0.0f;
	out->group = UINT32_MAX;
	if (L->parent != NULL)
	{
		uint64_t up = ui_field_u64(L->parent, record);
		uint32_t steps = 0;
		while (up < (uint64_t)b->count)
		{
			const uint8_t* r;
			if (steps >= TREE_DEEPEST)
			{
				shows = false;
				break;
			}
			r = ui_binding_at(b, (uint32_t)up);
			if ((ui_record_state(b, r) & UI_ITEM_EXPANDED) == 0)
			{
				shows = false;
			}
			up = ui_field_u64(L->parent, r);
			steps += 1;
		}
		depth = steps;
		if (L->depth != NULL)
		{
			const uint64_t d = ui_field_u64(L->depth, record);
			depth = d < TREE_DEEPEST ? (uint32_t)d : (uint32_t)TREE_DEEPEST;
		}
	}
	else if (L->depth != NULL)
	{
		const uint64_t d = ui_field_u64(L->depth, record);
		depth = d < TREE_DEEPEST ? (uint32_t)d : (uint32_t)TREE_DEEPEST;
		if (*walk != UINT32_MAX && depth > *walk)
		{
			shows = false;
		}
		else
		{
			*walk = (ui_record_state(b, record) & UI_ITEM_EXPANDED) == 0 ? depth : UINT32_MAX;
		}
	}
	out->height = shows ? L->row : 0.0f;
	if (shows && L->value != NULL && (ui_record_state(b, record) & UI_ITEM_EXPANDED) != 0)
	{
		out->height = ui_maxf(L->row, tree_detail_height(L, record) + 4.0f);
	}
	out->depth = depth;
}

static void tree_line(void* ctx, uint32_t position, uint32_t* walk, ui_items_line* out)
{
	tree_line_of((const tree_lines*)ctx, position, walk, out);
}

static uint64_t metrics_mix(uint64_t h, uint64_t v)
{
	return (h ^ v) * 0x100000001B3ull;
}

static uint64_t metrics_float(uint64_t h, float f)
{
	uint32_t bits;
	memcpy(&bits, &f, sizeof bits);
	return metrics_mix(h, bits);
}

/* What a tree's lines are measured by besides their records: the row, and where values open, the width they wrap at
   and the faces they are set in. Never 0. */
static void tree_metrics(ui_ctx* c, const tree_lines* L, ui_items_geo* g)
{
	uint64_t h = 0xCBF29CE484222325ull;
	h = metrics_mix(h, (uint64_t)(uintptr_t)c->theme);
	h = metrics_float(h, L->row);
	if (L->value != NULL)
	{
		h = metrics_float(h, L->width);
		h = metrics_mix(h, ui_font(c, UI_FACE_BODY));
		h = metrics_mix(h, ui_font(c, UI_FACE_CODE));
		h = metrics_mix(h, (uint64_t)(uintptr_t)L->value);
		h = metrics_mix(h, (uint64_t)(uintptr_t)L->lines);
		h = metrics_mix(h, (uint64_t)(uintptr_t)L->picture);
	}
	g->metrics = h | 1u;
	g->forward = L->parent == NULL;
}

static uint32_t tree_depth(const tree_lines* L, uint32_t position)
{
	ui_items_line line;
	uint32_t walk = UINT32_MAX;
	tree_line_of(L, position, &walk, &line);
	return line.depth;
}

/* Whether the record at position opens: its has-children field says so, its children were bound, or the record after
   it is its child. */
static bool tree_opens(const tree_lines* L, uint32_t position)
{
	const ui_binding* b = L->binding;
	const uint8_t* record = ui_items_record(b, position);
	if (L->value != NULL)
	{
		if (tree_picture(L, record) || tree_detail_lines(L, record) != 0)
		{
			return true;
		}
		/* Compare the same glyphs, not the nominal font height: fallback fonts can be taller. */
		const dd_string value = tree_value(L, record);
		if (value.len != 0 && (memchr(value.p, '\n', value.len) != NULL || memchr(value.p, '\r', value.len) != NULL))
		{
			return true;
		}
		const float height = tree_detail_height(L, record);
		if (height + 4.0f > L->row && height > ui_text_size(L->ctx, UI_FACE_BODY, value, INFINITY, false).height)
		{
			return true;
		}
	}
	if (L->children != NULL)
	{
		return ui_field_u64(L->children, record) != 0;
	}
	if ((ui_record_state(b, record) & UI_ITEM_LOADED) != 0)
	{
		return true;
	}
	if (position + 1 < ui_binding_count(b))
	{
		const uint8_t* next = ui_items_record(b, position + 1);
		if (L->depth != NULL)
		{
			return ui_field_u64(L->depth, next) > ui_field_u64(L->depth, record);
		}
		if (L->parent != NULL)
		{
			return ui_field_u64(L->parent, next) == (uint64_t)ui_binding_record(b, position);
		}
	}
	return false;
}

/* A row's chevron, where depth puts it within the row's rect (view dips). */
static ld_rectf tree_chevron(const ui_ctx* c, ld_rectf row, uint32_t depth)
{
	const float side = (float)c->theme->metrics.icon;
	const float x = row.x + (float)c->theme->metrics.pad_x * 0.5f + (float)depth * (float)c->theme->metrics.indent;
	return ui_rectf(x, row.y + (ui_minf(row.height, (float)c->theme->metrics.row) - side) * 0.5f, side, side);
}

/* What of a row the record's content takes: past the indent and the chevron. */
static ld_rectf tree_content(const ui_ctx* c, ld_rectf row, uint32_t depth)
{
	const ld_rectf chevron = tree_chevron(c, row, depth);
	const float x = chevron.x + chevron.width + (float)c->theme->metrics.gap;
	return ui_rectf(x, row.y, ui_maxf(0.0f, row.x + row.width - x), row.height);
}

/* What a record that opens adds to its entry in the snapshot: that it opens, whether it is open, and what an agent
   may do to it. */
static void tree_entry_of(const ui_items_call* k, const tree_lines* L, uint32_t position, ui_snapshot_entry* e)
{
	if (tree_opens(L, position))
	{
		const bool open = (ui_items_state(&k->items->binding, position) & UI_ITEM_EXPANDED) != 0;
		e->state |= open ? (uint64_t)(UI_STATE_EXPANDABLE | UI_STATE_EXPANDED) : (uint64_t)UI_STATE_EXPANDABLE;
		e->actions |= open ? (uint64_t)UI_CAN_COLLAPSE : (uint64_t)UI_CAN_EXPAND;
	}
}

/* Opens or closes the record at position: its bit, the walks begun again, the view told. A cursor that the closing
   hides comes to the record closed. */
static void tree_toggle(ui_items_call* k, uint32_t position, bool open)
{
	ui_items* it = k->items;
	const ui_binding* b = &it->binding;
	uint8_t* record = ui_items_record(b, position);
	const uint64_t key = ui_record_key(b, record);
	const uint8_t was = ui_record_state(b, record);
	if (((was & UI_ITEM_EXPANDED) != 0) == open || ui_binding_field(b, UI_USE_STATE, 0) == NULL)
	{
		return;
	}
	ui_record_set_state(b, record, open ? (uint8_t)(was | UI_ITEM_EXPANDED) : (uint8_t)(was & ~UI_ITEM_EXPANDED));
	(void)ui_items_changed(&k->geo, key);
	ui_ctx_relayout(k->c);
	ui_ctx_dirty(k->c);
	if (!open && it->focus != 0 && it->focus != key)
	{
		const uint32_t f = ui_items_find(it, it->focus);
		ld_rectf r;
		if (f != UINT32_MAX && !ui_items_rect(&k->geo, f, &r))
		{
			ui_items_click(k, position, 0);
		}
	}
	if (k->input != NULL)
	{
		(void)ui_emit(k->input, (uint16_t)(open ? UI_EV_EXPAND : UI_EV_COLLAPSE), key);
	}
}

/* The position of a record's parent; UINT32_MAX for a root. */
static uint32_t tree_parent(const tree_lines* L, uint32_t position)
{
	const ui_binding* b = L->binding;
	const uint8_t* record = ui_items_record(b, position);
	uint32_t p;
	if (L->parent != NULL)
	{
		const uint64_t up = ui_field_u64(L->parent, record);
		if (up >= (uint64_t)b->count)
		{
			return UINT32_MAX;
		}
		for (p = position; p > 0; --p)
		{
			if ((uint64_t)ui_binding_record(b, p - 1) == up)
			{
				return p - 1;
			}
		}
		return UINT32_MAX;
	}
	if (L->depth != NULL)
	{
		const uint64_t depth = ui_field_u64(L->depth, record);
		for (p = position; p > 0 && depth > 0; --p)
		{
			if (ui_field_u64(L->depth, ui_items_record(b, p - 1)) < depth)
			{
				return p - 1;
			}
		}
	}
	return UINT32_MAX;
}

/* Marks the records whose children are bound: those some record names as its parent, or followed by a deeper one. */
static void tree_loaded(const tree_lines* L)
{
	const ui_binding* b = L->binding;
	const uint32_t n = ui_binding_count(b);
	uint32_t i;
	if (b->records == NULL || ui_binding_field(b, UI_USE_STATE, 0) == NULL)
	{
		return;
	}
	for (i = 0; i < b->count; ++i)
	{
		uint8_t* r = ui_binding_at(b, i);
		const uint8_t st = ui_record_state(b, r);
		if ((st & UI_ITEM_LOADED) != 0)
		{
			ui_record_set_state(b, r, (uint8_t)(st & ~UI_ITEM_LOADED));
		}
	}
	if (L->parent != NULL)
	{
		for (i = 0; i < b->count; ++i)
		{
			const uint64_t up = ui_field_u64(L->parent, ui_binding_at(b, i));
			if (up < (uint64_t)b->count)
			{
				uint8_t* r = ui_binding_at(b, (uint32_t)up);
				const uint8_t st = ui_record_state(b, r);
				if ((st & UI_ITEM_LOADED) == 0)
				{
					ui_record_set_state(b, r, (uint8_t)(st | UI_ITEM_LOADED));
				}
			}
		}
		return;
	}
	for (i = 0; L->depth != NULL && i + 1 < n; ++i)
	{
		uint8_t* r = ui_items_record(b, i);
		if (ui_field_u64(L->depth, ui_items_record(b, i + 1)) > ui_field_u64(L->depth, r))
		{
			const uint8_t st = ui_record_state(b, r);
			if ((st & UI_ITEM_LOADED) == 0)
			{
				ui_record_set_state(b, r, (uint8_t)(st | UI_ITEM_LOADED));
			}
		}
	}
}

/* Binds a tree's records - which must have the state byte they open by - and marks those whose children came with
   them. Records that are not a tree's bind as they are. */
static dd_status tree_bind_items(ui_ctx* c, ui_items* items, const ui_bound* bound)
{
	dd_status status;
	if (bound->kind == UI_BOUND_RECORDS)
	{
		const ui_binding* b = &bound->as.records;
		if ((ui_binding_field(b, UI_USE_PARENT, 0) != NULL || ui_binding_field(b, UI_USE_DEPTH, 0) != NULL) &&
		    ui_binding_field(b, UI_USE_STATE, 0) == NULL)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	status = ui_items_bind(c, items, false, bound);
	if (status == DD_OK && bound->kind == UI_BOUND_RECORDS)
	{
		tree_lines L;
		tree_lines_make(&items->binding, 0.0f, &L);
		tree_loaded(&L);
	}
	return status;
}

/* Right opens, or goes to the first child; Left closes, or goes to the parent; + and - open and close. */
static bool tree_keys(ui_items_call* k, const tree_lines* L, const ui_input* in)
{
	ui_items* it = k->items;
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	const uint32_t p = ui_items_find(it, it->focus);
	bool open;
	if (it->renaming != 0 || p == UINT32_MAX || (mods & (UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_META)) != 0)
	{
		return false;
	}
	open = (ui_items_state(&it->binding, p) & UI_ITEM_EXPANDED) != 0;
	switch (in->key)
	{
	case UI_KEY_RIGHT:
		if (!tree_opens(L, p))
		{
			return true;
		}
		if (!open)
		{
			tree_toggle(k, p, true);
			return true;
		}
		ui_items_click(k, ui_items_step(&k->geo, p, 0, 1), mods);
		return true;
	case UI_KEY_LEFT:
		if (open && tree_opens(L, p))
		{
			tree_toggle(k, p, false);
			return true;
		}
		{
			const uint32_t up = tree_parent(L, p);
			if (up != UINT32_MAX)
			{
				ui_items_click(k, up, mods);
			}
		}
		return true;
	case UI_KEY_ADD:
		if (tree_opens(L, p))
		{
			tree_toggle(k, p, true);
		}
		return true;
	case UI_KEY_SUBTRACT: tree_toggle(k, p, false); return true;
	default: return false;
	}
}

/* A left press on the chevron of a record that opens - a chevron within limit of its row's left, in dips - opens or
   closes the record. */
static bool tree_press(ui_items_call* k, const tree_lines* L, const ui_input* in, float limit)
{
	ui_items_spot spot;
	ld_rectf row;
	ld_rectf chevron;
	if (in->kind != UI_IN_POINTER_DOWN || in->button != UI_POINTER_LEFT || k->items->renaming != 0 ||
	    !ld_rectf_contains(k->geo.area, in->at))
	{
		return false;
	}
	spot = ui_items_hit(&k->geo, ui_items_to_content(&k->geo, in->at));
	if (spot.kind != UI_ITEMS_SPOT_RECORD || !tree_opens(L, spot.position))
	{
		return false;
	}
	row = ui_items_to_view(&k->geo, spot.rect);
	chevron = tree_chevron(k->c, row, spot.depth);
	if (chevron.x + chevron.width > row.x + limit || !ld_rectf_contains(chevron, in->at))
	{
		return false;
	}
	ui_input_focus(k->input);
	tree_toggle(k, spot.position, (ui_items_state(&k->items->binding, spot.position) & UI_ITEM_EXPANDED) == 0);
	return true;
}

/* An agent's opening or closing of the record of the action's key: whether the action was one, its status in *out. */
static bool tree_do(ui_items_call* k, const tree_lines* L, const ui_action* action, dd_status* out)
{
	uint32_t p;
	if ((action->kind != UI_DO_EXPAND && action->kind != UI_DO_COLLAPSE) || action->key == 0)
	{
		return false;
	}
	p = ui_items_find(k->items, action->key);
	if (p == UINT32_MAX)
	{
		return false;
	}
	if (!tree_opens(L, p))
	{
		*out = DD_UNSUPPORTED;
		return true;
	}
	tree_toggle(k, p, action->kind == UI_DO_EXPAND);
	*out = DD_OK;
	return true;
}

/* ---- UI_TABLE ------------------------------------------------------------------------------------------------- */

/* A column as laid out: the title's, then each UI_USE_COLUMN field's that is not hidden. */
typedef struct table_column
{
	const ui_field* field;
	uint32_t field_index; /* its index in the binding's table */
	uint32_t slot;        /* its index among the UI_USE_COLUMN fields; UINT32_MAX for the title's */
	bool sized;           /* the user sized it: it takes none of the room left */
	float x;              /* where it starts, in the content's dips */
	float width;
} table_column;

/* A table whose records have parents or depths is a tree's: its rows a flow of what is open, without its sections'
   headings, its first column indented by each record's depth after a chevron where the record opens. */
typedef struct table_call
{
	ui_items_call k;
	ui_table_state* state;
	table_column columns[TABLE_SLOTS];
	uint32_t column_count;
	ld_rectf header; /* the headings' row, in the view's dips */
	tree_lines lines;
	bool tree;
} table_call;

static dd_string field_label(ui_ctx* c, const ui_field* f)
{
	return f->label != 0 ? ui_ctx_string(c, f->label) : f->text;
}

/* The columns at a width: each its width - the user's, its field's, or 100 - and the title the room left, but no
   narrower than three of the narrowest. The content's width, which is wider than width where they do not fit. */
static const ui_table_column* table_column_find(const ui_table_state* s, uint32_t field_at)
{
	uint32_t i;
	for (i = 0; i < UI_TABLE_COLUMNS; ++i)
	{
		if (s->columns[i].field == field_at + 1u)
		{
			return &s->columns[i];
		}
	}
	return NULL;
}

ui_table_column* ui_table_column_of(ui_table_state* s, uint32_t field_at)
{
	ui_table_column* spare = NULL;
	uint32_t i;
	LD_CHECK(s != NULL);
	for (i = 0; i < UI_TABLE_COLUMNS; ++i)
	{
		ui_table_column* e = &s->columns[i];
		if (e->field == field_at + 1u)
		{
			return e;
		}
		if (spare == NULL && (e->field == 0 || (e->width <= 0.0f && e->flags == 0)))
		{
			spare = e;
		}
	}
	if (spare != NULL)
	{
		memset(spare, 0, sizeof *spare);
		spare->field = field_at + 1u;
	}
	return spare;
}

static float table_columns(ui_ctx* c, const ui_table_state* s, float width, table_call* tc)
{
	const ui_binding* b = &s->items.binding;
	const float least = (float)c->theme->metrics.column_min;
	const ui_field* title = ui_binding_field(b, UI_USE_TITLE, 0);
	uint32_t slot = 0;
	uint32_t i;
	uint32_t n = 0;
	float fixed = 0.0f;
	float x = 0.0f;
	if (title != NULL)
	{
		tc->columns[0].field = title;
		tc->columns[0].field_index = ui_binding_field_index(b, title);
		tc->columns[0].slot = UINT32_MAX;
		tc->columns[0].sized = false;
		tc->columns[0].width = 0.0f;
		n = 1;
	}
	for (i = 0; i < b->field_count && n < TABLE_SLOTS; ++i)
	{
		const ui_field* f = &b->fields[i];
		const ui_table_column* user;
		if (f->use != UI_USE_COLUMN)
		{
			continue;
		}
		user = table_column_find(s, f->at);
		if ((f->flags & UI_FIELD_HIDDEN) == 0 && (user == NULL || (user->flags & UI_TABLE_COLUMN_HIDDEN) == 0))
		{
			float w = f->width > 0 ? (float)f->width : 100.0f;
			const bool sized = user != NULL && user->width > 0.0f;
			if (sized)
			{
				w = user->width;
			}
			tc->columns[n].field = f;
			tc->columns[n].field_index = i;
			tc->columns[n].slot = slot;
			tc->columns[n].sized = sized;
			tc->columns[n].width = ui_maxf(least, w);
			fixed += tc->columns[n].width;
			n += 1;
		}
		slot += 1;
	}
	if (title != NULL)
	{
		tc->columns[0].width = ui_maxf(least * 3.0f, width - fixed);
	}
	else if (n > 0 && fixed < width)
	{
		float flex = 0.0f;
		for (i = 0; i < n; ++i)
		{
			if (!tc->columns[i].sized)
			{
				flex += tc->columns[i].width;
			}
		}
		if (flex > 0.0f)
		{
			const float extra = width - fixed;
			for (i = 0; i < n; ++i)
			{
				if (!tc->columns[i].sized)
				{
					tc->columns[i].width += extra * (tc->columns[i].width / flex);
				}
			}
		}
	}
	for (i = 0; i < n; ++i)
	{
		tc->columns[i].x = x;
		x += tc->columns[i].width;
	}
	tc->column_count = n;
	return ui_maxf(width, x);
}

/* How far a tree's record at depth pushes the first column's content: past its indent and its chevron. */
static float table_indent(const table_call* tc, uint32_t depth)
{
	if (!tc->tree)
	{
		return 0.0f;
	}
	return ui_maxf(0.0f, tree_content(tc->k.c, ui_rectf(0.0f, 0.0f, 0.0f, 0.0f), depth).x -
	                         (float)tc->k.c->theme->metrics.pad_x);
}

/* Where a row's title lies: the title's column, after a tree's indent and chevron, and its icon. */
static ld_rectf table_title(const ui_items_call* k, uint32_t position, ld_rectf cell)
{
	const table_call* tc = (const table_call*)k->self;
	const ui_metrics* m = &k->c->theme->metrics;
	const float pad = (float)m->pad_x;
	const float icon = ui_binding_field(&k->items->binding, UI_USE_ICON, 0) != NULL ? (float)m->icon + (float)m->gap
	                                                                                : 0.0f;
	const float indent = tc->tree ? table_indent(tc, tree_depth(&tc->lines, position)) : 0.0f;
	const float width = tc->column_count != 0 && tc->columns[0].slot == UINT32_MAX ? tc->columns[0].width : cell.width;
	return ui_rectf(cell.x + pad + indent + icon, cell.y, ui_maxf(0.0f, width - 2.0f * pad - indent - icon),
	                cell.height);
}

/* Lays the columns out at the area's width, less the bar's room where the rows' extent overflows the area. */
static void table_shape(table_call* tc, float extent)
{
	ui_items_call* k = &tc->k;
	float width = k->geo.area.width;
	if ((k->d->flags & UI_SCROLL_SPLIT_RAIL) == 0 && extent > k->geo.area.height && width > bar_room(k->c))
	{
		width -= bar_room(k->c);
	}
	k->geo.width = table_columns(k->c, tc->state, width, tc);
	k->geo.cell_width = k->geo.width;
}

static void table_call_make(ui_ctx* c, ui_input_ctx* input, const ui_def* d, ui_table_state* s, table_call* tc)
{
	ui_items_call* k = &tc->k;
	const ld_rectf bounds = s->control.bounds;
	const float header = ui_minf((float)c->theme->metrics.header, bounds.height);
	const bool shared = (d->flags & UI_SCROLL_SPLIT_RAIL) != 0;
	const float width = shared ? ui_maxf(0.0f, bounds.width - bar_room(c)) : bounds.width;
	const ld_rectf area = ui_rectf(bounds.x, bounds.y + header, width, ui_maxf(0.0f, bounds.height - header));
	memset(tc, 0, sizeof *tc);
	if (shared)
	{
		k->track_inset = ui_clampf(ui_rail_seam(bounds) - area.y, 0.0f, area.height);
	}
	k->c = c;
	k->input = input;
	k->d = d;
	k->control = &s->control;
	k->items = &s->items;
	k->kind = UI_TABLE;
	k->role = UI_ROLE_ROW;
	k->title = table_title;
	k->self = tc;
	tc->state = s;
	tc->header = ui_rectf(bounds.x, bounds.y, width, header);
	tree_lines_make(&s->items.binding, (float)c->theme->metrics.row, &tc->lines);
	tc->tree = tree_bound(&tc->lines);
	rows_grid(c, &s->items, area, tc->lines.row, &k->geo);
	if (tc->tree)
	{
		k->geo.mode = UI_ITEMS_FLOW;
		k->geo.heading = 0.0f;
		k->geo.line = tree_line;
		k->geo.line_ctx = &tc->lines;
		k->geo.walk = UINT32_MAX;
		tree_metrics(c, &tc->lines, &k->geo);
		/* A flow's extent is a walk of every record: as last laid out, unless the records changed since. */
		table_shape(tc, s->items.stale == 0 ? (float)s->items.scroll.content.height : ui_items_extent(&k->geo));
		return;
	}
	table_shape(tc, ui_items_extent(&k->geo));
}

/* The first column whose right edge lies within a grab of x, in the view's dips; UINT32_MAX for none. Only a column of
   a field is sized: the title's takes the room left. */
static uint32_t table_edge(const table_call* tc, float x)
{
	const float left = tc->k.geo.area.x - tc->k.geo.offset.x;
	uint32_t i;
	for (i = 0; i < tc->column_count; ++i)
	{
		const float edge = left + tc->columns[i].x + tc->columns[i].width;
		if (tc->columns[i].slot != UINT32_MAX && x >= edge - (float)EDGE_GRAB && x <= edge + (float)EDGE_GRAB)
		{
			return i;
		}
	}
	return UINT32_MAX;
}

static uint32_t table_column_at(const table_call* tc, float x)
{
	const float left = tc->k.geo.area.x - tc->k.geo.offset.x;
	uint32_t i;
	for (i = 0; i < tc->column_count; ++i)
	{
		if (x >= left + tc->columns[i].x && x < left + tc->columns[i].x + tc->columns[i].width)
		{
			return i;
		}
	}
	return UINT32_MAX;
}

/* A cell's text: its field formatted, the view's answer for a field of UI_TYPE_QUERY. */
static dd_string cell_text(ui_ctx* c, const ui_binding* b, const ui_field* f, const uint8_t* record, uint64_t key,
                           ld_string_buf* room)
{
	switch (f->type)
	{
	case UI_TYPE_REF:
	case UI_TYPE_STRING:
	case UI_TYPE_CHARS:
	case UI_TYPE_TEXT_ID: return ui_field_string(c, b, f, record);
	default: ui_field_format(c, b, f, record, key, room); return ld_string_buf_text(room);
	}
}

/* A row's cell of a column, its content pushed indent dips in: a tree's first column's. */
static void paint_cell(ui_paint* p, ui_items_call* k, const table_column* col, ld_rectf row, const uint8_t* record,
                       uint64_t key, const ui_items_look* look, float indent)
{
	ui_ctx* c = k->c;
	const ui_binding* b = &k->items->binding;
	const ui_field* f = col->field;
	const float pad = (float)c->theme->metrics.pad_x;
	ld_rectf cell = ui_rectf(k->geo.area.x - k->geo.offset.x + col->x + pad + indent, row.y,
	                         ui_maxf(0.0f, col->width - 2.0f * pad - indent), row.height);
	uint8_t store[256];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	ui_color color = col->slot == UINT32_MAX ? look->text : look->muted;
	if (col->slot == UINT32_MAX)
	{
		const ui_field* icon = ui_binding_field(b, UI_USE_ICON, 0);
		if (icon != NULL)
		{
			const float side = (float)c->theme->metrics.icon;
			const uint32_t glyph = (uint32_t)ui_field_u64(icon, record);
			if (glyph != 0)
			{
				ui_paint_icon(p, ui_rectf(cell.x, cell.y + (cell.height - side) * 0.5f, side, side), glyph,
				              UI_FACE_ICONS, look->muted);
			}
			cell.x += side + (float)c->theme->metrics.gap;
			cell.width = ui_maxf(0.0f, cell.width - side - (float)c->theme->metrics.gap);
		}
	}
	if ((f->flags & UI_FIELD_BAR) != 0)
	{
		const float h = ui_minf(cell.height * 0.5f, (float)c->theme->metrics.progress * 2.0f);
		const float share = (float)ui_clampd(ui_field_f64(f, record), 0.0, 1.0);
		const ld_rectf track = ui_rectf(cell.x, cell.y + (cell.height - h) * 0.5f, cell.width, h);
		ui_paint_rect(p, track, k->c->theme->track);
		ui_paint_rect(p, ui_rectf(track.x, track.y, track.width * share, track.height), k->c->theme->fill);
		return;
	}
	if ((f->flags & UI_FIELD_TREND) != 0)
	{
		const ui_field* trend = ui_binding_field(b, UI_USE_TREND, 0);
		if (trend != NULL)
		{
			const double sign = ui_field_f64(trend, record);
			color = sign > 0.0 ? c->theme->chart_up : (sign < 0.0 ? c->theme->chart_down : color);
		}
	}
	ui_items_paint_line(p, cell, UI_FACE_BODY, cell_text(c, b, f, record, key, &room), color,
	                    (f->flags & UI_FIELD_RIGHT) != 0 ? UI_JUSTIFY_END : UI_JUSTIFY_START);
}

typedef struct table_walk
{
	ui_paint* p;
	table_call* tc;
} table_walk;

static bool table_visit(void* ctx, const ui_items_spot* spot)
{
	table_walk* w = (table_walk*)ctx;
	ui_items_call* k = &w->tc->k;
	const ui_binding* b = &k->items->binding;
	const ld_rectf rect = ui_items_to_view(&k->geo, spot->rect);
	const uint8_t* record;
	uint64_t key;
	uint8_t state;
	ui_items_look look;
	uint32_t i;
	if (spot->kind == UI_ITEMS_SPOT_HEADING)
	{
		return paint_heading_spot(w->p, k, spot);
	}
	record = ui_items_record(b, spot->position);
	key = ui_record_key(b, record);
	state = ui_record_state(b, record);
	look = ui_items_look_of(k, state, key);
	ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_RECORD, key), rect);
	paint_record_ground(w->p, k, &look, rect);
	if (w->tc->tree && w->tc->column_count != 0 && tree_opens(&w->tc->lines, spot->position))
	{
		const ld_rectf chevron = tree_chevron(k->c, rect, spot->depth);
		if (chevron.x + chevron.width <= rect.x + w->tc->columns[0].width)
		{
			ui_paint_chevron(w->p, chevron, (state & UI_ITEM_EXPANDED) != 0 ? UI_BOTTOM : UI_RIGHT, look.muted);
		}
	}
	for (i = 0; i < w->tc->column_count; ++i)
	{
		paint_cell(w->p, k, &w->tc->columns[i], rect, record, key, &look,
		           i == 0 ? table_indent(w->tc, spot->depth) : 0.0f);
	}
	if (k->items->renaming == key && w->tc->column_count != 0)
	{
		const table_column* col = &w->tc->columns[0];
		ui_items_paint_rename(w->p, k, spot->position,
		                      ui_rectf(k->geo.area.x - k->geo.offset.x + col->x, rect.y, col->width, rect.height));
	}
	return true;
}

static void table_paint_header(ui_paint* p, table_call* tc)
{
	ui_items_call* k = &tc->k;
	const ui_theme* t = k->c->theme;
	const ui_table_state* s = tc->state;
	const float pad = (float)t->metrics.pad_x;
	const float icon = (float)t->metrics.icon;
	const bool clipped = ui_paint_clip_push(p, tc->header);
	uint32_t i;
	ui_paint_part(p, ui_items_part(UI_ITEMS_PART_HEADER, 0), tc->header);
	ui_paint_rect(p, tc->header, t->header);
	for (i = 0; i < tc->column_count; ++i)
	{
		const table_column* col = &tc->columns[i];
		const float x = k->geo.area.x - k->geo.offset.x + col->x;
		const bool sorted = s->sorted_by == col->field->at + 1u;
		ld_rectf text = ui_rectf(x + pad, tc->header.y, ui_maxf(0.0f, col->width - 2.0f * pad), tc->header.height);
		if (sorted)
		{
			text.width = ui_maxf(0.0f, text.width - icon);
			ui_paint_chevron(p,
			                 ui_rectf(x + col->width - pad - icon, tc->header.y + (tc->header.height - icon) * 0.5f,
			                          icon, icon),
			                 s->descending != 0 ? UI_BOTTOM : UI_TOP, t->header_text);
		}
		ui_items_paint_line(p, text, UI_FACE_BODY, field_label(k->c, col->field), t->header_text,
		                    (col->field->flags & UI_FIELD_RIGHT) != 0 ? UI_JUSTIFY_END : UI_JUSTIFY_START);
		{
			const float h = ui_maxf(0.0f, tc->header.height - 8.0f);
			ui_paint_rect(p, ui_rectf(x + col->width - 1.0f, tc->header.y + 4.0f, 1.0f, h), t->divider);
		}
	}
	ui_paint_rect(p, ui_rectf(tc->header.x, tc->header.y + tc->header.height - 1.0f, tc->header.width, 1.0f),
	              t->divider);
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
}

static void table_paint(ui_paint* p, const ui_def* d, void* state)
{
	table_call tc;
	table_walk w;
	bool clipped;
	table_call_make(ui_paint_base(p), NULL, d, (ui_table_state*)state, &tc);
	ui_items_check_base(&tc.k.items->binding);
	table_paint_header(p, &tc);
	w.p = p;
	w.tc = &tc;
	clipped = ui_paint_clip_push(p, tc.k.geo.area);
	ui_items_visit(&tc.k.geo, ui_rectf(tc.k.geo.offset.x, tc.k.geo.offset.y, tc.k.geo.area.width, tc.k.geo.area.height),
	               table_visit, &w);
	ui_items_paint_band(p, &tc.k);
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
	ui_paint_part(p, ui_items_part(UI_ITEMS_PART_BAR, 0), tc.k.control->bounds);
	ui_scroller_paint(p, &tc.k.items->scroll, ui_items_scroll_bounds(&tc.k));
}

static void table_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_table_state* s = (ui_table_state*)state;
	table_call tc;
	table_call_make(c, NULL, d, s, &tc);
	s->items.scroll.axes = UI_AXIS_X | UI_AXIS_Y;
	ui_items_init(&tc.k);
}

static void table_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	table_call tc;
	(void)bounds;
	table_call_make(ui_layout_base(l), NULL, d, (ui_table_state*)state, &tc);
	tc.k.layout = l;
	if (tc.tree)
	{
		const float extent = ui_items_extent(&tc.k.geo);
		table_shape(&tc, extent);
		rows_settle(&tc.k, extent);
		return;
	}
	rows_arrange(&tc.k);
}

/* The widest of a column's cells that show and its heading, with its padding: what a double click on its edge fits it
   to. */
typedef struct fit_walk
{
	table_call* tc;
	const table_column* col;
	float widest;
} fit_walk;

static bool fit_visit(void* ctx, const ui_items_spot* spot)
{
	fit_walk* w = (fit_walk*)ctx;
	ui_items_call* k = &w->tc->k;
	const ui_binding* b = &k->items->binding;
	uint8_t store[256];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	const uint8_t* record;
	dd_string text;
	if (spot->kind != UI_ITEMS_SPOT_RECORD)
	{
		return true;
	}
	record = ui_items_record(b, spot->position);
	text = cell_text(k->c, b, w->col->field, record, ui_record_key(b, record), &room);
	w->widest = ui_maxf(w->widest, ui_text_size(k->c, UI_FACE_BODY, text, INFINITY, false).width +
	                                   (w->col == &w->tc->columns[0] ? table_indent(w->tc, spot->depth) : 0.0f));
	return true;
}

static void table_fit(table_call* tc, ui_table_state* s, uint32_t column)
{
	ui_items_call* k = &tc->k;
	const table_column* col = &tc->columns[column];
	fit_walk w;
	w.tc = tc;
	w.col = col;
	w.widest = ui_text_size(k->c, UI_FACE_BODY, field_label(k->c, col->field), INFINITY, false).width +
	           (float)k->c->theme->metrics.icon;
	ui_items_visit(&k->geo, ui_rectf(k->geo.offset.x, k->geo.offset.y, k->geo.area.width, k->geo.area.height),
	               fit_visit, &w);
	ui_table_column* user = ui_table_column_of(s, col->field->at);
	if (user != NULL)
	{
		user->width = ui_maxf((float)k->c->theme->metrics.column_min,
		                      ceilf(w.widest + 2.0f * (float)k->c->theme->metrics.pad_x));
	}
}

static void table_sort(ui_input_ctx* ic, ui_table_state* s, const table_column* col)
{
	ui_event e;
	const uint32_t descending = s->sorted_by == col->field->at + 1u && s->descending == 0 ? 1u : 0u;
	s->sorted_by = col->field->at + 1u;
	s->descending = (uint8_t)descending;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_SORT;
	e.in.sort.field = col->field_index;
	e.in.sort.descending = descending;
	ui_ctx_dirty(ui_input_base(ic));
	(void)ui_emit_event(ic, &e);
}

static bool table_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_table_state* s = (ui_table_state*)state;
	table_call tc;
	table_call_make(c, ic, d, s, &tc);
	if (s->resizing != 0)
	{
		const uint32_t entry = (uint32_t)s->resizing - 1u;
		if (in->kind == UI_IN_POINTER_MOVE && entry < UI_TABLE_COLUMNS)
		{
			s->columns[entry].width = ui_maxf((float)c->theme->metrics.column_min, in->at.x - s->grab);
			ui_ctx_relayout(c);
			ui_ctx_dirty(c);
			return true;
		}
		if (in->kind == UI_IN_POINTER_UP && in->button != UI_POINTER_LEFT)
		{
			return true;
		}
		if (in->kind == UI_IN_POINTER_UP || in->kind == UI_IN_CAPTURE_LOST)
		{
			s->resizing = 0;
			if (ui_input_captured(ic))
			{
				ui_input_release(ic);
			}
			(void)ui_emit(ic, UI_EV_VIEW, 0);
			return true;
		}
	}
	if (s->items.scroll.dragging == 0 && ld_rectf_contains(tc.header, in->at))
	{
		const uint32_t edge = table_edge(&tc, in->at.x);
		if (in->kind == UI_IN_POINTER_MOVE)
		{
			ui_input_cursor(ic, edge != UINT32_MAX ? UI_CURSOR_SIZE_H : UI_CURSOR_ARROW);
			return true;
		}
		if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
		{
			ui_input_focus(ic);
			if (edge != UINT32_MAX)
			{
				const table_column* col = &tc.columns[edge];
				if (in->clicks >= 2)
				{
					table_fit(&tc, s, edge);
					ui_ctx_relayout(c);
					ui_ctx_dirty(c);
					(void)ui_emit(ic, UI_EV_VIEW, 0);
					return true;
				}
				ui_table_column* user = ui_table_column_of(s, col->field->at);
				if (user != NULL)
				{
					s->resizing = (uint8_t)(user - s->columns + 1);
					s->grab = in->at.x - col->width;
					ui_input_capture(ic);
				}
				return true;
			}
			{
				const uint32_t at = table_column_at(&tc, in->at.x);
				if (at != UINT32_MAX && (tc.columns[at].field->flags & UI_FIELD_SORT) != 0)
				{
					table_sort(ic, s, &tc.columns[at]);
				}
			}
			return true;
		}
	}
	if (tc.tree)
	{
		if (in->kind == UI_IN_KEY_DOWN && tree_keys(&tc.k, &tc.lines, in))
		{
			return true;
		}
		if (tc.column_count != 0 && tree_press(&tc.k, &tc.lines, in, tc.columns[0].width))
		{
			return true;
		}
	}
	if (heading_press(&tc.k, in))
	{
		return true;
	}
	return ui_items_input(&tc.k, in);
}

static bool table_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	table_call tc;
	table_call_make(ui_input_base(ic), ic, d, (ui_table_state*)state, &tc);
	return ui_items_command(&tc.k, command, run);
}

static bool table_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	table_call tc;
	table_call_make(c, NULL, d, (ui_table_state*)state, &tc);
	return ui_items_tick(&tc.k, now);
}

static dd_status table_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	(void)d;
	return tree_bind_items(c, &((ui_table_state*)state)->items, bound);
}

/* A record changed: a tree's line is taken again, and its rows laid out again only where it opened, closed or moved. */
static void table_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_table_state* s = (ui_table_state*)state;
	table_call tc;
	if (key == 0)
	{
		items_changed_all(&s->items);
	}
	table_call_make(c, NULL, d, s, &tc);
	if (tc.tree && ui_items_changed(&tc.k.geo, key))
	{
		ui_ctx_relayout(c);
	}
	ui_ctx_dirty(c);
}

static void table_selection(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	ui_items_sync_selection(&((ui_table_state*)state)->items);
	ui_ctx_dirty(c);
}

static void table_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)c;
	(void)d;
	ui_items_close(&((ui_table_state*)state)->items);
}

static void table_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	table_call tc;
	table_call_make(c, NULL, d, (ui_table_state*)state, &tc);
	ui_items_reveal(&tc.k, key);
}

static void table_entry(const ui_items_call* k, uint32_t position, ui_snapshot_entry* e)
{
	tree_entry_of(k, &((const table_call*)k->self)->lines, position, e);
}

static void table_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	ui_table_state* s = (ui_table_state*)state;
	table_call tc;
	uint32_t i;
	table_call_make(c, NULL, d, s, &tc);
	if (tc.tree)
	{
		tc.k.entry = table_entry;
	}
	for (i = 0; i < tc.column_count; ++i)
	{
		const table_column* col = &tc.columns[i];
		ui_snapshot_entry e;
		memset(&e, 0, sizeof e);
		e.role = UI_ROLE_COLUMN_HEADER;
		e.name = field_label(c, col->field);
		e.value = (double)(col->field_index + 1);
		e.bounds = ui_rectf(tc.k.geo.area.x - tc.k.geo.offset.x + col->x, tc.header.y, col->width, tc.header.height);
		if ((col->field->flags & UI_FIELD_SORT) != 0)
		{
			e.actions = UI_CAN_PRESS;
		}
		if (s->sorted_by == col->field->at + 1u)
		{
			e.state = UI_STATE_SELECTED;
		}
		(void)ui_snapshot_add(sc, &e);
	}
	ui_items_snapshot(&tc.k, sc, node);
}

static dd_status table_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_table_state* s = (ui_table_state*)state;
	table_call tc;
	dd_status status;
	table_call_make(ui_input_base(ic), ic, d, s, &tc);
	if (tc.tree && tree_do(&tc.k, &tc.lines, action, &status))
	{
		return status;
	}
	if (action->kind == UI_DO_PRESS && action->key == 0 && action->number >= 1.0)
	{
		uint32_t i;
		for (i = 0; i < tc.column_count; ++i)
		{
			if ((double)(tc.columns[i].field_index + 1) == action->number)
			{
				if ((tc.columns[i].field->flags & UI_FIELD_SORT) == 0)
				{
					return DD_UNSUPPORTED;
				}
				table_sort(ic, s, &tc.columns[i]);
				return DD_OK;
			}
		}
		return DD_NOT_FOUND;
	}
	return ui_items_act(&tc.k, action);
}

const ui_kind_ops* ui_ops_table(void)
{
	static const ui_kind_ops ops = {
		.kind = UI_TABLE,
		.state_size = sizeof(ui_table_state),
		.state_align = _Alignof(ui_table_state),
		.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_WHEEL | UI_KIND_BINDS | UI_KIND_TEXT_INPUT,
		.role = UI_ROLE_TABLE,
		.check = rows_check,
		.init = table_init,
		.update = rows_update,
		.measure = rows_measure,
		.arrange = table_arrange,
		.paint = table_paint,
		.input = table_input,
		.command = table_command,
		.tick = table_tick,
		.bind = table_bind,
		.changed = table_changed,
		.selection = table_selection,
		.close = table_close,
		.reveal = table_reveal,
		.snapshot = table_snapshot,
		.act = table_act,
	};
	return &ops;
}

/* ---- UI_TREE -------------------------------------------------------------------------------------------------- */

typedef struct tree_call
{
	ui_items_call k;
	tree_lines lines;
	ui_tree_state* state;
} tree_call;

static ld_rectf tree_title(const ui_items_call* k, uint32_t position, ld_rectf cell)
{
	const tree_call* tc = (const tree_call*)k->self;
	const ui_binding* b = &k->items->binding;
	const uint8_t* record = ui_items_record(b, position);
	const ld_rectf content = tree_content(k->c, cell, tree_depth(&tc->lines, position));
	ld_rectf out;
	if (ui_template_find(k->c, ui_template_choose(b, position, ui_template_tree()), b, record, content, UI_USE_TITLE,
	                     &out))
	{
		return out;
	}
	return content;
}

static void tree_call_make(ui_ctx* c, ui_input_ctx* input, const ui_def* d, ui_tree_state* s, tree_call* tc)
{
	ui_items_call* k = &tc->k;
	const ui_binding* b = &s->items.binding;
	memset(tc, 0, sizeof *tc);
	k->c = c;
	k->input = input;
	k->d = d;
	k->control = &s->control;
	k->items = &s->items;
	k->kind = UI_TREE;
	k->role = UI_ROLE_TREE_ITEM;
	k->title = tree_title;
	k->self = tc;
	k->parent_scroll = (d->flags & UI_SCROLL_CONTENT) != 0;
	k->no_bar = k->parent_scroll;
	tc->state = s;
	tree_lines_make(b, (float)c->theme->metrics.row, &tc->lines);
	rows_grid(c, &s->items, s->control.bounds, tc->lines.row, &k->geo);
	k->geo.mode = UI_ITEMS_FLOW;
	k->geo.heading = 0.0f;
	k->geo.line = tree_line;
	k->geo.line_ctx = &tc->lines;
	k->geo.walk = UINT32_MAX;
	if (k->parent_scroll)
	{
		k->geo.offset = (ld_pointf){0};
	}
	else if (s->split_rail.width > 0.0f)
	{
		k->track_inset = ui_clampf(ui_rail_seam(s->split_rail) - k->geo.area.y, 0.0f, k->geo.area.height);
		k->geo.width = ui_maxf(0.0f, k->geo.width - s->split_rail.width);
		k->geo.cell_width = k->geo.width;
	}
	else if (s->items.scroll.content.height > (double)k->geo.area.height && k->geo.width > bar_room(c))
	{
		k->geo.width -= bar_room(c);
		k->geo.cell_width = k->geo.width;
	}
	if ((d->flags & UI_WRAP) != 0)
	{
		tc->lines.ctx = c;
		tc->lines.width = k->geo.width;
		tc->lines.value = ui_binding_field(b, UI_USE_COLUMN, 0);
		tc->lines.lines = ui_binding_field(b, UI_USE_BODY, 0);
		tc->lines.picture = ui_binding_field(b, UI_USE_ASPECT, 0);
	}
	tree_metrics(c, &tc->lines, &k->geo);
}

static void tree_entry(const ui_items_call* k, uint32_t position, ui_snapshot_entry* e)
{
	const tree_lines* L = &((const tree_call*)k->self)->lines;
	tree_entry_of(k, L, position, e);
	if (L->value != NULL)
	{
		e->text = ui_field_string(k->c, L->binding, L->value, ui_items_record(L->binding, position));
	}
}

static void tree_init(ui_ctx* c, const ui_def* d, void* state)
{
	tree_call tc;
	tree_call_make(c, NULL, d, (ui_tree_state*)state, &tc);
	ui_items_init(&tc.k);
}

static void tree_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	rows_measure(l, d, state, avail, out);
	if ((d->flags & UI_SCROLL_CONTENT) != 0)
	{
		tree_call tc;
		tree_call_make(ui_layout_base(l), NULL, d, state, &tc);
		tc.lines.width = avail.width;
		tree_metrics(tc.k.c, &tc.lines, &tc.k.geo);
		out->height = ui_items_extent(&tc.k.geo);
	}
}

static void tree_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	ui_tree_state* s = (ui_tree_state*)state;
	tree_call tc;
	float extent;
	(void)bounds;
	tree_call_make(ui_layout_base(l), NULL, d, s, &tc);
	tc.k.layout = l;
	if (tc.k.parent_scroll)
	{
		rows_arrange_content(&tc.k);
		return;
	}
	extent = ui_items_extent(&tc.k.geo);
	if (s->split_rail.width == 0.0f && extent > tc.k.geo.area.height && tc.k.geo.width == tc.k.geo.area.width &&
	    tc.k.geo.width > bar_room(tc.k.c))
	{
		tc.k.geo.width -= bar_room(tc.k.c);
		tc.k.geo.cell_width = tc.k.geo.width;
		if (tc.lines.value != NULL)
		{
			tc.lines.width = tc.k.geo.width;
			tree_metrics(tc.k.c, &tc.lines, &tc.k.geo);
			extent = ui_items_extent(&tc.k.geo);
		}
	}
	rows_settle(&tc.k, extent);
}

typedef struct tree_walk
{
	ui_paint* p;
	tree_call* tc;
	uint32_t deepest;
} tree_walk;

static void tree_paint_value(tree_walk* w, const uint8_t* record, ld_rectf box, ui_color ink, bool open)
{
	const tree_lines* L = &w->tc->lines;
	ui_ctx* c = L->ctx;
	const uint64_t key = ui_record_key(L->binding, record);
	const uint32_t count = tree_detail_lines(L, record);
	if (open && count != 0)
	{
		const ld_rectf port = ui_ctx_scrollport(c);
		const float line = ui_text_line_height(c, UI_FACE_CODE);
		if (line <= 0.0f)
		{
			return;
		}
		const float first = floorf(ui_maxf(0.0f, port.y - box.y) / line);
		if (first >= (float)count)
		{
			return;
		}
		box.y += first * line;
		box.height = line;
		for (uint32_t i = (uint32_t)first; i < count && box.y < port.y + port.height; ++i)
		{
			dd_string text;
			if (ui_query_text(c, UI_Q_LINE, i, (int64_t)key, &text))
			{
				(void)ui_paint_text(w->p, box, UI_FACE_CODE, text, ink, UI_JUSTIFY_START, false);
			}
			box.y += line;
		}
	}
	else if (open && tree_picture(L, record))
	{
		draw_texture_ref texture;
		ld_size size;
		const ld_size wanted = {(int32_t)ceilf(box.width * c->scale), (int32_t)ceilf(box.height * c->scale)};
		if (ui_query_picture(c, key, wanted, &texture, &size, NULL) == UI_PICTURE_SHOWN)
		{
			ui_paint_image(w->p, texture, ui_fit_rect(size, 0, box, UI_FIT_CONTAIN), (ld_rect){0}, 0.0f, 1.0f,
			               DRAW_SAMPLER_BILINEAR);
		}
	}
	else
	{
		const dd_string value = tree_value(L, record);
		(void)ui_paint_text(w->p, box, UI_FACE_BODY, value, ink, UI_JUSTIFY_START, open);
	}
}

static bool tree_visit(void* ctx, const ui_items_spot* spot)
{
	tree_walk* w = (tree_walk*)ctx;
	ui_items_call* k = &w->tc->k;
	const ui_binding* b = &k->items->binding;
	const ld_rectf rect = ui_items_to_view(&k->geo, spot->rect);
	const uint8_t* record;
	uint64_t key;
	uint8_t state;
	ui_items_look look;
	if (spot->kind != UI_ITEMS_SPOT_RECORD)
	{
		return true;
	}
	record = ui_items_record(b, spot->position);
	key = ui_record_key(b, record);
	state = ui_record_state(b, record);
	look = ui_items_look_of(k, state, key);
	w->deepest = spot->depth > w->deepest ? spot->depth : w->deepest;
	ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_RECORD, key), rect);
	paint_record_ground(w->p, k, &look, rect);
	if (tree_opens(&w->tc->lines, spot->position))
	{
		ui_paint_chevron(w->p, tree_chevron(k->c, rect, spot->depth),
		                 (state & UI_ITEM_EXPANDED) != 0 ? UI_BOTTOM : UI_RIGHT, look.muted);
	}
	ld_rectf title = tree_content(k->c, rect, spot->depth);
	const tree_lines* L = &w->tc->lines;
	if (L->value != NULL && (ui_field_string(k->c, b, L->value, record).len != 0 || tree_picture(L, record) ||
	                         tree_detail_lines(L, record) != 0))
	{
		const ld_rectf box = ui_rectf(rect.x + rect.width * 0.45f, rect.y + 2.0f, tree_value_width(L),
		                              rect.height - 4.0f);
		title.width = ui_maxf(0.0f, box.x - title.x - (float)k->c->theme->metrics.gap);
		title.height = L->row;
		if (ui_paint_clip_push(w->p, box))
		{
			tree_paint_value(w, record, box, look.text, (state & UI_ITEM_EXPANDED) != 0);
			ui_paint_clip_pop(w->p);
		}
	}
	ui_template_paint(w->p, ui_template_choose(b, spot->position, ui_template_tree()), b, record, key, title,
	                  look.selected ? (uint8_t)(state | UI_ITEM_SELECTED) : state);
	if (k->items->renaming == key)
	{
		ui_items_paint_rename(w->p, k, spot->position, rect);
	}
	return true;
}

static void tree_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_tree_state* s = (ui_tree_state*)state;
	tree_call tc;
	tree_walk w;
	bool clipped;
	tree_call_make(ui_paint_base(p), NULL, d, s, &tc);
	ui_items_check_base(&s->items.binding);
	w.p = p;
	w.tc = &tc;
	w.deepest = 0;
	clipped = ui_paint_clip_push(p, tc.k.geo.area);
	ui_items_visit(&tc.k.geo, ui_items_viewport(&tc.k), tree_visit, &w);
	ui_items_paint_band(p, &tc.k);
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
	s->depth = w.deepest;
	if (!tc.k.parent_scroll)
	{
		ui_paint_part(p, ui_items_part(UI_ITEMS_PART_BAR, 0), tc.k.geo.area);
		ui_scroller_paint(p, &s->items.scroll, ui_items_scroll_bounds(&tc.k));
	}
}

static bool tree_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	tree_call tc;
	tree_call_make(ui_input_base(ic), ic, d, (ui_tree_state*)state, &tc);
	if (in->kind == UI_IN_KEY_DOWN && tree_keys(&tc.k, &tc.lines, in))
	{
		return true;
	}
	if (tree_press(&tc.k, &tc.lines, in, INFINITY))
	{
		return true;
	}
	return ui_items_input(&tc.k, in);
}

static bool tree_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	tree_call tc;
	tree_call_make(ui_input_base(ic), ic, d, (ui_tree_state*)state, &tc);
	return ui_items_command(&tc.k, command, run);
}

static bool tree_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	tree_call tc;
	tree_call_make(c, NULL, d, (ui_tree_state*)state, &tc);
	return ui_items_tick(&tc.k, now);
}

static dd_status tree_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	(void)d;
	return tree_bind_items(c, &((ui_tree_state*)state)->items, bound);
}

static void tree_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_tree_state* s = (ui_tree_state*)state;
	tree_call tc;
	if (key == 0)
	{
		items_changed_all(&s->items);
	}
	tree_call_make(c, NULL, d, s, &tc);
	if (ui_items_changed(&tc.k.geo, key))
	{
		ui_ctx_relayout(c);
	}
	ui_ctx_dirty(c);
}

static void tree_selection(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	ui_items_sync_selection(&((ui_tree_state*)state)->items);
	ui_ctx_dirty(c);
}

static void tree_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)c;
	(void)d;
	ui_items_close(&((ui_tree_state*)state)->items);
}

static void tree_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	tree_call tc;
	tree_call_make(c, NULL, d, (ui_tree_state*)state, &tc);
	rows_reveal(&tc.k, key);
}

static void tree_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	tree_call tc;
	tree_call_make(ui_snapshot_base(sc), NULL, d, (ui_tree_state*)state, &tc);
	tc.k.entry = tree_entry;
	ui_items_snapshot(&tc.k, sc, node);
}

static dd_status tree_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	tree_call tc;
	dd_status status;
	tree_call_make(ui_input_base(ic), ic, d, (ui_tree_state*)state, &tc);
	if (tree_do(&tc.k, &tc.lines, action, &status))
	{
		return status;
	}
	return ui_items_act(&tc.k, action);
}

const ui_kind_ops* ui_ops_tree(void)
{
	static const ui_kind_ops ops = {
		.kind = UI_TREE,
		.state_size = sizeof(ui_tree_state),
		.state_align = _Alignof(ui_tree_state),
		.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_WHEEL | UI_KIND_BINDS | UI_KIND_TEXT_INPUT,
		.role = UI_ROLE_TREE,
		.check = rows_check,
		.init = tree_init,
		.update = rows_update,
		.measure = tree_measure,
		.arrange = tree_arrange,
		.paint = tree_paint,
		.input = tree_input,
		.command = tree_command,
		.tick = tree_tick,
		.bind = tree_bind,
		.changed = tree_changed,
		.selection = tree_selection,
		.close = tree_close,
		.reveal = tree_reveal,
		.snapshot = tree_snapshot,
		.act = tree_act,
	};
	return &ops;
}

/* ---- UI_PROPERTIES -------------------------------------------------------------------------------------------- */

typedef struct props_lines
{
	ui_ctx* c;
	const ui_binding* binding;
	const ui_field* group; /* a run of records whose group is the same is a group, under its heading */
	float row;
	float heading;
	uint32_t collapsed; /* the groups closed, a bit each by their order */
} props_lines;

typedef struct props_call
{
	ui_items_call k;
	props_lines lines;
	ui_properties_state* state;
	const ui_field* name;
	const ui_field* value;
	const ui_field* icon;
	const ui_field* link;
	ui_items_row_section inline_section;
	float names; /* the names' column, in dips */
} props_call;

static bool text_type(const ui_field* f)
{
	return f->type == UI_TYPE_REF || f->type == UI_TYPE_STRING || f->type == UI_TYPE_CHARS ||
	       f->type == UI_TYPE_TEXT_ID;
}

/* A field's text: its own where it is text, else formatted into room. */
static dd_string field_text(ui_ctx* c, const ui_binding* b, const ui_field* f, const uint8_t* record,
                            ld_string_buf* room)
{
	if (f == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	if (text_type(f))
	{
		return ui_field_string(c, b, f, record);
	}
	ui_field_format(c, b, f, record, ui_record_key(b, record), room);
	return ld_string_buf_text(room);
}

static bool same_group(const props_lines* L, uint32_t a, uint32_t b)
{
	const ui_field* f = L->group;
	const uint8_t* ra = ui_items_record(L->binding, a);
	const uint8_t* rb = ui_items_record(L->binding, b);
	if (text_type(f))
	{
		return dd_string_eq(ui_field_string(L->c, L->binding, f, ra), ui_field_string(L->c, L->binding, f, rb));
	}
	return ui_field_u64(f, ra) == ui_field_u64(f, rb);
}

static bool group_closed(const props_lines* L, uint32_t group)
{
	return group < 32 && (L->collapsed & (1u << group)) != 0;
}

static bool props_section_closed(const props_lines* L, uint32_t section)
{
	const ui_section* s = &L->binding->sections[section];
	const bool from_section = (s->flags & UI_SECTION_COLLAPSED) != 0;
	if (s->key != 0)
	{
		return from_section;
	}
	return from_section != group_closed(L, section);
}

/* A group begins where the group field changes, or the binding's sections say; walk holds the group the position
   before was in, UINT32_MAX before the first. A group with no title has no heading. */
static void props_line(void* ctx, uint32_t position, uint32_t* walk, ui_items_line* out)
{
	const props_lines* L = (const props_lines*)ctx;
	const ui_binding* b = L->binding;
	uint32_t group = *walk;
	out->heading = 0.0f;
	out->depth = 0;
	out->height = L->row;
	if (b->section_count != 0)
	{
		if (group == UINT32_MAX)
		{
			group = 0;
		}
		while (group + 1 < b->section_count && position >= b->sections[group].first + b->sections[group].count)
		{
			group += 1;
		}
		if (position == b->sections[group].first)
		{
			out->heading = L->heading;
		}
		if (props_section_closed(L, group))
		{
			out->height = 0.0f;
		}
	}
	else if (L->group != NULL)
	{
		if (position == 0 || !same_group(L, position - 1, position))
		{
			const uint8_t* record = ui_items_record(b, position);
			group = group == UINT32_MAX ? 0 : group + 1;
			if (!text_type(L->group) || ui_field_string(L->c, b, L->group, record).len != 0)
			{
				out->heading = L->heading;
			}
		}
		if (group_closed(L, group))
		{
			out->height = 0.0f;
		}
	}
	out->group = group;
	*walk = group;
}

static void props_heading(const ui_items_call* k, const ui_items_spot* spot, ld_string_buf* text, ui_items_heading* out)
{
	const props_call* pc = (const props_call*)k->self;
	const ui_binding* b = &k->items->binding;
	const uint32_t n = ui_binding_count(b);
	memset(out, 0, sizeof *out);
	if (b->section_count != 0 && spot->section < b->section_count)
	{
		const ui_section* s = &b->sections[spot->section];
		out->title = s->title;
		out->key = s->key;
		out->count = s->count;
		out->closable = s->key != 0 || spot->section < 32;
		out->closed = props_section_closed(&pc->lines, spot->section);
		return;
	}
	if (pc->lines.group != NULL && spot->position < n)
	{
		uint32_t end = spot->position + 1;
		out->title = field_text(k->c, b, pc->lines.group, ui_items_record(b, spot->position), text);
		while (end < n && same_group(&pc->lines, spot->position, end))
		{
			end += 1;
		}
		out->count = end - spot->position;
		out->closable = spot->section < 32;
		out->closed = group_closed(&pc->lines, spot->section);
	}
}

/* The names' column: the user's, else as wide as the widest name asks, but no wider than nearly half the rows. */
static float props_names(ui_ctx* c, const props_call* pc, float width)
{
	const ui_properties_state* s = pc->state;
	const ui_binding* b = &s->items.binding;
	const float least = (float)c->theme->metrics.column_min;
	const float pad = (float)c->theme->metrics.pad_x;
	const uint32_t n = ui_binding_count(b);
	float widest = 0.0f;
	uint32_t p;
	if (s->name_width > 0.0f)
	{
		return ui_maxf(least, ui_minf(s->name_width, width - least));
	}
	for (p = 0; pc->name != NULL && b->records != NULL && p < n && p < NAMES_MEASURED; ++p)
	{
		const uint8_t* rec = ui_items_record(b, p);
		if (rec == NULL)
		{
			continue;
		}
		uint8_t store[128];
		ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
		const dd_string name = field_text(c, b, pc->name, rec, &room);
		widest = ui_maxf(widest, ui_text_size(c, UI_FACE_BODY, name, INFINITY, false).width);
	}
	return ui_clampf(ceilf(widest + 3.0f * pad), least, ui_maxf(least, width * 0.45f));
}

static void props_call_init(ui_ctx* c, ui_input_ctx* input, const ui_def* d, ui_properties_state* s, props_call* pc)
{
	ui_items_call* k = &pc->k;
	const ui_binding* b = &s->items.binding;
	memset(pc, 0, sizeof *pc);
	k->c = c;
	k->input = input;
	k->d = d;
	k->control = &s->control;
	k->items = &s->items;
	k->kind = UI_PROPERTIES;
	k->role = UI_ROLE_ROW;
	k->heading = props_heading;
	k->self = pc;
	pc->state = s;
	pc->name = ui_binding_field(b, UI_USE_TITLE, 0);
	pc->value = ui_binding_field(b, UI_USE_BODY, 0);
	if (pc->value == NULL)
	{
		pc->value = ui_binding_field(b, UI_USE_COLUMN, 0);
	}
	pc->lines.c = c;
	pc->lines.binding = b;
	pc->lines.group = ui_binding_field(b, UI_USE_GROUP, 0);
	if (d->style != UI_PROPERTIES_TABLE)
	{
		pc->icon = ui_binding_field(b, UI_USE_ICON, 0);
		pc->lines.row = ceilf(ui_maxf(ui_text_line_height(c, UI_FACE_BODY), (float)c->theme->metrics.icon)) + 4.0f;
		if (d->style == UI_PROPERTIES_INLINE)
		{
			pc->link = ui_binding_field(b, UI_USE_LINK, 0);
		}
	}
	else
	{
		pc->lines.row = (float)c->theme->metrics.row;
	}
	pc->lines.heading = (float)c->theme->metrics.section;
	pc->lines.collapsed = s->collapsed;
	rows_grid(c, &s->items, s->control.bounds, pc->lines.row, &k->geo);
	k->geo.mode = UI_ITEMS_FLOW;
	k->geo.line = props_line;
	k->geo.line_ctx = &pc->lines;
	k->geo.walk = UINT32_MAX;
}

/* The inline style's bullet: a run of records whose U32 group is the same and not 0, or a record alone. */
static uint32_t props_inline_group(const props_call* pc, const uint8_t* record)
{
	const ui_field* group = pc->lines.group;
	return group != NULL && group->type == UI_TYPE_U32 ? (uint32_t)ui_field_u64(group, record) : 0;
}

/* Whether a record leads its bullet, and so carries the bullet's icon. */
static bool props_inline_lead(const props_call* pc, const ui_binding* b, uint32_t position)
{
	if (position == 0)
	{
		return true;
	}
	const uint32_t id = props_inline_group(pc, ui_items_record(b, position));
	return id == 0 || id != props_inline_group(pc, ui_items_record(b, position - 1u));
}

static float props_inline_width(props_call* pc, const uint8_t* record, bool lead)
{
	ui_ctx* c = pc->k.c;
	const float pad = (float)c->theme->metrics.unit;
	const uint32_t icon = pc->icon != NULL ? (uint32_t)ui_field_u64(pc->icon, record) : 0;
	uint8_t store[256];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	dd_string text = field_text(c, pc->k.geo.binding, pc->value, record, &room);
	if (text.len == 0)
	{
		text = field_text(c, pc->k.geo.binding, pc->name, record, &room);
	}
	return 2.0f * pad + (lead && icon != 0 ? (float)c->theme->metrics.icon + pad : 0.0f) +
	       ceilf(ui_text_size(c, UI_FACE_BODY, text, INFINITY, false).width);
}

/* Bullets share a line while they fit, a gap apart; one that does not fit starts the next line, and one longer than a
   line wraps within itself, its later records hanging under the lead's text rather than its icon. */
static void props_inline_arrange(props_call* pc, ui_items_row* rows, ui_items_cell* cells)
{
	ui_items_geo* g = &pc->k.geo;
	const ui_binding* b = g->binding;
	const ui_theme* t = pc->k.c->theme;
	const uint32_t n = ui_binding_count(b);
	const float gap = (float)t->metrics.pad_x;
	uint32_t count = 0;
	float x = 0.0f;
	uint32_t i = 0;
	while (i < n)
	{
		const uint8_t* lead = ui_items_record(b, i);
		const uint32_t id = props_inline_group(pc, lead);
		const bool icon = pc->icon != NULL && ui_field_u64(pc->icon, lead) != 0;
		const float indent = icon ? (float)t->metrics.icon + (float)t->metrics.unit : 0.0f;
		uint32_t end = i + 1u;
		float total = cells[i].width = props_inline_width(pc, lead, true);
		while (id != 0 && end < n && props_inline_group(pc, ui_items_record(b, end)) == id)
		{
			cells[end].width = props_inline_width(pc, ui_items_record(b, end), false);
			total += cells[end].width;
			end += 1u;
		}
		const bool join = count != 0 && x + gap + total <= g->width;
		if (join)
		{
			x += gap;
		}
		for (uint32_t j = i; j < end; ++j)
		{
			const bool open = j == i ? !join : x > indent && x + cells[j].width > g->width;
			if (open)
			{
				rows[count] = (ui_items_row){.first = j,
				                             .section = UINT32_MAX,
				                             .y = (float)count * pc->lines.row,
				                             .height = pc->lines.row};
				count += 1u;
				x = j == i ? 0.0f : indent;
			}
			const float width = ui_minf(cells[j].width, ui_maxf(0.0f, g->width - x));
			cells[j] = (ui_items_cell){x, width, 0.0f};
			rows[count - 1u].count += 1u;
			x += width;
		}
		i = end;
	}
	g->mode = UI_ITEMS_ROWS;
	g->heading = 0.0f;
	g->row_cells = cells;
	g->rows = rows;
	g->row_count = count;
	g->rows_extent = (float)count * pc->lines.row;
	pc->inline_section = (ui_items_row_section){.row_count = count, .bottom = g->rows_extent};
	g->row_sections = &pc->inline_section;
	g->row_section_count = count != 0 ? 1u : 0u;
}

/* The inline style's bullets as they were last arranged, kept in the collection's kind block until the binding, a
   record, the width or the faces change: the rows and cells follow it. */
typedef struct props_inline_kept
{
	uint64_t shape;
	float width;
	uint32_t count;
} props_inline_kept;

static uint64_t props_inline_shape(const props_call* pc, uint32_t n, bool scroll)
{
	ui_ctx* c = pc->k.c;
	const ui_items_geo* g = &pc->k.geo;
	const ui_binding* b = g->binding;
	uint64_t h = 0xCBF29CE484222325ull;
	h = metrics_mix(h, (uint64_t)(uintptr_t)c->theme);
	h = metrics_mix(h, ui_font(c, UI_FACE_BODY));
	h = metrics_float(h, pc->lines.row);
	h = metrics_float(h, g->width);
	h = metrics_float(h, scroll ? g->area.height : -1.0f);
	h = metrics_float(h, bar_room(c));
	h = metrics_mix(h, (uint64_t)(uintptr_t)b->records);
	h = metrics_mix(h, (uint64_t)(uintptr_t)b->order);
	h = metrics_mix(h, ((uint64_t)n << 32) | b->generation);
	h = metrics_mix(h, b->ring_first);
	return h | 1u;
}

/* Where the bullets go: from the kind block where it holds them for this shape, else arranged again - into the block
   where it has one, else into scratch. */
static bool props_inline_layout(props_call* pc, bool scroll)
{
	ui_items_geo* g = &pc->k.geo;
	const ui_binding* b = g->binding;
	dd_arena* scratch = pc->k.c->scratch;
	if (pc->k.d->style != UI_PROPERTIES_INLINE || b->section_count != 0 || scratch == NULL)
	{
		return false;
	}
	const uint32_t n = ui_binding_count(b);
	const uint64_t shape = props_inline_shape(pc, n, scroll);
	const size_t rows_at = (sizeof(props_inline_kept) + _Alignof(ui_items_row) - 1u) / _Alignof(ui_items_row) *
	                       _Alignof(ui_items_row);
	const size_t cells_at = (rows_at + (size_t)n * sizeof(ui_items_row) + _Alignof(ui_items_cell) - 1u) /
	                        _Alignof(ui_items_cell) * _Alignof(ui_items_cell);
	bool fresh = true;
	uint8_t* block = (uint8_t*)ui_items_kind_block(&pc->state->items, cells_at + (size_t)n * sizeof(ui_items_cell),
	                                               &fresh);
	props_inline_kept* kept = (props_inline_kept*)block;
	ui_items_row* rows;
	ui_items_cell* cells;
	if (block != NULL)
	{
		rows = (ui_items_row*)(block + rows_at);
		cells = (ui_items_cell*)(block + cells_at);
		if (!fresh && kept->shape == shape)
		{
			g->width = kept->width;
			g->mode = UI_ITEMS_ROWS;
			g->heading = 0.0f;
			g->row_cells = cells;
			g->rows = rows;
			g->row_count = kept->count;
			g->rows_extent = (float)kept->count * pc->lines.row;
			pc->inline_section = (ui_items_row_section){.row_count = kept->count, .bottom = g->rows_extent};
			g->row_sections = &pc->inline_section;
			g->row_section_count = kept->count != 0 ? 1u : 0u;
			return true;
		}
	}
	else
	{
		rows = dd_arena_array(scratch, n, sizeof *rows, _Alignof(ui_items_row));
		cells = dd_arena_array(scratch, n, sizeof *cells, _Alignof(ui_items_cell));
		if (n != 0 && (rows == NULL || cells == NULL))
		{
			return false;
		}
	}
	props_inline_arrange(pc, rows, cells);
	if (scroll && g->rows_extent > g->area.height && g->width > bar_room(pc->k.c))
	{
		g->width -= bar_room(pc->k.c);
		props_inline_arrange(pc, rows, cells);
	}
	if (kept != NULL)
	{
		kept->shape = shape;
		kept->width = g->width;
		kept->count = g->row_count;
	}
	return true;
}

static void props_call_make(ui_ctx* c, ui_input_ctx* input, const ui_def* d, ui_properties_state* s, props_call* pc)
{
	props_call_init(c, input, d, s, pc);
	if (!props_inline_layout(pc, true))
	{
		rows_bar(c, &s->items, &pc->k.geo);
	}
	if (d->style == UI_PROPERTIES_TABLE)
	{
		pc->names = props_names(c, pc, pc->k.geo.width);
	}
}

static void props_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	rows_measure(l, d, state, avail, out);
	if (d->style != UI_PROPERTIES_TABLE)
	{
		props_call pc;
		props_call_init(ui_layout_base(l), NULL, d, (ui_properties_state*)state, &pc);
		pc.k.geo.items = NULL;
		pc.k.geo.width = out->width;
		(void)props_inline_layout(&pc, false);
		out->height = ui_minf(avail.height, ui_items_extent(&pc.k.geo));
	}
}

static void props_entry(const ui_items_call* k, uint32_t position, ui_snapshot_entry* e)
{
	const props_call* pc = (const props_call*)k->self;
	const uint8_t* record = ui_items_record(&k->items->binding, position);
	if (pc->value != NULL && text_type(pc->value))
	{
		e->text = ui_field_string(k->c, &k->items->binding, pc->value, record);
	}
	if (pc->link != NULL && ui_field_u64(pc->link, record) != 0)
	{
		e->role = UI_ROLE_LINK;
	}
}

static void props_init(ui_ctx* c, const ui_def* d, void* state)
{
	props_call pc;
	props_call_make(c, NULL, d, (ui_properties_state*)state, &pc);
	ui_items_init(&pc.k);
}

static void props_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	props_call pc;
	(void)bounds;
	props_call_make(ui_layout_base(l), NULL, d, (ui_properties_state*)state, &pc);
	pc.k.layout = l;
	ui_items_flow_reset(pc.k.items);
	rows_arrange(&pc.k);
}

typedef struct props_walk
{
	ui_paint* p;
	props_call* pc;
} props_walk;

static bool props_visit(void* ctx, const ui_items_spot* spot)
{
	props_walk* w = (props_walk*)ctx;
	props_call* pc = w->pc;
	ui_items_call* k = &pc->k;
	const ui_binding* b = &k->items->binding;
	const ui_theme* t = k->c->theme;
	const float pad = (float)t->metrics.pad_x;
	const ld_rectf rect = ui_items_to_view(&k->geo, spot->rect);
	uint8_t store[256];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	const uint8_t* record;
	uint64_t key;
	uint8_t state;
	ui_items_look look;
	if (spot->kind == UI_ITEMS_SPOT_HEADING)
	{
		return paint_heading_spot(w->p, k, spot);
	}
	record = ui_items_record(b, spot->position);
	key = ui_record_key(b, record);
	state = ui_record_state(b, record);
	look = ui_items_look_of(k, state, key);
	ui_paint_part(w->p, ui_items_part(UI_ITEMS_PART_RECORD, key), rect);
	paint_record_ground(w->p, k, &look, rect);
	if (k->geo.mode == UI_ITEMS_ROWS)
	{
		const float inset = (float)t->metrics.unit;
		float x = rect.x + inset;
		const uint32_t icon = pc->icon != NULL ? (uint32_t)ui_field_u64(pc->icon, record) : 0;
		if (icon != 0 && props_inline_lead(pc, b, spot->position))
		{
			const float width = (float)t->metrics.icon;
			ui_paint_icon(w->p, ui_rectf(x, rect.y, width, rect.height), icon, UI_FACE_SMALL_ICONS, look.muted);
			x += width + inset;
		}
		dd_string text = field_text(k->c, b, pc->value, record, &room);
		const bool caption = text.len == 0;
		if (caption)
		{
			text = field_text(k->c, b, pc->name, record, &room);
		}
		const bool link = pc->link != NULL && ui_field_u64(pc->link, record) != 0;
		const ui_color color = look.selected ? look.text : link ? t->link : caption ? look.muted : look.text;
		ui_items_paint_line(w->p, ui_rectf(x, rect.y, ui_maxf(0.0f, rect.x + rect.width - inset - x), rect.height),
		                    UI_FACE_BODY, text, color, UI_JUSTIFY_START);
		return true;
	}
	if (k->d->style != UI_PROPERTIES_TABLE)
	{
		const float icon_width = (float)t->metrics.icon;
		const float end = rect.x + rect.width - pad;
		const dd_string name = field_text(k->c, b, pc->name, record, &room);
		float x = rect.x + pad;
		if (pc->icon != NULL)
		{
			const uint32_t icon = (uint32_t)ui_field_u64(pc->icon, record);
			if (icon != 0)
			{
				ui_paint_icon(w->p, ui_rectf(x, rect.y, icon_width, rect.height), icon, UI_FACE_SMALL_ICONS,
				              look.muted);
			}
			x += icon_width + pad;
		}
		if (name.len != 0)
		{
			const float width = ui_minf(ceilf(ui_text_size(k->c, UI_FACE_BODY, name, INFINITY, false).width),
			                            ui_maxf(0.0f, (end - x) * 0.4f));
			ui_items_paint_line(w->p, ui_rectf(x, rect.y, width, rect.height), UI_FACE_BODY, name, look.muted,
			                    UI_JUSTIFY_START);
			x += width + pad;
		}
		room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
		ui_items_paint_line(w->p, ui_rectf(x, rect.y, ui_maxf(0.0f, end - x), rect.height), UI_FACE_BODY,
		                    field_text(k->c, b, pc->value, record, &room), look.text, UI_JUSTIFY_START);
		return true;
	}
	ui_items_paint_line(w->p, ui_rectf(rect.x + pad * 1.5f, rect.y, ui_maxf(0.0f, pc->names - pad * 2.5f), rect.height),
	                    UI_FACE_BODY, field_text(k->c, b, pc->name, record, &room), look.muted, UI_JUSTIFY_START);
	room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	ui_items_paint_line(w->p,
	                    ui_rectf(rect.x + pc->names + pad, rect.y, ui_maxf(0.0f, rect.width - pc->names - 2.0f * pad),
	                             rect.height),
	                    UI_FACE_BODY, field_text(k->c, b, pc->value, record, &room), look.text, UI_JUSTIFY_START);
	ui_paint_rect(w->p, ui_rectf(rect.x + pc->names, rect.y + 3.0f, 1.0f, ui_maxf(0.0f, rect.height - 6.0f)),
	              ui_items_fade(t->divider, 0.6f));
	return true;
}

static void props_paint(ui_paint* p, const ui_def* d, void* state)
{
	props_call pc;
	props_walk w;
	bool clipped;
	props_call_make(ui_paint_base(p), NULL, d, (ui_properties_state*)state, &pc);
	ui_items_check_base(&pc.k.items->binding);
	w.p = p;
	w.pc = &pc;
	clipped = ui_paint_clip_push(p, pc.k.geo.area);
	ui_items_visit(&pc.k.geo, ui_rectf(pc.k.geo.offset.x, pc.k.geo.offset.y, pc.k.geo.area.width, pc.k.geo.area.height),
	               props_visit, &w);
	ui_items_paint_band(p, &pc.k);
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
	ui_paint_part(p, ui_items_part(UI_ITEMS_PART_BAR, 0), pc.k.geo.area);
	ui_scroller_paint(p, &pc.k.items->scroll, pc.k.geo.area);
}

typedef struct copy_walk
{
	props_call* pc;
	ld_string_buf* out;
} copy_walk;

static bool copy_visit(void* ctx, const ui_items_spot* spot)
{
	copy_walk* w = (copy_walk*)ctx;
	props_call* pc = w->pc;
	ui_items* it = pc->k.items;
	const ui_binding* b = &it->binding;
	const uint8_t* record = ui_items_record(b, spot->position);
	uint8_t store[256];
	ld_string_buf room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	const bool wanted = it->selected != 0 ? ui_items_selected(it, b, spot->position)
	                                      : ui_record_key(b, record) == it->focus;
	if (!wanted)
	{
		return true;
	}
	if (w->out->len != 0)
	{
		ld_string_buf_add(w->out, dd_string_cstr("\n"));
	}
	ld_string_buf_add(w->out, field_text(pc->k.c, b, pc->name, record, &room));
	ld_string_buf_add(w->out, dd_string_cstr(": "));
	room = ld_string_buf_make(dd_slice_u8_make(store, sizeof store));
	ld_string_buf_add(w->out, field_text(pc->k.c, b, pc->value, record, &room));
	return !w->out->truncated;
}

/* Copies the selected properties - or the one with the cursor - as lines of a name and its value. */
static bool props_copy(props_call* pc, bool run)
{
	ui_items_call* k = &pc->k;
	ui_items* it = k->items;
	const uint32_t n = ui_binding_count(&it->binding);
	dd_slice_u8 room;
	ld_string_buf out;
	copy_walk w;
	if (n == 0 || it->binding.records == NULL || (it->selected == 0 && it->focus == 0) || k->input == NULL)
	{
		return false;
	}
	if (!run)
	{
		return true;
	}
	room = dd_arena_bytes(k->c->scratch, COPY_ROOM);
	if (room.len == 0)
	{
		return true;
	}
	out = ld_string_buf_make(room);
	w.pc = pc;
	w.out = &out;
	ui_items_each(&k->geo, 0, n - 1, copy_visit, &w);
	ui_input_clipboard_set(k->input, ld_string_buf_text(&out));
	return true;
}

static bool props_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_properties_state* s = (ui_properties_state*)state;
	props_call pc;
	props_call_make(c, ic, d, s, &pc);
	if (s->resizing != 0)
	{
		if (in->kind == UI_IN_POINTER_MOVE)
		{
			s->name_width = ui_clampf(in->at.x - s->grab, (float)c->theme->metrics.column_min,
			                          ui_maxf((float)c->theme->metrics.column_min,
			                                  pc.k.geo.width - (float)c->theme->metrics.column_min));
			ui_ctx_dirty(c);
			return true;
		}
		if (in->kind == UI_IN_POINTER_UP && in->button != UI_POINTER_LEFT)
		{
			return true;
		}
		if (in->kind == UI_IN_POINTER_UP || in->kind == UI_IN_CAPTURE_LOST)
		{
			s->resizing = 0;
			if (ui_input_captured(ic))
			{
				ui_input_release(ic);
			}
			(void)ui_emit(ic, UI_EV_VIEW, 0);
			return true;
		}
	}
	uint64_t follow = 0;
	if ((in->kind == UI_IN_POINTER_DOWN || in->kind == UI_IN_POINTER_MOVE || in->kind == UI_IN_POINTER_UP) &&
	    pc.k.items->renaming == 0 && ld_rectf_contains(pc.k.geo.area, in->at))
	{
		const float divider = pc.k.geo.area.x + pc.names;
		const ui_items_spot spot = ui_items_hit(&pc.k.geo, ui_items_to_content(&pc.k.geo, in->at));
		const bool edge = d->style == UI_PROPERTIES_TABLE && spot.kind == UI_ITEMS_SPOT_RECORD &&
		                  in->at.x >= divider - (float)EDGE_GRAB && in->at.x <= divider + (float)EDGE_GRAB;
		const ui_binding* b = pc.k.geo.binding;
		const bool link = pc.link != NULL && spot.kind == UI_ITEMS_SPOT_RECORD &&
		                  ui_field_u64(pc.link, ui_items_record(b, spot.position)) != 0;
		if (in->kind == UI_IN_POINTER_MOVE && pc.k.items->drag == UI_DRAG_NONE)
		{
			ui_input_cursor(ic, edge ? UI_CURSOR_SIZE_H : link ? UI_CURSOR_LINK : UI_CURSOR_ARROW);
		}
		if (link && in->kind == UI_IN_POINTER_UP && in->button == UI_POINTER_LEFT &&
		    pc.k.items->drag == UI_DRAG_PENDING && pc.k.items->pressed_mods == 0 && (in->mods & UI_MOD_MASK) == 0)
		{
			const uint64_t key = ui_items_key(b, spot.position);
			follow = key == pc.k.items->pressed ? key : 0;
		}
		if (in->kind == UI_IN_POINTER_DOWN && in->button == UI_POINTER_LEFT)
		{
			if (edge)
			{
				ui_input_focus(ic);
				s->resizing = 1;
				s->grab = in->at.x - pc.names;
				ui_input_capture(ic);
				return true;
			}
			if (spot.kind == UI_ITEMS_SPOT_HEADING)
			{
				if (b->section_count != 0 && spot.section < b->section_count && b->sections[spot.section].key != 0)
				{
					const ui_section* section = &b->sections[spot.section];
					const bool closed = (section->flags & UI_SECTION_COLLAPSED) != 0;
					ui_input_focus(ic);
					(void)ui_emit(ic, (uint16_t)(closed ? UI_EV_EXPAND : UI_EV_COLLAPSE), section->key);
					return true;
				}
				if (spot.section < 32)
				{
					ui_input_focus(ic);
					s->collapsed ^= 1u << spot.section;
					ui_items_flow_reset(pc.k.items);
					ui_ctx_relayout(c);
					ui_ctx_dirty(c);
					return true;
				}
			}
		}
	}
	const bool used = ui_items_input(&pc.k, in);
	if (follow != 0)
	{
		(void)ui_emit(ic, UI_EV_OPEN, follow);
		return true;
	}
	return used;
}

static bool props_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	props_call pc;
	props_call_make(ui_input_base(ic), ic, d, (ui_properties_state*)state, &pc);
	if (command == UI_CMD_COPY && pc.k.items->renaming == 0)
	{
		return props_copy(&pc, run);
	}
	return ui_items_command(&pc.k, command, run);
}

static bool props_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	props_call pc;
	props_call_make(c, NULL, d, (ui_properties_state*)state, &pc);
	return ui_items_tick(&pc.k, now);
}

static dd_status props_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_properties_state* s = state;
	(void)d;
	return ui_items_bind(c, &s->items, false, bound);
}

static void props_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_properties_state* s = (ui_properties_state*)state;
	(void)d;
	if (key == 0)
	{
		items_changed_all(&s->items);
	}
	ui_items_kind_stale(&s->items);
	ui_items_flow_reset(&s->items);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void props_selection(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	ui_items_sync_selection(&((ui_properties_state*)state)->items);
	ui_ctx_dirty(c);
}

static void props_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)c;
	(void)d;
	ui_items_close(&((ui_properties_state*)state)->items);
}

static void props_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	props_call pc;
	props_call_make(c, NULL, d, (ui_properties_state*)state, &pc);
	ui_items_reveal(&pc.k, key);
}

static void props_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	props_call pc;
	props_call_make(ui_snapshot_base(sc), NULL, d, (ui_properties_state*)state, &pc);
	pc.k.entry = props_entry;
	ui_items_snapshot(&pc.k, sc, node);
}

static dd_status props_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	props_call pc;
	props_call_make(ui_input_base(ic), ic, d, (ui_properties_state*)state, &pc);
	return ui_items_act(&pc.k, action);
}

const ui_kind_ops* ui_ops_properties(void)
{
	static const ui_kind_ops ops = {
		.kind = UI_PROPERTIES,
		.state_size = sizeof(ui_properties_state),
		.state_align = _Alignof(ui_properties_state),
		.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_WHEEL | UI_KIND_BINDS | UI_KIND_TEXT_INPUT,
		.role = UI_ROLE_TABLE,
		.check = rows_check,
		.init = props_init,
		.update = rows_update,
		.measure = props_measure,
		.arrange = props_arrange,
		.paint = props_paint,
		.input = props_input,
		.command = props_command,
		.tick = props_tick,
		.bind = props_bind,
		.changed = props_changed,
		.selection = props_selection,
		.close = props_close,
		.reveal = props_reveal,
		.snapshot = props_snapshot,
		.act = props_act,
	};
	return &ops;
}
