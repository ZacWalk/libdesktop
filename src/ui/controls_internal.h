// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the drawn controls share inside the ui library: the metrics and drawing helpers every
// control uses - the chrome's shapes among them - the edit edit.cpp makes, and the controls as they are made apart from
// any layout, which compose.cpp's nouns place in a flex layout and libdesktop's own dialogs and bars place themselves.
// Internal to controls.cpp, edit.cpp, menu.cpp, menu_bar.cpp, tabs.cpp, app_bars.cpp, compose.cpp and what the drawn
// dialogs draw themselves: the message, the form dialog's controls and the question's icon.

#pragma once

#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/tab_view.h"

namespace ui
{
	namespace drawn
	{
		// The native controls' metrics, in device-independent pixels, so the drawn ones keep their size.
		constexpr int base_icon_cxy = 18;
		constexpr int element_padding = 8;
		constexpr int focus_padding = 2;
		constexpr int corner_radius = 6;
		constexpr int button_padding = 8;

		inline int scaled(const int v, const double scale)
		{
			return core::round(v * scale);
		}

		inline int icon_cxy(const double scale)
		{
			return scaled(base_icon_cxy, scale);
		}

		inline core::color solid(const core::color32 c, const float alpha = 1.0f)
		{
			return {c, alpha};
		}

		void draw_icon(render::draw_context& dc, icon_index icon, core::recti bounds, core::color c);
		void draw_outline(render::draw_context& dc, core::recti bounds, core::color c, int width = 1);
		void fill_gradient(render::draw_context& dc, core::recti bounds, core::color32 top, core::color32 bottom,
		                   float alpha);
		bool is_word_char(uint32_t cp);
		// The line under a label's marked character, for the label as dc drew it in one line of the dialog
		// face from x, with its line box's top at top.
		void draw_mnemonic_underline(render::draw_context& dc, const mnemonic_label& label, int x, int top,
		                             core::color c);
		// A check mark stroked inside bounds, for a menu whose application gave the chrome no check glyph.
		void draw_check_mark(render::draw_context& dc, core::recti bounds, core::color c);
		// A rectangle's outline for draw_polygon, its corners rounded by radius - its top two alone where top_only.
		std::vector<core::pointd> rounded_outline(double left, double top, double right, double bottom, double radius,
		                                          bool top_only = false);
		std::vector<core::pointd> circle_outline(core::pointd centre, double radius);
		// The chrome as shapes, where the application gave it no glyph, in the square an icon takes: a check box,
		// filled in the accent and ticked in mark while checked; a radio button, its middle filled in the accent while
		// checked; and the glyph of a caption button.
		void draw_check_box(render::draw_context& dc, core::recti icon, bool checked, core::color ink,
		                    core::color accent, core::color mark);
		void draw_radio_button(render::draw_context& dc, core::recti icon, bool checked, core::color ink,
		                       core::color accent);
		void draw_caption_glyph(render::draw_context& dc, caption_glyph glyph, core::recti bounds, core::color c);
		// A pill along track that fills as work goes, fraction from 0 to 1, or - for a negative fraction - a third of
		// it sliding along while how much is unknown.
		void draw_progress(render::draw_context& dc, core::recti track, double fraction, core::color ground,
		                   core::color fill);
	}

	// The edit, which edit.cpp makes.
	edit_ptr make_drawn_edit(const edit_styles& styles, std::string_view text,
	                         core::move_only_function<void(const std::string&)> changed);

	// The controls as they are made, apart from any frame and any layout.
	namespace detail
	{
		edit_ptr make_edit(const edit_styles& styles, std::string_view text,
		                   core::move_only_function<void(const std::string&)> changed);
		slider_control_ptr make_slider(int min, int max, core::move_only_function<void(int, bool)> changed);
		button_ptr make_button(icon_index icon, std::string_view title, std::string_view details,
		                       core::move_only_function<void()> invoke, bool default_button);
		button_ptr make_check_button(bool checked, std::string_view text, bool is_radio,
		                             core::move_only_function<void(bool)> changed, int radio_group);
		date_time_control_ptr make_date_time_control(core::date_t value,
		                                             core::move_only_function<void(core::date_t)> changed,
		                                             bool include_time);
		dropdown_list_ptr make_dropdown_list(std::vector<std::string> items, int selected,
		                                     core::move_only_function<void(int)> changed);
		progress_bar_ptr make_progress_bar(std::optional<double> fraction);
		// A tab view of pages, its events the strip's but for close: where that is empty, the view takes the page out.
		tab_view_ptr make_tab_view(std::vector<tab_page> pages, int selected, tab_events events,
		                           const tab_styles& styles);
	}
	core::recti drawn_edit_range_bounds(const edit& e, size_t start, size_t end);
	std::vector<command_ptr> drawn_edit_context_commands(edit& e, core::pointi loc);

	// Tells the application's listener (on_control_used) that a control acted for whoever works it.
	void report_control_used(const control& c, const command_ptr& command = {});

	// What a command's tooltip says - its tooltip or name, its keys, and why it is dimmed - as the bubble shows it;
	// null for a command with nothing to say. The bars' commands and a menu's row of buttons show it.
	element_ptr make_command_tooltip(const command& c);
}
