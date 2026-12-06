// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The pane element and the frame it owns, which the frame layer places, routes input to and paints.

#include "frame_internal.h"

ui::pane::pane(const frame_style& style)
{
	kind = element_kind::pane;
	_frame = std::make_unique<frame_detail::frame_impl>(*this, style);
}

ui::pane::~pane() = default;

void ui::pane::detach() noexcept
{
	static_cast<frame_detail::frame_impl&>(*_frame).detach_pane();
}

void ui::pane::released() noexcept
{
	element::released();
	detach();
}

ui::frame& ui::pane::frame() const
{
	return *_frame;
}
