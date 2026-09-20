// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the SDL backend asks of macOS and macOS answers its own way (the sdl_os_* of sdl_internal.h) that needs
// no Objective-C: the process's arguments from the C runtime, the system's name and version, the families its windows
// draw in, CoreText as the text engine, the video driver a headless run uses, the memory the kernel counts, and a wheel
// that is the user's - natural scrolling is the system's setting, reported by SDL as it is. What needs AppKit - the
// dark caption, the accent colour, and the services' seams: the global menu bar, title-bar insets, dragging out - is in
// appkit_macos.m. It is fenced: it calls the system.

#include "sdl_internal.h"

#include "libdesktop/draw/text_coretext.h"

#include <crt_externs.h>
#include <mach/mach.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/sysctl.h>

/* The C runtime keeps the arguments the process was started with, program first. */
dd_status sdl_os_args(dd_arena* arena, dd_view_string* out)
{
	const int* argc = _NSGetArgc();
	char*** argv = _NSGetArgv();
	if (argc == NULL || argv == NULL || *argv == NULL || *argc <= 0)
	{
		out->p = NULL;
		out->len = 0;
		return DD_OK;
	}
	const size_t count = (size_t)*argc;
	dd_string* items = (dd_string*)dd_arena_array(arena, count, sizeof(dd_string), 8);
	if (items == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const char* argument = (*argv)[i] != NULL ? (*argv)[i] : "";
		items[i] = dd_arena_string(arena, dd_string_cstr(argument));
	}
	out->p = items;
	out->len = count;
	return DD_OK;
}

/* "macOS 15.1": the product version the system reports. */
void sdl_os_describe(sdl_chars room)
{
	char* const out = room.p;
	const size_t capacity = room.len;
	char version[64];
	size_t size = sizeof version;
	if (sysctlbyname("kern.osproductversion", version, &size, NULL, 0) == 0 && size != 0)
	{
		(void)snprintf(out, capacity, "macOS %s", version);
	}
	else
	{
		(void)snprintf(out, capacity, "macOS");
	}
}

/* The kernel's counts for the process: its physical footprint - what the system charges it for, which none shares - and
   the most its resident set has been (ru_maxrss counts bytes here). */
bool sdl_os_memory(uint64_t* private_bytes, uint64_t* peak_bytes)
{
	task_vm_info_data_t info;
	mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
	if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS)
	{
		return false;
	}
	*private_bytes = (uint64_t)info.phys_footprint;
	struct rusage usage;
	memset(&usage, 0, sizeof usage);
	*peak_bytes = getrusage(RUSAGE_SELF, &usage) == 0 ? (uint64_t)usage.ru_maxrss : *private_bytes;
	if (*peak_bytes < *private_bytes)
	{
		*peak_bytes = *private_bytes;
	}
	return true;
}

void sdl_os_fonts(pf_fonts* fonts)
{
	fonts->text = dd_string_cstr("Helvetica Neue");
	fonts->code = dd_string_cstr("Menlo");
}

dd_status sdl_os_text_host(draw_text_host* host)
{
	return draw_coretext_host_create(pf_core_alloc(), host);
}

void sdl_os_text_host_free(draw_text_host* host)
{
	draw_coretext_host_destroy(host, pf_core_alloc());
}

/* SDL's offscreen driver draws through EGL, which macOS lacks: its dummy driver keeps the same windows with CPU
   surfaces. */
const char* sdl_os_headless_driver(void)
{
	return "dummy";
}

/* Cocoa does not end the process for a wake-up message to a window that has closed, as Xlib's default error handler
   does. */
void sdl_os_video_begin(const char* driver)
{
	(void)driver;
}

/* Natural scrolling is the user's setting on macOS, and SDL's wheel already carries its direction. */
bool sdl_os_wheel_follows_system(void)
{
	return true;
}

/* SDL's Cocoa driver makes a window's icon the application's Dock icon, which the bundle has already - with the sizes
   the Dock and the application switcher want - so the embedded BMP is not set there. */
bool sdl_os_window_icons(void)
{
	return false;
}

/* The insertion point blinks every 530 ms. */
uint32_t sdl_os_caret_blink_ms(void)
{
	return 530;
}

/* SDL's tray on macOS is an NSStatusItem, which the menu bar always has room for. */
bool sdl_os_tray_available(void)
{
	return true;
}

/* The traffic lights a window keeps over its own caption are measured in appkit_macos.m (sdl_appkit_titlebar_insets,
   the standard window buttons' frames); a drawn caption reserves the room they take. */
pf_titlebar_insets_fn sdl_os_titlebar_insets_hook(void)
{
	return sdl_appkit_titlebar_insets;
}

/* SDL's Cocoa clipboard maps text/uri-list to the pasteboard's file URLs, which is how Finder copies files. The KDE mark of a
   cut rides beside it, so a cut of files reads back as a move, as on Linux. */
const char* const* sdl_os_copied_file_formats(size_t* count)
{
	static const char* const formats[] = {"text/uri-list", "application/x-kde-cutselection"};
	if (count != NULL)
	{
		*count = sizeof formats / sizeof formats[0];
	}
	return formats;
}
