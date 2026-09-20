// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system's dialogs over SDL. pf_fatal is the platform's - the one message box a run that cannot go on may
// show - and is written here. A file dialog is SDL's (SDL_ShowFileDialogWithProperties: the desktop's portal, or zenity
// where the portal is not), and it answers from a callback on a thread SDL chooses. The callback writes what was chosen
// into the dialog's own storage, which is static - one dialog at a time - so an answer that comes late, even after the
// run, writes nothing that has gone; the loop's next pass packs it, from the run's allocator, and posts it whole to the
// view that asked. An answer the mailbox refuses for now is offered again on the passes after; one refused for good,
// or DIALOG_TRIES times, is dropped, and the log says so. SDL takes no suggested name or initial filter: the dialog
// opens in the folder, with the name selected where SDL can select it, and a save's default extension is added to a
// name that has none. A dialog still showing as the run ends is let go: its answer, if SDL ever gives one, is the
// answer to a dialog that is no longer asked, and is dropped, and the next run shows its own. A test puts a stand-in
// in place of the dialogs, which answers into the same storage at once. It is fenced: it calls the system.

#include "services_sdl.h"

#include <stdio.h>
#include <string.h>

enum
{
	DIALOG_IDLE = 0,
	DIALOG_SHOWING,
	DIALOG_ANSWERING, /* the callback is writing its answer */
	DIALOG_ANSWERED,
	DIALOG_TEXT_BYTES = 16384, /* the filters' names and patterns, the title and the location */
	DIALOG_FILTERS = 32,
	DIALOG_ANSWER_BYTES = 65536, /* the paths chosen */
	DIALOG_PATHS = 256,
	DIALOG_TRIES = 16 /* the passes that offer an answer the mailbox refuses, before it is dropped */
};

/* The dialog showing, or answered and not yet handed over. state is atomic; the rest is the loop's while it is idle,
   the callback's while it shows, and the loop's again once answered. */
static struct
{
	uint32_t state;
	uint32_t
		serial; /* the dialog asked last, which its callback is given: one let go answers with an older one. Atomic */
	SDL_PropertiesID props;
	uint64_t props_gen; /* the run generation props belongs to; stale ids from before SDL_Quit are never destroyed */
	uint64_t run_gen;
	struct ui_view* view;
	uint64_t token;
	uint64_t generation;
	uint32_t tries; /* the passes that have offered the answer */
	uint8_t kind;   /* pf_file_dialog_kind */
	uint8_t text[DIALOG_TEXT_BYTES];
	dd_arena text_arena;
	SDL_DialogFileFilter filters[DIALOG_FILTERS];
	dd_string extension;
	uint8_t answer[DIALOG_ANSWER_BYTES];
	dd_string paths[DIALOG_PATHS];
	size_t count;
	uint32_t filter;
	bool in_show; /* true only on the loop thread while SDL_ShowFileDialogWithProperties is on the stack */
	bool refused; /* SDL refused the dialog inside its show call, on the loop's thread */
} dialog;

enum
{
	STAND_IN_PATHS = 16,       /* the paths a test's stand-in for the dialog answers with */
	STAND_IN_PATH_BYTES = 1024 /* each, its terminator included */
};

static struct
{
	int outcome;
	int filter;
	size_t count;
	char paths[STAND_IN_PATHS][STAND_IN_PATH_BYTES];
} stand_in;

static void log_dialog(const char* message)
{
	sdl_log("dialog", message);
}

static bool dialogs_available(void)
{
	return stand_in.outcome != SDL_TEST_DIALOG_NONE || (sdl.video && !sdl.headless && sdl_os_file_dialogs_available());
}

/* The answer packed and posted whole to the view that asked: the paths chosen and their filter, or a cancel. True once
   it is handed over, or dropped with a line in the log - its run has ended, or the post is refused for good; false
   while the mailbox or the allocator refuses it for now, when the loop is woken to offer it again on its next pass,
   for DIALOG_TRIES passes at most. */
static bool hand_over(void)
{
	const dd_allocator* alloc = pf_core_alloc();
	if (alloc == NULL || dialog.view == NULL)
	{
		log_dialog("A file dialog answered after its run ended, so the answer is dropped");
		return true;
	}
	dd_view_string paths;
	paths.p = dialog.paths;
	paths.len = dialog.count;
	dd_pack pack = dd_pack_alloc(alloc);
	const pf_paths_block* block = NULL;
	const uint32_t flags = dialog.count == 0 ? (uint32_t)PF_PATHS_CANCELLED : 0u;
	dd_status status = pf_paths_pack(paths, PF_PATHS_FILES, flags, dialog.filter, 0, &pack, &block);
	if (status == DD_OK)
	{
		status = pf_post_block(dialog.view, dialog.token, dialog.generation, &block->header);
		if (status != DD_OK)
		{
			dd_block_free(&block->header, alloc);
		}
	}
	if (status == DD_OK)
	{
		return true;
	}
	if ((status == DD_NO_MEMORY || status == DD_LIMIT) && ++dialog.tries < DIALOG_TRIES)
	{
		sdl_wake();
		return false;
	}
	char line[160];
	const dd_string name = dd_status_name(status);
	(void)snprintf(line, sizeof line, "A file dialog's answer could not be handed over, so it is dropped: %.*s",
	               (int)name.len, (const char*)name.p);
	log_dialog(line);
	return true;
}

/* The pattern SDL takes, from the one a filter names: "*.png;*.jpg" becomes "png;jpg", and "*" stays for every file. */
static const char* dialog_pattern(dd_arena* arena, const dd_string patterns)
{
	char* const out = (char*)dd_arena_alloc_uninit(arena, patterns.len + 2, 1);
	if (out == NULL)
	{
		return "*";
	}

	size_t n = 0;
	size_t i = 0;
	while (i < patterns.len)
	{
		size_t end = i;
		while (end < patterns.len && patterns.p[end] != ';')
		{
			++end;
		}

		size_t a = i;
		size_t b = end;
		while (a < b && patterns.p[a] == ' ')
		{
			++a;
		}
		while (b > a && patterns.p[b - 1] == ' ')
		{
			--b;
		}

		if (b - a == 1 && patterns.p[a] == '*')
		{
			out[0] = '*';
			out[1] = '\0';
			return out;
		}
		if (b - a >= 2 && patterns.p[a] == '*' && patterns.p[a + 1] == '.')
		{
			a += 2;
		}
		if (b > a)
		{
			if (n != 0)
			{
				out[n++] = ';';
			}
			memcpy(out + n, patterns.p + a, b - a);
			n += b - a;
		}
		i = end + 1;
	}

	if (n == 0)
	{
		return "*";
	}
	out[n] = '\0';
	return out;
}

static const char* cstr_in(dd_arena* arena, const dd_string text)
{
	const dd_string copy = dd_arena_string(arena, text);
	return copy.p != NULL ? (const char*)copy.p : "";
}

/* A save's name is selected in its folder, which SDL's location names as one path. */
static const char* location_in(dd_arena* arena, const dd_string folder, const dd_string name)
{
	if (name.len == 0)
	{
		return cstr_in(arena, folder);
	}
	if (folder.len == 0)
	{
		return cstr_in(arena, name);
	}

	const bool slashed = folder.p[folder.len - 1] == '/';
	char* const joined = (char*)dd_arena_alloc_uninit(arena, folder.len + name.len + 2, 1);
	if (joined == NULL)
	{
		return cstr_in(arena, folder);
	}
	memcpy(joined, folder.p, folder.len);
	size_t n = folder.len;
	if (!slashed)
	{
		joined[n++] = '/';
	}
	memcpy(joined + n, name.p, name.len);
	joined[n + name.len] = '\0';
	return joined;
}

/* The path with the extension added where its last part has no dot. */
static dd_string with_extension(dd_arena* arena, const dd_string path, const dd_string extension)
{
	for (size_t i = path.len; i > 0; --i)
	{
		if (path.p[i - 1] == '/')
		{
			break;
		}
		if (path.p[i - 1] == '.')
		{
			return path;
		}
	}

	uint8_t* const out = (uint8_t*)dd_arena_alloc_uninit(arena, path.len + 1 + extension.len, 1);
	if (out == NULL)
	{
		return path;
	}
	memcpy(out, path.p, path.len);
	out[path.len] = '.';
	memcpy(out + path.len + 1, extension.p, extension.len);
	return dd_string_make(out, path.len + 1 + extension.len);
}

/* On a thread SDL chooses: what was chosen goes into the dialog's own storage, and the loop is woken to hand it
   over. */
static void SDLCALL dialog_answer(void* userdata, const char* const* filelist, int filter)
{
	const uint32_t serial = (uint32_t)(uintptr_t)userdata;
	if (sys_atomic_load_u32(&dialog.serial) != serial)
	{
		return;
	}
	if (filelist == NULL && pf_is_ui_thread() && dialog.in_show)
	{
		dialog.refused = true;
		return;
	}
	/* The storage is the callback's once it has claimed it; a dialog let go meanwhile is not answered. A claim held
	   for a moment by a dialog let go, which then finds another serial, is waited out. */
	for (;;)
	{
		uint32_t showing = DIALOG_SHOWING;
		if (sys_atomic_compare_exchange_u32(&dialog.state, &showing, DIALOG_ANSWERING))
		{
			break;
		}
		if (showing != DIALOG_ANSWERING || sys_atomic_load_u32(&dialog.serial) != serial)
		{
			return;
		}
		sys_thread_yield();
	}
	/* Let go between the check and the claim: the run that let it go may already have looked for a dialog showing,
	   so the claim is given back as no dialog at all. Nothing else can have begun while it was held. */
	if (sys_atomic_load_u32(&dialog.serial) != serial)
	{
		sys_atomic_store_u32(&dialog.state, DIALOG_IDLE);
		return;
	}
	dd_arena answer;
	dd_arena_init(&answer, dd_slice_u8_make(dialog.answer, sizeof dialog.answer));
	size_t count = 0;
	if (filelist == NULL)
	{
		log_dialog("The file dialog failed, so it is taken as cancelled");
	}
	else
	{
		for (size_t i = 0; filelist[i] != NULL; ++i)
		{
			if (count == DIALOG_PATHS)
			{
				log_dialog("More files were chosen than a dialog's answer holds, so the rest are left out");
				break;
			}
			dd_string native = dd_string_cstr(filelist[i]);
			dd_string path;
			if (!sdl_path_from_native(native, &path))
			{
				log_dialog("A chosen path is not one this reads");
				continue;
			}
			if (dialog.kind == PF_DIALOG_SAVE && dialog.extension.len != 0)
			{
				path = with_extension(&answer, path, dialog.extension);
			}
			const dd_string kept = dd_arena_string(&answer, path);
			if (kept.p == NULL)
			{
				log_dialog("The chosen paths are longer than a dialog's answer holds, so the rest are left out");
				break;
			}
			dialog.paths[count++] = kept;
		}
	}
	dialog.count = count;
	dialog.filter = filter >= 0 ? (uint32_t)filter : 0u;
	sys_atomic_store_u32(&dialog.state, DIALOG_ANSWERED);
	sdl_wake();
}

void sdl_dialogs_pass(void)
{
	if (sys_atomic_load_u32(&dialog.state) != DIALOG_ANSWERED || !hand_over())
	{
		return;
	}
	if (dialog.props != 0 && dialog.props_gen == dialog.run_gen)
	{
		SDL_DestroyProperties(dialog.props);
	}
	dialog.props = 0;
	dialog.view = NULL;
	sys_atomic_store_u32(&dialog.state, DIALOG_IDLE);
}

void sdl_dialogs_end(void)
{
	/* A dialog still showing is let go: its callback, if SDL calls it, finds another serial and does nothing, so the
	   next run's dialogs are not refused for it. One being answered now is waited for, and dropped as any answer the
	   run ends before handing over is, with a line in the log. */
	(void)sys_atomic_add_u32(&dialog.serial, 1);
	for (;;)
	{
		uint32_t state = DIALOG_SHOWING;
		if (sys_atomic_compare_exchange_u32(&dialog.state, &state, DIALOG_IDLE))
		{
			log_dialog("The run ended with a file dialog showing, so its answer will be dropped");
			dialog.props = 0;
			break;
		}
		if (state != DIALOG_ANSWERING)
		{
			break;
		}
		sys_thread_yield();
	}
	if (sys_atomic_load_u32(&dialog.state) == DIALOG_ANSWERED)
	{
		log_dialog("The run ended before a file dialog's answer was handed over, so it is dropped");
		if (dialog.props != 0 && dialog.props_gen == dialog.run_gen)
		{
			SDL_DestroyProperties(dialog.props);
		}
		dialog.props = 0;
		sys_atomic_store_u32(&dialog.state, DIALOG_IDLE);
	}
	++dialog.run_gen;
	dialog.view = NULL;
}

static dd_status request_build(const pf_file_dialog* d, SDL_Window* window)
{
	dd_arena_init(&dialog.text_arena, dd_slice_u8_make(dialog.text, sizeof dialog.text));
	dd_arena* arena = &dialog.text_arena;
	dialog.props = SDL_CreateProperties();
	if (dialog.props == 0)
	{
		return DD_IO;
	}
	dialog.props_gen = dialog.run_gen;

	const size_t n = d->filters.len < DIALOG_FILTERS ? d->filters.len : DIALOG_FILTERS;
	for (size_t i = 0; i < n; ++i)
	{
		dialog.filters[i].name = cstr_in(arena, d->filters.p[i].name);
		dialog.filters[i].pattern = dialog_pattern(arena, d->filters.p[i].patterns);
	}

	const bool save = d->kind == PF_DIALOG_SAVE;
	const dd_string location_name = save ? d->name : dd_string_make(NULL, 0);
	SDL_SetPointerProperty(dialog.props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, n != 0 ? dialog.filters : NULL);
	SDL_SetNumberProperty(dialog.props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, (Sint64)n);
	SDL_SetPointerProperty(dialog.props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, window);
	if (d->folder.len != 0 || location_name.len != 0)
	{
		SDL_SetStringProperty(dialog.props, SDL_PROP_FILE_DIALOG_LOCATION_STRING,
		                      location_in(arena, d->folder, location_name));
	}
	SDL_SetBooleanProperty(dialog.props, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN,
	                       d->kind == PF_DIALOG_OPEN && (d->flags & PF_DIALOG_MULTIPLE) != 0);
	SDL_SetStringProperty(dialog.props, SDL_PROP_FILE_DIALOG_TITLE_STRING, cstr_in(arena, d->title));
	dialog.extension = dd_arena_string(arena, d->extension);
	return arena->failed ? DD_TOO_LARGE : DD_OK;
}

/* A stand-in answers at once, as the desktop's dialog answers from its callback: into the dialog's storage, which the
   loop's next pass hands over. The paths it was given, for a choice; none, for a cancel. */
static void answer_stand_in(void)
{
	dd_arena answer;
	dd_arena_init(&answer, dd_slice_u8_make(dialog.answer, sizeof dialog.answer));
	size_t count = 0;
	for (size_t i = 0; i < stand_in.count && count < DIALOG_PATHS; ++i)
	{
		const dd_string kept = dd_arena_string(&answer, dd_string_cstr(stand_in.paths[i]));
		if (kept.p != NULL)
		{
			dialog.paths[count++] = kept;
		}
	}
	dialog.count = count;
	dialog.filter = (uint32_t)(stand_in.filter >= 0 ? stand_in.filter : 0);
	sys_atomic_store_u32(&dialog.state, DIALOG_ANSWERED);
	sdl_wake();
}

dd_status pf_file_dialog_show(const pf_file_dialog* d)
{
	if (d == NULL || d->view == NULL || d->kind > PF_DIALOG_FOLDER)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (d->window != PF_NO_WINDOW && !pf_window_exists(d->window))
	{
		return DD_NOT_FOUND;
	}
	if (pf_core_alloc() == NULL || !dialogs_available() || stand_in.outcome == SDL_TEST_DIALOG_REFUSED)
	{
		return DD_UNSUPPORTED;
	}
	if (sys_atomic_load_u32(&dialog.state) != DIALOG_IDLE)
	{
		return DD_LIMIT;
	}

	dialog.view = d->view;
	dialog.token = d->token;
	dialog.generation = d->generation;
	dialog.tries = 0;
	dialog.kind = (uint8_t)d->kind;
	dialog.count = 0;
	dialog.filter = 0;
	dialog.refused = false;
	if (stand_in.outcome != SDL_TEST_DIALOG_NONE)
	{
		answer_stand_in();
		return DD_OK;
	}
	SDL_Window* const window = d->window != PF_NO_WINDOW ? (SDL_Window*)pf_window_native(d->window) : NULL;
	const dd_status status = request_build(d, window);
	if (status != DD_OK)
	{
		if (dialog.props != 0)
		{
			SDL_DestroyProperties(dialog.props);
		}
		dialog.props = 0;
		return status;
	}

	const SDL_FileDialogType type = d->kind == PF_DIALOG_OPEN   ? SDL_FILEDIALOG_OPENFILE
	                                : d->kind == PF_DIALOG_SAVE ? SDL_FILEDIALOG_SAVEFILE
	                                                            : SDL_FILEDIALOG_OPENFOLDER;
	const uint32_t serial = sys_atomic_add_u32(&dialog.serial, 1) + 1u;
	sys_atomic_store_u32(&dialog.state, DIALOG_SHOWING);
	dialog.in_show = true;
	SDL_ShowFileDialogWithProperties(type, dialog_answer, (void*)(uintptr_t)serial, dialog.props);
	dialog.in_show = false;
	if (dialog.refused)
	{
		dialog.refused = false;
		sys_atomic_store_u32(&dialog.state, DIALOG_IDLE);
		if (dialog.props != 0 && dialog.props_gen == dialog.run_gen)
		{
			SDL_DestroyProperties(dialog.props);
		}
		dialog.props = 0;
		return DD_UNSUPPORTED;
	}
	return DD_OK;
}

void sdl_test_dialog_stand_in(const int outcome, const dd_view_string paths, const int filter)
{
	stand_in.outcome = outcome;
	stand_in.filter = filter;
	stand_in.count = 0;
	if (outcome != SDL_TEST_DIALOG_CHOSEN)
	{
		return;
	}

	for (size_t i = 0; i < paths.len && i < STAND_IN_PATHS; ++i)
	{
		size_t n = paths.p[i].len;
		if (n >= STAND_IN_PATH_BYTES)
		{
			n = STAND_IN_PATH_BYTES - 1;
		}
		if (n != 0)
		{
			memcpy(stand_in.paths[stand_in.count], paths.p[i].p, n);
		}
		stand_in.paths[stand_in.count][n] = '\0';
		++stand_in.count;
	}
}

uint32_t sdl_dialogs_caps(void)
{
	return dialogs_available() ? PF_CAP_FILE_DIALOGS : 0;
}

/* The failure reaches the user in a box where there is a window system to show one, and the error stream where there is
   not - a run on SDL's offscreen driver, or a console - which no one waits on. */
void pf_fatal(dd_string text)
{
	static char message[4096];
	sdl_cstr(sdl_chars_make(message, sizeof message), text);
	const char* title = sdl.name[0] != 0 ? sdl.name : "Error";
	bool shown = false;
	if (sdl.video && !sdl.headless)
	{
		shown = SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, message, NULL);
	}
	if (!shown)
	{
		(void)fprintf(stderr, "%s: %s\n", title, message);
		(void)fflush(stderr);
	}
}

bool pf_system_prompt_shown(uint64_t id)
{
	(void)id;
	return false;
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
	return DD_OK;
}

bool pf_answer_system_prompt(uint64_t id, dd_string button)
{
	(void)id;
	(void)button;
	return false;
}

dd_status pf_shell_delete_items(dd_view_string paths, bool recycle, dd_arena* scratch, dd_error* error)
{
	if (recycle)
	{
		return sys_trash_move(paths, scratch, error);
	}
	sys_transfer_result res = {0};
	return sys_delete_items(paths, SYS_DELETE_PERMANENT, NULL, scratch, &res, error);
}
