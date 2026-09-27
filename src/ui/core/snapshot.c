// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the semantic snapshot - every view shown and what it holds, each control's role, name, value, state and
// actions, and the records and rows its kind adds, in Tab order, packed into one block - and the actions the agent, a
// screen reader and the tests do to a node through the events input would make.

#include "core.h"

#include <inttypes.h>
#include <stdio.h>

ui_ctx* ui_snapshot_base(ui_snapshot_ctx* s)
{
	return &s->base;
}

/* ---- The draft ------------------------------------------------------------------------------------------------ */

static dd_string keep(ui_snapshot_ctx* s, dd_string text)
{
	dd_string copy;
	if (text.len == 0)
	{
		return text;
	}
	copy = dd_arena_string(s->w->config.scratch, text);
	if (copy.len != text.len)
	{
		s->failed = true;
	}
	return copy;
}

static ld_rect node_pixels(const ui_snapshot_ctx* s, ld_rectf b, bool* offscreen)
{
	const ui_view* view = s->base.view;
	float sc = view->scale > 0.0f ? view->scale : 1.0f;
	ld_rect r;
	ld_rect shown;
	r.left = (int32_t)floorf((view->bounds.x + b.x) * sc + 0.5f);
	r.top = (int32_t)floorf((view->bounds.y + b.y) * sc + 0.5f);
	r.right = (int32_t)floorf((view->bounds.x + b.x + b.width) * sc + 0.5f);
	r.bottom = (int32_t)floorf((view->bounds.y + b.y + b.height) * sc + 0.5f);
	shown = ld_rect_intersect(r, s->clip);
	*offscreen = ld_rect_is_empty(shown);
	return shown;
}

/* Appends a node below the parent the stack holds. */
static uint32_t append(ui_snapshot_ctx* s, const ui_snapshot_entry* entry, uint32_t id, uint32_t kind)
{
	ui_snap_node* n;
	bool offscreen = false;
	if (s->failed)
	{
		return UINT32_MAX;
	}
	if (s->count == s->cap)
	{
		uint32_t cap = s->cap < 64 ? 64 : s->cap * 2;
		ui_snap_node* grown = (ui_snap_node*)dd_arena_grow(s->w->config.scratch, s->nodes,
		                                                   (size_t)s->cap * sizeof *grown, (size_t)cap * sizeof *grown,
		                                                   8);
		if (grown == NULL)
		{
			s->failed = true;
			return UINT32_MAX;
		}
		s->nodes = grown;
		s->cap = cap;
	}
	n = &s->nodes[s->count];
	memset(n, 0, sizeof *n);
	n->entry = *entry;
	n->entry.name = keep(s, entry->name);
	n->entry.text = keep(s, entry->text);
	n->entry.hint = keep(s, entry->hint);
	n->parent = s->depth > 0 ? s->stack[s->depth - 1] : UINT32_MAX;
	n->view = s->base.view->index;
	n->id = id;
	n->kind = kind;
	n->surface = s->base.view->surface;
	n->pixels = node_pixels(s, entry->bounds, &offscreen);
	if (offscreen)
	{
		n->entry.state |= UI_STATE_OFFSCREEN;
	}
	s->last = s->count;
	s->count += 1;
	return s->last;
}

bool ui_snapshot_add(ui_snapshot_ctx* s, const ui_snapshot_entry* entry)
{
	return append(s, entry, s->id, 0) != UINT32_MAX;
}

static void push_node(ui_snapshot_ctx* s, uint32_t node)
{
	if (s->depth >= (uint32_t)(sizeof s->stack / sizeof s->stack[0]) || node == UINT32_MAX)
	{
		s->overflow += 1;
		return;
	}
	s->stack[s->depth] = node;
	s->depth += 1;
}

void ui_snapshot_push(ui_snapshot_ctx* s)
{
	push_node(s, s->last);
}

void ui_snapshot_pop(ui_snapshot_ctx* s)
{
	if (s->overflow != 0)
	{
		s->overflow -= 1;
		return;
	}
	if (s->depth > 0)
	{
		s->depth -= 1;
	}
}

/* ---- Reading a view ------------------------------------------------------------------------------------------- */

static bool layout_kind(uint16_t kind)
{
	switch (kind)
	{
	case UI_ROW:
	case UI_COLUMN:
	case UI_GRID:
	case UI_DOCK:
	case UI_SPLIT:
	case UI_SWITCH:
	case UI_REPEAT: return true;
	default: return false;
	}
}

static ld_rect px_of(const ui_view* view, ld_rectf b)
{
	float sc = view->scale > 0.0f ? view->scale : 1.0f;
	ld_rect r;
	r.left = (int32_t)floorf((view->bounds.x + b.x) * sc + 0.5f);
	r.top = (int32_t)floorf((view->bounds.y + b.y) * sc + 0.5f);
	r.right = (int32_t)floorf((view->bounds.x + b.x + b.width) * sc + 0.5f);
	r.bottom = (int32_t)floorf((view->bounds.y + b.y + b.height) * sc + 0.5f);
	return r;
}

/* A box that takes its name from the caption before it where it has none. */
static bool captioned_kind(uint16_t kind)
{
	switch (kind)
	{
	case UI_EDIT:
	case UI_NUMBER:
	case UI_SLIDER:
	case UI_DROPDOWN:
	case UI_COLOR:
	case UI_CODE: return true;
	default: return false;
	}
}

/* What the boxes after d take their name from. A caption whose words change, or that does not show, names nothing: the
   one before it would be the wrong name. */
static void read_caption(ui_snapshot_ctx* s, const ui_def* d, const ui_control* control)
{
	const bool shown = control == NULL || ((control->flags & UI_HIDDEN) == 0 && (control->live & UI_SHOWN) != 0);
	if (d->kind == UI_LABEL || d->kind == UI_CHECK)
	{
		const bool fixed = d->buffer == 0 && d->field == 0 && (d->label != 0 || d->text.len != 0);
		s->caption = shown && fixed ? d : NULL;
		return;
	}
	/* A row's own captions have gone with it by now (read_rows). */
	if (!shown || captioned_kind(d->kind) || d->kind == UI_BUTTON || d->kind == UI_ICON || d->kind == UI_SPACER ||
	    (d->children != 0 && !ui_core_choices(d)))
	{
		return;
	}
	s->caption = NULL;
}

static uint32_t read_rows(ui_snapshot_ctx* s, uint32_t first, uint32_t child_count, uint8_t* base, uint32_t element);

static uint32_t read_control(ui_snapshot_ctx* s, uint32_t row, uint8_t* base, uint32_t element, ui_control* control)
{
	ui_window* w = s->w;
	ui_view* view = s->base.view;
	const ui_def* d = &view->def[row];
	ui_kind kind;
	const ui_kind_ops* ops;
	ui_snapshot_entry entry;
	uint32_t node = UINT32_MAX;
	uint32_t next = row + 1;
	ld_rect saved_clip = s->clip;
	uint32_t saved_id = s->id;
	bool own;
	if (!ui_kind_from_u16(d->kind, &kind))
	{
		return ui_def_next(ui_def_list_make(view->def, view->count), row);
	}
	ops = ui_kind_ops_of(kind);
	own = !layout_kind(d->kind) || d->id != 0 || (d->flags & UI_CAPTION) != 0;
	if (kind == UI_SCROLL)
	{
		const ui_scroll_state* ss = (const ui_scroll_state*)(const void*)control;
		own = d->id != 0 || ss->scroll.content.height > (double)ss->scroll.viewport.height + 0.5 ||
		      ss->scroll.content.width > (double)ss->scroll.viewport.width + 0.5;
	}
	if (own)
	{
		ui_ctx* c = &s->base;
		uint8_t storage[256];
		uint8_t keys[64];
		bool focusable = ui_core_focusable(w, view, row, base);
		memset(&entry, 0, sizeof entry);
		c->row = row;
		c->base = base;
		c->base_size = ui_core_block_at(view, base).len;
		c->state = control;
		c->element = element;
		entry.key = element != 0 ? (uint64_t)(element - 1) : 0;
		entry.role = ops != NULL ? ops->role : (uint32_t)UI_ROLE_GROUP;
		entry.name = ui_mnemonic_parse(ui_def_label(c, d), dd_slice_u8_make(storage, sizeof storage)).text;
		if (entry.name.len == 0 && kind == UI_BUTTON && (d->flags & UI_TOOLTIP) != 0 && d->id != 0)
		{
			ui_event q;
			ui_reply* r = ui_core_reply(w, (uint16_t)UI_Q_TOOLTIP);
			memset(&q, 0, sizeof q);
			q.type = (uint16_t)UI_Q_TOOLTIP;
			q.via = (uint16_t)UI_VIA_NONE;
			q.id = d->id;
			q.item = entry.key;
			if (ui_core_call(w, view, &q, r) == UI_ANSWERED)
			{
				entry.name = ui_answer_text(r);
			}
		}
		if (entry.name.len == 0 && s->caption != NULL && captioned_kind(d->kind))
		{
			entry.name = ui_mnemonic_parse(ui_def_label(c, s->caption), dd_slice_u8_make(storage, sizeof storage)).text;
		}
		entry.bounds = control->bounds;
		entry.command = d->command;
		if (ui_ctx_disabled(c))
		{
			entry.state |= UI_STATE_DISABLED;
		}
		if (focusable)
		{
			entry.state |= UI_STATE_FOCUSABLE;
			entry.actions |= UI_CAN_FOCUS;
		}
		if ((control->live & UI_FOCUSED) != 0 && w->focus == view)
		{
			entry.state |= UI_STATE_FOCUSED;
		}
		if ((control->flags & UI_READ_ONLY) != 0)
		{
			entry.state |= UI_STATE_READ_ONLY;
		}
		if ((control->flags & UI_REQUIRED) != 0)
		{
			entry.state |= UI_STATE_REQUIRED;
		}
		if ((control->flags & UI_PASSWORD) != 0)
		{
			entry.state |= UI_STATE_PASSWORD;
		}
		if ((control->flags & UI_PRIMARY) != 0)
		{
			entry.state |= UI_STATE_PRIMARY;
		}
		if ((control->live & UI_INVALID) != 0)
		{
			entry.state |= UI_STATE_INVALID;
		}
		if (d->command != 0)
		{
			const ui_command* cmd = ui_app_command(w->config.tables, d->command);
			entry.actions |= UI_CAN_PRESS;
			if (cmd != NULL)
			{
				entry.hint = ui_command_keys_text(cmd, dd_slice_u8_make(keys, sizeof keys));
			}
		}
		node = append(s, &entry, d->id, (uint32_t)kind);
		if (node == UINT32_MAX)
		{
			return view->count;
		}
		push_node(s, node);
		s->id = d->id;
		if (ops != NULL && ops->snapshot != NULL)
		{
			/* The kind fills its node and adds what shows within it; only strings it replaces are copied again,
			   since they may lie in a reply the next query overwrites. */
			const ui_snapshot_entry before = s->nodes[node].entry;
			ui_snapshot_entry filled = before;
			c->row = row;
			c->base = base;
			c->base_size = ui_core_block_at(view, base).len;
			c->state = control;
			c->element = element;
			ops->snapshot(s, d, control, &filled);
			if (filled.name.p != before.name.p || filled.name.len != before.name.len)
			{
				filled.name = keep(s, filled.name);
			}
			if (filled.text.p != before.text.p || filled.text.len != before.text.len)
			{
				filled.text = keep(s, filled.text);
			}
			if (filled.hint.p != before.hint.p || filled.hint.len != before.hint.len)
			{
				filled.hint = keep(s, filled.hint);
			}
			if (!s->failed)
			{
				bool offscreen = false;
				filled.state &= ~(uint64_t)UI_STATE_OFFSCREEN;
				s->nodes[node].entry = filled;
				s->nodes[node].pixels = node_pixels(s, filled.bounds, &offscreen);
				if (offscreen)
				{
					s->nodes[node].entry.state |= UI_STATE_OFFSCREEN;
				}
			}
		}
	}
	if (d->children != 0)
	{
		if (ui_core_choices(d))
		{
			next = ui_def_next(ui_def_list_make(view->def, view->count), row);
		}
		else
		{
			if (kind == UI_SCROLL || (d->flags & UI_CLIP) != 0)
			{
				s->clip = ld_rect_intersect(s->clip, px_of(view, control->bounds));
			}
			if (kind == UI_REPEAT)
			{
				const ui_repeat_state* rs = (const ui_repeat_state*)(const void*)control;
				uint32_t capacity = ui_core_repeat_capacity(d);
				uint32_t n = rs->count < capacity ? rs->count : capacity;
				uint32_t e;
				if (n == 0)
				{
					next = ui_def_next(ui_def_list_make(view->def, view->count), row);
				}
				else
				{
					for (e = 0; e < n && !s->failed; ++e)
					{
						s->caption = NULL;
						next = read_rows(s, row + 1, d->children, ui_core_repeat_base(base, d, e), e + 1);
					}
				}
			}
			else
			{
				next = read_rows(s, row + 1, d->children, base, element);
			}
		}
	}
	s->clip = saved_clip;
	s->id = saved_id;
	if (node != UINT32_MAX)
	{
		ui_snapshot_pop(s);
	}
	return next;
}

static uint32_t read_rows(ui_snapshot_ctx* s, uint32_t first, uint32_t child_count, uint8_t* base, uint32_t element)
{
	ui_view* view = s->base.view;
	const ui_def* defs = view->def;
	uint32_t count = view->count;
	const ui_def* outer = s->caption;
	uint32_t row = first;
	uint32_t done = 0;
	while (done < child_count && row < count && !s->failed)
	{
		const ui_def* d = &defs[row];
		ui_control* control = ui_core_control(base, d);
		if (control == NULL)
		{
			if (d->children != 0 && !ui_core_choices(d))
			{
				row = read_rows(s, row + 1, d->children, base, element);
			}
			else
			{
				row = ui_def_next(ui_def_list_make(defs, count), row);
			}
		}
		else if ((control->flags & (UI_HIDDEN | UI_DECORATIVE)) == 0 && (control->live & UI_SHOWN) != 0)
		{
			row = read_control(s, row, base, element, control);
		}
		else
		{
			row = ui_def_next(ui_def_list_make(defs, count), row);
		}
		read_caption(s, d, control);
		done += 1;
	}
	if (s->caption != outer)
	{
		s->caption = NULL;
	}
	return row;
}

static void read_view(ui_snapshot_ctx* s, ui_view* view)
{
	ui_window* w = s->w;
	ui_snapshot_entry entry;
	uint32_t node;
	char name[32];
	const ui_popup_rt* p = view->surface != 0 ? ui_core_popup(w, view->surface) : NULL;
	ui_core_ctx(w, view, 0, ui_core_block(view), 0, &s->base);
	s->base.scratch = w->config.scratch;
	s->origin = ui_core_layer_rect(view);
	s->clip = s->origin;
	s->id = 0;
	s->caption = NULL;
	memset(&entry, 0, sizeof entry);
	entry.role = UI_ROLE_PANE;
	if (p != NULL)
	{
		switch (p->kind)
		{
		case UI_POPUP_DIALOG:
		case UI_POPUP_BUBBLE: entry.role = UI_ROLE_DIALOG; break;
		case UI_POPUP_TOOLTIP: entry.role = UI_ROLE_TOOLTIP; break;
		default: entry.role = UI_ROLE_MENU; break;
		}
		entry.actions |= UI_CAN_DISMISS;
		if (p->kind == (uint32_t)UI_POPUP_DIALOG && p->title[0] != 0)
		{
			entry.name = dd_string_cstr(p->title);
		}
	}
	if (entry.name.len == 0)
	{
		entry.name = view->name;
	}
	if (entry.name.len == 0)
	{
		(void)snprintf(name, sizeof name, "view %" PRIu32, view->index);
		entry.name = dd_string_cstr(name);
	}
	entry.bounds = ui_rectf(0.0f, 0.0f, view->bounds.width, view->bounds.height);
	if ((view->flags & UI_VIEW_MODAL) != 0)
	{
		entry.state |= UI_STATE_MODAL;
	}
	if (ui_core_view_blocked(w, view))
	{
		entry.state |= UI_STATE_BLOCKED;
	}
	node = append(s, &entry, 0, 0);
	if (node == UINT32_MAX)
	{
		return;
	}
	push_node(s, node);
	(void)read_rows(s, 0, UINT32_MAX, (uint8_t*)view, 0);
	ui_snapshot_pop(s);
}

/* ---- Packing -------------------------------------------------------------------------------------------------- */

typedef struct snapshot_draft
{
	const ui_snap_node* nodes;
	uint32_t count;
	uint32_t focus;
	uint32_t views;
	uint32_t reserved;
	uint64_t serial;
	dd_string title;
} snapshot_draft;

static void snapshot_layout(dd_packer* p, const void* draft)
{
	const snapshot_draft* d = (const snapshot_draft*)draft;
	dd_ref head = dd_pack_space(p, sizeof(ui_snapshot), 8);
	dd_span nodes = dd_pack_array(p, d->count, sizeof(ui_snapshot_node), 8);
	dd_ref title = dd_pack_string(p, d->title);
	ui_snapshot* s = (ui_snapshot*)dd_packer_at(p, head);
	ui_snapshot_node* out = (ui_snapshot_node*)dd_packer_records(p, nodes);
	uint32_t i;
	for (i = 0; i < d->count; ++i)
	{
		const ui_snap_node* n = &d->nodes[i];
		dd_ref name = dd_pack_string(p, n->entry.name);
		dd_ref text = dd_pack_string(p, n->entry.text);
		dd_ref hint = dd_pack_string(p, n->entry.hint);
		if (out != NULL)
		{
			ui_snapshot_node* o = &out[i];
			o->key = n->entry.key;
			o->state = n->entry.state;
			o->actions = n->entry.actions;
			o->value = n->entry.value;
			o->min = n->entry.min;
			o->max = n->entry.max;
			o->name = name;
			o->text = text;
			o->hint = hint;
			o->x = n->pixels.left;
			o->y = n->pixels.top;
			o->width = n->pixels.right - n->pixels.left;
			o->height = n->pixels.bottom - n->pixels.top;
			o->parent = n->parent;
			o->children = n->children;
			o->role = n->entry.role;
			o->kind = n->kind;
			o->view = n->view;
			o->id = n->id;
			o->command = n->entry.command;
			o->surface = n->surface;
		}
	}
	if (s != NULL)
	{
		s->nodes = nodes;
		s->title = title;
		s->focus = d->focus;
		s->views = d->views;
		s->serial = d->serial;
	}
}

dd_status ui_window_snapshot(ui_window* w, dd_pack* pack, const ui_snapshot** out)
{
	ui_snapshot_ctx s;
	dd_arena_mark mark;
	snapshot_draft draft;
	const dd_block* block = NULL;
	dd_status st;
	uint32_t i;
	ui_core_begin(w);
	ui_core_layout(w);
	mark = dd_arena_save(w->config.scratch);
	memset(&s, 0, sizeof s);
	s.w = w;
	s.last = UINT32_MAX;
	memset(&draft, 0, sizeof draft);
	for (i = 0; i < w->slot_count && !s.failed; ++i)
	{
		ui_view* view = w->slots[i].view;
		if (view != NULL && w->slots[i].shown != 0 && view->bounds.width > 0.0f && view->bounds.height > 0.0f)
		{
			read_view(&s, view);
			draft.views += 1;
		}
	}
	{
		uint64_t seen[4] = {0, 0, 0, 0};
		for (;;)
		{
			/* Popups in the order they opened (at most 255 per plan_window). */
			const ui_popup_rt* next = NULL;
			uint32_t next_idx = 0;
			uint32_t k;
			for (k = 0; k < w->config.popups && k < 256u; ++k)
			{
				const ui_popup_rt* p = &w->popups[k];
				if (p->used == 0 || p->closing != 0 || p->view == NULL || p->view->window != w)
				{
					continue;
				}
				if ((seen[k >> 6] & (UINT64_C(1) << (k & 63u))) != 0)
				{
					continue;
				}
				if (next == NULL || p->order < next->order)
				{
					next = p;
					next_idx = k;
				}
			}
			if (next == NULL || s.failed)
			{
				break;
			}
			seen[next_idx >> 6] |= UINT64_C(1) << (next_idx & 63u);
			read_view(&s, next->view);
			draft.views += 1;
		}
	}
	if (s.failed)
	{
		dd_arena_restore(w->config.scratch, mark);
		ui_core_end(w);
		return DD_NO_MEMORY;
	}
	/* Each node's subtree, counted from the last node back, since a child always follows its parent. */
	draft.focus = UINT32_MAX;
	for (i = s.count; i-- > 0;)
	{
		uint32_t parent = s.nodes[i].parent;
		if (parent != UINT32_MAX && parent < i)
		{
			s.nodes[parent].children += 1 + s.nodes[i].children;
		}
	}
	for (i = 0; i < s.count; ++i)
	{
		if ((s.nodes[i].entry.state & UI_STATE_FOCUSED) != 0 && s.nodes[i].id != 0 && draft.focus == UINT32_MAX)
		{
			draft.focus = i;
		}
	}
	for (i = 0; i < s.count && draft.focus == UINT32_MAX; ++i)
	{
		if ((s.nodes[i].entry.state & UI_STATE_FOCUSED) != 0)
		{
			draft.focus = i;
		}
	}
	draft.nodes = s.nodes;
	draft.count = s.count;
	draft.serial = w->serial;
	draft.title = w->config.tables->name;
	st = dd_pack_make(snapshot_layout, &draft, UI_SNAPSHOT_MAGIC, UI_SNAPSHOT_VERSION, pack, &block);
	dd_arena_restore(w->config.scratch, mark);
	ui_core_end(w);
	if (st != DD_OK)
	{
		return st;
	}
	*out = (const ui_snapshot*)(const void*)block;
	return DD_OK;
}

ui_snapshot_node_list ui_snapshot_nodes(const ui_snapshot* snapshot)
{
	ui_snapshot_node_list list;
	size_t count = 0;
	list.p = NULL;
	list.len = 0;
	if (snapshot == NULL)
	{
		return list;
	}
	list.p = (const ui_snapshot_node*)dd_block_array(&snapshot->block, snapshot->nodes, sizeof(ui_snapshot_node), 8,
	                                                 &count);
	list.len = list.p != NULL ? count : 0;
	return list;
}

dd_string ui_snapshot_string(const ui_snapshot* snapshot, dd_ref ref)
{
	if (snapshot == NULL || ref.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_block_string(&snapshot->block, ref);
}

dd_string ui_role_name(uint32_t role)
{
	if (role >= (uint32_t)UI_ROLE_COUNT)
	{
		return dd_string_make(NULL, 0);
	}
	switch ((ui_role)role)
	{
	case UI_ROLE_NONE: return dd_string_cstr("none");
	case UI_ROLE_WINDOW: return dd_string_cstr("window");
	case UI_ROLE_PANE: return dd_string_cstr("pane");
	case UI_ROLE_GROUP: return dd_string_cstr("group");
	case UI_ROLE_TEXT: return dd_string_cstr("text");
	case UI_ROLE_HEADING: return dd_string_cstr("heading");
	case UI_ROLE_LINK: return dd_string_cstr("link");
	case UI_ROLE_IMAGE: return dd_string_cstr("image");
	case UI_ROLE_SEPARATOR: return dd_string_cstr("separator");
	case UI_ROLE_BUTTON: return dd_string_cstr("button");
	case UI_ROLE_TOGGLE_BUTTON: return dd_string_cstr("toggle_button");
	case UI_ROLE_SPLIT_BUTTON: return dd_string_cstr("split_button");
	case UI_ROLE_MENU_BUTTON: return dd_string_cstr("menu_button");
	case UI_ROLE_CHECK_BOX: return dd_string_cstr("check_box");
	case UI_ROLE_RADIO_GROUP: return dd_string_cstr("radio_group");
	case UI_ROLE_RADIO: return dd_string_cstr("radio");
	case UI_ROLE_SWITCH: return dd_string_cstr("switch");
	case UI_ROLE_SLIDER: return dd_string_cstr("slider");
	case UI_ROLE_PROGRESS: return dd_string_cstr("progress");
	case UI_ROLE_EDIT: return dd_string_cstr("edit");
	case UI_ROLE_SPIN_BOX: return dd_string_cstr("spin_box");
	case UI_ROLE_COMBO_BOX: return dd_string_cstr("combo_box");
	case UI_ROLE_COLOR_WELL: return dd_string_cstr("color_well");
	case UI_ROLE_TAB_LIST: return dd_string_cstr("tab_list");
	case UI_ROLE_TAB: return dd_string_cstr("tab");
	case UI_ROLE_BREADCRUMB: return dd_string_cstr("breadcrumb");
	case UI_ROLE_TOOLBAR: return dd_string_cstr("toolbar");
	case UI_ROLE_MENU_BAR: return dd_string_cstr("menu_bar");
	case UI_ROLE_MENU: return dd_string_cstr("menu");
	case UI_ROLE_MENU_ITEM: return dd_string_cstr("menu_item");
	case UI_ROLE_LIST: return dd_string_cstr("list");
	case UI_ROLE_LIST_ITEM: return dd_string_cstr("list_item");
	case UI_ROLE_TABLE: return dd_string_cstr("table");
	case UI_ROLE_ROW: return dd_string_cstr("row");
	case UI_ROLE_CELL: return dd_string_cstr("cell");
	case UI_ROLE_COLUMN_HEADER: return dd_string_cstr("column_header");
	case UI_ROLE_TREE: return dd_string_cstr("tree");
	case UI_ROLE_TREE_ITEM: return dd_string_cstr("tree_item");
	case UI_ROLE_SECTION: return dd_string_cstr("section");
	case UI_ROLE_DOCUMENT: return dd_string_cstr("document");
	case UI_ROLE_SCROLL_PANE: return dd_string_cstr("scroll_pane");
	case UI_ROLE_SPLITTER: return dd_string_cstr("splitter");
	case UI_ROLE_DIALOG: return dd_string_cstr("dialog");
	case UI_ROLE_TOOLTIP: return dd_string_cstr("tooltip");
	case UI_ROLE_CHART: return dd_string_cstr("chart");
	case UI_ROLE_FORM: return dd_string_cstr("form");
	case UI_ROLE_VIDEO: return dd_string_cstr("video");
	case UI_ROLE_CANVAS: return dd_string_cstr("canvas");
	case UI_ROLE_CAPTION: return dd_string_cstr("caption");
	}
	return dd_string_make(NULL, 0);
}

/* ---- Acting on a node ----------------------------------------------------------------------------------------- */

/* The scroll that holds row, and its state at base. */
static ui_scroll_state* scroll_holding(ui_view* view, uint32_t row, uint8_t* base)
{
	uint32_t r;
	uint32_t repeat = ui_core_repeat_of(view, row);
	for (r = row; r-- > 0;)
	{
		if (view->def[r].kind == (uint16_t)UI_SCROLL && row < ui_def_next(ui_def_list_make(view->def, view->count), r))
		{
			uint8_t* b = repeat != UINT32_MAX && r > repeat ? base : (uint8_t*)view;
			return (ui_scroll_state*)ui_core_state(b, &view->def[r]);
		}
	}
	return NULL;
}

dd_status ui_core_act_default(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_window* w = c->window;
	ui_kind kind;
	const ui_kind_ops* ops = ui_kind_from_u16(d->kind, &kind) ? ui_kind_ops_of(kind) : NULL;
	const ui_control* control = (const ui_control*)state;
	switch (action->kind)
	{
	case UI_DO_FOCUS:
		if (!ui_core_focusable(w, c->view, c->row, c->base))
		{
			return DD_UNSUPPORTED;
		}
		ui_core_focus(w, c->view, c->row, c->element);
		return DD_OK;
	case UI_DO_PRESS:
		if (d->command != 0)
		{
			ui_emit_command(ic, d->command, action->key);
			return DD_OK;
		}
		if (action->command != 0)
		{
			ui_emit_command(ic, action->command, action->key);
			return DD_OK;
		}
		if (ops != NULL && (ops->flags & UI_KIND_PRESS) != 0)
		{
			(void)ui_emit(ic, (uint16_t)UI_EV_PRESS, action->key);
			return DD_OK;
		}
		return DD_UNSUPPORTED;
	case UI_DO_CONTEXT:
	{
		ui_event e;
		memset(&e, 0, sizeof e);
		e.type = (uint16_t)UI_EV_CONTEXT;
		e.item = action->key;
		e.in.point = ui_pointf(control->bounds.x + control->bounds.width * 0.5f,
		                       control->bounds.y + control->bounds.height * 0.5f);
		(void)ui_emit_event(ic, &e);
		return DD_OK;
	}
	case UI_DO_SCROLL:
		/* A record or a line by its key where the kind reveals one; with no delta, the control itself, shown by what
		   holds it. A kind that scrolls by a delta does so itself. */
		if (action->key != 0 && ops != NULL && ops->reveal != NULL)
		{
			ops->reveal(c, d, state, action->key);
			ui_ctx_relayout(c);
			return DD_OK;
		}
		if (action->delta.x == 0.0f && action->delta.y == 0.0f && scroll_holding(c->view, c->row, c->base) != NULL)
		{
			ui_core_reveal_control(w, c->view, c->row, c->element);
			return DD_OK;
		}
		return DD_UNSUPPORTED;
	case UI_DO_DISMISS:
		if (c->view->surface != 0)
		{
			ui_core_popup_close(w, c->view->surface);
			return DD_OK;
		}
		return DD_UNSUPPORTED;
	default: return DD_UNSUPPORTED;
	}
}

static dd_status act_view(ui_window* w, ui_view* view, const ui_action* action, uint16_t via)
{
	switch (action->kind)
	{
	case UI_DO_PRESS:
		if (action->command == 0)
		{
			return DD_UNSUPPORTED;
		}
		ui_window_set_focus(w, view);
		return ui_command_run(w, action->command, action->key, via);
	case UI_DO_FOCUS: ui_window_set_focus(w, view); return w->focus == view ? DD_OK : DD_ACCESS_DENIED;
	case UI_DO_DISMISS:
		if (view->surface == 0)
		{
			return DD_UNSUPPORTED;
		}
		ui_core_popup_close(w, view->surface);
		return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

/* An act's status once it is done: refused where it ran into a command the agent's tiers refuse - which stays for
   ui_window_agent_refused - and otherwise as it was, the refusal before it kept. */
static dd_status act_refused(ui_window* w, uint32_t before, dd_status st)
{
	if (w->agent_refused != 0)
	{
		return st == DD_OK ? DD_ACCESS_DENIED : st;
	}
	w->agent_refused = before;
	return st;
}

dd_status ui_window_act(ui_window* w, const ui_action* action)
{
	ui_view* view = ui_core_view(w, action->view);
	uint16_t via = action->via != 0 ? (uint16_t)action->via : (uint16_t)UI_VIA_AGENT;
	ui_action a = *action;
	uint32_t row;
	uint32_t element = 0;
	uint8_t* base;
	const ui_def* d;
	ui_kind kind;
	const ui_kind_ops* ops;
	ui_control* control;
	ui_input_ctx ic;
	dd_status st = DD_UNSUPPORTED;
	uint32_t refused;
	if (view == NULL || view->window != w)
	{
		return DD_NOT_FOUND;
	}
	a.via = via;
	/* A command the act runs into that the agent's tiers refuse makes the act refused (ui_window_agent_refused). */
	refused = w->agent_refused;
	w->agent_refused = 0;
	ui_core_begin(w);
	ui_core_layout(w);
	if (action->id == 0)
	{
		st = ui_core_view_blocked(w, view) && action->kind != (uint32_t)UI_DO_DISMISS ? DD_ACCESS_DENIED
		                                                                              : act_view(w, view, &a, via);
		ui_core_end(w);
		return act_refused(w, refused, st);
	}
	row = ui_core_find(view, action->id);
	if (row >= view->count)
	{
		ui_core_end(w);
		return act_refused(w, refused, DD_NOT_FOUND);
	}
	{
		uint32_t repeat = ui_core_repeat_of(view, row);
		if (repeat != UINT32_MAX)
		{
			/* A control of a repeat's element: the key names the element. */
			const ui_repeat_state* rs = (const ui_repeat_state*)ui_core_state((uint8_t*)view, &view->def[repeat]);
			uint32_t cap = ui_core_repeat_capacity(&view->def[repeat]);
			if (rs == NULL || action->key >= (uint64_t)rs->count || action->key >= (uint64_t)cap)
			{
				ui_core_end(w);
				return act_refused(w, refused, DD_NOT_FOUND);
			}
			element = (uint32_t)action->key + 1;
			a.key = 0;
		}
	}
	base = ui_core_base_of(view, row, element);
	d = &view->def[row];
	control = ui_core_control(base, d);
	ops = ui_kind_from_u16(d->kind, &kind) ? ui_kind_ops_of(kind) : NULL;
	if (control == NULL || ops == NULL)
	{
		ui_core_end(w);
		return act_refused(w, refused, DD_UNSUPPORTED);
	}
	if ((control->flags & UI_HIDDEN) != 0 || (control->live & UI_SHOWN) == 0 || (control->flags & UI_DISABLED) != 0 ||
	    (control->live & UI_LIVE_DISABLED_UP) != 0 || ui_core_view_blocked(w, view))
	{
		ui_core_end(w);
		return act_refused(w, refused, DD_ACCESS_DENIED);
	}
	ui_core_input_ctx(w, view, row, ui_core_block_at(view, base), element, via, &ic);
	if (ops->act != NULL)
	{
		st = ops->act(&ic, d, control, &a);
	}
	if (st == DD_UNSUPPORTED)
	{
		st = ui_core_act_default(&ic, d, control, &a);
	}
	/* What it did - a toggle, a value, a selection - is read again by assistive technology, where the view still shows. */
	if (st == DD_OK && ui_core_view(w, action->view) == view)
	{
		ui_core_access(w, view, (uint32_t)UI_ACCESS_VALUE, action->id);
	}
	ui_core_end(w);
	return act_refused(w, refused, st);
}
