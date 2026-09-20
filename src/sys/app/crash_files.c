// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: installing the crash reporter and keeping its folder (crash.h): the report's header, the listing of the reports
// an earlier run left, their removal, and the housekeeping. A report is named <stem>-crash-<date>-<time>-<process>.txt, so
// its name sorts oldest first; an unfinished one carries .part after that, and its minidump .dmp, beside it.

#include "app_internal.h"
#include "crash_internal.h"

enum
{
	SYS_CRASH_KEEP_REPORTS = 16,
	SYS_CRASH_KEEP_DUMPS = 4,
	SYS_CRASH_STALE_SECONDS = 60,
	SYS_CRASH_NAME_MAX = 512,
	SYS_CRASH_HEADER_TEXT_MAX = 1024,
	SYS_CRASH_PATH_TEXT_MAX = SYS_CRASH_NAME_MAX + 4096
};

// 100-nanosecond intervals from 1601 to 1970.
static const int64_t SYS_CRASH_UNIX_EPOCH_TICKS = INT64_C(116444736000000000);

static bool ends_with(dd_string text, const char* suffix)
{
	const size_t n = strlen(suffix);
	return text.len >= n && memcmp(text.p + text.len - n, suffix, n) == 0;
}

// Whether name is a crash file of the application: <stem>-crash-<anything>.
static bool is_crash_name(dd_string name, dd_string stem)
{
	return name.len >= stem.len + 7 && memcmp(name.p, stem.p, stem.len) == 0 &&
	       memcmp(name.p + stem.len, "-crash-", 7) == 0;
}

// Whether name is one of the application's reports, which a run left whole.
static bool is_report_name(dd_string name, dd_string stem)
{
	return is_crash_name(name, stem) && ends_with(name, ".txt");
}

static int compare_names(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int c = n != 0 ? memcmp(a.p, b.p, n) : 0;
	if (c != 0)
	{
		return c;
	}
	return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

// The path of name in folder, written into storage. False when truncated.
static bool path_in(dd_string folder, dd_string name, dd_slice_u8 storage, dd_string* out)
{
	ld_string_buf path = ld_string_buf_make(storage);
	ld_string_buf_add(&path, folder);
	if (folder.len != 0)
	{
		ld_string_buf_add(&path, dd_string_cstr("/"));
	}
	ld_string_buf_add(&path, name);
	if (path.truncated)
	{
		*out = dd_string_make(NULL, 0);
		return false;
	}
	*out = ld_string_buf_text(&path);
	return true;
}

// The name with its last n bytes replaced by suffix, in storage. False when truncated.
static bool renamed(dd_string name, size_t n, const char* suffix, dd_slice_u8 storage, dd_string* out)
{
	ld_string_buf b = ld_string_buf_make(storage);
	ld_string_buf_add(&b, ld_string_make(name.p, name.len - n));
	ld_string_buf_add(&b, dd_string_cstr(suffix));
	if (b.truncated)
	{
		*out = dd_string_make(NULL, 0);
		return false;
	}
	*out = ld_string_buf_text(&b);
	return true;
}

// Every crash file of the application in folder, sorted by name, into arena.
static dd_status list_crash_names(dd_string folder, dd_string stem, dd_arena* arena, dd_string** names, size_t* count)
{
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	*names = NULL;
	*count = 0;
	const dd_status open = sys_dir_open(folder, &it, NULL);
	if (open == DD_NOT_FOUND)
	{
		return DD_OK; // a folder that is not there yet has no reports
	}
	if (open != DD_OK)
	{
		return open;
	}

	// Names are read into the arena as they come, so none is taken twice.
	size_t capacity = 64;
	dd_string* list = dd_arena_array(arena, capacity, sizeof(dd_string), 8);
	if (list == NULL)
	{
		sys_dir_close(&it);
		return DD_NO_MEMORY;
	}
	uint8_t name_buffer[SYS_CRASH_NAME_MAX];
	dd_status status = DD_OK;
	for (;;)
	{
		sys_dir_entry entry;
		bool found = false;
		status = sys_dir_next_one(&it, dd_slice_of(name_buffer, sizeof name_buffer), &entry, &found, NULL);
		if (status != DD_OK || !found)
		{
			break;
		}
		if (entry.info.kind != SYS_KIND_FILE)
		{
			continue;
		}
		const dd_string name = {entry.name.p, entry.name.len};
		if (!is_crash_name(name, stem))
		{
			continue;
		}

		if (*count == capacity)
		{
			dd_string* grown = dd_arena_array(arena, capacity * 2, sizeof(dd_string), 8);
			if (grown == NULL)
			{
				status = DD_NO_MEMORY;
				break;
			}
			memcpy(grown, list, *count * sizeof(dd_string));
			list = grown;
			capacity *= 2;
		}
		uint8_t* copy = dd_arena_alloc_uninit(arena, name.len != 0 ? name.len : 1, 1);
		if (copy == NULL)
		{
			status = DD_NO_MEMORY;
			break;
		}
		memcpy(copy, name.p, name.len);
		list[(*count)++] = (dd_string){copy, name.len};
	}
	sys_dir_close(&it);
	if (status != DD_OK)
	{
		return status;
	}

	for (size_t i = 1; i < *count; ++i)
	{
		const dd_string value = list[i];
		size_t j = i;
		while (j > 0 && compare_names(list[j - 1], value) > 0)
		{
			list[j] = list[j - 1];
			--j;
		}
		list[j] = value;
	}
	*names = list;
	return DD_OK;
}

dd_status sys_crash_pending(dd_string folder, dd_string stem, dd_arena* arena, dd_view_string* names)
{
	dd_string* all = NULL;
	size_t count = 0;
	dd_status status = list_crash_names(folder, stem, arena, &all, &count);
	if (status != DD_OK)
	{
		return status;
	}

	// The reports, in the order their names give; the list is copied into its own array so the names stay sorted.
	size_t reports = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (is_report_name(all[i], stem))
		{
			++reports;
		}
	}
	dd_string* out = dd_arena_array(arena, reports != 0 ? reports : 1, sizeof(dd_string), 8);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t n = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (is_report_name(all[i], stem))
		{
			out[n++] = all[i];
		}
	}
	*names = (dd_view_string){out, n};
	return DD_OK;
}

dd_status sys_crash_build_header(const sys_crash_config* config, const dd_slice_u8 header, size_t* length)
{
	ld_string_buf b = ld_string_buf_make(header);
	ld_string_buf_add(&b, dd_string_cstr("application: "));
	ld_string_buf_add(&b, config->app.name);
	ld_string_buf_add(&b, dd_string_cstr("\nexecutable: "));
	ld_string_buf_add(&b, config->executable);
	ld_string_buf_add(&b, dd_string_cstr("\n"));
	sys_crash_platform_header(config->build_id, &b);
	ld_string_buf_add(&b, dd_string_cstr("started: "));
	const int64_t unix_seconds = (sys_utc_now() - SYS_CRASH_UNIX_EPOCH_TICKS) / INT64_C(10000000);
	if (unix_seconds < 0)
	{
		ld_string_buf_add(&b, dd_string_cstr("0"));
	}
	else
	{
		ld_string_buf_add_u64(&b, (uint64_t)unix_seconds);
	}
	ld_string_buf_add(&b, dd_string_cstr("\n"));
	if (b.truncated)
	{
		return DD_TOO_SMALL;
	}
	*length = b.len;
	return DD_OK;
}

dd_status sys_crash_install(const sys_crash_config* config, dd_arena* scratch, dd_error* error)
{
	if (config == NULL || scratch == NULL || config->app.stem.len == 0 || config->folder.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (sys_crash_installed())
	{
		return DD_OK; // one reporter at a time: a second one does nothing
	}

	// A reporter that writes nothing needs no folder it can write.
	dd_status status = DD_OK;
	if (!config->notify_only)
	{
		status = sys_app_make_folders(config->folder, error);
		if (status != DD_OK)
		{
			return status;
		}
		if (!sys_app_folder_writable(config->folder))
		{
			(void)dd_fail(error, DD_ACCESS_DENIED, dd_string_cstr("the crash report folder cannot be written"));
			return DD_ACCESS_DENIED;
		}
	}

	uint8_t header[SYS_CRASH_HEADER_TEXT_MAX];
	size_t header_len = 0;
	status = sys_crash_build_header(config, dd_slice_u8_make(header, sizeof header), &header_len);
	if (status != DD_OK)
	{
		return status;
	}

	sys_crash_state_set(dd_string_make(header, header_len), config->folder, config->app.stem, config->notify,
	                    config->notify_ctx, !config->notify_only);
	status = sys_crash_platform_install(error);
	if (status != DD_OK)
	{
		return status;
	}

	if (!config->notify_only)
	{
		sys_crash_tidy(config->folder, config->app.stem, scratch);
	}
	sys_crash_clear_check();
	ld_trap_set_hook(sys_crash_note_check);
	sys_crash_set_installed(true);
	sys_crash_set_reporting(!config->notify_only);
	return DD_OK;
}

void sys_crash_uninstall(void)
{
	if (!sys_crash_installed())
	{
		return;
	}
	ld_trap_set_hook(NULL);
	sys_crash_set_reporting(false);
	sys_crash_set_installed(false);
	sys_crash_platform_uninstall();
}

bool sys_crash_remove(dd_string path, dd_string stem)
{
	const dd_string name = sys_app_name_of(path);
	if (!is_report_name(name, stem))
	{
		return false;
	}

	// The minidump beside the report, which has the same name with .dmp for .txt, goes with it.
	uint8_t dump_text[SYS_CRASH_PATH_TEXT_MAX];
	uint8_t name_text[SYS_CRASH_NAME_MAX];
	const dd_string folder = sys_app_folder_of(path);
	dd_string dump_name = {NULL, 0};
	dd_string dump = {NULL, 0};
	if (renamed(name, 4, ".dmp", (dd_slice_u8){name_text, sizeof name_text}, &dump_name) &&
	    path_in(folder, dump_name, (dd_slice_u8){dump_text, sizeof dump_text}, &dump) && dump.len != 0)
	{
		(void)sys_path_delete(dump, NULL);
	}

	return sys_path_delete(path, NULL) == DD_OK;
}

// The age of a file in seconds, from its last write; -1 where it cannot be read.
static int64_t age_seconds(dd_string path)
{
	sys_file_info info;
	if (sys_path_info(path, &info, NULL) != DD_OK || info.modified == SYS_TIME_UNSET)
	{
		return -1;
	}
	const int64_t age = (sys_utc_now() - info.modified) / INT64_C(10000000);
	return age < 0 ? 0 : age;
}

// Whether a report name names a report that is still being written: its .txt.part is fresh.
static bool writing_report(dd_string folder, dd_string report_name, dd_slice_u8 path_scratch)
{
	uint8_t part_name_text[SYS_CRASH_NAME_MAX];
	dd_string part = {NULL, 0};
	dd_string path = {NULL, 0};
	if (!renamed(report_name, 4, ".txt.part", (dd_slice_u8){part_name_text, sizeof part_name_text}, &part) ||
	    !path_in(folder, part, path_scratch, &path))
	{
		return false;
	}
	const int64_t age = age_seconds(path);
	return age >= 0 && age < SYS_CRASH_STALE_SECONDS;
}

// The housekeeping of a folder: an unfinished report whose writer has been gone a minute is finished; one that is still
// fresh is left alone. An unfinished minidump that stale is removed. The newest sixteen reports are kept, the oldest beyond
// them removed with their minidumps; of the minidumps the newest four are kept, and any whose report is gone is removed.
void sys_crash_tidy(dd_string folder, dd_string stem, dd_arena* scratch)
{
	dd_string* names = NULL;
	size_t count = 0;
	uint8_t path_text[SYS_CRASH_PATH_TEXT_MAX];
	uint8_t path_text_2[SYS_CRASH_PATH_TEXT_MAX];
	uint8_t name_text[SYS_CRASH_NAME_MAX];
	if (scratch == NULL)
	{
		return;
	}
	const dd_arena_mark mark = dd_arena_save(scratch);

	if (list_crash_names(folder, stem, scratch, &names, &count) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return;
	}

	// Unfinished files first. A stale minidump is dropped; a stale report is finished, which renames it to be whole.
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string name = names[i];
		const bool report_part = ends_with(name, ".txt.part");
		if (!report_part && !ends_with(name, ".dmp.part"))
		{
			continue;
		}
		dd_string path = {NULL, 0};
		if (!path_in(folder, name, (dd_slice_u8){path_text, sizeof path_text}, &path))
		{
			continue;
		}
		const int64_t age = age_seconds(path);
		if (age < 0 || age < SYS_CRASH_STALE_SECONDS)
		{
			continue;
		}
		if (!report_part)
		{
			(void)sys_path_delete(path, NULL);
			continue;
		}
		dd_string whole = {NULL, 0};
		dd_string target = {NULL, 0};
		if (renamed(name, 5, "", (dd_slice_u8){name_text, sizeof name_text}, &whole) &&
		    path_in(folder, whole, (dd_slice_u8){path_text_2, sizeof path_text_2}, &target))
		{
			(void)sys_path_rename(path, target, NULL);
		}
	}

	// The names are listed again once the unfinished files are finished or dropped.
	dd_arena_restore(scratch, mark);
	if (list_crash_names(folder, stem, scratch, &names, &count) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return;
	}

	// The reports, oldest first: all but the newest sixteen are removed, with their minidumps.
	size_t reports = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (is_report_name(names[i], stem))
		{
			++reports;
		}
	}
	size_t excess = reports > SYS_CRASH_KEEP_REPORTS ? reports - SYS_CRASH_KEEP_REPORTS : 0;
	for (size_t i = 0; i < count && excess != 0; ++i)
	{
		if (!is_report_name(names[i], stem))
		{
			continue;
		}
		dd_string path = {NULL, 0};
		if (path_in(folder, names[i], (dd_slice_u8){path_text, sizeof path_text}, &path))
		{
			(void)sys_crash_remove(path, stem);
		}
		names[i].len = 0;
		--excess;
	}

	// The minidumps: the newest four whose reports remain are kept, and a minidump whose report is gone or is not kept is
	// removed; one whose report is still being written stays.
	for (size_t i = count; i-- > 0;)
	{
		if (!ends_with(names[i], ".dmp") || !is_crash_name(names[i], stem))
		{
			continue;
		}
		const dd_string dump_name = names[i];
		uint8_t report_name_text[SYS_CRASH_NAME_MAX];
		dd_string report_name = {NULL, 0};
		if (!renamed(dump_name, 4, ".txt", (dd_slice_u8){report_name_text, sizeof report_name_text}, &report_name))
		{
			continue;
		}

		bool report_kept = false;
		size_t newer = 0;
		for (size_t k = count; k-- > 0;)
		{
			if (!is_report_name(names[k], stem) || names[k].len == 0)
			{
				continue;
			}
			if (newer == SYS_CRASH_KEEP_DUMPS)
			{
				break;
			}
			++newer;
			if (dd_string_eq(names[k], report_name))
			{
				report_kept = true;
			}
		}
		if (report_kept || writing_report(folder, report_name, (dd_slice_u8){path_text, sizeof path_text}))
		{
			continue;
		}
		dd_string path = {NULL, 0};
		if (path_in(folder, dump_name, (dd_slice_u8){path_text, sizeof path_text}, &path))
		{
			(void)sys_path_delete(path, NULL);
		}
	}

	dd_arena_restore(scratch, mark);
}
