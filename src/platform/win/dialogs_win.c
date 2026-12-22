// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system's file dialogs on Windows: IFileOpenDialog and IFileSaveDialog, which the folder picker is an
// open dialog of, shown on a thread of their own over the owner's window, so the loop never nests: one at a time over
// each window. The owner's thread and the dialog's share their input while it shows, as the system joins an owned
// window's queue to its owner's, so a loop that keeps a pass long slows the dialog's input too. The dialog's thread
// writes what the user chose into its job and marks it answered, and the loop's next pass packs the answer - from the
// run's allocator - and posts it whole to the view that asked. An answer the mailbox refuses for now is offered again
// on the passes after; one refused for good, or JOB_TRIES times, is dropped, and the log says so. A job's own memory is
// the process heap's, so a dialog answered after the run ends gives back nothing of the run's: the run abandons the job
// to its thread, which gives it back. The run's end closes each dialog still showing, as its Cancel would, and waits a
// second for its thread before it abandons it. A test puts a stand-in in place of the dialog, which answers on the same
// thread without showing one. It is fenced: it calls the system.

#define COBJMACROS
#include "win_internal.h"

#include <objbase.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static void* heap_alloc(void* ctx, size_t size)
{
	(void)ctx;
	return HeapAlloc(GetProcessHeap(), 0, size != 0 ? size : 1);
}

static void heap_free(void* ctx, void* p, size_t size)
{
	(void)ctx;
	(void)size;
	if (p != NULL)
	{
		HeapFree(GetProcessHeap(), 0, p);
	}
}

static const dd_allocator job_heap = {heap_alloc, heap_free, NULL};

enum
{
	JOB_SHOWING = 0,    /* its thread's: the dialog shows */
	JOB_ANSWERED,       /* the loop's: the answer waits to be handed over */
	JOB_ABANDONED,      /* its thread's to give back: the run ended before the dialog answered */
	JOB_TRIES = 16,     /* the passes that offer an answer the mailbox refuses, before it is dropped */
	END_WAIT_MS = 1000, /* how long the run's end waits for the dialogs it closes */
	END_SLICE_MS = 50,  /* how often it asks a dialog that has not closed again */
	STAND_IN_PATHS = 16,
	STAND_IN_BYTES = 4096
};

/* What a dialog takes from the application - its text and filters copied into an arena of its own - and what the user
   chose, which its thread writes into answer before it marks the job answered. */
typedef struct win_dialog_job
{
	/* The loop's: the next job shown, the window it is over, and its thread, whose handle the loop closes. */
	struct win_dialog_job* next;
	uint64_t window;
	HANDLE thread;
	DWORD thread_id;
	dd_arena arena;
	dd_arena answer;
	HWND owner;
	/* JOB_SHOWING, JOB_ANSWERED or JOB_ABANDONED: atomic, since the job passes between the threads by it. */
	uint32_t state;
	/* The passes that have offered the answer. The loop's. */
	uint32_t tries;
	/* What failed on the dialog's thread, and its error, which the loop's log says. */
	const char* failed;
	DWORD failed_code;
	/* A test's stand-in answered: no dialog is shown. */
	bool stand_in;
	/* Where the answer goes. */
	struct ui_view* view;
	uint64_t token;
	uint64_t generation;
	/* What the user chose: paths in answer, the filter they were chosen under, or none for a cancel. */
	dd_string* paths;
	size_t path_count;
	uint32_t chosen_filter;
	bool cancelled;
	uint8_t kind; /* pf_file_dialog_kind */
	uint32_t flags;
	uint32_t filter;
	const wchar_t* title;
	const wchar_t* folder;
	const wchar_t* name;
	const wchar_t* extension;
	COMDLG_FILTERSPEC* filters;
	size_t filter_count;
} win_dialog_job;

/* The jobs of the dialogs shown, one over each window, until each answer is handed over: the loop's. */
static win_dialog_job* jobs = NULL;
/* The test seams' hook and stand-in (win_internal.h). */
static win_dialog_hook_fn test_hook = NULL;
static void* test_context = NULL;
static uint32_t test_delay_ms = 0;
static IFileDialog* test_dialog = NULL;
static struct
{
	bool on;
	uint32_t filter;
	size_t count;
	dd_string paths[STAND_IN_PATHS];
	uint8_t bytes[STAND_IN_BYTES];
} stand_in;

/* Releases the COM object, where there is one: every interface begins with IUnknown's. */
static void com_release(void* object)
{
	if (object != NULL)
	{
		IUnknown* unknown = object;
		(void)IUnknown_Release(unknown);
	}
}

void win_dialogs_set_hook(const win_dialog_hook_fn fn, void* context, const uint32_t delay_ms)
{
	test_hook = fn;
	test_context = context;
	test_delay_ms = delay_ms;
}

void win_dialogs_set_stand_in(const bool on, const dd_view_string paths, const uint32_t filter)
{
	stand_in.on = on;
	stand_in.filter = filter;
	stand_in.count = 0;
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_u8_make(stand_in.bytes, sizeof stand_in.bytes));
	for (size_t i = 0; on && i < paths.len && stand_in.count < STAND_IN_PATHS; ++i)
	{
		const dd_string kept = dd_arena_string(&arena, paths.p[i]);
		if (kept.p != NULL)
		{
			stand_in.paths[stand_in.count++] = kept;
		}
	}
}

static void CALLBACK test_timer(HWND hwnd, UINT message, UINT_PTR id, DWORD time)
{
	(void)hwnd;
	(void)message;
	(void)time;
	KillTimer(NULL, id);
	if (test_hook != NULL && test_dialog != NULL)
	{
		test_hook(test_context, test_dialog);
	}
}

/* ---- Copying what the application gave --------------------------------------------------------------------------- */

static uint8_t ascii_fold(const uint8_t c)
{
	return (c >= 'A' && c <= 'Z') ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool same_extension(const dd_string a, const dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (ascii_fold(a.p[i]) != ascii_fold(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

/* The text after the last dot of a name, when no separator follows that dot. Empty where there is none. */
static dd_string extension_of(const dd_string name)
{
	for (size_t i = name.len; i-- > 0;)
	{
		if (name.p[i] == '\\' || name.p[i] == '/')
		{
			break;
		}
		if (name.p[i] == '.')
		{
			return dd_string_make(name.p + i + 1, name.len - i - 1);
		}
	}
	return dd_string_make(NULL, 0);
}

/* The filter whose patterns name the extension - "*.png" for png - or the fallback where none does. */
static uint32_t filter_for_extension(const pf_file_filters filters, const dd_string extension, const uint32_t fallback)
{
	if (extension.len == 0)
	{
		return fallback;
	}
	for (size_t i = 0; i < filters.len; ++i)
	{
		const dd_string patterns = filters.p[i].patterns;
		if (patterns.len == 0)
		{
			continue;
		}
		size_t start = 0;
		for (size_t end = 0; end <= patterns.len; ++end)
		{
			if (end != patterns.len && patterns.p[end] != ';')
			{
				continue;
			}
			const dd_string pattern = dd_string_make(patterns.p + start, end - start);
			if (pattern.len > 2 && pattern.p[0] == '*' && pattern.p[1] == '.' &&
			    same_extension(dd_string_make(pattern.p + 2, pattern.len - 2), extension))
			{
				return (uint32_t)i;
			}
			start = end + 1;
		}
	}
	return fallback;
}

/* A text as UTF-16, NUL-terminated, in arena; null for an empty text, which the dialog is not given. */
static const wchar_t* wide_or_null(dd_arena* arena, const dd_string text)
{
	if (text.len == 0)
	{
		return NULL;
	}
	return win_widen(arena, text);
}

/* "Name (patterns)" as the dialog shows a filter, in UTF-16. */
static const wchar_t* filter_label(dd_arena* arena, const dd_string name, const dd_string patterns)
{
	const size_t total = name.len + patterns.len + 4;
	uint8_t* storage = (uint8_t*)dd_arena_alloc_uninit(arena, total, 1);
	if (storage == NULL)
	{
		return NULL;
	}
	ld_string_buf text = ld_string_buf_make(ld_slice_u8_make(storage, total));
	ld_string_buf_add(&text, name);
	ld_string_buf_add(&text, dd_string_cstr(" ("));
	ld_string_buf_add(&text, patterns);
	ld_string_buf_add(&text, dd_string_cstr(")"));
	return win_widen(arena, ld_string_buf_text(&text));
}

static bool copy_job(win_dialog_job* job, const pf_file_dialog* dialog)
{
	dd_arena* arena = &job->arena;
	job->title = wide_or_null(arena, dialog->title);
	job->folder = wide_or_null(arena, dialog->folder);
	job->name = wide_or_null(arena, dialog->name);
	job->extension = wide_or_null(arena, dialog->extension);
	/* A save names its extension in the file name it suggests, unless the application gives one. */
	if (dialog->kind == PF_DIALOG_SAVE && job->extension == NULL)
	{
		const dd_string named = extension_of(dialog->name);
		if (named.len != 0)
		{
			job->extension = win_widen(arena, named);
		}
	}
	job->filter_count = dialog->filters.len;
	job->filter = dialog->filter;
	if (dialog->kind == PF_DIALOG_SAVE)
	{
		job->filter = filter_for_extension(dialog->filters, extension_of(dialog->name), dialog->filter);
	}
	if (job->filter_count == 0)
	{
		return true;
	}
	job->filters = (COMDLG_FILTERSPEC*)dd_arena_array(arena, job->filter_count, sizeof(COMDLG_FILTERSPEC),
	                                                  sizeof(void*));
	if (job->filters == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < job->filter_count; ++i)
	{
		const pf_file_filter* filter = &dialog->filters.p[i];
		job->filters[i].pszName = filter_label(arena, filter->name, filter->patterns);
		job->filters[i].pszSpec = win_widen(arena, filter->patterns);
		if (job->filters[i].pszName == NULL || job->filters[i].pszSpec == NULL)
		{
			return false;
		}
	}
	return true;
}

/* ---- Answering --------------------------------------------------------------------------------------------------- */

static void job_free(win_dialog_job* job)
{
	dd_arena_free(&job->arena);
	dd_arena_free(&job->answer);
	dd_free(&job_heap, job, sizeof *job);
}

/* The path of a shell item, in the arena; empty where the item has none on the file system. */
static dd_string item_path(dd_arena* arena, IShellItem* item)
{
	dd_string none = {NULL, 0};
	PWSTR path = NULL;
	if (FAILED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path)) || path == NULL)
	{
		return none;
	}
	size_t length = wcslen(path);
	dd_string text = win_narrow(arena, (win_wide){path, length});
	CoTaskMemFree(path);
	return text;
}

/* What the user chose, written into the job's answer on the dialog's thread: the paths and their filter, or a
   cancel. */
static void answer(win_dialog_job* job, IFileDialog* dialog, const HRESULT shown)
{
	job->cancelled = true;
	if (FAILED(shown))
	{
		if (shown != HRESULT_FROM_WIN32(ERROR_CANCELLED))
		{
			job->failed = "Show";
			job->failed_code = (DWORD)shown;
		}
		return;
	}
	UINT index = 1;
	job->chosen_filter = job->filter;
	if (SUCCEEDED(IFileDialog_GetFileTypeIndex(dialog, &index)) && index != 0)
	{
		job->chosen_filter = index - 1;
	}
	dd_arena* paths = &job->answer;
	dd_string* list = NULL;
	size_t count = 0;
	if (job->kind == PF_DIALOG_OPEN && (job->flags & PF_DIALOG_MULTIPLE) != 0)
	{
		IFileOpenDialog* open = NULL;
		IShellItemArray* items = NULL;
		DWORD total = 0;
		if (SUCCEEDED(IFileDialog_QueryInterface(dialog, &IID_IFileOpenDialog, (void**)&open)) &&
		    SUCCEEDED(IFileOpenDialog_GetResults(open, &items)) && SUCCEEDED(IShellItemArray_GetCount(items, &total)))
		{
			list = (dd_string*)dd_arena_array(paths, total, sizeof(dd_string), sizeof(dd_string));
			for (DWORD i = 0; list != NULL && i < total; ++i)
			{
				IShellItem* item = NULL;
				if (SUCCEEDED(IShellItemArray_GetItemAt(items, i, &item)))
				{
					const dd_string text = item_path(paths, item);
					if (text.p != NULL)
					{
						list[count++] = text;
					}
					IShellItem_Release(item);
				}
			}
		}
		com_release(items);
		items = NULL;
		com_release(open);
		open = NULL;
	}
	else
	{
		IShellItem* item = NULL;
		if (SUCCEEDED(IFileDialog_GetResult(dialog, &item)) && item != NULL)
		{
			list = (dd_string*)dd_arena_array(paths, 1, sizeof(dd_string), sizeof(dd_string));
			if (list != NULL)
			{
				const dd_string text = item_path(paths, item);
				if (text.p != NULL)
				{
					list[count++] = text;
				}
			}
			IShellItem_Release(item);
		}
	}
	job->paths = list;
	job->path_count = count;
	job->cancelled = count == 0;
}

/* A test's stand-in answers for the dialog, before its thread starts: the paths it was given, under its filter, or a
   cancel where it has none. False where the answer does not fit. */
static bool answer_stand_in(win_dialog_job* job)
{
	job->stand_in = true;
	job->chosen_filter = stand_in.filter;
	job->cancelled = stand_in.count == 0;
	if (stand_in.count == 0)
	{
		return true;
	}
	job->paths = (dd_string*)dd_arena_array(&job->answer, stand_in.count, sizeof(dd_string), sizeof(dd_string));
	if (job->paths == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < stand_in.count; ++i)
	{
		job->paths[i] = dd_arena_string(&job->answer, stand_in.paths[i]);
		if (job->paths[i].p == NULL)
		{
			return false;
		}
	}
	job->path_count = stand_in.count;
	return true;
}

/* An answer the loop does not hand over, which the log says. */
static void log_dropped(const char* why)
{
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("pf_file_dialog_show"), dd_string_cstr(why));
}

/* The answer packed and posted whole to the view that asked. True once it is handed over, or dropped with a line in
   the log - the post is refused for good; false while the mailbox or the allocator refuses it for now, when the loop is
   woken to offer it again on its next pass, JOB_TRIES passes at most. */
static bool hand_over(win_dialog_job* job)
{
	const dd_allocator* alloc = pf_core_alloc();
	if (alloc == NULL)
	{
		return true;
	}
	dd_view_string items;
	items.p = job->cancelled ? NULL : job->paths;
	items.len = job->cancelled ? 0 : job->path_count;
	dd_pack pack = dd_pack_alloc(alloc);
	const pf_paths_block* block = NULL;
	const uint32_t flags = job->cancelled ? (uint32_t)PF_PATHS_CANCELLED : 0u;
	dd_status status = pf_paths_pack(items, PF_PATHS_FILES, flags, job->chosen_filter, 0, &pack, &block);
	if (status == DD_OK)
	{
		status = pf_post_block(job->view, job->token, job->generation, &block->header);
		if (status != DD_OK)
		{
			dd_block_free(&block->header, alloc);
		}
	}
	if (status == DD_OK)
	{
		return true;
	}
	if ((status == DD_NO_MEMORY || status == DD_LIMIT) && ++job->tries < JOB_TRIES)
	{
		pf_native_wake();
		return false;
	}
	char line[160];
	const dd_string name = dd_status_name(status);
	(void)snprintf(line, sizeof line, "A file dialog's answer could not be handed over, so it is dropped: %.*s",
	               (int)name.len, (const char*)name.p);
	log_dropped(line);
	return true;
}

void win_dialogs_pass(void)
{
	win_dialog_job** link = &jobs;
	while (*link != NULL)
	{
		win_dialog_job* job = *link;
		if (sys_atomic_load_u32(&job->state) != JOB_ANSWERED)
		{
			link = &job->next;
			continue;
		}
		if (job->failed != NULL)
		{
			win_log_failure("pf_file_dialog_show", job->failed, job->failed_code);
			job->failed = NULL;
		}
		if (!hand_over(job))
		{
			link = &job->next;
			continue;
		}
		*link = job->next;
		/* The answer was its thread's last touch of the job, so the thread is ending. */
		(void)WaitForSingleObject(job->thread, INFINITE);
		CloseHandle(job->thread);
		job_free(job);
	}
}
/* ---- The dialog's thread ----------------------------------------------------------------------------------------- */

static void configure(IFileDialog* dialog, const win_dialog_job* job)
{
	DWORD options = 0;
	IFileDialog_GetOptions(dialog, &options);
	options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
	if (job->kind == PF_DIALOG_OPEN)
	{
		options |= FOS_FILEMUSTEXIST;
		if ((job->flags & PF_DIALOG_MULTIPLE) != 0)
		{
			options |= FOS_ALLOWMULTISELECT;
		}
	}
	else if (job->kind == PF_DIALOG_FOLDER)
	{
		options |= FOS_PICKFOLDERS;
	}
	else if ((job->flags & PF_DIALOG_OVERWRITE_PROMPT) != 0)
	{
		options |= FOS_OVERWRITEPROMPT;
	}
	else
	{
		options &= ~(DWORD)FOS_OVERWRITEPROMPT;
	}
	IFileDialog_SetOptions(dialog, options);
	if (job->title != NULL)
	{
		IFileDialog_SetTitle(dialog, job->title);
	}
	if (job->folder != NULL)
	{
		IShellItem* folder = NULL;
		if (SUCCEEDED(SHCreateItemFromParsingName(job->folder, NULL, &IID_IShellItem, (void**)&folder)) &&
		    folder != NULL)
		{
			IFileDialog_SetFolder(dialog, folder);
			IShellItem_Release(folder);
		}
	}
	if (job->filter_count != 0)
	{
		IFileDialog_SetFileTypes(dialog, (UINT)job->filter_count, job->filters);
		IFileDialog_SetFileTypeIndex(dialog, (UINT)job->filter + 1);
	}
	if (job->kind == PF_DIALOG_SAVE)
	{
		if (job->name != NULL)
		{
			IFileDialog_SetFileName(dialog, job->name);
		}
		if (job->extension != NULL)
		{
			IFileDialog_SetDefaultExtension(dialog, job->extension);
		}
	}
}

/* The dialog shown, on its thread, and what the user chose written into the job; what fails is noted in it, for the
   loop's log. */
static void show(win_dialog_job* job)
{
	const HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	if (FAILED(com))
	{
		job->failed = "CoInitializeEx";
		job->failed_code = (DWORD)com;
		job->cancelled = true;
		return;
	}
	const CLSID* clsid = job->kind == PF_DIALOG_SAVE ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog;
	IFileDialog* dialog = NULL;
	const HRESULT made = CoCreateInstance(clsid, NULL, CLSCTX_INPROC_SERVER, &IID_IFileDialog, (void**)&dialog);
	if (FAILED(made) || dialog == NULL)
	{
		job->failed = "CoCreateInstance";
		job->failed_code = (DWORD)made;
		job->cancelled = true;
	}
	else
	{
		configure(dialog, job);
		if (test_hook != NULL)
		{
			test_dialog = dialog;
			SetTimer(NULL, 1, test_delay_ms, test_timer);
		}
		const HRESULT shown = IFileDialog_Show(dialog, job->owner);
		test_dialog = NULL;
		answer(job, dialog, shown);
		IFileDialog_Release(dialog);
	}
	CoUninitialize();
}

static DWORD WINAPI dialog_thread(LPVOID parameter)
{
	win_dialog_job* job = (win_dialog_job*)parameter;
	if (!job->stand_in)
	{
		show(job);
	}
	/* The answer is the loop's to hand over, and the loop is woken for it - unless the run has ended and abandoned the
	   job to this thread, which gives it back. Nothing of the job is touched once it is the loop's. */
	uint32_t showing = JOB_SHOWING;
	if (sys_atomic_compare_exchange_u32(&job->state, &showing, JOB_ANSWERED))
	{
		pf_native_wake();
	}
	else
	{
		job_free(job);
	}
	return 0;
}

dd_status pf_file_dialog_show(const pf_file_dialog* dialog)
{
	if (dialog == NULL || dialog->view == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (dialog->window != PF_NO_WINDOW && !pf_window_exists(dialog->window))
	{
		return DD_NOT_FOUND;
	}
	if (pf_core_alloc() == NULL || (!win.com_up && !stand_in.on))
	{
		return DD_UNSUPPORTED;
	}
	for (const win_dialog_job* shown = jobs; shown != NULL; shown = shown->next)
	{
		if (shown->window == dialog->window)
		{
			return DD_LIMIT;
		}
	}
	win_dialog_job* job = (win_dialog_job*)dd_alloc(&job_heap, sizeof *job);
	if (job == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(job, 0, sizeof *job);
	dd_arena_init_growable(&job->arena, &job_heap, 4096);
	dd_arena_init_growable(&job->answer, &job_heap, 4096);
	job->window = dialog->window;
	job->owner = dialog->window != PF_NO_WINDOW ? (HWND)pf_window_native(dialog->window) : NULL;
	job->view = dialog->view;
	job->token = dialog->token;
	job->generation = dialog->generation;
	job->kind = (uint8_t)dialog->kind;
	job->flags = dialog->flags;
	if (!copy_job(job, dialog) || (stand_in.on && !answer_stand_in(job)))
	{
		job_free(job);
		return DD_NO_MEMORY;
	}
	DWORD thread_id = 0;
	HANDLE thread = CreateThread(NULL, 0, dialog_thread, job, 0, &thread_id);
	if (thread == NULL)
	{
		win_log_failure("pf_file_dialog_show", "CreateThread", GetLastError());
		job_free(job);
		return DD_IO;
	}
	job->thread = thread;
	job->thread_id = thread_id;
	job->next = jobs;
	jobs = job;
	if (job->stand_in)
	{
		/* A stand-in's thread answers at once, and is waited for: its answer waits on the loop's next pass. */
		(void)WaitForSingleObject(thread, INFINITE);
	}
	return DD_OK;
}

/* A dialog's window on its thread - the file dialog, or a prompt over it - closed as its Cancel would close it. */
static BOOL CALLBACK close_dialog(HWND hwnd, LPARAM parameter)
{
	(void)parameter;
	wchar_t name[16];
	if (GetClassNameW(hwnd, name, (int)(sizeof name / sizeof name[0])) > 0 && wcscmp(name, L"#32770") == 0)
	{
		(void)PostMessageW(hwnd, WM_CLOSE, 0, 0);
	}
	return TRUE;
}

void win_dialogs_end(void)
{
	win_dialog_job* job = jobs;
	jobs = NULL;
	const uint64_t deadline = (uint64_t)GetTickCount64() + END_WAIT_MS;
	while (job != NULL)
	{
		win_dialog_job* next = job->next;
		HANDLE thread = job->thread;
		/* A dialog still showing is closed, and asked again while its thread has not ended, until the deadline. An
		   answer given by then is dropped here; a dialog that has not answered is abandoned to its thread, which gives
		   its job back when it does. */
		for (;;)
		{
			if (sys_atomic_load_u32(&job->state) == JOB_SHOWING)
			{
				(void)EnumThreadWindows(job->thread_id, close_dialog, 0);
			}
			const uint64_t now = (uint64_t)GetTickCount64();
			const DWORD slice = now >= deadline
			                        ? 0
			                        : (DWORD)(deadline - now < END_SLICE_MS ? deadline - now : END_SLICE_MS);
			if (WaitForSingleObject(thread, slice) != WAIT_TIMEOUT || slice == 0)
			{
				break;
			}
		}
		uint32_t showing = JOB_SHOWING;
		if (!sys_atomic_compare_exchange_u32(&job->state, &showing, JOB_ABANDONED))
		{
			(void)WaitForSingleObject(thread, INFINITE);
			if (job->failed != NULL)
			{
				win_log_failure("pf_file_dialog_show", job->failed, job->failed_code);
			}
			log_dropped("The run ended before a file dialog's answer was handed over, so it is dropped");
			job_free(job);
		}
		CloseHandle(thread);
		job = next;
	}
}
uint32_t win_dialogs_caps(void)
{
	return win.com_up ? PF_CAP_FILE_DIALOGS : 0;
}
