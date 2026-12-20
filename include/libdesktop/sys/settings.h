// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the settings store, by section and name, in the place and form an existing user's settings are in, so they
// are read. A value is a flag (0 or 1), a 32- or 64-bit whole number (signed ones as two's complement), a
// floating-point number (the shortest text that reads back as it), text, a list of texts (a versioned JSON array), or
// bytes. Where the system has a registry, the settings are a key named for the application (Windows); otherwise an INI
// file - the profile API's on Windows, UTF-8 lines elsewhere - in the application's data folder. An overlay keeps what
// it is given in memory over another store, which it never writes. Each store is one block, sized before it is made,
// and a value read fills the caller's buffer.

#ifndef LIBDESKTOP_SYS_SETTINGS_H
#define LIBDESKTOP_SYS_SETTINGS_H

#include "libdesktop/base.h"
#include "libdesktop/sys/app.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct sys_settings_config
{
	size_t max_entries; // the values a file-backed or overlay store holds
	size_t max_bytes;   // the bytes their sections, names and values take together
	// Where the store's scratch comes from: an INI store reads its file at open and writes it on each change in an arena
	// of chunks from it, given back before the call returns, and any store encodes bytes and lists as text in one. It
	// must outlive the store. An INI store needs one; another store without one encodes no more than 2 KiB of text.
	const dd_allocator* alloc;
} sys_settings_config;

typedef struct sys_settings sys_settings;

// The block a store with this config takes; aligned to 8 when it is made.
size_t sys_settings_size(const sys_settings_config* config);

// The application's own store, where its settings are kept: on Windows the registry key Software\<name> where it
// exists, else the profile INI <stem>.ini in the data folder; elsewhere <stem>.ini in the data folder. The folder is
// made if missing.
dd_status sys_settings_open_app(dd_slice_u8 block, const sys_settings_config* config, const sys_app* app,
                                sys_settings** out, dd_error* error);
// An INI file at path, made when it is missing. Its text is read at open, and rewritten whole on each change.
dd_status sys_settings_open_ini(dd_slice_u8 block, const sys_settings_config* config, dd_string path,
                                sys_settings** out, dd_error* error);
// An overlay: what is set is kept in memory and read back, and what it does not hold is read from beneath (may be null).
dd_status sys_settings_open_overlay(dd_slice_u8 block, const sys_settings_config* config, sys_settings* beneath,
                                    sys_settings** out);
// The registry key (under HKEY_CURRENT_USER) named by key, which is made if missing (Windows only; else UNSUPPORTED).
dd_status sys_settings_open_registry(dd_slice_u8 block, const sys_settings_config* config, dd_string key,
                                     sys_settings** out, dd_error* error);
// The profile INI file at path, read and written by the Windows profile API (Windows only; else UNSUPPORTED).
dd_status sys_settings_open_profile(dd_slice_u8 block, const sys_settings_config* config, dd_string path,
                                    sys_settings** out, dd_error* error);

// Whether the store was made by this run: there was nothing to read.
bool sys_settings_root_created(const sys_settings* settings);

bool sys_settings_get_bool(const sys_settings* settings, dd_string section, dd_string name, bool* value);
bool sys_settings_set_bool(sys_settings* settings, dd_string section, dd_string name, bool value);
bool sys_settings_get_u32(const sys_settings* settings, dd_string section, dd_string name, uint32_t* value);
bool sys_settings_set_u32(sys_settings* settings, dd_string section, dd_string name, uint32_t value);
bool sys_settings_get_i32(const sys_settings* settings, dd_string section, dd_string name, int32_t* value);
bool sys_settings_set_i32(sys_settings* settings, dd_string section, dd_string name, int32_t value);
bool sys_settings_get_u64(const sys_settings* settings, dd_string section, dd_string name, uint64_t* value);
bool sys_settings_set_u64(sys_settings* settings, dd_string section, dd_string name, uint64_t value);
bool sys_settings_get_i64(const sys_settings* settings, dd_string section, dd_string name, int64_t* value);
bool sys_settings_set_i64(sys_settings* settings, dd_string section, dd_string name, int64_t value);
bool sys_settings_get_f64(const sys_settings* settings, dd_string section, dd_string name, double* value);
bool sys_settings_set_f64(sys_settings* settings, dd_string section, dd_string name, double value);

// Text and bytes are copied into storage: DD_NOT_FOUND when the store holds none that reads as the type, DD_TOO_SMALL
// when storage cannot hold it, with nothing written. Text is copied without a terminator. *needed, when needed is not
// null, is the bytes the value takes, whether or not it fit, so a caller can ask with an empty storage, then with one
// that size.
dd_status sys_settings_get_text(const sys_settings* settings, dd_string section, dd_string name, dd_slice_u8 storage,
                                dd_string* value, size_t* needed);
bool sys_settings_set_text(sys_settings* settings, dd_string section, dd_string name, dd_string value);
dd_status sys_settings_get_bytes(const sys_settings* settings, dd_string section, dd_string name, dd_slice_u8 storage,
                                 dd_view_u8* value, size_t* needed);
bool sys_settings_set_bytes(sys_settings* settings, dd_string section, dd_string name, dd_view_u8 value);

// A list is read into arena, one dd_string per item, in the order it was written.
dd_status sys_settings_get_list(const sys_settings* settings, dd_string section, dd_string name, dd_arena* arena,
                                dd_view_string* value);
bool sys_settings_set_list(sys_settings* settings, dd_string section, dd_string name, dd_view_string value);

// The crash guards: a persisted marker, in the "crash" section, that a graphics subsystem was active. Set at its start and
// cleared at a clean shutdown; if it is still set at the next launch the run crashed while that subsystem was in use.
typedef enum sys_crash_guard
{
	SYS_GUARD_GPU_RENDER,
	SYS_GUARD_HW_VIDEO_DECODE,
} sys_crash_guard;

bool sys_guard_set(sys_settings* settings, sys_crash_guard guard, bool active);
bool sys_guard_read(const sys_settings* settings, sys_crash_guard guard);
// For this process only: a guard that failed, and one whose subsystem must not be used for the rest of the run.
void sys_guard_fail(sys_crash_guard guard);
bool sys_guard_failed(sys_crash_guard guard);
void sys_guard_suppress(sys_crash_guard guard, bool suppress);
bool sys_guard_suppressed(sys_crash_guard guard);

#ifdef __cplusplus
}
#endif

#endif
