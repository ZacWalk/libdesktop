// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: copying, moving and deleting files and folder trees, with progress and cancellation between chunks. A copy
// goes through a stage beside its destination and is renamed over it when complete; a tree is removed depth first by an
// explicit stack of the folders being listed, each folder removed once it is empty. Everything a call needs is in the
// caller's scratch, given back as it goes, and the calls are sys's own file, path and folder calls, so this file makes no
// system call of its own.

#include "files_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	// The chunk a copy moves at a time.
	SYS_COPY_CHUNK = 64 * 1024,
	// The longest name of a folder's entry, in UTF-8, with its terminator.
	SYS_TREE_NAME_STORAGE = 1024
};

static const sys_transfer_options sys_transfer_defaults = {false, false, false, NULL, NULL};

static bool sys_files_is_separator(uint8_t c)
{
	return c == '/' || c == '\\';
}

// Whether the transfer is to stop: its token was set, or its progress asked it to.
static bool sys_files_stopping(const sys_transfer_options* options)
{
	return sys_cancel_requested(options->cancel);
}

// Reports progress; false when the caller's progress asks the transfer to stop.
static bool sys_files_report(const sys_transfer_options* options, uint64_t done, uint64_t total)
{
	return dd_progress_report(options->progress, done, total);
}

// Creates a new file at path for a copy to write. The copy's write side shares nothing with other opens.
static dd_status sys_files_create(dd_string path, sys_file* file, dd_error* error)
{
	sys_open_mode mode;
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_NEW;
	mode.share = SYS_SHARE_READ;
	mode.attributes = 0;
	mode.sequential = false;
	return sys_file_open(path, mode, file, error);
}

// Opens the copy's target: the destination itself, created exclusively, or a stage beside it that is renamed over the
// destination once the copy is complete. *target is the name the bytes go to, in scratch.
static dd_status sys_files_open_target(dd_arena* scratch, dd_string to, bool staged, sys_file* file, dd_string* target,
                                       dd_error* error)
{
	static const char stage_suffix[] = ".sys-copy-";
	dd_slice_u8 storage;
	size_t size;
	if (!staged)
	{
		dd_error words;
		const dd_status status = sys_files_create(to, file, &words);
		*target = to;
		if (status == DD_EXISTS)
		{
			return dd_fail(error, DD_EXISTS, dd_string_cstr("The destination exists."));
		}
		if (status != DD_OK && error != NULL)
		{
			*error = words;
		}
		return status;
	}
	// The stage holds the destination's name, the suffix, sixteen hex digits and a NUL.
	if (!dd_add_size(to.len, sizeof stage_suffix + 16, &size))
	{
		return dd_fail(error, DD_TOO_LARGE, dd_string_cstr("The destination's name is too long."));
	}
	storage = dd_arena_bytes(scratch, size);
	if (storage.p == NULL)
	{
		return sys_files_no_memory(error);
	}
	return sys_temp_file_beside(to, dd_string_cstr(stage_suffix), storage, target, file, error);
}

// Copies every byte of from into to, reporting progress after each chunk and stopping before the next when cancelled.
// *copied is what reached to; a cancel sets *cancelled and is not an error.
static dd_status sys_files_copy_bytes(const sys_file* from, const sys_file* to, uint64_t total,
                                      const sys_transfer_options* options, dd_slice_u8 buffer, uint64_t* copied,
                                      bool* cancelled, dd_error* error)
{
	uint64_t offset = 0;
	*copied = 0;
	*cancelled = false;
	for (;;)
	{
		size_t got = 0;
		dd_status status;
		if (sys_files_stopping(options))
		{
			*cancelled = true;
			return DD_OK;
		}
		status = sys_file_read_at(from, offset, buffer, &got, error);
		if (status != DD_OK)
		{
			return status;
		}
		if (got == 0)
		{
			break;
		}
		for (size_t done = 0; done < got;)
		{
			size_t wrote = 0;
			status = sys_file_write_at(to, offset + done, dd_view_u8_make(buffer.p + done, got - done), &wrote, error);
			if (status != DD_OK)
			{
				return status;
			}
			if (wrote == 0)
			{
				return dd_fail(error, DD_IO, dd_string_cstr("The destination took no bytes."));
			}
			done += wrote;
		}
		offset += got;
		*copied = offset;
		if (!sys_files_report(options, offset, total))
		{
			*cancelled = true;
			return DD_OK;
		}
	}
	return DD_OK;
}

// Opens the source and its target and copies the bytes, keeping the source's information in *info. *created is whether
// the target was made, so a failure removes what it made.
static dd_status sys_files_copy_open(dd_string from, dd_string to, bool staged, const sys_transfer_options* options,
                                     dd_arena* scratch, sys_file_info* info, dd_string* target, bool* created,
                                     uint64_t* copied, bool* cancelled, dd_error* error)
{
	sys_open_mode read_mode;
	sys_file from_file = {0};
	sys_file to_file = {0};
	uint64_t total = 0;
	dd_slice_u8 buffer = dd_arena_bytes(scratch, SYS_COPY_CHUNK);
	dd_status status;
	if (buffer.p == NULL)
	{
		return sys_files_no_memory(error);
	}
	read_mode.access = SYS_ACCESS_READ;
	read_mode.disposition = SYS_OPEN_EXISTING;
	read_mode.share = SYS_SHARE_ALL;
	read_mode.attributes = 0;
	read_mode.sequential = true;
	status = sys_file_open(from, read_mode, &from_file, error);
	if (status != DD_OK)
	{
		return status;
	}
	status = sys_file_size(&from_file, &total, error);
	if (status == DD_OK)
	{
		status = sys_path_info(from, info, error);
	}
	if (status == DD_OK)
	{
		status = sys_files_open_target(scratch, to, staged, &to_file, target, error);
		*created = status == DD_OK;
	}
	if (status == DD_OK)
	{
		// Before the bytes, so a private file's are never in one that others may read.
		sys_native_copy_mode(&from_file, &to_file);
		status = sys_files_copy_bytes(&from_file, &to_file, total, options, buffer, copied, cancelled, error);
		if (status == DD_OK && !*cancelled)
		{
			status = sys_file_flush(&to_file, error);
		}
	}
	sys_file_close(&to_file);
	sys_file_close(&from_file);
	return status;
}

// Copies from to to. Writes out->bytes and out->cancelled. The caller has checked the source is a file.
static dd_status sys_files_copy_known(dd_string from, dd_string to, const sys_transfer_options* options,
                                      dd_arena* scratch, sys_transfer_result* out, dd_error* error)
{
	const bool staged = !options->fail_if_exists;
	const dd_arena_mark mark = dd_arena_save(scratch);
	sys_file_info info;
	dd_string target = {NULL, 0};
	bool created = false;
	bool cancelled = false;
	uint64_t copied = 0;
	dd_error ignored;
	dd_status status;
	memset(&info, 0, sizeof info);
	status = sys_files_copy_open(from, to, staged, options, scratch, &info, &target, &created, &copied, &cancelled,
	                             error);
	out->bytes = copied;
	out->cancelled = cancelled;
	if (status != DD_OK || cancelled)
	{
		// Only what this copy created is removed: its stage, or the destination it made exclusively. A destination that
		// was already there is never touched.
		if (created)
		{
			(void)sys_path_delete(target, &ignored);
		}
		dd_arena_restore(scratch, mark);
		return status;
	}
	// The copy keeps the source's modification time and attributes, where the system lets it; where it does not, the
	// copy is still whole, so a refusal is not the copy's failure. Read-only is applied after the staged rename so a
	// failed stage can still be deleted on Windows.
	(void)sys_path_set_times(target, SYS_TIME_UNSET, info.modified, SYS_TIME_UNSET, &ignored);
	if (staged)
	{
		(void)sys_path_set_attributes(target, info.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY, &ignored);
		status = sys_path_replace(target, to, error);
		if (status != DD_OK)
		{
			(void)sys_path_delete(target, &ignored);
		}
		else if ((info.attributes & SYS_ATTR_READ_ONLY) != 0)
		{
			(void)sys_path_set_attributes(to, info.attributes, &ignored);
		}
	}
	else
	{
		(void)sys_path_set_attributes(target, info.attributes, &ignored);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// Whether two states name one file: both carry an identity, and it is the same.
static bool sys_files_same(const sys_path_state* a, const sys_path_state* b)
{
	return (a->flags & SYS_STATE_IDENTITY) != 0 && (b->flags & SYS_STATE_IDENTITY) != 0 && a->volume == b->volume &&
	       a->index == b->index;
}

// Checks a copy's source and destination before it begins: the source a file that is there, and a destination that is
// not a folder and, when the caller forbids replacement, not there at all.
static dd_status sys_files_plan(dd_string from, dd_string to, bool fail_if_exists, sys_path_state* source,
                                sys_path_state* target, dd_error* error)
{
	dd_status status = sys_path_state_get(from, source, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (source->presence != SYS_PRESENCE_FOUND)
	{
		return dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The file to copy is not there."));
	}
	if ((source->flags & SYS_STATE_DIRECTORY) != 0)
	{
		return dd_fail(error, DD_IS_DIRECTORY, dd_string_cstr("The item to copy is a folder."));
	}
	status = sys_path_state_get(to, target, error);
	if (status != DD_OK || target->presence != SYS_PRESENCE_FOUND)
	{
		return status;
	}
	if ((target->flags & SYS_STATE_DIRECTORY) != 0)
	{
		return dd_fail(error, DD_IS_DIRECTORY, dd_string_cstr("A folder is in the way of the destination."));
	}
	if (fail_if_exists)
	{
		return dd_fail(error, DD_EXISTS, dd_string_cstr("The destination exists."));
	}
	if ((target->flags & SYS_STATE_READ_ONLY) != 0)
	{
		return dd_fail(error, DD_ACCESS_DENIED, dd_string_cstr("The destination is read-only."));
	}
	return DD_OK;
}

// Makes the folders above a destination, as the caller asked. A destination with no folder above it needs none.
static dd_status sys_files_make_parents(dd_string to, dd_error* error)
{
	const dd_string parent = sys_path_folder(to);
	return parent.len == 0 ? DD_OK : sys_dir_create_chain(parent, error);
}

dd_status sys_copy_file(dd_string from, dd_string to, const sys_transfer_options* options, dd_arena* scratch,
                        sys_transfer_result* out, dd_error* error)
{
	const sys_transfer_options* o = options != NULL ? options : &sys_transfer_defaults;
	sys_path_state source;
	sys_path_state target;
	dd_status status;
	memset(&source, 0, sizeof source);
	memset(&target, 0, sizeof target);
	out->bytes = 0;
	out->cancelled = false;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	status = sys_files_check_path(from, error);
	if (status == DD_OK)
	{
		status = sys_files_check_path(to, error);
	}
	if (status == DD_OK)
	{
		status = sys_files_plan(from, to, o->fail_if_exists, &source, &target, error);
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (target.presence == SYS_PRESENCE_FOUND && sys_files_same(&source, &target))
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("A file is not copied onto itself."));
	}
	if (o->create_folders)
	{
		status = sys_files_make_parents(to, error);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return sys_files_copy_known(from, to, o, scratch, out, error);
}

dd_status sys_move_item(dd_string from, dd_string to, const sys_transfer_options* options, dd_arena* scratch,
                        sys_transfer_result* out, dd_error* error)
{
	const sys_transfer_options* o = options != NULL ? options : &sys_transfer_defaults;
	sys_path_state source;
	sys_path_state target;
	dd_status status;
	bool there;
	memset(&source, 0, sizeof source);
	memset(&target, 0, sizeof target);
	out->bytes = 0;
	out->cancelled = false;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	status = sys_files_check_path(from, error);
	if (status == DD_OK)
	{
		status = sys_files_check_path(to, error);
	}
	if (status == DD_OK)
	{
		status = sys_path_state_get(from, &source, error);
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (source.presence != SYS_PRESENCE_FOUND)
	{
		return dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The item to move is not there."));
	}
	status = sys_path_state_get(to, &target, error);
	if (status != DD_OK)
	{
		return status;
	}
	there = target.presence == SYS_PRESENCE_FOUND && !sys_files_same(&source, &target);
	if (there && o->fail_if_exists)
	{
		return dd_fail(error, DD_EXISTS, dd_string_cstr("The destination exists."));
	}
	if (there && (target.flags & SYS_STATE_DIRECTORY) != 0)
	{
		return dd_fail(error, DD_IS_DIRECTORY, dd_string_cstr("A folder is in the way of the destination."));
	}
	if (o->create_folders)
	{
		status = sys_files_make_parents(to, error);
		if (status != DD_OK)
		{
			return status;
		}
	}
	if ((source.flags & SYS_STATE_DIRECTORY) != 0)
	{
		// A folder moves by rename alone: across volumes the system refuses it, and so does this.
		return sys_path_rename(from, to, error);
	}
	{
		dd_error words;
		bool cross_volume = false;
		status = sys_path_move_native(from, to, there, &cross_volume, &words);
		// Only a refusal across volumes becomes a copy: any other failure - a share's transient error among them - is
		// the caller's, and leaves the file where it was.
		if (status == DD_OK || !cross_volume || o->rename_only)
		{
			if (status != DD_OK && error != NULL)
			{
				*error = words;
			}
			return status;
		}
	}
	// Across volumes the rename cannot go: the file is copied, and its source goes only once the copy is complete.
	status = sys_files_copy_known(from, to, o, scratch, out, error);
	if (status != DD_OK || out->cancelled)
	{
		return status;
	}
	return sys_path_delete(from, error);
}

// Removes a file, or a link (a link to a folder goes as a folder). A read-only entry the system refuses to remove has its
// read-only flag cleared first, as the shell's delete does without asking.
static dd_status sys_files_remove_entry(dd_string path, dd_error* error)
{
	dd_error words;
	sys_file_info info;
	dd_status status = sys_path_delete(path, &words);
	if (status == DD_IS_DIRECTORY)
	{
		return sys_dir_remove(path, error);
	}
	if (status == DD_ACCESS_DENIED && sys_path_info(path, &info, &words) == DD_OK)
	{
		(void)sys_path_set_attributes(path, info.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY, &words);
		status = sys_path_delete(path, &words);
	}
	if (status != DD_OK && error != NULL)
	{
		*error = words;
	}
	return status;
}

// Removes an empty folder, with the same read-only retry.
static dd_status sys_files_remove_folder(dd_string path, dd_error* error)
{
	dd_error words;
	sys_file_info info;
	dd_status status = sys_dir_remove(path, &words);
	if (status == DD_ACCESS_DENIED && sys_path_info(path, &info, &words) == DD_OK)
	{
		(void)sys_path_set_attributes(path, info.attributes & ~(uint32_t)SYS_ATTR_READ_ONLY, &words);
		status = sys_dir_remove(path, &words);
	}
	if (status != DD_OK && error != NULL)
	{
		*error = words;
	}
	return status;
}

// One folder of a tree being removed: its listing, open while its entries go, and its path. The levels are a stack in
// scratch, each made above the one it was found in, so each goes back to the scratch whole when its folder is gone.
typedef struct sys_tree_level
{
	sys_dir_iter it;
	dd_string path;
	dd_arena_mark mark; // the scratch as it was before the level was made
	struct sys_tree_level* up;
} sys_tree_level;

// Makes a level for the folder at path, joined from parent and name (or path itself when parent is empty), and opens its
// listing. Null, with the scratch as it was, when it cannot.
static sys_tree_level* sys_tree_push(dd_arena* scratch, sys_tree_level* up, dd_string parent, dd_string name,
                                     dd_status* status, dd_error* error)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	sys_tree_level* level = (sys_tree_level*)dd_arena_alloc(scratch, sizeof *level, _Alignof(sys_tree_level));
	dd_string path = parent.len == 0 ? dd_arena_string(scratch, name) : sys_files_join(scratch, parent, name);
	if (level == NULL || path.p == NULL)
	{
		*status = sys_files_no_memory(error);
		dd_arena_restore(scratch, mark);
		return NULL;
	}
	level->path = path;
	level->mark = mark;
	level->up = up;
	*status = sys_dir_open(path, &level->it, error);
	if (*status != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return NULL;
	}
	return level;
}

// Closes a level's listing and gives its memory back; the level above it, or null.
static sys_tree_level* sys_tree_pop(dd_arena* scratch, sys_tree_level* level)
{
	sys_tree_level* up = level->up;
	const dd_arena_mark mark = level->mark;
	sys_dir_close(&level->it);
	dd_arena_restore(scratch, mark);
	return up;
}

// Removes a folder and everything in it, depth first: each entry as it is listed, a folder once its own entries are gone.
// A cancel leaves the tree partly removed.
static dd_status sys_files_remove_tree(dd_string root, const sys_cancel* cancel, dd_arena* scratch,
                                       sys_transfer_result* out, dd_error* error)
{
	dd_status status = DD_OK;
	sys_tree_level* top = sys_tree_push(scratch, NULL, dd_string_make(NULL, 0), root, &status, error);
	while (top != NULL && status == DD_OK)
	{
		uint8_t name_bytes[SYS_TREE_NAME_STORAGE];
		sys_dir_entry entry;
		bool found = false;
		if (sys_cancel_requested(cancel))
		{
			out->cancelled = true;
			break;
		}
		status = sys_dir_next_one(&top->it, dd_slice_of(name_bytes, sizeof name_bytes), &entry, &found, error);
		if (status != DD_OK)
		{
			break;
		}
		if (!found)
		{
			// The folder is empty now: its listing is closed first, so the folder can go, and then its level.
			sys_dir_close(&top->it);
			status = sys_files_remove_folder(top->path, error);
			top = sys_tree_pop(scratch, top);
			continue;
		}
		if (entry.info.kind == SYS_KIND_DIRECTORY)
		{
			sys_tree_level* child = sys_tree_push(scratch, top, top->path, entry.name, &status, error);
			if (child != NULL)
			{
				top = child;
			}
			continue;
		}
		{
			const dd_arena_mark mark = dd_arena_save(scratch);
			const dd_string child = sys_files_join(scratch, top->path, entry.name);
			status = child.p != NULL ? sys_files_remove_entry(child, error) : sys_files_no_memory(error);
			dd_arena_restore(scratch, mark);
		}
	}
	while (top != NULL)
	{
		top = sys_tree_pop(scratch, top);
	}
	return status;
}

// Deletes one item: a folder with its contents, a file or a link. The Trash takes it where the mode says so.
static dd_status sys_files_delete_one(dd_string path, sys_delete_mode mode, const sys_cancel* cancel, dd_arena* scratch,
                                      sys_transfer_result* out, dd_error* error)
{
	const dd_view_string one = {&path, 1};
	sys_path_state state;
	dd_status status;
	memset(&state, 0, sizeof state);
	switch (mode)
	{
	case SYS_DELETE_TRASH: return sys_trash_move(one, scratch, error);
	case SYS_DELETE_TRASH_OR_PERMANENT:
		if (sys_trash_can(one, scratch))
		{
			return sys_trash_move(one, scratch, error);
		}
		break;
	case SYS_DELETE_PERMANENT: break;
	}
	status = sys_path_state_get(path, &state, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (state.presence != SYS_PRESENCE_FOUND)
	{
		return dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The item to delete is not there."));
	}
	if ((state.flags & SYS_STATE_DIRECTORY) != 0 && (state.flags & SYS_STATE_LINK) == 0)
	{
		return sys_files_remove_tree(path, cancel, scratch, out, error);
	}
	return sys_files_remove_entry(path, error);
}

dd_status sys_delete_items(dd_view_string paths, sys_delete_mode mode, const sys_cancel* cancel, dd_arena* scratch,
                           sys_transfer_result* out, dd_error* error)
{
	dd_status status = DD_OK;
	out->bytes = 0;
	out->cancelled = false;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	for (size_t i = 0; status == DD_OK && i < paths.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(scratch);
		if (sys_cancel_requested(cancel))
		{
			out->cancelled = true;
			break;
		}
		status = sys_files_check_path(paths.p[i], error);
		if (status == DD_OK)
		{
			status = sys_files_delete_one(paths.p[i], mode, cancel, scratch, out, error);
		}
		dd_arena_restore(scratch, mark);
		if (out->cancelled)
		{
			break;
		}
	}
	return status;
}

// Whether a link names a folder that opens as one. A link is not a folder in a listing, so its state says so; a prefix that
// is a link to a folder is still the folder it names, as mkdir -p takes it (macOS's /var is such a link).
static bool sys_files_link_names_folder(dd_string path)
{
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(path, &it, NULL) != DD_OK)
	{
		return false;
	}
	sys_dir_close(&it);
	return true;
}

dd_status sys_dir_create_chain(dd_string path, dd_error* error)
{
	dd_status status = sys_files_check_path(path, error);
	// A prefix that ends at a separator or at a drive's colon is a root or a drive, which is never made, nor is a server
	// or its share; a prefix that follows a separator is not a new folder either. Every other prefix is made in turn, the
	// whole path last. A path that is only a share is asked for, so one that is not there still fails.
	const size_t root = sys_path_share_root(path);
	for (size_t i = root != 0 && root == path.len ? root : root + 1; status == DD_OK && i <= path.len; ++i)
	{
		const bool at_end = i == path.len;
		dd_error words;
		sys_path_state state;
		dd_string prefix;
		dd_status made;
		if (!at_end && !sys_files_is_separator(path.p[i]))
		{
			continue;
		}
		if (sys_files_is_separator(path.p[i - 1]) || path.p[i - 1] == ':')
		{
			continue;
		}
		prefix = ld_string_make(path.p, i);
		made = sys_dir_create(prefix, &words);
		if (made == DD_OK)
		{
			continue;
		}
		if (made != DD_EXISTS)
		{
			if (error != NULL)
			{
				*error = words;
			}
			status = made;
			break;
		}
		memset(&state, 0, sizeof state);
		status = sys_path_state_get(prefix, &state, error);
		if (status != DD_OK)
		{
			break;
		}
		if (state.presence != SYS_PRESENCE_FOUND ||
		    ((state.flags & SYS_STATE_DIRECTORY) == 0 &&
		     ((state.flags & SYS_STATE_LINK) == 0 || !sys_files_link_names_folder(prefix))))
		{
			status = dd_fail(error, DD_NOT_DIRECTORY, dd_string_cstr("A file is in the way of the folder."));
		}
	}
	return status;
}
