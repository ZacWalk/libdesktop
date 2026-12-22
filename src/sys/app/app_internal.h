// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the application services in src/sys/app share and the backends provide: file reads into an arena and
// replacements through a stage, the folders named from the application, and the seams each operating system answers
// (win/, posix/, linux/, macos/). Internal to sys.

#ifndef SYS_APP_INTERNAL_H
#define SYS_APP_INTERNAL_H

#include "../sys_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Reads the whole of the file at path into arena: DD_TOO_SMALL when it is larger than limit.
dd_status sys_app_read_file(dd_string path, size_t limit, dd_arena* arena, dd_slice_u8* bytes, dd_error* error);

// Writes data to the file at path, replacing it, through a staged file beside it that is moved into place.
dd_status sys_app_write_file_atomic(dd_string path, dd_view_u8 data, dd_error* error);

// Deletes the stages sys_app_write_file_atomic left beside path when it stopped part way: a crash, or a power cut. The
// caller makes sure no write of path is under way, as a stage being written would go too.
void sys_app_sweep_stages(dd_string path);

// The folder that holds path, without its last name, and that last name. Both separators are understood.
dd_string sys_app_folder_of(dd_string path);
dd_string sys_app_name_of(dd_string path);

// The folder the application keeps its own data in, written into storage: the seam each system answers (win/app_win.c,
// posix/app_posix.c). It does not create it.
dd_status sys_app_platform_data(const sys_app* app, dd_slice_u8 storage, dd_string* folder, dd_error* error);

// Whether the log is kept in the running program's folder when that is writable: Windows and Linux do; macOS keeps it in
// the data folder, since a bundle's folder may be read-only or translocated.
bool sys_app_log_in_running_folder(void);

// The crash reporter's hook for the log: keeps the end of what the log has written. Called holding the log's lock.
void sys_crash_keep_log(dd_string line);

// A random 32-bit number, for names that must not collide; false when the system has none.
bool sys_app_random_u32(uint32_t* value);

// Makes folder and every folder above it that is missing. A folder that exists is not an error.
dd_status sys_app_make_folders(dd_string folder, dd_error* error);

// The seams the portable code calls and each system answers: the system's converter for a code page other than those
// converted here (encoding_win.c converts; encoding_posix.c leaves the bytes as they are), and the user's locale
// (locale_win.c, locale_posix.c).
dd_status sys_transcode_code_page(dd_view_u8 bytes, uint32_t codepage, dd_arena* arena, dd_string* text);
dd_status sys_locale_platform_name(dd_slice_u8 storage, dd_string* name);
dd_status sys_locale_platform_numbers(dd_arena* arena, sys_locale_numbers* format);

// Text that is not ASCII in Unicode's composed form (sys_normalize_nfc), by the system's normalizer (encoding_win.c)
// or the Hangul composition sys_compose_hangul does (encoding_posix.c); DD_UNSUPPORTED where the system's normalizer
// refuses it, which leaves it as it is. sys_compose_hangul (encoding.c) composes Hangul syllables from their jamo.
dd_status sys_normalize_system(dd_string text, dd_arena* arena, dd_string* normalized);
dd_status sys_compose_hangul(dd_string text, dd_arena* arena, dd_string* composed);

// What the system's search path and environment are like, for program.c (app_win.c, app_posix.c): the separator between
// the folders of PATH, the separator a folder takes before a name, whether a bare name is tried with ".exe" too, and
// whether environment names compare without ASCII case.
typedef struct sys_program_rules
{
	uint8_t list_separator;
	uint8_t slash;
	bool try_exe;
	bool fold_names;
} sys_program_rules;

const sys_program_rules* sys_program_system_rules(void);

// Whether path names an executable regular file, following symbolic links (app_win.c, app_posix.c).
bool sys_program_is_file(dd_string path);

// The system a console is planned for: this one (launch_win.c, launch_posix.c).
sys_host sys_launch_system_host(void);

// The instance protocol's shared parts (instance.c), used by the transports (instance_win.c, instance_posix.c). io fills
// all of bytes, or answers false.
typedef bool (*sys_instance_io_fn)(void* ctx, dd_slice_u8 bytes);
bool sys_instance_name_valid(dd_string name);
dd_status sys_instance_encode(dd_view_string args, dd_arena* arena, dd_view_u8* bytes);
dd_status sys_instance_read_request(sys_instance_io_fn io, void* ctx, dd_arena* arena, dd_view_string* args);
uint8_t sys_instance_reply_byte(bool accepted);
sys_instance_reply sys_instance_reply_of(uint8_t byte);

#endif
