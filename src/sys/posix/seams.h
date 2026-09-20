// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the seams - what the Unixes answer their own way. Linux and macOS each implement these in their own folder
// (src/sys/linux/seams_linux.c, src/sys/macos/seams_macos.c); everything else in the POSIX backend is the same on both.

#ifndef SYS_POSIX_SEAMS_H
#define SYS_POSIX_SEAMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

// The birth (creation) time of an open file, or of the entry at name under dirfd (following a final link only when
// follow is set). False where the file system keeps none.
bool sys_posix_birth_fd(int fd, struct timespec* out);
bool sys_posix_birth_at(int dirfd, const char* name, bool follow, struct timespec* out);

// Extended attributes, read and written on an open descriptor when fd is at least 0, else on the path. A read returns the
// length, or -1 with errno set.
ssize_t sys_posix_xattr_get(int fd, const char* path, const char* name, void* value, size_t size);
int sys_posix_xattr_set(int fd, const char* path, const char* name, const void* value, size_t size);
int sys_posix_xattr_remove(int fd, const char* path, const char* name);

// Renames from to to only if to is free, with -1 and errno EEXIST when it is taken. Atomic where the system can do it.
int sys_posix_rename_no_replace(const char* from, const char* to);

// The full path of the running executable, NUL-terminated in out; its length, or -1 with errno set.
int sys_posix_executable_path(char* out, size_t cap);

// The calling thread's id as the system's own tools show it, and the longest name the system keeps for a thread.
uint64_t sys_posix_thread_id(void);
size_t sys_posix_thread_name_limit(void);
void sys_posix_thread_name_set(const char* name);

// Makes the data of fd durable: on the device, past any drive cache. Zero on success, else -1 with errno set.
int sys_posix_durable_flush(int fd);

// The features the processor has beyond the ones every AArch64 processor provides: SYS_CPU_CRC32 when it is there.
uint32_t sys_posix_arm_features(void);

#endif
