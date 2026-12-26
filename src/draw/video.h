// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: keep a device picture with a texture, without draw knowing its backend.
#ifndef DRAW_VIDEO_H
#define DRAW_VIDEO_H

#include "libdesktop/draw/textures.h"

dd_status draw_textures_set_video(draw_textures* textures, void* surface, int32_t width, int32_t height,
                                  const dd_image_view* (*read)(void*), const void* owner, void (*release)(const void*),
                                  draw_texture_ref* ref);
void* draw_textures_video(const draw_textures* textures, draw_texture_ref ref);

#endif
