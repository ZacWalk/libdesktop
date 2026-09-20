// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the NEON set where the build is for another processor: there is none. CMake builds this file in place of
// kernels_neon.c.

#include "../kernels.h"

const draw_kernels* draw_kernels_neon(void)
{
	return NULL;
}
