// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folders a person's files live in, written into the caller's storage as the system names them.

#include "files_internal.h"

dd_status sys_known_folder_path(sys_known_folder folder, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	return sys_native_known(folder, storage, out, error);
}
