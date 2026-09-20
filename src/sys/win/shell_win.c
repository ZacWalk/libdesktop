// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a file's shell description - its type's name from the shell (SHGetFileInfo), and its title, keywords and
// rating from the property store (SHGetPropertyStoreFromParsingName), the properties files.cpp reads.

#include "files_win.h"

#include <propsys.h>
#include <shellapi.h>
#include <shobjidl.h>

// The property keys, resolved by their canonical names: System.Title, System.Keywords and System.Rating.
static bool sys_files_win_keys(PROPERTYKEY* title, PROPERTYKEY* keywords, PROPERTYKEY* rating)
{
	return PSGetPropertyKeyFromName(L"System.Title", title) == S_OK &&
	       PSGetPropertyKeyFromName(L"System.Keywords", keywords) == S_OK &&
	       PSGetPropertyKeyFromName(L"System.Rating", rating) == S_OK;
}

// Joins the strings of a string vector with "; ", in the arena.
static dd_string sys_files_win_join(dd_arena* arena, const PROPVARIANT* value)
{
	size_t units = 0, at = 0;
	wchar_t* text;
	for (ULONG i = 0; i < value->calpwstr.cElems; ++i)
	{
		units += wcslen(value->calpwstr.pElems[i]) + (i != 0 ? 2 : 0);
	}
	text = (wchar_t*)dd_arena_array(arena, units + 1, sizeof(wchar_t), 2);
	if (text == NULL)
	{
		return ld_string_make(NULL, 0);
	}
	for (ULONG i = 0; i < value->calpwstr.cElems; ++i)
	{
		const size_t n = wcslen(value->calpwstr.pElems[i]);
		if (i != 0)
		{
			text[at++] = L';';
			text[at++] = L' ';
		}
		memcpy(text + at, value->calpwstr.pElems[i], n * sizeof(wchar_t));
		at += n;
	}
	text[at] = 0;
	return sys_files_win_text(arena, text, at);
}

// Reads a text property: a string, or a vector of strings joined. Empty where the property is absent.
static dd_string sys_files_win_text_property(IPropertyStore* store, const PROPERTYKEY* key, dd_arena* arena)
{
	PROPVARIANT value;
	dd_string text = {NULL, 0};
	PropVariantInit(&value);
	if (SUCCEEDED(store->lpVtbl->GetValue(store, key, &value)))
	{
		if (value.vt == VT_LPWSTR && value.pwszVal != NULL)
		{
			text = sys_files_win_text(arena, value.pwszVal, wcslen(value.pwszVal));
		}
		else if (value.vt == (VT_VECTOR | VT_LPWSTR) && value.calpwstr.cElems != 0)
		{
			text = sys_files_win_join(arena, &value);
		}
	}
	PropVariantClear(&value);
	return text;
}

// Reads Windows' rating, 0 to 99, which is zero where the property is absent.
static uint32_t sys_files_win_rating(IPropertyStore* store, const PROPERTYKEY* key)
{
	PROPVARIANT value;
	uint32_t rating = 0;
	PropVariantInit(&value);
	if (SUCCEEDED(store->lpVtbl->GetValue(store, key, &value)))
	{
		if (value.vt == VT_UI4)
		{
			rating = value.ulVal;
		}
		else if (value.vt == VT_UI2)
		{
			rating = value.uiVal;
		}
		else if (value.vt == VT_I4 && value.lVal >= 0)
		{
			rating = (uint32_t)value.lVal;
		}
	}
	PropVariantClear(&value);
	return rating;
}

dd_status sys_native_shell(dd_string path, dd_arena* arena, sys_native_props* out, dd_error* error)
{
	sys_win_path converted;
	wchar_t* plain = NULL;
	SHFILEINFOW info;
	IPropertyStore* store = NULL;
	PROPERTYKEY title_key, keywords_key, rating_key;
	/* COM is started for the property store alone; a thread already in another apartment is used as it is. */
	const HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	const bool started = SUCCEEDED(com);
	dd_status status;
	memset(out, 0, sizeof *out);
	status = sys_win_path_make(path, &converted, error);
	if (status == DD_OK)
	{
		plain = sys_files_win_plain_of(&converted);
	}
	if (status == DD_OK && GetFileAttributesW(plain) == INVALID_FILE_ATTRIBUTES)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The file is not there."));
		status = DD_NOT_FOUND;
	}
	if (status == DD_OK)
	{
		memset(&info, 0, sizeof info);
		if (SHGetFileInfoW(plain, 0, &info, sizeof info, SHGFI_TYPENAME) != 0)
		{
			out->type_name = sys_files_win_text(arena, info.szTypeName, wcslen(info.szTypeName));
		}
		if (sys_files_win_keys(&title_key, &keywords_key, &rating_key) &&
		    SUCCEEDED(SHGetPropertyStoreFromParsingName(plain, NULL, GPS_DEFAULT, &IID_IPropertyStore, (void**)&store)))
		{
			out->title = sys_files_win_text_property(store, &title_key, arena);
			out->keywords = sys_files_win_text_property(store, &keywords_key, arena);
			out->rating = sys_files_win_rating(store, &rating_key);
			store->lpVtbl->Release(store);
		}
		if (arena->failed)
		{
			(void)dd_fail(error, DD_NO_MEMORY,
			              dd_string_cstr("The shell's description could not be read: memory is short."));
			status = DD_NO_MEMORY;
		}
	}
	if (started)
	{
		CoUninitialize();
	}
	return status;
}
