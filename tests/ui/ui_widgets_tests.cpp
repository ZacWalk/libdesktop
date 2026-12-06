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
#include "libdesktop/ui/slider_row.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

#include <cmath>
#include <numbers>

using namespace std::literals;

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
	tests.add("Should measure and step audio_spectrum"s, should_measure_and_step_audio_spectrum);
	tests.add("Should rasterise pie and calendar charts with exact hit ids"s,
	          should_rasterise_pie_and_calendar_charts_with_exact_hit_ids);
}
