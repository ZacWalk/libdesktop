// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys_environment, the whole environment as one packed block. The system's entries are read by the backend into
// scratch memory; this file packs them.

#include "sys_internal.h"

dd_status sys_environment(dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error)
{
	sys_draft_vars vars = {NULL, 0};
	dd_arena_mark mark;
	dd_status status;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	status = sys_os_environment(scratch, &vars, error);
	if (status == DD_OK)
	{
		status = sys_pack_environment(vars, pack, out, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}
