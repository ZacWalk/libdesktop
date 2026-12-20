// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: accessibility on Windows: a window's UI Automation tree. Once a client has asked for it (WM_GETOBJECT), the
// loop hands the tree the window's ui's snapshot after each frame and each change, and the tree makes a generation of
// it - its nodes by id, linked, in the window's client pixels - read by the COM objects of uia_provider_win.c under the
// tree's lock. What differs from the generation before is raised as UI Automation's events, and an action a client asks
// for is posted to the window (pf_access_post), never run inside the call. A generation's memory is the run's and goes
// on the loop's thread; the tree's own is the process heap's, since a client's references may outlive the window. It is
// fenced: it calls the system.

#define COBJMACROS
#include "access_win.h"

#include <oleauto.h>
#include <string.h>

enum
{
	ACCESS_GEN_CHUNK = 16384,    /* what a generation's storage grows by */
	ACCESS_SCRATCH_CHUNK = 4096, /* what an update's events grow by */
	ACCESS_EVENTS_PER_NODE = 6   /* the most events a node raises: its structure, and up to five properties */
};

/* A toggle's state in a variant, numbered as UI Automation's ToggleState numbers it: off, then on. */
enum
{
	ACCESS_TOGGLE_OFF = 0,
	ACCESS_TOGGLE_ON = 1
};

typedef struct uia_slot
{
	uia_id id;
	uint32_t index;
} uia_slot;

/* A generation: the snapshot it was made from, which it holds, and its records as nodes in the snapshot's order, with
   their ids in order for a search by id. */
typedef struct uia_gen
{
	const ui_snapshot* snapshot;
	dd_arena arena;
	uint32_t count;
	uia_node* nodes;
	uia_slot* slots;
	uia_node top; /* the root: its first_child and last_child are the root's children, and its id is 0 */
	uia_id focus;
} uia_gen;

struct uia_tree
{
	LONG refs;
	uint64_t key; /* the window's key, which its actions are posted to */
	HWND hwnd;
	sys_mutex lock;
	bool alive;   /* under the lock from here */
	bool has_gen; /* under the lock */
	uia_gen gen;  /* under the lock */
	uia_el* root; /* under the lock: the tree's reference, made on the first ask */
};

typedef struct uia_event
{
	uia_el* element; /* a reference, given back once the event is raised */
	bool structure;
	bool focus;          /* the keyboard moved to the element */
	int32_t kind;        /* a StructureChangeType, or a PROPERTYID */
	uia_runtime runtime; /* the child a structure event names, or none */
	VARIANT old_value;
	VARIANT new_value;
} uia_event;

/* The events one change raises, in the scratch arena. */
typedef struct uia_event_slice
{
	uia_event* p;
	size_t len;
} uia_event_slice;

void* uia_heap_alloc(size_t size)
{
	void* p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size != 0 ? size : 1);
	return p;
}

void uia_heap_free(void* p)
{
	if (p != NULL)
	{
		HeapFree(GetProcessHeap(), 0, p);
	}
}

void uia_lock(uia_tree* t)
{
	sys_mutex_lock_exclusive(&t->lock);
}

void uia_unlock(uia_tree* t)
{
	sys_mutex_unlock_exclusive(&t->lock);
}

void uia_retain(uia_tree* t)
{
	(void)InterlockedIncrement(&t->refs);
}

/* The last reference goes after the window has detached the tree, which gave its generation back on the loop's
   thread. */
void uia_release(uia_tree* t)
{
	if (InterlockedDecrement(&t->refs) != 0)
	{
		return;
	}
	uia_heap_free(t);
}

HWND uia_window(const uia_tree* t)
{
	return t->hwnd;
}

dd_status uia_post(const uia_tree* t, const ui_action* action)
{
	return pf_access_post(t->key, action);
}

uia_el* uia_root_el(uia_tree* t)
{
	uia_lock(t);
	if (t->alive && t->root == NULL)
	{
		t->root = uia_el_new(t, 0, true);
	}
	uia_el* root = t->alive ? t->root : NULL;
	uia_unlock(t);
	return root;
}

bool uia_alive(const uia_tree* t)
{
	return t->alive;
}

static uia_node* node_in(const uia_gen* g, uia_id id)
{
	uint32_t lo = 0;
	uint32_t hi = id != 0 ? g->count : 0;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2;
		if (g->slots[mid].id == id)
		{
			return &g->nodes[g->slots[mid].index];
		}
		if (g->slots[mid].id < id)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return NULL;
}

const uia_node* uia_find(const uia_tree* t, uia_id id)
{
	return t->alive && t->has_gen ? node_in(&t->gen, id) : NULL;
}

uia_id uia_root_child(const uia_tree* t, bool last)
{
	if (!t->alive || !t->has_gen)
	{
		return 0;
	}
	return last ? t->gen.top.last_child : t->gen.top.first_child;
}

uia_id uia_hit(const uia_tree* t, ld_point at)
{
	uia_id found = 0;
	if (!t->alive || !t->has_gen)
	{
		return 0;
	}
	/* The deepest, the last in tree order, of those under the point. */
	for (uint32_t i = 0; i < t->gen.count; ++i)
	{
		const uia_node* n = &t->gen.nodes[i];
		if (at.x >= n->bounds.left && at.x < n->bounds.right && at.y >= n->bounds.top && at.y < n->bounds.bottom)
		{
			found = n->id;
		}
	}
	return found;
}

uia_id uia_focused(const uia_tree* t)
{
	return t->alive && t->has_gen ? t->gen.focus : 0;
}

bool uia_has_focus(const uia_tree* t, const uia_node* n)
{
	return t->has_gen && n->id == t->gen.focus;
}

BSTR uia_bstr(dd_string text)
{
	const int wide = text.len != 0 ? MultiByteToWideChar(CP_UTF8, 0, (LPCCH)text.p, (int)text.len, NULL, 0) : 0;
	BSTR out = SysAllocStringLen(NULL, (UINT)wide);
	if (out != NULL && wide != 0)
	{
		(void)MultiByteToWideChar(CP_UTF8, 0, (LPCCH)text.p, (int)text.len, out, wide);
	}
	return out;
}

/* ---- Generations ------------------------------------------------------------------------------------------------- */

static uint64_t mix(uint64_t h, uint64_t v)
{
	for (int i = 0; i < 8; ++i)
	{
		h ^= (v >> (i * 8)) & 0xFFu;
		h *= UINT64_C(1099511628211);
	}
	return h;
}

static uia_id node_id(const ui_snapshot_node* s)
{
	uint64_t h = UINT64_C(1469598103934665603);
	h = mix(h, s->surface);
	h = mix(h, s->view);
	h = mix(h, s->id);
	h = mix(h, s->key);
	h = mix(h, s->role);
	h = mix(h, s->command);
	return h != 0 ? h : 1;
}

/* Whether slot a sorts before b: by id, and two that name the same thing by their place in the snapshot. */
static bool slot_before(uia_slot a, uia_slot b)
{
	return a.id < b.id || (a.id == b.id && a.index < b.index);
}

/* The heap of the generation's first end slots made whole again below root. */
static void sift_down(uia_gen* g, uint32_t root, uint32_t end)
{
	for (;;)
	{
		const uint64_t left = (uint64_t)root * 2 + 1;
		if (left >= end)
		{
			return;
		}
		uint32_t child = (uint32_t)left;
		if (child + 1 < end && slot_before(g->slots[child], g->slots[child + 1]))
		{
			++child;
		}
		if (!slot_before(g->slots[root], g->slots[child]))
		{
			return;
		}
		const uia_slot swap = g->slots[root];
		g->slots[root] = g->slots[child];
		g->slots[child] = swap;
		root = child;
	}
}

/* The generation's slots in the order slot_before says: a heap sort, which needs no memory and no recursion. */
static void sort_slots(uia_gen* g)
{
	const uint32_t n = g->count;
	for (uint32_t start = n / 2; start > 0; --start)
	{
		sift_down(g, start - 1, n);
	}
	for (uint32_t end = n; end > 1; --end)
	{
		const uia_slot swap = g->slots[0];
		g->slots[0] = g->slots[end - 1];
		g->slots[end - 1] = swap;
		sift_down(g, 0, end - 1);
	}
}

/* Adds a child at the end of its parent's children, in the order the snapshot gave. */
static void append_child(uia_gen* g, uia_node* parent, uia_node* child)
{
	child->prev = parent->last_child;
	child->next = 0;
	uia_node* last = parent->last_child != 0 ? node_in(g, parent->last_child) : NULL;
	if (last != NULL)
	{
		last->next = child->id;
	}
	else
	{
		parent->first_child = child->id;
	}
	parent->last_child = child->id;
}

/* Gives back a generation and the snapshot it holds: the loop's thread. */
static void gen_free(uia_gen* g)
{
	dd_arena_free(&g->arena);
	const dd_allocator* alloc = pf_core_alloc();
	if (g->snapshot != NULL && alloc != NULL)
	{
		dd_block_free(&g->snapshot->block, alloc);
	}
	memset(g, 0, sizeof *g);
}

/* A generation of the snapshot, which it holds from now on: its nodes linked by id, their bounds moved from the pixels
   of the surface each is on to the window's. */
static dd_status gen_build(pf_native* native, const ui_snapshot* snapshot, uia_gen* g)
{
	memset(g, 0, sizeof *g);
	g->snapshot = snapshot;
	win_arena(&g->arena, ACCESS_GEN_CHUNK);
	const ui_snapshot_node_list list = ui_snapshot_nodes(snapshot);
	const ui_snapshot_node* records = list.p;
	const size_t count = list.len;
	if (count > UINT32_MAX / 2)
	{
		gen_free(g);
		return DD_LIMIT;
	}
	g->count = (uint32_t)count;
	if (g->count != 0)
	{
		g->nodes = (uia_node*)dd_arena_array(&g->arena, g->count, sizeof(uia_node), _Alignof(uia_node));
		g->slots = (uia_slot*)dd_arena_array(&g->arena, g->count, sizeof(uia_slot), _Alignof(uia_slot));
		if (g->nodes == NULL || g->slots == NULL)
		{
			gen_free(g);
			return DD_NO_MEMORY;
		}
	}
	for (uint32_t i = 0; i < g->count; ++i)
	{
		const ui_snapshot_node* s = &records[i];
		uia_node* n = &g->nodes[i];
		n->id = node_id(s);
		n->role = s->role;
		n->state = s->state;
		n->actions = s->actions;
		n->view = s->view;
		n->control = s->id;
		n->key = s->key;
		n->command = s->command;
		const ld_point origin = pf_core_surface_origin(native->window, s->surface);
		n->bounds.left = origin.x + s->x;
		n->bounds.top = origin.y + s->y;
		n->bounds.right = n->bounds.left + (s->width > 0 ? s->width : 0);
		n->bounds.bottom = n->bounds.top + (s->height > 0 ? s->height : 0);
		n->name = ui_snapshot_string(snapshot, s->name);
		n->value = ui_snapshot_string(snapshot, s->text);
		n->hint = ui_snapshot_string(snapshot, s->hint);
		n->number = s->value;
		n->number_min = s->min;
		n->number_max = s->max;
		g->slots[i].id = n->id;
		g->slots[i].index = i;
	}
	if (g->count > 1)
	{
		sort_slots(g);
		/* Two nodes that name the same thing are told apart by their place, which is as stable as anything they
		   have. */
		bool moved = false;
		for (uint32_t k = 1; k < g->count; ++k)
		{
			if (g->slots[k].id != g->slots[k - 1].id)
			{
				continue;
			}
			const uint32_t index = g->slots[k].index;
			uia_id id = mix(g->slots[k].id, (uint64_t)index + 1);
			if (id == 0)
			{
				id = 1;
			}
			g->nodes[index].id = id;
			g->slots[k].id = id;
			moved = true;
		}
		if (moved)
		{
			sort_slots(g);
		}
	}
	for (uint32_t i = 0; i < g->count; ++i)
	{
		uia_node* n = &g->nodes[i];
		const uint32_t parent_index = records[i].parent;
		uia_node* parent = parent_index < i ? &g->nodes[parent_index] : NULL;
		n->parent = parent != NULL ? parent->id : 0;
		append_child(g, parent != NULL ? parent : &g->top, n);
	}
	g->focus = snapshot->focus < g->count ? g->nodes[snapshot->focus].id : 0;
	return DD_OK;
}

/* ---- Events ------------------------------------------------------------------------------------------------------ */

/* The element of an id, a new reference, or the tree's root for 0, which the tree keeps: under the lock. */
static uia_el* element_for(uia_tree* t, const uia_gen* g, uia_id id)
{
	if (id == 0)
	{
		if (t->root != NULL)
		{
			uia_el_addref(t->root);
		}
		return t->root;
	}
	return node_in(g, id) != NULL ? uia_el_new(t, id, false) : NULL;
}

static bool structure_event(uia_event* e, uia_tree* t, const uia_gen* g, uia_id parent, int32_t type, uia_id child,
                            bool has_child)
{
	uia_el* element = element_for(t, g, parent);
	if (element == NULL)
	{
		return false;
	}
	memset(e, 0, sizeof *e);
	e->element = element;
	e->structure = true;
	e->kind = type;
	if (has_child)
	{
		e->runtime = uia_runtime_id(child);
	}
	return true;
}

static bool property_event(uia_event* e, uia_tree* t, const uia_gen* g, uia_id id, long property)
{
	uia_el* element = element_for(t, g, id);
	if (element == NULL)
	{
		return false;
	}
	memset(e, 0, sizeof *e);
	e->element = element;
	e->kind = (int32_t)property;
	return true;
}

static void set_bstr(VARIANT* v, dd_string text)
{
	BSTR b = uia_bstr(text);
	if (b == NULL)
	{
		return;
	}
	v->vt = VT_BSTR;
	v->bstrVal = b;
}

static void set_bool(VARIANT* v, bool b)
{
	v->vt = VT_BOOL;
	v->boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
}

static void set_i4(VARIANT* v, long x)
{
	v->vt = VT_I4;
	v->lVal = x;
}

static void set_r8(VARIANT* v, double x)
{
	v->vt = VT_R8;
	v->dblVal = x;
}

/* What a node that is in both generations raises: its place, its name, its value and its state. */
static size_t node_events(uia_event* out, uia_tree* t, const uia_gen* after, const uia_node* was, const uia_node* now)
{
	size_t n = 0;
	if (was->parent != now->parent &&
	    structure_event(&out[n], t, after, now->parent, ACCESS_CHILDREN_INVALIDATED, 0, false))
	{
		++n;
	}
	if (!dd_string_eq(was->name, now->name) && property_event(&out[n], t, after, now->id, ACCESS_PROP_NAME))
	{
		set_bstr(&out[n].old_value, was->name);
		set_bstr(&out[n].new_value, now->name);
		++n;
	}
	if (uia_has_range(now->role))
	{
		if (was->number != now->number && property_event(&out[n], t, after, now->id, ACCESS_PROP_RANGE_VALUE_VALUE))
		{
			set_r8(&out[n].old_value, was->number);
			set_r8(&out[n].new_value, now->number);
			++n;
		}
	}
	else if (uia_has_value(now->role) && !dd_string_eq(was->value, now->value) &&
	         property_event(&out[n], t, after, now->id, ACCESS_PROP_VALUE_VALUE))
	{
		set_bstr(&out[n].old_value, was->value);
		set_bstr(&out[n].new_value, now->value);
		++n;
	}
	const uint64_t diff = was->state ^ now->state;
	if ((diff & UI_STATE_DISABLED) != 0 && property_event(&out[n], t, after, now->id, ACCESS_PROP_IS_ENABLED))
	{
		set_bool(&out[n].old_value, (was->state & UI_STATE_DISABLED) == 0);
		set_bool(&out[n].new_value, (now->state & UI_STATE_DISABLED) == 0);
		++n;
	}
	if ((diff & UI_STATE_CHECKED) != 0 && (now->state & UI_STATE_CHECKABLE) != 0 &&
	    property_event(&out[n], t, after, now->id, ACCESS_PROP_TOGGLE_TOGGLE_STATE))
	{
		set_i4(&out[n].old_value, (was->state & UI_STATE_CHECKED) != 0 ? ACCESS_TOGGLE_ON : ACCESS_TOGGLE_OFF);
		set_i4(&out[n].new_value, (now->state & UI_STATE_CHECKED) != 0 ? ACCESS_TOGGLE_ON : ACCESS_TOGGLE_OFF);
		++n;
	}
	return n;
}

/* What differs between two generations, under the lock. A tree that has not been seen yet (before is null) has only its
   children invalidated, for a client that asked for them before the first snapshot. */
static size_t collect_events(uia_tree* t, const uia_gen* before, const uia_gen* after, const uia_event_slice events)
{
	uia_event* const out = events.p;
	const size_t cap = events.len;
	size_t n = 0;
	if (before == NULL)
	{
		if (cap != 0 && structure_event(&out[0], t, after, 0, ACCESS_CHILDREN_INVALIDATED, 0, false))
		{
			n = 1;
		}
		return n;
	}
	for (uint32_t i = 0; i < after->count && cap - n >= ACCESS_EVENTS_PER_NODE; ++i)
	{
		const uia_node* now = &after->nodes[i];
		const uia_node* was = node_in(before, now->id);
		if (was == NULL)
		{
			/* A child of a node that is new itself is in what that node's addition says. */
			if ((now->parent == 0 || node_in(before, now->parent) != NULL) &&
			    structure_event(&out[n], t, after, now->parent, ACCESS_CHILD_ADDED, now->id, true))
			{
				++n;
			}
			continue;
		}
		n += node_events(&out[n], t, after, was, now);
	}
	for (uint32_t i = 0; i < before->count && n < cap; ++i)
	{
		const uia_node* was = &before->nodes[i];
		if (node_in(after, was->id) != NULL)
		{
			continue;
		}
		if ((was->parent == 0 || node_in(after, was->parent) != NULL) &&
		    structure_event(&out[n], t, after, was->parent, ACCESS_CHILD_REMOVED, was->id, true))
		{
			++n;
		}
	}
	if (before->focus != after->focus && cap - n >= 3)
	{
		if (before->focus != 0 && node_in(after, before->focus) != NULL &&
		    property_event(&out[n], t, after, before->focus, ACCESS_PROP_HAS_KEYBOARD_FOCUS))
		{
			set_bool(&out[n].old_value, true);
			set_bool(&out[n].new_value, false);
			++n;
		}
		if (after->focus != 0 && property_event(&out[n], t, after, after->focus, ACCESS_PROP_HAS_KEYBOARD_FOCUS))
		{
			set_bool(&out[n].old_value, false);
			set_bool(&out[n].new_value, true);
			++n;
			uia_el* element = element_for(t, after, after->focus);
			if (element != NULL)
			{
				memset(&out[n], 0, sizeof out[n]);
				out[n].element = element;
				out[n].focus = true;
				++n;
			}
		}
	}
	return n;
}

/* Raises an event, gives its values and element back: called with the lock let go, since a client may call the tree
   while an event is raised. */
static void raise_event(uia_event* e)
{
	if (e->focus)
	{
		uia_el_raise_focus(e->element);
	}
	else if (e->structure)
	{
		uia_el_raise_structure(e->element, (access_structure)e->kind, e->runtime);
	}
	else
	{
		uia_el_raise_property(e->element, e->kind, e->old_value, e->new_value);
	}
	VariantClear(&e->old_value);
	VariantClear(&e->new_value);
	uia_el_release(e->element);
}

/* ---- The window's tree ------------------------------------------------------------------------------------------- */

static uia_tree* tree_of(pf_native* native)
{
	if (native->uia != NULL)
	{
		return (uia_tree*)native->uia;
	}
	uia_tree* t = (uia_tree*)uia_heap_alloc(sizeof *t);
	if (t == NULL)
	{
		return NULL;
	}
	t->refs = 1;
	t->key = pf_core_window_key(native->window);
	t->hwnd = native->hwnd;
	t->alive = true;
	native->uia = t;
	return t;
}

LRESULT win_access_get_object(pf_native* native, WPARAM wparam, LPARAM lparam)
{
	if (!uia_is_root_object(lparam))
	{
		return 0;
	}
	uia_tree* t = tree_of(native);
	if (t == NULL)
	{
		return 0;
	}
	native->accessibility_wanted = true;
	uia_el* root = uia_root_el(t);
	if (root == NULL)
	{
		return 0;
	}
	return uia_el_return(native->hwnd, wparam, lparam, root);
}

void win_access_detach(pf_native* native)
{
	native->accessibility_wanted = false;
	uia_tree* t = (uia_tree*)native->uia;
	native->uia = NULL;
	if (t == NULL)
	{
		return;
	}

	uia_lock(t);
	t->alive = false;
	uia_el* root = t->root;
	t->root = NULL;
	uia_gen old;
	memset(&old, 0, sizeof old);
	const bool had = t->has_gen;
	if (had)
	{
		old = t->gen;
		memset(&t->gen, 0, sizeof t->gen);
		t->has_gen = false;
	}
	uia_unlock(t);
	if (had)
	{
		gen_free(&old);
	}

	if (root != NULL)
	{
		uia_el_disconnect(root);
		uia_el_release(root);
	}
	uia_forget(uia_window(t));
	uia_release(t);
}

void pf_native_accessibility_update(pf_native* native, const ui_snapshot* snapshot)
{
	uia_tree* t = tree_of(native);
	if (t == NULL)
	{
		const dd_allocator* alloc = pf_core_alloc();
		if (alloc != NULL)
		{
			dd_block_free(&snapshot->block, alloc);
		}
		return;
	}
	uia_gen next;
	if (gen_build(native, snapshot, &next) != DD_OK)
	{
		return;
	}

	dd_arena scratch;
	win_arena(&scratch, ACCESS_SCRATCH_CHUNK);
	uia_event_slice events = {NULL, 0};
	if (uia_listening())
	{
		uint32_t before_count = 0;
		uia_lock(t);
		before_count = t->has_gen ? t->gen.count : 0;
		uia_unlock(t);
		const size_t cap = (size_t)next.count * ACCESS_EVENTS_PER_NODE + before_count + 4;
		events.p = (uia_event*)dd_arena_array(&scratch, cap, sizeof(uia_event), _Alignof(uia_event));
		events.len = events.p != NULL ? cap : 0;
	}

	uia_lock(t);
	if (!t->alive)
	{
		uia_unlock(t);
		gen_free(&next);
		dd_arena_free(&scratch);
		return;
	}
	const bool had = t->has_gen;
	size_t count = 0;
	if (events.p != NULL && t->root != NULL)
	{
		count = collect_events(t, had ? &t->gen : NULL, &next, events);
	}
	uia_gen old = t->gen;
	t->gen = next;
	t->has_gen = true;
	uia_unlock(t);

	for (size_t i = 0; i < count; ++i)
	{
		raise_event(&events.p[i]);
	}
	if (had)
	{
		gen_free(&old);
	}
	dd_arena_free(&scratch);
}

void pf_native_accessibility_changed(pf_native* native, uint32_t change, uint32_t view, uint32_t id, uint64_t item)
{
	/* What changed reaches clients from the snapshot the loop hands over next, which this change makes it take: the
	   events are raised from the difference of the two, so the change itself says nothing more. */
	(void)native;
	(void)change;
	(void)view;
	(void)id;
	(void)item;
}

uint32_t win_access_caps(void)
{
	return PF_CAP_ACCESSIBILITY;
}
