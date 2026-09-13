// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests theme-aware panel shading, slider_row, property_tree_element, numeric_table_element,
// and audio_spectrum.

#include "libdesktop/ui.h"
#include "libdesktop/ui/audio_spectrum.h"
#include "libdesktop/ui/charts.h"
#include "libdesktop/ui/property_tree.h"
#include "libdesktop/ui/selectable_text.h"
#include "libdesktop/ui/slider_row.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

#include <algorithm>
#include <cmath>
#include <numbers>

using namespace std::literals;

namespace
{
	// No window: counts what a gesture asks to be drawn again.
	class text_test_host final : public ui::element_host
	{
	public:
		int redraws = 0;

		ui::frame& frame() const override { return ui::no_frame(); }
		ui::frame& owner() override { return ui::no_frame(); }
		void on_window_layout(render::measure_context& /*mc*/, const core::sizei /*extent*/,
		                      bool /*is_minimized*/) override
		{
		}
		void on_window_paint(render::draw_context& /*dc*/) override {}
		void track_menu(const core::recti /*bounds*/, const std::vector<ui::command_ptr>& /*commands*/) override {}
		void controller_changed() override {}
		void invalidate_element(const ui::element& /*e*/) override { ++redraws; }
		void invalidate(const ui::host_invalid /*what*/) override {}

		ui::controller_ptr controller_from_location(const core::pointi /*loc*/, ui::hit_test_context& /*ctx*/) override
		{
			return nullptr;
		}
	};

	// What the pointer gets over root at loc, root's content at the origin, once it has moved there.
	ui::controller_ptr pointer_at(text_test_host& host, ui::element& root, const core::pointi loc)
	{
		ui::hit_test_context ctx(loc, {0, 0, 1000, 1000});
		auto c = root.controller_from_location(host, loc, {}, ctx);
		if (c) c->send_event(ui::pointer_move_event{{.loc = loc}});
		return c;
	}

	void click(text_test_host& host, ui::element& root, const core::pointi loc, const platform::key_state keys = {})
	{
		const auto c = pointer_at(host, root, loc);
		if (!c) return;
		c->send_event(ui::pointer_down_event{{.loc = loc, .keys = keys}});
		c->send_event(ui::pointer_up_event{{.loc = loc, .keys = keys}});
	}
}

static void should_adapt_panel_shading_to_light_and_dark_themes()
{
	const auto saved = ui::style::colors;
	const core::scope_exit restore([saved] { ui::style::set_palette(saved); });

	auto dark = saved;
	dark.view_background = core::bgr(0x00333333);
	ui::style::set_palette(dark);
	assert_equal(false, ui::style::is_light(), "dark background is not light");
	assert_equal(true, std::abs(ui::panel_background_color().a - 0.222f) < 0.001f, "dark panel alpha stays 0.222");

	auto light = saved;
	light.view_background = core::bgr(0x00FFFFFF);
	ui::style::set_palette(light);
	assert_equal(true, ui::style::is_light(), "white background is light");
	assert_equal(true, ui::panel_background_color().a < 0.10f && ui::panel_background_color().a > 0.02f,
	             "light panel uses subtle shading");
}

static void should_clamp_and_stack_slider_row()
{
	int value = 25;
	auto changed_count = 0;
	ui::slider_row row("Horizontal perspective", value, -60, 60, [&changed_count] { ++changed_count; });

	row.edit_change("999");
	assert_equal(60, value, "typed value above max clamps to max");
	assert_equal(1, changed_count, "change callback fired");

	row.edit_change("-500");
	assert_equal(-60, value, "typed value below min clamps to min");

	int tenths = 30;
	ui::slider_row tenths_row("Hold", tenths, 1, 600, {}, {}, ui::slider_units::tenths);
	assert_equal_strict("3.0", tenths_row.edit_control().text(), "tenths formats to one decimal");
	tenths_row.edit_change("4,5");
	assert_equal(45, tenths, "decimal comma parses tenths");

	ui::test::fake_measure_context mc;
	const auto narrow = ui::layout_slider_row(mc, "A long descriptive slider label", {0, 0, 160, 0});
	assert_equal(true, narrow.stacked, "narrow width stacks label above slider");
	assert_equal(true, narrow.slider.top >= narrow.label.bottom, "slider sits below stacked label");
}

static void should_toggle_and_copy_property_tree()
{
	auto state = std::make_shared<ui::property_tree_state>();
	auto invalidated = 0;
	state->invalidate = [&invalidated] { ++invalidated; };

	std::vector<ui::property_tree_row> rows;
	{
		ui::property_tree_row group;
		group.key = "EXIF";
		group.id = "exif/root";
		group.depth = 0;
		group.container = true;
		rows.push_back(std::move(group));
	}
	{
		ui::property_tree_row leaf;
		leaf.key = "Model";
		leaf.value = "Camera X";
		leaf.shape = "ascii";
		leaf.id = "exif/model";
		leaf.depth = 1;
		rows.push_back(std::move(leaf));
	}
	{
		ui::property_tree_row prose;
		prose.key = "Description";
		prose.value = "Short preview";
		prose.detail = "Full multi-line\ndescription text";
		prose.id = "desc/main";
		prose.depth = 0;
		prose.prose = true;
		rows.push_back(std::move(prose));
	}

	ui::property_tree_element tree(std::move(rows), state);
	ui::test::fake_measure_context mc;
	const auto open_size = tree.measure(mc, 400);
	assert_equal(3_z, tree.visible_row_count(), "small container auto-expands");
	assert_equal(true, open_size.cy > 0, "measured height is positive");

	tree.toggle(0);
	assert_equal(1, invalidated, "toggling invalidates owner");
	const auto closed_size = tree.measure(mc, 400);
	assert_equal(2_z, tree.visible_row_count(), "collapsing container hides children");
	assert_equal(true, closed_size.cy < open_size.cy, "collapsed tree is shorter");

	const auto text = tree.copy_text("Metadata");
	assert_equal(true, text.find("Model: Camera X  [ascii]") != std::string::npos, "copy_text keeps shape");
	assert_equal(true, text.find("Full multi-line\ndescription text") != std::string::npos,
	             "copy_text expands prose detail");
}

static void should_select_text_and_open_its_links()
{
	auto texts = std::make_shared<ui::selectable_texts>();
	std::vector<std::string> opened;
	text_test_host host;
	ui::test::fake_measure_context mc;

	ui::selectable_text text("Visit https://example.com/x now\r\nmail mailto:me@example.com.", texts, "description");
	text.open_links_with([&opened](const std::string_view url) { opened.emplace_back(url); });
	const auto extent = text.measure(mc, 400);
	text.layout(mc, {10, 20, 10 + extent.cx, 20 + extent.cy});

	assert_equal(32, extent.cy, "each paragraph is a line of its own");
	assert_equal(2_z, text.links().size(), "a web address and a mail address are links");
	assert_equal_strict("https://example.com/x", text.links()[0].url, "a web address is a link");
	assert_equal_strict("mailto:me@example.com", text.links()[1].url, "the full stop after an address ends it");

	const auto links = text.link_bounds();
	assert_equal(true, links.size() == 2 && links[0] == core::recti(58, 20, 226, 36), "a link is where it is drawn");
	assert_equal(true, links.size() == 2 && links[1] == core::recti(50, 36, 218, 52), "a link starts its own line");

	{
		const auto c = pointer_at(host, text, {100, 28});
		assert_equal(true, c && c->cursor() == platform::cursor::link, "the pointer over a link shows that it opens");
		assert_equal(0, text.hot_link(), "the link under the pointer is underlined");
	}
	assert_equal(-1, text.hot_link(), "the underline goes with the pointer");

	click(host, text, {100, 28});
	assert_equal(1_z, opened.size(), "a click on a link opens it");
	assert_equal_strict("https://example.com/x", opened.back(), "the link clicked is the one opened");
	assert_equal(true, texts->focused, "a press gives the text the keyboard");
	assert_equal(false, texts->has_selection(), "a click selects nothing");

	{
		const auto c = pointer_at(host, text, {100, 28});
		c->send_event(ui::pointer_down_event{{.loc = {100, 28}}});
		c->send_event(ui::pointer_move_event{{.loc = {200, 28}, .captured = true}});
		assert_equal(true, c->cursor() == platform::cursor::text_select, "a drag from a link selects");
		c->send_event(ui::pointer_up_event{{.loc = {200, 28}}});
	}
	assert_equal(1_z, opened.size(), "a drag from a link opens nothing");
	assert_equal_strict("://example.co", text.selected_text(), "a drag selects from where it was pressed");

	{
		const auto c = pointer_at(host, text, {14, 28});
		c->send_event(ui::double_click_event{{.loc = {14, 28}}});
	}
	assert_equal_strict("Visit", text.selected_text(), "a double click selects the word under it");
	click(host, text, {246, 28}, {.shift = true});
	assert_equal_strict("Visit https://example.com/x n", text.selected_text(),
	                    "Shift extends a selection from where it was anchored");

	ui::test::fake_draw_context dc;
	text.render(dc, {});
	assert_equal(true, dc.drawn_text().find("mail mailto:me@example.com.") != std::string::npos, "each line is drawn");
	assert_equal(true,
	             std::ranges::any_of(dc.fills, [](const auto& f) { return f.rect.left == 10 && f.rect.top == 20; }),
	             "the selection is drawn under the text");
}

static void should_share_one_selection_among_a_panels_texts()
{
	auto texts = std::make_shared<ui::selectable_texts>();
	text_test_host host;
	ui::test::fake_measure_context mc;

	const auto made = [&](const std::string_view shown, std::string name, const int top)
	{
		auto text = std::make_unique<ui::selectable_text>(shown, texts, std::move(name));
		const auto extent = text->measure(mc, 400);
		text->layout(mc, {0, top, extent.cx, top + extent.cy});
		return text;
	};

	const auto drag = [&host](ui::selectable_text& text, const core::pointi from, const core::pointi to)
	{
		const auto c = pointer_at(host, text, from);
		c->send_event(ui::pointer_down_event{{.loc = from}});
		c->send_event(ui::pointer_move_event{{.loc = to, .captured = true}});
		c->send_event(ui::pointer_up_event{{.loc = to}});
	};

	auto title = made("A title", "title", 0);
	auto comment = made("A comment", "comment", 20);

	drag(*title, {0, 8}, {56, 8});
	assert_equal_strict("A title", title->selected_text(), "a drag over a text selects it");
	drag(*comment, {16, 28}, {72, 28});
	assert_equal_strict("comment", texts->selected_text(), "a drag over another text takes the selection there");
	assert_equal(false, title->has_selection(), "and the text it left shows none");

	comment = made("A comment", "comment", 20);
	assert_equal_strict("comment", comment->selected_text(), "a text made again keeps what was selected in it");

	assert_equal(true, texts->release(), "a press elsewhere takes the keyboard back");
	assert_equal(true, comment->has_selection(), "and leaves the selection shown");
	assert_equal(true, texts->clear(), "Escape drops the selection");
	assert_equal(false, comment->has_selection(), "and none is shown");

	comment->select_all();
	assert_equal_strict("A comment", texts->selected_text(), "Select all chooses the whole text");
	comment = made("Another comment", "comment", 20);
	assert_equal(false, comment->has_selection(), "made again with other text, it holds none of what was selected");
	assert_equal(true, texts->selected_text().empty(), "and nothing is left to copy");
}

static void should_select_and_open_links_in_property_tree_prose()
{
	auto state = std::make_shared<ui::property_tree_state>();
	std::vector<ui::property_tree_row> rows;
	{
		ui::property_tree_row prose;
		prose.key = "Description";
		prose.value = "See https://example.com";
		prose.detail = "See https://example.com";
		prose.id = "description/main";
		prose.prose = true;
		prose.open_by_default = true;
		rows.push_back(std::move(prose));
	}

	ui::property_tree_element tree(std::move(rows), state);
	ui::test::fake_measure_context mc;
	const auto extent = tree.measure(mc, 400);
	tree.layout(mc, {0, 0, 400, extent.cy});

	const auto links = tree.link_bounds();
	assert_equal(1_z, links.size(), "a link in open prose is somewhere to press");
	const auto at = links.empty() ? core::pointi{} : links.front().center();
	const auto hit = ui::selectable_text_at(tree, at, {});
	assert_equal(true, hit && hit.text->name() == "description/main", "prose is text to select, named by its row");

	text_test_host host;
	{
		// A host keeps the answer found on a row's line while the pointer stays where that answer holds: the prose
		// below must not be in it, or the pointer moving down onto the text keeps the tree's answer.
		const core::pointi on_row{10, 5};
		ui::hit_test_context ctx(on_row, {0, 0, 1000, 1000});
		const auto row = tree.controller_from_location(host, on_row, {}, ctx);
		const auto holds = row ? row->bounds().intersection(ctx.stability()) : core::recti{};
		assert_equal(true, row && holds.contains(on_row) && !holds.contains(at),
		             "the tree's answer on a row holds only until the pointer reaches its prose");
	}

	std::vector<std::string> opened;
	if (hit) hit.text->open_links_with([&opened](const std::string_view url) { opened.emplace_back(url); });
	click(host, tree, at);
	assert_equal(1_z, opened.size(), "a click on a link in prose opens it");
	assert_equal(true, state->texts && state->texts->focused, "and gives the tree's text the keyboard");
	assert_equal(true, tree.copy_text("Metadata").find("See https://example.com") != std::string::npos,
	             "copy_text still holds the prose");
}

static void should_measure_and_step_audio_spectrum()
{
	ui::audio_spectrum spectrum;
	assert_equal(true, spectrum.at_rest(), "fresh spectrum starts at rest");

	std::vector<float> stereo(ui::audio_spectrum::fft_size * 4, 0.0f);
	for (size_t i = 0; i < ui::audio_spectrum::fft_size * 2; ++i)
	{
		const auto s = static_cast<float>(std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(i) / 48000.0));
		stereo[i * 2] = s;
		stereo[i * 2 + 1] = s;
	}

	const auto used = spectrum.update_float(stereo.data(), ui::audio_spectrum::fft_size * 2, 48000, 0.0);
	assert_equal(static_cast<size_t>(ui::audio_spectrum::fft_size * 2), used, "consumes full FFT windows");

	assert_equal(true, spectrum.step(0.05, 0.016), "stepping through signal moves bars");
	assert_equal(false, spectrum.at_rest(), "active signal is not at rest");

	spectrum.clear();
	assert_equal(true, spectrum.at_rest(), "clear returns spectrum to rest");
}

static void should_rasterise_pie_and_calendar_charts_with_exact_hit_ids()
{
	ui::chart_surface pie;
	assert_equal(true, pie.prepare({120, 96}), "pie surface prepares");

	ui::pie_chart_scene scene;
	for (int i = 0; i < ui::pie_chart_segment_count; ++i)
	{
		const bool first = i < ui::pie_chart_segment_count / 2;
		scene.wedges[i] = {first ? core::rgba(255, 0, 0, 255) : core::rgba(0, 0, 255, 255),
		                   static_cast<uint16_t>(first ? ui::pie_chart_wedge_id_base : ui::pie_chart_wedge_id_base + 1),
		                   first};
	}
	scene.hole_color = core::rgba(32, 32, 32, 255);
	ui::render_pie_chart(pie, scene);

	assert_equal(static_cast<int>(ui::pie_chart_hole_id), static_cast<int>(pie.id_at({60, 48})),
	             "centre well reports hole id");
	int wedge0 = 0, wedge1 = 0;
	for (int y = 0; y < pie.extent().cy; ++y)
		for (int x = 0; x < pie.extent().cx; ++x)
		{
			const auto id = pie.id_at({x, y});
			if (id == ui::pie_chart_wedge_id_base) ++wedge0;
			else if (id == ui::pie_chart_wedge_id_base + 1) ++wedge1;
		}
	assert_equal(true, wedge0 > 100 && wedge1 > 100, "both pie wedges write hit ids");

	ui::chart_surface cal;
	assert_equal(true, cal.prepare({120, 24}), "calendar surface prepares");
	std::vector<ui::calendar_chart_cell> cells;
	for (int i = 0; i < 6; ++i)
		cells.push_back({{i * 20, 0, (i + 1) * 20, 24}, i * 2, core::rgba(100, 180, 220, 255),
		                 static_cast<uint16_t>(i + 1), i == 3});
	ui::render_calendar_chart(cal, cells, {2, 2, 2, 2});

	int hits = 0;
	for (int y = 0; y < cal.extent().cy; ++y)
		for (int x = 0; x < cal.extent().cx; ++x)
			if (cal.id_at({x, y}) != ui::chart_surface::no_id) ++hits;
	assert_equal(true, hits > 100, "calendar blocks record hit ids");
	assert_equal(0.0, ui::chart_log_height(0, 100), "log height zero for zero");
	assert_equal(1.0, ui::chart_log_height(100, 100), "log height one at max");
}

void register_ui_widgets_tests(test_registry& tests)
{
	tests.add("Should adapt panel shading to light and dark themes"s, should_adapt_panel_shading_to_light_and_dark_themes);
	tests.add("Should clamp and stack slider_row"s, should_clamp_and_stack_slider_row);
	tests.add("Should toggle and copy property_tree"s, should_toggle_and_copy_property_tree);
	tests.add("Should select text and open the links in it"s, should_select_text_and_open_its_links);
	tests.add("Should share one selection among a panel's texts"s, should_share_one_selection_among_a_panels_texts);
	tests.add("Should select and open links in property_tree prose"s,
	          should_select_and_open_links_in_property_tree_prose);
	tests.add("Should measure and step audio_spectrum"s, should_measure_and_step_audio_spectrum);
	tests.add("Should rasterise pie and calendar charts with exact hit ids"s,
	          should_rasterise_pie_and_calendar_charts_with_exact_hit_ids);
}
