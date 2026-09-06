// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A labelled slider with an editable numeric field beside it that stacks its label above
// the controls when a narrow pane would otherwise leave no usable track.

#pragma once

#include "libdesktop/ui/compose.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <string>
#include <string_view>

namespace ui
{
	inline int default_control_height(render::measure_context& mc, const int lines = 1)
	{
		return mc.text_line_height(render::font_face::dialog) * lines + mc.padding2;
	}

	struct slider_row_layout
	{
		core::recti label;
		core::recti slider;
		core::recti edit;
		int height = 0;
		bool stacked = false;
	};

	inline slider_row_layout layout_slider_row(render::measure_context& mc, const std::string_view label,
	                                           const core::recti bounds)
	{
		const auto width = std::max(0, bounds.width());
		const auto control_height = default_control_height(mc);
		const auto label_extent = label.empty() ? core::sizei{}
		                                        : mc.measure_text(label, render::font_face::dialog,
		                                                          render::text_style::single_line, width);
		mc.col_widths.c1 = std::max(mc.col_widths.c1, label_extent.cx);
		const auto number_extent = mc.measure_text("00.00", render::font_face::dialog, render::text_style::single_line,
		                                           width);
		const auto edit_width = std::min(width, number_extent.cx + mc.padding2 * 2);
		const auto split = bounds.right - edit_width;
		const auto track_right = std::max(bounds.left, split - mc.padding1);
		const auto label_limit = std::max(0, track_right - bounds.left - control_height * 2 - mc.padding1);

		slider_row_layout result;
		result.stacked = !label.empty() && label_extent.cx > label_limit;
		auto controls_top = bounds.top;
		auto track_left = bounds.left;
		if (!label.empty())
		{
			if (result.stacked)
			{
				const auto extent = mc.measure_text(label, render::font_face::dialog, render::text_style::multiline,
				                                    width);
				result.label = {bounds.left, bounds.top, bounds.right, bounds.top + extent.cy};
				controls_top = result.label.bottom + mc.padding1;
			}
			else
			{
				result.label = {bounds.left, bounds.top, bounds.left + std::min(mc.col_widths.c1, label_limit),
				                bounds.top + control_height};
				track_left = result.label.right + mc.padding1;
			}
		}
		result.slider = {track_left, controls_top, track_right, controls_top + control_height};
		result.edit = {std::min(bounds.right, split + mc.padding1), controls_top, bounds.right,
		               controls_top + control_height};
		result.height = controls_top + control_height - bounds.top;
		return result;
	}

	// A row that draws its own label beside the control it holds: the name agent tools give that control.
	class labelled_row
	{
	public:
		labelled_row() = default;
		labelled_row(const labelled_row&) = default;
		labelled_row& operator=(const labelled_row&) = default;
		labelled_row(labelled_row&&) noexcept = default;
		labelled_row& operator=(labelled_row&&) noexcept = default;
		virtual ~labelled_row() = default;

		[[nodiscard]] virtual std::string_view row_label() const = 0;
	};

	// How a slider's box shows the whole number it is bound to: as it is, or as tenths to one decimal place.
	enum class slider_units
	{
		whole,
		tenths,
	};

	class slider_row final : public element, public labelled_row
	{
		slider_control_ptr _slider;
		edit_ptr _edit;
		std::string _label;
		slider_row_layout _row;

		int& _val;
		int _min;
		int _max;
		slider_units _units;
		std::function<void()> _changed;
		std::function<void()> _settled;

		[[nodiscard]] std::string value_text(const int value) const
		{
			return _units == slider_units::tenths ? std::format("{:.1f}", value / 10.0) : core::to_string(value);
		}

		[[nodiscard]] int text_value(const std::string_view text) const
		{
			if (_units == slider_units::whole) return core::to_int(text);

			// A decimal comma, as many keyboards type it, reads as the point the box shows.
			std::string decimal(text);
			std::ranges::replace(decimal, ',', '.');
			// Held well inside an int, as a typed "1e999" is infinite.
			return static_cast<int>(std::lround(std::clamp(core::to_double(decimal) * 10.0, -1.0e9, 1.0e9)));
		}

	public:
		slider_row(const std::string_view label, int& v, const int min, const int max,
		           std::function<void()> changed = {}, std::function<void()> settled = {},
		           const slider_units units = slider_units::whole) :
			_label(label), _val(v), _min(min), _max(max), _units(units), _changed(std::move(changed)),
			_settled(std::move(settled))
		{
			edit_styles edit_style;
			// A box of tenths takes the decimal point that a number box refuses.
			edit_style.number = units == slider_units::whole;
			edit_style.align_center = true;
			_edit = ui::text_input({}, [this](const std::string& text) { edit_change(text); }, edit_style);
			_slider = ui::slider(v, min, max,
			                     [this](const int pos, const bool is_tracking) { slider_change(pos, is_tracking); });

			update_slider();
			update_edit();
		}

		void label(const std::string_view label) { _label = label; }
		[[nodiscard]] std::string_view row_label() const override { return _label; }
		[[nodiscard]] int value() const noexcept { return _val; }
		[[nodiscard]] int minimum() const noexcept { return _min; }
		[[nodiscard]] int maximum() const noexcept { return _max; }
		[[nodiscard]] slider_units units() const noexcept { return _units; }
		[[nodiscard]] slider_control& slider() const noexcept { return *_slider; }
		[[nodiscard]] edit& edit_control() const noexcept { return *_edit; }

		void visit_children(core::function_ref<void(element&)> visit) const override
		{
			if (_slider) visit(*_slider);
			if (_edit) visit(*_edit);
		}

		core::sizei measure(render::measure_context& mc, const int cx) const override
		{
			return {cx, layout_slider_row(mc, _label, {0, 0, cx, 0}).height};
		}

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			bounds = bounds_in;
			_row = layout_slider_row(mc, _label, bounds);
			_slider->layout(mc, _row.slider);
			_edit->layout(mc, _row.edit);
		}

		void render(render::draw_context& dc, const core::pointi element_offset) const override
		{
			if (!core::is_empty(_label))
			{
				const auto text_color = core::color(dc.colors.foreground, dc.colors.alpha);
				dc.draw_text(_label, _row.label.offset(element_offset), render::font_face::dialog,
				             _row.stacked ? render::text_style::multiline : render::text_style::single_line, text_color,
				             {});
			}

			render_children(dc, element_offset);
		}

		void update_edit() const
		{
			const auto actual = _edit->text();

			if (actual.empty() || text_value(actual) != _val)
			{
				_edit->text(value_text(_val));
			}
		}

		void update_slider() const
		{
			if (_val != _slider->value())
			{
				_slider->value(_val);
			}
		}

		// Shows the bound value again after its owner changed it directly, as an undo or reload does.
		void show_bound_value()
		{
			update_slider();
			update_edit();
		}

		void edit_change(const std::string_view text)
		{
			_val = std::clamp(text_value(text), _min, _max);
			update_slider();
			if (_changed) _changed();
		}

		void slider_change(const int pos, const bool is_tracking)
		{
			_val = pos;
			update_edit();
			if (_changed) _changed();
			if (!is_tracking && _settled) _settled();
		}
	};
}
