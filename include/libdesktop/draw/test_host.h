// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the fixed text engine, for tests above the seam, with no system fonts: every glyph advances by a fixed
// fraction of its face's em, lines break at spaces, and the rasters are a fixed pattern. Its answers are a function of
// their arguments alone, so a test's expectations hold on every platform. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_TEST_HOST_H
#define LIBDESKTOP_DRAW_TEST_HOST_H

#include "libdesktop/base.h"
#include "libdesktop/draw/text_host.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* The fixed engine's table. Its ctx is null: it keeps no state, and its face handles encode their descriptors. Its
   families are "Test Sans" for the generic sans-serif, serif and system-ui, and "Test Mono" for monospace; it lacks
   every code point from U+3000 up, which a fallback face ("Test Fallback", one em wide) draws instead. It has no icon
   font. */
draw_text_host draw_test_host(void);

#ifdef __cplusplus
}
#endif

#endif
