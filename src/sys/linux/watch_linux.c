// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folder watch over inotify, as app.cpp's Linux watcher reports it: the changed folders since the last take, each
// once. The caller waits with poll(2) and a timeout, so no thread is started. A recursive root watches the folders below it
// without following links, to at most 4096 watches, and a folder created under it is watched in turn. A queue overflow
// reports every root.

#define _GNU_SOURCE 1

#include "sys_posix.h"

#include "../files/files_internal.h"

#include "libdesktop/sys/watch.h"

#include <dirent.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

enum
{
	SYS_WATCH_MAX_WATCHES = 4096,
	SYS_WATCH_CHUNK = 16 * 1024
};

// What inotify reports of a watched folder.
static const uint32_t SYS_WATCH_MASK = IN_ATTRIB | IN_CLOSE_WRITE | IN_CREATE | IN_DELETE | IN_MOVED_FROM |
                                       IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR | IN_DONT_FOLLOW;

typedef struct sys_watch_root_state
{
	dd_string path;
	bool subfolders;
	bool lost;     // a take could not report what this root held: the root is reported at the next
	bool reported; // the take being made holds a change of this root's
} sys_watch_root_state;

typedef struct sys_watch_entry
{
	int wd;
	uint32_t root;
	dd_string path;
} sys_watch_entry;

struct sys_watch
{
	int fd;
	const dd_allocator* alloc;
	size_t root_count;
	sys_watch_root_state* roots;
	size_t entry_count;
	size_t entry_cap;
	sys_watch_entry* entries;
	bool rewalk;      // events were lost, perhaps of new folders: the recursive roots are walked again for them
	dd_arena strings; // over alloc: the roots, the watched folders and their names, for the watch's life
};

// Adds a watch on folder, which belongs to root. DD_NO_MEMORY when the watch's memory refuses its entry; another failure
// where the system refuses the folder, which is not watched then.
static dd_status sys_watch_add(sys_watch* watch, dd_string folder, uint32_t root)
{
	sys_watch_entry entry;
	sys_posix_path buf;
	sys_watch_entry* entries;
	if (sys_posix_path_make(folder, &buf, NULL) != DD_OK)
	{
		return DD_INVALID_ARGUMENT;
	}
	entry.wd = inotify_add_watch(watch->fd, buf.text, SYS_WATCH_MASK);
	if (entry.wd < 0)
	{
		return DD_IO;
	}
	// If inotify returned an existing watch descriptor (e.g. after a rename), update it in place.
	for (size_t i = 0; i < watch->entry_count; ++i)
	{
		if (watch->entries[i].wd == entry.wd)
		{
			watch->entries[i].root = root;
			watch->entries[i].path = folder;
			return DD_OK;
		}
	}
	if (watch->entry_count >= SYS_WATCH_MAX_WATCHES)
	{
		(void)inotify_rm_watch(watch->fd, entry.wd);
		return DD_LIMIT;
	}
	entry.root = root;
	entry.path = folder;
	entries = (sys_watch_entry*)sys_files_push(&watch->strings, watch->entries, &watch->entry_count, &watch->entry_cap,
	                                           sizeof entry, &entry);
	if (entries == NULL)
	{
		(void)inotify_rm_watch(watch->fd, entry.wd);
		return DD_NO_MEMORY;
	}
	watch->entries = entries;
	return DD_OK;
}

// Watches the folders under folder, by listing each and descending into those that are real folders, not links. The walk
// keeps an explicit stack of folders in an arena of its own over the watch's allocator, given back when it ends; nothing
// recurses. The names of the folders watched are kept in the watch's arena. A folder the system will not watch is left
// out; memory refused, for the walk or for the watch, stops it with DD_NO_MEMORY.
static dd_status sys_watch_tree(sys_watch* watch, dd_string folder, uint32_t root)
{
	dd_arena walk;
	dd_string* stack = NULL;
	size_t depth = 0;
	size_t cap = 0;
	dd_status status = DD_OK;
	dd_arena_init_growable(&walk, watch->alloc, SYS_WATCH_CHUNK);
	stack = (dd_string*)sys_files_push(&walk, stack, &depth, &cap, sizeof folder, &folder);
	if (stack == NULL)
	{
		status = DD_NO_MEMORY;
	}
	while (status == DD_OK && depth != 0 && watch->entry_count < SYS_WATCH_MAX_WATCHES)
	{
		const dd_string current = stack[--depth];
		sys_posix_path buf;
		DIR* dir;
		if (sys_posix_path_make(current, &buf, NULL) != DD_OK)
		{
			continue;
		}
		dir = opendir(buf.text);
		if (dir == NULL)
		{
			continue;
		}
		for (struct dirent* item = readdir(dir); item != NULL && status == DD_OK; item = readdir(dir))
		{
			const dd_arena_mark mark = dd_arena_save(&walk);
			struct stat st;
			if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0)
			{
				continue;
			}
			const dd_string child = sys_files_join(&walk, current, dd_string_cstr(item->d_name));
			if (walk.failed)
			{
				status = DD_NO_MEMORY;
				continue;
			}
			if (lstat((const char*)child.p, &st) != 0 || !S_ISDIR(st.st_mode))
			{
				dd_arena_restore(&walk, mark);
				continue;
			}
			const dd_string kept = dd_arena_string(&watch->strings, child);
			dd_arena_restore(&walk, mark);
			const dd_status added = watch->strings.failed ? DD_NO_MEMORY : sys_watch_add(watch, kept, root);
			if (added == DD_NO_MEMORY)
			{
				status = added;
			}
			else if (added == DD_OK)
			{
				stack = (dd_string*)sys_files_push(&walk, stack, &depth, &cap, sizeof kept, &kept);
				status = stack != NULL ? DD_OK : DD_NO_MEMORY;
			}
		}
		(void)closedir(dir);
	}
	dd_arena_free(&walk);
	return status;
}

static void sys_watch_forget(sys_watch* watch, int wd)
{
	for (size_t i = 0; i < watch->entry_count; ++i)
	{
		if (watch->entries[i].wd == wd)
		{
			watch->entries[i] = watch->entries[--watch->entry_count];
			return;
		}
	}
}

static const sys_watch_entry* sys_watch_find(const sys_watch* watch, int wd)
{
	for (size_t i = 0; i < watch->entry_count; ++i)
	{
		if (watch->entries[i].wd == wd)
		{
			return &watch->entries[i];
		}
	}
	return NULL;
}

static void sys_watch_free(sys_watch* watch, const dd_allocator* alloc)
{
	if (watch->fd >= 0)
	{
		(void)close(watch->fd);
	}
	dd_arena_free(&watch->strings);
	dd_free(alloc, watch, sizeof *watch);
}

// Checks a root and starts watching it, and the folders below it when it is recursive.
static dd_status sys_watch_start_root(sys_watch* watch, sys_watch_root root, uint32_t index, dd_error* error)
{
	sys_path_state state;
	sys_watch_root_state* kept = &watch->roots[index];
	dd_status status = sys_native_state(root.path, &state, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (state.presence != SYS_PRESENCE_FOUND)
	{
		return dd_fail(error, DD_NOT_FOUND, dd_string_cstr("A folder to watch is not there."));
	}
	if ((state.flags & SYS_STATE_DIRECTORY) == 0)
	{
		return dd_fail(error, DD_NOT_DIRECTORY, dd_string_cstr("A root to watch is not a folder."));
	}
	kept->path = dd_arena_string(&watch->strings, root.path);
	kept->subfolders = root.subfolders;
	kept->lost = false;
	kept->reported = false;
	if (watch->strings.failed)
	{
		return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The watch could not be made: memory is short."));
	}
	status = sys_watch_add(watch, kept->path, index);
	if (status == DD_OK && root.subfolders)
	{
		status = sys_watch_tree(watch, kept->path, index);
	}
	if (status == DD_NO_MEMORY)
	{
		return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The watch could not be made: memory is short."));
	}
	if (status != DD_OK)
	{
		return dd_fail(error, DD_IO, dd_string_cstr("The folder could not be watched."));
	}
	return DD_OK;
}

dd_status sys_watch_open(sys_watch_roots roots, const dd_allocator* alloc, sys_watch** out, dd_error* error)
{
	sys_watch* watch;
	dd_status status = DD_OK;
	*out = NULL;
	if (alloc == NULL)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("A watch needs an allocator."));
	}
	if (roots.len == 0 || roots.len > UINT32_MAX)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("A watch needs at least one root."));
	}
	watch = (sys_watch*)dd_alloc(alloc, sizeof *watch);
	if (watch == NULL)
	{
		return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The watch could not be made: memory is short."));
	}
	memset(watch, 0, sizeof *watch);
	watch->alloc = alloc;
	dd_arena_init_growable(&watch->strings, alloc, SYS_WATCH_CHUNK);
	watch->root_count = roots.len;
	watch->roots = (sys_watch_root_state*)dd_arena_array(&watch->strings, roots.len, sizeof(sys_watch_root_state),
	                                                     _Alignof(sys_watch_root_state));
	watch->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (watch->fd < 0)
	{
		status = sys_posix_fail(error, errno);
	}
	else if (watch->roots == NULL)
	{
		status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The watch could not be made: memory is short."));
	}
	for (size_t i = 0; status == DD_OK && i < roots.len; ++i)
	{
		status = sys_watch_start_root(watch, roots.p[i], (uint32_t)i, error);
	}
	if (status != DD_OK)
	{
		sys_watch_free(watch, alloc);
		return status;
	}
	*out = watch;
	return DD_OK;
}

void sys_watch_close(sys_watch* watch, const dd_allocator* alloc)
{
	if (watch != NULL)
	{
		sys_watch_free(watch, alloc);
	}
}

// The names a take reports, in scratch: each folder once.
typedef struct sys_watch_names
{
	dd_arena* arena;
	dd_string* p;
	size_t len;
	size_t cap;
} sys_watch_names;

// Adds a folder to the names a take reports unless it is there already.
static dd_status sys_watch_pend(sys_watch_names* names, dd_string folder)
{
	dd_string* grown;
	for (size_t i = 0; i < names->len; ++i)
	{
		if (dd_string_eq(names->p[i], folder))
		{
			return DD_OK;
		}
	}
	grown = (dd_string*)sys_files_push(names->arena, names->p, &names->len, &names->cap, sizeof folder, &folder);
	if (grown == NULL)
	{
		return DD_NO_MEMORY;
	}
	names->p = grown;
	return DD_OK;
}

// Every root reported: the queue overflowed, so what changed is not known.
static dd_status sys_watch_pend_roots(sys_watch* watch, sys_watch_names* names)
{
	dd_status status = DD_OK;
	for (size_t i = 0; i < watch->root_count; ++i)
	{
		watch->roots[i].reported = true;
		if (status == DD_OK)
		{
			status = sys_watch_pend(names, watch->roots[i].path);
		}
	}
	return status;
}

// Marks an event's root(s) as reported after an earlier OOM so the next take reports them as lost.
static void sys_watch_mark_lost_event(sys_watch* watch, const struct inotify_event* ev)
{
	if ((ev->mask & IN_Q_OVERFLOW) != 0)
	{
		watch->rewalk = true;
		for (size_t i = 0; i < watch->root_count; ++i)
		{
			watch->roots[i].reported = true;
		}
		return;
	}
	const sys_watch_entry* entry = sys_watch_find(watch, ev->wd);
	if (entry == NULL)
	{
		return;
	}
	if ((ev->mask & IN_IGNORED) != 0)
	{
		sys_watch_forget(watch, ev->wd);
		return;
	}
	watch->roots[entry->root].reported = true;
}

// One event: the folder it is in is reported, and a folder made under a recursive root is watched as the others are.
static dd_status sys_watch_event(sys_watch* watch, const struct inotify_event* ev, sys_watch_names* names)
{
	const sys_watch_entry* entry;
	uint32_t root;
	dd_string path;
	dd_status status;
	if ((ev->mask & IN_Q_OVERFLOW) != 0)
	{
		watch->rewalk = true;
		return sys_watch_pend_roots(watch, names);
	}
	entry = sys_watch_find(watch, ev->wd);
	if (entry == NULL)
	{
		return DD_OK;
	}
	if ((ev->mask & IN_IGNORED) != 0)
	{
		sys_watch_forget(watch, ev->wd);
		return DD_OK;
	}
	// Adding a watch may move the entries, so what is needed of this one is copied first.
	root = entry->root;
	path = entry->path;
	watch->roots[root].reported = true;
	status = sys_watch_pend(names, path);
	if (status == DD_OK && (ev->mask & IN_ISDIR) != 0 && (ev->mask & (IN_CREATE | IN_MOVED_TO)) != 0 &&
	    watch->roots[root].subfolders && ev->len != 0)
	{
		const dd_string folder = sys_files_join(&watch->strings, path, dd_string_cstr(ev->name));
		if (!watch->strings.failed && sys_watch_add(watch, folder, root) == DD_OK)
		{
			// Best effort: the new folder's own change is reported now, and a folder below it the watch cannot keep is
			// left out, as one the system will not watch is.
			(void)sys_watch_tree(watch, folder, root);
		}
	}
	return status;
}

// Reads the events until none is left, so the take reports everything that changed up to now.
static dd_status sys_watch_drain(sys_watch* watch, sys_watch_names* names)
{
	dd_status status = DD_OK;
	while (status == DD_OK)
	{
		uint64_t buffer[512];
		ssize_t got;
		size_t at = 0;
		do
		{
			got = read(watch->fd, buffer, sizeof buffer);
		} while (got < 0 && errno == EINTR);
		if (got <= 0)
		{
			break;
		}
		while (at < (size_t)got)
		{
			const struct inotify_event* ev = (const struct inotify_event*)((const uint8_t*)buffer + at);
			at += sizeof *ev + ev->len;
			if (status == DD_OK)
			{
				status = sys_watch_event(watch, ev, names);
			}
			else
			{
				sys_watch_mark_lost_event(watch, ev);
			}
		}
	}
	return status;
}

// Watches the folders made while events were lost. A folder already watched keeps its watch. A walk that memory stopped is
// made again at the next take.
static void sys_watch_rewalk(sys_watch* watch)
{
	dd_status status = DD_OK;
	for (size_t i = 0; status != DD_NO_MEMORY && i < watch->root_count; ++i)
	{
		if (watch->roots[i].subfolders)
		{
			status = sys_watch_tree(watch, watch->roots[i].path, (uint32_t)i);
		}
	}
	watch->rewalk = status == DD_NO_MEMORY;
}

dd_status sys_watch_take(sys_watch* watch, uint32_t timeout_ms, dd_arena* scratch, dd_pack* pack, const dd_block** out,
                         dd_error* error)
{
	sys_watch_names names;
	struct pollfd waiting;
	dd_status status = DD_OK;
	dd_arena_mark mark;
	int ready = 0;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	names.arena = scratch;
	names.p = NULL;
	names.len = 0;
	names.cap = 0;
	waiting.fd = watch->fd;
	waiting.events = POLLIN;
	waiting.revents = 0;
	for (size_t i = 0; i < watch->root_count; ++i)
	{
		watch->roots[i].reported = false;
	}
	// A root whose changes a take could not report is reported now, as an overflow is.
	for (size_t i = 0; status == DD_OK && i < watch->root_count; ++i)
	{
		if (watch->roots[i].lost)
		{
			watch->roots[i].reported = true;
			status = sys_watch_pend(&names, watch->roots[i].path);
		}
	}
	if (status == DD_OK)
	{
		// A timeout past what poll takes is clamped, not wrapped into an infinite wait; a take with changes to report
		// does not wait.
		const int wait_ms = names.len != 0 ? 0
		                    : timeout_ms == SYS_WAIT_INFINITE
		                        ? -1
		                        : (int)(timeout_ms < (uint32_t)INT32_MAX ? timeout_ms : (uint32_t)INT32_MAX);
		do
		{
			ready = poll(&waiting, 1, wait_ms);
		} while (ready < 0 && errno == EINTR);
	}
	if (status == DD_OK && ready > 0)
	{
		status = sys_watch_drain(watch, &names);
	}
	if (watch->rewalk)
	{
		sys_watch_rewalk(watch);
	}
	if (status == DD_OK)
	{
		const dd_view_string changed = {names.p, names.len};
		status = sys_files_pack_changes(changed, pack, out, error);
	}
	else
	{
		(void)dd_fail(error, status, dd_string_cstr("The changes could not be reported: memory is short."));
	}
	for (size_t i = 0; i < watch->root_count; ++i)
	{
		if (watch->roots[i].reported)
		{
			watch->roots[i].lost = status != DD_OK;
		}
	}
	dd_arena_restore(scratch, mark);
	return status;
}
