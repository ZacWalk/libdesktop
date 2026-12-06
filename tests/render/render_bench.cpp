// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the software renderer costs a frame, with no window: representative scenes - an application's
// chrome, a scrolling table, a document, scaled pictures, charts, translucent overlays, a video frame and a small
// repaint - recorded and drawn through the software draw context into memory at 1920x1080 and 3840x2160, each
// reported as its median and 95th percentile milliseconds a frame, and where a frame's time goes on average: recording
// the scene (text layout and texture uploads among it), replaying its bands, and presenting them. --smoke draws each
// scene once, small, and checks it drew something.

#include "libdesktop/render.h"
#include "libdesktop/render/software.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

using namespace std::literals;

namespace
{
	struct rng
	{
		uint32_t state;

		explicit rng(const uint32_t seed) : state(seed * 2654435761u + 1u) {}

		uint32_t next()
		{
			state ^= state << 13;
			state ^= state >> 17;
			state ^= state << 5;
			return state;
		}

		int range(const int lo, const int hi) { return lo + static_cast<int>(next() % static_cast<uint32_t>(hi - lo)); }

		float unit() { return static_cast<float>(next() & 0xffffff) / static_cast<float>(0x1000000); }
	};

	core::color rgba(const uint32_t rgb, const float a = 1.0f)
	{
		return {static_cast<float>(rgb >> 16 & 0xff) / 255.0f, static_cast<float>(rgb >> 8 & 0xff) / 255.0f,
		        static_cast<float>(rgb & 0xff) / 255.0f, a};
	}

	constexpr std::array words{"lorem",   "ipsum",  "dolor",   "sit",      "amet",    "consectetur", "adipiscing",
	                           "elit",    "sed",    "do",      "eiusmod",  "tempor",  "incididunt",  "ut",
	                           "labore",  "et",     "dolore",  "magna",    "aliqua",  "enim",        "ad",
	                           "minim",   "veniam", "quis",    "nostrud",  "ullamco", "laboris",     "nisi",
	                           "aliquip", "ex",     "ea",      "commodo",  "duis",    "aute",        "irure",
	                           "in",      "velit",  "esse",    "cillum",   "fugiat",  "nulla",       "pariatur",
	                           "sint",    "culpa",  "officia", "deserunt", "mollit",  "anim",        "id",
	                           "est",     "render", "pixel",   "software", "canvas",  "glyph",       "band"};

	// A picture whose content varies across it, as a photograph's does, so a resample cannot be a copy.
	core::const_surface_ptr make_picture(const int width, const int height, const uint32_t seed, const bool alpha)
	{
		auto surface = std::make_shared<core::surface>();
		auto* const pixels = surface->alloc(width, height,
		                                    alpha ? core::pixel_format::bgra8 : core::pixel_format::bgrx8);
		if (!pixels) return {};

		rng r(seed);
		const auto fx = 1 + static_cast<int>(r.next() % 5);
		const auto fy = 1 + static_cast<int>(r.next() % 5);

		for (auto y = 0; y < height; ++y)
		{
			auto* const row = surface->pixels_line(y);

			for (auto x = 0; x < width; ++x)
			{
				const auto u = x * 255 / std::max(1, width - 1);
				const auto v = y * 255 / std::max(1, height - 1);
				row[x * 4 + 0] = static_cast<uint8_t>((u * fx + v) / (fx + 1) ^ static_cast<int>(r.next() & 15));
				row[x * 4 + 1] = static_cast<uint8_t>((v * fy + 255 - u) / (fy + 1));
				row[x * 4 + 2] = static_cast<uint8_t>(((x / 8 + y / 8) & 1) ? u : v);

				if (alpha)
				{
					const auto dx = x - width / 2;
					const auto dy = y - height / 2;
					const auto d = std::sqrt(static_cast<double>(dx * dx + dy * dy)) / (std::min(width, height) / 2.0);
					row[x * 4 + 3] = static_cast<uint8_t>(std::clamp((1.1 - d) * 255.0, 0.0, 255.0));
				}
				else
				{
					row[x * 4 + 3] = 255;
				}
			}
		}

		return surface;
	}

	// One NV12 video frame: luma and chroma that move with the frame number, so each upload converts new pixels.
	void fill_video_frame(core::surface& frame, const int index)
	{
		const auto width = static_cast<int>(frame.width());
		const auto height = static_cast<int>(frame.height());
		const auto stride = frame.stride();
		auto* const luma = frame.pixels();
		auto* const chroma = luma + stride * height;

		for (auto y = 0; y < height; ++y)
		{
			auto* const row = luma + stride * y;
			for (auto x = 0; x < width; ++x)
				row[x] = static_cast<uint8_t>(16 + ((x + y + index * 4) * 219 / (width + height)));
		}

		for (auto y = 0; y < height / 2; ++y)
		{
			auto* const row = chroma + stride * y;
			for (auto x = 0; x < width / 2; ++x)
			{
				row[x * 2 + 0] = static_cast<uint8_t>(64 + ((x * 3 + index) & 127));
				row[x * 2 + 1] = static_cast<uint8_t>(64 + ((y * 5 + index * 2) & 127));
			}
		}
	}

	struct scene_state
	{
		double s = 1.0;
		core::sizei extent;
		std::vector<render::texture_ptr> photos;
		render::texture_ptr icon;
		render::texture_ptr large;
		render::texture_ptr pixel_art;
		render::texture_ptr video;
		std::vector<std::shared_ptr<core::surface>> video_frames;
		std::vector<std::string> paragraph_words;
	};

	int px(const scene_state& st, const double v)
	{
		return core::round(v * st.s);
	}

	void fill_gradient(render::draw_context& dc, const core::recti b, const uint32_t top, const uint32_t bottom)
	{
		const auto h = b.height();
		const auto bands = std::min(h, 16);

		for (auto i = 0; i < bands; ++i)
		{
			const auto y0 = b.top + core::mul_div(i, h, bands);
			const auto y1 = b.top + core::mul_div(i + 1, h, bands);
			const auto t = bands > 1 ? static_cast<float>(i) / static_cast<float>(bands - 1) : 0.0f;
			const auto a = rgba(top);
			const auto c = rgba(bottom);
			dc.draw_rect({b.left, y0, b.right, y1}, render::lerp_color(a, c, t));
		}
	}

	void outline(render::draw_context& dc, const core::recti b, const core::color c, const int w)
	{
		dc.draw_rect({b.left, b.top, b.right, b.top + w}, c);
		dc.draw_rect({b.left, b.bottom - w, b.right, b.bottom}, c);
		dc.draw_rect({b.left, b.top + w, b.left + w, b.bottom - w}, c);
		dc.draw_rect({b.right - w, b.top + w, b.right, b.bottom - w}, c);
	}

	std::vector<core::pointd> rounded_outline(const double l, const double t, const double r, const double b,
	                                          const double radius)
	{
		std::vector<core::pointd> points;
		const auto steps = std::clamp(static_cast<int>(std::ceil(radius / 2.0)), 3, 12);
		const auto corner = [&](const double cx, const double cy, const double from)
		{
			for (auto i = 0; i <= steps; ++i)
			{
				const auto a = from + 1.5707963267948966 * i / steps;
				points.emplace_back(cx + radius * std::cos(a), cy + radius * std::sin(a));
			}
		};
		corner(l + radius, t + radius, std::numbers::pi);
		corner(r - radius, t + radius, std::numbers::pi * 1.5);
		corner(r - radius, b - radius, 0.0);
		corner(l + radius, b - radius, std::numbers::pi / 2.0);
		return points;
	}

	std::vector<core::pointd> circle(const double cx, const double cy, const double radius)
	{
		std::vector<core::pointd> points;
		const auto steps = std::clamp(static_cast<int>(std::ceil(radius * 2.0)), 12, 48);
		for (auto i = 0; i < steps; ++i)
		{
			const auto a = 6.283185307179586 * i / steps;
			points.emplace_back(cx + radius * std::cos(a), cy + radius * std::sin(a));
		}
		return points;
	}

	// An application's chrome: caption and menu bars, a toolbar of shaded buttons, a tree, a form of fields, boxes,
	// sliders and tabs, scroll bars and a status bar.
	void draw_chrome(render::draw_context& dc, const scene_state& st, const int frame)
	{
		const auto w = st.extent.cx;
		const auto h = st.extent.cy;
		const auto line = std::max(1, px(st, 1));
		const auto ink = rgba(0x202020);
		const auto faint = rgba(0x707070);
		const auto accent = rgba(0x2a6ad8);

		dc.clear(rgba(0xf3f3f3));

		const auto caption = px(st, 32);
		dc.draw_rect({0, 0, w, caption}, rgba(0xdfe6ee));
		dc.draw_text("Benchmark - libdesktop software renderer", {px(st, 12), 0, w / 2, caption},
		             render::font_face::dialog, render::text_style::single_line, ink, {});
		const auto glyph = [&](const int right, const int kind)
		{
			const auto cx = right - px(st, 23);
			const auto cy = caption / 2.0;
			const auto half = 5.0 * st.s;
			if (kind == 0) dc.draw_line({cx - half, cy}, {cx + half, cy}, ink, line);
			else if (kind == 1)
				dc.draw_polygon(rounded_outline(cx - half, cy - half, cx + half, cy + half, 0.0),
				                {.fill = {}, .border = ink, .border_width = static_cast<double>(line)});
			else
			{
				dc.draw_line({cx - half, cy - half}, {cx + half, cy + half}, ink, line);
				dc.draw_line({cx + half, cy - half}, {cx - half, cy + half}, ink, line);
			}
		};
		glyph(w - px(st, 92), 0);
		glyph(w - px(st, 46), 1);
		glyph(w, 2);

		const auto menu_top = caption;
		const auto menu_bottom = menu_top + px(st, 26);
		dc.draw_rect({0, menu_top, w, menu_bottom}, rgba(0xf8f8f8));
		constexpr std::array menus{"File", "Edit", "View", "Selection", "Go", "Tools", "Window", "Help"};
		auto x = px(st, 8);
		for (const auto* const m : menus)
		{
			const auto cx = dc.measure_text(m, render::font_face::dialog, render::text_style::single_line, w).cx;
			dc.draw_text(m, {x, menu_top, x + cx + px(st, 16), menu_bottom}, render::font_face::dialog,
			             render::text_style::single_line_center, ink, {});
			x += cx + px(st, 16);
		}

		const auto tool_top = menu_bottom;
		const auto tool_bottom = tool_top + px(st, 40);
		dc.draw_rect({0, tool_top, w, tool_bottom}, rgba(0xeeeeee));
		constexpr std::array tools{"New",  "Open",    "Save",  "Cut", "Copy",  "Paste", "Undo",  "Redo",
		                           "Find", "Replace", "Build", "Run", "Debug", "Stop",  "Share", "Settings"};
		x = px(st, 6);
		for (size_t i = 0; i < tools.size(); ++i)
		{
			const core::recti b(x, tool_top + px(st, 5), x + px(st, 74), tool_bottom - px(st, 5));
			fill_gradient(dc, b, i == static_cast<size_t>(frame % 16) ? 0xe5f1fb : 0xfdfdfd,
			              i == static_cast<size_t>(frame % 16) ? 0xcce4f7 : 0xe8e8e8);
			outline(dc, b, rgba(0xadadad), line);
			dc.draw_text(tools[i], b, render::font_face::dialog, render::text_style::single_line_center, ink, {});
			x += px(st, 80);
		}

		const auto status_top = h - px(st, 24);
		const auto side_right = px(st, 260);
		dc.draw_rect({0, tool_bottom, side_right, status_top}, rgba(0xfafafa));
		dc.draw_line({static_cast<double>(side_right), static_cast<double>(tool_bottom)},
		             {static_cast<double>(side_right), static_cast<double>(status_top)}, rgba(0xd0d0d0), line);
		const auto row = px(st, 22);
		auto y = tool_bottom + px(st, 6);
		for (auto i = 0; y + row < status_top; ++i, y += row)
		{
			const auto depth = (i * 7 % 5);
			const core::recti item(px(st, 8) + depth * px(st, 14), y, side_right - px(st, 6), y + row);
			if (i == 6) dc.draw_rounded_rect(item, accent.aa(0.25f), px(st, 4));
			const auto name = std::format("{} {}", words[static_cast<size_t>(i * 5 % words.size())], i);
			dc.draw_text(name, item.inflate(-px(st, 4), 0), render::font_face::dialog, render::text_style::single_line,
			             ink, {});
		}

		const auto left = side_right + px(st, 24);
		y = tool_bottom + px(st, 20);
		for (auto i = 0; i < 12 && y + px(st, 30) < status_top; ++i, y += px(st, 38))
		{
			dc.draw_text(std::format("{} field", words[static_cast<size_t>(i * 3 + 7) % words.size()]),
			             {left, y, left + px(st, 160), y + px(st, 30)}, render::font_face::dialog,
			             render::text_style::single_line, ink, {});
			const core::recti input(left + px(st, 170), y, left + px(st, 560), y + px(st, 30));
			dc.draw_rect(input, rgba(0xffffff));
			outline(dc, input, i == 2 ? accent : rgba(0xb0b0b0), line);
			dc.draw_text(std::format("value {} {}", i * 37, words[static_cast<size_t>(i) % words.size()]),
			             input.inflate(-px(st, 8), 0), render::font_face::dialog, render::text_style::single_line, ink,
			             {});

			const auto bx = left + px(st, 590);
			const auto side = 14.0 * st.s;
			const auto box = rounded_outline(bx + 0.75 * st.s, y + 8 * st.s, bx + side, y + 8 * st.s + side,
			                                 2.0 * st.s);
			if (i % 2) dc.draw_polygon(box, {.fill = accent, .border = accent, .border_width = 1.5 * st.s});
			else dc.draw_polygon(box, {.fill = {}, .border = ink, .border_width = 1.5 * st.s});
			dc.draw_text("Option", {bx + px(st, 24), y, bx + px(st, 140), y + px(st, 30)}, render::font_face::dialog,
			             render::text_style::single_line, ink, {});

			const auto rx = bx + px(st, 150) + side / 2.0;
			const auto ry = y + 15.0 * st.s;
			dc.draw_polygon(circle(rx, ry, side / 2.0),
			                {.fill = {}, .border = i % 3 ? ink : accent, .border_width = 1.5 * st.s});
			if (i % 3 == 0) dc.draw_polygon(circle(rx, ry, side / 4.0), {.fill = accent});

			const core::recti track(bx + px(st, 260), y + px(st, 12), bx + px(st, 520), y + px(st, 18));
			dc.draw_rounded_rect(track, rgba(0xc8c8c8), track.height() / 2);
			const auto thumb_x = track.left + (track.width() * ((i * 13 + frame) % 100)) / 100;
			dc.fill_ellipse({thumb_x - px(st, 8), track.top - px(st, 5), thumb_x + px(st, 8), track.bottom + px(st, 5)},
			                accent);
		}

		const core::recti tabs(left, y + px(st, 10), w - px(st, 40), y + px(st, 40));
		if (tabs.bottom < status_top)
		{
			dc.draw_rect(tabs, rgba(0xe9e9e9));
			for (auto t = 0; t < 6; ++t)
			{
				const core::recti tab(tabs.left + t * px(st, 140), tabs.top, tabs.left + (t + 1) * px(st, 140),
				                      tabs.bottom);
				if (t == 1) dc.draw_rect(tab, rgba(0xffffff));
				dc.draw_text(std::format("Tab {}", t + 1), tab, render::font_face::dialog,
				             render::text_style::single_line_center, t == 1 ? ink : faint, {});
			}
			const core::recti progress(tabs.left, tabs.bottom + px(st, 16), tabs.left + px(st, 400),
			                           tabs.bottom + px(st, 24));
			if (progress.bottom < status_top)
			{
				dc.draw_rounded_rect(progress, rgba(0xdddddd), progress.height() / 2);
				dc.draw_rounded_rect({progress.left, progress.top, progress.left + px(st, 40 + frame % 300),
				                      progress.bottom},
				                     accent, progress.height() / 2);
			}
		}

		const auto bar = px(st, 12);
		dc.draw_rounded_rect({w - bar - px(st, 2), tool_bottom + px(st, 2), w - px(st, 2), status_top - px(st, 2)},
		                     core::color(0.0f, 0.0f, 0.0f, 0.1f), px(st, 4));
		dc.draw_rounded_rect({w - bar - px(st, 2), tool_bottom + px(st, 40), w - px(st, 2), tool_bottom + px(st, 240)},
		                     core::color(0.3f, 0.3f, 0.3f, 0.6f), px(st, 4));

		dc.draw_rect({0, status_top, w, h}, rgba(0x2a6ad8));
		dc.draw_text(std::format("Ready - frame {}", frame), {px(st, 10), status_top, w / 2, h},
		             render::font_face::dialog, render::text_style::single_line, rgba(0xffffff), {});
		dc.draw_text("Ln 12, Col 40   Spaces: 4   UTF-8   LF", {w / 2, status_top, w - px(st, 10), h},
		             render::font_face::dialog, render::text_style::single_line_far, rgba(0xffffff), {});
	}

	// A table of files scrolling a few pixels a frame: a header, striped rows of six short columns with an icon each,
	// a selection, and a scroll bar.
	void draw_list(render::draw_context& dc, const scene_state& st, const int frame)
	{
		const auto w = st.extent.cx;
		const auto h = st.extent.cy;
		const auto ink = rgba(0x1e1e1e);
		const auto header = px(st, 28);
		// At least a pixel, so no scale divides by nothing.
		const auto row = std::max(1, px(st, 24));
		const auto scroll = frame * px(st, 7);
		constexpr std::array columns{0.0, 0.34, 0.46, 0.64, 0.76, 0.88, 1.0};
		constexpr std::array headings{"Name", "Size", "Modified", "Type", "Owner", "Rating"};
		constexpr std::array types{"Text Document", "JPEG Image", "PNG Image", "Folder", "Video", "Archive"};

		dc.clear(rgba(0xffffff));
		const auto first = scroll / row;
		for (auto y = header - scroll % row, i = first; y < h; y += row, ++i)
		{
			const core::recti r(0, y, w, y + row);
			if (i % 2) dc.draw_rect(r, rgba(0xf4f6f8));
			if (i % 23 == 5) dc.draw_rect(r, rgba(0xcce4f7));

			for (size_t c = 0; c + 1 < columns.size(); ++c)
			{
				const auto l = static_cast<int>(columns[c] * w) + px(st, 6);
				const auto rr = static_cast<int>(columns[c + 1] * w) - px(st, 6);
				std::string text;
				switch (c)
				{
				case 0:
					dc.draw_rounded_rect({l, y + px(st, 4), l + px(st, 16), y + row - px(st, 4)},
					                     rgba(0x3080e0 + static_cast<uint32_t>(i % 6) * 0x101010), px(st, 3));
					text = std::format("{}_{}_{}.txt", words[static_cast<size_t>(i) % words.size()],
					                   words[static_cast<size_t>(i * 7) % words.size()], i);
					break;
				case 1: text = std::format("{} KB", (i * 7919) % 100000); break;
				case 2:
					text = std::format("2026-{:02}-{:02} {:02}:{:02}", 1 + i % 12, 1 + i % 28, i % 24, i * 7 % 60);
					break;
				case 3: text = types[static_cast<size_t>(i) % types.size()]; break;
				case 4: text = std::format("user{}", i % 17); break;
				default: text = std::string(static_cast<size_t>(1 + i % 5), '*'); break;
				}
				const auto indent = c == 0 ? px(st, 22) : 0;
				dc.draw_text(text, {l + indent, y, rr, y + row}, render::font_face::dialog,
				             c == 1 ? render::text_style::single_line_far : render::text_style::single_line, ink, {});
			}
		}

		dc.draw_rect({0, 0, w, header}, rgba(0xf0f0f0));
		dc.draw_line({0.0, header - 0.5}, {static_cast<double>(w), header - 0.5}, rgba(0xd0d0d0), 1.0);
		for (size_t c = 0; c + 1 < columns.size(); ++c)
		{
			const auto l = static_cast<int>(columns[c] * w);
			dc.draw_text(headings[c], {l + px(st, 6), 0, static_cast<int>(columns[c + 1] * w) - px(st, 6), header},
			             render::font_face::dialog, render::text_style::single_line, ink, {});
			if (c) dc.draw_line({l + 0.5, 4.0 * st.s}, {l + 0.5, header - 4.0 * st.s}, rgba(0xd0d0d0), 1.0);
		}

		const auto bar = px(st, 12);
		dc.draw_rounded_rect({w - bar, header, w, h}, core::color(0.0f, 0.0f, 0.0f, 0.08f), px(st, 4));
		const auto thumb = header + (scroll / 4) % std::max(1, h - header - px(st, 120));
		dc.draw_rounded_rect({w - bar, thumb, w, thumb + px(st, 120)}, core::color(0.3f, 0.3f, 0.3f, 0.6f), px(st, 4));
	}

	// A document: a line-number margin and wrapped lines drawn a run at a time over their background, as the
	// document views draw them, scrolling a line every few frames, beside a panel of paragraphs set multiline.
	void draw_document(render::draw_context& dc, const scene_state& st, const int frame)
	{
		const auto w = st.extent.cx;
		const auto h = st.extent.cy;
		const auto line_height = dc.text_line_height(render::font_face::code);
		const auto char_width =
			std::max(1, dc.measure_text("0", render::font_face::code, render::text_style::single_line, w).cx);
		const auto margin = char_width * 6;
		const auto panel = w * 2 / 3;
		const auto columns = std::max(10, (panel - margin - char_width * 2) / char_width);
		constexpr std::array colours{0x1e1e1e, 0x0000c0, 0x008000, 0xa31515, 0x795e26};

		dc.clear(rgba(0xffffff));
		dc.draw_rect({0, 0, margin, h}, rgba(0xf3f3f3));

		const auto first_line = frame / 2;
		auto word = static_cast<size_t>(first_line) * 11;
		auto y = 0;
		for (auto line = first_line; y < h; ++line, y += line_height)
		{
			dc.draw_text(std::format("{}", line + 1), {0, y, margin - char_width / 2, y + line_height},
			             render::font_face::code, render::text_style::single_line_far, rgba(0x2b91af), {});

			auto x = margin + char_width;
			auto used = 0;
			for (auto run = 0; used < columns - 4; ++run)
			{
				std::string text;
				const auto run_words = 1 + static_cast<int>((word + static_cast<size_t>(run)) % 4);
				for (auto k = 0; k < run_words; ++k)
				{
					text += words[word++ % words.size()];
					text += ' ';
				}
				const auto chars = static_cast<int>(text.size());
				if (used + chars > columns) break;
				const core::recti r(x, y, x + chars * char_width, y + line_height);
				dc.draw_rect(r, line == first_line + 5 ? rgba(0xe8f2fe) : rgba(0xffffff));
				dc.draw_text(text, r, render::font_face::code, render::text_style::single_line,
				             rgba(static_cast<uint32_t>(colours[static_cast<size_t>(run) % colours.size()])), {});
				x += chars * char_width;
				used += chars;
			}
		}

		dc.draw_rect({panel, 0, w, h}, rgba(0xfafafa));
		const auto paragraph_height = std::max(1, px(st, 180));
		auto py = px(st, 16) - (frame * px(st, 3)) % paragraph_height;
		for (auto p = 0; py < h; ++p, py += paragraph_height)
		{
			const auto& text = st.paragraph_words[static_cast<size_t>(p + frame / 30) % st.paragraph_words.size()];
			dc.draw_text(text, {panel + px(st, 16), py, w - px(st, 16), py + paragraph_height - px(st, 8)},
			             render::font_face::dialog, render::text_style::multiline, rgba(0x202020), {});
		}
	}

	// A grid of photographs reduced to thumbnails, icons with alpha over them, and a picture enlarged.
	void draw_images(render::draw_context& dc, const scene_state& st, const int frame)
	{
		const auto w = st.extent.cx;
		const auto h = st.extent.cy;
		dc.clear(rgba(0x202020));

		const auto cell_w = px(st, 200);
		const auto cell_h = px(st, 150);
		const auto gap = px(st, 12);
		const auto grid_right = w * 3 / 5;
		auto n = static_cast<size_t>(frame);
		for (auto y = gap; y + cell_h <= h; y += cell_h + gap)
		{
			for (auto x = gap; x + cell_w <= grid_right; x += cell_w + gap, ++n)
			{
				const core::recti cell(x, y, x + cell_w, y + cell_h);
				dc.draw_texture(st.photos[n % st.photos.size()], cell, 1.0f, render::texture_sampler::bilinear);
				const auto badge = px(st, 32);
				dc.draw_texture(st.icon,
				                {cell.right - badge - px(st, 4), cell.top + px(st, 4), cell.right - px(st, 4),
				                 cell.top + px(st, 4) + badge},
				                0.9f, render::texture_sampler::bilinear);
			}
		}

		const core::recti preview(grid_right + gap, gap, w - gap, h / 2);
		const auto fitted = core::scale_dimensions(st.large->dimensions(), preview);
		dc.draw_texture(st.large, fitted, 1.0f, render::texture_sampler::bilinear);
		dc.draw_texture(st.icon,
		                {fitted.left + px(st, 20), fitted.top + px(st, 20), fitted.left + px(st, 148),
		                 fitted.top + px(st, 148)},
		                1.0f, render::texture_sampler::bilinear);

		// An emulator's screen, its pixels enlarged whole.
		const core::recti screen(grid_right + gap, h / 2 + gap, w - gap, h - gap);
		dc.draw_texture(st.pixel_art, core::scale_dimensions(st.pixel_art->dimensions(), screen), 1.0f,
		                render::texture_sampler::point);
	}

	// Charts and a map: grid lines, polylines of series, a filled area, scatter points, pie slices and a field of
	// bordered polygons.
	void draw_vector(render::draw_context& dc, const scene_state& st, const int frame)
	{
		const auto w = st.extent.cx;
		const auto h = st.extent.cy;
		dc.clear(rgba(0xffffff));

		const core::recti chart(px(st, 60), px(st, 40), w / 2 - px(st, 20), h / 2 - px(st, 20));
		for (auto i = 0; i <= 10; ++i)
		{
			const auto gx = chart.left + chart.width() * i / 10 + 0.5;
			const auto gy = chart.top + chart.height() * i / 10 + 0.5;
			dc.draw_line({gx, static_cast<double>(chart.top)}, {gx, static_cast<double>(chart.bottom)}, rgba(0xe0e0e0),
			             1.0);
			dc.draw_line({static_cast<double>(chart.left), gy}, {static_cast<double>(chart.right), gy}, rgba(0xe0e0e0),
			             1.0);
		}

		constexpr std::array series{0x1f77b4, 0xff7f0e, 0x2ca02c, 0xd62728};
		for (size_t s = 0; s < series.size(); ++s)
		{
			std::vector<core::pointd> points;
			for (auto i = 0; i <= 200; ++i)
			{
				const auto t = i / 200.0;
				const auto v = 0.5 + 0.35 * std::sin(t * 12.0 + s * 1.3 + frame * 0.05) * std::cos(t * 3.0 + s);
				points.emplace_back(chart.left + t * chart.width(), chart.top + (1.0 - v) * chart.height());
			}
			if (s == 0)
			{
				auto area = points;
				area.emplace_back(chart.right, chart.bottom);
				area.emplace_back(chart.left, chart.bottom);
				dc.draw_polygon(area, {.fill = rgba(static_cast<uint32_t>(series[s]), 0.25f)});
			}
			dc.draw_polyline(points, rgba(static_cast<uint32_t>(series[s])), 2.0 * st.s);
		}

		rng r(7);
		for (auto i = 0; i < 80; ++i)
		{
			const auto cx = w / 2 + px(st, 40) + r.range(0, w / 2 - px(st, 80));
			const auto cy = px(st, 40) + r.range(0, h / 2 - px(st, 80));
			const auto radius = px(st, 3 + i % 6);
			dc.fill_ellipse({cx - radius, cy - radius, cx + radius, cy + radius},
			                rgba(static_cast<uint32_t>(series[static_cast<size_t>(i) % series.size()]), 0.7f));
			if (i % 4 == 0)
				dc.draw_ellipse({cx - radius - 3, cy - radius - 3, cx + radius + 3, cy + radius + 3}, rgba(0x404040),
				                1.0);
		}

		const auto pie_cx = w / 4.0;
		const auto pie_cy = h * 3 / 4.0;
		const auto pie_r = h / 5.0;
		auto angle = frame * 0.01;
		for (auto i = 0; i < 7; ++i)
		{
			const auto sweep = 6.283185307179586 * (0.05 + 0.03 * i);
			std::vector<core::pointd> slice{{pie_cx, pie_cy}};
			for (auto k = 0; k <= 32; ++k)
			{
				const auto a = angle + sweep * k / 32;
				slice.emplace_back(pie_cx + pie_r * std::cos(a), pie_cy + pie_r * std::sin(a));
			}
			dc.draw_polygon(slice, {.fill = rgba(0x305070 + static_cast<uint32_t>(i) * 0x182410),
			                        .border = rgba(0xffffff),
			                        .border_width = 2.0 * st.s});
			angle += sweep;
		}

		rng m(11);
		for (auto i = 0; i < 40; ++i)
		{
			const auto cx = w / 2.0 + m.range(px(st, 40), w / 2 - px(st, 40));
			const auto cy = h / 2.0 + m.range(px(st, 40), h / 2 - px(st, 40));
			const auto radius = (20 + m.range(0, 60)) * st.s;
			std::vector<core::pointd> region;
			for (auto k = 0; k < 20; ++k)
			{
				const auto a = 6.283185307179586 * k / 20;
				const auto rr = radius * (0.7 + 0.3 * m.unit());
				region.emplace_back(cx + rr * std::cos(a), cy + rr * std::sin(a));
			}
			dc.draw_polygon(region, {.fill = rgba(0x80a0c0 + static_cast<uint32_t>(i) * 0x030201, 0.8f),
			                         .border = rgba(0x203040),
			                         .border_width = 1.0 * st.s,
			                         .smooth = i % 3 != 0});
		}

		for (auto i = 0; i < 24; ++i)
		{
			const auto bh = (i * 37 + frame) % (h / 3);
			dc.draw_rect({w / 2 + px(st, 40) + i * px(st, 30), h - px(st, 20) - bh, w / 2 + px(st, 62) + i * px(st, 30),
			              h - px(st, 20)},
			             rgba(static_cast<uint32_t>(series[static_cast<size_t>(i) % series.size()])));
		}
	}

	// Translucent layers over a busy background: a dimmed window, a dialog with a soft shadow, toasts, a translucent
	// picture and text over all of it.
	void draw_overlay(render::draw_context& dc, const scene_state& st, const int frame)
	{
		const auto w = st.extent.cx;
		const auto h = st.extent.cy;
		dc.clear(rgba(0xe8e8e8));
		for (auto i = 0; i < 40; ++i)
		{
			const auto y = i * h / 40;
			dc.draw_rect({0, y, w, y + h / 80}, rgba(0xd0d8e0 + static_cast<uint32_t>(i % 5) * 0x050403));
			dc.draw_text(std::format("background line {} {}", i, words[static_cast<size_t>(i) % words.size()]),
			             {px(st, 20), y, w / 2, y + h / 40}, render::font_face::dialog, render::text_style::single_line,
			             rgba(0x404040), {});
		}

		dc.draw_rect({0, 0, w, h}, core::color(0.0f, 0.0f, 0.0f, 0.4f));

		const core::recti dialog(w / 4, h / 4, w * 3 / 4, h * 3 / 4);
		const auto shadow = px(st, 16);
		dc.draw_border(dialog, dialog.inflate(shadow), core::color(0.0f, 0.0f, 0.0f, 0.35f),
		               core::color(0.0f, 0.0f, 0.0f, 0.0f));
		dc.draw_rounded_rect(dialog, core::color(1.0f, 1.0f, 1.0f, 0.95f), px(st, 8));
		dc.draw_text("A dialog over everything",
		             {dialog.left + px(st, 24), dialog.top + px(st, 16), dialog.right, dialog.top + px(st, 60)},
		             render::font_face::title, render::text_style::single_line, rgba(0x202020), {});
		dc.draw_texture(st.icon,
		                {dialog.left + px(st, 24), dialog.top + px(st, 80), dialog.left + px(st, 280),
		                 dialog.top + px(st, 336)},
		                0.8f, render::texture_sampler::bilinear);
		dc.draw_text(st.paragraph_words[0],
		             {dialog.left + px(st, 300), dialog.top + px(st, 80), dialog.right - px(st, 24),
		              dialog.bottom - px(st, 24)},
		             render::font_face::dialog, render::text_style::multiline, rgba(0x303030), {});

		for (auto t = 0; t < 4; ++t)
		{
			const core::recti toast(w - px(st, 380), h - px(st, 90) * (t + 1), w - px(st, 20),
			                        h - px(st, 90) * (t + 1) + px(st, 70));
			dc.draw_rounded_rect(toast, core::color(0.1f, 0.1f, 0.1f, 0.75f), px(st, 10));
			dc.draw_text(std::format("Notification {} of frame {}", t + 1, frame), toast.inflate(-px(st, 16), 0),
			             render::font_face::dialog, render::text_style::single_line, rgba(0xffffff), {});
		}

		dc.draw_rect({w / 8, h / 8, w * 3 / 8, h * 7 / 8}, core::color(0.2f, 0.5f, 0.9f, 0.2f));
	}

	// A video frame of the window's own size uploaded as NV12 each frame and drawn whole, under a translucent
	// control bar. The frames are decoded before the clock starts, as a decode thread would have them.
	void draw_video(render::draw_context& dc, scene_state& st, const int frame)
	{
		const auto w = st.extent.cx;
		const auto h = st.extent.cy;
		st.video->update(core::const_surface_ptr(st.video_frames[static_cast<size_t>(frame) % st.video_frames.size()]));
		dc.clear(rgba(0x000000));
		dc.draw_texture(st.video, {0, 0, w, h}, 1.0f, render::texture_sampler::bilinear);

		const core::recti bar(0, h - px(st, 64), w, h);
		dc.draw_rect(bar, core::color(0.0f, 0.0f, 0.0f, 0.55f));
		dc.draw_rounded_rect({px(st, 20), bar.top + px(st, 12), w - px(st, 20), bar.top + px(st, 18)},
		                     core::color(1.0f, 1.0f, 1.0f, 0.3f), px(st, 3));
		dc.draw_rounded_rect({px(st, 20), bar.top + px(st, 12), px(st, 20) + (w - px(st, 40)) * (frame % 100) / 100,
		                      bar.top + px(st, 18)},
		                     rgba(0xe04040), px(st, 3));
		dc.draw_text(std::format("00:{:02}:{:02} / 01:30:00", frame / 60, frame % 60),
		             {px(st, 20), bar.top + px(st, 24), w / 2, h}, render::font_face::dialog,
		             render::text_style::single_line, rgba(0xffffff), {});
	}

	enum class scene_kind
	{
		chrome,
		list,
		document,
		images,
		vector,
		overlay,
		video,
		damage
	};

	struct scene_info
	{
		scene_kind kind;
		std::string_view name;
	};

	constexpr std::array scenes{scene_info{scene_kind::chrome, "chrome"},
	                            scene_info{scene_kind::list, "list"},
	                            scene_info{scene_kind::document, "document"},
	                            scene_info{scene_kind::images, "images"},
	                            scene_info{scene_kind::vector, "vector"},
	                            scene_info{scene_kind::overlay, "overlay"},
	                            scene_info{scene_kind::video, "video"},
	                            scene_info{scene_kind::damage, "damage"}};

	// The damage a hover over one toolbar button repaints.
	core::recti hover_damage(const scene_state& st, const int frame)
	{
		const auto button = frame % 16;
		const auto top = px(st, 32) + px(st, 26);
		return {px(st, 6) + button * px(st, 80) - px(st, 2), top, px(st, 6) + button * px(st, 80) + px(st, 76),
		        top + px(st, 40)};
	}

	void draw_scene(const scene_kind kind, render::draw_context& dc, scene_state& st, const int frame)
	{
		switch (kind)
		{
		case scene_kind::chrome:
		case scene_kind::damage: draw_chrome(dc, st, frame); break;
		case scene_kind::list: draw_list(dc, st, frame); break;
		case scene_kind::document: draw_document(dc, st, frame); break;
		case scene_kind::images: draw_images(dc, st, frame); break;
		case scene_kind::vector: draw_vector(dc, st, frame); break;
		case scene_kind::overlay: draw_overlay(dc, st, frame); break;
		case scene_kind::video: draw_video(dc, st, frame); break;
		}
	}

	struct result
	{
		std::string_view scene;
		core::sizei extent;
		int frames = 0;
		double median_ms = 0.0;
		double p95_ms = 0.0;
		double min_ms = 0.0;
		double record_ms = 0.0;
		double raster_ms = 0.0;
		double present_ms = 0.0;
		double layout_ms = 0.0;
		double upload_ms = 0.0;
		uint32_t threads = 0;
		bool drew = false;
	};

	// The software renderer's counters a frame's stages are read from.
	struct stage_sample
	{
		uint64_t raster_us = 0;
		uint64_t present_us = 0;
		uint64_t layout_us = 0;
		uint64_t upload_us = 0;

		static stage_sample now()
		{
			const auto& s = render::software_perf;
			return {s.raster_us.load(), s.present_us.load(), s.layout_us.load(), s.upload_us.load()};
		}
	};

	double percentile(std::vector<double> samples, const double p)
	{
		if (samples.empty()) return 0.0;
		std::ranges::sort(samples);
		const auto rank = p * static_cast<double>(samples.size() - 1);
		const auto lo = static_cast<size_t>(std::floor(rank));
		const auto hi = std::min(lo + 1, samples.size() - 1);
		return samples[lo] + (samples[hi] - samples[lo]) * (rank - static_cast<double>(lo));
	}

	// Pixels that differ from the neutral shade: something was drawn.
	bool drew_something(const render::software_present_target_ptr& target, const core::sizei extent)
	{
		const auto buffer = target->acquire_buffer(extent);
		if (!buffer.bits) return false;
		const auto grey = render::to_byte(render::scene_clear_shade);
		auto different = 0;

		for (auto y = 0; y < extent.cy; y += 7)
		{
			const auto* const row = buffer.bits + static_cast<ptrdiff_t>(y) * buffer.stride;
			for (auto x = 0; x < extent.cx; x += 7)
				if (row[x * 4] != grey || row[x * 4 + 1] != grey) ++different;
		}

		return different > 16;
	}

	// The client as a top-down 32-bit BMP, which any viewer opens and a script compares byte for byte.
	void write_bmp(const std::string& path, const render::software_present_target_ptr& target, const core::sizei extent)
	{
		const auto buffer = target->acquire_buffer(extent);
		if (!buffer.bits) return;

		const auto row_bytes = static_cast<uint32_t>(extent.cx) * 4u;
		const auto image_bytes = row_bytes * static_cast<uint32_t>(extent.cy);
		std::array<uint8_t, 54> header{};
		const auto put = [&header](const size_t at, const uint32_t v, const int bytes)
		{
			for (auto i = 0; i < bytes; ++i) header[at + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
		};
		header[0] = 'B';
		header[1] = 'M';
		put(2, 54u + image_bytes, 4);
		put(10, 54u, 4);
		put(14, 40u, 4);
		put(18, static_cast<uint32_t>(extent.cx), 4);
		put(22, static_cast<uint32_t>(-extent.cy), 4);
		put(26, 1u, 2);
		put(28, 32u, 2);
		put(34, image_bytes, 4);

		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		if (!file) return;
		file.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
		for (auto y = 0; y < extent.cy; ++y)
			file.write(reinterpret_cast<const char*>(buffer.bits + static_cast<ptrdiff_t>(y) * buffer.stride),
			           static_cast<std::streamsize>(row_bytes));
	}

	result run_scene(const scene_info& scene, const core::sizei extent, const int frames, const double budget_s,
	                 const int warmup, const std::string& dump_folder)
	{
		scene_state st;
		st.extent = extent;
		st.s = extent.cx / 1920.0;
		const auto font_size = core::round(render::default_font_size * st.s);

		const auto target = render::create_memory_present_target();
		const auto ctx = render::create_software_draw_context(render::create_text_engine(font_size), target, font_size);
		ctx->scale_metrics(st.s);

		for (auto i = 0; i < 6; ++i)
		{
			const auto t = ctx->create_texture();
			t->update(make_picture(1024 + i * 64, 768 - i * 32, static_cast<uint32_t>(i + 1), false));
			st.photos.push_back(t);
		}
		st.icon = ctx->create_texture();
		st.icon->update(make_picture(256, 256, 99, true));
		st.large = ctx->create_texture();
		st.large->update(make_picture(400, 225, 42, false));
		st.pixel_art = ctx->create_texture();
		st.pixel_art->update(make_picture(160, 100, 77, false));
		st.video = ctx->create_texture();
		if (scene.kind == scene_kind::video)
		{
			for (auto i = 0; i < 4; ++i)
			{
				auto frame = std::make_shared<core::surface>();
				frame->alloc(extent.cx & ~1, extent.cy & ~1, core::pixel_format::nv12);
				frame->color_space(core::color_space::rec709_limited);
				fill_video_frame(*frame, i * 5);
				st.video_frames.push_back(std::move(frame));
			}
		}

		rng r(5);
		for (auto p = 0; p < 12; ++p)
		{
			std::string text;
			const auto count = 60 + r.range(0, 60);
			for (auto i = 0; i < count; ++i)
			{
				if (i) text += ' ';
				text += words[r.next() % words.size()];
			}
			text += '.';
			st.paragraph_words.push_back(std::move(text));
		}

		// The buffer and the scene's first glyphs, before anything is timed.
		ctx->begin_draw(extent, font_size, {});
		draw_scene(scene.kind, *ctx, st, 0);
		ctx->render();

		std::vector<double> times;
		auto record_ms = 0.0;
		stage_sample stages_before;
		render::software_perf.threads_peak = 0;
		const auto started = std::chrono::steady_clock::now();

		for (auto frame = 1; frame <= frames + warmup; ++frame)
		{
			if (frame == warmup + 1) stages_before = stage_sample::now();
			const auto damage = scene.kind == scene_kind::damage ? hover_damage(st, frame) : core::recti{};
			const auto t0 = std::chrono::steady_clock::now();
			ctx->begin_draw(extent, font_size, damage);
			draw_scene(scene.kind, *ctx, st, frame);
			const auto recorded = std::chrono::steady_clock::now();
			ctx->render();
			const auto t1 = std::chrono::steady_clock::now();

			if (frame > warmup)
			{
				times.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
				record_ms += std::chrono::duration<double, std::milli>(recorded - t0).count();
			}
			if (frame > warmup + 4 && std::chrono::duration<double>(t1 - started).count() > budget_s) break;
		}

		result out;
		out.scene = scene.name;
		out.extent = extent;
		out.frames = static_cast<int>(times.size());
		out.median_ms = percentile(times, 0.5);
		out.p95_ms = percentile(times, 0.95);
		out.min_ms = times.empty() ? 0.0 : *std::ranges::min_element(times);
		out.drew = drew_something(target, extent);

		if (const auto timed = static_cast<double>(std::max(1, out.frames)); !times.empty())
		{
			const auto stages = stage_sample::now();
			const auto per_frame = [timed](const uint64_t us)
			{
				return static_cast<double>(us) / 1000.0 / timed;
			};
			out.record_ms = record_ms / timed;
			out.raster_ms = per_frame(stages.raster_us - stages_before.raster_us);
			out.present_ms = per_frame(stages.present_us - stages_before.present_us);
			out.layout_ms = per_frame(stages.layout_us - stages_before.layout_us);
			out.upload_ms = per_frame(stages.upload_us - stages_before.upload_us);
			out.threads = render::software_perf.threads_peak.load();
		}

		if (!dump_folder.empty())
		{
			// One frame whatever the budget, so two builds' pictures compare: the whole client, then for the repaint
			// scene a hover's damage over it.
			constexpr auto pictured = 1000;
			ctx->begin_draw(extent, font_size, {});
			draw_scene(scene.kind, *ctx, st, pictured - 1);
			ctx->render();
			ctx->begin_draw(extent, font_size,
			                scene.kind == scene_kind::damage ? hover_damage(st, pictured) : core::recti{});
			draw_scene(scene.kind, *ctx, st, pictured);
			ctx->render();
			write_bmp(std::format("{}/{}-{}x{}.bmp", dump_folder, scene.name, extent.cx, extent.cy), target, extent);
		}

		ctx->destroy();
		return out;
	}

	std::string_view architecture()
	{
#if defined(_M_X64) || defined(__x86_64__)
		return "x64";
#elif defined(_M_ARM64) || defined(__aarch64__)
		return "arm64";
#else
		return "other";
#endif
	}
}

int main(const int argc, char* argv[])
{
	core::set_app_name("LibDesktop-Render-Bench");
	std::setlocale(LC_CTYPE, "C.UTF-8");
	const platform::thread_init thread;
	platform::set_ui_thread();

	auto smoke = false;
	auto csv = false;
	auto frames = 40;
	auto budget_s = 4.0;
	std::string only;
	std::string dump_folder;
	std::vector<core::sizei> sizes{{1920, 1080}, {3840, 2160}};

	for (auto i = 1; i < argc; ++i)
	{
		const std::string_view arg(argv[i]);
		if (arg == "--smoke") smoke = true;
		else if (arg == "--csv") csv = true;
		else if (arg == "--frames" && i + 1 < argc) frames = std::max(1, std::atoi(argv[++i]));
		else if (arg == "--budget" && i + 1 < argc) budget_s = std::atof(argv[++i]);
		else if (arg == "--scene" && i + 1 < argc) only = argv[++i];
		else if (arg == "--dump" && i + 1 < argc) dump_folder = argv[++i];
		else if (arg == "--band-rows" && i + 1 < argc) render::test_set_software_band_rows(std::atoi(argv[++i]));
		else if (arg == "--size" && i + 1 < argc)
		{
			const std::string_view size(argv[++i]);
			const auto x = size.find('x');
			if (x != std::string_view::npos)
				sizes = {{std::atoi(std::string(size.substr(0, x)).c_str()),
				          std::atoi(std::string(size.substr(x + 1)).c_str())}};
		}
		else
		{
			std::fprintf(stderr,
			             "usage: %s [--smoke] [--csv] [--frames N] [--budget SECONDS] [--scene NAME] [--size WxH] "
			             "[--dump FOLDER] [--band-rows N]\n",
			             argv[0]);
			return 2;
		}
	}

	if (smoke)
	{
		sizes = {{320, 200}};
		frames = 1;
		budget_s = 0.0;
	}

	if (!csv)
		std::printf(
			"libdesktop software renderer, %.*s, %.*s kernels, %u hardware threads\n\n%-10s %-11s %6s %9s %8s %8s "
			"| %-41s\n%49s | %7s %7s %7s %7s %7s %3s\n",
			static_cast<int>(architecture().size()), architecture().data(),
			static_cast<int>(render::software_kernels().size()), render::software_kernels().data(),
			std::thread::hardware_concurrency(), "scene", "size", "frames", "median ms", "p95 ms", "min ms",
			"mean ms a frame: record (layout, upload)", "", "record", "layout", "upload", "raster", "present", "thr");
	else
		std::printf("scene,size,frames,median_ms,p95_ms,min_ms,record_ms,layout_ms,upload_ms,raster_ms,present_ms,"
		            "threads\n");

	auto failed = 0;
	for (const auto size : sizes)
	{
		for (const auto& scene : scenes)
		{
			if (!only.empty() && only != scene.name) continue;
			const auto r = run_scene(scene, size, frames, budget_s, smoke ? 0 : 2, dump_folder);
			const auto size_text = std::format("{}x{}", r.extent.cx, r.extent.cy);
			if (csv)
				std::printf("%.*s,%s,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%u\n", static_cast<int>(r.scene.size()),
				            r.scene.data(), size_text.c_str(), r.frames, r.median_ms, r.p95_ms, r.min_ms, r.record_ms,
				            r.layout_ms, r.upload_ms, r.raster_ms, r.present_ms, r.threads);
			else
				std::printf("%-10.*s %-11s %6d %9.2f %8.2f %8.2f | %7.2f %7.2f %7.2f %7.2f %7.2f %3u%s\n",
				            static_cast<int>(r.scene.size()), r.scene.data(), size_text.c_str(), r.frames, r.median_ms,
				            r.p95_ms, r.min_ms, r.record_ms, r.layout_ms, r.upload_ms, r.raster_ms, r.present_ms,
				            r.threads, r.drew ? "" : "  (drew nothing)");
			std::fflush(stdout);
			if (!r.drew || r.frames < 1) ++failed;
		}
	}

	return failed == 0 ? 0 : 1;
}
