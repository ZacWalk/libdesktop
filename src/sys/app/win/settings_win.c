// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows settings stores (settings.h). The application's own store is the registry key Software\<name> where
// it exists, so an existing user keeps the settings there, and otherwise the profile INI <stem>.ini in the data folder. The
// registry keeps each value by type (REG_DWORD, REG_QWORD, REG_SZ, REG_BINARY), a section as a subkey. The profile API keeps
// text, which an INI value is written as quoted and escaped, so a line break is DLE and a letter.

#include "app_win.h"
#include "../settings_internal.h"
#include "libdesktop/sys/settings.h"

#include <stdio.h>

enum
{
	SYS_SETTINGS_WIN_BOM_LEN = 2,
	SYS_SETTINGS_TEXT_MAX = 8192,
	// The escape a line break is written with, and the default that tells an absent value: DLE, which text does not hold.
	SYS_SETTINGS_DLE = 0x10,
	SYS_SETTINGS_ABSENT = 0x10
};

// The wide form of UTF-8 text, in storage of cap units (NUL-terminated). False when it does not fit.
static bool wide_text(dd_string text, wchar_t* out, size_t cap)
{
	return app_win_wide(text, out, cap);
}

// The key a store names under HKEY_CURRENT_USER: the registry's root key, or a section's subkey beneath it.
static HKEY open_root(const sys_settings* s, bool create, bool* created)
{
	wchar_t key[1024];
	if (!wide_text(sys_settings_path(s), key, sizeof key / sizeof key[0]))
	{
		return NULL;
	}
	HKEY hkey = NULL;
	DWORD disposition = 0;
	if (create)
	{
		if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &hkey, &disposition) !=
		    ERROR_SUCCESS)
		{
			return NULL;
		}
		if (created != NULL)
		{
			*created = disposition == REG_CREATED_NEW_KEY;
		}
		return hkey;
	}
	if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &hkey) != ERROR_SUCCESS)
	{
		return NULL;
	}
	return hkey;
}

static HKEY open_section(HKEY root, dd_string section, bool create)
{
	if (section.len == 0)
	{
		return root;
	}
	wchar_t name[512];
	if (!wide_text(section, name, sizeof name / sizeof name[0]))
	{
		return NULL;
	}
	HKEY key = NULL;
	if (create)
	{
		DWORD disposition = 0;
		if (RegCreateKeyExW(root, name, 0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &key, &disposition) != ERROR_SUCCESS)
		{
			return NULL;
		}
		return key;
	}
	if (RegOpenKeyExW(root, name, 0, KEY_READ, &key) != ERROR_SUCCESS)
	{
		return NULL;
	}
	return key;
}

static dd_status registry_get(const sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                              dd_slice_u8 storage, size_t* len)
{
	HKEY root = open_root(s, false, NULL);
	if (root == NULL)
	{
		return DD_NOT_FOUND;
	}
	HKEY key = open_section(root, section, false);
	wchar_t value_name[512];
	if (key == NULL || !wide_text(name, value_name, sizeof value_name / sizeof value_name[0]))
	{
		if (key != NULL && key != root)
		{
			RegCloseKey(key);
		}
		RegCloseKey(root);
		return DD_NOT_FOUND;
	}

	DWORD kind = 0;
	DWORD bytes = 0;
	LSTATUS status = RegQueryValueExW(key, value_name, NULL, &kind, NULL, &bytes);
	const DWORD want = type == SYS_SETTINGS_TYPE_U32     ? REG_DWORD
	                   : type == SYS_SETTINGS_TYPE_U64   ? REG_QWORD
	                   : type == SYS_SETTINGS_TYPE_BYTES ? REG_BINARY
	                                                     : REG_SZ;
	dd_status result = DD_NOT_FOUND;
	if (status == ERROR_SUCCESS && kind == want)
	{
		if (want == REG_SZ)
		{
			// The text is read whole into a bounded buffer, then converted to UTF-8 into storage.
			wchar_t wide[SYS_SETTINGS_TEXT_MAX / 2];
			if (bytes > sizeof wide)
			{
				*len = bytes;
				result = DD_TOO_SMALL;
			}
			else
			{
				status = RegQueryValueExW(key, value_name, NULL, &kind, (LPBYTE)wide, &bytes);
				if (status == ERROR_SUCCESS)
				{
					const size_t units = bytes / sizeof(wchar_t);
					const size_t n = units != 0 && wide[units - 1] == 0 ? units - 1 : units;
					const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, (int)n, NULL, 0, NULL, NULL);
					*len = needed > 0 ? (size_t)needed : 0;
					if (needed < 0)
					{
						result = DD_NOT_FOUND;
					}
					else if (*len > storage.len)
					{
						result = DD_TOO_SMALL;
					}
					else if (needed == 0 || WideCharToMultiByte(CP_UTF8, 0, wide, (int)n, (LPSTR)storage.p, needed,
					                                            NULL, NULL) == needed)
					{
						result = DD_OK;
					}
				}
			}
		}
		else
		{
			*len = bytes;
			if (bytes > storage.len)
			{
				result = DD_TOO_SMALL;
			}
			else
			{
				status = RegQueryValueExW(key, value_name, NULL, &kind, storage.p, &bytes);
				if (status == ERROR_SUCCESS)
				{
					result = DD_OK;
				}
			}
		}
	}

	if (key != root)
	{
		RegCloseKey(key);
	}
	RegCloseKey(root);
	return result;
}

static bool registry_set(sys_settings* s, dd_string section, dd_string name, sys_settings_type type, dd_view_u8 data)
{
	bool created = false;
	HKEY root = open_root(s, true, &created);
	if (root == NULL)
	{
		return false;
	}
	HKEY key = open_section(root, section, true);
	wchar_t value_name[512];
	bool ok = false;
	if (key != NULL && wide_text(name, value_name, sizeof value_name / sizeof value_name[0]))
	{
		if (type == SYS_SETTINGS_TYPE_TEXT)
		{
			// The text is written as UTF-16 with its terminator, in a buffer of its own.
			wchar_t wide[SYS_SETTINGS_TEXT_MAX / 2];
			if (app_win_wide(data.p != NULL ? (dd_string){data.p, data.len} : (dd_string){NULL, 0}, wide,
			                 sizeof wide / sizeof wide[0]))
			{
				ok = RegSetValueExW(key, value_name, 0, REG_SZ, (const BYTE*)wide,
				                    (DWORD)(wcslen(wide) + 1) * sizeof(wchar_t)) == ERROR_SUCCESS;
			}
		}
		else
		{
			const DWORD kind = type == SYS_SETTINGS_TYPE_U32   ? REG_DWORD
			                   : type == SYS_SETTINGS_TYPE_U64 ? REG_QWORD
			                                                   : REG_BINARY;
			ok = RegSetValueExW(key, value_name, 0, kind, data.p, (DWORD)data.len) == ERROR_SUCCESS;
		}
	}
	if (key != NULL && key != root)
	{
		RegCloseKey(key);
	}
	RegCloseKey(root);
	return ok;
}

// ---- The profile API -------------------------------------------------------------------------------------------------

static bool profile_path(const sys_settings* s, wchar_t* out, size_t cap)
{
	return wide_text(sys_settings_path(s), out, cap);
}

// The text a profile holds for a value, as UTF-8 in buf (of cap bytes), unescaped. False when the value is absent.
static bool profile_read(const sys_settings* s, dd_string section, dd_string name, uint8_t* buf, size_t cap,
                         size_t* len)
{
	wchar_t path[1024];
	wchar_t section_w[512];
	wchar_t name_w[512];
	if (!profile_path(s, path, sizeof path / sizeof path[0]) || !wide_text(section, section_w, 512) ||
	    !wide_text(name, name_w, 512))
	{
		return false;
	}

	static const wchar_t absent[] = {SYS_SETTINGS_ABSENT, 0};
	wchar_t value[SYS_SETTINGS_TEXT_MAX / 2];
	const DWORD got = GetPrivateProfileStringW(section_w, name_w, absent, value, SYS_SETTINGS_TEXT_MAX / 2, path);
	if (got == 1 && value[0] == SYS_SETTINGS_ABSENT)
	{
		return false;
	}

	const int needed = WideCharToMultiByte(CP_UTF8, 0, value, (int)got, NULL, 0, NULL, NULL);
	if (needed < 0 || (size_t)needed > cap)
	{
		return false;
	}
	if (needed != 0 && WideCharToMultiByte(CP_UTF8, 0, value, (int)got, (LPSTR)buf, needed, NULL, NULL) != needed)
	{
		return false;
	}
	*len = (size_t)needed;
	return true;
}

// The profile's text, unescaped in place: the escape of a line break and DLE that the application's INI files hold.
static size_t unescape(uint8_t* text, size_t len)
{
	size_t out = 0;
	for (size_t i = 0; i < len; ++i)
	{
		const uint8_t next = i + 1 < len ? text[i + 1] : 0;
		if (text[i] == SYS_SETTINGS_DLE && (next == 'r' || next == 'n' || next == SYS_SETTINGS_DLE))
		{
			text[out++] = next == 'r' ? '\r' : next == 'n' ? '\n' : SYS_SETTINGS_DLE;
			++i;
		}
		else
		{
			text[out++] = text[i];
		}
	}
	return out;
}

// The length of value escaped as the profile keeps it: a line break and DLE take two bytes, DLE and a letter.
static size_t escaped_length(dd_string value)
{
	size_t n = 0;
	for (size_t i = 0; i < value.len; ++i)
	{
		const uint8_t c = value.p[i];
		n += c == '\r' || c == '\n' || c == SYS_SETTINGS_DLE ? 2 : 1;
	}
	return n;
}

// value quoted and escaped as UTF-16 in out, NUL-terminated in cap units. The escapes are ASCII, which UTF-8 never holds
// inside a character, so the text between them converts a run at a time. False when value is not UTF-8 or does not fit.
static bool profile_quoted(dd_string value, wchar_t* out, size_t cap)
{
	// The opening quote now; the closing quote and the terminator are kept room for throughout.
	if (cap < 3)
	{
		return false;
	}
	size_t at = 0;
	out[at++] = L'"';
	size_t start = 0;
	for (size_t i = 0; i <= value.len; ++i)
	{
		const uint8_t c = i < value.len ? value.p[i] : 0;
		const bool escape = i < value.len && (c == '\r' || c == '\n' || c == SYS_SETTINGS_DLE);
		if (i < value.len && !escape)
		{
			continue;
		}
		if (i > start)
		{
			const size_t room = cap - at - 2;
			if (room == 0 || room > INT32_MAX || i - start > INT32_MAX)
			{
				return false;
			}
			const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)(value.p + start), (int)(i - start),
			                                  out + at, (int)room);
			if (n <= 0)
			{
				return false;
			}
			at += (size_t)n;
		}
		if (escape)
		{
			if (cap - at < 4)
			{
				return false;
			}
			out[at++] = SYS_SETTINGS_DLE;
			out[at++] = c == '\r' ? L'r' : c == '\n' ? L'n' : SYS_SETTINGS_DLE;
		}
		start = i + 1;
	}
	out[at++] = L'"';
	out[at] = 0;
	return true;
}

static bool profile_write(const sys_settings* s, dd_string section, dd_string name, dd_string text)
{
	wchar_t path[1024];
	wchar_t section_w[512];
	wchar_t name_w[512];
	if (!profile_path(s, path, sizeof path / sizeof path[0]) || !wide_text(section, section_w, 512) ||
	    !wide_text(name, name_w, 512))
	{
		return false;
	}

	// The value is written quoted and escaped, as the application's INI files hold it; the API strips the quotes on
	// reading. Its UTF-8 must fit the buffer a read takes it back into.
	if (escaped_length(text) + 2 >= SYS_SETTINGS_TEXT_MAX)
	{
		return false;
	}
	wchar_t value[SYS_SETTINGS_TEXT_MAX / 2];
	if (!profile_quoted(text, value, sizeof value / sizeof value[0]))
	{
		return false;
	}
	return WritePrivateProfileStringW(section_w, name_w, value, path) != 0;
}

// A number the profile holds as text: its digits, or a minus sign and digits.
static bool text_to_uint64(const uint8_t* text, size_t len, uint64_t* out, bool* negative)
{
	if (len == 0 || len > 21)
	{
		return false;
	}
	size_t i = 0;
	*negative = text[0] == '-';
	if (*negative)
	{
		i = 1;
	}
	if (i >= len)
	{
		return false;
	}
	uint64_t value = 0;
	for (; i < len; ++i)
	{
		if (text[i] < '0' || text[i] > '9')
		{
			return false;
		}
		value = value * 10 + (text[i] - '0');
	}
	*out = value;
	return true;
}

static dd_status profile_get(const sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                             dd_slice_u8 storage, size_t* len)
{
	uint8_t text[SYS_SETTINGS_TEXT_MAX];
	size_t n = 0;
	if (!profile_read(s, section, name, text, sizeof text, &n))
	{
		return DD_NOT_FOUND;
	}
	n = unescape(text, n);

	if (type == SYS_SETTINGS_TYPE_U32 || type == SYS_SETTINGS_TYPE_U64)
	{
		uint64_t value = 0;
		bool negative = false;
		if (!text_to_uint64(text, n, &value, &negative))
		{
			return DD_NOT_FOUND;
		}
		if (negative)
		{
			value = 0 - value;
		}
		const size_t width = type == SYS_SETTINGS_TYPE_U32 ? 4 : 8;
		*len = width;
		if (storage.len < width)
		{
			return DD_TOO_SMALL;
		}
		for (size_t i = 0; i < width; ++i)
		{
			storage.p[i] = (uint8_t)(value >> (8 * i));
		}
		return DD_OK;
	}
	if (type == SYS_SETTINGS_TYPE_BYTES)
	{
		// Bytes are kept as base64 text.
		const size_t need = sys_settings_base64_decode((dd_string){text, n}, NULL, 0, true);
		*len = need;
		if (need > storage.len)
		{
			return DD_TOO_SMALL;
		}
		(void)sys_settings_base64_decode((dd_string){text, n}, storage.p, storage.len, false);
		return DD_OK;
	}

	*len = n;
	if (n > storage.len)
	{
		return DD_TOO_SMALL;
	}
	if (n != 0)
	{
		memcpy(storage.p, text, n);
	}
	return DD_OK;
}

// ---- The store's operations ------------------------------------------------------------------------------------------

dd_status sys_settings_native_get(const sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                                  dd_slice_u8 storage, size_t* len)
{
	if (s->kind == SYS_SETTINGS_REGISTRY)
	{
		return registry_get(s, section, name, type, storage, len);
	}
	return profile_get(s, section, name, type, storage, len);
}

bool sys_settings_native_set(sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                             dd_view_u8 data)
{
	if (s->kind == SYS_SETTINGS_REGISTRY)
	{
		return registry_set(s, section, name, type, data);
	}
	if (type == SYS_SETTINGS_TYPE_U32 || type == SYS_SETTINGS_TYPE_U64)
	{
		uint64_t value = 0;
		for (size_t i = 0; i < data.len; ++i)
		{
			value |= (uint64_t)data.p[i] << (8 * i);
		}
		uint8_t text[24];
		size_t n = 0;
		do
		{
			text[n++] = (uint8_t)('0' + value % 10);
			value /= 10;
		} while (value != 0);
		for (size_t i = 0; i < n / 2; ++i)
		{
			const uint8_t t = text[i];
			text[i] = text[n - 1 - i];
			text[n - 1 - i] = t;
		}
		return profile_write(s, section, name, (dd_string){text, n});
	}
	if (type == SYS_SETTINGS_TYPE_BYTES)
	{
		uint8_t encoded[SYS_SETTINGS_TEXT_MAX];
		const size_t n = sys_settings_base64_size(data.len);
		if (n > sizeof encoded)
		{
			return false;
		}
		sys_settings_base64_encode(data.p, data.len, encoded);
		return profile_write(s, section, name, (dd_string){encoded, n});
	}
	return profile_write(s, section, name, (dd_string){data.p, data.len});
}

// The profile file's first line: UTF-16 with a byte order mark, which an earlier build wrote for every new file.
static bool create_profile_file(const wchar_t* path, bool* created)
{
	HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_NEW,
	                          FILE_ATTRIBUTE_NORMAL, NULL);
	*created = file != INVALID_HANDLE_VALUE;
	if (file == INVALID_HANDLE_VALUE)
	{
		return GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS;
	}
	const uint8_t bom[SYS_SETTINGS_WIN_BOM_LEN] = {0xff, 0xfe};
	DWORD written = 0;
	const BOOL ok = WriteFile(file, bom, sizeof bom, &written, NULL);
	CloseHandle(file);
	return ok && written == sizeof bom;
}

dd_status sys_settings_open_native(dd_slice_u8 block, const sys_settings_config* config, uint32_t kind, dd_string path,
                                   sys_settings** out, dd_error* error)
{
	if (kind == SYS_SETTINGS_REGISTRY)
	{
		bool created = false;
		sys_settings* s = NULL;
		const dd_status status = sys_settings_make(block, config, kind, path, &s);
		if (status != DD_OK)
		{
			return status;
		}
		HKEY root = open_root(s, true, &created);
		if (root == NULL)
		{
			return app_win_fail(GetLastError(), error);
		}
		RegCloseKey(root);
		s->root_created = created;
		*out = s;
		return DD_OK;
	}

	// A profile: the file is created with its byte order mark when it is missing, and read by the profile API.
	wchar_t wide[1024];
	if (!app_win_wide(path, wide, sizeof wide / sizeof wide[0]))
	{
		return DD_INVALID_ARGUMENT;
	}
	bool created = false;
	if (!create_profile_file(wide, &created))
	{
		return app_win_fail(GetLastError(), error);
	}
	sys_settings* s = NULL;
	const dd_status status = sys_settings_make(block, config, kind, path, &s);
	if (status != DD_OK)
	{
		return status;
	}
	s->root_created = created;
	*out = s;
	return DD_OK;
}

// The application's own store: the registry where the application's key exists, else the profile INI in the folder.
dd_status sys_settings_platform_open(dd_slice_u8 block, const sys_settings_config* config, const sys_app* app,
                                     dd_string folder, sys_settings** out, dd_error* error)
{
	uint8_t key_text[1024];
	ld_string_buf key = ld_string_buf_make((dd_slice_u8){key_text, sizeof key_text});
	ld_string_buf_add(&key, dd_string_cstr("Software\\"));
	ld_string_buf_add(&key, app->name);
	const dd_string key_name = ld_string_buf_text(&key);

	wchar_t wide_key[1024];
	HKEY existing = NULL;
	bool has_key = false;
	if (!key.truncated && app_win_wide(key_name, wide_key, sizeof wide_key / sizeof wide_key[0]))
	{
		has_key = RegOpenKeyExW(HKEY_CURRENT_USER, wide_key, 0, KEY_READ, &existing) == ERROR_SUCCESS;
		if (has_key)
		{
			RegCloseKey(existing);
		}
	}
	if (has_key)
	{
		return sys_settings_open_native(block, config, SYS_SETTINGS_REGISTRY, key_name, out, error);
	}

	uint8_t path_text[SYS_SETTINGS_PATH_MAX];
	ld_string_buf path = ld_string_buf_make((dd_slice_u8){path_text, sizeof path_text});
	ld_string_buf_add(&path, folder);
	ld_string_buf_add(&path, dd_string_cstr("\\"));
	ld_string_buf_add(&path, app->stem);
	ld_string_buf_add(&path, dd_string_cstr(".ini"));
	if (path.truncated)
	{
		return DD_INVALID_ARGUMENT;
	}
	return sys_settings_open_native(block, config, SYS_SETTINGS_PROFILE, ld_string_buf_text(&path), out, error);
}
