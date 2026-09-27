// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the SDL backend asks of Linux and Linux answers its own way (the sdl_os_* of sdl_internal.h): the
// process's arguments from /proc, the system's name, the families its windows draw in, Pango as the text engine, the
// video driver a headless run uses, and the guard that keeps an X server's refusal of SDL's wake-up message for a
// window that has closed from ending the process. Linux names no accent colour and draws no dark caption of its own. It
// is fenced: it calls the system.

/* dlopen's RTLD_NOLOAD is the system's, and hidden under -std=c17 unless asked, as sys's are. */
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "sdl_internal.h"

#include "libdesktop/draw/text_pango.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

/* SDL's X11 driver is built with these same headers, so where they are missing there is no X11 driver to guard. */
#if defined(__has_include)
#if __has_include(<X11/Xlib.h>) && __has_include(<X11/Xproto.h>)
#define SDLB_XLIB 1
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#endif
#endif

enum
{
	/* The longest file of /proc or /etc this reads whole: a command line, a release note. */
	OS_FILE_LIMIT = 4 * 1024 * 1024
};

/* A small file of the system into arena, whole, with a zero past its end: /proc's files report no size, so it is read
   until it ends. */
static dd_status read_system_file(const char* path, dd_arena* arena, dd_view_u8* out)
{
	dd_string name;
	name.p = (const uint8_t*)path;
	name.len = strlen(path);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	sys_file file;
	memset(&file, 0, sizeof file);
	if (sys_file_open(name, mode, &file, NULL) != DD_OK)
	{
		return DD_NOT_FOUND;
	}
	size_t capacity = 4096;
	size_t used = 0;
	uint8_t* buffer = (uint8_t*)dd_arena_alloc(arena, capacity + 1, 1);
	dd_status status = buffer != NULL ? DD_OK : DD_NO_MEMORY;
	while (status == DD_OK)
	{
		size_t done = 0;
		dd_slice_u8 into;
		into.p = buffer + used;
		into.len = capacity - used;
		if (sys_file_read_at(&file, (uint64_t)used, into, &done, NULL) != DD_OK)
		{
			status = DD_IO;
			break;
		}
		used += done;
		if (done == 0)
		{
			break;
		}
		if (used == capacity)
		{
			if (capacity >= OS_FILE_LIMIT)
			{
				status = DD_LIMIT;
				break;
			}
			uint8_t* grown = (uint8_t*)dd_arena_grow(arena, buffer, capacity + 1, capacity * 2 + 1, 1);
			if (grown == NULL)
			{
				status = DD_NO_MEMORY;
				break;
			}
			buffer = grown;
			capacity *= 2;
		}
	}
	sys_file_close(&file);
	if (status != DD_OK)
	{
		return status;
	}
	buffer[used] = 0;
	out->p = buffer;
	out->len = used;
	return DD_OK;
}

/* ---- The process ------------------------------------------------------------------------------------------------- */

/* /proc keeps what the process was started with, each argument ended by a NUL. */
dd_status sdl_os_args(dd_arena* arena, dd_view_string* out)
{
	dd_view_u8 file = {NULL, 0};
	dd_status status = read_system_file("/proc/self/cmdline", arena, &file);
	if (status != DD_OK)
	{
		return status;
	}
	const uint8_t* const bytes = file.p;
	const size_t length = file.len;
	size_t count = 0;
	for (size_t i = 0; i < length; ++i)
	{
		if (bytes[i] == 0)
		{
			++count;
		}
	}
	/* An argument cut short by the kernel's page has no NUL of its own: the zero kept past the end ends it. */
	if (length != 0 && bytes[length - 1] != 0)
	{
		++count;
	}
	dd_string* items = count != 0 ? (dd_string*)dd_arena_array(arena, count, sizeof(dd_string), 8) : NULL;
	if (items == NULL && count != 0)
	{
		return DD_NO_MEMORY;
	}
	size_t at = 0;
	size_t found = 0;
	while (at < length && found < count)
	{
		size_t end = at;
		while (end < length && bytes[end] != 0)
		{
			++end;
		}
		items[found].p = bytes + at;
		items[found].len = end - at;
		++found;
		at = end + 1;
	}
	out->p = items;
	out->len = found;
	return DD_OK;
}

/* The text of a "NAME=value" or "NAME="value"" line of /etc/os-release, copied into out. */
static bool release_value(const char* text, const char* name, const sdl_chars room)
{
	char* const out = room.p;
	const size_t capacity = room.len;
	const size_t name_len = strlen(name);
	const char* line = text;
	while (*line != 0)
	{
		const char* end = strchr(line, '\n');
		const size_t line_len = end != NULL ? (size_t)(end - line) : strlen(line);
		if (line_len > name_len + 1 && strncmp(line, name, name_len) == 0 && line[name_len] == '=')
		{
			const char* value = line + name_len + 1;
			size_t value_len = line_len - name_len - 1;
			if (value_len >= 2 && (value[0] == '"' || value[0] == '\'') && value[value_len - 1] == value[0])
			{
				++value;
				value_len -= 2;
			}
			if (value_len >= capacity)
			{
				value_len = capacity - 1;
			}
			memcpy(out, value, value_len);
			out[value_len] = 0;
			return value_len != 0;
		}
		line += line_len + (end != NULL ? 1 : 0);
	}
	return false;
}

/* "Ubuntu 24.04.1 LTS, Linux 6.8.0": the distribution as people name it, and the kernel's release up to its build
   suffix. */
void sdl_os_describe(sdl_chars room)
{
	char* const out = room.p;
	const size_t capacity = room.len;
	char product[56];
	product[0] = 0;
	dd_arena arena;
	sdl_arena(&arena, 4096);
	dd_view_u8 file = {NULL, 0};
	if (read_system_file("/etc/os-release", &arena, &file) == DD_OK)
	{
		(void)release_value((const char*)file.p, "PRETTY_NAME", sdl_chars_make(product, sizeof product));
	}
	dd_arena_free(&arena);
	struct utsname name;
	char kernel[24];
	kernel[0] = 0;
	if (uname(&name) == 0)
	{
		(void)snprintf(kernel, sizeof kernel, "%.*s", (int)(sizeof kernel - 1), name.release);
		char* suffix = strchr(kernel, '-');
		if (suffix != NULL)
		{
			*suffix = 0;
		}
	}
	if (product[0] != 0)
	{
		(void)snprintf(out, capacity, "%s, Linux %s", product, kernel);
	}
	else
	{
		(void)snprintf(out, capacity, "Linux %s", kernel);
	}
}

/* The value of a line of /proc/self/status that counts kilobytes, such as "VmRSS: 12345 kB", in bytes; 0 where it is
   not there. */
static uint64_t status_bytes(const char* text, const char* name)
{
	const size_t name_len = strlen(name);
	for (const char* line = text; *line != 0;)
	{
		const char* end = strchr(line, '\n');
		if (strncmp(line, name, name_len) == 0 && line[name_len] == ':')
		{
			uint64_t kilobytes = 0;
			for (const char* c = line + name_len + 1; *c != 0 && *c != '\n'; ++c)
			{
				if (*c >= '0' && *c <= '9')
				{
					kilobytes = kilobytes * 10 + (uint64_t)(*c - '0');
				}
				else if (kilobytes != 0)
				{
					break;
				}
			}
			return kilobytes * 1024;
		}
		if (end == NULL)
		{
			break;
		}
		line = end + 1;
	}
	return 0;
}

/* The kernel's counts for the process: the part of its resident set that is anonymous memory, which nothing else
   shares, and the most the resident set has been. */
bool sdl_os_memory(uint64_t* private_bytes, uint64_t* peak_bytes)
{
	dd_arena arena;
	sdl_arena(&arena, 4096);
	dd_view_u8 file = {NULL, 0};
	const bool read = read_system_file("/proc/self/status", &arena, &file) == DD_OK;
	if (read)
	{
		const char* const bytes = (const char*)file.p;
		const uint64_t resident = status_bytes(bytes, "VmRSS");
		*private_bytes = status_bytes(bytes, "RssAnon");
		if (*private_bytes == 0)
		{
			*private_bytes = resident;
		}
		*peak_bytes = status_bytes(bytes, "VmHWM");
		if (*peak_bytes == 0)
		{
			*peak_bytes = resident;
		}
	}
	dd_arena_free(&arena);
	return read;
}

/* ---- The text and the video -------------------------------------------------------------------------------------- */

void sdl_os_fonts(pf_fonts* fonts)
{
	/* The Windows faces by name: fontconfig maps Calibri to a metric-compatible face where one is installed, and to the
	   system's sans-serif otherwise; the code face ends in the system's monospace. The icons are the application's own
	   font. */
	fonts->text = dd_string_cstr("Calibri, Carlito, Sans");
	fonts->code = dd_string_cstr("Consolas, Monospace");
}

dd_status sdl_os_text_host(draw_text_host* host)
{
	return draw_pango_host_create(pf_core_alloc(), host);
}

void sdl_os_text_host_free(draw_text_host* host)
{
	draw_pango_host_destroy(host, pf_core_alloc());
}

#if defined(__SANITIZE_ADDRESS__)
/* LeakSanitizer asks the program what it need not report, and what it is told is the state of other libraries, never
   the platform's. fontconfig keeps its configuration for the life of the process - Pango has it made on a thread of its
   own, and no teardown releases it: FcFini and pango_fc_font_map_shutdown each make it build the state again, and more
   of it (ld-draw-text.md). PulseAudio runs a thread of its own for SDL's audio, and SDL's callbacks on it set an error,
   which gives the thread a block of thread-local storage that nothing frees when libpulse ends the thread: a program
   that has asked what audio there is leaves 160 bytes of it. Nothing of the platform's own is named. */
/* Visible: a hidden one leaves the sanitizer's own, empty one in force. */
__attribute__((visibility("default"))) const char* __lsan_default_suppressions(void);

const char* __lsan_default_suppressions(void)
{
	return "leak:*libfontconfig*\nleak:*libpulse*\n";
}
#endif

const char* sdl_os_headless_driver(void)
{
	return "offscreen";
}

#ifdef SDLB_XLIB
static XErrorHandler previous_handler;

/* Any thread that posts UI work makes SDL wake the event loop with a message to its newest window, which the loop may
   close before the server handles it. The server answers BadWindow, and Xlib's default handler ends the process: SDL
   installs none for this message. */
static int ignore_wakeup_to_closed_window(Display* display, XErrorEvent* error)
{
	if (error->error_code == BadWindow && error->request_code == X_SendEvent)
	{
		return 0;
	}
	return previous_handler != NULL ? previous_handler(display, error) : 0;
}
#endif

void sdl_os_video_begin(const char* driver)
{
#ifdef SDLB_XLIB
	if (driver == NULL || strcmp(driver, "x11") != 0)
	{
		return;
	}
	/* SDL has loaded libX11 by now, and links none: this finds that copy and never loads one. */
	void* xlib = dlopen("libX11.so.6", RTLD_NOW | RTLD_NOLOAD);
	if (xlib == NULL)
	{
		return;
	}
	typedef XErrorHandler (*set_error_handler_fn)(XErrorHandler);
	set_error_handler_fn set_handler = NULL;
	void* symbol = dlsym(xlib, "XSetErrorHandler");
	if (symbol != NULL)
	{
		memcpy(&set_handler, &symbol, sizeof set_handler);
	}
	if (set_handler != NULL)
	{
		/* SDL swaps handlers around some requests and restores what it found, so this one stays in the chain. */
		XErrorHandler previous = set_handler(ignore_wakeup_to_closed_window);
		if (previous != ignore_wakeup_to_closed_window)
		{
			previous_handler = previous;
		}
	}
	(void)dlclose(xlib);
#else
	(void)driver;
#endif
}

/* ---- Input and the theme ----------------------------------------------------------------------------------------- */

/* Natural scrolling is the user's on macOS, which reports a wheel as the user set it; on Linux the wheel is turned back
   to its own direction. */
bool sdl_os_wheel_follows_system(void)
{
	return false;
}

/* Linux draws no dark caption on request: the desktop's own decorations follow its theme. */
uint32_t sdl_os_caps(void)
{
	return 0;
}

bool sdl_os_set_dark_caption(SDL_Window* window, bool dark)
{
	(void)window;
	(void)dark;
	return false;
}

/* The desktop names no accent colour to SDL; the services' agent may read the settings portal's. */
uint32_t sdl_os_accent(void)
{
	return 0;
}

/* SDL cannot be asked for a high-contrast theme, and what the desktops keep of one - GTK's theme name, the settings
   portal's contrast key - is theirs and many. */
bool sdl_os_high_contrast(void)
{
	return false;
}

/* The libraries SDL's tray loads when the first is made, tried as it tries them - GDK and GTK 3, and an AppIndicator
   library under either of its two names - and let go. The answer is kept: the libraries do not come and go while the
   program runs. */
static bool library_loads(const char* const* names)
{
	for (; *names != NULL; ++names)
	{
		void* handle = dlopen(*names, RTLD_LAZY | RTLD_LOCAL);
		if (handle == NULL)
		{
			continue;
		}
		(void)dlclose(handle);
		return true;
	}
	return false;
}

bool sdl_os_tray_available(void)
{
	static const char* const gdk[] = {"libgdk-3.so.0", NULL};
	static const char* const gtk[] = {"libgtk-3.so.0", NULL};
	static const char* const indicator[] = {"libayatana-appindicator3.so.1", "libappindicator3.so.1", NULL};
	static int known;
	static bool available;
	if (!known)
	{
		available = library_loads(gdk) && library_loads(gtk) && library_loads(indicator);
		known = 1;
	}
	return available;
}

/* Nothing of the caption is the system's to draw over the client area: a window with the system's caption has it above
   the client area, and a drawn one is the application's whole. */
pf_titlebar_insets_fn sdl_os_titlebar_insets_hook(void)
{
	return NULL;
}

/* What a copy of files is, as the desktops that name one say it: GNOME's and MATE's own lists, with copy or cut on the
   first line; the plain list of URIs every file manager reads; and KDE's mark that a list is a cut. */
const char* const* sdl_os_copied_file_formats(size_t* count)
{
	static const char* const formats[] = {"x-special/gnome-copied-files", "x-special/mate-copied-files",
	                                      "text/uri-list", "application/x-kde-cutselection"};
	if (count != NULL)
	{
		*count = sizeof formats / sizeof formats[0];
	}
	return formats;
}

/* The window systems X11 and Wayland show a window's icon on its frame and in the task list; SDL sets it with
   _NET_WM_ICON or xdg_toplevel_icon_v1, where the compositor has it. */
bool sdl_os_window_icons(void)
{
	return true;
}

/* The desktop's own setting is not read: the caret blinks every 530 ms. */
uint32_t sdl_os_caret_blink_ms(void)
{
	return 530;
}

/* SDL starts no drag out on Linux: a file dragged out is refused here. */
dd_status sdl_os_drag_start(SDL_Window* window, const pf_clip_data* data, uint32_t effects)
{
	(void)window;
	(void)data;
	(void)effects;
	return DD_UNSUPPORTED;
}

/* SDL's dialogs are the desktop's portal, or zenity where the portal is not. Detecting the portal needs the session
   bus, so only zenity is looked for here: a dialog is offered when zenity answers --version, which SDL's own detection
   asks too. The answer is kept, since the programs do not come and go while the run lasts. */
bool sdl_os_file_dialogs_available(void)
{
	static int known;
	static bool available;
	if (!known)
	{
		/* SDL reads the arguments through a pointer that is not const, while the process is made: it is given ones of
		   its own to read. */
		char zenity[] = "zenity";
		char version[] = "--version";
		char* args[] = {zenity, version, NULL};
		const SDL_PropertiesID props = SDL_CreateProperties();
		SDL_Process* process = NULL;
		int status = -1;
		if (props != 0)
		{
			SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args);
			SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
			SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
			SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
			process = SDL_CreateProcessWithProperties(props);
			SDL_DestroyProperties(props);
		}
		if (process != NULL)
		{
			(void)SDL_WaitProcess(process, true, &status);
			SDL_DestroyProcess(process);
		}
		available = status == 0;
		known = 1;
	}
	return available;
}

/* Linux has no spell checker of the system's here: no edit is checked, and PF_CAP_SPELLING stays clear, so ui is given
   no spelling hooks. */
bool sdl_os_spell_available(void)
{
	return false;
}

dd_status sdl_os_spell_open(dd_string language, uintptr_t* handle)
{
	(void)language;
	*handle = 0;
	return DD_UNSUPPORTED;
}

bool sdl_os_spell_check(uintptr_t handle, dd_string word)
{
	(void)handle;
	(void)word;
	return true;
}

dd_status sdl_os_spell_suggest(uintptr_t handle, dd_string word, dd_slice_u8 storage, dd_slice_string out,
                               size_t* count)
{
	(void)handle;
	(void)word;
	(void)storage;
	(void)out;
	*count = 0;
	return DD_UNSUPPORTED;
}

dd_status sdl_os_spell_add(uintptr_t handle, dd_string word)
{
	(void)handle;
	(void)word;
	return DD_UNSUPPORTED;
}

void sdl_os_shell_end(void)
{
}

void sdl_os_menu_end(void)
{
}

/* Linux has no menu bar of the system's: ui draws its own in the window, and PF_CAP_GLOBAL_MENU stays clear, so the
   loop never publishes one here. */
void sdl_os_global_menu(pf_native* native, const pf_menu_bar* bar)
{
	(void)native;
	(void)bar;
}

bool sdl_os_menu_takes_key(const pf_native* native, uint16_t key, uint16_t mods)
{
	(void)native;
	(void)key;
	(void)mods;
	return false;
}
