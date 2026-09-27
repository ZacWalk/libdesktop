// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the shell on Windows: the taskbar button's progress (ITaskbarList3) and attention (FlashWindowEx), the tray
// icon and its balloons (Shell_NotifyIconW, whose callback arrives at the sink window), keeping the machine awake
// (SetThreadExecutionState), and the system's spell checker (ISpellChecker), which pf_spell names by language. The
// user's own words are kept in spell.dic in the application's data folder and read back when the checker is made. Every
// call is for the loop's thread, where COM is up; what the tray reports is posted to the application as actions. It is
// fenced: it calls the system.

#define COBJMACROS
#include "win_internal.h"

#include <inttypes.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <spellcheck.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* The tray icon's id on the sink: the one icon the platform shows. */
	WIN_TRAY_ID = 1,
	/* The languages a run has a spell checker for, each a table of its own. */
	WIN_SPELL_LANGUAGES = 4,
	/* The suggestions one word is offered, as the editing package shows at most eight. */
	WIN_SPELL_SUGGESTIONS = 8,
	/* A word the checker is asked about, in UTF-16 units with its terminator. */
	WIN_SPELL_WORD = 256,
	/* The most of spell.dic that is read: a dictionary of the user's words, not a file of any size. */
	WIN_SPELL_DICTIONARY_BYTES = 8 << 20
};

/* The tray's icon as the application last set it, and the view what the user does to it is posted to. */
typedef struct win_tray
{
	bool on;
	HICON icon;
	wchar_t tooltip[128];
	struct ui_view* view;
	uint64_t token;
	uint64_t generation;
} win_tray;

/* One language's spell checker, which pf_spell names by its place here, plus one, for the life of the run. */
typedef struct win_spell_entry
{
	bool used;
	bool loaded;
	wchar_t language[LOCALE_NAME_MAX_LENGTH];
	ISpellChecker* checker;
} win_spell_entry;

typedef struct win_shell_state
{
	HWND sink;
	UINT taskbar_created;
	win_tray tray;
	bool keeping_awake;
	ITaskbarList3* taskbar;
	bool taskbar_failed;
	ISpellCheckerFactory* factory;
	bool factory_failed;
	win_spell_entry spell[WIN_SPELL_LANGUAGES];
} win_shell_state;

static win_shell_state shell;

/* ---- The taskbar ------------------------------------------------------------------------------------------------- */

static ITaskbarList3* taskbar_list(void)
{
	if (shell.taskbar != NULL || shell.taskbar_failed || !win.com_up)
	{
		return shell.taskbar;
	}
	ITaskbarList3* list = NULL;
	const HRESULT made = CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList3,
	                                      (void**)&list);
	HRESULT inited = E_POINTER;
	if (SUCCEEDED(made) && list != NULL)
	{
		inited = ITaskbarList3_HrInit(list);
		if (SUCCEEDED(inited))
		{
			shell.taskbar = list;
			return list;
		}
	}
	if (list != NULL)
	{
		ITaskbarList3_Release(list);
	}
	shell.taskbar_failed = true;
	if (FAILED(made))
	{
		win_log_failure("pf_taskbar_progress", "CoCreateInstance(TaskbarList)", (DWORD)made);
	}
	else
	{
		win_log_failure("pf_taskbar_progress", "ITaskbarList3::HrInit", (DWORD)inited);
	}
	return NULL;
}

static TBPFLAG progress_flag(const pf_progress state, const uint64_t total)
{
	switch (state)
	{
	case PF_PROGRESS_INDETERMINATE: return TBPF_INDETERMINATE;
	/* Done of total, where there is a total; without one there is nothing to count. */
	case PF_PROGRESS_NORMAL: return total > 0 ? TBPF_NORMAL : TBPF_INDETERMINATE;
	case PF_PROGRESS_ERROR: return TBPF_ERROR;
	case PF_PROGRESS_PAUSED: return TBPF_PAUSED;
	case PF_PROGRESS_NONE: return TBPF_NOPROGRESS;
	}
	return TBPF_NOPROGRESS;
}

static void apply_progress(ITaskbarList3* list, HWND hwnd, const pf_progress state, const uint64_t done,
                           const uint64_t total)
{
	const TBPFLAG flag = progress_flag(state, total);
	(void)ITaskbarList3_SetProgressState(list, hwnd, flag);
	if (flag == TBPF_NOPROGRESS || flag == TBPF_INDETERMINATE || total == 0)
	{
		return;
	}
	(void)ITaskbarList3_SetProgressValue(list, hwnd, done > total ? total : done, total);
}

static bool foreground_is_ours(void)
{
	DWORD process = 0;
	GetWindowThreadProcessId(GetForegroundWindow(), &process);
	return process == GetCurrentProcessId();
}

dd_status pf_taskbar_progress(const uint64_t window, const pf_progress state, const uint64_t done, const uint64_t total)
{
	if (!pf_window_exists(window))
	{
		return DD_NOT_FOUND;
	}
	if ((uint32_t)state > PF_PROGRESS_PAUSED)
	{
		return DD_INVALID_ARGUMENT;
	}
	HWND hwnd = (HWND)pf_window_native(window);
	pf_native* native = win_native_of(hwnd);
	if (native == NULL)
	{
		return DD_NOT_FOUND;
	}
	ITaskbarList3* list = taskbar_list();
	if (list == NULL)
	{
		return DD_UNSUPPORTED;
	}
	const bool was_shown = native->progress_state != PF_PROGRESS_NONE;
	/* Kept in the window's record first, so the button shows it again if Windows makes it again. */
	native->progress_state = (uint8_t)state;
	native->progress_done = done;
	native->progress_total = total;
	apply_progress(list, hwnd, state, done, total);
	/* Work that ends while the user is elsewhere asks for their attention, as the application's progress always has. */
	if (state == PF_PROGRESS_NONE && was_shown && !foreground_is_ours())
	{
		FLASHWINFO flash;
		memset(&flash, 0, sizeof flash);
		flash.cbSize = sizeof flash;
		flash.hwnd = hwnd;
		flash.dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG;
		(void)FlashWindowEx(&flash);
	}
	return DD_OK;
}

dd_status pf_window_attention(const uint64_t window, const bool attention)
{
	if (!pf_window_exists(window))
	{
		return DD_NOT_FOUND;
	}
	HWND hwnd = (HWND)pf_window_native(window);
	if (hwnd == NULL)
	{
		return DD_NOT_FOUND;
	}
	FLASHWINFO flash;
	memset(&flash, 0, sizeof flash);
	flash.cbSize = sizeof flash;
	flash.hwnd = hwnd;
	/* Flashing on the taskbar until the window is activated; without the caption, and without taking the keyboard. */
	flash.dwFlags = attention ? (FLASHW_TRAY | FLASHW_TIMERNOFG) : FLASHW_STOP;
	(void)FlashWindowEx(&flash);
	return DD_OK;
}

void win_shell_taskbar_created(pf_native* n)
{
	if (n->progress_state == PF_PROGRESS_NONE || n->hwnd == NULL)
	{
		return;
	}
	ITaskbarList3* list = taskbar_list();
	if (list == NULL)
	{
		return;
	}
	apply_progress(list, n->hwnd, (pf_progress)n->progress_state, n->progress_done, n->progress_total);
}

/* ---- Keeping the machine awake ----------------------------------------------------------------------------------- */

dd_status pf_keep_awake(const bool awake)
{
	const EXECUTION_STATE state = awake ? (ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED) : ES_CONTINUOUS;
	if (SetThreadExecutionState(state) == 0)
	{
		win_log_failure("pf_keep_awake", "SetThreadExecutionState", GetLastError());
		return DD_IO;
	}
	shell.keeping_awake = awake;
	return DD_OK;
}

/* ---- The tray ---------------------------------------------------------------------------------------------------- */

/* The icon as the shell takes it: a 32-bit picture, with its alpha, and a mask that is clear everywhere. Null where the
   picture is not one the shell takes, or the system refuses it. */
static HICON icon_from(const dd_image_view* image)
{
	if (image->pixels == NULL || image->format != DD_PIXEL_BGRA8)
	{
		return NULL;
	}
	if (image->width <= 0 || image->height <= 0 || image->width > 256 || image->height > 256)
	{
		return NULL;
	}
	if (image->stride < (ptrdiff_t)image->width * 4)
	{
		return NULL;
	}
	BITMAPINFO info;
	memset(&info, 0, sizeof info);
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = image->width;
	info.bmiHeader.biHeight = -image->height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = NULL;
	HDC dc = GetDC(NULL);
	HBITMAP color = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
	if (dc != NULL)
	{
		ReleaseDC(NULL, dc);
	}
	if (color == NULL || bits == NULL)
	{
		if (color != NULL)
		{
			DeleteObject(color);
		}
		return NULL;
	}
	const size_t row = (size_t)image->width * 4;
	for (int32_t y = 0; y < image->height; ++y)
	{
		memcpy((uint8_t*)bits + (size_t)y * row, image->pixels + (ptrdiff_t)y * image->stride, row);
	}
	/* A monochrome mask is word-aligned by rows, and clear: the colour bitmap's alpha decides what shows. */
	uint8_t mask[32 * 256];
	const size_t mask_row = (size_t)(((image->width + 15) / 16) * 2);
	memset(mask, 0, mask_row * (size_t)image->height);
	HBITMAP mask_bitmap = CreateBitmap(image->width, image->height, 1, 1, mask);
	if (mask_bitmap == NULL)
	{
		DeleteObject(color);
		return NULL;
	}
	ICONINFO icon_info;
	memset(&icon_info, 0, sizeof icon_info);
	icon_info.fIcon = TRUE;
	icon_info.hbmColor = color;
	icon_info.hbmMask = mask_bitmap;
	HICON icon = CreateIconIndirect(&icon_info);
	DeleteObject(color);
	DeleteObject(mask_bitmap);
	return icon;
}

static NOTIFYICONDATAW tray_data(const win_tray* tray, const UINT flags)
{
	NOTIFYICONDATAW data;
	memset(&data, 0, sizeof data);
	data.cbSize = sizeof data;
	data.hWnd = shell.sink;
	data.uID = WIN_TRAY_ID;
	data.uFlags = flags;
	data.uCallbackMessage = WIN_TRAY_MESSAGE;
	data.hIcon = tray->icon;
	wcsncpy_s(data.szTip, sizeof data.szTip / sizeof data.szTip[0], tray->tooltip, _TRUNCATE);
	return data;
}

/* Adds the icon to the tray and asks for the version 4 callbacks, which carry the place of a keyboard's request; or
   replaces the one there. */
static bool tray_publish(const win_tray* tray, const bool add)
{
	NOTIFYICONDATAW data = tray_data(tray, NIF_MESSAGE | NIF_ICON | NIF_TIP);
	if (!add)
	{
		return Shell_NotifyIconW(NIM_MODIFY, &data) != FALSE;
	}
	if (!Shell_NotifyIconW(NIM_ADD, &data))
	{
		return false;
	}
	data.uVersion = NOTIFYICON_VERSION_4;
	if (!Shell_NotifyIconW(NIM_SETVERSION, &data))
	{
		(void)Shell_NotifyIconW(NIM_DELETE, &data);
		return false;
	}
	return true;
}

/* What the user did, posted to the tray's view: a uint32_t pf_tray_event, then for a menu the screen point and whether
   the keyboard asked. */
static void post_tray(const pf_tray_event what, const POINT* point, const bool keyboard)
{
	if (shell.tray.view == NULL)
	{
		return;
	}
	uint8_t payload[16];
	size_t len = 0;
	const uint32_t kind = (uint32_t)what;
	memcpy(payload, &kind, 4);
	len = 4;
	if (point != NULL)
	{
		const int32_t x = (int32_t)point->x;
		const int32_t y = (int32_t)point->y;
		const uint32_t asked = keyboard ? 1u : 0u;
		memcpy(payload + 4, &x, 4);
		memcpy(payload + 8, &y, 4);
		memcpy(payload + 12, &asked, 4);
		len = 16;
	}
	const dd_status status = pf_post(shell.tray.view, shell.tray.token, shell.tray.generation,
	                                 dd_view_u8_make(payload, len));
	if (status != DD_OK)
	{
		char line[128];
		const dd_string name = dd_status_name(status);
		(void)snprintf(line, sizeof line, "A tray event was dropped: %.*s", (int)name.len, (const char*)name.p);
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("tray"), dd_string_cstr(line));
	}
}

/* The context menu the keyboard asked for, at the icon; at the pointer where the shell does not say where that is. */
static void tray_menu_by_key(void)
{
	POINT point;
	memset(&point, 0, sizeof point);
	NOTIFYICONIDENTIFIER identifier;
	memset(&identifier, 0, sizeof identifier);
	identifier.cbSize = sizeof identifier;
	identifier.hWnd = shell.sink;
	identifier.uID = WIN_TRAY_ID;
	RECT rect;
	memset(&rect, 0, sizeof rect);
	if (SUCCEEDED(Shell_NotifyIconGetRect(&identifier, &rect)))
	{
		point.x = rect.left;
		point.y = rect.bottom;
	}
	else
	{
		GetCursorPos(&point);
	}
	post_tray(PF_TRAY_MENU, &point, true);
}

/* A version 4 callback: the event in lparam's low word, the screen place it is for in wparam. The shell sends the
   mouse's own messages too, before the NIN_SELECT or WM_CONTEXTMENU they come to: only those two are answered, so that
   a click is told once. */
static void tray_callback(const WPARAM wparam, const LPARAM lparam)
{
	switch ((UINT)((uintptr_t)lparam & 0xFFFFu))
	{
	case NIN_SELECT: post_tray(PF_TRAY_ACTIVATE, NULL, false); break;
	case WM_CONTEXTMENU:
	{
		const POINT at = {GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)};
		post_tray(PF_TRAY_MENU, &at, false);
		break;
	}
	case NIN_KEYSELECT: tray_menu_by_key(); break;
	case NIN_BALLOONUSERCLICK: post_tray(PF_TRAY_BALLOON, NULL, false); break;
	default: break;
	}
}

void win_shell_test_tray(struct ui_view* view, const uint64_t token, const uint64_t generation)
{
	shell.tray.view = view;
	shell.tray.token = token;
	shell.tray.generation = generation;
}

dd_status pf_tray_set(const pf_tray_desc* desc)
{
	if (desc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	HICON icon = icon_from(&desc->icon);
	if (icon == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	win_tray next;
	memset(&next, 0, sizeof next);
	next.on = true;
	next.icon = icon;
	next.view = desc->view;
	next.token = desc->token;
	next.generation = desc->generation;
	dd_arena temp;
	win_arena(&temp, 512);
	const wchar_t* tooltip = win_widen(&temp, desc->tooltip);
	if (tooltip != NULL)
	{
		wcsncpy_s(next.tooltip, sizeof next.tooltip / sizeof next.tooltip[0], tooltip, _TRUNCATE);
	}
	dd_arena_free(&temp);
	const bool was_on = shell.tray.on;
	bool published = tray_publish(&next, !was_on);
	/* An icon the shell has lost - Explorer restarted, say - is put back rather than reported as a failure. */
	if (!published && was_on)
	{
		published = tray_publish(&next, true);
	}
	if (!published)
	{
		win_log_failure("pf_tray_set", "Shell_NotifyIcon", GetLastError());
		DestroyIcon(icon);
		return DD_IO;
	}
	HICON previous = shell.tray.icon;
	shell.tray = next;
	if (previous != NULL)
	{
		DestroyIcon(previous);
	}
	return DD_OK;
}

dd_status pf_tray_remove(void)
{
	if (!shell.tray.on)
	{
		return DD_OK;
	}
	NOTIFYICONDATAW data = tray_data(&shell.tray, 0);
	const bool removed = Shell_NotifyIconW(NIM_DELETE, &data) != FALSE;
	shell.tray.on = false;
	if (!removed)
	{
		win_log_failure("pf_tray_remove", "Shell_NotifyIcon(NIM_DELETE)", GetLastError());
		return DD_IO;
	}
	return DD_OK;
}

dd_status pf_tray_balloon(const dd_string title, const dd_string text, const pf_balloon_kind kind)
{
	if (!shell.tray.on)
	{
		return DD_NOT_FOUND;
	}
	dd_arena temp;
	win_arena(&temp, 1024);
	const wchar_t* wide_title = win_widen(&temp, title);
	const wchar_t* wide_text = win_widen(&temp, text);
	NOTIFYICONDATAW data = tray_data(&shell.tray, NIF_INFO);
	if (wide_title != NULL)
	{
		wcsncpy_s(data.szInfoTitle, sizeof data.szInfoTitle / sizeof data.szInfoTitle[0], wide_title, _TRUNCATE);
	}
	if (wide_text != NULL)
	{
		wcsncpy_s(data.szInfo, sizeof data.szInfo / sizeof data.szInfo[0], wide_text, _TRUNCATE);
	}
	data.dwInfoFlags = kind == PF_BALLOON_WARNING ? NIIF_WARNING : kind == PF_BALLOON_ERROR ? NIIF_ERROR : NIIF_INFO;
	const bool shown = Shell_NotifyIconW(NIM_MODIFY, &data) != FALSE;
	dd_arena_free(&temp);
	if (!shown)
	{
		win_log_failure("pf_tray_balloon", "Shell_NotifyIcon(NIM_MODIFY)", GetLastError());
		return DD_IO;
	}
	return DD_OK;
}

/* ---- Spelling ---------------------------------------------------------------------------------------------------- */

/* The spell checker's factory class and interface. The SDK declares both without defining them, and no import library
   does, so they are named here with the values its headers give. */
static const GUID spell_factory_class = {0x7AB36653, 0x1796, 0x484B, {0xBD, 0xFA, 0xE7, 0x4F, 0x1D, 0xB7, 0xC1, 0xDC}};
static const GUID spell_factory_iid = {0x8E018A9D, 0x2415, 0x4677, {0xBF, 0x08, 0x79, 0x4E, 0xA6, 0x1F, 0x94, 0xBB}};

static ISpellCheckerFactory* spell_factory(void)
{
	if (shell.factory != NULL || shell.factory_failed || !win.com_up)
	{
		return shell.factory;
	}
	ISpellCheckerFactory* factory = NULL;
	const HRESULT made = CoCreateInstance(&spell_factory_class, NULL, CLSCTX_INPROC_SERVER, &spell_factory_iid,
	                                      (void**)&factory);
	if (FAILED(made) || factory == NULL)
	{
		shell.factory_failed = true;
		win_log_failure("pf_spell_host", "CoCreateInstance(SpellCheckerFactory)", (DWORD)made);
		return NULL;
	}
	shell.factory = factory;
	return factory;
}

/* The tag a request names: the user's own where it names none - English where the user's has no dictionary, which the
   caller decides. False where the tag is too long to be one. */
static bool resolve_language(const dd_string requested, wchar_t* tag)
{
	if (requested.len == 0)
	{
		if (GetUserDefaultLocaleName(tag, LOCALE_NAME_MAX_LENGTH) == 0)
		{
			wcscpy_s(tag, LOCALE_NAME_MAX_LENGTH, L"en-US");
		}
		return true;
	}
	dd_arena temp;
	win_arena(&temp, 256);
	bool ok = false;
	const wchar_t* wide = win_widen(&temp, requested);
	if (wide != NULL && wcslen(wide) < LOCALE_NAME_MAX_LENGTH)
	{
		wcscpy_s(tag, LOCALE_NAME_MAX_LENGTH, wide);
		ok = true;
	}
	dd_arena_free(&temp);
	return ok;
}

static bool dictionary_for(ISpellCheckerFactory* factory, const wchar_t* tag)
{
	BOOL supported = FALSE;
	return SUCCEEDED(ISpellCheckerFactory_IsSupported(factory, tag, &supported)) && supported;
}

/* The dictionary the platform makes a checker of: the user's language, or English where the user's has none. */
static bool spell_available(void)
{
	ISpellCheckerFactory* factory = spell_factory();
	if (factory == NULL)
	{
		return false;
	}
	wchar_t tag[LOCALE_NAME_MAX_LENGTH];
	if (!resolve_language(dd_string_make(NULL, 0), tag))
	{
		return false;
	}
	return dictionary_for(factory, tag) || dictionary_for(factory, L"en-US");
}

/* A word as UTF-16 with its terminator, into out. False for a word that is empty or too long to ask about. */
static bool wide_word(const dd_string word, const win_wide_slice out)
{
	if (word.len == 0 || word.len >= out.len)
	{
		return false;
	}
	const int count = MultiByteToWideChar(CP_UTF8, 0, (const char*)word.p, (int)word.len, out.p, (int)out.len - 1);
	if (count <= 0)
	{
		return false;
	}
	out.p[count] = 0;
	return true;
}

/* spell.dic in the application's data folder, as UTF-16 in arena; false where the application has no data folder. */
static bool dictionary_name(dd_arena* arena, wchar_t** out)
{
	uint8_t folder_storage[4096];
	dd_string folder = dd_string_make(NULL, 0);
	if (pf_app_data_folder(ld_slice_u8_make(folder_storage, sizeof folder_storage), &folder) != DD_OK)
	{
		return false;
	}
	static const char file[] = "\\spell.dic";
	const size_t length = folder.len + sizeof file - 1;
	uint8_t* text = (uint8_t*)dd_arena_alloc_uninit(arena, length, 1);
	if (text == NULL)
	{
		return false;
	}
	memcpy(text, folder.p, folder.len);
	memcpy(text + folder.len, file, sizeof file - 1);
	*out = win_widen(arena, dd_string_make(text, length));
	return *out != NULL;
}

/* The user's words, one a line, which the checker ignores for this run: it knows them, and they stay in spell.dic. Add
   would also write each one to the user's Windows dictionary at every start, so it is not used here. A line may end in
   a carriage return; an empty one is nothing. */
static void load_dictionary(ISpellChecker* checker)
{
	dd_arena temp;
	win_arena(&temp, 16384);
	wchar_t* path = NULL;
	if (dictionary_name(&temp, &path))
	{
		HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
		                          FILE_ATTRIBUTE_NORMAL, NULL);
		if (file != INVALID_HANDLE_VALUE)
		{
			LARGE_INTEGER size;
			if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= WIN_SPELL_DICTIONARY_BYTES)
			{
				const size_t bytes = (size_t)size.QuadPart;
				uint8_t* text = (uint8_t*)dd_arena_alloc_uninit(&temp, bytes, 1);
				DWORD read = 0;
				if (text != NULL && ReadFile(file, text, (DWORD)bytes, &read, NULL))
				{
					size_t start = 0;
					for (size_t at = 0; at <= read; ++at)
					{
						if (at != read && text[at] != '\n')
						{
							continue;
						}
						size_t end = at;
						if (end > start && text[end - 1] == '\r')
						{
							--end;
						}
						if (end > start)
						{
							const dd_arena_mark mark = dd_arena_save(&temp);
							const wchar_t* word = win_widen(&temp, dd_string_make(text + start, end - start));
							if (word != NULL)
							{
								(void)ISpellChecker_Ignore(checker, word);
							}
							dd_arena_restore(&temp, mark);
						}
						start = at + 1;
					}
				}
			}
			CloseHandle(file);
		}
	}
	dd_arena_free(&temp);
}

static void spell_load(win_spell_entry* entry)
{
	if (entry->loaded)
	{
		return;
	}
	entry->loaded = true;
	ISpellCheckerFactory* factory = spell_factory();
	if (factory == NULL)
	{
		return;
	}
	const HRESULT made = ISpellCheckerFactory_CreateSpellChecker(factory, entry->language, &entry->checker);
	if (FAILED(made) || entry->checker == NULL)
	{
		entry->checker = NULL;
		win_log_failure("pf_spell_host", "CreateSpellChecker", (DWORD)made);
		return;
	}
	load_dictionary(entry->checker);
}

static bool spell_is_word_valid(win_spell_entry* entry, const dd_string word)
{
	spell_load(entry);
	wchar_t text[WIN_SPELL_WORD];
	if (entry->checker == NULL || !wide_word(word, win_wide_slice_make(text, WIN_SPELL_WORD)))
	{
		return true;
	}
	IEnumSpellingError* errors = NULL;
	if (FAILED(ISpellChecker_Check(entry->checker, text, &errors)) || errors == NULL)
	{
		return true;
	}
	ISpellingError* error = NULL;
	/* A word with an error in it is one the dictionary does not know; a word with none gives no error back. */
	const bool valid = IEnumSpellingError_Next(errors, &error) != S_OK;
	if (error != NULL)
	{
		ISpellingError_Release(error);
	}
	IEnumSpellingError_Release(errors);
	return valid;
}

/* Appends a word to spell.dic in the data folder, one to a line, as UTF-8. */
static void append_dictionary(const dd_string word)
{
	dd_arena temp;
	win_arena(&temp, 1024);
	wchar_t* path = NULL;
	if (dictionary_name(&temp, &path))
	{
		HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL,
		                          NULL);
		if (file != INVALID_HANDLE_VALUE)
		{
			DWORD written = 0;
			(void)WriteFile(file, word.p, (DWORD)word.len, &written, NULL);
			(void)WriteFile(file, "\n", 1, &written, NULL);
			CloseHandle(file);
		}
	}
	dd_arena_free(&temp);
}

static win_spell_entry* spell_entry_for(const wchar_t* tag)
{
	for (size_t i = 0; i < WIN_SPELL_LANGUAGES; ++i)
	{
		if (shell.spell[i].used && CompareStringOrdinal(shell.spell[i].language, -1, tag, -1, TRUE) == CSTR_EQUAL)
		{
			return &shell.spell[i];
		}
	}
	for (size_t i = 0; i < WIN_SPELL_LANGUAGES; ++i)
	{
		win_spell_entry* entry = &shell.spell[i];
		if (entry->used)
		{
			continue;
		}
		entry->used = true;
		wcscpy_s(entry->language, LOCALE_NAME_MAX_LENGTH, tag);
		return entry;
	}
	return NULL;
}

static win_spell_entry* spell_entry_of(const pf_spell spell)
{
	if (spell.native == 0 || spell.native > WIN_SPELL_LANGUAGES)
	{
		return NULL;
	}
	win_spell_entry* entry = &shell.spell[spell.native - 1];
	return entry->used ? entry : NULL;
}

dd_status pf_spell_open(const dd_string language, pf_spell* out)
{
	memset(out, 0, sizeof *out);
	ISpellCheckerFactory* factory = spell_factory();
	if (factory == NULL)
	{
		return DD_UNSUPPORTED;
	}
	wchar_t tag[LOCALE_NAME_MAX_LENGTH];
	if (!resolve_language(language, tag))
	{
		return DD_INVALID_ARGUMENT;
	}
	bool supported = dictionary_for(factory, tag);
	/* The user's own language, where it has no dictionary, is English; a language named by its tag is not. */
	if (!supported && language.len == 0 && wcscmp(tag, L"en-US") != 0)
	{
		wcscpy_s(tag, LOCALE_NAME_MAX_LENGTH, L"en-US");
		supported = dictionary_for(factory, tag);
	}
	if (!supported)
	{
		return DD_NOT_FOUND;
	}
	win_spell_entry* entry = spell_entry_for(tag);
	if (entry == NULL)
	{
		return DD_LIMIT;
	}
	out->native = (uintptr_t)(entry - shell.spell) + 1;
	return DD_OK;
}

bool pf_spell_check(const pf_spell spell, const dd_string word)
{
	win_spell_entry* entry = spell_entry_of(spell);
	return entry == NULL || spell_is_word_valid(entry, word);
}

dd_status pf_spell_suggest(const pf_spell spell, const dd_string word, const dd_slice_u8 storage,
                           const dd_slice_string out, size_t* count)
{
	*count = 0;
	win_spell_entry* entry = spell_entry_of(spell);
	if (entry == NULL)
	{
		return DD_OK;
	}
	spell_load(entry);
	wchar_t text[WIN_SPELL_WORD];
	if (entry->checker == NULL || !wide_word(word, win_wide_slice_make(text, WIN_SPELL_WORD)))
	{
		return DD_OK;
	}
	IEnumString* list = NULL;
	if (FAILED(ISpellChecker_Suggest(entry->checker, text, &list)) || list == NULL)
	{
		return DD_OK;
	}
	dd_arena words;
	dd_arena_init(&words, storage);
	size_t found = 0;
	bool fits = true;
	LPOLESTR suggestion = NULL;
	while (found < WIN_SPELL_SUGGESTIONS && IEnumString_Next(list, 1, &suggestion, NULL) == S_OK)
	{
		if (suggestion != NULL)
		{
			const dd_string copy = win_narrow(&words, win_wide_cstr(suggestion));
			if (copy.p == NULL || found >= out.len)
			{
				fits = false;
			}
			else
			{
				out.p[found++] = copy;
			}
			CoTaskMemFree(suggestion);
		}
		suggestion = NULL;
		if (!fits)
		{
			break;
		}
	}
	IEnumString_Release(list);
	if (!fits)
	{
		return DD_TOO_SMALL;
	}
	*count = found;
	return DD_OK;
}

dd_status pf_spell_add(const pf_spell spell, const dd_string word)
{
	win_spell_entry* entry = spell_entry_of(spell);
	if (entry == NULL)
	{
		return DD_NOT_FOUND;
	}
	spell_load(entry);
	wchar_t text[WIN_SPELL_WORD];
	if (entry->checker == NULL)
	{
		return DD_UNSUPPORTED;
	}
	if (!wide_word(word, win_wide_slice_make(text, WIN_SPELL_WORD)))
	{
		return DD_INVALID_ARGUMENT;
	}
	(void)ISpellChecker_Add(entry->checker, text);
	append_dictionary(word);
	/* A checker answers from the words it had when it was made, so the next one is made now: the word is valid at
	   once. */
	ISpellChecker_Release(entry->checker);
	entry->checker = NULL;
	entry->loaded = false;
	spell_load(entry);
	return DD_OK;
}
/* ---- The sink and the run ---------------------------------------------------------------------------------------- */

void win_shell_attach(HWND sink)
{
	memset(&shell, 0, sizeof shell);
	shell.sink = sink;
	shell.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
}

/* Called before the sink is destroyed, once every window is closed: the tray and the keep-awake state are the system's,
   and the COM objects are released while COM is still up. */
void win_shell_detach(HWND sink)
{
	(void)sink;
	if (shell.tray.on)
	{
		NOTIFYICONDATAW data = tray_data(&shell.tray, 0);
		(void)Shell_NotifyIconW(NIM_DELETE, &data);
	}
	if (shell.tray.icon != NULL)
	{
		DestroyIcon(shell.tray.icon);
	}
	if (shell.keeping_awake)
	{
		(void)SetThreadExecutionState(ES_CONTINUOUS);
	}
	for (size_t i = 0; i < WIN_SPELL_LANGUAGES; ++i)
	{
		win_spell_entry* entry = &shell.spell[i];
		if (!entry->used)
		{
			continue;
		}
		if (entry->checker != NULL)
		{
			ISpellChecker_Release(entry->checker);
		}
	}
	if (shell.factory != NULL)
	{
		ISpellCheckerFactory_Release(shell.factory);
	}
	if (shell.taskbar != NULL)
	{
		ITaskbarList3_Release(shell.taskbar);
	}
	memset(&shell, 0, sizeof shell);
}

/* A message the sink got that the core did not take: the tray's callback, and the shell's own TaskbarCreated, which
   says the taskbar - and so the tray - was made again. */
bool win_shell_message(const UINT message, const WPARAM wparam, const LPARAM lparam, LRESULT* result)
{
	if (message == WIN_TRAY_MESSAGE)
	{
		tray_callback(wparam, lparam);
		*result = 0;
		return true;
	}
	if (shell.taskbar_created != 0 && message == shell.taskbar_created)
	{
		if (shell.tray.on && !tray_publish(&shell.tray, true))
		{
			win_log_failure("pf_tray_set", "TaskbarCreated: Shell_NotifyIcon", GetLastError());
		}
		*result = 0;
		return true;
	}
	return false;
}

uint32_t win_shell_caps(void)
{
	uint32_t caps = PF_CAP_TRAY | PF_CAP_NOTIFICATIONS;
	if (taskbar_list() != NULL)
	{
		caps |= PF_CAP_TASKBAR_PROGRESS;
	}
	if (spell_available())
	{
		caps |= PF_CAP_SPELLING;
	}
	return caps;
}
