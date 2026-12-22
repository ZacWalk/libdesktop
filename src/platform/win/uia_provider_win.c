// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the UI Automation provider's COM objects, in C. An element is one struct whose members are the interfaces a
// client calls through, each with its own vtable. Every call reads the tree under its lock (access_win.c) and answers
// from the generation it finds there, by id, so an element that has gone answers UIA_E_ELEMENTNOTAVAILABLE. An action
// is posted to the window as the ui_action that names the node and never run in the call, and an element's focus is
// asked of its window the same way. Elements are the process heap's, since a client releases them on its own threads.
// It is fenced: it calls the system.

#define CONST_VTABLE
#define COBJMACROS
#include "access_win.h"

#include <objbase.h>
#include <oleauto.h>

/* The provider's interfaces and the calls that raise its events. UIAutomationCore.h's one constant is a const object,
   which in C has external linkage: taking its module as defined leaves it to whatever else in the program includes the
   header, so that the program links. */
#define __UIA_OtherConstants_MODULE_DEFINED__
#include <UIAutomationCore.h>
#include <UIAutomationCoreApi.h>

#include <math.h>
#include <stddef.h>
#include <string.h>

struct uia_el
{
	IRawElementProviderSimple simple;
	IRawElementProviderFragment fragment;
	IRawElementProviderFragmentRoot fragment_root;
	IInvokeProvider invoke;
	IToggleProvider toggle;
	IValueProvider value;
	IRangeValueProvider range;
	LONG refs;
	uia_tree* tree; /* a reference: the tree outlives every element */
	uia_id id;      /* 0 for the root */
	bool is_root;
};

/* The element one of whose interfaces iface is, member bytes into it. */
static uia_el* el_of(void* iface, size_t member)
{
	return (uia_el*)(void*)((uint8_t*)iface - member);
}

bool uia_has_value(uint32_t role)
{
	return role == UI_ROLE_EDIT || role == UI_ROLE_COMBO_BOX;
}

bool uia_has_range(uint32_t role)
{
	return role == UI_ROLE_SLIDER || role == UI_ROLE_PROGRESS || role == UI_ROLE_SPIN_BOX;
}

static bool settable_range(const uia_node* n)
{
	return (n->actions & UI_CAN_SET_VALUE) != 0 && (n->state & UI_STATE_READ_ONLY) == 0;
}

static bool is_iid(REFIID riid, const IID* want)
{
	return memcmp(riid, want, sizeof(IID)) == 0;
}

static HRESULT post_status(dd_status status)
{
	return status == DD_OK ? S_OK : E_FAIL;
}

/* An action on a node, as ui_window_act names it: its view, its control and its record. */
static ui_action action_on(const uia_node* n, uint32_t kind)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = UI_VIA_ACCESS;
	a.view = n->view;
	a.id = n->control;
	a.key = n->key;
	a.command = n->control == 0 ? n->command : 0;
	return a;
}

static void bool_variant(VARIANT* v, bool b)
{
	v->vt = VT_BOOL;
	v->boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
}

static long control_type_of(const uia_node* n)
{
	switch ((ui_role)n->role)
	{
	case UI_ROLE_WINDOW:
	case UI_ROLE_DIALOG: return ACCESS_CONTROL_WINDOW;
	case UI_ROLE_NONE:
	case UI_ROLE_PANE:
	case UI_ROLE_SCROLL_PANE: return ACCESS_CONTROL_PANE;
	case UI_ROLE_GROUP:
	case UI_ROLE_SECTION:
	case UI_ROLE_FORM:
	case UI_ROLE_RADIO_GROUP: return ACCESS_CONTROL_GROUP;
	case UI_ROLE_TEXT:
	case UI_ROLE_HEADING:
	case UI_ROLE_CELL: return ACCESS_CONTROL_TEXT;
	case UI_ROLE_LINK: return ACCESS_CONTROL_HYPERLINK;
	case UI_ROLE_IMAGE:
	case UI_ROLE_VIDEO:
	case UI_ROLE_CANVAS:
	case UI_ROLE_CHART: return ACCESS_CONTROL_IMAGE;
	case UI_ROLE_SEPARATOR:
	case UI_ROLE_SPLITTER: return ACCESS_CONTROL_SEPARATOR;
	case UI_ROLE_BUTTON:
	case UI_ROLE_TOGGLE_BUTTON:
	case UI_ROLE_MENU_BUTTON:
	case UI_ROLE_COLOR_WELL: return ACCESS_CONTROL_BUTTON;
	case UI_ROLE_SPLIT_BUTTON: return ACCESS_CONTROL_SPLIT_BUTTON;
	case UI_ROLE_CHECK_BOX:
	case UI_ROLE_SWITCH: return ACCESS_CONTROL_CHECK_BOX;
	case UI_ROLE_RADIO: return ACCESS_CONTROL_RADIO_BUTTON;
	case UI_ROLE_SLIDER: return ACCESS_CONTROL_SLIDER;
	case UI_ROLE_PROGRESS: return ACCESS_CONTROL_PROGRESS_BAR;
	case UI_ROLE_EDIT: return ACCESS_CONTROL_EDIT;
	case UI_ROLE_SPIN_BOX: return ACCESS_CONTROL_SPINNER;
	case UI_ROLE_COMBO_BOX: return ACCESS_CONTROL_COMBO_BOX;
	case UI_ROLE_TAB_LIST: return ACCESS_CONTROL_TAB;
	case UI_ROLE_TAB: return ACCESS_CONTROL_TAB_ITEM;
	case UI_ROLE_BREADCRUMB:
	case UI_ROLE_TOOLBAR: return ACCESS_CONTROL_TOOL_BAR;
	case UI_ROLE_MENU_BAR: return ACCESS_CONTROL_MENU_BAR;
	case UI_ROLE_MENU: return ACCESS_CONTROL_MENU;
	case UI_ROLE_MENU_ITEM: return ACCESS_CONTROL_MENU_ITEM;
	case UI_ROLE_LIST: return ACCESS_CONTROL_LIST;
	case UI_ROLE_LIST_ITEM: return ACCESS_CONTROL_LIST_ITEM;
	case UI_ROLE_TABLE: return ACCESS_CONTROL_TABLE;
	case UI_ROLE_ROW: return ACCESS_CONTROL_DATA_ITEM;
	case UI_ROLE_COLUMN_HEADER: return ACCESS_CONTROL_HEADER_ITEM;
	case UI_ROLE_TREE: return ACCESS_CONTROL_TREE;
	case UI_ROLE_TREE_ITEM: return ACCESS_CONTROL_TREE_ITEM;
	case UI_ROLE_DOCUMENT: return ACCESS_CONTROL_DOCUMENT;
	case UI_ROLE_TOOLTIP: return ACCESS_CONTROL_TOOL_TIP;
	case UI_ROLE_CAPTION: return ACCESS_CONTROL_TITLE_BAR;
	}
	return ACCESS_CONTROL_PANE;
}
static HRESULT root_property(PROPERTYID prop, VARIANT* out)
{
	if (prop == ACCESS_PROP_CONTROL_TYPE)
	{
		out->vt = VT_I4;
		out->lVal = ACCESS_CONTROL_WINDOW;
	}
	else if (prop == ACCESS_PROP_IS_CONTENT_ELEMENT || prop == ACCESS_PROP_IS_CONTROL_ELEMENT)
	{
		bool_variant(out, true);
	}
	return S_OK;
}

static HRESULT node_property(const uia_tree* t, const uia_node* n, PROPERTYID prop, VARIANT* out)
{
	if (prop == ACCESS_PROP_CONTROL_TYPE)
	{
		out->vt = VT_I4;
		out->lVal = control_type_of(n);
	}
	else if (prop == ACCESS_PROP_NAME)
	{
		BSTR text = uia_bstr(n->name);
		if (text == NULL)
		{
			return E_OUTOFMEMORY;
		}
		out->vt = VT_BSTR;
		out->bstrVal = text;
	}
	else if (prop == ACCESS_PROP_IS_ENABLED)
	{
		bool_variant(out, (n->state & UI_STATE_DISABLED) == 0);
	}
	else if (prop == ACCESS_PROP_IS_KEYBOARD_FOCUSABLE)
	{
		bool_variant(out, (n->state & UI_STATE_FOCUSABLE) != 0);
	}
	else if (prop == ACCESS_PROP_HAS_KEYBOARD_FOCUS)
	{
		bool_variant(out, uia_has_focus(t, n));
	}
	else if (prop == ACCESS_PROP_HELP_TEXT && n->hint.len != 0)
	{
		BSTR text = uia_bstr(n->hint);
		if (text == NULL)
		{
			return E_OUTOFMEMORY;
		}
		out->vt = VT_BSTR;
		out->bstrVal = text;
	}
	else if (prop == ACCESS_PROP_IS_PASSWORD)
	{
		bool_variant(out, (n->state & UI_STATE_PASSWORD) != 0);
	}
	else if (prop == ACCESS_PROP_IS_CONTENT_ELEMENT || prop == ACCESS_PROP_IS_CONTROL_ELEMENT)
	{
		bool_variant(out, true);
	}
	return S_OK;
}

static ULONG el_addref(uia_el* e)
{
	return (ULONG)InterlockedIncrement(&e->refs);
}

static ULONG el_release(uia_el* e)
{
	const LONG count = InterlockedDecrement(&e->refs);
	if (count == 0)
	{
		uia_tree* tree = e->tree;
		uia_heap_free(e);
		uia_release(tree);
	}
	return (ULONG)count;
}

static HRESULT el_query(uia_el* e, REFIID riid, void** out)
{
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;
	void* found = NULL;
	if (is_iid(riid, &IID_IUnknown) || is_iid(riid, &IID_IRawElementProviderSimple))
	{
		found = &e->simple;
	}
	else if (is_iid(riid, &IID_IRawElementProviderFragment))
	{
		found = &e->fragment;
	}
	else if (e->is_root && is_iid(riid, &IID_IRawElementProviderFragmentRoot))
	{
		found = &e->fragment_root;
	}
	else if (!e->is_root && is_iid(riid, &IID_IInvokeProvider))
	{
		found = &e->invoke;
	}
	else if (!e->is_root && is_iid(riid, &IID_IToggleProvider))
	{
		found = &e->toggle;
	}
	else if (!e->is_root && is_iid(riid, &IID_IValueProvider))
	{
		found = &e->value;
	}
	else if (!e->is_root && is_iid(riid, &IID_IRangeValueProvider))
	{
		found = &e->range;
	}
	if (found == NULL)
	{
		return E_NOINTERFACE;
	}
	(void)el_addref(e);
	*out = found;
	return S_OK;
}

/* A reference to the element of an id, or to the root for 0: what a navigation or a search answers. */
static uia_el* element_ref(uia_tree* t, uia_id id)
{
	if (id != 0)
	{
		return uia_el_new(t, id, false);
	}
	return uia_root_el(t);
}

static HRESULT STDMETHODCALLTYPE simple_QueryInterface(IRawElementProviderSimple* This, REFIID riid, void** out)
{
	return el_query(el_of(This, offsetof(uia_el, simple)), riid, out);
}

static ULONG STDMETHODCALLTYPE simple_AddRef(IRawElementProviderSimple* This)
{
	return el_addref(el_of(This, offsetof(uia_el, simple)));
}

static ULONG STDMETHODCALLTYPE simple_Release(IRawElementProviderSimple* This)
{
	return el_release(el_of(This, offsetof(uia_el, simple)));
}

static HRESULT STDMETHODCALLTYPE fragment_QueryInterface(IRawElementProviderFragment* This, REFIID riid, void** out)
{
	return el_query(el_of(This, offsetof(uia_el, fragment)), riid, out);
}

static ULONG STDMETHODCALLTYPE fragment_AddRef(IRawElementProviderFragment* This)
{
	return el_addref(el_of(This, offsetof(uia_el, fragment)));
}

static ULONG STDMETHODCALLTYPE fragment_Release(IRawElementProviderFragment* This)
{
	return el_release(el_of(This, offsetof(uia_el, fragment)));
}

static HRESULT STDMETHODCALLTYPE fragment_root_QueryInterface(IRawElementProviderFragmentRoot* This, REFIID riid,
                                                              void** out)
{
	return el_query(el_of(This, offsetof(uia_el, fragment_root)), riid, out);
}

static ULONG STDMETHODCALLTYPE fragment_root_AddRef(IRawElementProviderFragmentRoot* This)
{
	return el_addref(el_of(This, offsetof(uia_el, fragment_root)));
}

static ULONG STDMETHODCALLTYPE fragment_root_Release(IRawElementProviderFragmentRoot* This)
{
	return el_release(el_of(This, offsetof(uia_el, fragment_root)));
}

static HRESULT STDMETHODCALLTYPE invoke_QueryInterface(IInvokeProvider* This, REFIID riid, void** out)
{
	return el_query(el_of(This, offsetof(uia_el, invoke)), riid, out);
}

static ULONG STDMETHODCALLTYPE invoke_AddRef(IInvokeProvider* This)
{
	return el_addref(el_of(This, offsetof(uia_el, invoke)));
}

static ULONG STDMETHODCALLTYPE invoke_Release(IInvokeProvider* This)
{
	return el_release(el_of(This, offsetof(uia_el, invoke)));
}

static HRESULT STDMETHODCALLTYPE toggle_QueryInterface(IToggleProvider* This, REFIID riid, void** out)
{
	return el_query(el_of(This, offsetof(uia_el, toggle)), riid, out);
}

static ULONG STDMETHODCALLTYPE toggle_AddRef(IToggleProvider* This)
{
	return el_addref(el_of(This, offsetof(uia_el, toggle)));
}

static ULONG STDMETHODCALLTYPE toggle_Release(IToggleProvider* This)
{
	return el_release(el_of(This, offsetof(uia_el, toggle)));
}

static HRESULT STDMETHODCALLTYPE value_QueryInterface(IValueProvider* This, REFIID riid, void** out)
{
	return el_query(el_of(This, offsetof(uia_el, value)), riid, out);
}

static ULONG STDMETHODCALLTYPE value_AddRef(IValueProvider* This)
{
	return el_addref(el_of(This, offsetof(uia_el, value)));
}

static ULONG STDMETHODCALLTYPE value_Release(IValueProvider* This)
{
	return el_release(el_of(This, offsetof(uia_el, value)));
}

static HRESULT STDMETHODCALLTYPE range_QueryInterface(IRangeValueProvider* This, REFIID riid, void** out)
{
	return el_query(el_of(This, offsetof(uia_el, range)), riid, out);
}

static ULONG STDMETHODCALLTYPE range_AddRef(IRangeValueProvider* This)
{
	return el_addref(el_of(This, offsetof(uia_el, range)));
}

static ULONG STDMETHODCALLTYPE range_Release(IRangeValueProvider* This)
{
	return el_release(el_of(This, offsetof(uia_el, range)));
}

/* ---- IRawElementProviderSimple ----------------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE simple_get_ProviderOptions(IRawElementProviderSimple* This, enum ProviderOptions* out)
{
	(void)This;
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = (enum ProviderOptions)(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_GetPatternProvider(IRawElementProviderSimple* This, PATTERNID pattern,
                                                           IUnknown** out)
{
	uia_el* e = el_of(This, offsetof(uia_el, simple));
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;
	if (e->is_root)
	{
		return S_OK;
	}

	HRESULT hr = S_OK;
	void* iface = NULL;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else if (pattern == ACCESS_PATTERN_TOGGLE && (n->state & UI_STATE_CHECKABLE) != 0)
	{
		iface = &e->toggle;
	}
	/* A column heading's press sorts by the list's own rule, which the snapshot does not give: it is not invoked. */
	else if (pattern == ACCESS_PATTERN_INVOKE && (n->actions & UI_CAN_PRESS) != 0 &&
	         (n->state & UI_STATE_CHECKABLE) == 0)
	{
		iface = &e->invoke;
	}
	else if (pattern == ACCESS_PATTERN_VALUE && uia_has_value(n->role))
	{
		iface = &e->value;
	}
	else if (pattern == ACCESS_PATTERN_RANGE_VALUE && uia_has_range(n->role))
	{
		iface = &e->range;
	}
	if (iface != NULL)
	{
		(void)el_addref(e);
		*out = (IUnknown*)iface;
	}
	uia_unlock(e->tree);
	return hr;
}

static HRESULT STDMETHODCALLTYPE simple_GetPropertyValue(IRawElementProviderSimple* This, PROPERTYID prop, VARIANT* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, simple));
	if (out == NULL)
	{
		return E_POINTER;
	}
	VariantInit(out);
	if (e->is_root)
	{
		return root_property(prop, out);
	}

	HRESULT hr = S_OK;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else
	{
		hr = node_property(e->tree, n, prop, out);
	}
	uia_unlock(e->tree);
	return hr;
}

static HRESULT STDMETHODCALLTYPE simple_get_HostRawElementProvider(IRawElementProviderSimple* This,
                                                                   IRawElementProviderSimple** out)
{
	uia_el* e = el_of(This, offsetof(uia_el, simple));
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;
	if (!e->is_root)
	{
		return S_OK;
	}
	uia_lock(e->tree);
	const HWND hwnd = uia_alive(e->tree) ? uia_window(e->tree) : NULL;
	uia_unlock(e->tree);
	if (hwnd == NULL)
	{
		return UIA_E_ELEMENTNOTAVAILABLE;
	}
	return UiaHostProviderFromHwnd(hwnd, out);
}

/* ---- IRawElementProviderFragment --------------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE fragment_Navigate(IRawElementProviderFragment* This, enum NavigateDirection direction,
                                                   IRawElementProviderFragment** out)
{
	uia_el* e = el_of(This, offsetof(uia_el, fragment));
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;

	uia_id target = 0;
	bool found = false;
	HRESULT hr = S_OK;
	uia_lock(e->tree);
	if (e->is_root)
	{
		if (direction == NavigateDirection_FirstChild)
		{
			target = uia_root_child(e->tree, false);
		}
		else if (direction == NavigateDirection_LastChild)
		{
			target = uia_root_child(e->tree, true);
		}
		found = target != 0;
	}
	else
	{
		const uia_node* n = uia_find(e->tree, e->id);
		if (n == NULL)
		{
			hr = UIA_E_ELEMENTNOTAVAILABLE;
		}
		else if (direction == NavigateDirection_Parent)
		{
			target = n->parent;
			found = true;
		}
		else if (direction == NavigateDirection_FirstChild)
		{
			target = n->first_child;
		}
		else if (direction == NavigateDirection_LastChild)
		{
			target = n->last_child;
		}
		else if (direction == NavigateDirection_NextSibling)
		{
			target = n->next;
		}
		else if (direction == NavigateDirection_PreviousSibling)
		{
			target = n->prev;
		}
		if (n != NULL && direction != NavigateDirection_Parent)
		{
			found = target != 0;
		}
	}
	uia_unlock(e->tree);
	if (hr != S_OK || !found)
	{
		return hr;
	}

	uia_el* next = element_ref(e->tree, target);
	if (next != NULL)
	{
		*out = &next->fragment;
	}
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE fragment_GetRuntimeId(IRawElementProviderFragment* This, SAFEARRAY** out)
{
	uia_el* e = el_of(This, offsetof(uia_el, fragment));
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;
	if (e->is_root)
	{
		return S_OK;
	}

	uia_runtime ids = uia_runtime_id(e->id);
	SAFEARRAY* array = SafeArrayCreateVector(VT_I4, 0, (ULONG)ids.count);
	if (array == NULL)
	{
		return E_OUTOFMEMORY;
	}
	for (LONG i = 0; i < ids.count; ++i)
	{
		(void)SafeArrayPutElement(array, &i, &ids.part[i]);
	}
	*out = array;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE fragment_get_BoundingRectangle(IRawElementProviderFragment* This, struct UiaRect* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, fragment));
	if (out == NULL)
	{
		return E_POINTER;
	}
	memset(out, 0, sizeof *out);

	if (e->is_root)
	{
		uia_lock(e->tree);
		const HWND hwnd = uia_alive(e->tree) ? uia_window(e->tree) : NULL;
		uia_unlock(e->tree);
		if (hwnd == NULL)
		{
			return UIA_E_ELEMENTNOTAVAILABLE;
		}
		RECT rc;
		if (GetWindowRect(hwnd, &rc))
		{
			out->left = rc.left;
			out->top = rc.top;
			out->width = rc.right - rc.left;
			out->height = rc.bottom - rc.top;
		}
		return S_OK;
	}

	ld_rect bounds = {0, 0, 0, 0};
	HWND hwnd = NULL;
	bool found = false;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n != NULL)
	{
		bounds = n->bounds;
		hwnd = uia_window(e->tree);
		found = true;
	}
	uia_unlock(e->tree);
	if (!found || hwnd == NULL)
	{
		return UIA_E_ELEMENTNOTAVAILABLE;
	}

	POINT origin = {bounds.left, bounds.top};
	if (ClientToScreen(hwnd, &origin))
	{
		out->left = origin.x;
		out->top = origin.y;
	}
	out->width = bounds.right > bounds.left ? bounds.right - bounds.left : 0;
	out->height = bounds.bottom > bounds.top ? bounds.bottom - bounds.top : 0;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE fragment_GetEmbeddedFragmentRoots(IRawElementProviderFragment* This, SAFEARRAY** out)
{
	(void)This;
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE fragment_SetFocus(IRawElementProviderFragment* This)
{
	uia_el* e = el_of(This, offsetof(uia_el, fragment));
	uia_tree* t = e->tree;
	ui_action a;
	memset(&a, 0, sizeof a);
	bool ok = false;
	uia_lock(t);
	if (e->is_root)
	{
		if (uia_alive(t))
		{
			a.kind = UI_DO_FOCUS;
			a.via = UI_VIA_ACCESS;
			ok = true;
		}
	}
	else
	{
		const uia_node* n = uia_find(t, e->id);
		if (n != NULL)
		{
			a = action_on(n, UI_DO_FOCUS);
			ok = true;
		}
	}
	uia_unlock(t);
	if (!ok)
	{
		return UIA_E_ELEMENTNOTAVAILABLE;
	}

	const dd_status status = uia_post(t, &a);
	return status == DD_NOT_FOUND ? UIA_E_ELEMENTNOTAVAILABLE : post_status(status);
}

static HRESULT STDMETHODCALLTYPE fragment_get_FragmentRoot(IRawElementProviderFragment* This,
                                                           IRawElementProviderFragmentRoot** out)
{
	uia_el* e = el_of(This, offsetof(uia_el, fragment));
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;
	uia_el* root = uia_root_el(e->tree);
	if (root == NULL)
	{
		return S_OK;
	}
	*out = &root->fragment_root;
	return S_OK;
}

/* ---- IRawElementProviderFragmentRoot ----------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE fragment_root_ElementProviderFromPoint(IRawElementProviderFragmentRoot* This, double x,
                                                                        double y, IRawElementProviderFragment** out)
{
	uia_el* e = el_of(This, offsetof(uia_el, fragment_root));
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;
	if (!isfinite(x) || !isfinite(y))
	{
		return S_OK;
	}

	uia_lock(e->tree);
	const HWND hwnd = uia_alive(e->tree) ? uia_window(e->tree) : NULL;
	uia_unlock(e->tree);
	if (hwnd == NULL)
	{
		return UIA_E_ELEMENTNOTAVAILABLE;
	}
	POINT screen = {(LONG)lround(x), (LONG)lround(y)};
	(void)ScreenToClient(hwnd, &screen);
	ld_point at;
	at.x = screen.x;
	at.y = screen.y;

	uia_lock(e->tree);
	const uia_id id = uia_hit(e->tree, at);
	uia_unlock(e->tree);
	uia_el* found = element_ref(e->tree, id);
	if (found != NULL)
	{
		*out = &found->fragment;
	}
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE fragment_root_GetFocus(IRawElementProviderFragmentRoot* This,
                                                        IRawElementProviderFragment** out)
{
	uia_el* e = el_of(This, offsetof(uia_el, fragment_root));
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;

	uia_lock(e->tree);
	const uia_id id = uia_focused(e->tree);
	uia_unlock(e->tree);
	uia_el* focused = element_ref(e->tree, id);
	if (focused != NULL)
	{
		*out = &focused->fragment;
	}
	return S_OK;
}

/* ---- The patterns: Invoke, Toggle and SelectionItem activate the node as a click on it would; Value and RangeValue
   set it ---- */

/* Asks the window's ui to press or toggle a node, as a click on it would. A toggle needs a checkable node, and an
   invoke one that presses. */
static HRESULT activate_node(uia_el* e, bool toggle)
{
	uia_tree* t = e->tree;
	HRESULT hr = S_OK;
	ui_action a;
	memset(&a, 0, sizeof a);
	uia_lock(t);
	const uia_node* n = uia_find(t, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else if ((n->state & UI_STATE_DISABLED) != 0)
	{
		hr = UIA_E_ELEMENTNOTENABLED;
	}
	else if (toggle ? (n->state & UI_STATE_CHECKABLE) == 0 : (n->actions & UI_CAN_PRESS) == 0)
	{
		hr = E_FAIL;
	}
	else
	{
		a = action_on(n, toggle ? UI_DO_TOGGLE : UI_DO_PRESS);
		/* A toggle with no number given goes to its other state. */
		a.number = -1.0;
	}
	uia_unlock(t);
	return hr != S_OK ? hr : post_status(uia_post(t, &a));
}
static HRESULT STDMETHODCALLTYPE invoke_Invoke(IInvokeProvider* This)
{
	return activate_node(el_of(This, offsetof(uia_el, invoke)), false);
}

static HRESULT STDMETHODCALLTYPE toggle_Toggle(IToggleProvider* This)
{
	return activate_node(el_of(This, offsetof(uia_el, toggle)), true);
}

static HRESULT STDMETHODCALLTYPE toggle_get_ToggleState(IToggleProvider* This, enum ToggleState* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, toggle));
	if (out == NULL)
	{
		return E_POINTER;
	}
	HRESULT hr = S_OK;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else
	{
		*out = (n->state & UI_STATE_CHECKED) != 0 ? ToggleState_On : ToggleState_Off;
	}
	uia_unlock(e->tree);
	return hr;
}

static HRESULT STDMETHODCALLTYPE value_SetValue(IValueProvider* This, LPCWSTR text)
{
	uia_el* e = el_of(This, offsetof(uia_el, value));
	const int wide = text != NULL ? (int)wcslen(text) : 0;
	const int bytes = wide != 0 ? WideCharToMultiByte(CP_UTF8, 0, text, wide, NULL, 0, NULL, NULL) : 0;
	/* A client's thread: the text is made on the process heap, and the mailbox copies it. */
	uint8_t* buffer = (uint8_t*)uia_heap_alloc((size_t)bytes + 1);
	if (buffer == NULL)
	{
		return E_OUTOFMEMORY;
	}
	if (bytes != 0)
	{
		(void)WideCharToMultiByte(CP_UTF8, 0, text, wide, (LPSTR)buffer, bytes, NULL, NULL);
	}

	uia_tree* t = e->tree;
	ui_action a;
	memset(&a, 0, sizeof a);
	HRESULT hr = S_OK;
	uia_lock(t);
	const uia_node* n = uia_find(t, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else if ((n->state & UI_STATE_DISABLED) != 0)
	{
		hr = UIA_E_ELEMENTNOTENABLED;
	}
	else if ((n->actions & UI_CAN_SET_TEXT) == 0 || (n->state & UI_STATE_READ_ONLY) != 0)
	{
		hr = UIA_E_NOTSUPPORTED;
	}
	else
	{
		a = action_on(n, UI_DO_SET_TEXT);
		a.text = dd_string_make(buffer, (size_t)bytes);
	}
	uia_unlock(t);

	if (hr == S_OK)
	{
		hr = post_status(uia_post(t, &a));
	}
	uia_heap_free(buffer);
	return hr;
}
static HRESULT STDMETHODCALLTYPE value_get_Value(IValueProvider* This, BSTR* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, value));
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = NULL;
	HRESULT hr = S_OK;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else
	{
		*out = uia_bstr(n->value);
		if (*out == NULL)
		{
			hr = E_OUTOFMEMORY;
		}
	}
	uia_unlock(e->tree);
	return hr;
}

static HRESULT STDMETHODCALLTYPE value_get_IsReadOnly(IValueProvider* This, BOOL* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, value));
	if (out == NULL)
	{
		return E_POINTER;
	}
	HRESULT hr = S_OK;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else
	{
		*out = (n->state & UI_STATE_READ_ONLY) != 0 || (n->actions & UI_CAN_SET_TEXT) == 0 ? TRUE : FALSE;
	}
	uia_unlock(e->tree);
	return hr;
}

/* Sets a slider's number, held to its range: the view hears it as the slider's own drag ends. */
static HRESULT post_range_value(uia_el* e, double number)
{
	uia_tree* t = e->tree;
	ui_action a;
	memset(&a, 0, sizeof a);
	HRESULT hr = S_OK;
	uia_lock(t);
	const uia_node* n = uia_find(t, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else if ((n->state & UI_STATE_DISABLED) != 0)
	{
		hr = UIA_E_ELEMENTNOTENABLED;
	}
	else if (!settable_range(n))
	{
		hr = UIA_E_NOTSUPPORTED;
	}
	else
	{
		const double lo = n->number_min;
		const double hi = n->number_max < lo ? lo : n->number_max;
		a = action_on(n, UI_DO_SET_VALUE);
		a.number = number < lo ? lo : (number > hi ? hi : number);
	}
	uia_unlock(t);
	if (hr != S_OK)
	{
		return hr;
	}
	return post_status(uia_post(t, &a));
}
static HRESULT STDMETHODCALLTYPE range_SetValue(IRangeValueProvider* This, double number)
{
	if (!isfinite(number))
	{
		return E_INVALIDARG;
	}
	return post_range_value(el_of(This, offsetof(uia_el, range)), number);
}

static HRESULT STDMETHODCALLTYPE range_get_Value(IRangeValueProvider* This, double* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, range));
	if (out == NULL)
	{
		return E_POINTER;
	}
	HRESULT hr = S_OK;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else
	{
		*out = n->number;
	}
	uia_unlock(e->tree);
	return hr;
}

static HRESULT STDMETHODCALLTYPE range_get_IsReadOnly(IRangeValueProvider* This, BOOL* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, range));
	if (out == NULL)
	{
		return E_POINTER;
	}
	HRESULT hr = S_OK;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else
	{
		*out = settable_range(n) ? FALSE : TRUE;
	}
	uia_unlock(e->tree);
	return hr;
}

static HRESULT STDMETHODCALLTYPE range_get_Maximum(IRangeValueProvider* This, double* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, range));
	if (out == NULL)
	{
		return E_POINTER;
	}
	HRESULT hr = S_OK;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else
	{
		*out = n->number_max;
	}
	uia_unlock(e->tree);
	return hr;
}

static HRESULT STDMETHODCALLTYPE range_get_Minimum(IRangeValueProvider* This, double* out)
{
	uia_el* e = el_of(This, offsetof(uia_el, range));
	if (out == NULL)
	{
		return E_POINTER;
	}
	HRESULT hr = S_OK;
	uia_lock(e->tree);
	const uia_node* n = uia_find(e->tree, e->id);
	if (n == NULL)
	{
		hr = UIA_E_ELEMENTNOTAVAILABLE;
	}
	else
	{
		*out = n->number_min;
	}
	uia_unlock(e->tree);
	return hr;
}

static HRESULT STDMETHODCALLTYPE range_get_LargeChange(IRangeValueProvider* This, double* out)
{
	(void)This;
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = 10.0;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_get_SmallChange(IRangeValueProvider* This, double* out)
{
	(void)This;
	if (out == NULL)
	{
		return E_POINTER;
	}
	*out = 1.0;
	return S_OK;
}

/* ---- The vtables ------------------------------------------------------------------------------------------------- */

static const IRawElementProviderSimpleVtbl simple_vtbl = {
	.QueryInterface = simple_QueryInterface,
	.AddRef = simple_AddRef,
	.Release = simple_Release,
	.get_ProviderOptions = simple_get_ProviderOptions,
	.GetPatternProvider = simple_GetPatternProvider,
	.GetPropertyValue = simple_GetPropertyValue,
	.get_HostRawElementProvider = simple_get_HostRawElementProvider,
};

static const IRawElementProviderFragmentVtbl fragment_vtbl = {
	.QueryInterface = fragment_QueryInterface,
	.AddRef = fragment_AddRef,
	.Release = fragment_Release,
	.Navigate = fragment_Navigate,
	.GetRuntimeId = fragment_GetRuntimeId,
	.get_BoundingRectangle = fragment_get_BoundingRectangle,
	.GetEmbeddedFragmentRoots = fragment_GetEmbeddedFragmentRoots,
	.SetFocus = fragment_SetFocus,
	.get_FragmentRoot = fragment_get_FragmentRoot,
};

static const IRawElementProviderFragmentRootVtbl fragment_root_vtbl = {
	.QueryInterface = fragment_root_QueryInterface,
	.AddRef = fragment_root_AddRef,
	.Release = fragment_root_Release,
	.ElementProviderFromPoint = fragment_root_ElementProviderFromPoint,
	.GetFocus = fragment_root_GetFocus,
};

static const IInvokeProviderVtbl invoke_vtbl = {
	.QueryInterface = invoke_QueryInterface,
	.AddRef = invoke_AddRef,
	.Release = invoke_Release,
	.Invoke = invoke_Invoke,
};

static const IToggleProviderVtbl toggle_vtbl = {
	.QueryInterface = toggle_QueryInterface,
	.AddRef = toggle_AddRef,
	.Release = toggle_Release,
	.Toggle = toggle_Toggle,
	.get_ToggleState = toggle_get_ToggleState,
};

static const IValueProviderVtbl value_vtbl = {
	.QueryInterface = value_QueryInterface,
	.AddRef = value_AddRef,
	.Release = value_Release,
	.SetValue = value_SetValue,
	.get_Value = value_get_Value,
	.get_IsReadOnly = value_get_IsReadOnly,
};

static const IRangeValueProviderVtbl range_vtbl = {
	.QueryInterface = range_QueryInterface,
	.AddRef = range_AddRef,
	.Release = range_Release,
	.SetValue = range_SetValue,
	.get_Value = range_get_Value,
	.get_IsReadOnly = range_get_IsReadOnly,
	.get_Maximum = range_get_Maximum,
	.get_Minimum = range_get_Minimum,
	.get_LargeChange = range_get_LargeChange,
	.get_SmallChange = range_get_SmallChange,
};

uia_el* uia_el_new(uia_tree* t, uia_id id, bool root)
{
	uia_el* e = (uia_el*)uia_heap_alloc(sizeof *e);
	if (e == NULL)
	{
		return NULL;
	}
	e->simple.lpVtbl = &simple_vtbl;
	e->fragment.lpVtbl = &fragment_vtbl;
	e->fragment_root.lpVtbl = &fragment_root_vtbl;
	e->invoke.lpVtbl = &invoke_vtbl;
	e->toggle.lpVtbl = &toggle_vtbl;
	e->value.lpVtbl = &value_vtbl;
	e->range.lpVtbl = &range_vtbl;
	e->refs = 1;
	e->tree = t;
	e->id = id;
	e->is_root = root;
	uia_retain(t);
	return e;
}

void uia_el_addref(uia_el* e)
{
	(void)el_addref(e);
}

void uia_el_release(uia_el* e)
{
	(void)el_release(e);
}

bool uia_listening(void)
{
	return UiaClientsAreListening() != FALSE;
}

bool uia_is_root_object(LPARAM lparam)
{
	return (LONG)lparam == UiaRootObjectId;
}

LRESULT uia_el_return(HWND hwnd, WPARAM wparam, LPARAM lparam, uia_el* root)
{
	return UiaReturnRawElementProvider(hwnd, wparam, lparam, &root->simple);
}

void uia_el_disconnect(uia_el* root)
{
	(void)UiaDisconnectProvider(&root->simple);
}

void uia_forget(HWND hwnd)
{
	(void)UiaReturnRawElementProvider(hwnd, 0, 0, NULL);
}

uia_runtime uia_runtime_id(uia_id id)
{
	uia_runtime r;
	r.part[0] = UiaAppendRuntimeId;
	r.part[1] = (int)(uint32_t)(id & 0xFFFFFFFFu);
	r.part[2] = (int)(uint32_t)(id >> 32);
	r.count = 3;
	return r;
}

void uia_el_raise_structure(uia_el* e, access_structure change, uia_runtime runtime)
{
	enum StructureChangeType type = StructureChangeType_ChildrenInvalidated;
	if (change == ACCESS_CHILD_ADDED)
	{
		type = StructureChangeType_ChildAdded;
	}
	else if (change == ACCESS_CHILD_REMOVED)
	{
		type = StructureChangeType_ChildRemoved;
	}
	(void)UiaRaiseStructureChangedEvent(&e->simple, type, runtime.count != 0 ? runtime.part : NULL, runtime.count);
}

void uia_el_raise_property(uia_el* e, int32_t property, VARIANT old_value, VARIANT new_value)
{
	(void)UiaRaiseAutomationPropertyChangedEvent(&e->simple, property, old_value, new_value);
}

void uia_el_raise_focus(uia_el* e)
{
	(void)UiaRaiseAutomationEvent(&e->simple, ACCESS_EVENT_AUTOMATION_FOCUS_CHANGED);
}
