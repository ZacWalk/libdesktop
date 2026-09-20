// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: base's trap: what a broken invariant reports before the program stops, and the hook that is told of it first.

#include "libdesktop/base/check.h"

#include <stdio.h>
#include <stdlib.h>

static ld_trap_hook trap_hook;

void ld_trap_set_hook(ld_trap_hook hook)
{
	trap_hook = hook;
}

_Noreturn void ld_trap(const char* what, const char* file, int line)
{
	const ld_trap_hook hook = trap_hook;
	if (hook != NULL)
	{
		hook(what, file, line);
	}
	(void)fprintf(stderr, "ld: check failed: %s at %s:%d\n", what, file, line);
	(void)fflush(stderr);
	abort();
}
