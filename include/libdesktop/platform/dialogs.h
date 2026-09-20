// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system's file dialogs, and the one message box a run that cannot go on may show. A file dialog is shown
// over its window and answered as an event: the loop never nests, the call returns at once, and the view that asked
// hears what the user chose when they have chosen. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_DIALOGS_H
#define LIBDESKTOP_PLATFORM_DIALOGS_H

#include "libdesktop/base.h"
#include "libdesktop/platform/data.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct ui_view;

typedef enum pf_file_dialog_kind
{
	PF_DIALOG_OPEN = 0, /* one file, or several with PF_DIALOG_MULTIPLE */
	PF_DIALOG_SAVE,
	PF_DIALOG_FOLDER /* a folder */
} pf_file_dialog_kind;

/* pf_file_dialog.flags */
enum
{
	PF_DIALOG_MULTIPLE = 1u << 0,        /* open: any number of files */
	PF_DIALOG_OVERWRITE_PROMPT = 1u << 1 /* save: the system asks before an existing file is replaced */
};

/* A kind of file the dialog offers: "Pictures" and "*.png;*.jpg". */
typedef struct pf_file_filter
{
	dd_string name;
	dd_string patterns;
} pf_file_filter;

typedef struct pf_file_filters
{
	const pf_file_filter* p;
	size_t len;
} pf_file_filters;

typedef struct pf_file_dialog
{
	uint32_t kind; /* pf_file_dialog_kind */
	uint32_t flags;
	/* The window it is over, which takes no input while it shows; PF_NO_WINDOW: the application's first. */
	uint64_t window;
	/* Where the answer goes: posted to view under token, with the generation the view had when it asked, as a
	   pf_paths_block handed over whole (pf_post_block) - the view hears it as UI_EV_POSTED, valid for the call -
	   holding the paths chosen (PF_PATHS_FILES) and the filter they were chosen under, or none with
	   PF_PATHS_CANCELLED. */
	struct ui_view* view;
	uint64_t token;
	uint64_t
		generation; /* the view's generation when it asked (ui_view.generation), handed back with the answer, by which a
	                   view shown again since knows it is stale */
	dd_string title;
	dd_string folder; /* the folder it opens in */
	dd_string name;   /* a save's suggested file name, which also picks the filter its extension names */
	pf_file_filters filters;
	uint32_t filter;     /* the filter selected first, from 0 */
	dd_string extension; /* a save's default extension, without its dot, for a name the user types with none */
} pf_file_dialog;

/* Shows the dialog over its window and returns at once; on Windows it runs on a thread of its own. DD_UNSUPPORTED where
   the platform has no file dialog (pf_capabilities), DD_INVALID_ARGUMENT for a null view, DD_NOT_FOUND for a window not
   open, DD_LIMIT while one is showing: one at a time. The loop's thread. */
dd_status pf_file_dialog_show(const pf_file_dialog* dialog);

/* A failure that ends the run, shown as the system shows one - a message box with the application's name for a title
   and an OK button - and the only thing here that waits for the user, since nothing else can be shown. text is
   UTF-8. */
void pf_fatal(dd_string text);

/* A prompt the operating system shows over the application's windows (a message box or file-in-use dialog). */
typedef struct pf_system_prompt
{
	uint64_t id;
	dd_string title;
	dd_view_string texts;
	dd_view_string buttons;
} pf_system_prompt;

typedef struct pf_system_prompts_block
{
	dd_block block;
	const pf_system_prompt* prompts;
	size_t count;
} pf_system_prompts_block;

/* Whether a system prompt (id 0: any) is currently visible for this process. */
bool pf_system_prompt_shown(uint64_t id);

/* Lists visible system prompts into one packed block allocated through alloc; free with dd_block_free(&out->block,
   alloc). */
dd_status pf_system_prompts(const dd_allocator* alloc, const pf_system_prompts_block** out);

/* Presses the named button on prompt id, or cancels it when button is empty. */
bool pf_answer_system_prompt(uint64_t id, dd_string button);

/* Deletes or recycles paths through the desktop shell so any system conflict or file-in-use prompt can appear. */
dd_status pf_shell_delete_items(dd_view_string paths, bool recycle, dd_arena* scratch, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
