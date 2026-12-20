// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what draw's other files take from its surfaces: the area reduction of a picture already checked.

#ifndef LIBDESKTOP_DRAW_SURFACE_INTERNAL_H
#define LIBDESKTOP_DRAW_SURFACE_INTERNAL_H

#include "libdesktop/draw/surface.h"

/* The area average of src, a packed or wide picture with pixels, into dst, of its format and no larger on either side.
   scratch holds the weights and is given back. DD_INVALID_ARGUMENT for a dst it cannot take; DD_NO_MEMORY when
   scratch refuses. */
dd_status draw_surface_reduce(const dd_image_view* src, dd_arena* scratch, dd_image_slice dst);

#endif
