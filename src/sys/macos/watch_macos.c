// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folder watch on macOS, over FSEvents, reporting the folder of each change since the last take, once. A
// file's change is in the folder that holds it; a folder's own change is in that folder, or, when no root holds that
// folder, in its parent. A root holds its own folder, and with subfolders everything beneath it. FSEvents delivers on a
// serial dispatch queue of the watch's own and its callback notes each folder under a mutex; a take waits on a
// condition variable with its timeout. No thread of sys's is started, and nothing calls back into the caller. Each root
// is watched by the path the system resolves it to, and a folder is matched under either spelling, so a change is
// reported whichever way the system names it; the folder is given back in the spelling the caller used.

#include "sys_posix.h"

#include "../files/files_internal.h"

#include "libdesktop/sys/watch.h"

#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// A root as the caller gave it and as the system resolves it, both without a trailing '/' except the root "/" itself.
typedef struct sys_watch_root_state
{
	dd_string path;
	dd_string real;
	dev_t device;
	ino_t inode;
	struct timespec birth;
	bool identified;
	bool subfolders;
} sys_watch_root_state;

struct sys_watch
{
	dd_arena strings; // over the caller's allocator: the roots, then the folders noted since the last take
	dd_arena_mark after_roots;
	// A folder could not be noted for want of memory, or a take could not report what it held: every root is reported at
	// the next take, as an overflow is.
	bool lost;
	size_t root_count;
	sys_watch_root_state* roots;
	FSEventStreamRef stream;
	bool started;
	dispatch_queue_t queue;
	pthread_mutex_t lock;
	pthread_cond_t changed;
	dd_string* pending;
	size_t pending_count;
	size_t pending_cap;
};

// The length of a path without the trailing '/' that only the root keeps.
static size_t sys_watch_trimmed(const char* path, size_t len)
{
	while (len > 1 && path[len - 1] == '/')
	{
		--len;
	}
	return len;
}

// The length of the folder that holds path: zero where path has no separator, and one for a path directly under the root.
static size_t sys_watch_parent_len(const char* path, size_t len)
{
	size_t at = len;
	while (at > 0 && path[at - 1] != '/')
	{
		--at;
	}
	if (at == 0)
	{
		return 0;
	}
	return at == 1 ? 1 : at - 1;
}

// Whether folder is the prefix itself or, when subfolders is set, a folder beneath it.
static bool sys_watch_within(const char* folder, size_t flen, const char* prefix, size_t plen, bool subfolders)
{
	if (flen == plen && memcmp(folder, prefix, plen) == 0)
	{
		return true;
	}
	if (!subfolders)
	{
		return false;
	}
	if (plen == 1 && prefix[0] == '/')
	{
		return flen > 1 && folder[0] == '/';
	}
	return flen > plen && memcmp(folder, prefix, plen) == 0 && folder[plen] == '/';
}

// Writes the folder in the spelling the caller gave the root that holds it, and reports whether a root holds it at all.
// The folder is held under either spelling of a root, the one the caller gave or the one the system resolves it to.
static bool sys_watch_held(const sys_watch* watch, const char* folder, size_t flen, char* out, size_t cap, size_t* olen)
{
	for (size_t i = 0; i < watch->root_count; ++i)
	{
		const sys_watch_root_state* root = &watch->roots[i];
		const dd_string spellings[2] = {root->real, root->path};
		const size_t count = dd_string_eq(root->real, root->path) ? 1 : 2;
		for (size_t s = 0; s < count; ++s)
		{
			const char* prefix = (const char*)spellings[s].p;
			const size_t plen = spellings[s].len;
			size_t at, rest, total;
			if (!sys_watch_within(folder, flen, prefix, plen, root->subfolders))
			{
				continue;
			}
			/* What lies beneath the prefix: the prefix's own length, or the leading '/' of the root "/", which is not repeated. */
			at = plen == 1 && prefix[0] == '/' ? 1 : plen;
			rest = flen - at;
			total = root->path.len + rest;
			if (total >= cap)
			{
				return false;
			}
			memcpy(out, root->path.p, root->path.len);
			memcpy(out + root->path.len, folder + at, rest);
			*olen = total;
			return true;
		}
	}
	return false;
}

// Notes a folder that changed, once, under the watch's lock. A folder that cannot be noted for want of memory is dropped,
// and the next change to it is noted again.
static void sys_watch_note(sys_watch* watch, const char* folder, size_t len)
{
	const dd_string text = ld_string_make((const uint8_t*)folder, len);
	dd_string copy;
	dd_string* grown;
	for (size_t i = 0; i < watch->pending_count; ++i)
	{
		if (dd_string_eq(watch->pending[i], text))
		{
			return;
		}
	}
	copy = dd_arena_string(&watch->strings, text);
	grown = watch->strings.failed ? NULL
	                              : (dd_string*)sys_files_push(&watch->strings, watch->pending, &watch->pending_count,
	                                                           &watch->pending_cap, sizeof copy, &copy);
	if (grown == NULL)
	{
		watch->lost = true;
		return;
	}
	watch->pending = grown;
}

// Notes the folder under the caller's spelling of the root that holds it, and reports whether a root held it.
static bool sys_watch_note_held(sys_watch* watch, const char* folder, size_t len)
{
	char out[SYS_POSIX_MAX_PATH];
	size_t olen = 0;
	if (!sys_watch_held(watch, folder, len, out, sizeof out, &olen))
	{
		return false;
	}
	sys_watch_note(watch, out, olen);
	return true;
}

static const sys_watch_root_state* sys_watch_original_root(const sys_watch* watch, const char* path, size_t len)
{
	const dd_string text = ld_string_make((const uint8_t*)path, len);
	for (size_t i = 0; i < watch->root_count; ++i)
	{
		const sys_watch_root_state* root = &watch->roots[i];
		if (root->identified && (dd_string_eq(text, root->real) || dd_string_eq(text, root->path)))
		{
			return root;
		}
	}
	return NULL;
}

static bool sys_watch_same_directory(const sys_watch_root_state* root, const char* path)
{
	struct stat state;
	return stat(path, &state) == 0 && S_ISDIR(state.st_mode) && state.st_dev == root->device &&
	       state.st_ino == root->inode && state.st_birthtimespec.tv_sec == root->birth.tv_sec &&
	       state.st_birthtimespec.tv_nsec == root->birth.tv_nsec;
}

// FSEvents' callback, on the watch's queue. The changes are noted under the lock.
static void sys_watch_on_events(ConstFSEventStreamRef stream, void* info, size_t count, void* paths,
                                const FSEventStreamEventFlags flags[], const FSEventStreamEventId ids[])
{
	sys_watch* watch = (sys_watch*)info;
	const CFArrayRef list = (CFArrayRef)paths;
	(void)stream;
	(void)ids;
	pthread_mutex_lock(&watch->lock);
	for (size_t i = 0; i < count && !watch->lost; ++i)
	{
		if ((flags[i] & kFSEventStreamEventFlagHistoryDone) != 0)
		{
			continue;
		}
		if ((flags[i] & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped |
		                 kFSEventStreamEventFlagKernelDropped)) != 0)
		{
			watch->lost = true;
			break;
		}
		char text[SYS_POSIX_MAX_PATH];
		const CFStringRef item = (CFStringRef)CFArrayGetValueAtIndex(list, (CFIndex)i);
		size_t len, parent;
		if (item == NULL || !CFStringGetFileSystemRepresentation(item, text, (CFIndex)sizeof text))
		{
			continue;
		}
		len = sys_watch_trimmed(text, strlen(text));
		// A create-only event for the original root can enter the journal after the watch has opened.
		if (flags[i] == (kFSEventStreamEventFlagItemIsDir | kFSEventStreamEventFlagItemCreated))
		{
			const sys_watch_root_state* root = sys_watch_original_root(watch, text, len);
			if (root != NULL)
			{
				pthread_mutex_unlock(&watch->lock);
				const bool unchanged = sys_watch_same_directory(root, text);
				pthread_mutex_lock(&watch->lock);
				if (unchanged || watch->lost)
				{
					continue;
				}
			}
		}
		parent = sys_watch_parent_len(text, len);
		if ((flags[i] & kFSEventStreamEventFlagItemIsDir) != 0)
		{
			if (!sys_watch_note_held(watch, text, len) && parent != 0)
			{
				sys_watch_note_held(watch, text, parent);
			}
		}
		else if (parent != 0)
		{
			sys_watch_note_held(watch, text, parent);
		}
	}
	pthread_cond_broadcast(&watch->changed);
	pthread_mutex_unlock(&watch->lock);
}

// Checks one root: that it is a folder that is there, as the other systems' watches check theirs.
static dd_status sys_watch_check_root(dd_string path, dd_error* error)
{
	sys_path_state state = {0};
	dd_status status = sys_files_check_path(path, error);
	if (status == DD_OK)
	{
		status = sys_native_state(path, &state, error);
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (state.presence != SYS_PRESENCE_FOUND)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("A folder to watch is not there."));
		return DD_NOT_FOUND;
	}
	if ((state.flags & SYS_STATE_DIRECTORY) == 0)
	{
		(void)dd_fail(error, DD_NOT_DIRECTORY, dd_string_cstr("A root to watch is not a folder."));
		return DD_NOT_DIRECTORY;
	}
	return DD_OK;
}

// Keep the resolved spelling and identity of the folder present before the stream starts.
static dd_string sys_watch_resolve(dd_arena* arena, dd_string path, sys_watch_root_state* root)
{
	sys_posix_path buf;
	char resolved[SYS_POSIX_MAX_PATH];
	if (sys_posix_path_make(path, &buf, NULL) != DD_OK)
	{
		return dd_arena_string(arena, path);
	}
	const char* const real = realpath(buf.text, resolved);
	struct stat state;
	if (stat(real != NULL ? real : buf.text, &state) == 0 && S_ISDIR(state.st_mode))
	{
		root->device = state.st_dev;
		root->inode = state.st_ino;
		root->birth = state.st_birthtimespec;
		root->identified = true;
	}
	return dd_arena_string(arena, real != NULL ? dd_string_cstr(real) : path);
}

// Waits on watch->changed until monotonic deadline_ns using relative timedwait so wall-clock jumps never stall it.
static int sys_watch_wait_until(sys_watch* watch, uint64_t deadline_ns)
{
	const uint64_t now = sys_monotonic_ns();
	if (now >= deadline_ns)
	{
		return ETIMEDOUT;
	}
	const uint64_t remaining = deadline_ns - now;
	struct timespec rel;
	rel.tv_sec = (time_t)(remaining / UINT64_C(1000000000));
	rel.tv_nsec = (long)(remaining % UINT64_C(1000000000));
	return pthread_cond_timedwait_relative_np(&watch->changed, &watch->lock, &rel);
}

// Does nothing. Submitted to the watch's serial queue with dispatch_sync_f, it returns once every callback queued before
// it has run.
static void sys_watch_drained(void* context)
{
	(void)context;
}

static void sys_watch_reset_pending(sys_watch* watch)
{
	watch->pending = NULL;
	watch->pending_count = 0;
	watch->pending_cap = 0;
	dd_arena_restore(&watch->strings, watch->after_roots);
}

dd_status sys_watch_open(sys_watch_roots roots, const dd_allocator* alloc, sys_watch** out, dd_error* error)
{
	sys_watch* watch;
	CFMutableArrayRef paths = NULL;
	FSEventStreamContext context;
	dd_status status = DD_OK;
	*out = NULL;
	if (alloc == NULL)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("A watch needs an allocator."));
	}
	if (roots.len == 0)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("A watch needs at least one root."));
		return DD_INVALID_ARGUMENT;
	}
	for (size_t i = 0; status == DD_OK && i < roots.len; ++i)
	{
		status = sys_watch_check_root(roots.p[i].path, error);
	}
	if (status != DD_OK)
	{
		return status;
	}
	watch = (sys_watch*)dd_alloc(alloc, sizeof *watch);
	if (watch == NULL)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The watch could not be made: memory is short."));
		return DD_NO_MEMORY;
	}
	memset(watch, 0, sizeof *watch);
	int code = pthread_mutex_init(&watch->lock, NULL);
	if (code != 0)
	{
		dd_free(alloc, watch, sizeof *watch);
		return sys_posix_fail(error, code);
	}
	code = pthread_cond_init(&watch->changed, NULL);
	if (code != 0)
	{
		pthread_mutex_destroy(&watch->lock);
		dd_free(alloc, watch, sizeof *watch);
		return sys_posix_fail(error, code);
	}
	dd_arena_init_growable(&watch->strings, alloc, 0);
	watch->root_count = roots.len;
	watch->roots = (sys_watch_root_state*)dd_arena_array(&watch->strings, roots.len, sizeof *watch->roots,
	                                                     _Alignof(sys_watch_root_state));
	if (watch->roots == NULL)
	{
		status = DD_NO_MEMORY;
	}
	for (size_t i = 0; status == DD_OK && i < roots.len; ++i)
	{
		const dd_string path = ld_string_make(roots.p[i].path.p,
		                                      sys_watch_trimmed((const char*)roots.p[i].path.p, roots.p[i].path.len));
		watch->roots[i].path = dd_arena_string(&watch->strings, path);
		watch->roots[i].real = sys_watch_resolve(&watch->strings, path, &watch->roots[i]);
		watch->roots[i].subfolders = roots.p[i].subfolders;
		if (watch->strings.failed)
		{
			status = DD_NO_MEMORY;
		}
	}
	if (status == DD_OK)
	{
		watch->after_roots = dd_arena_save(&watch->strings);
		paths = CFArrayCreateMutable(kCFAllocatorDefault, (CFIndex)roots.len, &kCFTypeArrayCallBacks);
		if (paths == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}
	for (size_t i = 0; status == DD_OK && i < roots.len; ++i)
	{
		const CFStringRef item = CFStringCreateWithBytes(kCFAllocatorDefault, watch->roots[i].real.p,
		                                                 (CFIndex)watch->roots[i].real.len, kCFStringEncodingUTF8,
		                                                 false);
		if (item == NULL)
		{
			status = DD_INVALID_ARGUMENT;
			break;
		}
		CFArrayAppendValue(paths, item);
		CFRelease(item);
	}
	if (status == DD_OK)
	{
		watch->queue = dispatch_queue_create("libdesktop.sys.watch", DISPATCH_QUEUE_SERIAL);
		if (watch->queue == NULL)
		{
			status = DD_IO;
		}
	}
	if (status == DD_OK)
	{
		memset(&context, 0, sizeof context);
		context.info = watch;
		watch->stream = FSEventStreamCreate(kCFAllocatorDefault, sys_watch_on_events, &context, paths,
		                                    kFSEventStreamEventIdSinceNow, 0.05,
		                                    kFSEventStreamCreateFlagUseCFTypes | kFSEventStreamCreateFlagFileEvents |
		                                        kFSEventStreamCreateFlagNoDefer);
		if (watch->stream == NULL)
		{
			status = DD_IO;
		}
		else
		{
			FSEventStreamSetDispatchQueue(watch->stream, watch->queue);
			watch->started = FSEventStreamStart(watch->stream);
			if (!watch->started)
			{
				status = DD_IO;
			}
		}
	}
	if (paths != NULL)
	{
		CFRelease(paths);
	}
	if (status != DD_OK)
	{
		(void)dd_fail(error, status, dd_string_cstr("The folders could not be watched."));
		sys_watch_close(watch, alloc);
		return status;
	}
	*out = watch;
	return DD_OK;
}

void sys_watch_close(sys_watch* watch, const dd_allocator* alloc)
{
	if (watch == NULL)
	{
		return;
	}
	if (watch->stream != NULL)
	{
		if (watch->started)
		{
			FSEventStreamStop(watch->stream);
		}
		FSEventStreamInvalidate(watch->stream);
		FSEventStreamRelease(watch->stream);
	}
	/* Callbacks already queued run before the queue is released, so none runs once the lock is gone. */
	if (watch->queue != NULL)
	{
		dispatch_sync_f(watch->queue, NULL, sys_watch_drained);
		dispatch_release(watch->queue);
	}
	pthread_cond_destroy(&watch->changed);
	pthread_mutex_destroy(&watch->lock);
	dd_arena_free(&watch->strings);
	dd_free(alloc, watch, sizeof *watch);
}

// Copies what the take reports into scratch, under the watch's lock: every root when changes were lost, else the folders
// noted. DD_NO_MEMORY when scratch refuses them.
static dd_status sys_watch_copy_taken(sys_watch* watch, dd_arena* scratch, dd_string** names, size_t* count,
                                      size_t* cap)
{
	const bool all = watch->lost;
	const size_t n = all ? watch->root_count : watch->pending_count;
	for (size_t i = 0; i < n; ++i)
	{
		const dd_string copy = dd_arena_string(scratch, all ? watch->roots[i].path : watch->pending[i]);
		*names = scratch->failed ? NULL : (dd_string*)sys_files_push(scratch, *names, count, cap, sizeof copy, &copy);
		if (*names == NULL)
		{
			return DD_NO_MEMORY;
		}
	}
	return DD_OK;
}

dd_status sys_watch_take(sys_watch* watch, uint32_t timeout_ms, dd_arena* scratch, dd_pack* pack, const dd_block** out,
                         dd_error* error)
{
	dd_string* names = NULL;
	size_t count = 0;
	size_t cap = 0;
	dd_status status;
	dd_arena_mark mark;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	pthread_mutex_lock(&watch->lock);
	if (timeout_ms != 0)
	{
		const bool bounded = timeout_ms != SYS_WAIT_INFINITE;
		const uint64_t deadline_ns = bounded ? sys_monotonic_ns() + (uint64_t)timeout_ms * UINT64_C(1000000) : 0;
		while (watch->pending_count == 0 && !watch->lost)
		{
			if (!bounded)
			{
				if (pthread_cond_wait(&watch->changed, &watch->lock) != 0)
				{
					break;
				}
			}
			else if (sys_watch_wait_until(watch, deadline_ns) != 0)
			{
				break;
			}
		}
	}
	status = sys_watch_copy_taken(watch, scratch, &names, &count, &cap);
	// What was taken is given up with the arena space its names took, past the roots; a take that cannot report it
	// reports every root at the next one.
	sys_watch_reset_pending(watch);
	watch->lost = status != DD_OK;
	pthread_mutex_unlock(&watch->lock);
	if (status == DD_OK)
	{
		const dd_view_string changed = {names, count};
		status = sys_files_pack_changes(changed, pack, out, error);
		if (status != DD_OK)
		{
			pthread_mutex_lock(&watch->lock);
			watch->lost = true;
			pthread_mutex_unlock(&watch->lock);
		}
	}
	else
	{
		(void)dd_fail(error, status, dd_string_cstr("The changes could not be reported: memory is short."));
	}
	dd_arena_restore(scratch, mark);
	return status;
}
