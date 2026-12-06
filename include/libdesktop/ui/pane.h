// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A pane: a region of a window, drawn by a host of its own, that is an element of the window's tree.

#pragma once

#include "libdesktop/ui/elements.h"

#include <concepts>
#include <utility>

namespace ui
{
	// A region of a window drawn by a host of its own - a view, a bar, a list beside the content - that is an element
	// of the tree of whatever holds it, which owns it, laid out, shown, hidden and enabled with that tree. To its host
	// it is the frame it draws in (frame()): its own client pixels from its corner, its own background and cursor,
	// its own controls and keyboard focus, and its ticks. The window finds its panes as it finds its controls, by
	// walking the tree, and gives each what reaches it: the pointer over it, the keys while it has the keyboard, its
	// ticks, and its paint, over its holder's. Every pane is a pane_of its host, below, which owns the host.
	class pane : public element
	{
	public:
		~pane() override;
		pane(const pane&) = delete;
		pane& operator=(const pane&) = delete;

		// The frame the host draws in: nothing - ui::no_frame()'s answers - until the window holding the pane has
		// laid it out.
		[[nodiscard]] ui::frame& frame() const;
		// What draws in the pane and hears its input.
		virtual frame_host& host() = 0;

		// Drawn by its frame, after the tree holding it: nothing of its own here. What it holds is its host's, which
		// the window walks to through the pane's frame, so visit_children names nothing.
		void render(render::draw_context& /*dc*/, core::pointi /*element_offset*/) const override {}

	protected:
		// Its frame hears nothing more from its host, from here on.
		void detach() noexcept;
		// Deleted during an event, its frame hears nothing more from then, though both last until the event returns.
		void released() noexcept override;

	private:
		template <class Host> friend class pane_of;
		explicit pane(const frame_style& style);

		frame_ptr _frame;
	};

	using pane_ptr = std::unique_ptr<pane>;

	// A pane and the host that draws in it, which it owns: Host - a frame_host or an element_host - is made after the
	// pane, from the pane and args, and may keep the pane by reference, since the pane outlasts it. The pane goes as
	// the element it is, with the tree that owns it; first its host lets go of its gesture, and its frame hears nothing
	// more of the host, while all of the host is there.
	template <class Host> class pane_of final : public pane
	{
	public:
		template <class... Args>
		explicit pane_of(const frame_style& style = {}, Args&&... args) :
			pane(style), _host(static_cast<pane&>(*this), std::forward<Args>(args)...)
		{
		}

		~pane_of() override
		{
			let_go();
			detach();
		}

		Host& host() override { return _host; }
		[[nodiscard]] const Host& host() const { return _host; }

	protected:
		void released() noexcept override
		{
			let_go();
			pane::released();
		}

	private:
		Host _host;

		void let_go() noexcept
		{
			if constexpr (std::derived_from<Host, element_host>) _host.reset_controller();
		}
	};
}
