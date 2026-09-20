// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the file system holds by name - the information and attributes of a path, moving, replacing and deleting
// files, making and removing folders, listing a folder, and the folders the system names. Paths are UTF-8 and are taken
// as the system reads them: relative to the current folder, or absolute. Nothing here follows a final link, except where
// the function says it opens one. Nothing allocates but a listing kept whole, which is packed (dd_pack); a listing read
// in pieces is a cursor that fills the caller's arrays.

#ifndef LIBDESKTOP_SYS_PATH_H
#define LIBDESKTOP_SYS_PATH_H

#include "libdesktop/base.h"
#include "libdesktop/sys/file.h"

#ifdef __cplusplus
extern "C"
{
#endif

// The information of the entry a path names, itself rather than what a link reaches. A missing path is DD_NOT_FOUND.
dd_status sys_path_info(dd_string path, sys_file_info* out, dd_error* error);

// Sets the SYS_ATTR_* bits of the entry to attributes, the other bits unchanged. POSIX stores hidden, system and archive
// in user.DOSATTRIB and reads read-only from the write permission, so a read-only file is made writable by its owner
// only through this call; a file system with no extended attributes answers DD_UNSUPPORTED.
dd_status sys_path_set_attributes(dd_string path, uint32_t attributes, dd_error* error);

// Sets the times of the entry. A time given as SYS_TIME_UNSET is left as it is. POSIX has no way to set a creation time,
// so one given there answers DD_UNSUPPORTED.
dd_status sys_path_set_times(dd_string path, int64_t created, int64_t modified, int64_t accessed, dd_error* error);

// Deletes a file or a link. A folder answers DD_IS_DIRECTORY; use sys_dir_remove.
dd_status sys_path_delete(dd_string path, dd_error* error);

// Renames a file or folder to a name that is free. A name that is taken answers DD_EXISTS and nothing moves. The
// two names must be on one volume.
dd_status sys_path_rename(dd_string from, dd_string to, dd_error* error);

// Renames a file over the file at to, replacing it. The replacement is atomic: anyone who opens to sees the old file or
// the new one, never neither. The two names must be on one volume.
dd_status sys_path_replace(dd_string from, dd_string to, dd_error* error);

// Makes one folder. Its parent must exist; a name that is taken answers DD_EXISTS.
dd_status sys_dir_create(dd_string path, dd_error* error);

// Removes an empty folder. A folder with entries answers DD_NOT_EMPTY.
dd_status sys_dir_remove(dd_string path, dd_error* error);

// ---- Listing a folder ------------------------------------------------------------------------------------------------

// One entry of a listing: its name, a string in the listing's block, and its information. Records hold only fixed-width
// integers and refs, as a packed result requires, so a listing is position-independent and can be copied whole.
typedef struct sys_dir_record
{
	uint64_t size;
	int64_t created;
	int64_t modified;
	int64_t accessed;
	dd_ref name;
	uint32_t kind;       // sys_kind
	uint32_t attributes; // sys_attribute bits
} sys_dir_record;

// The magic and layout version of a listing's block, for dd_block_check of one read back from a cache.
enum
{
	SYS_DIR_LIST_MAGIC = 0x53594c53, // "SYLS"
	SYS_DIR_LIST_VERSION = 1
};

// Lists a whole folder as one packed block: every entry, in the order the system gives them, with "." and ".." left out.
// The draft is built in scratch, which is given back before the call returns. A path that is not a folder answers
// DD_NOT_DIRECTORY. The block goes where pack says: into its buffer, or from its allocator, to be freed with
// dd_block_free; a buffer too small with no allocator answers DD_TOO_SMALL with pack->needed set. Writes *out.
dd_status sys_dir_list(dd_string path, dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error);

// The entries of a listing from sys_dir_list, and their number in *count; null, with *count 0, for a block that is not
// a listing. A record's name is dd_block_string(listing, record->name).
const sys_dir_record* sys_dir_list_entries(const dd_block* listing, size_t* count);

// The words of a listing's state: opaque, sized for the largest system's own iterator.
enum
{
	SYS_DIR_STATE_WORDS = 80
};

// A listing read in pieces, for a folder too large to hold at once, or one read as it grows. The state holds the
// system's own iterator, so it must not move while the listing is open. Zeroed means closed.
typedef struct sys_dir_iter
{
	uintptr_t native;
	bool done;
	uint64_t state[SYS_DIR_STATE_WORDS];
} sys_dir_iter;

// One entry: its name, UTF-8 in the names storage the caller gave sys_dir_next, and its information. "." and ".." are
// never listed.
typedef struct sys_dir_entry
{
	dd_string name;
	sys_file_info info;
} sys_dir_entry;

// The caller's array of entries, which sys_dir_next fills.
typedef struct sys_dir_entries
{
	sys_dir_entry* p;
	size_t len;
} sys_dir_entries;

// Opens a listing of a folder. A path that is not a folder answers DD_NOT_DIRECTORY.
dd_status sys_dir_open(dd_string path, sys_dir_iter* it, dd_error* error);

// Fills out with the next entries, in the order the system gives them: as many as out holds and as their names fit in
// names, each name NUL-terminated there. *count is how many were written, and 0 once the entries are used up. An entry
// whose name does not fit is left for the next call; when even the first does not, the call answers DD_TOO_SMALL with
// nothing taken. A name the system can hold fits in 1024 bytes. The names are valid until the storage is used again.
dd_status sys_dir_next(sys_dir_iter* it, sys_dir_entries out, dd_slice_u8 names, size_t* count, dd_error* error);

// Closes a listing and zeroes it.
void sys_dir_close(sys_dir_iter* it);

// ---- The folders the system names ------------------------------------------------------------------------------------

typedef enum sys_folder
{
	// The process's current folder.
	SYS_FOLDER_CURRENT,
	// The system's temporary folder (%TEMP%, or $TMPDIR on POSIX).
	SYS_FOLDER_TEMP,
	// The user's own folder: the profile on Windows, $HOME on POSIX.
	SYS_FOLDER_HOME,
	// The folder the running executable is in.
	SYS_FOLDER_EXECUTABLE,
} sys_folder;

// Writes the folder's path into storage and sets *out to it, NUL-terminated after its text. The path is valid as long as
// storage is. A storage too small for the path answers DD_TOO_SMALL.
dd_status sys_folder_path(sys_folder folder, dd_slice_u8 storage, dd_string* out, dd_error* error);

// The full path of the running executable, written and given as sys_folder_path gives a folder.
dd_status sys_executable_path(dd_slice_u8 storage, dd_string* out, dd_error* error);

// The space on the volume that holds path, an existing file or folder: available is the bytes the caller may use, which a
// quota can make fewer than the free bytes, and total is the volume's size. A path that does not exist answers DD_NOT_FOUND.
dd_status sys_volume_space(dd_string path, uint64_t* available, uint64_t* total, dd_error* error);

// The last name of path: what follows its last separator, '/' or '\', or the whole path when it has none. A view into path.
dd_string sys_path_file_name(dd_string path);
// The folder path is in: what precedes its last separator, a root keeping its separator ("C:\" and "/"), or empty when path has
// no folder. A view into path.
dd_string sys_path_folder(dd_string path);
// The extension of path's last name, its dot included, from its last dot: ".gz" for "a.tar.gz", empty when there is none.
// A view into path.
dd_string sys_path_extension(dd_string path);
// The identity key of path: the spelling that two paths share when they name one file on this system, written into arena.
// Windows makes '/' into '\' and folds case with the system's own lower-case mapping; macOS folds ASCII case; other systems keep
// the spelling as it is.
dd_status sys_path_key(dd_string path, dd_arena* arena, dd_string* key);
// Whether path is folder or lies beneath it, by identity (sys_path_key): "C:\photo" does not contain "C:\photos". The keys
// are made in scratch, which is given back before the call returns.
dd_status sys_path_contains(dd_string folder, dd_string path, dd_arena* scratch, bool* contains);
// A new file open for writing, named by target with suffix and 16 random hex digits appended, so it lies beside target in
// target's folder. Its name is written into storage as *temp and its handle into *file. The caller writes it, then moves it
// onto target with sys_path_replace, so a save is all or nothing. The name is unique: a collision is retried. storage must not
// hold target or suffix.
dd_status sys_temp_file_beside(dd_string target, dd_string suffix, dd_slice_u8 storage, dd_string* temp, sys_file* file,
                               dd_error* error);

// The failures a test can set on an atomic publish: the stage's open (sys_temp_file_beside), its write and its flush
// (sys_file_write_at, sys_file_flush), and the commit that moves it onto the target (sys_path_replace). STAGE_COLLISION
// makes each stage that sys_temp_file_beside creates find its first name taken, so it retries under another name.
// A set failure is process-wide and inert until it is set. Each call it applies to fails until it is set back to
// SYS_ATOMIC_TEST_NONE, so set it only around the publish under test.
typedef enum sys_atomic_test_failure
{
	SYS_ATOMIC_TEST_NONE,
	SYS_ATOMIC_TEST_STAGE_COLLISION,
	SYS_ATOMIC_TEST_OPEN,
	SYS_ATOMIC_TEST_WRITE,
	SYS_ATOMIC_TEST_FLUSH,
	SYS_ATOMIC_TEST_COMMIT,
} sys_atomic_test_failure;

// Sets the failure that the atomic publish calls above report; SYS_ATOMIC_TEST_NONE clears it.
void sys_test_set_atomic_file_failure(sys_atomic_test_failure failure);

#ifdef __cplusplus
}
#endif

#endif
