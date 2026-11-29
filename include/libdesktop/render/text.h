// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Font descriptors, metrics, and platform text/icon-surface rendering services.

#pragma once

#include "libdesktop/platform.h"

namespace render
{
	enum class font_face : int;
	class measure_context;

	struct font_desc
	{
		std::string family;
		int size = 16;
		int weight = 400;
		bool italic = false;
		bool underline = false;
		bool strikeout = false;
		bool cell_size = false;

		bool operator==(const font_desc&) const = default;
	};

	struct font_metrics
	{
		int height = 0;
		int ascent = 0;
		int descent = 0;
		int x_height = 0;
		int avg_char_width = 0;
	};

	// Custom face ids are process values, so every backend can resolve the same descriptor.
	font_face make_font(const font_desc& desc);
	font_metrics metrics(measure_context& mc, font_face face);

	// Whether the system has fonts of a family, its name compared without regard to case: one in DirectWrite's
	// system collection on Windows. Under fontconfig a face the configuration binds to the name as the same family
	// counts, as a metric-compatible Liberation Sans may for Arial, and a face it would only substitute does not.
	// For one of the generic families resolve_font_family lists, whether the system has a face of that kind. Each
	// answer is kept for the life of the process, so a family installed while it runs is not seen. Any thread.
	bool font_family_installed(std::string_view family);

	// The family a comma-separated list of them resolves to: the first the system has, else the platform's
	// sans-serif family, as a browser resolves a CSS font-family list. A name may be quoted; unquoted, the generic
	// families serif, sans-serif, monospace, cursive, fantasy, system-ui, emoji and math stand for the platform's
	// face of each kind. The result is a name font_family_installed accepts, empty only on a system with no fonts.
	std::string resolve_font_family(std::string_view families);

	// A face for desc in the family a list resolves to, as resolve_font_family resolves it; desc's own family is unused.
	font_face make_font(std::string_view families, font_desc desc);

	namespace detail
	{
		constexpr int custom_font_base = 0x1000;
		bool custom_font_description(font_face face, font_desc& desc);
	}

	// Registers the application-owned icon font. The bytes must outlive the process.
	void set_icon_font(core::cspan font_bytes);
	// Or names an installed icon font whose code points the application's icon_index values are:
	// "Segoe Fluent Icons", which Windows 10 has as Segoe MDL2 Assets. The later call wins.
	void set_icon_font_family(std::string_view family);

	// Rasterises one glyph of the bundled icon font to a surface, for the places that need an image
	// rather than drawn text. Takes a code point, so it does not depend on the size of wchar_t.
	core::const_surface_ptr create_icon_surface(char32_t ch);

	// A stretch of text with its own weight, slant and colour, inside a styled_text block.
	struct text_run
	{
		// UTF-8. A '\n' breaks the line.
		std::string text;
		bool bold = false;
		bool italic = false;
		// As core::color32 holds one: 0xAABBGGRR.
		uint32_t color = 0xFFFFFFFF;
	};

	// Text set as one block, as a player draws a subtitle: its runs laid out together at a size in
	// pixels, wrapped to a width, aligned, and outlined so it reads on any picture.
	struct styled_text
	{
		std::vector<text_run> runs;
		// A family the system has, or the text engine's own fallback for one it has not.
		std::string font_family = "Arial";
		float font_px = 32.0f;
		// Lines longer than this wrap at a word; zero never wraps.
		int wrap_width = 0;
		// 0 aligns the lines left, 1 centres them and 2 aligns them right.
		int alignment = 1;
		float outline_px = 2.0f;
		// 0xAABBGGRR, as text_run::color.
		uint32_t outline_color = 0xFF000000;
	};

	// The block rasterised into a straight-alpha BGRA surface just large enough to hold it and its
	// outline, for drawing as a texture at any scale in either renderer. Null when there is nothing to
	// draw, or no text stack to draw it with. Safe on any thread.
	core::surface_ptr render_styled_text(const styled_text& text);
}
