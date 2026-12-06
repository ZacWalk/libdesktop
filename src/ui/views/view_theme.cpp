// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Default dark view palette and heading font sizes.

#include "libdesktop/ui/views/view_theme.h"

namespace ui
{
	core::color32 view_theme::style_color(const text_style s) const
	{
		// Code takes VS Code's Dark+ colours, which most readers of code already know
		switch (s)
		{
		case text_style::white_space:
		case text_style::main_wnd_clr: return view_colors::main_wnd_clr;
		case text_style::tool_wnd_clr: return view_colors::tool_wnd_clr;
		case text_style::normal_bkgnd: return core::rgba(30, 30, 30);
		case text_style::normal_text: return core::rgba(222, 222, 222);
		case text_style::sel_margin: return core::rgba(44, 44, 44);
		case text_style::code_preprocessor: return core::rgba(197, 134, 192);
		case text_style::code_comment: return core::rgba(106, 153, 85);
		case text_style::code_number: return core::rgba(181, 206, 168);
		case text_style::code_string: return core::rgba(206, 145, 120);
		case text_style::code_operator: return core::rgba(212, 212, 212);
		case text_style::code_keyword: return core::rgba(86, 156, 214);
		case text_style::code_control: return core::rgba(197, 134, 192);
		case text_style::code_type: return core::rgba(78, 201, 176);
		case text_style::code_function: return core::rgba(220, 220, 170);
		case text_style::code_identifier: return core::rgba(156, 220, 254);
		case text_style::code_constant: return core::rgba(79, 193, 255);
		case text_style::code_escape: return core::rgba(215, 186, 125);
		case text_style::sel_bkgnd: return core::rgba(88, 88, 88);
		case text_style::sel_text: return core::rgba(255, 255, 255);
		case text_style::error_bkgnd: return core::rgba(128, 0, 0);
		case text_style::error_text: return core::rgba(255, 100, 100);
		case text_style::md_heading1: return core::rgba(100, 200, 255);
		case text_style::md_heading2: return core::rgba(140, 180, 255);
		case text_style::md_heading3: return core::rgba(180, 160, 255);
		case text_style::md_bold: return core::rgba(255, 255, 255);
		case text_style::md_italic: return core::rgba(180, 220, 180);
		case text_style::md_code: return core::rgba(215, 186, 125);
		case text_style::md_link_text: return core::rgba(100, 180, 255);
		case text_style::md_link_url: return core::rgba(120, 120, 120);
		case text_style::md_marker: return core::rgba(80, 80, 80);
		case text_style::md_bullet: return core::rgba(200, 200, 100);
		case text_style::md_quote:
			// Quoted text reads as text by default; applications can repalette it.
			return core::rgba(222, 222, 222);
		}

		return core::rgba(222, 222, 222);
	}

	core::color32 view_theme::map_color(const text_style s) const
	{
		const auto mix = [](const core::color32 ink, const core::color32 ground, const float amount)
		{
			const auto channel = [amount](const int a, const int b)
			{
				return static_cast<uint8_t>(b + static_cast<int>(static_cast<float>(a - b) * amount + 0.5f));
			};
			return core::rgba(channel(core::get_r(ink), core::get_r(ground)),
			                  channel(core::get_g(ink), core::get_g(ground)),
			                  channel(core::get_b(ink), core::get_b(ground)));
		};
		// The overview is a guide to the text beside it and never as bright: plain text and names - most of any
		// document - in grey, and every other colour mixed half into the track behind it
		const auto plain = s == text_style::normal_text || s == text_style::code_identifier ||
		                   s == text_style::code_operator || s == text_style::md_quote;
		return plain ? mix(style_color(text_style::normal_text), tool_background, 0.4f)
		             : mix(style_color(s), tool_background, 0.55f);
	}

	render::font_desc view_theme::heading_font(const int level) const
	{
		auto result = text_font;
		switch (level)
		{
		case 1: result.size = text_font_height + 12; return result;
		case 2: result.size = text_font_height + 8; return result;
		case 3: result.size = text_font_height + 4; return result;
		default: return text_font;
		}
	}
}
