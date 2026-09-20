// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: base, libdesktop's helpers over dd.h, which every layer and every application on libdesktop uses: dd.h's
// definitions themselves - views, text, the allocator, arenas, packed blocks, statuses, the reader and writer - and,
// beside them, the trap and LD_CHECK, the checked accessors of views, a bounded text buffer, and the points, sizes and
// rectangles the layers pass. ld_rect holds edges (left, top, right, bottom) and ld_rectf an origin and an extent
// (x, y, width, height); geometry.h has the details. Each header compiles alone as C and as C++.

#ifndef LIBDESKTOP_BASE_H
#define LIBDESKTOP_BASE_H

#include "dd.h"
#include "libdesktop/base/check.h"
#include "libdesktop/base/view.h"
#include "libdesktop/base/geometry.h"

#endif
