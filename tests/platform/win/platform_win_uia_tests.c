// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the UI Automation provider, read as a client reads it through IUIAutomation: an offscreen window's tree -
// its controls' types, names, states, patterns and bounds, as the window's ui snapshot has them - and what a client
// does through it: an invoke and a toggle arrive as the ui's actions, a value set is the edit's text, a focus set moves
// the keyboard, and an element whose control has gone answers that it is not available.

#define COBJMACROS

#include "platform_win.h"

#include "access_win.h"
#include "pf_internal.h"

#include <objbase.h>
#include <oleauto.h>
#include <string.h>

#include <UIAutomation.h>

/* Releases the COM object, where there is one: every interface begins with IUnknown's. */
static void com_release(void* object)
{
	if (object != NULL)
	{
		IUnknown* unknown = object;
		(void)IUnknown_Release(unknown);
	}
}

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

/* A client of the window's tree: UI Automation, in the thread's apartment, and the window's element. */
typedef struct client
{
	HRESULT com;
	IUIAutomation* ua;
	IUIAutomationElement* root;
} client;

static bool access_told(pt_fixture* f, void* ctx)
{
	(void)f;
	(void)ctx;
	const pf_window* w = pf_window_find(PT_MAIN);
	return w != NULL && w->access_told;
}

static bool client_open(dd_test* t, pt_fixture* f, client* c)
{
	memset(c, 0, sizeof *c);
	c->com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	if (!DD_EXPECT(t, SUCCEEDED(CoCreateInstance(&CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER, &IID_IUIAutomation,
	                                             (void**)&c->ua))))
	{
		return false;
	}
	if (!DD_EXPECT(t, SUCCEEDED(IUIAutomation_ElementFromHandle(c->ua, pt_hwnd_of(PT_MAIN), &c->root))))
	{
		return false;
	}
	/* The client's asking made the window's tree wanted: the next pass hands it the snapshot. */
	return DD_EXPECT(t, pt_pump_until(f, access_told, NULL, PT_PATIENCE_MS));
}

static void client_close(client* c)
{
	com_release(c->root);
	c->root = NULL;
	com_release(c->ua);
	c->ua = NULL;
	if (SUCCEEDED(c->com))
	{
		CoUninitialize();
	}
}

static CONTROLTYPEID type_of(IUIAutomationElement* el)
{
	CONTROLTYPEID type = 0;
	return SUCCEEDED(IUIAutomationElement_get_CurrentControlType(el, &type)) ? type : 0;
}

static bool named(IUIAutomationElement* el, const wchar_t* name)
{
	BSTR text = NULL;
	if (FAILED(IUIAutomationElement_get_CurrentName(el, &text)))
	{
		return false;
	}
	const bool same = wcscmp(text != NULL ? text : L"", name) == 0;
	SysFreeString(text);
	return same;
}

/* The first element under the root of type - and of name, where it is not null - or null. The caller releases it. */
static IUIAutomationElement* find(const client* c, CONTROLTYPEID type, const wchar_t* name)
{
	IUIAutomationCondition* any = NULL;
	IUIAutomationElementArray* all = NULL;
	IUIAutomationElement* found = NULL;
	if (FAILED(IUIAutomation_CreateTrueCondition(c->ua, &any)) ||
	    FAILED(IUIAutomationElement_FindAll(c->root, TreeScope_Descendants, any, &all)) || all == NULL)
	{
		com_release(any);
		any = NULL;
		return NULL;
	}
	int count = 0;
	(void)IUIAutomationElementArray_get_Length(all, &count);
	for (int i = 0; i < count && found == NULL; ++i)
	{
		IUIAutomationElement* el = NULL;
		if (FAILED(IUIAutomationElementArray_GetElement(all, i, &el)) || el == NULL)
		{
			continue;
		}
		if (type_of(el) == type && (name == NULL || named(el, name)))
		{
			found = el;
		}
		else
		{
			com_release(el);
			el = NULL;
		}
	}
	com_release(all);
	all = NULL;
	com_release(any);
	any = NULL;
	return found;
}

static bool offers(IUIAutomationElement* el, PATTERNID pattern)
{
	IUnknown* p = NULL;
	const bool there = SUCCEEDED(IUIAutomationElement_GetCurrentPattern(el, pattern, &p)) && p != NULL;
	com_release(p);
	p = NULL;
	return there;
}

static bool has_focus(IUIAutomationElement* el)
{
	BOOL focused = FALSE;
	return SUCCEEDED(IUIAutomationElement_get_CurrentHasKeyboardFocus(el, &focused)) && focused != FALSE;
}

static bool begin_with_window(dd_test* t, pt_fixture* f)
{
	pt_init(f, t);
	if (!DD_EXPECT_OK(t, pt_begin(f, NULL)))
	{
		return false;
	}
	if (!DD_EXPECT_OK(t, pt_open(f, PT_MAIN, 0, size_of(480, 320))))
	{
		(void)pt_end(f);
		return false;
	}
	pt_settle(f);
	return true;
}

static void end_with_window(pt_fixture* f, client* c)
{
	client_close(c);
	(void)pf_window_close(PT_MAIN);
	(void)pt_end(f);
}

/* ---- The tree --------------------------------------------------------------------------------------------------- */

static void test_the_tree_names_its_controls(dd_test* t)
{
	pt_fixture f;
	if (!begin_with_window(t, &f))
	{
		return;
	}
	client c;
	if (!client_open(t, &f, &c))
	{
		end_with_window(&f, &c);
		return;
	}
	DD_EXPECT_EQ_I64(t, UIA_WindowControlTypeId, type_of(c.root));

	IUIAutomationElement* press = find(&c, UIA_ButtonControlTypeId, L"Press");
	if (DD_EXPECT(t, press != NULL))
	{
		DD_EXPECT(t, offers(press, UIA_InvokePatternId));
		DD_EXPECT(t, !offers(press, UIA_TogglePatternId));
		BOOL enabled = FALSE;
		DD_EXPECT(t, SUCCEEDED(IUIAutomationElement_get_CurrentIsEnabled(press, &enabled)) && enabled != FALSE);
		/* Its bounds are where the window's ui laid it, on the screen. */
		ld_point centre;
		DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &centre));
		POINT screen;
		screen.x = centre.x;
		screen.y = centre.y;
		(void)ClientToScreen(pt_hwnd_of(PT_MAIN), &screen);
		RECT bounds;
		memset(&bounds, 0, sizeof bounds);
		DD_EXPECT(t, SUCCEEDED(IUIAutomationElement_get_CurrentBoundingRectangle(press, &bounds)));
		const LONG dx = (bounds.left + bounds.right) / 2 - screen.x;
		const LONG dy = (bounds.top + bounds.bottom) / 2 - screen.y;
		DD_EXPECT(t, dx <= 2 && dx >= -2 && dy <= 2 && dy >= -2);
	}
	com_release(press);
	press = NULL;

	IUIAutomationElement* check = find(&c, UIA_CheckBoxControlTypeId, L"Check");
	if (DD_EXPECT(t, check != NULL))
	{
		IUIAutomationTogglePattern* toggle = NULL;
		DD_EXPECT(t, SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(check, UIA_TogglePatternId,
		                                                                &IID_IUIAutomationTogglePattern,
		                                                                (void**)&toggle)) &&
		                 toggle != NULL);
		enum ToggleState state = ToggleState_On;
		DD_EXPECT(t, toggle != NULL && SUCCEEDED(IUIAutomationTogglePattern_get_CurrentToggleState(toggle, &state)));
		DD_EXPECT_EQ_I64(t, ToggleState_Off, state);
		com_release(toggle);
		toggle = NULL;
	}
	com_release(check);
	check = NULL;

	IUIAutomationElement* heading = find(&c, UIA_TextControlTypeId, L"A heading");
	DD_EXPECT(t, heading != NULL);
	com_release(heading);
	heading = NULL;
	IUIAutomationElement* canvas = find(&c, UIA_ImageControlTypeId, NULL);
	DD_EXPECT(t, canvas != NULL);
	com_release(canvas);
	canvas = NULL;

	/* An edit holds a value: the text typed into it. */
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pt_os_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	(void)pt_text(PT_MAIN, "hello");
	pt_settle(&f);
	IUIAutomationElement* edit = find(&c, UIA_EditControlTypeId, NULL);
	if (DD_EXPECT(t, edit != NULL))
	{
		IUIAutomationValuePattern* value = NULL;
		DD_EXPECT(t,
		          SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(edit, UIA_ValuePatternId,
		                                                             &IID_IUIAutomationValuePattern, (void**)&value)) &&
		              value != NULL);
		BSTR text = NULL;
		DD_EXPECT(t, value != NULL && SUCCEEDED(IUIAutomationValuePattern_get_CurrentValue(value, &text)));
		DD_EXPECT(t, text != NULL && wcscmp(text, L"hello") == 0);
		SysFreeString(text);
		com_release(value);
		value = NULL;
	}
	com_release(edit);
	edit = NULL;
	end_with_window(&f, &c);
}

/* A frame that changes nothing a client sees makes no generation; one that does makes one. A point finds the deepest
   node under it, and none outside every node. */
static void test_a_frame_that_changes_nothing_keeps_the_tree(dd_test* t)
{
	pt_fixture f;
	if (!begin_with_window(t, &f))
	{
		return;
	}
	client c;
	if (!client_open(t, &f, &c))
	{
		end_with_window(&f, &c);
		return;
	}
	pt_settle(&f);
	pt_view* v = pt_view_of(&f, PT_MAIN);
	const uint32_t made = win_access_generations();
	const uint64_t frames = pt_frames(PT_MAIN);
	/* The canvas paints again, as a video's frames do, and nothing else changes. */
	for (uint32_t i = 0; i < 3; ++i)
	{
		ui_update(&v->view, PT_ID_CANVAS);
		DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, frames + i + 1));
	}
	pt_settle(&f);
	DD_EXPECT_EQ_U64(t, made, win_access_generations());

	ld_point centre;
	if (DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &centre)))
	{
		uia_tree* tree = (uia_tree*)pf_window_find(PT_MAIN)->native->uia;
		if (DD_EXPECT(t, tree != NULL))
		{
			uia_lock(tree);
			const uia_node* hit = uia_find(tree, uia_hit(tree, centre));
			DD_EXPECT(t, hit != NULL && hit->control == PT_ID_BUTTON && hit->first_child == 0);
			ld_point outside;
			outside.x = -10;
			outside.y = -10;
			DD_EXPECT_EQ_U64(t, 0, uia_hit(tree, outside));
			uia_unlock(tree);
		}
	}

	pt_os_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	(void)pt_text(PT_MAIN, "changed");
	pt_settle(&f);
	DD_EXPECT(t, win_access_generations() > made);
	end_with_window(&f, &c);
}

/* ---- What a client does ----------------------------------------------------------------------------------------- */

typedef struct heard_wait
{
	uint16_t type;
	uint32_t id;
} heard_wait;

static bool heard(pt_fixture* f, void* ctx)
{
	const heard_wait* w = (const heard_wait*)ctx;
	return pt_count_id(f, w->type, w->id) != 0;
}

static void test_an_invoke_and_a_toggle_arrive_as_the_uis_actions(dd_test* t)
{
	pt_fixture f;
	if (!begin_with_window(t, &f))
	{
		return;
	}
	client c;
	if (!client_open(t, &f, &c))
	{
		end_with_window(&f, &c);
		return;
	}
	pt_forget(&f);
	IUIAutomationElement* press = find(&c, UIA_ButtonControlTypeId, L"Press");
	IUIAutomationInvokePattern* invoke = NULL;
	if (DD_EXPECT(t, press != NULL) &&
	    DD_EXPECT(t, SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(press, UIA_InvokePatternId,
	                                                                    &IID_IUIAutomationInvokePattern,
	                                                                    (void**)&invoke)) &&
	                     invoke != NULL))
	{
		DD_EXPECT(t, SUCCEEDED(IUIAutomationInvokePattern_Invoke(invoke)));
		heard_wait w;
		w.type = UI_EV_PRESS;
		w.id = PT_ID_BUTTON;
		DD_EXPECT(t, pt_pump_until(&f, heard, &w, PT_PATIENCE_MS));
	}
	com_release(invoke);
	invoke = NULL;
	com_release(press);
	press = NULL;

	IUIAutomationElement* check = find(&c, UIA_CheckBoxControlTypeId, L"Check");
	IUIAutomationTogglePattern* toggle = NULL;
	if (DD_EXPECT(t, check != NULL) &&
	    DD_EXPECT(t, SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(check, UIA_TogglePatternId,
	                                                                    &IID_IUIAutomationTogglePattern,
	                                                                    (void**)&toggle)) &&
	                     toggle != NULL))
	{
		DD_EXPECT(t, SUCCEEDED(IUIAutomationTogglePattern_Toggle(toggle)));
		heard_wait w;
		w.type = UI_EV_TOGGLE;
		w.id = PT_ID_CHECK;
		DD_EXPECT(t, pt_pump_until(&f, heard, &w, PT_PATIENCE_MS));
		pt_settle(&f);
		/* The next snapshot says it is checked. */
		enum ToggleState state = ToggleState_Off;
		DD_EXPECT(t, SUCCEEDED(IUIAutomationTogglePattern_get_CurrentToggleState(toggle, &state)));
		DD_EXPECT_EQ_I64(t, ToggleState_On, state);
	}
	com_release(toggle);
	toggle = NULL;
	com_release(check);
	check = NULL;
	end_with_window(&f, &c);
}

static bool edit_says(pt_fixture* f, void* ctx)
{
	const pt_view* v = pt_view_of(f, PT_MAIN);
	return v != NULL && strcmp(v->edit_text, (const char*)ctx) == 0;
}

static void test_a_value_set_is_the_edits_text(dd_test* t)
{
	pt_fixture f;
	if (!begin_with_window(t, &f))
	{
		return;
	}
	client c;
	if (!client_open(t, &f, &c))
	{
		end_with_window(&f, &c);
		return;
	}
	IUIAutomationElement* edit = find(&c, UIA_EditControlTypeId, NULL);
	IUIAutomationValuePattern* value = NULL;
	if (DD_EXPECT(t, edit != NULL) &&
	    DD_EXPECT(t,
	              SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(edit, UIA_ValuePatternId,
	                                                                 &IID_IUIAutomationValuePattern, (void**)&value)) &&
	                  value != NULL))
	{
		BSTR text = SysAllocString(L"set by a client \u00e9");
		DD_EXPECT(t, SUCCEEDED(IUIAutomationValuePattern_SetValue(value, text)));
		SysFreeString(text);
		DD_EXPECT(t, pt_pump_until(&f, edit_says, (void*)"set by a client \xC3\xA9", PT_PATIENCE_MS));
	}
	com_release(value);
	value = NULL;
	com_release(edit);
	edit = NULL;
	end_with_window(&f, &c);
}

typedef struct focus_wait
{
	IUIAutomationElement* el;
} focus_wait;

static bool focused(pt_fixture* f, void* ctx)
{
	(void)f;
	return has_focus(((const focus_wait*)ctx)->el);
}

static void test_a_focus_set_moves_the_keyboard(dd_test* t)
{
	pt_fixture f;
	if (!begin_with_window(t, &f))
	{
		return;
	}
	client c;
	if (!client_open(t, &f, &c))
	{
		end_with_window(&f, &c);
		return;
	}
	pt_os_focus(PT_MAIN, true);
	pt_settle(&f);
	IUIAutomationElement* press = find(&c, UIA_ButtonControlTypeId, L"Press");
	IUIAutomationElement* check = find(&c, UIA_CheckBoxControlTypeId, L"Check");
	if (DD_EXPECT(t, press != NULL && check != NULL))
	{
		BOOL focusable = FALSE;
		DD_EXPECT(t, SUCCEEDED(IUIAutomationElement_get_CurrentIsKeyboardFocusable(check, &focusable)) &&
		                 focusable != FALSE);
		DD_EXPECT(t, SUCCEEDED(IUIAutomationElement_SetFocus(check)));
		focus_wait w;
		w.el = check;
		DD_EXPECT(t, pt_pump_until(&f, focused, &w, PT_PATIENCE_MS));
		DD_EXPECT(t, !has_focus(press));
		w.el = press;
		DD_EXPECT(t, SUCCEEDED(IUIAutomationElement_SetFocus(press)));
		DD_EXPECT(t, pt_pump_until(&f, focused, &w, PT_PATIENCE_MS));
		DD_EXPECT(t, !has_focus(check));
	}
	com_release(check);
	check = NULL;
	com_release(press);
	press = NULL;
	end_with_window(&f, &c);
}

typedef struct gone_wait
{
	IUIAutomationElement* el;
} gone_wait;

static bool gone(pt_fixture* f, void* ctx)
{
	(void)f;
	BSTR text = NULL;
	const HRESULT hr = IUIAutomationElement_get_CurrentName(((const gone_wait*)ctx)->el, &text);
	SysFreeString(text);
	return hr == (HRESULT)UIA_E_ELEMENTNOTAVAILABLE;
}

static bool disabled(pt_fixture* f, void* ctx)
{
	(void)f;
	BOOL enabled = TRUE;
	return SUCCEEDED(IUIAutomationElement_get_CurrentIsEnabled(((const gone_wait*)ctx)->el, &enabled)) &&
	       enabled == FALSE;
}

/* What the window's ui changes reaches the client from the next snapshot: a control disabled says so, and one hidden is
   no longer available - its element says it, and the tree no longer has it. */
static void test_an_element_whose_control_went_is_not_available(dd_test* t)
{
	pt_fixture f;
	if (!begin_with_window(t, &f))
	{
		return;
	}
	client c;
	if (!client_open(t, &f, &c))
	{
		end_with_window(&f, &c);
		return;
	}
	pt_view* v = pt_view_of(&f, PT_MAIN);
	IUIAutomationElement* press = find(&c, UIA_ButtonControlTypeId, L"Press");
	IUIAutomationElement* check = find(&c, UIA_CheckBoxControlTypeId, L"Check");
	if (DD_EXPECT(t, press != NULL && check != NULL))
	{
		ui_enable(&v->view, PT_ID_BUTTON, false);
		gone_wait w;
		w.el = press;
		DD_EXPECT(t, pt_pump_until(&f, disabled, &w, PT_PATIENCE_MS));
		ui_show(&v->view, PT_ID_CHECK, false);
		w.el = check;
		DD_EXPECT(t, pt_pump_until(&f, gone, &w, PT_PATIENCE_MS));
		IUIAutomationElement* again = find(&c, UIA_CheckBoxControlTypeId, L"Check");
		DD_EXPECT(t, again == NULL);
		com_release(again);
		again = NULL;
		/* The element of a control still there answers on. */
		DD_EXPECT(t, named(press, L"Press"));
	}
	com_release(check);
	check = NULL;
	com_release(press);
	press = NULL;
	end_with_window(&f, &c);
}

static const dd_test_case cases[] = {
	{"tree", test_the_tree_names_its_controls},
	{"unchanged_frame", test_a_frame_that_changes_nothing_keeps_the_tree},
	{"invoke_and_toggle", test_an_invoke_and_a_toggle_arrive_as_the_uis_actions},
	{"set_value", test_a_value_set_is_the_edits_text},
	{"set_focus", test_a_focus_set_moves_the_keyboard},
	{"stale_element", test_an_element_whose_control_went_is_not_available},
};

const dd_test_suite pt_backend_access_suite = {"platform_win_uia", cases, sizeof cases / sizeof cases[0]};
