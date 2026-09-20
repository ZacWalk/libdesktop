// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the shell over SDL: the taskbar button's progress (SDL_SetWindowProgressState and
// SDL_SetWindowProgressValue) and attention (SDL_FlashWindow), a tray icon (SDL_CreateTray, made only where SDL's tray
// can exist), and keeping the machine awake (SDL_DisableScreenSaver). SDL's tray has menu entries but no click on its
// icon, so the tray reports no clicks, and SDL has no balloons. The spell checker is the system's: sdl_os_spell_*,
// which Linux has none of. It is fenced: it calls the system.

#include "services_sdl.h"

#include <string.h>

static SDL_Tray* shell_tray;
static bool shell_screen_saver_off;
static bool shell_hold_known;    /* whether the video driver's answer below has been had, this run */
static bool shell_hold_possible; /* whether it can hold the screen saver off at all */

static bool progress_possible(void)
{
	return sdl.video && !sdl.headless;
}

static bool tray_possible(void)
{
	return sdl.video && !sdl.headless && sdl_os_tray_available();
}

dd_status pf_taskbar_progress(uint64_t window, pf_progress state, uint64_t done, uint64_t total)
{
	if (!pf_window_exists(window))
	{
		return DD_NOT_FOUND;
	}
	if (state < PF_PROGRESS_NONE || state > PF_PROGRESS_PAUSED)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!progress_possible())
	{
		return DD_UNSUPPORTED;
	}

	SDL_Window* const native = (SDL_Window*)pf_window_native(window);
	if (native == NULL)
	{
		return DD_NOT_FOUND;
	}

	SDL_ProgressState shown = SDL_PROGRESS_STATE_NONE;
	bool with_value = false;
	switch (state)
	{
	case PF_PROGRESS_NONE: shown = SDL_PROGRESS_STATE_NONE; break;
	case PF_PROGRESS_INDETERMINATE: shown = SDL_PROGRESS_STATE_INDETERMINATE; break;
	case PF_PROGRESS_NORMAL:
		shown = total == 0 ? SDL_PROGRESS_STATE_INDETERMINATE : SDL_PROGRESS_STATE_NORMAL;
		with_value = total != 0;
		break;
	case PF_PROGRESS_ERROR:
		shown = SDL_PROGRESS_STATE_ERROR;
		with_value = true;
		break;
	case PF_PROGRESS_PAUSED:
		shown = SDL_PROGRESS_STATE_PAUSED;
		with_value = true;
		break;
	}

	if (!SDL_SetWindowProgressState(native, shown))
	{
		return DD_IO;
	}
	if (!with_value)
	{
		return DD_OK;
	}

	if (done > total)
	{
		done = total;
	}
	const float value = (float)done / (float)total;
	return SDL_SetWindowProgressValue(native, value) ? DD_OK : DD_IO;
}

dd_status pf_window_attention(uint64_t window, bool attention)
{
	if (!pf_window_exists(window))
	{
		return DD_NOT_FOUND;
	}
	if (!sdl.video || sdl.headless)
	{
		return DD_UNSUPPORTED;
	}

	SDL_Window* const native = (SDL_Window*)pf_window_native(window);
	if (native == NULL)
	{
		return DD_NOT_FOUND;
	}
	return SDL_FlashWindow(native, attention ? SDL_FLASH_UNTIL_FOCUSED : SDL_FLASH_CANCEL) ? DD_OK : DD_IO;
}

dd_status pf_tray_set(const pf_tray_desc* desc)
{
	if (desc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!tray_possible())
	{
		return DD_UNSUPPORTED;
	}

	const dd_image_view* const icon = &desc->icon;
	if (icon->pixels == NULL || icon->width <= 0 || icon->width != icon->height || icon->format != DD_PIXEL_BGRA8 ||
	    icon->stride < (ptrdiff_t)icon->width * 4)
	{
		return DD_INVALID_ARGUMENT;
	}

	char tooltip[256];
	sdl_cstr(sdl_chars_make(tooltip, sizeof tooltip), desc->tooltip);

	/* The icon's pixels are the caller's and const: SDL is given a surface of its own, with the rows copied in. */
	SDL_Surface* const surface = SDL_CreateSurface(icon->width, icon->height, SDL_PIXELFORMAT_BGRA32);
	if (surface != NULL)
	{
		for (int32_t y = 0; y < icon->height; ++y)
		{
			memcpy((uint8_t*)surface->pixels + (size_t)y * (size_t)surface->pitch,
			       icon->pixels + (size_t)y * (size_t)icon->stride, (size_t)icon->width * 4);
		}
	}
	dd_status status = DD_OK;
	if (surface == NULL)
	{
		status = DD_NO_MEMORY;
	}
	else if (shell_tray == NULL)
	{
		shell_tray = SDL_CreateTray(surface, tooltip);
		if (shell_tray == NULL)
		{
			status = DD_IO;
		}
	}
	else
	{
		SDL_SetTrayIcon(shell_tray, surface);
		SDL_SetTrayTooltip(shell_tray, tooltip);
	}

	if (surface != NULL)
	{
		SDL_DestroySurface(surface);
	}
	return status;
}

dd_status pf_tray_remove(void)
{
	if (!tray_possible())
	{
		return DD_UNSUPPORTED;
	}
	if (shell_tray != NULL)
	{
		SDL_DestroyTray(shell_tray);
		shell_tray = NULL;
	}
	return DD_OK;
}

dd_status pf_tray_balloon(dd_string title, dd_string text, pf_balloon_kind kind)
{
	(void)title;
	(void)text;
	(void)kind;
	if (shell_tray == NULL)
	{
		return DD_NOT_FOUND;
	}
	return DD_UNSUPPORTED;
}

/* SDL sets its screen saver flag before the driver acts on it, and answers false where the driver cannot: the flag is
   taken back, so the screen saver is as it was, and the call says the system does not provide it. */
/* Whether the video driver can hold the screen saver off, which SDL says only by trying: learnt once a run, and the
   screen saver put back as it was. A driver that cannot - the offscreen and dummy ones - can neither keep the machine
   awake nor let it sleep again. */
static bool hold_possible(void)
{
	if (!shell_hold_known)
	{
		shell_hold_known = true;
		shell_hold_possible = SDL_DisableScreenSaver();
		/* SDL keeps the screen saver marked off even where its driver refused: put back either way. */
		if (!shell_screen_saver_off)
		{
			(void)SDL_EnableScreenSaver();
		}
	}
	return shell_hold_possible;
}

dd_status pf_keep_awake(bool awake)
{
	if (!sdl.video || !hold_possible())
	{
		return DD_UNSUPPORTED;
	}
	if (awake)
	{
		if (!SDL_DisableScreenSaver())
		{
			return DD_IO;
		}
		shell_screen_saver_off = true;
		return DD_OK;
	}
	shell_screen_saver_off = false;
	return SDL_EnableScreenSaver() ? DD_OK : DD_IO;
}

dd_status pf_spell_open(dd_string language, pf_spell* out)
{
	memset(out, 0, sizeof *out);
	uintptr_t handle = 0;
	const dd_status status = sdl_os_spell_open(language, &handle);
	if (status == DD_OK)
	{
		out->native = handle;
	}
	return status;
}

bool pf_spell_check(pf_spell spell, dd_string word)
{
	return spell.native == 0 || sdl_os_spell_check(spell.native, word);
}

dd_status pf_spell_suggest(pf_spell spell, dd_string word, dd_slice_u8 storage, dd_slice_string out, size_t* count)
{
	*count = 0;
	if (spell.native == 0)
	{
		return DD_OK;
	}
	return sdl_os_spell_suggest(spell.native, word, storage, out, count);
}

dd_status pf_spell_add(pf_spell spell, dd_string word)
{
	if (spell.native == 0)
	{
		return DD_NOT_FOUND;
	}
	return sdl_os_spell_add(spell.native, word);
}

uint32_t sdl_shell_caps(void)
{
	uint32_t caps = 0;
	if (progress_possible())
	{
		caps |= PF_CAP_TASKBAR_PROGRESS;
	}
	if (tray_possible())
	{
		caps |= PF_CAP_TRAY;
	}
	uintptr_t speller = 0;
	if (sdl_os_spell_open(dd_string_make(NULL, 0), &speller) == DD_OK)
	{
		caps |= PF_CAP_SPELLING;
	}
	return caps;
}

/* The tray is removed and the screen saver allowed again before SDL quits, as the run has ended with its windows
   closed. */
void sdl_shell_end(void)
{
	if (shell_tray != NULL)
	{
		SDL_DestroyTray(shell_tray);
		shell_tray = NULL;
	}
	if (shell_screen_saver_off && sdl.video)
	{
		(void)SDL_EnableScreenSaver();
	}
	shell_screen_saver_off = false;
	shell_hold_known = false;
	shell_hold_possible = false;
}
