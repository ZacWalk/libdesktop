// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the processor's features where the build is for neither x64 nor arm64: none the kernels use, so the plain
// set runs. CMake builds this file in place of the other two.

#include "draw_tests.h"

uint32_t draw_test_cpu(void)
{
	return 0;
}
