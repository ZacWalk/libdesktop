// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw, libdesktop's 2D layer: colours, pixel surfaces and transforms, the draw list, the CPU rasteriser, the
// glyph atlas, colour grading, panoramas, and the text-engine seam with the fixed engine for tests. The public headers
// are under draw/; this one includes them all but the system text engines (text_dwrite.h, text_pango.h,
// text_coretext.h), which are libdesktop::draw_native's. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_H
#define LIBDESKTOP_DRAW_H

#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/grade.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/paint.h"
#include "libdesktop/draw/panorama.h"
#include "libdesktop/draw/raster.h"
#include "libdesktop/draw/replay.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/draw/test_host.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/text_host.h"
#include "libdesktop/draw/textures.h"

#endif
