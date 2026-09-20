// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's name, and the log and the settings that are named from it, which the platform owns
// (docs/platform.md: pf_run names the application) so that everything a run holds - the application's workers, the
// backends, the agent's session - writes one file. pf_begin makes the log before anything else, so that what the system
// and the text engine have to say is in it, and opens its file where the application has a name: <stem>.log, the last
// run's moved to <stem>.previous.log. The settings are made at the same time, on the loop's thread, so any thread may
// read and write them later and the allocator is asked only there. Where the files are is pf_config.data_place's to
// say. Both are sys's, whose locks serialise the calls from any thread; what is here is their making, their ending, and
// the lines the agent's session is kept in step with: the log's observer runs on whichever thread wrote the line, and
// the session lives on the loop's, so a line from any other thread waits in a small queue for the loop's next pass.

#include "pf_internal.h"

#include <string.h>

/* The lines other threads wrote for the agent's session: outside the run's state, which each run's end clears, so that
   a thread that writes to the log as the run ends never finds its lock cleared under it. */
typedef struct pf_log_queue
{
	sys_mutex lock;
	pf_log_line* lines; /* PF_LOG_QUEUE, a ring, oldest at head; from the run's allocator; null outside a run */
	uint32_t head;
	uint32_t count;
} pf_log_queue;

static pf_log_queue queue;

/* ---- Where the files are ----------------------------------------------------------------------------------------- */

static bool is_separator(uint8_t c)
{
	return c == '/' || c == '\\';
}

/* Whether a path names the same place whatever the current folder is: rooted at a separator, or at a drive. */
static bool is_absolute(dd_string path)
{
	if (path.len == 0)
	{
		return false;
	}
	if (is_separator(path.p[0]))
	{
		return true;
	}
	return path.len >= 3 && path.p[1] == ':' && is_separator(path.p[2]);
}

/* A folder with no separator at its end - but a root's, which is nothing without it. */
static dd_string without_trailing_separators(dd_string folder)
{
	size_t n = folder.len;
	while (n > 1 && is_separator(folder.p[n - 1]) && folder.p[n - 2] != ':')
	{
		--n;
	}
	return dd_string_make(folder.p, n);
}

/* folder, a separator, name and suffix, in the run's arena - the separator the folder's own paths use, a backslash
   where it has one - or no text at all where memory is out. */
static dd_string file_in(dd_string folder, dd_string name, dd_string suffix)
{
	const bool ends = folder.len != 0 && is_separator(folder.p[folder.len - 1]);
	const uint8_t separator = folder.len != 0 && memchr(folder.p, '\\', folder.len) != NULL ? (uint8_t)'\\'
	                                                                                        : (uint8_t)'/';
	const dd_slice_u8 room = dd_arena_bytes(&pf.arena, folder.len + 1 + name.len + suffix.len + 1);
	if (room.p == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	ld_string_buf b = ld_string_buf_make(room);
	ld_string_buf_add(&b, folder);
	if (!ends)
	{
		ld_string_buf_add(&b, dd_string_make(&separator, 1));
	}
	ld_string_buf_add(&b, name);
	ld_string_buf_add(&b, suffix);
	return ld_string_buf_text(&b);
}

/* pf_config.data_place and data_folder: where the files are kept, and what the settings' file is called there. Nothing
   is kept for the system's place, whose folders sys names as each file is opened. */
static dd_status place_resolve(pf_logging* l)
{
	const pf_config* c = &pf.config;
	l->place = c->data_place;
	l->folder = dd_string_make(NULL, 0);
	l->ini = dd_string_make(NULL, 0);
	if (l->place > (uint32_t)PF_DATA_FOLDER)
	{
		return DD_INVALID_ARGUMENT;
	}
	if ((l->place == (uint32_t)PF_DATA_FOLDER) != (c->data_folder.len != 0))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (l->place == (uint32_t)PF_DATA_SYSTEM)
	{
		return DD_OK;
	}
	if (l->app.name.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	uint8_t storage[PF_PATH_MAX];
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_string folder = dd_string_make(NULL, 0);
	if (l->place == (uint32_t)PF_DATA_FOLDER)
	{
		if (!is_absolute(c->data_folder))
		{
			return DD_INVALID_ARGUMENT;
		}
		folder = without_trailing_separators(c->data_folder);
		/* A folder that cannot be made is no failure: the log has no file and the settings are held in memory. */
		(void)sys_dir_create_chain(folder, &error);
	}
	else
	{
		/* The program's folder where it is writable, else the data folder, which sys makes. Where neither can be had
		   the files are sys's own, which fail the same way. */
		const dd_slice_u8 room = dd_slice_u8_make(storage, sizeof storage);
		if (sys_app_running_folder(room, &folder, &error) != DD_OK || !sys_app_folder_writable(folder))
		{
			if (sys_app_data_folder(&l->app, room, &folder, &error) != DD_OK)
			{
				l->place = PF_DATA_SYSTEM;
				return DD_OK;
			}
		}
	}
	l->folder = dd_arena_string(&pf.arena, folder);
	l->ini = l->folder.p != NULL ? file_in(l->folder, l->app.stem, pf_str(".ini")) : l->folder;
	return l->ini.p != NULL ? DD_OK : DD_NO_MEMORY;
}

/* The log's file: where sys puts the application's, or <stem>.log in the folder the place names. A log that cannot be
   opened goes on, as the application's always has: its lines are heard by the agent's session alone. */
static void log_file_open(pf_logging* l)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	if (l->place == (uint32_t)PF_DATA_SYSTEM)
	{
		(void)sys_log_open_app(l->log, &l->app, &error);
		return;
	}
	const dd_string path = file_in(l->folder, l->app.stem, pf_str(".log"));
	const dd_string previous = file_in(l->folder, l->app.stem, pf_str(".previous.log"));
	if (path.p != NULL && previous.p != NULL)
	{
		(void)sys_log_open(l->log, path, previous, &error);
	}
}

/* ---- The settings ------------------------------------------------------------------------------------------------ */

/* A block of the size the config says, from the run's allocator, which the platform gives back with the run. */
static bool settings_block_make(const sys_settings_config* config, dd_slice_u8* block)
{
	const size_t size = sys_settings_size(config);
	if (size == 0)
	{
		return false;
	}
	uint8_t* bytes = (uint8_t*)dd_alloc(pf_alloc(), size);
	if (bytes == NULL)
	{
		return false;
	}
	memset(bytes, 0, size);
	*block = dd_slice_u8_make(bytes, size);
	return true;
}

static void settings_block_free(dd_slice_u8* block)
{
	dd_free(pf_alloc(), block->p, block->len);
	*block = dd_slice_u8_make(NULL, 0);
}

static void note_settings_failure(const dd_error* error)
{
	uint8_t storage[512];
	ld_string_buf b = ld_string_buf_make(dd_slice_u8_make(storage, sizeof storage));
	dd_string words = dd_string_cstr(error->text);
	if (words.len == 0)
	{
		words = dd_status_name(error->status);
	}
	ld_string_buf_add(&b, pf_str("the settings could not be opened ("));
	ld_string_buf_add(&b, words);
	ld_string_buf_add(&b, pf_str("): they are kept in memory for this run"));
	pf_log_note(pf_str("settings"), ld_string_buf_text(&b));
}

/* The application's own store where it has a name and the system gives it one - sys's own choice, or the INI file in
   the folder the place names - else null, with the reason in the log. */
static sys_settings* store_open(pf_logging* l)
{
	if (l->app.name.len == 0)
	{
		return NULL;
	}
	sys_settings_config config;
	memset(&config, 0, sizeof config);
	config.max_entries = PF_SETTINGS_ENTRIES;
	config.max_bytes = PF_SETTINGS_BYTES;
	/* An INI file is read and written whole through scratch of the run's: the store is closed before the run ends. */
	config.alloc = pf_alloc();
	dd_error error;
	memset(&error, 0, sizeof error);
	error.status = DD_NO_MEMORY;
	if (l->place != (uint32_t)PF_DATA_SYSTEM)
	{
		/* The folder is there as the log's was made; where it could not be made the settings are not kept. */
		const dd_status made = sys_dir_create_chain(l->folder, &error);
		if (made != DD_OK)
		{
			error.status = made;
			note_settings_failure(&error);
			return NULL;
		}
	}
	dd_slice_u8 block = dd_slice_u8_make(NULL, 0);
	if (settings_block_make(&config, &block))
	{
		sys_settings* store = NULL;
		dd_status status;
		if (l->place == (uint32_t)PF_DATA_SYSTEM)
		{
			status = sys_settings_open_app(block, &config, &l->app, &store, &error);
		}
		else
		{
			status = sys_settings_open_profile(block, &config, l->ini, &store, &error);
			if (status == DD_UNSUPPORTED)
			{
				status = sys_settings_open_ini(block, &config, l->ini, &store, &error);
			}
		}
		if (status == DD_OK)
		{
			l->store_block = block;
			l->store = store;
			return store;
		}
		settings_block_free(&block);
	}
	note_settings_failure(&error);
	return NULL;
}

/* Settings held in memory over beneath, which may be null: what is set is kept and read back, what is not is read from
   beneath, and nothing is written there. */
static sys_settings* overlay_open(pf_logging* l, sys_settings* beneath)
{
	sys_settings_config memory;
	memset(&memory, 0, sizeof memory);
	memory.max_entries = PF_SETTINGS_MEMORY_ENTRIES;
	memory.max_bytes = PF_SETTINGS_MEMORY_BYTES;
	memory.alloc = pf_alloc();
	dd_slice_u8 block = dd_slice_u8_make(NULL, 0);
	if (!settings_block_make(&memory, &block))
	{
		return NULL;
	}
	sys_settings* overlay = NULL;
	if (sys_settings_open_overlay(block, &memory, beneath, &overlay) != DD_OK)
	{
		settings_block_free(&block);
		return NULL;
	}
	l->settings_block = block;
	return overlay;
}

/* The application's own store where it has one; an agent's session sets and reads over it in memory, which keeps what
   the user's next start finds as it was, and so does an application with no store, whose settings keep nothing. */
static void settings_make(pf_logging* l)
{
	sys_settings* store = store_open(l);
	l->settings = store != NULL && !l->session ? store : overlay_open(l, store);
}

sys_settings* pf_settings(void)
{
	return pf.logging.open ? pf.logging.settings : NULL;
}

/* ---- Begin and end ----------------------------------------------------------------------------------------------- */

static void log_observer(void* ctx, dd_string line);

dd_status pf_log_begin(void)
{
	pf_logging* l = &pf.logging;
	const dd_string name = pf.config.name;
	if (name.len > PF_NAME_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	l->app.name = name;
	l->app.stem = dd_string_make(NULL, 0);
	if (name.len != 0)
	{
		if (sys_app_stem(name, dd_slice_u8_make(l->stem, sizeof l->stem), &l->app.stem) != DD_OK)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	const dd_status placed = place_resolve(l);
	if (placed != DD_OK)
	{
		return placed;
	}
	pf_log_line* lines = (pf_log_line*)dd_alloc(pf_alloc(), (size_t)PF_LOG_QUEUE * sizeof(pf_log_line));
	if (lines == NULL)
	{
		return DD_NO_MEMORY;
	}

	sys_log_config config;
	memset(&config, 0, sizeof config);
	config.max_bytes = PF_LOG_MAX_BYTES;
	config.line_bytes = PF_LOG_LINE_BYTES;
	config.once_capacity = PF_LOG_ONCE;
	const size_t size = sys_log_size(&config);
	uint8_t* bytes = size != 0 ? (uint8_t*)dd_alloc(pf_alloc(), size) : NULL;
	if (bytes == NULL)
	{
		dd_free(pf_alloc(), lines, (size_t)PF_LOG_QUEUE * sizeof(pf_log_line));
		return DD_NO_MEMORY;
	}
	memset(bytes, 0, size);
	l->log_block = dd_slice_u8_make(bytes, size);
	const dd_status status = sys_log_init(l->log_block, &config, &l->log);
	if (status != DD_OK)
	{
		dd_free(pf_alloc(), bytes, size);
		dd_free(pf_alloc(), lines, (size_t)PF_LOG_QUEUE * sizeof(pf_log_line));
		memset(l, 0, sizeof *l);
		return status;
	}
	sys_mutex_lock_exclusive(&queue.lock);
	queue.lines = lines;
	queue.head = 0;
	queue.count = 0;
	sys_mutex_unlock_exclusive(&queue.lock);
	if (name.len != 0)
	{
		log_file_open(l);
	}
	sys_log_set_observer(l->log, log_observer, NULL);
	l->open = true;
	settings_make(l);
	return DD_OK;
}

void pf_log_end(void)
{
	pf_logging* l = &pf.logging;
	if (!l->open)
	{
		return;
	}
	l->open = false;
	l->settings = NULL;
	l->store = NULL;
	settings_block_free(&l->settings_block);
	settings_block_free(&l->store_block);
	sys_log_set_observer(l->log, NULL, NULL);
	sys_log_close(l->log);
	l->log = NULL;
	settings_block_free(&l->log_block);
	sys_mutex_lock_exclusive(&queue.lock);
	pf_log_line* lines = queue.lines;
	queue.lines = NULL;
	queue.head = 0;
	queue.count = 0;
	sys_mutex_unlock_exclusive(&queue.lock);
	dd_free(pf_alloc(), lines, (size_t)PF_LOG_QUEUE * sizeof(pf_log_line));
}

sys_log* pf_log(void)
{
	return pf.logging.open ? pf.logging.log : NULL;
}

void pf_log_note(dd_string context, dd_string message)
{
	if (pf.logging.log != NULL)
	{
		sys_log_write(pf.logging.log, SYS_LOG_MESSAGE, context, message);
	}
}

dd_status pf_app_data_folder(dd_slice_u8 storage, dd_string* folder)
{
	if (folder == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	const pf_logging* l = &pf.logging;
	if (!l->open || l->app.name.len == 0)
	{
		return DD_NOT_FOUND;
	}
	if (l->place == (uint32_t)PF_DATA_SYSTEM)
	{
		return sys_app_data_folder(&l->app, storage, folder, NULL);
	}
	if (storage.len < l->folder.len + 1)
	{
		return DD_TOO_SMALL;
	}
	/* Made again where it has gone since: the folder is the application's to keep its files in. */
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status made = sys_dir_create_chain(l->folder, &error);
	if (made != DD_OK)
	{
		return made;
	}
	memcpy(storage.p, l->folder.p, l->folder.len);
	storage.p[l->folder.len] = 0;
	*folder = dd_string_make(storage.p, l->folder.len);
	return DD_OK;
}

/* ---- Lines for the agent's session ------------------------------------------------------------------------------- */

/* Every line the log writes, on the thread that wrote it, holding the log's lock: one from another thread waits in the
   queue for the loop's next pass, where the session hears it. */
static void log_observer(void* ctx, dd_string line)
{
	(void)ctx;
	if (sys_atomic_load_uptr(&pf.session) != 0)
	{
		pf_log_queue_put(line);
	}
}

void pf_log_queue_put(dd_string line)
{
	sys_mutex_lock_exclusive(&queue.lock);
	if (queue.lines == NULL)
	{
		sys_mutex_unlock_exclusive(&queue.lock);
		return;
	}
	/* A full queue lets go of its oldest line, as the session's own ring does. */
	const uint32_t at = (queue.head + queue.count) % PF_LOG_QUEUE;
	if (queue.count == PF_LOG_QUEUE)
	{
		queue.head = (queue.head + 1) % PF_LOG_QUEUE;
	}
	else
	{
		++queue.count;
	}
	pf_log_line* slot = &queue.lines[at];
	slot->len = line.len < PF_LOG_QUEUE_LINE ? (uint32_t)line.len : (uint32_t)PF_LOG_QUEUE_LINE;
	if (slot->len != 0)
	{
		memcpy(slot->text, line.p, slot->len);
	}
	sys_mutex_unlock_exclusive(&queue.lock);
}

void pf_log_queue_take(void (*fn)(void* ctx, dd_string line), void* ctx)
{
	/* No more than the queue holds in one go, so that a thread that logs faster than this runs cannot keep the loop
	   here. */
	for (uint32_t taken = 0; taken < PF_LOG_QUEUE; ++taken)
	{
		pf_log_line line;
		sys_mutex_lock_exclusive(&queue.lock);
		if (queue.lines == NULL || queue.count == 0)
		{
			sys_mutex_unlock_exclusive(&queue.lock);
			return;
		}
		const pf_log_line* oldest = &queue.lines[queue.head];
		line.len = oldest->len;
		if (line.len != 0)
		{
			memcpy(line.text, oldest->text, line.len);
		}
		queue.head = (queue.head + 1) % PF_LOG_QUEUE;
		--queue.count;
		sys_mutex_unlock_exclusive(&queue.lock);
		fn(ctx, dd_string_make(line.text, line.len));
	}
}

void pf_log_queue_clear(void)
{
	sys_mutex_lock_exclusive(&queue.lock);
	queue.head = 0;
	queue.count = 0;
	sys_mutex_unlock_exclusive(&queue.lock);
}
