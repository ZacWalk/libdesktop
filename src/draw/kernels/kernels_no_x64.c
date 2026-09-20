// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the x64 sets where the build is for another processor: there are none. CMake builds this file in place of
// kernels_sse2.c and kernels_avx2.c.

#include "../kernels.h"

const draw_kernels* draw_kernels_sse2(void)
{
	return NULL;
}

const draw_kernels* draw_kernels_avx2(void)
{
	return NULL;
}
