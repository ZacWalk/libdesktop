// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a file's description on macOS, from Spotlight's metadata: its kind - the name the user sees, such as "PDF
// Document" - its title, its keywords, and its star rating, which is mapped onto Windows' 0 to 99 scale. Spotlight's
// MDItem calls are C, so this file needs no Objective-C. The properties are the system's own, and are empty where
// Spotlight has not indexed the file.

#include "sys_posix.h"

#include "../files/files_internal.h"

#include <CoreServices/CoreServices.h>
#include <stdbool.h>
#include <string.h>

// The UTF-8 text of a Core Foundation string, copied into the arena; empty where the value is not a string.
static dd_string sys_shell_macos_text(dd_arena* arena, CFTypeRef value)
{
	CFStringRef text;
	CFIndex max;
	uint8_t* p;
	if (value == NULL || CFGetTypeID(value) != CFStringGetTypeID())
	{
		return ld_string_make(NULL, 0);
	}
	text = (CFStringRef)value;
	max = CFStringGetMaximumSizeForEncoding(CFStringGetLength(text), kCFStringEncodingUTF8) + 1;
	p = (uint8_t*)dd_arena_alloc_uninit(arena, (size_t)max, 1);
	if (p == NULL)
	{
		return ld_string_make(NULL, 0);
	}
	if (!CFStringGetCString(text, (char*)p, max, kCFStringEncodingUTF8))
	{
		p[0] = 0;
		return ld_string_make(p, 0);
	}
	return ld_string_make(p, strlen((const char*)p));
}

// The strings of a Core Foundation array joined with "; ", copied into the arena; empty where the value is no array.
static dd_string sys_shell_macos_keywords(dd_arena* arena, CFTypeRef value)
{
	CFArrayRef array;
	CFIndex count;
	size_t total = 1, at = 0;
	uint8_t* p;
	if (value == NULL || CFGetTypeID(value) != CFArrayGetTypeID())
	{
		return ld_string_make(NULL, 0);
	}
	array = (CFArrayRef)value;
	count = CFArrayGetCount(array);
	for (CFIndex i = 0; i < count; ++i)
	{
		CFTypeRef item = CFArrayGetValueAtIndex(array, i);
		if (item != NULL && CFGetTypeID(item) == CFStringGetTypeID())
		{
			total += (size_t)(CFStringGetMaximumSizeForEncoding(CFStringGetLength((CFStringRef)item),
			                                                    kCFStringEncodingUTF8) +
			                  2);
		}
	}
	p = (uint8_t*)dd_arena_alloc_uninit(arena, total, 1);
	if (p == NULL)
	{
		return ld_string_make(NULL, 0);
	}
	p[0] = 0;
	for (CFIndex i = 0; i < count; ++i)
	{
		CFTypeRef item = CFArrayGetValueAtIndex(array, i);
		if (item == NULL || CFGetTypeID(item) != CFStringGetTypeID() || total - at < 2)
		{
			continue;
		}
		if (at != 0)
		{
			p[at++] = ';';
			p[at++] = ' ';
		}
		if (CFStringGetCString((CFStringRef)item, (char*)p + at, (CFIndex)(total - at), kCFStringEncodingUTF8))
		{
			at += strlen((const char*)p + at);
		}
	}
	p[at] = 0;
	return ld_string_make(p, at);
}

// Spotlight's star rating, 0 to 5, on Windows' scale of 0 to 99: the stars Windows shows, one to five, are 1, 25, 50, 75
// and 99.
static uint32_t sys_shell_macos_rating(CFTypeRef value)
{
	static const uint32_t scale[] = {0, 1, 25, 50, 75, 99};
	SInt32 stars = 0;
	if (value == NULL || CFGetTypeID(value) != CFNumberGetTypeID())
	{
		return 0;
	}
	if (!CFNumberGetValue((CFNumberRef)value, kCFNumberSInt32Type, &stars))
	{
		return 0;
	}
	if (stars < 0)
	{
		stars = 0;
	}
	if (stars > 5)
	{
		stars = 5;
	}
	return scale[stars];
}

dd_status sys_native_shell(dd_string path, dd_arena* arena, sys_native_props* out, dd_error* error)
{
	sys_posix_path buf;
	struct stat st;
	CFStringRef cf_path;
	MDItemRef item;
	dd_status status = sys_posix_path_make(path, &buf, error);
	memset(out, 0, sizeof *out);
	if (status != DD_OK)
	{
		return status;
	}
	if (stat(buf.text, &st) != 0)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The file is not there."));
		return DD_NOT_FOUND;
	}
	cf_path = CFStringCreateWithBytes(kCFAllocatorDefault, path.p, (CFIndex)path.len, kCFStringEncodingUTF8, false);
	item = cf_path != NULL ? MDItemCreate(kCFAllocatorDefault, cf_path) : NULL;
	if (cf_path != NULL)
	{
		CFRelease(cf_path);
	}
	if (item != NULL)
	{
		CFTypeRef kind = MDItemCopyAttribute(item, kMDItemKind);
		CFTypeRef title = MDItemCopyAttribute(item, kMDItemTitle);
		CFTypeRef keywords = MDItemCopyAttribute(item, kMDItemKeywords);
		CFTypeRef rating = MDItemCopyAttribute(item, kMDItemStarRating);
		const char* name = strrchr(buf.text, '/');
		name = name != NULL ? name + 1 : buf.text;
		out->type_name = sys_shell_macos_text(arena, kind);
		out->title = sys_shell_macos_text(arena, title);
		// Spotlight gives a file its file name as its title where the file carries no title of its own: that is no title.
		if (dd_string_eq(out->title, dd_string_cstr(name)))
		{
			out->title = ld_string_make(NULL, 0);
		}
		out->keywords = sys_shell_macos_keywords(arena, keywords);
		out->rating = sys_shell_macos_rating(rating);
		if (kind != NULL)
		{
			CFRelease(kind);
		}
		if (title != NULL)
		{
			CFRelease(title);
		}
		if (keywords != NULL)
		{
			CFRelease(keywords);
		}
		if (rating != NULL)
		{
			CFRelease(rating);
		}
		CFRelease(item);
	}
	if (arena->failed)
	{
		(void)dd_fail(error, DD_NO_MEMORY,
		              dd_string_cstr("The shell's description could not be read: memory is short."));
		status = DD_NO_MEMORY;
	}
	return status;
}
