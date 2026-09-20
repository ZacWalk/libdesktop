// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: helpers for the programs a process starts (program.h): finding a program on the search path, quoting an
// argument for the Windows command line, the environment with overrides applied, and splitting output into lines. What
// the system's search path and environment are like is the backends' (sys_program_system_rules).

#include "app_internal.h"

enum
{
	SYS_PROGRAM_PATH_MAX = 4096
};

static bool has_separator(dd_string name)
{
	for (size_t i = 0; i < name.len; ++i)
	{
		if (name.p[i] == '/' || name.p[i] == '\\')
		{
			return true;
		}
	}
	return false;
}

static bool has_extension(dd_string name)
{
	for (size_t i = name.len; i-- > 0;)
	{
		if (name.p[i] == '.')
		{
			return true;
		}
		if (name.p[i] == '/' || name.p[i] == '\\')
		{
			return false;
		}
	}
	return false;
}

// Whether path names a regular executable file (following symlinks), as a candidate for a program.
static bool is_program_file(dd_string path)
{
	return sys_program_is_file(path);
}

// The candidate folder/name, and folder/name.exe where the system tries that, written into storage when it is a file:
// DD_NOT_FOUND when neither is, DD_TOO_SMALL when storage cannot hold the one that is.
static dd_status find_in_folder(dd_string folder, dd_string name, const sys_program_rules* rules, dd_slice_u8 storage,
                                dd_string* path)
{
	uint8_t candidate[SYS_PROGRAM_PATH_MAX + 8];
	size_t n = folder.len;
	if (folder.len == 0 || folder.len + 1 + name.len + 8 >= sizeof candidate)
	{
		return DD_NOT_FOUND;
	}
	memcpy(candidate, folder.p, folder.len);
	if (candidate[n - 1] != rules->slash && candidate[n - 1] != '/')
	{
		candidate[n++] = rules->slash;
	}
	memcpy(candidate + n, name.p, name.len);
	n += name.len;
	if (is_program_file(dd_string_make(candidate, n)))
	{
		return sys_put_text(storage, dd_string_make(candidate, n), path);
	}
	if (rules->try_exe && !has_extension(name))
	{
		memcpy(candidate + n, ".exe", 4);
		if (is_program_file(dd_string_make(candidate, n + 4)))
		{
			return sys_put_text(storage, dd_string_make(candidate, n + 4), path);
		}
	}
	return DD_NOT_FOUND;
}

dd_status sys_find_executable(dd_string name, dd_arena* scratch, dd_slice_u8 storage, dd_string* path)
{
	const sys_program_rules* rules = sys_program_system_rules();
	dd_string value = {NULL, 0};
	dd_slice_u8 buffer;
	dd_arena_mark mark;
	dd_status result = DD_NOT_FOUND;
	size_t needed = 0;
	size_t start = 0;
	if (name.len == 0 || name.len > 1024)
	{
		return DD_NOT_FOUND;
	}
	// A name with a folder in it is the path itself, which is taken as it is.
	if (has_separator(name))
	{
		if (!is_program_file(name))
		{
			return DD_NOT_FOUND;
		}
		return sys_put_text(storage, name, path);
	}
	// The search path has no fixed bound, so it is read whole into scratch, which is given back before the call returns.
	result = sys_env_get(dd_string_cstr("PATH"), dd_slice_u8_make(NULL, 0), &value, &needed, NULL);
	if ((result != DD_OK && result != DD_TOO_SMALL) || needed <= 1)
	{
		return DD_NOT_FOUND;
	}
	result = DD_NOT_FOUND;
	mark = dd_arena_save(scratch);
	buffer = dd_arena_bytes(scratch, needed);
	if (buffer.p == NULL)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}
	if (sys_env_get(dd_string_cstr("PATH"), buffer, &value, NULL, NULL) == DD_OK)
	{
		for (size_t i = 0; i <= value.len; ++i)
		{
			if (i != value.len && value.p[i] != rules->list_separator)
			{
				continue;
			}
			result = find_in_folder(dd_string_make(value.p + start, i - start), name, rules, storage, path);
			if (result != DD_NOT_FOUND)
			{
				break;
			}
			start = i + 1;
		}
	}
	dd_arena_restore(scratch, mark);
	return result;
}

dd_status sys_quote_command_arg(dd_string arg, dd_arena* arena, dd_string* quoted)
{
	bool needs = arg.len == 0;
	size_t bytes;
	size_t backslashes = 0;
	size_t n = 0;
	uint8_t* out;
	for (size_t i = 0; i < arg.len && !needs; ++i)
	{
		needs = arg.p[i] == ' ' || arg.p[i] == '\t' || arg.p[i] == '"';
	}

	// Each backslash run before a quote is doubled, and a run at the end of a quoted argument too.
	bytes = needs ? 2 : 0;
	for (size_t i = 0; i < arg.len; ++i)
	{
		if (arg.p[i] == '\\')
		{
			++backslashes;
			++bytes;
			continue;
		}
		bytes += arg.p[i] == '"' ? backslashes + 2 : 1;
		backslashes = 0;
	}
	if (needs)
	{
		bytes += backslashes;
	}

	out = (uint8_t*)dd_arena_alloc_uninit(arena, bytes != 0 ? bytes : 1, 1);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (needs)
	{
		out[n++] = '"';
	}
	backslashes = 0;
	for (size_t i = 0; i < arg.len; ++i)
	{
		const uint8_t c = arg.p[i];
		if (c == '\\')
		{
			++backslashes;
			out[n++] = c;
			continue;
		}
		if (c == '"')
		{
			for (size_t k = 0; k < backslashes; ++k)
			{
				out[n++] = '\\';
			}
			out[n++] = '\\';
		}
		out[n++] = c;
		backslashes = 0;
	}
	if (needs)
	{
		for (size_t k = 0; k < backslashes; ++k)
		{
			out[n++] = '\\';
		}
		out[n++] = '"';
	}
	*quoted = dd_string_make(out, n);
	return DD_OK;
}

dd_status sys_split_command_args(dd_string tail, dd_arena* arena, dd_view_string* args)
{
	// No argument is shorter than a character and its separator, and none is longer than the tail.
	const size_t most = tail.len / 2 + 1;
	dd_string* list = (dd_string*)dd_arena_array(arena, most, sizeof(dd_string), _Alignof(dd_string));
	uint8_t* text = (uint8_t*)dd_arena_alloc_uninit(arena, tail.len != 0 ? tail.len : 1, 1);
	size_t count = 0;
	size_t n = 0;
	size_t i = 0;
	if (list == NULL || text == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (;;)
	{
		while (i < tail.len && (tail.p[i] == ' ' || tail.p[i] == '\t'))
		{
			++i;
		}
		if (i == tail.len)
		{
			break;
		}
		const size_t start = n;
		bool quoted = false;
		while (i < tail.len && (quoted || (tail.p[i] != ' ' && tail.p[i] != '\t')))
		{
			const uint8_t c = tail.p[i];
			if (c == '\\')
			{
				size_t run = 0;
				while (i < tail.len && tail.p[i] == '\\')
				{
					++run;
					++i;
				}
				const bool before_quote = i < tail.len && tail.p[i] == '"';
				for (size_t k = 0; k < (before_quote ? run / 2 : run); ++k)
				{
					text[n++] = '\\';
				}
				if (before_quote && run % 2 == 1)
				{
					text[n++] = '"';
					++i;
				}
			}
			else if (c == '"')
			{
				if (quoted && i + 1 < tail.len && tail.p[i + 1] == '"')
				{
					text[n++] = '"';
					i += 2;
				}
				else
				{
					quoted = !quoted;
					++i;
				}
			}
			else
			{
				text[n++] = c;
				++i;
			}
		}
		list[count++] = dd_string_make(text + start, n - start);
	}
	*args = (dd_view_string){list, count};
	return DD_OK;
}

bool sys_has_shell_metacharacter(dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		switch (text.p[i])
		{
		case ';':
		case '&':
		case '|':
		case '<':
		case '>':
		case '(':
		case ')':
		case '$':
		case '`':
		case '\\':
		case '"':
		case '\'':
		case '\n':
		case '\r': return true;
		default: break;
		}
	}
	return false;
}

// The name of a NAME=VALUE entry, up to its first equals sign.
static dd_string entry_name(dd_string entry)
{
	size_t i = 0;
	while (i < entry.len && entry.p[i] != '=')
	{
		++i;
	}
	return dd_string_make(entry.p, i);
}

static uint8_t fold(uint8_t c)
{
	return c >= 'a' && c <= 'z' ? (uint8_t)(c - 'a' + 'A') : c;
}

static bool same_name(dd_string a, dd_string b, bool fold_names)
{
	if (!fold_names)
	{
		return dd_string_eq(a, b);
	}
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (fold(a.p[i]) != fold(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

// "name=value", a copy in arena.
static dd_status join_entry(dd_arena* arena, dd_string name, dd_string value, dd_string* out)
{
	size_t size;
	uint8_t* entry;
	if (!dd_add_size(name.len, 1, &size) || !dd_add_size(size, value.len, &size))
	{
		return DD_TOO_LARGE;
	}
	entry = (uint8_t*)dd_arena_alloc_uninit(arena, size, 1);
	if (entry == NULL)
	{
		return DD_NO_MEMORY;
	}
	memcpy(entry, name.p, name.len);
	entry[name.len] = '=';
	if (value.len != 0)
	{
		memcpy(entry + name.len + 1, value.p, value.len);
	}
	*out = dd_string_make(entry, size);
	return DD_OK;
}

// Whether a later override names the same variable, so that this one gives way to it.
static bool overridden_later(dd_view_string overrides, size_t k, bool fold_names)
{
	for (size_t later = k + 1; later < overrides.len; ++later)
	{
		if (same_name(entry_name(overrides.p[later]), entry_name(overrides.p[k]), fold_names))
		{
			return true;
		}
	}
	return false;
}

dd_status sys_environment_with(dd_view_string overrides, dd_arena* arena, dd_view_string* environment)
{
	const bool fold_names = sys_program_system_rules()->fold_names;
	const dd_arena_mark mark = dd_arena_save(arena);
	sys_draft_vars vars = {NULL, 0};
	dd_string* out = NULL;
	size_t total = 0;
	size_t count = 0;
	dd_status result = DD_OK;

	// An override is NAME=VALUE with a name: one without its equals sign, or without a name, would reach the child as
	// an entry that names no variable.
	for (size_t k = 0; k < overrides.len; ++k)
	{
		const size_t name_len = entry_name(overrides.p[k]).len;
		if (name_len == 0 || name_len == overrides.p[k].len)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	result = sys_os_environment(arena, &vars, NULL);
	if (result == DD_OK && !dd_add_size(vars.len, overrides.len, &total))
	{
		result = DD_TOO_LARGE;
	}
	if (result == DD_OK)
	{
		out = (dd_string*)dd_arena_array(arena, total != 0 ? total : 1, sizeof(dd_string), 8);
		result = out != NULL ? DD_OK : DD_NO_MEMORY;
	}

	// Each inherited variable is kept, or replaced by the last override of its name; of the overrides that replace
	// none, the last of each name is added.
	for (size_t i = 0; result == DD_OK && i < vars.len; ++i)
	{
		size_t k = overrides.len;
		while (k > 0 && !same_name(entry_name(overrides.p[k - 1]), vars.p[i].name, fold_names))
		{
			--k;
		}
		if (k > 0)
		{
			out[count] = dd_arena_string(arena, overrides.p[k - 1]);
			result = out[count].p != NULL ? DD_OK : DD_NO_MEMORY;
		}
		else
		{
			result = join_entry(arena, vars.p[i].name, vars.p[i].value, &out[count]);
		}
		++count;
	}
	for (size_t k = 0; result == DD_OK && k < overrides.len; ++k)
	{
		bool inherited = false;
		for (size_t i = 0; i < vars.len && !inherited; ++i)
		{
			inherited = same_name(entry_name(overrides.p[k]), vars.p[i].name, fold_names);
		}
		if (!inherited && !overridden_later(overrides, k, fold_names))
		{
			out[count] = dd_arena_string(arena, overrides.p[k]);
			result = out[count].p != NULL ? DD_OK : DD_NO_MEMORY;
			++count;
		}
	}
	if (result != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return result;
	}
	environment->p = out;
	environment->len = count;
	return DD_OK;
}

void sys_line_splitter_init(sys_line_splitter* splitter, dd_slice_u8 storage)
{
	memset(splitter, 0, sizeof *splitter);
	splitter->storage = storage;
}

void sys_line_feed(sys_line_splitter* splitter, dd_view_u8 chunk, sys_line_fn fn, void* ctx)
{
	for (size_t i = 0; i < chunk.len; ++i)
	{
		const uint8_t c = chunk.p[i];
		if (splitter->held_cr)
		{
			// A carriage return that filled the storage ends the line only when a line feed follows it.
			splitter->held_cr = false;
			if (c != '\n')
			{
				splitter->discarding = true;
				++splitter->discarded;
				splitter->len = 0;
			}
		}
		if (c == '\n')
		{
			if (splitter->discarding)
			{
				splitter->discarding = false;
			}
			else
			{
				size_t n = splitter->len;
				if (n != 0 && splitter->storage.p[n - 1] == '\r')
				{
					--n;
				}
				fn(ctx, dd_view_u8_make(splitter->storage.p, n));
			}
			splitter->len = 0;
			continue;
		}
		if (splitter->discarding)
		{
			continue;
		}
		if (splitter->len == splitter->storage.len)
		{
			// A carriage return may be the line's own end, which the byte after it decides.
			if (c == '\r')
			{
				splitter->held_cr = true;
				continue;
			}
			// A line longer than the storage is skipped to its end, and counted.
			splitter->discarding = true;
			++splitter->discarded;
			splitter->len = 0;
			continue;
		}
		splitter->storage.p[splitter->len++] = c;
	}
}

void sys_line_flush(sys_line_splitter* splitter, sys_line_fn fn, void* ctx)
{
	if (!splitter->discarding && (splitter->len != 0 || splitter->held_cr))
	{
		size_t n = splitter->len;
		if (n != 0 && splitter->storage.p[n - 1] == '\r')
		{
			--n;
		}
		fn(ctx, dd_view_u8_make(splitter->storage.p, n));
	}
	splitter->len = 0;
	splitter->discarding = false;
	splitter->held_cr = false;
}
