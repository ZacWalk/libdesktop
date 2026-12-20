// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: planar pictures converted for the rasteriser, which samples packed pixels; the matrix itself is
// draw_yuv_params_of, in replay.h.

#ifndef LIBDESKTOP_DRAW_YUV_H
#define LIBDESKTOP_DRAW_YUV_H

#include "libdesktop/draw/replay.h"
#include "libdesktop/draw/surface.h"

/* An NV12 or P010 picture converted to opaque BGRX8 pixels in scratch, where they live until the caller restores it,
   through its matrix, range and siting; out is its view, of the picture's size and orientation. DD_INVALID_ARGUMENT for
   a picture with no planes; DD_NO_MEMORY when scratch refuses. */
dd_status draw_yuv_bgrx(const dd_image_view* view, dd_arena* scratch, dd_image_view* out);

#endif
