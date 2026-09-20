// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the rules the Linux file services apply to a mount table and an environment, each given to them, so that the
// tests can apply the rules to mount tables of their own. The system's calls read the live mounts and environment, and
// call these. Internal to sys's Linux backend.

#ifndef SYS_LINUX_FILES_H
#define SYS_LINUX_FILES_H

#include "libdesktop/base.h"
#include "libdesktop/sys/volume.h"
#include "mount_table.h"

#include <stdbool.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The environment a Trash is chosen in, copied out of the process: $XDG_DATA_HOME, the home folder, and whether the
// process runs in a Flatpak sandbox, where $XDG_DATA_HOME belongs to the application.
typedef struct sys_trash_env
{
	dd_string xdg_data_home;
	dd_string home;
	bool flatpak;
} sys_trash_env;

// Whether an item at path may be trashed, on the mounts and environment given. Works in scratch, which is given back
// before the call returns; false when it is refused.
bool sys_trash_can_in(sys_mounts mounts, const sys_trash_env* env, dd_string path, dd_arena* scratch);

// Describes the volume that holds path, on the mounts given. device is the number of the device path is on, which decides
// seek_free. The path is made absolute in scratch, which is given back before the call returns.
void sys_storage_on(sys_mounts mounts, dd_string path, dev_t device, dd_arena* scratch, sys_storage* out);

#ifdef __cplusplus
}
#endif

#endif
