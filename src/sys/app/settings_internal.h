// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the settings store's state, shared by settings.c (the store and its file format) and the backends that keep
// settings natively (settings_win.c: the registry and the profile API). Internal to sys.

#ifndef SYS_SETTINGS_INTERNAL_H
#define SYS_SETTINGS_INTERNAL_H

#include "app_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	SYS_SETTINGS_MAGIC = 0x53455453,
	SYS_SETTINGS_PATH_MAX = 4352
};

// The stores: a text file held in memory, a store kept natively, and an overlay over another store.
typedef enum sys_settings_kind
{
	SYS_SETTINGS_INI = 1,
	SYS_SETTINGS_OVERLAY,
	SYS_SETTINGS_REGISTRY,
	SYS_SETTINGS_PROFILE,
} sys_settings_kind;

// The types a native store keeps a value as.
typedef enum sys_settings_type
{
	SYS_SETTINGS_TYPE_U32 = 1, // REG_DWORD
	SYS_SETTINGS_TYPE_U64,     // REG_QWORD
	SYS_SETTINGS_TYPE_TEXT,    // REG_SZ, or the profile API's text
	SYS_SETTINGS_TYPE_BYTES,   // REG_BINARY
} sys_settings_type;

// What an entry holds: text (every value of a file), or a typed value (an overlay's).
typedef enum sys_settings_value
{
	SYS_VALUE_TEXT = 1,
	SYS_VALUE_U32,
	SYS_VALUE_U64,
	SYS_VALUE_BYTES,
} sys_settings_value;

// An entry in a file-backed or overlay store: its key, "section/name", and its value, both in the store's arena. Entries
// are kept sorted by key. value_cap is what the value's space holds, so a value rewritten no longer than that stays put.
// dirty marks a file's value set since the file was last written, which a merge with the file on disk keeps.
typedef struct sys_settings_entry
{
	dd_ref key;
	dd_ref value;
	uint32_t value_cap;
	uint16_t kind; // sys_settings_value
	uint16_t dirty;
} sys_settings_entry;

struct sys_settings
{
	uint32_t magic;
	uint32_t kind; // sys_settings_kind
	bool root_created;
	bool typed; // an overlay keeps typed values; the files keep text
	// Serialises the calls, as the application's settings are called from several threads. A reader holds a const
	// store, and locks it through lock, which points at lock_word in the same block. io_lock serialises disk writes
	// outside lock so readers are never blocked across file I/O (lock order: io_lock before lock).
	sys_mutex lock_word;
	sys_mutex* lock;
	sys_mutex io_lock_word;
	sys_mutex* io_lock;
	const dd_allocator* alloc; // where the store's scratch comes from: config's
	sys_settings* beneath;
	sys_settings_entry* entries;
	size_t max_entries;
	size_t count;
	uint8_t* arena;
	size_t arena_cap;
	size_t arena_used;
	// A file's writes: batch is the depth of sys_settings_begin, and pending says a value is set that the file does not
	// hold yet. Both are io_lock's.
	uint32_t batch;
	bool pending;
	size_t path_len;
	uint8_t path[SYS_SETTINGS_PATH_MAX]; // the file, the profile's file, or the registry key's name
};

// Makes a store of the kind in block, with the path (file, profile or key) it names. The block must be large enough for
// sys_settings_size(config). Used by the backends' openers.
dd_status sys_settings_make(dd_slice_u8 block, const sys_settings_config* config, uint32_t kind, dd_string path,
                            sys_settings** out);

// The store's file path, when it has one: the registry key for a registry store.
static inline dd_string sys_settings_path(const sys_settings* s)
{
	return (dd_string){s->path, s->path_len};
}

// The native stores (settings_win.c, and settings_posix.c where a native store is not available). Each reads or writes one
// value of the type, at section and name. A read copies the value into storage: DD_NOT_FOUND where the store holds no value
// of the type, DD_TOO_SMALL where storage cannot hold it, with *len then the size the value takes. A null storage of zero
// length asks for that size.
dd_status sys_settings_native_get(const sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                                  dd_slice_u8 storage, size_t* len);
bool sys_settings_native_set(sys_settings* s, dd_string section, dd_string name, sys_settings_type type,
                             dd_view_u8 data);

// The base64 that bytes are kept as text in: the size of n bytes encoded, the encoding, and the decoding (counted only when
// out is null).
size_t sys_settings_base64_size(size_t n);
void sys_settings_base64_encode(const uint8_t* in, size_t n, uint8_t* out);
size_t sys_settings_base64_decode(dd_string text, uint8_t* out, size_t cap, bool count_only);

// The openers the backends provide. The POSIX system has no registry and no profile API, so it answers UNSUPPORTED for
// those. sys_settings_platform_open is the application's own store, as the system chooses it, in the data folder.
dd_status sys_settings_open_native(dd_slice_u8 block, const sys_settings_config* config, uint32_t kind, dd_string path,
                                   sys_settings** out, dd_error* error);
dd_status sys_settings_platform_open(dd_slice_u8 block, const sys_settings_config* config, const sys_app* app,
                                     dd_string folder, sys_settings** out, dd_error* error);

#endif
