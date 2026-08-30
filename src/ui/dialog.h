// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the drawn dialogs that stand in where the system has none - the file picker, the form dialog, the
// question a message box asks - share: the host each is built on, the rows and columns it lays its controls out in, the
// message that scrolls, and showing one over a frame until it closes. Internal to ui.

#pragma once

#include "libdesktop/ui.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/views/view_base.h"

namespace ui
{
	// A row or a column of what a dialog shows, which does not wrap, with no padding or margin of its own.
	inline elements_ptr make_container(const flex_direction direction, const flex_align align = flex_align::stretch)
	{
		auto container = std::make_shared<elements>();
		container->padding(0);
		container->margin(0);
		container->flex_container.direction = direction;
		container->flex_container.wrap = flex_wrap::no_wrap;
		container->flex_container.align_items = align;
		return container;
	}

	// A dialog's message: as tall as its text, unless the dialog is too short for that, when it scrolls - by the wheel,
	// its scroll bar, and Page Up and Page Down - rather than push what is under it off the dialog. indent, in logical
	// units, leaves room at its left for what stands beside the text over it.
	class dialog_message final : public view_base
	{
	public:
		dialog_message(const view_theme& theme, std::string text, int indent = 0);

		[[nodiscard]] bool can_focus() const override { return false; }

		// A page down or up; false where it is at that end already.
		bool page(bool down);

		core::sizei measure_content(render::measure_context& mc, int width_limit) const override;
		void on_placed(render::measure_context& mc) override;
		void paint(render::draw_context& dc, bool focused) const override;

	private:
		int text_height(render::measure_context& mc, int width) const;

		std::string _text;
		int _indent = 0;
		int _text_left = 0;
		int _text_width = 0;
	};

	// A dialog over a frame, built by whatever shows it: it makes its controls once its frame exists.
	class dialog_host : public frame_host
	{
	public:
		// Builds what the dialog shows, now that its frame is there to hold it.
		virtual void attach(const dialog_frame_ptr& frame) = 0;
		// Gives the keyboard to the control the user is expected to type in.
		virtual void focus_initial() = 0;
		// Closed with its answer given, rather than cancelled.
		[[nodiscard]] virtual bool accepted() const = 0;
		// For a dialog as tall as what it holds: the height that needs at width, in its frame's pixels, once its frame
		// has laid it out. 0 for one of a fixed size.
		[[nodiscard]] virtual int fitted_height(int /*width*/) const { return 0; }
		// What it says under its title, for whoever works it from outside.
		[[nodiscard]] virtual std::string message_text() const { return {}; }
	};

	// Shows the dialog over `parent`, which it blocks until the dialog closes: true where the user chose. A height of 0
	// makes the dialog as tall as what it holds.
	bool show_dialog(const frame_ptr& parent, const std::shared_ptr<dialog_host>& host, core::sizei logical_size);
}
