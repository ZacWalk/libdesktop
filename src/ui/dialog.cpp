// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Showing a drawn dialog: made with frame::create_dlg over the window it belongs to, placed on that window's
// screen, and waited for with the window under it taking no input; and the message a dialog scrolls.

#include "dialog.h"
#include "controls_internal.h"
#include "libdesktop/ui/dialogs.h"

ui::dialog_message::dialog_message(const view_theme& theme, std::string text, const int indent) :
	view_base(theme), _text(std::move(text)), _indent(indent)
{
	traits.focus_on_click = false;
}

bool ui::dialog_message::page(const bool down)
{
	const auto before = _scroll_offset;
	const auto step = std::max(1, _view_extent.cy * 9 / 10);
	scroll_to({0, _scroll_offset.y + (down ? step : -step)});
	return _scroll_offset != before;
}

core::sizei ui::dialog_message::measure_content(render::measure_context& mc, const int width_limit) const
{
	return {width_limit, text_height(mc, width_limit - drawn::scaled(_indent, mc.scale_factor))};
}

void ui::dialog_message::on_placed(render::measure_context& mc)
{
	view_base::on_placed(mc);
	_text_left = std::min(drawn::scaled(_indent, mc.scale_factor), _view_extent.cx);
	_text_width = _view_extent.cx - _text_left;
	auto height = text_height(mc, _text_width);

	// Cut short, the text makes room beside it for the bar it is scrolled by.
	if (height > _view_extent.cy)
	{
		_text_width = std::max(1,
		                       _view_extent.cx - _text_left - _vscroll.thumb_thickness() - _vscroll.edge_margin() * 2);
		height = text_height(mc, _text_width);
	}

	_content_extent = {_view_extent.cx, height};
	clamp_scroll_offset();
}

void ui::dialog_message::paint(render::draw_context& dc, const bool /*focused*/) const
{
	{
		const render::scoped_clip clip(dc, client_rect());
		dc.draw_text(_text,
		             {_text_left, -_scroll_offset.y, _text_left + _text_width, _content_extent.cy - _scroll_offset.y},
		             render::font_face::dialog, render::text_style::multiline,
		             drawn::solid(dc.colors.foreground, dc.colors.alpha), {});
	}

	draw_scrollbars(dc);
}

int ui::dialog_message::text_height(render::measure_context& mc, const int width) const
{
	return _text.empty()
	           ? 0
	           : mc.measure_text(_text, render::font_face::dialog, render::text_style::multiline, std::max(1, width))
	                 .cy;
}

namespace
{
	// The drawn dialogs showing now, the one in front last. UI thread only.
	std::vector<ui::shown_dialog>& showing()
	{
		static std::vector<ui::shown_dialog> dialogs;
		return dialogs;
	}
}

std::vector<ui::shown_dialog> ui::shown_dialogs()
{
	return showing();
}

bool ui::show_dialog(const frame_ptr& parent, const std::shared_ptr<dialog_host>& host, const core::sizei logical_size)
{
	if (!parent || !host) return false;

	const auto focus = save_focus();
	auto frame = parent->create_dlg(host);

	// A dialog that could not be made is one the user did not agree to.
	if (!frame || frame == no_frame())
	{
		core::log(__FUNCTION__, "the dialog's window could not be made");
		return false;
	}

	host->attach(frame);

	const auto scale = frame->scale_factor() * render::base_font_size() /
	                   static_cast<double>(render::default_font_size);
	core::sizei size{core::round(logical_size.cx * scale), core::round(logical_size.cy * scale)};

	// Over the window it belongs to, and on its screen.
	const auto over = parent->window_bounds();
	const auto work = over.is_empty() ? platform::desktop_bounds(true) : platform::monitor_work_area(over);
	if (!work.is_empty()) size.cx = std::min(size.cx, work.width() * 9 / 10);

	// A dialog as tall as what it holds is measured at its width, with its frame's fonts once the frame has laid it out.
	if (size.cy <= 0)
	{
		frame->layout();
		size.cy = std::max(1, host->fitted_height(size.cx));
	}

	auto bounds = core::recti(size);

	if (!work.is_empty())
	{
		size.cy = std::min(size.cy, work.height() * 9 / 10);
		bounds = core::center_rect(size, over.is_empty() ? work : over);
		bounds = bounds.offset(std::clamp(bounds.left, work.left, std::max(work.left, work.right - size.cx)) -
		                           bounds.left,
		                       std::clamp(bounds.top, work.top, std::max(work.top, work.bottom - size.cy)) -
		                           bounds.top);
	}

	// What is behind a dialog takes no input while it is up.
	parent->enable(false);
	showing().push_back({frame, frame->title(), host->message_text(), host});
	const core::scope_exit leave([&]
	{
		std::erase_if(showing(), [&frame](const shown_dialog& d) { return d.frame == frame; });
		parent->enable(true);
		frame->destroy();
		restore_focus(focus);
	});

	frame->position(bounds);
	host->focus_initial();
	return frame->wait_for_close() == close_result::ok && host->accepted();
}
