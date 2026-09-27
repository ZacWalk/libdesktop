// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system as a window shows it, on Windows: the theme - dark, high contrast, the accent - its colours, the
// screens and their scale and refresh, the caret's blink, and what this platform can do. It is fenced: it calls the
// system.

#include "win_internal.h"

#include <dwmapi.h>
#include <psapi.h>
#include <shellscalingapi.h>
#include <string.h>

/* ---- The theme --------------------------------------------------------------------------------------------------- */

pf_appearance pf_system_appearance(void)
{
	pf_appearance result;
	memset(&result, 0, sizeof result);
	HIGHCONTRASTW contrast;
	memset(&contrast, 0, sizeof contrast);
	contrast.cbSize = sizeof contrast;
	result.high_contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, contrast.cbSize, &contrast, 0) != FALSE &&
	                       (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
	/* The applications' preference, not SystemUsesLightTheme, which is the taskbar's. A system that keeps neither -
	   Windows before 10 - is light. */
	DWORD light = 1;
	DWORD size = sizeof light;
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
	                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size) == ERROR_SUCCESS)
	{
		result.dark = light == 0;
	}
	DWORD colour = 0;
	BOOL opaque = FALSE;
	if (SUCCEEDED(DwmGetColorizationColor(&colour, &opaque)))
	{
		const uint32_t r = (colour >> 16) & 0xffu;
		const uint32_t g = (colour >> 8) & 0xffu;
		const uint32_t b = colour & 0xffu;
		result.accent = 0xff000000u | (b << 16) | (g << 8) | r;
	}
	return result;
}

uint32_t pf_system_color_value(pf_system_color color)
{
	int index = -1;
	switch (color)
	{
	case PF_COLOR_WINDOW: index = COLOR_WINDOW; break;
	case PF_COLOR_WINDOW_TEXT: index = COLOR_WINDOWTEXT; break;
	case PF_COLOR_DESKTOP: index = COLOR_DESKTOP; break;
	case PF_COLOR_BUTTON_FACE: index = COLOR_BTNFACE; break;
	case PF_COLOR_BUTTON_TEXT: index = COLOR_BTNTEXT; break;
	case PF_COLOR_HIGHLIGHT: index = COLOR_HIGHLIGHT; break;
	case PF_COLOR_HIGHLIGHT_TEXT: index = COLOR_HIGHLIGHTTEXT; break;
	case PF_COLOR_GRAY_TEXT: index = COLOR_GRAYTEXT; break;
	case PF_COLOR_SCROLLBAR: index = COLOR_SCROLLBAR; break;
	}
	if (index < 0)
	{
		return 0;
	}
	return 0xff000000u | (uint32_t)GetSysColor(index);
}

uint32_t pf_caret_blink_ms(void)
{
	const UINT ms = GetCaretBlinkTime();
	return ms == INFINITE || ms == 0 ? 0 : (uint32_t)ms;
}

/* ---- The screens ------------------------------------------------------------------------------------------------- */

enum
{
	MAX_LISTED = 32
};

typedef struct listing
{
	pf_monitor items[MAX_LISTED];
	wchar_t views[MAX_LISTED][CCHDEVICENAME];
	size_t count;
} listing;

static BOOL CALLBACK add_monitor(HMONITOR handle, HDC dc, LPRECT rect, LPARAM data)
{
	(void)dc;
	(void)rect;
	listing* list = (listing*)data;
	MONITORINFOEXW info;
	memset(&info, 0, sizeof info);
	info.cbSize = sizeof info;
	if (!GetMonitorInfoW(handle, (MONITORINFO*)&info))
	{
		return TRUE;
	}
	if (list->count >= MAX_LISTED)
	{
		list->count += 1;
		return TRUE;
	}
	pf_monitor* m = &list->items[list->count];
	memset(m, 0, sizeof *m);
	m->bounds = win_rect(info.rcMonitor);
	m->work = win_rect(info.rcWork);
	m->primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
	UINT dpi_x = 96;
	UINT dpi_y = 96;
	if (FAILED(GetDpiForMonitor(handle, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y)) || dpi_x == 0)
	{
		dpi_x = 96;
	}
	m->scale = (double)dpi_x / 96.0;
	m->refresh_hz = 60;
	DEVMODEW mode;
	memset(&mode, 0, sizeof mode);
	mode.dmSize = sizeof mode;
	if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
	{
		m->refresh_hz = mode.dmDisplayFrequency;
	}
	wcsncpy_s(list->views[list->count], CCHDEVICENAME, info.szDevice, _TRUNCATE);
	++list->count;
	return TRUE;
}

static void copy_utf8(const win_chars field, const wchar_t* text)
{
	if (field.len == 0)
	{
		return;
	}
	field.p[0] = 0;
	if (text == NULL || text[0] == 0)
	{
		return;
	}
	const int written = WideCharToMultiByte(CP_UTF8, 0, text, -1, field.p, (int)field.len, NULL, NULL);
	if (written <= 0)
	{
		field.p[0] = 0;
	}
	field.p[field.len - 1] = 0;
}

/* The path and the name the display configuration gives each screen, by the GDI name of the view it shows
   (\\.\DISPLAY1). */
static void name_screens(listing* list, const dd_allocator* alloc)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, alloc, 16 * 1024);
	const dd_arena_mark start = dd_arena_save(&arena);
	DISPLAYCONFIG_PATH_INFO* paths = NULL;
	DISPLAYCONFIG_MODE_INFO* modes = NULL;
	UINT32 path_count = 0;
	UINT32 mode_count = 0;
	LONG status = ERROR_INSUFFICIENT_BUFFER;
	for (int attempt = 0; attempt < 3 && status == ERROR_INSUFFICIENT_BUFFER; ++attempt)
	{
		dd_arena_restore(&arena, start);
		status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
		if (status != ERROR_SUCCESS)
		{
			break;
		}
		paths = (DISPLAYCONFIG_PATH_INFO*)dd_arena_array(&arena, path_count + 1, sizeof *paths, 8);
		modes = (DISPLAYCONFIG_MODE_INFO*)dd_arena_array(&arena, mode_count + 1, sizeof *modes, 8);
		if (paths == NULL || modes == NULL)
		{
			status = ERROR_OUTOFMEMORY;
			break;
		}
		status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths, &mode_count, modes, NULL);
	}
	if (status == ERROR_SUCCESS)
	{
		for (UINT32 i = 0; i < path_count; ++i)
		{
			DISPLAYCONFIG_SOURCE_DEVICE_NAME source;
			memset(&source, 0, sizeof source);
			source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
			source.header.size = sizeof source;
			source.header.adapterId = paths[i].sourceInfo.adapterId;
			source.header.id = paths[i].sourceInfo.id;
			DISPLAYCONFIG_TARGET_DEVICE_NAME target;
			memset(&target, 0, sizeof target);
			target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
			target.header.size = sizeof target;
			target.header.adapterId = paths[i].targetInfo.adapterId;
			target.header.id = paths[i].targetInfo.id;
			if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
			    DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS)
			{
				continue;
			}
			for (size_t m = 0; m < list->count && m < MAX_LISTED; ++m)
			{
				/* A view shown on several screens at once, as a duplicated desktop is, takes the first. */
				if (list->items[m].id[0] != 0 || wcscmp(list->views[m], source.viewGdiDeviceName) != 0)
				{
					continue;
				}
				copy_utf8(win_chars_make(list->items[m].id, sizeof list->items[m].id), target.monitorDevicePath);
				copy_utf8(win_chars_make(list->items[m].name, sizeof list->items[m].name),
				          target.monitorFriendlyDeviceName);
			}
		}
	}
	dd_arena_free(&arena);
	/* Where the configuration cannot say, the view's own name, which holds while the screens stay as they are. */
	for (size_t m = 0; m < list->count && m < MAX_LISTED; ++m)
	{
		if (list->items[m].id[0] == 0)
		{
			copy_utf8(win_chars_make(list->items[m].id, sizeof list->items[m].id), list->views[m]);
		}
	}
}

dd_status pf_monitors(pf_monitor_slice out, size_t* count)
{
	/* The screens may be queried outside a run as well as in one. */
	const dd_allocator* alloc = pf_core_alloc();
	if (alloc == NULL)
	{
		alloc = sys_heap_allocator();
	}
	listing* list = (listing*)dd_alloc(alloc, sizeof *list);
	if (list == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(list, 0, sizeof *list);
	if (!EnumDisplayMonitors(NULL, NULL, add_monitor, (LPARAM)list))
	{
		dd_free(alloc, list, sizeof *list);
		return DD_IO;
	}
	name_screens(list, alloc);
	const size_t listed = list->count < MAX_LISTED ? list->count : MAX_LISTED;
	/* The primary first, the rest in the order the system gave them. */
	size_t order[MAX_LISTED];
	size_t n = 0;
	for (size_t i = 0; i < listed; ++i)
	{
		if (list->items[i].primary)
		{
			order[n++] = i;
		}
	}
	for (size_t i = 0; i < listed; ++i)
	{
		if (!list->items[i].primary)
		{
			order[n++] = i;
		}
	}
	const size_t total = list->count;
	if (count != NULL)
	{
		*count = total;
	}
	for (size_t i = 0; i < n && i < out.len; ++i)
	{
		out.p[i] = list->items[order[i]];
	}
	dd_free(alloc, list, sizeof *list);
	return total > out.len ? DD_TOO_SMALL : DD_OK;
}

uint32_t pf_native_display_hz(const pf_native* native)
{
	/* The screen the window is most on, or the primary's where there is no window. */
	const wchar_t* device = NULL;
	MONITORINFOEXW info;
	memset(&info, 0, sizeof info);
	info.cbSize = sizeof info;
	if (native != NULL && native->hwnd != NULL)
	{
		const HMONITOR monitor = MonitorFromWindow(native->hwnd, MONITOR_DEFAULTTONEAREST);
		if (monitor != NULL && GetMonitorInfoW(monitor, (MONITORINFO*)&info))
		{
			device = info.szDevice;
		}
	}
	DEVMODEW mode;
	memset(&mode, 0, sizeof mode);
	mode.dmSize = sizeof mode;
	if (EnumDisplaySettingsW(device, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
	{
		return mode.dmDisplayFrequency;
	}
	return 60;
}

/* ---- What this platform can do ----------------------------------------------------------------------------------- */

dd_string pf_system_description(void)
{
	return dd_string_cstr(win.description[0] != 0 ? win.description : "Windows");
}

/* The part of the working set no other process shares: what diagnostics call the private memory. QueryWorkingSet fills
   one word for each page, and the working set can grow between sizing the buffer and filling it, so the retries are
   bounded. */
static bool private_working_set(uint64_t* bytes)
{
	const dd_allocator* alloc = pf_core_alloc();
	if (alloc == NULL)
	{
		return false;
	}
	SYSTEM_INFO info;
	GetSystemInfo(&info);
	size_t capacity = (size_t)1 << 16;
	for (int attempt = 0; attempt < 8; ++attempt)
	{
		ULONG_PTR* pages = (ULONG_PTR*)dd_alloc(alloc, capacity * sizeof *pages);
		if (pages == NULL)
		{
			return false;
		}
		if (QueryWorkingSet(GetCurrentProcess(), pages, (DWORD)(capacity * sizeof *pages)))
		{
			const size_t count = pages[0] < capacity - 1 ? (size_t)pages[0] : capacity - 1;
			uint64_t privates = 0;
			/* PSAPI_WORKING_SET_BLOCK's bit 8 is Shared. */
			for (size_t i = 1; i <= count; ++i)
			{
				if ((pages[i] & ((ULONG_PTR)1 << 8)) == 0)
				{
					++privates;
				}
			}
			dd_free(alloc, pages, capacity * sizeof *pages);
			*bytes = privates * info.dwPageSize;
			return true;
		}
		const DWORD error = GetLastError();
		dd_free(alloc, pages, capacity * sizeof *pages);
		if (error != ERROR_BAD_LENGTH)
		{
			return false;
		}
		capacity *= 2;
	}
	return false;
}

static void add_megabytes(pf_fact_fn add, void* ctx, const char* name, uint64_t bytes)
{
	uint8_t storage[24];
	ld_string_buf b = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
	ld_string_buf_add_u64(&b, bytes / (1024 * 1024));
	add(ctx, dd_string_cstr(name), ld_string_buf_text(&b));
}

void pf_native_facts(pf_fact_fn add, void* ctx)
{
	const dd_string graphics = win_gpu_description();
	if (graphics.len != 0)
	{
		add(ctx, dd_string_cstr("graphics"), graphics);
	}
	uint64_t privates = 0;
	if (private_working_set(&privates))
	{
		add_megabytes(add, ctx, "memory_private_mb", privates);
	}
	PROCESS_MEMORY_COUNTERS counters;
	memset(&counters, 0, sizeof counters);
	counters.cb = sizeof counters;
	if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters))
	{
		add_megabytes(add, ctx, "memory_peak_mb", counters.PeakWorkingSetSize);
	}
}

uint32_t pf_capabilities(void)
{
	uint32_t caps = PF_CAP_POPUPS | PF_CAP_LAYERED | PF_CAP_DRAWN_CAPTION | PF_CAP_DARK_CAPTION;
	if (win.gpu_allowed && win_gpu_usable())
	{
		caps |= PF_CAP_GPU;
	}
	caps |= win_clipboard_caps() | win_drag_caps() | win_dialogs_caps() | win_shell_caps() | win_audio_caps() |
	        win_access_caps();
	return caps;
}

void* pf_gpu_device(void)
{
	return win.gpu_allowed ? win_gpu_device() : NULL;
}

dd_string pf_gpu_description(void)
{
	return win.gpu_allowed ? win_gpu_description() : dd_string_make(NULL, 0);
}

/* ---- Times as the user writes them ------------------------------------------------------------------------------- */

enum
{
	TIME_PART_CHARS = 64
};

static dd_status time_to_utf8(const wchar_t* text, int chars, dd_slice_u8 out, size_t* len)
{
	const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, chars, NULL, 0, NULL, NULL);
	if (bytes <= 0)
	{
		return DD_UNSUPPORTED;
	}
	*len = (size_t)bytes;
	if ((size_t)bytes > out.len)
	{
		return DD_TOO_SMALL;
	}
	return WideCharToMultiByte(CP_UTF8, 0, text, chars, (char*)out.p, bytes, NULL, NULL) == bytes ? DD_OK
	                                                                                              : DD_UNSUPPORTED;
}

dd_status pf_format_calendar_day(int64_t local, dd_slice_u8 out, size_t* len)
{
	*len = 0;
	if (local < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const uint64_t ticks = (uint64_t)local;
	const FILETIME file = {(DWORD)(ticks & UINT32_MAX), (DWORD)(ticks >> 32)};
	SYSTEMTIME day;
	if (!FileTimeToSystemTime(&file, &day))
	{
		return DD_INVALID_ARGUMENT;
	}
	wchar_t text[TIME_PART_CHARS];
	const int count = GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &day, NULL, text, TIME_PART_CHARS,
	                                  NULL);
	return count > 1 ? time_to_utf8(text, count - 1, out, len) : DD_UNSUPPORTED;
}

dd_status win_format_time(int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len)
{
	*len = 0;
	/* A FILETIME counts 100-nanosecond intervals from 1601, in UTC. */
	const int64_t epoch_1601 = INT64_C(11644473600);
	if (seconds < -epoch_1601 || seconds > INT64_MAX / 10000000 - epoch_1601)
	{
		return DD_INVALID_ARGUMENT;
	}
	const uint64_t ticks = (uint64_t)(seconds + epoch_1601) * UINT64_C(10000000);
	FILETIME file;
	file.dwLowDateTime = (DWORD)(ticks & UINT32_MAX);
	file.dwHighDateTime = (DWORD)(ticks >> 32);
	SYSTEMTIME universal;
	SYSTEMTIME local;
	if (!FileTimeToSystemTime(&file, &universal) || !SystemTimeToTzSpecificLocalTime(NULL, &universal, &local))
	{
		return DD_INVALID_ARGUMENT;
	}
	wchar_t text[2 * TIME_PART_CHARS + 2];
	size_t at = 0;
	if (style != UI_TIME_TIME)
	{
		const int n = GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, NULL, text, TIME_PART_CHARS,
		                              NULL);
		if (n <= 0)
		{
			return DD_UNSUPPORTED;
		}
		at = (size_t)n - 1;
	}
	if (style == UI_TIME_DATE_TIME)
	{
		text[at++] = L' ';
	}
	if (style != UI_TIME_DATE)
	{
		const int n = GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, NULL, text + at,
		                              TIME_PART_CHARS);
		if (n <= 0)
		{
			return DD_UNSUPPORTED;
		}
		at += (size_t)n - 1;
	}
	return time_to_utf8(text, (int)at, out, len);
}
