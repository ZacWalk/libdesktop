// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A frame that stands in for a drawn dialog's window, for the tests of the dialogs ui draws where the system
// has none - the file picker, the form dialog, the question: it lays the dialog out, finds its controls and gives them
// the input a user would, and runs a script where a modal wait would run a loop; the window a dialog is shown over; and
// text measured as tall as the lines it holds.

#pragma once

#include "libdesktop/ui.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/test_support.h"

#include <algorithm>

class test_dialog;

// Measures text as the fake does, but as tall as the lines it holds, as a font measures a paragraph.
class paragraph_measure_context final : public ui::test::fake_measure_context
{
public:
	core::sizei measure_text(const std::string_view text, const render::font_face font, const render::text_style style,
	                         const int width, const int extra) override
	{
		auto size = fake_measure_context::measure_text(text, font, style, width, extra);
		size.cy *= 1 + static_cast<int>(std::ranges::count(text, '\n'));
		return size;
	}
};

// What the window gives the drawn controls, over the frame that stands for it.
class window_controls final : public ui::control_host
{
public:
	explicit window_controls(test_dialog& frame);
	~window_controls() override { input->detach(); }

	ui::input_manager_ptr input;
	bool keyboard = false;

	render::measure_context* measure() override;
	void invalidate(core::recti) override {}
	bool has_keyboard_focus() const override { return keyboard; }
	void take_keyboard_focus() override
	{
		if (keyboard) return;
		keyboard = true;
		input->keyboard_focus(true);
	}
	void capture_pointer(bool) override {}
	void set_cursor(platform::cursor) override {}
	core::pointi client_to_screen(const core::pointi loc) const override { return loc; }
	void track_menu(core::recti bounds, const std::vector<ui::command_ptr>& commands) override;
	ui::frame_ptr create_popup(const ui::frame_host_weak_ptr&, const render::color_style&) override { return nullptr; }
	std::shared_ptr<ui::frame_host> listener() const override;
	void text_input(bool, core::recti) override {}
	void caret_timer(bool, std::chrono::milliseconds) override {}
	bool is_dialog() const override { return true; }
	void close(bool cancel) override;

private:
	test_dialog& _frame;
};

// The dialog's window, as far as a dialog uses one: it lays the host out, finds its controls, gives them the input a
// user would, and runs a script where a modal wait would run a loop.
class test_dialog final : public ui::null_frame
{
public:
	explicit test_dialog(ui::frame_host_weak_ptr host_in) : host(std::move(host_in)), controls(*this) {}

	ui::frame_host_weak_ptr host;
	ui::test::fake_measure_context measure;
	// What the dialog is measured with: the frame's own fake, unless a test puts another in its place.
	render::measure_context* measurer = &measure;
	window_controls controls;
	core::sizei extent{860, 600};
	std::string shown_title;
	bool closed = false;
	bool canceled = false;
	bool destroyed = false;
	// Where the dialog was last placed, and how often.
	core::recti placed;
	int placements = 0;
	std::function<void(test_dialog&)> script;
	std::vector<std::vector<ui::command_ptr>> menus;

	void title(std::string_view text) override { shown_title = text; }
	std::string title() const override { return shown_title; }
	core::recti window_bounds() const override { return {0, 0, extent.cx, extent.cy}; }
	void window_bounds(core::recti, bool) override {}
	double scale_factor() const override { return 1.0; }
	void invalidate(core::recti = {}, bool = false) override {}
	bool is_visible() const override { return true; }

	void layout() override
	{
		if (const auto h = host.lock()) h->on_window_layout(*measurer, extent, false);
		controls.input->layout();
	}

	void position(const core::recti bounds) override
	{
		placed = bounds;
		++placements;
		layout();
		controls.take_keyboard_focus();
	}

	void close(bool cancel = false) override
	{
		closed = true;
		canceled = cancel;
	}

	bool is_canceled() const override { return canceled; }

	void destroy() override
	{
		destroyed = true;
		if (const auto h = host.lock()) h->on_window_destroy();
	}

	void track_menu(core::recti, const std::vector<ui::command_ptr>& commands) override { menus.push_back(commands); }
	ui::control_ptr focused_control() const override { return controls.input->focused(); }

	ui::close_result wait_for_close(std::chrono::milliseconds) override
	{
		if (script) script(*this);
		return closed && !canceled ? ui::close_result::ok : ui::close_result::cancel;
	}

	// A key as a frame gives it: to the controls, and where none takes it, to the host - unless a control is
	// typing, which keeps what it does not use.
	bool key(const char32_t key_code, const platform::key_state keys = {})
	{
		const auto typing = controls.input->is_typing() && !keys.alt;
		if (controls.input->key_down(key_code, keys)) return true;
		const auto h = host.lock();
		return !typing && h && h->key_down(key_code, keys);
	}

	void type(const std::string_view text) { controls.input->text_input(text); }

	void click(const core::pointi at)
	{
		controls.input->pointer_down({.loc = at});
		controls.input->pointer_up({.loc = at});
	}

	void double_click(const core::pointi at)
	{
		controls.input->double_click({.loc = at});
		controls.input->pointer_up({.loc = at});
	}
};

inline window_controls::window_controls(test_dialog& frame) :
	input(std::make_shared<ui::input_manager>(this)), _frame(frame)
{
}

inline render::measure_context* window_controls::measure()
{
	return _frame.measurer;
}

inline void window_controls::track_menu(core::recti, const std::vector<ui::command_ptr>& commands)
{
	_frame.menus.push_back(commands);
}

inline std::shared_ptr<ui::frame_host> window_controls::listener() const
{
	return _frame.host.lock();
}

inline void window_controls::close(const bool cancel)
{
	_frame.close(cancel);
}

// The window a dialog is shown over: it makes the dialog's frame, and counts how often it is disabled.
class parent_frame final : public ui::null_frame
{
public:
	std::shared_ptr<test_dialog> dialog;
	std::function<void(test_dialog&)> script;
	int disabled = 0;
	bool refuse = false;

	ui::dialog_frame_ptr create_dlg(ui::frame_host_weak_ptr host) override
	{
		if (refuse) return ui::no_frame();
		dialog = std::make_shared<test_dialog>(host);
		dialog->script = script;
		return dialog;
	}

	void enable(const bool enable_it) override { disabled += enable_it ? -1 : 1; }
};

// The controls of a kind in the tree a dialog offers, in its order.
template <class T> std::vector<std::shared_ptr<T>> controls_of(const std::shared_ptr<ui::frame_host>& dialog)
{
	std::vector<std::shared_ptr<T>> found;
	dialog->visit_elements([&found](const ui::element_ptr& root, const core::pointi offset)
	{
		ui::walk_tree(root, offset, true, [&found](ui::element& e, core::pointi, bool, bool)
		{
			if (e.kind != ui::element_kind::control) return;
			if (auto typed = std::dynamic_pointer_cast<T>(static_cast<ui::control&>(e).shared_from_this()))
				found.push_back(std::move(typed));
		});
	});
	return found;
}

inline ui::button_ptr button_called(const std::shared_ptr<ui::frame_host>& dialog, const std::string_view text)
{
	for (const auto& b : controls_of<ui::button>(dialog))
		if (b->text() == text) return b;
	return nullptr;
}
