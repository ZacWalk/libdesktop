// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The question - its icon, heading, message and buttons laid out over a frame, and the keys that move along
// and press its buttons - the message box and the choice platform asks with it, and the entry point their prompts reach
// it through.

#include "question.h"
#include "controls_internal.h"
#include "libdesktop/ui/compose.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <numbers>

namespace
{
	// In logical units, which the window's scale makes pixels.
	constexpr int question_width = 460;
	constexpr int icon_size = 32;
	constexpr int icon_gap = 12;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The icon
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace ui
{
	namespace
	{
		// The icon beside the heading, drawn as the system's are: a circle holding an i, a question mark or a cross, or
		// a triangle holding an exclamation mark, each in the palette's colour for what it says.
		class question_icon final : public element
		{
		public:
			explicit question_icon(const platform::message_box_icon icon) : _icon(icon)
			{
				padding(0);
				margin(0);
				flex.shrink = 0;
			}

			core::sizei measure(render::measure_context& mc, const int /*width_limit*/) const override
			{
				const auto side = drawn::scaled(icon_size, mc.scale_factor);
				return {side, side};
			}

			void render(render::draw_context& dc, const core::pointi element_offset) const override
			{
				const auto area = bounds.offset(element_offset);
				const auto side = std::min(area.width(), area.height());
				if (side <= 0) return;

				// Points in a square of side 1, placed over the square the icon has.
				const auto left = static_cast<double>(area.left + (area.width() - side) / 2);
				const auto top = static_cast<double>(area.top + (area.height() - side) / 2);
				const auto at = [left, top, side](const double x, const double y)
				{
					return core::pointd{left + x * side, top + y * side};
				};
				const auto disc = [left, top, side](const double x, const double y, const double radius)
				{
					return core::recti(core::round(left + (x - radius) * side), core::round(top + (y - radius) * side),
					                   core::round(left + (x + radius) * side), core::round(top + (y + radius) * side));
				};
				const auto fill = [&dc](const std::span<const core::pointd> outline, const core::color c)
				{
					render::polygon_style filled;
					filled.fill = c;
					dc.draw_polygon(outline, filled);
				};

				const auto mark = drawn::solid(style::colors.dialog_selected_text);
				const auto stroke = std::max(1.0, side * 0.11);

				switch (_icon)
				{
				case platform::message_box_icon::info:
				{
					dc.fill_ellipse(disc(0.5, 0.5, 0.5), drawn::solid(style::colors.dialog_selected_background));
					dc.fill_ellipse(disc(0.5, 0.27, 0.07), mark);
					const std::array stem{at(0.44, 0.4), at(0.56, 0.4), at(0.56, 0.77), at(0.44, 0.77)};
					fill(stem, mark);
					break;
				}
				case platform::message_box_icon::question:
				{
					dc.fill_ellipse(disc(0.5, 0.5, 0.5), drawn::solid(style::colors.dialog_selected_background));
					// The curl from its left over the top and round to the middle, then down to the dot.
					std::array<core::pointd, 14> curl;
					for (size_t i = 0; i + 1 < curl.size(); ++i)
					{
						const auto angle = (150.0 - static_cast<double>(i) * 20.0) * std::numbers::pi / 180.0;
						curl[i] = at(0.5 + 0.16 * std::cos(angle), 0.36 - 0.16 * std::sin(angle));
					}
					curl.back() = at(0.5, 0.6);
					dc.draw_polyline(curl, mark, stroke);
					dc.fill_ellipse(disc(0.5, 0.76, 0.065), mark);
					break;
				}
				case platform::message_box_icon::warning:
				{
					const std::array triangle{at(0.5, 0.06), at(0.97, 0.9), at(0.03, 0.9)};
					fill(triangle, drawn::solid(style::colors.important_background));
					const std::array stem{at(0.45, 0.34), at(0.55, 0.34), at(0.535, 0.62), at(0.465, 0.62)};
					fill(stem, mark);
					dc.fill_ellipse(disc(0.5, 0.75, 0.06), mark);
					break;
				}
				case platform::message_box_icon::error:
					dc.fill_ellipse(disc(0.5, 0.5, 0.5), drawn::solid(style::colors.warning_background));
					dc.draw_line(at(0.33, 0.33), at(0.67, 0.67), mark, stroke);
					dc.draw_line(at(0.67, 0.33), at(0.33, 0.67), mark, stroke);
					break;
				case platform::message_box_icon::none: break;
				}
			}

		private:
			platform::message_box_icon _icon;
		};
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The dialog
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::question_dialog::question_dialog(question asked) : _question(std::move(asked))
{
	_answer = _question.cancel_id;

	// A default no button has is the first, as the system's is.
	if (!_question.buttons.empty() &&
	    std::ranges::none_of(_question.buttons, [this](const auto& b) { return b.first == _question.default_id; }))
		_question.default_id = _question.buttons.front().first;
}

ui::question_dialog::~question_dialog() = default;

void ui::question_dialog::attach(const dialog_frame_ptr& frame)
{
	_frame = frame;
	_shown = true;
	_frame->title(_question.title);
	build();
}

void ui::question_dialog::build()
{
	const auto weak = weak_from_this();

	_root = make_container(flex_direction::column);
	_root->flex_container.padding = {20, 16};
	_root->flex_container.gap = {0, 12};

	// The icon beside the heading - the title, where there is no heading - as the system's boxes have it.
	const auto has_icon = _question.icon != platform::message_box_icon::none;
	const auto& heading = _question.heading.empty() ? _question.title : _question.heading;

	if (has_icon || !heading.empty())
	{
		_header = make_container(flex_direction::row, flex_align::center);
		_header->flex_container.gap = {icon_gap, 0};
		_header->flex.shrink = 0;
		if (has_icon) _header->add(std::make_shared<question_icon>(_question.icon));

		if (!heading.empty())
		{
			auto text = std::make_shared<text_element>(heading, render::font_face::title, render::text_style::multiline,
			                                           flex_item::grow);
			text->flex.shrink = 1;
			_header->add(text);
		}

		_root->add(_header);
	}

	// Under the heading's text rather than the icon, as the system's task dialog has it.
	if (!_question.message.empty())
	{
		_message = std::make_shared<dialog_message>(_theme, _question.message, has_icon ? icon_size + icon_gap : 0);
		_message->flex.shrink = 1;
		_root->add(_message);
	}

	const auto buttons = make_container(flex_direction::row, flex_align::center);
	buttons->flex_container.gap = {8, 8};
	buttons->flex_container.justify = flex_justify::end;
	buttons->flex_container.wrap = flex_wrap::wrap;
	buttons->flex.shrink = 0;

	for (const auto& [id, label] : _question.buttons)
	{
		auto b = push_button(label, [weak, id]
		{
			if (const auto self = weak.lock()) self->choose(id);
		}, id == _question.default_id ? button_role::primary : button_role::normal);
		b->room = {24, 0};
		b->flex.shrink = 0;
		buttons->add(b);
		_buttons.emplace_back(id, std::move(b));
	}

	_root->add(buttons);
}

void ui::question_dialog::choose(const int id)
{
	_answer = id;
	_answered = true;
	if (_frame) _frame->close(false);
}

ui::button_ptr ui::question_dialog::button_for(const int id) const
{
	for (const auto& [button_id, b] : _buttons)
		if (button_id == id) return b;

	return nullptr;
}

int ui::question_dialog::fitted_height(const int width) const
{
	// Measured as the frame measures, with the context its controls were found with.
	auto* const mc = _buttons.empty() ? nullptr : _buttons.front().second->metrics();
	return mc && _root ? _root->measure(*mc, width).cy : 0;
}

void ui::question_dialog::focus_initial()
{
	if (const auto b = button_for(_question.default_id)) b->focus();
}

void ui::question_dialog::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool minimized)
{
	if (_root && !minimized) _root->layout(mc, core::recti(extent));
}

void ui::question_dialog::on_window_paint(render::draw_context& dc)
{
	if (_root) _root->render(dc, {});
}

void ui::question_dialog::on_window_destroy()
{
	_frame.reset();
}

bool ui::question_dialog::key_down(const char32_t key, const platform::key_state keys)
{
	if (keys.alt || keys.control) return false;

	// Page Up and Page Down scroll a message too long to show whole.
	if (_message && (key == platform::keys::PRIOR || key == platform::keys::NEXT))
		return _message->page(key == platform::keys::NEXT);

	// The arrows move the keyboard along the buttons, round from one end to the other, as the system's dialogs do.
	const auto forward = key == platform::keys::RIGHT || key == platform::keys::DOWN;
	if (!forward && key != platform::keys::LEFT && key != platform::keys::UP) return false;

	std::vector<button_ptr> usable;
	for (const auto& [id, b] : _buttons)
		if (b->can_focus()) usable.push_back(b);
	if (usable.empty()) return false;

	const auto count = usable.size();
	const auto at = std::ranges::find_if(usable, [](const button_ptr& b) { return b->has_focus(); });
	auto next = size_t{0};

	if (at != usable.end())
	{
		const auto index = static_cast<size_t>(at - usable.begin());
		next = forward ? (index + 1) % count : (index + count - 1) % count;
	}

	usable[next]->focus();
	return true;
}

// The dialog has no caption, so the band its heading is in is the ground it is moved by.
bool ui::question_dialog::is_caption_area(const core::pointi loc) const
{
	return _header && loc.y < _header->bounds.bottom;
}

void ui::question_dialog::visit_elements(const std::function<void(const element_ptr&, core::pointi)>& visit)
{
	if (_root) visit(_root, {});
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Asking it, and the entry points
///////////////////////////////////////////////////////////////////////////////////////////////////

std::optional<int> ui::ask_question(const frame_ptr& parent, question asked)
{
	if (asked.buttons.empty()) return std::nullopt;

	const auto dialog = std::make_shared<question_dialog>(std::move(asked));
	show_dialog(parent, dialog, {question_width, 0});
	if (!dialog->shown()) return std::nullopt;
	return dialog->answer();
}

platform::message_box_result ui::show_message_box(const frame_ptr& parent, const std::string_view text,
                                                  const std::string_view title, const platform::message_box_style style)
{
	using result = platform::message_box_result;
	const auto& words = platform::text();

	question asked;
	asked.title = title;
	asked.message = text;
	asked.icon = style.icon;

	const auto add = [&asked](const result id, const core::text_t& label)
	{
		asked.buttons.emplace_back(static_cast<int>(id), std::string(label.sv()));
	};

	switch (style.buttons)
	{
	case platform::message_box_buttons::ok: add(result::ok, words.message_box_ok); break;
	case platform::message_box_buttons::ok_cancel:
		add(result::ok, words.message_box_ok);
		add(result::cancel, words.message_box_cancel);
		break;
	case platform::message_box_buttons::yes_no:
		add(result::yes, words.message_box_yes);
		add(result::no, words.message_box_no);
		break;
	case platform::message_box_buttons::yes_no_cancel:
		add(result::yes, words.message_box_yes);
		add(result::no, words.message_box_no);
		add(result::cancel, words.message_box_cancel);
		break;
	case platform::message_box_buttons::retry_cancel:
		add(result::retry, words.message_box_retry);
		add(result::cancel, words.message_box_cancel);
		break;
	}

	if (asked.buttons.empty()) return result::none;

	// The first is the default, as the system's is; Escape answers the last - Cancel where there is one, else OK or No.
	asked.default_id = asked.buttons.front().first;
	asked.cancel_id = asked.buttons.back().first;
	const auto answer = ask_question(parent, std::move(asked));
	return answer ? static_cast<result>(*answer) : result::none;
}

int ui::show_choice(const frame_ptr& parent, const platform::choice_definition& definition)
{
	question asked;
	asked.title = definition.title;
	asked.heading = definition.heading;
	asked.message = definition.message;
	asked.icon = definition.warning ? platform::message_box_icon::warning : platform::message_box_icon::info;
	asked.buttons = definition.buttons;
	asked.default_id = definition.default_id;
	// A cancelled choice answers 0, which names no button.
	asked.cancel_id = 0;
	return ask_question(parent, std::move(asked)).value_or(0);
}

void ui::install_message_boxes(std::function<frame_ptr(platform::window* owner)> parent_of)
{
	// A window can be made on the UI thread alone, which is where the question is asked; one that cannot be shown is
	// logged with what it would have said.
	const auto parent = [parent_of = std::move(parent_of)](platform::window* owner,
	                                                       const std::string_view what) -> frame_ptr
	{
		if (!platform::is_ui_thread())
		{
			core::log("message box", std::format("Not shown, as one is shown on the UI thread only: {}", what));
			return nullptr;
		}

		auto over = parent_of ? parent_of(owner) : nullptr;
		if (!over) core::log("message box", std::format("Not shown, with no window to show it over: {}", what));
		return over;
	};

	platform::message_boxes boxes;

	boxes.message_box = [parent](platform::window* owner, const std::string_view text, const std::string_view title,
	                             const platform::message_box_style style)
	{
		return ui::show_message_box(parent(owner, text), text, title, style);
	};

	boxes.show_choice = [parent](platform::window* owner, const platform::choice_definition& definition)
	{
		return ui::show_choice(parent(owner, definition.heading.empty() ? definition.title : definition.heading),
		                       definition);
	};

	platform::set_message_boxes(std::move(boxes));
}
