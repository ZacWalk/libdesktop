// This file is part of libdesktop, a C++23 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows Direct3D hardware-decoder interop: the adapter and render device the renderer
// draws with, published so an application's hardware video decoder can decode on the same GPU.

#pragma once

#include "libdesktop/render.h"
#include "libdesktop/platform/win32.h"

#undef SelectBitmap

#include <d3d11_1.h>
#include <dxgi1_3.h>

// The adapter the renderer draws with, which a hardware decode device is made on so the two can share
// pictures. Published once the render device exists; a zero LUID while there is none, and on the CPU
// backend.
void publish_render_adapter(LUID luid);
LUID render_adapter();

// The render device itself, for a hardware decoder to decode on when the device carries the video
// interfaces: a decoded picture then reaches the texture the renderer draws in one copy on one device,
// rather than two through a texture shared between devices. Null while there is none, and on the CPU
// backend. Safe from any thread.
void publish_render_device(const ComPtr<ID3D11Device>& device);
ComPtr<ID3D11Device> render_device();

// The adapter with this LUID as Windows lists them now, or null once it is gone - or for a zero LUID.
ComPtr<IDXGIAdapter1> find_adapter_by_luid(LUID luid);
