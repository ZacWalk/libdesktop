// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system's own prompts over the application's windows (a message box, task dialog, or shell confirmation),
// read through MSAA as a screen reader reads them and answered by pressing their buttons. It is fenced: it calls the
// Windows API. C17.

#define COBJMACROS

#include "win_internal.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/utf.h"

#include <oleacc.h>
#include <oleauto.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

enum
{
	PROMPT_MAX_WINDOWS = 16,
	PROMPT_MAX_STRINGS = 64,
	PROMPT_DEEPEST = 12,
	PROMPT_MOST_VISITED = 400
};

typedef struct prompt_list
{
	HWND hwnds[PROMPT_MAX_WINDOWS];
	size_t count;
} prompt_list;

typedef struct prompt_reading
{
	dd_arena* strings; /* collected strings live here; never rewound during read_children */
	dd_arena* temp;    /* temporary VARIANT children[] arrays; saved and restored per level */
	dd_string texts[PROMPT_MAX_STRINGS];
	size_t text_count;
	dd_string buttons[PROMPT_MAX_STRINGS];
	size_t button_count;
	dd_string press;
	bool pressed;
	int visited;
} prompt_reading;

static bool is_system_prompt(HWND hwnd)
{
	DWORD process = 0;
	GetWindowThreadProcessId(hwnd, &process);
	if (process != GetCurrentProcessId() || !IsWindowVisible(hwnd))
	{
		return false;
	}
	wchar_t name[32] = {0};
	const int len = GetClassNameW(hwnd, name, 32);
	if (len <= 0)
	{
		return false;
	}
	return wcscmp(name, L"#32770") == 0 || wcscmp(name, L"OperationStatusWindow") == 0;
}

static BOOL CALLBACK collect_prompt_proc(HWND hwnd, LPARAM param)
{
	prompt_list* list = (prompt_list*)(uintptr_t)param;
	if (list->count < PROMPT_MAX_WINDOWS && is_system_prompt(hwnd))
	{
		list->hwnds[list->count++] = hwnd;
	}
	return TRUE;
}

static void collect_prompts(prompt_list* out)
{
	out->count = 0;
	(void)EnumWindows(collect_prompt_proc, (LPARAM)(uintptr_t)out);
	/* EnumWindows visits in z-order (front-most first); reverse so oldest is first and front-most is last. */
	for (size_t i = 0; i < out->count / 2u; ++i)
	{
		const size_t j = out->count - 1u - i;
		const HWND tmp = out->hwnds[i];
		out->hwnds[i] = out->hwnds[j];
		out->hwnds[j] = tmp;
	}
}

static dd_string plain_text(dd_arena* arena, const wchar_t* wide, size_t wide_len)
{
	if (wide == NULL || wide_len == 0)
	{
		return (dd_string){0};
	}
	const dd_view_u16 src = dd_view_u16_make((const uint16_t*)wide, wide_len);
	const size_t needed = txt_utf16_to_utf8_size(src);
	if (needed == 0)
	{
		return (dd_string){0};
	}
	uint8_t* raw = (uint8_t*)dd_arena_alloc_uninit(arena, needed, 1);
	if (raw == NULL)
	{
		return (dd_string){0};
	}
	size_t utf8_len = 0;
	if (txt_utf16_to_utf8(src, dd_slice_u8_make(raw, needed), &utf8_len) != DD_OK || utf8_len == 0)
	{
		return (dd_string){0};
	}
	size_t out_len = 0;
	for (size_t i = 0; i < utf8_len; ++i)
	{
		if (raw[i] != '&')
		{
			raw[out_len++] = raw[i];
		}
		else if (i + 1u < utf8_len && raw[i + 1u] == '&')
		{
			raw[out_len++] = raw[++i];
		}
	}
	size_t start = 0;
	while (start < out_len && (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\r' || raw[start] == '\n'))
	{
		++start;
	}
	while (out_len > start && (raw[out_len - 1u] == ' ' || raw[out_len - 1u] == '\t' || raw[out_len - 1u] == '\r' ||
	                           raw[out_len - 1u] == '\n'))
	{
		--out_len;
	}
	return dd_string_make(raw + start, out_len - start);
}

static dd_string name_of(dd_arena* arena, IAccessible* element, VARIANT child)
{
	BSTR name = NULL;
	if (FAILED(IAccessible_get_accName(element, child, &name)) || name == NULL)
	{
		return (dd_string){0};
	}
	const dd_string res = plain_text(arena, name, (size_t)SysStringLen(name));
	SysFreeString(name);
	return res;
}

static long number_of(IAccessible* element, VARIANT child, bool role)
{
	VARIANT value;
	VariantInit(&value);
	const HRESULT hr = role ? IAccessible_get_accRole(element, child, &value)
	                        : IAccessible_get_accState(element, child, &value);
	const long res = (SUCCEEDED(hr) && value.vt == VT_I4) ? value.lVal : 0;
	(void)VariantClear(&value);
	return res;
}

static void add_once(dd_string* list, size_t* count, dd_string text)
{
	if (text.len == 0 || *count >= PROMPT_MAX_STRINGS)
	{
		return;
	}
	for (size_t i = 0; i < *count; ++i)
	{
		if (dd_string_eq(list[i], text))
		{
			return;
		}
	}
	list[(*count)++] = text;
}

static void read_element(IAccessible* element, VARIANT child, prompt_reading* reading)
{
	const long state = number_of(element, child, false);
	if ((state & STATE_SYSTEM_INVISIBLE) != 0)
	{
		return;
	}
	const long role = number_of(element, child, true);
	if (role == ROLE_SYSTEM_PUSHBUTTON)
	{
		if ((state & STATE_SYSTEM_UNAVAILABLE) == 0)
		{
			const dd_string name = name_of(reading->strings, element, child);
			if (!reading->pressed && reading->press.len > 0 && txt_icmp(name, reading->press) == 0)
			{
				reading->pressed = SUCCEEDED(IAccessible_accDoDefaultAction(element, child));
			}
			add_once(reading->buttons, &reading->button_count, name);
		}
	}
	else if (role == ROLE_SYSTEM_STATICTEXT || role == ROLE_SYSTEM_TEXT)
	{
		const dd_string name = name_of(reading->strings, element, child);
		add_once(reading->texts, &reading->text_count, name);
	}
}

static void read_children(IAccessible* element, prompt_reading* reading, int depth)
{
	long count = 0;
	if (depth > PROMPT_DEEPEST || reading->visited > PROMPT_MOST_VISITED || reading->pressed ||
	    FAILED(IAccessible_get_accChildCount(element, &count)) || count <= 0)
	{
		return;
	}
	const dd_arena_mark mark = dd_arena_save(reading->temp);
	VARIANT* children = (VARIANT*)dd_arena_array(reading->temp, (size_t)count, sizeof(VARIANT), _Alignof(VARIANT));
	if (children == NULL)
	{
		dd_arena_restore(reading->temp, mark);
		return;
	}
	memset(children, 0, (size_t)count * sizeof(VARIANT));
	long obtained = 0;
	if (SUCCEEDED(AccessibleChildren(element, 0, count, children, &obtained)))
	{
		for (long i = 0; i < obtained; ++i)
		{
			const VARIANT child = children[i];
			if (reading->pressed || ++reading->visited > PROMPT_MOST_VISITED)
			{
				continue;
			}
			if (child.vt == VT_DISPATCH && child.pdispVal != NULL)
			{
				IAccessible* inner = NULL;
				if (SUCCEEDED(IDispatch_QueryInterface(child.pdispVal, &IID_IAccessible, (void**)&inner)) &&
				    inner != NULL)
				{
					VARIANT self;
					VariantInit(&self);
					self.vt = VT_I4;
					self.lVal = CHILDID_SELF;
					const long role = number_of(inner, self, true);
					if (role != ROLE_SYSTEM_TITLEBAR && role != ROLE_SYSTEM_MENUBAR && role != ROLE_SYSTEM_SCROLLBAR)
					{
						read_element(inner, self, reading);
						read_children(inner, reading, depth + 1);
					}
					IAccessible_Release(inner);
				}
			}
			else if (child.vt == VT_I4)
			{
				read_element(element, child, reading);
			}
		}
		for (long i = 0; i < obtained; ++i)
		{
			(void)VariantClear(&children[i]);
		}
	}
	dd_arena_restore(reading->temp, mark);
}

static void read_prompt(HWND hwnd, dd_arena* strings, dd_arena* temp, dd_string press, prompt_reading* out)
{
	memset(out, 0, sizeof *out);
	out->strings = strings;
	out->temp = temp;
	out->press = press;
	IAccessible* client = NULL;
	if (SUCCEEDED(AccessibleObjectFromWindow(hwnd, (DWORD)OBJID_CLIENT, &IID_IAccessible, (void**)&client)) &&
	    client != NULL)
	{
		read_children(client, out, 0);
		IAccessible_Release(client);
	}
}

bool pf_system_prompt_shown(uint64_t id)
{
	if (id != 0)
	{
		const HWND hwnd = (HWND)(uintptr_t)id;
		return IsWindow(hwnd) && is_system_prompt(hwnd);
	}
	prompt_list list;
	collect_prompts(&list);
	return list.count > 0;
}

typedef struct packed_prompt_draft
{
	uint64_t id;
	dd_string title;
	dd_string texts[PROMPT_MAX_STRINGS];
	size_t text_count;
	dd_string buttons[PROMPT_MAX_STRINGS];
	size_t button_count;
} packed_prompt_draft;

typedef struct prompts_draft
{
	const packed_prompt_draft* items;
	size_t count;
} prompts_draft;

static void layout_prompts(dd_packer* p, const void* draft)
{
	const prompts_draft* d = (const prompts_draft*)draft;
	const dd_ref head = dd_pack_space(p, sizeof(pf_system_prompts_block), 8);
	const dd_span prompts = dd_pack_array(p, d->count, sizeof(pf_system_prompt), _Alignof(pf_system_prompt));
	pf_system_prompt* recs = (pf_system_prompt*)dd_packer_records(p, prompts);
	for (size_t i = 0; i < d->count; ++i)
	{
		const packed_prompt_draft* src = &d->items[i];
		const dd_ref title = dd_pack_string(p, src->title);
		const dd_span texts = dd_pack_array(p, src->text_count, sizeof(dd_ref), _Alignof(dd_ref));
		dd_ref* trefs = (dd_ref*)dd_packer_records(p, texts);
		for (size_t k = 0; k < src->text_count; ++k)
		{
			const dd_ref r = dd_pack_string(p, src->texts[k]);
			if (trefs != NULL)
			{
				memcpy(&trefs[k], &r, sizeof r);
			}
		}
		const dd_span buttons = dd_pack_array(p, src->button_count, sizeof(dd_ref), _Alignof(dd_ref));
		dd_ref* brefs = (dd_ref*)dd_packer_records(p, buttons);
		for (size_t k = 0; k < src->button_count; ++k)
		{
			const dd_ref r = dd_pack_string(p, src->buttons[k]);
			if (brefs != NULL)
			{
				memcpy(&brefs[k], &r, sizeof r);
			}
		}
		if (recs != NULL)
		{
			pf_system_prompt rec;
			memset(&rec, 0, sizeof rec);
			rec.id = src->id;
			rec.title = title;
			rec.texts = texts;
			rec.buttons = buttons;
			memcpy(&recs[i], &rec, sizeof rec);
		}
	}
	pf_system_prompts_block* blk = (pf_system_prompts_block*)dd_packer_at(p, head);
	if (blk != NULL)
	{
		blk->prompts = prompts;
	}
}

dd_status pf_system_prompts(const dd_allocator* alloc, const pf_system_prompts_block** out)
{
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*out = NULL;
	if (alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	prompt_list list;
	collect_prompts(&list);
	if (list.count == 0)
	{
		return DD_OK;
	}

	uint8_t strings_buf[2048];
	uint8_t temp_buf[2048];
	dd_arena strings;
	dd_arena temp;
	dd_arena_init_growable_over(&strings, dd_slice_u8_make(strings_buf, sizeof strings_buf), alloc, 8192);
	dd_arena_init_growable_over(&temp, dd_slice_u8_make(temp_buf, sizeof temp_buf), alloc, 4096);
	packed_prompt_draft* drafts = (packed_prompt_draft*)dd_arena_array(&strings, list.count,
	                                                                   sizeof(packed_prompt_draft),
	                                                                   _Alignof(packed_prompt_draft));
	if (drafts == NULL)
	{
		dd_arena_free(&temp);
		dd_arena_free(&strings);
		return DD_NO_MEMORY;
	}

	for (size_t i = 0; i < list.count; ++i)
	{
		const HWND hwnd = list.hwnds[i];
		wchar_t title_w[256] = {0};
		const int tlen = GetWindowTextW(hwnd, title_w, 256);
		drafts[i].id = (uint64_t)(uintptr_t)hwnd;
		drafts[i].title = plain_text(&strings, title_w, tlen > 0 ? (size_t)tlen : 0u);
		prompt_reading reading;
		read_prompt(hwnd, &strings, &temp, (dd_string){0}, &reading);
		drafts[i].text_count = reading.text_count;
		drafts[i].button_count = reading.button_count;
		memcpy(drafts[i].texts, reading.texts, reading.text_count * sizeof(dd_string));
		memcpy(drafts[i].buttons, reading.buttons, reading.button_count * sizeof(dd_string));
	}

	if (strings.failed)
	{
		dd_arena_free(&temp);
		dd_arena_free(&strings);
		return DD_NO_MEMORY;
	}

	prompts_draft draft = {drafts, list.count};
	dd_pack pack = dd_pack_alloc(alloc);
	const dd_block* b = NULL;
	const dd_status status = dd_pack_make(layout_prompts, &draft, PF_PROMPTS_MAGIC, PF_PROMPTS_VERSION, &pack, &b);
	dd_arena_free(&temp);
	dd_arena_free(&strings);
	if (status == DD_OK)
	{
		*out = (const pf_system_prompts_block*)(const void*)b;
	}
	return status;
}

bool pf_answer_system_prompt(uint64_t id, dd_string button)
{
	const HWND hwnd = (HWND)(uintptr_t)id;
	if (!IsWindow(hwnd) || !is_system_prompt(hwnd))
	{
		return false;
	}
	if (button.len == 0)
	{
		wchar_t cls[32] = {0};
		(void)GetClassNameW(hwnd, cls, 32);
		if (wcscmp(cls, L"#32770") == 0)
		{
			return PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0) != FALSE;
		}
		return PostMessageW(hwnd, WM_CLOSE, 0, 0) != FALSE;
	}
	uint8_t strings_buf[2048];
	uint8_t temp_buf[2048];
	dd_arena strings;
	dd_arena temp;
	dd_arena_init(&strings, dd_slice_u8_make(strings_buf, sizeof strings_buf));
	dd_arena_init(&temp, dd_slice_u8_make(temp_buf, sizeof temp_buf));
	prompt_reading reading;
	read_prompt(hwnd, &strings, &temp, button, &reading);
	return reading.pressed;
}

dd_status pf_shell_delete_items(dd_view_string paths, bool recycle, dd_arena* scratch, dd_error* error)
{
	if (paths.len == 0)
	{
		return DD_OK;
	}
	if (scratch == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	size_t total_wchars = 1u;
	for (size_t i = 0; i < paths.len; ++i)
	{
		const dd_string p = paths.p[i];
		if (p.len == 0)
		{
			continue;
		}
		const int need = MultiByteToWideChar(CP_UTF8, 0, (const char*)p.p, (int)p.len, NULL, 0);
		if (need <= 0)
		{
			dd_arena_restore(scratch, mark);
			return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("Invalid path encoding."));
		}
		total_wchars += (size_t)need + 1u;
	}
	if (total_wchars <= 1u)
	{
		dd_arena_restore(scratch, mark);
		return DD_OK;
	}
	wchar_t* multi = (wchar_t*)dd_arena_array(scratch, total_wchars, sizeof(wchar_t), _Alignof(wchar_t));
	if (multi == NULL)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}
	size_t at = 0;
	for (size_t i = 0; i < paths.len; ++i)
	{
		const dd_string p = paths.p[i];
		if (p.len == 0)
		{
			continue;
		}
		const int need = MultiByteToWideChar(CP_UTF8, 0, (const char*)p.p, (int)p.len, multi + at,
		                                     (int)(total_wchars - at - 1u));
		if (need <= 0)
		{
			dd_arena_restore(scratch, mark);
			return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("Invalid path encoding."));
		}
		for (int k = 0; k < need; ++k)
		{
			if (multi[at + (size_t)k] == L'/')
			{
				multi[at + (size_t)k] = L'\\';
			}
		}
		at += (size_t)need;
		multi[at++] = L'\0';
	}
	multi[at] = L'\0';

	const HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	SHFILEOPSTRUCTW op;
	memset(&op, 0, sizeof op);
	op.wFunc = FO_DELETE;
	op.pFrom = multi;
	op.fFlags = (FILEOP_FLAGS)((recycle ? FOF_ALLOWUNDO : 0u) | FOF_NOCONFIRMATION);
	const int result = SHFileOperationW(&op);
	if (SUCCEEDED(com))
	{
		CoUninitialize();
	}
	dd_arena_restore(scratch, mark);

	if (op.fAnyOperationsAborted || result == ERROR_CANCELLED || result == 0x75)
	{
		return dd_fail(error, DD_CANCELLED, dd_string_cstr("Cancelled."));
	}
	if (result != 0)
	{
		char words[96];
		const dd_status refused = result == 0x78 ? DD_ACCESS_DENIED : DD_IO;
		const int written = snprintf(words, sizeof words, "Shell delete failed (error 0x%X).", (unsigned)result);
		const size_t len = written <= 0 ? 0 : (size_t)written < sizeof words ? (size_t)written : sizeof words - 1u;
		return dd_fail(error, refused, dd_string_make((const uint8_t*)words, len));
	}
	return DD_OK;
}
