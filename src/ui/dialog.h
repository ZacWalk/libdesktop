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
		auto container = std::make_unique<elements>();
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
		bool on_event(const control_event& e) override;
		void paint(render::draw_context& dc, bool focused) const override;

	private:
		int text_height(render::measure_context& mc, int width) const;

		std::string _text;
		int _indent = 0;
		int _text_left = 0;
		int _text_width = 0;
	};

	// A dialog over a frame, built by whatever shows it: it makes its controls once its frame exists, and keeps the frame
	// for as long as show_dialog shows it. Concrete dialogs provide attached(), focus_initial(), accepted(), and
	// optionally fitted_height(int) and message_text(); show_dialog binds them at compile time via dialog_ops.
	class dialog_host : public frame_host
	{
	public:
		struct dialog_ops
		{
			void (*attached)(dialog_host&) = nullptr;
			void (*focus_initial)(dialog_host&) = nullptr;
			bool (*accepted)(const dialog_host&) = nullptr;
			int (*fitted_height)(const dialog_host&, int) = nullptr;
			std::string (*message_text)(const dialog_host&) = nullptr;
		};

		// Its window while show_dialog shows it, and ui::no_frame() before and after.
		[[nodiscard]] dialog_frame& frame() const { return _frame ? *_frame : no_frame(); }

	protected:
		void set_frame(dialog_frame_ptr frame) { _frame = std::move(frame); }

	private:
		friend bool show_dialog_impl(ui::frame& parent, dialog_host& host, const dialog_ops& ops,
		                             core::sizei logical_size);
		template <class Host> friend bool show_dialog(ui::frame& parent, Host& host, core::sizei logical_size);

		dialog_frame_ptr _frame;
	};

	template <class Derived> class dialog_host_of : public dialog_host
	{
	public:
		// Takes frame as its window, which it keeps until show_dialog lets it go, and builds what it shows there:
		// what show_dialog does first, and what a test standing in for show_dialog does.
		void attach(dialog_frame_ptr frame)
		{
			set_frame(std::move(frame));
			static_cast<Derived&>(*this).attached();
		}
	};

	bool show_dialog_impl(ui::frame& parent, dialog_host& host, const dialog_host::dialog_ops& ops,
	                      core::sizei logical_size);

	// Shows the dialog over `parent`, which it blocks until the dialog closes: true where the user chose. A height of 0
	// makes the dialog as tall as what it holds. The caller keeps host, which outlives the dialog's window.
	template <class Host> bool show_dialog(ui::frame& parent, Host& host, const core::sizei logical_size)
	{
		static_assert(std::derived_from<Host, dialog_host>);
		static constexpr dialog_host::dialog_ops ops = []() consteval
		{
			dialog_host::dialog_ops table{};
			table.attached = [](dialog_host& base)
			{
				static_cast<Host&>(base).attached();
			};
			table.focus_initial = [](dialog_host& base)
			{
				static_cast<Host&>(base).focus_initial();
			};
			table.accepted = [](const dialog_host& base) -> bool
			{
				return static_cast<const Host&>(base).accepted();
			};
			if constexpr (requires(const Host& h, int width) { h.fitted_height(width); })
			{
				table.fitted_height = [](const dialog_host& base, const int width) -> int
				{
					return static_cast<const Host&>(base).fitted_height(width);
				};
			}
			if constexpr (requires(const Host& h) { h.message_text(); })
			{
				table.message_text = [](const dialog_host& base) -> std::string
				{
					return static_cast<const Host&>(base).message_text();
				};
			}
			return table;
		}();
		return show_dialog_impl(parent, host, ops, logical_size);
	}
}
