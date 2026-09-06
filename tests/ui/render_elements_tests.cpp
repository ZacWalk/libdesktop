// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The element tree's suite: flex layout, the scroller's track, thumb, anchors and named bands, and the
// controller an element host keeps - reused, escaped and bounded by the hit test that chose it. They
// began as Diffractor's, which keeps its own copies of them.

#include "libdesktop/ui.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/pane.h"
#include "libdesktop/ui/scroll_map.h"
#include "libdesktop/ui/table_element.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"
#include "controls_internal.h"

#include <array>
#include <format>

using namespace std::literals;

namespace
{
	// Measures nothing, so a layout test observes only the arrangement the layout code chose rather than
	// the font metrics of whichever machine ran it.
	class flex_test_measure_context final : public render::measure_context
	{
	public:
		flex_test_measure_context() { bind_measure(*this); }

		core::sizei measure_text(std::string_view /*text*/, render::font_face /*font*/, render::text_style /*style*/,
		                         int /*cx*/, int /*cy*/ = 0)
		{
			return {};
		}

		int text_line_height(render::font_face /*font*/) { return 0; }

		render::text_layout_ptr create_text_layout(render::font_face /*font*/) { return {}; }
	};

	class flex_test_element final : public ui::element
	{
		core::sizei _desired;

	public:
		mutable int measure_calls = 0;

		explicit flex_test_element(const core::sizei desired) : _desired(desired) { padding(0); }

		core::sizei measure(render::measure_context& /*mc*/, const int width_limit) const override
		{
			++measure_calls;
			return {std::min(_desired.cx, width_limit), _desired.cy};
		}
	};

	// Behaves like text: content that does not fit the width limit wraps onto a second line.
	class flex_wrapping_test_element final : public ui::element
	{
		core::sizei _desired;

	public:
		explicit flex_wrapping_test_element(const core::sizei desired) : _desired(desired) { padding(0); }

		core::sizei measure(render::measure_context& /*mc*/, const int width_limit) const override
		{
			if (width_limit >= _desired.cx) return _desired;
			return {width_limit, _desired.cy * 2};
		}
	};

	// What every host below answers alike: no window, no commands and no menus.
	class windowless_test_host : public ui::element_host
	{
	public:
		ui::frame& frame() const override { return ui::no_frame(); }
		ui::frame& owner() override { return ui::no_frame(); }

		void on_window_layout(render::measure_context& /*mc*/, const core::sizei /*extent*/,
		                      bool /*is_minimized*/) override
		{
		}
		void on_window_paint(render::draw_context& /*dc*/) override {}
		void track_menu(const core::recti /*bounds*/, const std::vector<ui::command_ptr>& /*commands*/) override {}
		void resize(const core::sizei extent) { _extent = extent; }
	};

	class scroller_test_host final : public windowless_test_host
	{
	public:
		void controller_changed() override {}
		void invalidate_element(const ui::element& /*e*/) override {}
		void invalidate(const ui::host_invalid /*what*/) override {}

		ui::controller_ptr controller_from_location(core::pointi /*loc*/, ui::hit_test_context& /*ctx*/) override
		{
			return nullptr;
		}
	};

	// A host that has never been attached, or whose window has already been destroyed. Diffractor
	// 1.27.0 shipped a startup crash of exactly this shape: a panel borrowed another view's frame only
	// when it was visible, but kept populating, counting and invalidating while hidden.
	class detached_test_host final : public windowless_test_host
	{
	public:
		int controller_requests = 0;
		int controller_changes = 0;
		int invalidations = 0;

		void controller_changed() override { ++controller_changes; }
		void invalidate_element(const ui::element& /*e*/) override { ++invalidations; }
		void invalidate(const ui::host_invalid /*what*/) override { ++invalidations; }

		ui::controller_ptr controller_from_location(const core::pointi /*loc*/, ui::hit_test_context& /*ctx*/) override
		{
			++controller_requests;
			return nullptr;
		}
	};

	struct cancellable_state
	{
		bool tracking = false;
		bool cancelled = false;
		int performed = 0;
	};

	// A gesture that guards its own completion on having been cancelled, which every controller in the
	// tree does. What is under test is whether it is still there to be asked. Its state is its host's.
	class cancellable_test_controller final : public ui::controller
	{
	public:
		cancellable_state& state;

		cancellable_test_controller(ui::element_host& host, const core::recti bounds, cancellable_state& state_in) :
			controller(host, bounds), state(state_in)
		{
		}

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const ui::pointer_down_event& e)
			{
				if (e.button == platform::pointer_button::left) state.tracking = true;
			},
			                    [this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (!state.cancelled) ++state.performed;
				state.tracking = false;
			}, [this](const ui::escape_event&) -> bool
			{
				if (!state.tracking) return false;
				state.cancelled = true;
				return true;
			});
		}
	};

	class cancelling_test_host final : public windowless_test_host
	{
	public:
		std::vector<std::unique_ptr<cancellable_state>> built;

		// Destroyed in place, it lets its gesture go before what the gesture refers to.
		~cancelling_test_host() override { reset_controller(); }

		void controller_changed() override {}
		void invalidate_element(const ui::element& /*e*/) override {}
		void invalidate(const ui::host_invalid /*what*/) override {}

		ui::controller_ptr controller_from_location(const core::pointi /*loc*/, ui::hit_test_context& /*ctx*/) override
		{
			auto& state = *built.emplace_back(std::make_unique<cancellable_state>());
			return std::make_unique<cancellable_test_controller>(*this, core::recti(0, 0, 200, 400), state);
		}
	};

	class idle_escape_test_controller final : public ui::controller
	{
	public:
		bool& escaped;

		idle_escape_test_controller(ui::element_host& host, const core::recti bounds, bool& escaped_in) :
			controller(host, bounds), escaped(escaped_in)
		{
		}

		bool on_event(const ui::controller_event& event) override
		{
			return ui::dispatch(event, [this](const ui::escape_event&) -> bool
			{
				escaped = true;
				return true;
			});
		}
	};

	class idle_escape_test_host final : public windowless_test_host
	{
	public:
		bool escaped = false;

		// Destroyed in place, it lets its gesture go before what the gesture refers to.
		~idle_escape_test_host() override { reset_controller(); }

		void controller_changed() override {}
		void invalidate_element(const ui::element& /*e*/) override {}
		void invalidate(const ui::host_invalid /*what*/) override {}

		ui::controller_ptr controller_from_location(const core::pointi /*loc*/, ui::hit_test_context& /*ctx*/) override
		{
			return std::make_unique<idle_escape_test_controller>(*this, core::recti(0, 0, 200, 400), escaped);
		}
	};

	// Answers one controller over a fixed region, having first recorded an occluder, so what the host
	// caches can be told apart from what the controller itself claims.
	class stability_test_host final : public windowless_test_host
	{
	public:
		core::recti answer_bounds{0, 0, 200, 400};
		core::recti occluder;
		int builds = 0;
		cancellable_state gesture;

		// Destroyed in place, it lets its gesture go before what the gesture refers to.
		~stability_test_host() override { reset_controller(); }

		void controller_changed() override {}
		void invalidate_element(const ui::element& /*e*/) override {}
		void invalidate(const ui::host_invalid /*what*/) override {}

		ui::controller_ptr controller_from_location(const core::pointi /*loc*/, ui::hit_test_context& ctx) override
		{
			++builds;
			ctx.occluded(occluder);
			return std::make_unique<cancellable_test_controller>(*this, answer_bounds, gesture);
		}
	};

	// An element that answers for part of itself. can_invoke is a style bit rather than a virtual, so
	// the bits are set rather than overridden.
	class invoke_counting_element final : public ui::element
	{
	public:
		int invokes = 0;

		invoke_counting_element()
		{
			bounds = core::recti(0, 0, 100, 100);
			is_visible(true);
			set_style_bit(ui::element_style::can_invoke, true);
		}

		void dispatch_event(const ui::element_event& event) override
		{
			if (event.type == ui::element_event_type::invoke) ++invokes;
		}

		ui::controller_ptr controller_from_location(ui::element_host& host, const core::pointi loc,
		                                            const core::pointi element_offset,
		                                            ui::hit_test_context& ctx) override
		{
			return ui::default_controller_from_location(*this, host, loc, element_offset, ctx);
		}
	};

	// Holds one element and moves it, as a scrolled panel moves what it holds; answers no pointer itself.
	class holding_element final : public ui::element
	{
	public:
		ui::element_ptr held;
		core::pointi moved;

		void visit_children(core::function_ref<void(ui::element&)> visit) const override
		{
			if (held) visit(*held);
		}

		core::pointi children_offset() const override { return moved; }
	};
}

static void should_layout_flex_elements()
{
	using namespace ui;

	flex_test_measure_context mc;
	auto first = std::make_unique<flex_test_element>(core::sizei{40, 10});
	auto second = std::make_unique<flex_test_element>(core::sizei{40, 20});
	auto third = std::make_unique<flex_test_element>(core::sizei{40, 15});
	const std::vector<element*> wrapping{first.get(), second.get(), third.get()};
	const auto wrapped = calc_flex_layout(wrapping, mc, {100, 0}, {});
	assert_equal(5, wrapped.layout_bounds[0].top, "short item is centered on first flex line");
	assert_equal(0, wrapped.layout_bounds[1].top, "second item remains on first flex line");
	assert_equal(20, wrapped.layout_bounds[2].top, "third item wraps to second flex line");
	assert_equal(35, wrapped.extent.cy, "wrapped flex extent");

	first->flex.grow = 1.0f;
	second->flex.grow = 1.0f;
	const std::vector<element*> growing{first.get(), second.get()};
	const auto grown = calc_flex_layout(growing, mc, {100, 0}, {});
	assert_equal(50, grown.layout_bounds[0].width(), "first flex item shares free space");
	assert_equal(50, grown.layout_bounds[1].width(), "second flex item shares free space");

	first->flex.grow = 0.0f;
	second->flex.grow = 0.0f;
	second->flex.main_start_auto = true;
	const auto justified = calc_flex_layout(growing, mc, {100, 0}, {});
	assert_equal(60, justified.layout_bounds[1].left, "auto margin right aligns trailing flex item");

	second->is_visible(false);
	const auto hidden = calc_flex_layout(growing, mc, {100, 0}, {});
	assert_equal(40, hidden.extent.cx, "hidden flex item consumes no space");
	assert_equal(true, hidden.layout_bounds[1] == core::recti{}, "hidden flex item has empty bounds");

	second->is_visible(true);
	first->flex.shrink = 1.0f;
	second->flex.shrink = 1.0f;
	first->flex.basis = 60;
	second->flex.basis = 60;
	first->flex.min_size.cx = 55;
	second->flex.min_size.cx = 40;
	flex_container_layout no_wrap;
	no_wrap.wrap = flex_wrap::no_wrap;
	const auto shrunk = calc_flex_layout(growing, mc, {100, 0}, no_wrap);
	assert_equal(55, shrunk.layout_bounds[0].width(), "flex shrink respects first minimum");
	assert_equal(45, shrunk.layout_bounds[1].width(), "flex shrink redistributes after minimum");

	auto column_first = std::make_unique<flex_test_element>(core::sizei{30, 10});
	auto column_second = std::make_unique<flex_test_element>(core::sizei{40, 20});
	const std::vector<element*> column_elements{column_first.get(), column_second.get()};
	flex_container_layout column;
	column.direction = flex_direction::column;
	column.wrap = flex_wrap::no_wrap;
	const auto measured_column = calc_flex_layout(column_elements, mc, {100, -1}, column);
	assert_equal(30, measured_column.extent.cy, "unconstrained flex column measures intrinsic height");
	assert_equal(10, measured_column.layout_bounds[1].top, "unconstrained flex column stacks items");

	mc.padding2 = 8;
	auto divider = std::make_unique<divider_element>();
	divider->padding(0);
	const std::vector<element*> divided_column{divider.get(), column_second.get()};
	const auto fixed_height_divider = calc_flex_layout(divided_column, mc, {100, 100}, column);
	assert_equal(8, fixed_height_divider.layout_bounds[0].height(),
	             "column divider keeps its intrinsic height instead of consuming free space");
	assert_equal(8, fixed_height_divider.layout_bounds[1].top,
	             "control after a column divider remains adjacent and visible");
	mc.padding2 = 0;

	column_first->flex.break_after = true;
	const auto broken_column = calc_flex_layout(column_elements, mc, {100, -1}, column);
	assert_equal(30, broken_column.layout_bounds[1].left,
	             "explicit break creates a new column when automatic wrapping is disabled");

	column_first->flex.break_after = false;
	column_first->flex.align_self = flex_align::stretch;
	column.padding = {5, 7};
	const auto padded_column = calc_flex_layout(column_elements, mc, {100, -1}, column);
	assert_equal(5, padded_column.layout_bounds[0].left, "column padding offsets the first item");
	assert_equal(90, padded_column.layout_bounds[0].width(), "explicit stretch fills the column cross axis");
	assert_equal(44, padded_column.extent.cy, "column padding contributes to intrinsic extent");

	mc.scale_factor = 2.0;
	const auto scaled_padded_column = calc_flex_layout(column_elements, mc, {200, -1}, column);
	assert_equal(10, scaled_padded_column.layout_bounds[0].left, "flex padding scales from logical units");
	assert_equal(58, scaled_padded_column.extent.cy, "scaled flex padding contributes once to intrinsic extent");
	mc.scale_factor = 1.0;

	const auto applied_extent = layout_flex_elements(column_elements, mc, {10, 20, 110, 80}, column);
	assert_equal(15, column_first->bounds.left, "applied flex layout offsets child bounds");
	assert_equal(padded_column.extent.cy, applied_extent.cy, "applied flex layout returns content extent");

	column.padding = {};
	column.justify = flex_justify::center;
	const auto centered_column = calc_flex_layout(column_elements, mc, {100, 100}, column);
	assert_equal(35, centered_column.layout_bounds[0].top, "flex column centers intrinsic content vertically");

	column.justify = flex_justify::start;
	column_first->flex.align_self = flex_align::automatic;
	column_first->flex = column_first->flex | flex_item::media;
	column_first->flex.basis = 100;
	const auto shrunk_column = calc_flex_layout(column_elements, mc, {100, 100}, column);
	assert_equal(80, shrunk_column.layout_bounds[0].height(), "flex column shrinks media to fit trailing controls");
	assert_equal(80, shrunk_column.layout_bounds[1].top, "trailing control remains visible after media shrink");

	auto fixed = std::make_unique<flex_test_element>(core::sizei{30, 10});
	auto flexible_first = std::make_unique<flex_test_element>(core::sizei{40, 10});
	auto flexible_second = std::make_unique<flex_test_element>(core::sizei{40, 10});
	fixed->flex.basis = 30;
	fixed->flex.shrink = 1.0f;
	flexible_first->flex.basis = 0;
	flexible_first->flex.grow = 1.0f;
	flexible_second->flex.basis = 0;
	flexible_second->flex.grow = 1.0f;
	flex_container_layout columns;
	columns.wrap = flex_wrap::no_wrap;
	columns.gap.cx = 5;
	const auto column_row = calc_flex_layout(std::vector<element*>{fixed.get(), flexible_first.get(),
	                                                               flexible_second.get()},
	                                         mc, {100, -1}, columns);
	assert_equal(30, column_row.layout_bounds[0].width(), "fixed flex column keeps its basis");
	assert_equal(30, column_row.layout_bounds[1].width(), "first flexible column shares remaining width");
	assert_equal(30, column_row.layout_bounds[2].width(), "second flexible column shares remaining width");

	auto capped = std::make_unique<flex_wrapping_test_element>(core::sizei{40, 10});
	capped->flex.max_size.cx = 25;
	capped->flex.align_self = flex_align::center;
	const std::vector<element*> capped_elements{capped.get()};
	const auto capped_column = calc_flex_layout(capped_elements, mc, {100, -1}, column);
	assert_equal(25, capped_column.layout_bounds[0].width(), "column item is capped by its maximum width");
	assert_equal(20, capped_column.extent.cy, "column item measures inside its maximum width");

	const auto capped_row = calc_flex_layout(capped_elements, mc, {100, -1}, {});
	assert_equal(25, capped_row.layout_bounds[0].width(), "row item is capped by its maximum width");
	assert_equal(20, capped_row.extent.cy, "row item measures inside its maximum width");

	auto padded_first = std::make_unique<flex_test_element>(core::sizei{20, 10});
	auto padded_second = std::make_unique<flex_test_element>(core::sizei{20, 10});
	flex_container_layout centered_row;
	centered_row.wrap = flex_wrap::no_wrap;
	centered_row.justify = flex_justify::center;
	centered_row.padding = {10, 0};
	const auto centered = calc_flex_layout(std::vector<element*>{padded_first.get(), padded_second.get()}, mc,
	                                       {100, -1}, centered_row);
	assert_equal(30, centered.layout_bounds[0].left, "centred line keeps the container's leading padding");
	assert_equal(100, centered.extent.cx, "a justified line reports the whole main axis it positions within");

	auto capped_cross = std::make_unique<flex_test_element>(core::sizei{20, 10});
	capped_cross->flex.align_self = flex_align::stretch;
	capped_cross->flex.max_size.cy = 12;
	auto tall = std::make_unique<flex_test_element>(core::sizei{20, 40});
	flex_container_layout stretch_row;
	stretch_row.wrap = flex_wrap::no_wrap;
	const auto stretched = calc_flex_layout(std::vector<element*>{capped_cross.get(), tall.get()}, mc, {100, -1},
	                                        stretch_row);
	assert_equal(12, stretched.layout_bounds[0].height(), "stretch respects the item's maximum cross size");

	auto only_child = std::make_unique<flex_test_element>(core::sizei{20, 10});
	only_child->is_visible(false);
	flex_container_layout hidden_column;
	hidden_column.direction = flex_direction::column;
	hidden_column.padding = {10, 10};
	const auto nothing_visible = calc_flex_layout(std::vector<element*>{only_child.get()}, mc, {100, -1},
	                                              hidden_column);
	assert_equal(0, nothing_visible.extent.cx, "a container with nothing visible occupies no width");
	assert_equal(0, nothing_visible.extent.cy, "a container with nothing visible occupies no height");
}

static void should_preserve_view_scroller_anchor_across_layout()
{
	ui::scroller scroller;
	constexpr core::recti client_bounds(0, 0, 100, 200);
	constexpr core::recti scroll_bounds(90, 0, 100, 200);
	const auto element = std::make_unique<ui::text_element>("anchor");
	element->bounds = {0, 350, 100, 450};

	scroller.layout({100, 1000}, client_bounds, scroll_bounds);
	scroller.scroll_offset({0, 300});
	const auto anchor = scroller.capture_anchor(element.get());
	assert_equal(50, anchor.device_top, "scroll anchor captures device position");

	element->bounds = {0, 500, 100, 600};
	scroller.layout({100, 1200}, client_bounds, scroll_bounds);
	assert_equal(450, scroller.anchor_offset(anchor, element.get()), "current element preserves device position");
	assert_equal(375, scroller.anchor_offset(anchor, nullptr), "replaced element preserves scroll ratio");
	const auto other = std::make_unique<ui::text_element>("other");
	other->bounds = element->bounds;
	assert_equal(375, scroller.anchor_offset(anchor, other.get()),
	             "another element where the anchored one was is not taken for it");

	scroller.scroll_offset({0, 0});
	const auto top_anchor = scroller.capture_anchor(element.get());
	element->bounds = {0, 700, 100, 800};
	assert_equal(0, scroller.anchor_offset(top_anchor, element.get()), "top remains top after layout");
}

static void should_map_the_view_scroller_track_to_the_list()
{
	ui::scroller scroller;
	constexpr core::recti client_bounds(0, 0, 100, 200);
	constexpr core::recti scroll_bounds(90, 0, 100, 200);
	scroller.layout({100, 1000}, client_bounds, scroll_bounds);

	// The section bands are placed with logical_to_scrollbar_pos, so it must land on the track the
	// thumb actually travels rather than on the client height.
	const auto track = scroller.track_bounds();
	assert_equal(true, track == core::recti(90, 2, 100, 198), "scroll track excludes its own edge inset");
	assert_equal(track.height(), scroller.logical_to_scrollbar_pos(1000), "list end maps to track end");
	assert_equal(1000, scroller.scrollbar_pos_to_logical(track.bottom), "track end maps to list end");
	assert_equal(0, scroller.scrollbar_pos_to_logical(track.top), "track start maps to list start");
}

static void should_drag_view_scroller_thumb_from_grab_point()
{
	ui::scroller scroller;
	scroller.layout({100, 1000}, core::recti(0, 0, 100, 200), core::recti(90, 0, 100, 200));
	scroller.scroll_offset({0, 400});

	const auto track = scroller.track_bounds();
	const auto thumb = scroller.thumb_bounds();

	assert_equal(track.top + scroller.logical_to_scrollbar_pos(400), scroller.thumb_origin(),
	             "thumb origin follows the scroll position");
	assert_equal(true, thumb.top <= scroller.thumb_origin() && thumb.bottom > scroller.thumb_origin(),
	             "painted thumb covers its origin");

	// A drag holds the point it grabbed: releasing without moving must leave the thumb where it
	// was, rather than re-centring it on the cursor as an unheld press on bare track does.
	scroller_test_host host;
	const auto grab = scroller.thumb_origin() + 3;
	ui::scroll_controller held(host, scroller, scroller.scroll_bounds());
	held.send_event(ui::pointer_down_event{{.loc = {95, grab}}});
	held.send_event(ui::pointer_up_event{{.loc = {95, grab}}});
	assert_equal(400, scroller.scroll_offset().y, "grabbing the thumb does not move it");

	const auto expected = scroller.scrollbar_pos_to_logical(scroller.thumb_origin() + 10);
	ui::scroll_controller dragged(host, scroller, scroller.scroll_bounds());
	dragged.send_event(ui::pointer_down_event{{.loc = {95, grab}}});
	dragged.send_event(ui::pointer_move_event{{.loc = {95, grab + 10}}});
	dragged.send_event(ui::pointer_up_event{{.loc = {95, grab + 10}}});
	assert_equal(expected, scroller.scroll_offset().y, "grab offset is preserved while dragging");
}

static void should_close_view_scroller_bands_over_track()
{
	ui::scroller scroller;
	scroller.layout({100, 1000}, core::recti(0, 0, 100, 200), core::recti(90, 0, 100, 200));
	scroller.sections({{"a", icon_index{}, 400}, {"b", icon_index{}, 700}});

	const auto track_height = scroller.track_bounds().height();
	std::vector<std::pair<int, int>> bands;
	auto labelled = 0;

	scroller.for_each_band([&](const int top, const int bottom, const ui::scroller_section* so)
	{
		bands.emplace_back(top, bottom);
		if (so) ++labelled;
	});

	assert_equal(3u, static_cast<unsigned>(bands.size()), "sections plus a closing band");
	assert_equal(2, labelled, "only the sections carry labels");
	assert_equal(0, bands.front().first, "bands start at the track");
	assert_equal(track_height, bands.back().second, "bands close off the track");
}

// A list's runs name the bands of its scroll bar: runs named alike are one band, a run too short to see folds into the
// band that follows, which the run filling most of it names, and the last band ends where the list does. A name wider
// than the bar ends in an ellipsis.
static void should_name_scroll_bar_bands_after_a_lists_runs()
{
	ui::scroller scroller;
	scroller.layout({100, 1000}, core::recti(0, 0, 100, 200), core::recti(60, 0, 100, 204));
	const auto names = [&scroller]
	{
		std::string result;
		for (const auto& s : scroller.sections()) result += std::format("{}@{} ", s.text, s.y);
		return result;
	};

	const std::vector<ui::scroller_run> runs{{"2024", {}, 0},   {"2024", {}, 300}, {"2023", {}, 500},
	                                         {"2022", {}, 520}, {"2021", {}, 560}, {"2020", {}, 900}};
	scroller.sections_from_runs(runs, 1000);
	assert_equal_strict("2024@500 2022@560 2021@900 2020@1000 "s, names(),
	                    "a year over two runs is one band, and a short year folds into the band named by the longest");

	scroller.sections_from_runs({}, 1000);
	assert_equal(true, scroller.sections().empty(), "a list with no runs has no named bands");

	const auto name = "Suggested faces"sv;
	const auto ellipsis = "\xE2\x80\xA6"sv;
	scroller.sections({{std::string(name), icon_index{}, 1000}});
	ui::test::fake_draw_context dc;
	scroller.draw_scroll(dc);
	std::string_view label;
	for (const auto& t : dc.texts)
	{
		if (t.text.ends_with(ellipsis)) label = t.text;
	}
	assert_equal(true,
	             label.size() > ellipsis.size() && name.starts_with(label.substr(0, label.size() - ellipsis.size())),
	             "a name wider than the bar ends in an ellipsis");
}

// A band's name of several words wraps where the band is tall enough for every line, so a bar need only be as wide as
// the widest word; a band with height for one line still ends the name in an ellipsis.
static void should_wrap_scroll_bar_band_names_where_there_is_room()
{
	ui::scroller scroller;
	// A bar whose bands are 80 across: room for "Suggested", at 8 a character, but not "Suggested faces".
	scroller.layout({100, 1000}, core::recti(0, 0, 100, 200), core::recti(18, 0, 100, 204));
	scroller.sections({{"Suggested faces", icon_index{}, 900}, {"Similar faces", icon_index{}, 1000}});
	ui::test::fake_draw_context dc;
	scroller.draw_scroll(dc);

	std::vector<std::string> drawn;
	for (const auto& t : dc.texts)
		if (!t.text.empty()) drawn.push_back(t.text);
	const auto has = [&drawn](const std::string_view text)
	{
		return std::ranges::find(drawn, text) != drawn.end();
	};
	assert_equal(true, has("Suggested") && has("faces"), "a tall band's name wraps at its words");
	assert_equal(true,
	             std::ranges::any_of(drawn, [](const std::string& t)
	{ return t.starts_with("Simil") && t.ends_with("\xE2\x80\xA6"); }),
	             "a band a line tall ends its name in an ellipsis");
}

static void should_draw_the_scroll_map_behind_the_section_labels()
{
	class ordered_draw final : public ui::test::recording_draw_context
	{
	public:
		std::vector<std::string> layers;

		ordered_draw() { set_command_observer(this, &ordered_draw::observe); }

	private:
		static void observe(void* state, const render::draw_list& list, const size_t index)
		{
			auto& self = *static_cast<ordered_draw*>(state);
			self.record_texture_command(list, index);
			const auto& cmd = list.cmds[index];
			if (cmd.op == render::draw_op::texture_rect) self.layers.emplace_back("map");
			else if (cmd.op == render::draw_op::text) self.layers.emplace_back(list.text_of(cmd));
		}
	};
	ui::scroller scroller;
	scroller.layout({100, 1000}, {0, 0, 100, 200}, {52, 0, 100, 200});
	scroller.sections({{"2026", {}, 1000}});
	const auto track = scroller.track_bounds();
	ui::scroll_map map;
	map.reset(track.extent());
	map.plot({25, 490}, {100, 1000}, core::rgba(100, 100, 100));
	ordered_draw draw;
	scroller.draw_scroll(draw, &map);

	assert_equal(true, draw.layers == std::vector<std::string>{"map", "2026"},
	             "section text is painted above the thumbnail map");
	assert_equal(true, draw.textures.size() == 1 && draw.textures.front().bounds == track,
	             "the map draws at physical track size without being stretched");
}

// A minimap paints each entry of a list as a block of one grey where it lies, leaving the pixel left of it and the one
// below it empty, so a row of thumbnails, and the rows, read as so many rather than as one block.
static void should_paint_a_lists_entries_into_a_scroll_map_as_blocks()
{
	constexpr core::color32 ink = 0xff505050u;
	ui::scroll_map map;
	map.reset({40, 30});
	// A list a hundred across and four hundred down: two entries side by side across its top, each half of it across
	// and a quarter down, and one below the first.
	map.block(core::recti(0, 0, 50, 100), {100, 400}, ink);
	map.block(core::recti(50, 0, 100, 100), {100, 400}, ink);
	map.block(core::recti(0, 100, 50, 200), {100, 400}, ink);
	assert_equal(ink, map.row(4)[10], "an entry is painted where it lies in the list");
	assert_equal(0u, map.row(4)[0], "but for the pixel left of it");
	assert_equal(0u, map.row(4)[20], "which keeps it apart from the entry beside it");
	assert_equal(ink, map.row(4)[21], "painted from there");
	assert_equal(0u, map.row(6)[10], "and for the row below it");
	assert_equal(ink, map.row(7)[10], "which keeps it apart from the row below");
	map.block(core::recti(0, 200, 1, 201), {100, 400}, ink);
	assert_equal(ink, map.row(15)[0], "an entry smaller than a pixel still takes one");
	map.block(core::recti(0, 300, 4, 340), {100, 400}, ink);
	assert_equal(ink, map.row(23)[0], "and one too narrow to spare a pixel keeps the one it has");

	// A guide to the list, never as bright as it: a grey from the list's background part of the way to its text, on a
	// dark list and a light one alike.
	const auto dark = core::get_g(ui::scroll_map::entry_ink(core::rgba(30, 30, 30), core::rgba(220, 220, 220)));
	const auto light = core::get_g(ui::scroll_map::entry_ink(core::rgba(240, 240, 240), core::rgba(20, 20, 20)));
	assert_equal(true, dark > 30 && dark < 125,
	             "on a dark list the entries are lighter than it, but well short of its text");
	assert_equal(true, light < 240 && light > 130, "and on a light one darker, but well short of its text");
}

// A minimap is a guide to the list rather than a picture of it: on one backdrop, the entries' blocks are crossed by a
// line where each run of the list starts - fainter where no band starts with it, and none so close to another that
// they would read as a texture - each band's name is centred on a faint dark band across the map just below the line
// its band starts at, and a faint window, framed, over the part of the list on screen takes the thumb's place, with
// nothing dimmed.
static void should_draw_a_minimap_as_a_guide_to_the_list()
{
	class ordered_draw final : public ui::test::recording_draw_context
	{
	public:
		core::recti track;
		core::recti window;
		std::vector<std::string> layers;
		std::vector<std::pair<int, float>> dividers;
		std::vector<rect_fill> headings;
		int frame_edges = 0;

		ordered_draw() { set_command_observer(this, &ordered_draw::observe); }

	private:
		static void observe(void* state, const render::draw_list& list, const size_t index)
		{
			auto& self = *static_cast<ordered_draw*>(state);
			self.record_texture_command(list, index);
			const auto& cmd = list.cmds[index];
			if (cmd.op == render::draw_op::texture_rect)
			{
				self.layers.emplace_back("map");
			}
			else if (cmd.op == render::draw_op::rounded_rect)
			{
				if (cmd.p.shape.rect == self.track) self.layers.emplace_back("backdrop");
			}
			else if (cmd.op == render::draw_op::fill_rect)
			{
				const auto bounds = cmd.p.shape.rect;
				const auto color = cmd.p.shape.color;
				const auto on_window = bounds.left >= self.window.left && bounds.right <= self.window.right &&
				                       bounds.top >= self.window.top && bounds.bottom <= self.window.bottom;
				if (bounds == self.window) self.layers.emplace_back("window");
				else if (on_window && !self.layers.empty() &&
				         (self.layers.back() == "window" || self.layers.back() == "frame"))
				{
					if (self.layers.back() == "window") self.layers.emplace_back("frame");
					++self.frame_edges;
				}
				else if (bounds.left == self.track.left && bounds.right == self.track.right && bounds.height() == 1)
				{
					self.layers.emplace_back("divider");
					self.dividers.emplace_back(bounds.top, color.a);
				}
				else if (bounds.left == self.track.left && bounds.right == self.track.right && bounds != self.track)
				{
					self.layers.emplace_back("heading");
					self.headings.push_back({bounds, color});
				}
			}
			else if (cmd.op == render::draw_op::text)
			{
				self.layers.emplace_back(list.text_of(cmd));
			}
		}
	};
	ui::scroller scroller;
	scroller.minimap = true;
	scroller.layout({100, 1000}, {0, 0, 100, 200}, {12, 0, 100, 200});
	// A year of months, the last with a run of its own just after it starts, then another year.
	const std::array<ui::scroller_run, 4> runs{
		{{"2025", {}, 0}, {"2025", {}, 300}, {"2026", {}, 500}, {"2026", {}, 505}}};
	scroller.sections_from_runs(runs, 1000);
	ui::scroll_map map;
	ordered_draw draw;
	draw.track = scroller.track_bounds();
	map.reset(draw.track.extent());
	const auto thumb = scroller.thumb_bounds();
	draw.window = {draw.track.left, thumb.top, draw.track.right, thumb.bottom};
	scroller.draw_scroll(draw, &map);

	assert_equal(true,
	             draw.layers == std::vector<std::string>{"backdrop", "map", "divider", "divider", "heading", "2025",
	                                                     "heading", "2026", "window", "frame"},
	             "the map is drawn whole on its backdrop, the lines and names over it and the window over all");
	assert_equal(4, draw.frame_edges, "a frame round the window keeps it plain to see");
	const auto month = draw.track.top + scroller.logical_to_scrollbar_pos(300);
	const auto year = draw.track.top + scroller.logical_to_scrollbar_pos(500);
	assert_equal(true,
	             draw.dividers.size() == 2 && draw.dividers[0].first == month && draw.dividers[1].first == year &&
	                 draw.dividers[0].second < draw.dividers[1].second,
	             "a line crosses the map where each run starts, fainter where no band starts with it, and none just "
	             "after another");
	const auto label = [&draw](const std::string_view text)
	{
		const auto found = std::ranges::find(draw.texts, std::string(text),
		                                     &ui::test::fake_draw_context::text_draw::text);
		return found == draw.texts.end() ? core::recti{} : found->clip;
	};
	const auto line_height = draw.text_line_height(render::font_face::dialog);
	const auto centred = [&draw](const core::recti bounds)
	{
		return bounds.left - draw.track.left == draw.track.right - bounds.right && bounds.left > draw.track.left;
	};
	assert_equal(true,
	             draw.headings.size() == 2 && draw.headings[0].rect.top == draw.track.top &&
	                 draw.headings[1].rect.top == year + 1 &&
	                 std::ranges::all_of(draw.headings, [line_height](const ui::test::fake_draw_context::rect_fill& h)
	{ return h.rect.height() == line_height && h.color.r == 0.0f && h.color.a > 0.0f && h.color.a < 0.4f; }),
	             "each band starts with a faint dark band right across the map, a line tall, just below its line");
	assert_equal(true,
	             label("2025").top == draw.headings[0].rect.top && centred(label("2025")) &&
	                 label("2026").top == draw.headings[1].rect.top && centred(label("2026")),
	             "with the band's name centred on it");
	const auto window = std::ranges::find(draw.fills, draw.window, &ui::test::fake_draw_context::rect_fill::rect);
	assert_equal(true, window != draw.fills.end() && window->color.a < 0.2f,
	             "the part of the list on screen is a faint window over the map");
	assert_equal(true,
	             std::ranges::none_of(draw.fills,
	                                  [&draw](const ui::test::fake_draw_context::rect_fill& fill)
	{
		return fill.rect.left == draw.track.left && fill.rect.right == draw.track.right && fill.rect.height() > 1 &&
		       fill.rect != draw.track && fill.rect != draw.window &&
		       std::ranges::find(draw.headings, fill.rect, &ui::test::fake_draw_context::rect_fill::rect) ==
		           draw.headings.end();
	}),
	             "and nothing else covers the map: the rest of the list is not dimmed");
}

// A minimap draws the list at one scale: its track is no longer than the list drawn to the bar's width, so an entry is
// no taller for its width on the map than it is in the list, and a short list's map ends short of the bar's foot, its
// window and its marks with it; a list too long for that fills the bar, its map flatter than the list, never taller.
static void should_keep_a_lists_proportions_on_a_minimap()
{
	ui::scroller scroller;
	scroller.minimap = true;
	// A list 200 across and 1000 down, 400 of it on screen, beside a bar 20 across: the list at a tenth of its size.
	scroller.layout({200, 1000}, {0, 0, 200, 400}, {200, 0, 220, 404});
	const auto track = scroller.track_bounds();
	assert_equal(true, track == core::recti(200, 2, 220, 102),
	             "a short list's map is the list at the bar's scale, ending short of the bar's foot");

	ui::scroll_map map;
	map.reset(track.extent());
	constexpr core::color32 ink = 0xff505050u;
	map.block({0, 0, 100, 100}, scroller.scroll_extent(), ink);
	auto left = map.extent().cx;
	auto top = map.extent().cy;
	auto right = 0;
	auto bottom = 0;
	for (auto y = 0; y < map.extent().cy; ++y)
	{
		for (auto x = 0; x < map.extent().cx; ++x)
		{
			if (map.row(y)[x] != ink) continue;
			left = std::min(left, x);
			top = std::min(top, y);
			right = std::max(right, x + 1);
			bottom = std::max(bottom, y + 1);
		}
	}
	assert_equal(true, right - left == 9 && bottom - top == 9,
	             "a square entry is a square on the map, a pixel clear of the next each way");

	const auto thumb = scroller.thumb_bounds();
	assert_equal(true, thumb.top >= track.top && thumb.bottom <= track.bottom && thumb.height() <= 42,
	             "the window over the part on screen is on the map, at its scale");
	assert_equal(1000, scroller.scrollbar_pos_to_logical(track.bottom), "and the map's foot is the list's end");
	constexpr auto mark_color = core::rgba(0, 120, 215);
	scroller.marks({900}, mark_color);
	ui::test::recording_draw_context draw;
	scroller.draw_scroll(draw, &map);
	const auto mark = std::ranges::find(draw.fills, core::color(mark_color, 1.0f),
	                                    &ui::test::fake_draw_context::rect_fill::color);
	assert_equal(true, mark != draw.fills.end() && mark->rect.top > track.top + 80 && mark->rect.bottom <= track.bottom,
	             "a mark lies on the map where what it marks lies in the list");

	scroller.layout({200, 10000}, {0, 0, 200, 400}, {200, 0, 220, 404});
	assert_equal(true, scroller.track_bounds() == core::recti(200, 2, 220, 402),
	             "a list too long for the bar at its scale fills the bar, its map flatter than the list");
	scroller.minimap = false;
	scroller.layout({200, 1000}, {0, 0, 200, 400}, {200, 0, 220, 404});
	assert_equal(true, scroller.track_bounds() == core::recti(200, 2, 220, 402),
	             "and a plain scroll bar's track is the bar's length, whatever the list");
}

// A minimap bar grows and shrinks with its list, a twentieth of it, from room for a band's name to 48 points; and wider,
// to twice that, where thumbnails sit so many abreast that the map would give each fewer than its two pixels.
static void should_size_a_minimap_bar_to_its_list()
{
	assert_equal(40, ui::scroller::minimap_width(800, 100, 30, 1.0), "a minimap bar is a twentieth of its list");
	assert_equal(30, ui::scroller::minimap_width(400, 100, 30, 1.0), "never too narrow for a band's name");
	assert_equal(48, ui::scroller::minimap_width(1600, 100, 30, 1.0), "nor wider than 48 points");
	assert_equal(72, ui::scroller::minimap_width(2400, 150, 30, 1.5), "at the screen's scale");
	assert_equal(64, ui::scroller::minimap_width(1600, 50, 30, 1.0),
	             "but wide enough for two pixels for each thumbnail abreast");
	assert_equal(96, ui::scroller::minimap_width(4000, 20, 30, 1.0), "to twice as wide at most");
}

static void should_survive_a_host_with_no_window()
{
	detached_test_host host;
	host.resize({200, 400});

	// Every entry point element_host offers, in the order a real pointer session reaches them. Each
	// one uses frame() unconditionally, which answers ui::no_frame() where there is no window.
	host.send_event(ui::pointer_move_event{{.loc = {10, 10}, .captured = false}});
	host.send_event(ui::pointer_down_event{{.loc = {10, 10}}});
	host.send_event(ui::pointer_up_event{{.loc = {10, 10}}});
	host.send_event(ui::pointer_down_event{{.loc = {10, 10}, .button = platform::pointer_button::middle}});
	host.send_event(ui::pointer_up_event{{.loc = {10, 10}, .button = platform::pointer_button::middle}});
	host.send_event(ui::double_click_event{{.loc = {10, 10}}});
	host.send_event(ui::pointer_leave_event{{.loc = {10, 10}}});
	host.update_cursor();
	host.show_cursor(false);
	ui::element dummy;
	host.invalidate_element(dummy);

	assert_equal(false, host.escape_controller(), "nothing to escape without a controller");
	assert_equal(false, host.key_down_controller(platform::key::a, {}), "no controller claims a key");
	assert_equal(true, host.controller_requests > 0, "hit testing still ran");

	// Scrolling asks the host for its window twice: once to shift the pixels, once to repaint.
	ui::scroller scroller;
	scroller.layout({200, 4000}, core::recti(0, 0, 190, 400), core::recti(190, 0, 200, 400));
	scroller.scroll_offset(host, 0, 500);
	scroller.offset(host, 0, 120);
	assert_equal(true, scroller.scroll_offset().y > 0, "the scroller still tracks its position");
}

// Escape cancels a gesture the button is still holding, so the release belongs to the controller
// that was cancelled. Replacing it at the moment of the cancel handed the release to a fresh one
// with no memory of it, which then performed the gesture Escape had just refused.
static void should_not_perform_a_cancelled_gesture_on_release()
{
	cancelling_test_host host;
	host.resize({200, 400});

	host.send_event(ui::pointer_move_event{{.loc = {10, 10}, .captured = false}});
	host.send_event(ui::pointer_down_event{{.loc = {10, 10}}});
	assert_equal(1u, static_cast<unsigned>(host.built.size()), "the press latched one controller");

	assert_equal(true, host.escape_controller(), "escape cancelled the gesture");
	assert_equal(1u, static_cast<unsigned>(host.built.size()), "the cancelled controller was not replaced");
	assert_equal(true, host.built.front()->cancelled, "the cancel reached the controller holding the button");

	host.send_event(ui::pointer_up_event{{.loc = {12, 12}}});
	assert_equal(0, host.built.front()->performed, "the release did not perform the cancelled gesture");
}

static void should_offer_escape_to_an_idle_controller()
{
	idle_escape_test_host host;
	host.resize({200, 400});
	host.send_event(ui::pointer_move_event{{.loc = {10, 10}, .captured = false}});
	host.send_event(ui::pointer_move_event{{.loc = {10, 10}, .captured = false}});
	assert_equal(true, host.escape_controller(), "escape reaches the active controller");
	assert_equal(true, host.escaped, "controller consumed escape");
}

// A controller is cached for its own region narrowed by everything the hit test passed over on the
// way to it. Neither half of that is the controller's to decide, and a tool the walk stepped over
// stays reachable only because the pointer reaching it forces a fresh test.
static void should_bound_a_reused_controller_by_what_it_passed_over()
{
	stability_test_host host;
	host.resize({200, 400});
	host.occluder = core::recti(120, 0, 160, 400);

	host.send_event(ui::pointer_move_event{{.loc = {40, 40}, .captured = false}});
	assert_equal(1, host.builds, "the first move ran one hit test");
	assert_equal(true, host.controller_bounds().contains(core::pointi(40, 40)), "the cached region covers the pointer");
	assert_equal(120, host.controller_bounds().right, "the cached region stops at what was passed over");

	host.send_event(ui::pointer_move_event{{.loc = {60, 60}, .captured = false}});
	assert_equal(1, host.builds, "moving inside the cached region reused the controller");

	host.send_event(ui::pointer_move_event{{.loc = {130, 60}, .captured = false}});
	assert_equal(2, host.builds, "moving onto the passed-over region forced a fresh test");
}

// The controller's own region is never narrowed to describe what covers it: an element wider than
// the answer it is cached for still owns all of itself.
static void should_not_clip_a_controller_to_what_covers_it()
{
	stability_test_host host;
	host.resize({200, 400});
	host.answer_bounds = core::recti(0, 0, 200, 400);
	host.occluder = core::recti(120, 0, 160, 400);

	host.send_event(ui::pointer_move_event{{.loc = {40, 40}, .captured = false}});

	assert_equal(200, host.active_controller()->bounds().right, "the controller kept its own region");
	assert_equal(120, host.controller_bounds().right, "only the cached region was narrowed");
}

// The regression the hit-test split fixes: the covering rect used to be subtracted from the
// control's own bounds, and a release is only a click when it lands inside those. Clicking the
// covered half of a control therefore did nothing at all.
static void should_keep_a_partly_covered_control_clickable()
{
	detached_test_host host;
	host.resize({200, 400});

	const auto element = std::make_unique<invoke_counting_element>();

	ui::hit_test_context ctx{{20, 20}, core::recti(0, 0, 200, 400)};
	ctx.occluded(core::recti(60, 0, 100, 100));

	const auto controller = element->controller_from_location(host, {20, 20}, {}, ctx);
	assert_equal(true, controller != nullptr, "the control answered");
	assert_equal(100, controller->bounds().right, "the controller kept the whole control");
	assert_equal(60, ctx.stability().right, "the cover narrowed only what the answer is reused for");

	controller->send_event(ui::pointer_down_event{{.loc = {70, 50}}});
	controller->send_event(ui::pointer_up_event{{.loc = {70, 50}}});
	assert_equal(1, element->invokes, "a click on the covered half still invoked");
}

// An ordinary clickable control had no escape of its own, so a press the user backed out of still
// invoked on release - and Escape is exactly the key that may have changed the view the click was
// made in, so the action landed somewhere the user was no longer looking.
static void should_not_invoke_an_escaped_click()
{
	detached_test_host host;
	host.resize({200, 400});

	const auto element = std::make_unique<invoke_counting_element>();
	ui::hit_test_context ctx{{20, 20}, core::recti(0, 0, 200, 400)};
	const auto controller = element->controller_from_location(host, {20, 20}, {}, ctx);
	assert_equal(true, controller != nullptr, "the control answered");

	controller->send_event(ui::pointer_down_event{{.loc = {20, 20}}});
	assert_equal(true, controller->send_event(ui::escape_event{}), "escape claimed the held press");

	controller->send_event(ui::pointer_up_event{{.loc = {20, 20}}});
	assert_equal(0, element->invokes, "the release did not invoke the escaped click");

	// The control is not left dead: the next press works as it always did.
	controller->send_event(ui::pointer_down_event{{.loc = {20, 20}}});
	controller->send_event(ui::pointer_up_event{{.loc = {20, 20}}});
	assert_equal(1, element->invokes, "a fresh press still invokes");

	assert_equal(false, controller->send_event(ui::escape_event{}), "escape claims nothing when no button is held");
}

// A handler may let go of the element it runs in - a click that replaces the subtree it is in - and of the gesture that
// called it: the gesture is let go of at once, its hover cleanup reaching its element, and deleted during an event,
// both are destroyed once it has returned, in the order they were let go of.
static void should_destroy_a_replaced_pointer_target_after_its_controller()
{
	struct host final : windowless_test_host
	{
		ui::element_ptr target;
		~host() override { reset_controller(); }
		void controller_changed() override {}
		void invalidate_element(const ui::element&) override {}
		void invalidate(ui::host_invalid) override {}
		ui::controller_ptr controller_from_location(core::pointi loc, ui::hit_test_context& ctx) override
		{
			return target ? ui::default_controller_from_location(*target, *this, loc, {}, ctx) : nullptr;
		}
	};

	struct replacing_element final : ui::element
	{
		std::vector<char>& events;
		explicit replacing_element(std::vector<char>& order) : element(ui::element_style::can_invoke), events(order)
		{
			bounds = {0, 0, 100, 100};
		}
		~replacing_element() override { events.push_back('D'); }
		void hover(ui::interaction_context& ic) override
		{
			if (ic.loc.x < 0) events.push_back('H');
		}
		void dispatch_event(const ui::element_event& event) override
		{
			if (event.type != ui::element_event_type::invoke || !event.host) return;
			auto& owner = static_cast<host&>(*event.host);
			owner.reset_controller();
			owner.target.reset();
			events.push_back('I');
		}
	};

	std::vector<char> events;
	host owner;
	owner.resize({200, 400});
	owner.target = std::make_unique<replacing_element>(events);
	owner.send_event(ui::pointer_down_event{{.loc = {20, 20}}});
	{
		// The release arrives inside an event, as the window's own input does.
		const platform::dispatch_scope event;
		owner.send_event(ui::pointer_up_event{{.loc = {20, 20}}});
		assert_equal(std::string("HI"), std::string(events.begin(), events.end()),
		             "the gesture's hover cleanup runs as it is let go of, and nothing goes while the event runs");
	}
	assert_equal(std::string("HID"), std::string(events.begin(), events.end()),
	             "the outgoing element is destroyed once the event returns");
	assert_equal(true, owner.active_controller() == nullptr, "and the host holds no gesture on it");
}

namespace
{
	// What a gesture and what it acts on did as they went, in order, kept by the test, which outlives them: C for the
	// gesture reaching what it acts on as it is let go of, E for its element going, H for its host going, and D for the
	// gesture's destructor.
	struct teardown_log
	{
		std::string order;
		bool element_gone = false;
		bool host_gone = false;
	};

	// The element a gesture acts on, which says when it goes.
	class logged_element final : public ui::element
	{
	public:
		explicit logged_element(teardown_log& log) : _log(log) { bounds = {0, 0, 100, 100}; }

		~logged_element() override
		{
			_log.element_gone = true;
			_log.order += 'E';
		}

		void touch() const { _log.order += 'C'; }

	private:
		teardown_log& _log;
	};

	// A gesture made for a logged element, which names it as its target and reaches it as it is let go of, saying so
	// if the element has gone by then; its destructor only says it ran.
	class logged_controller final : public ui::controller
	{
	public:
		logged_controller(ui::element_host& host, const logged_element& target, teardown_log& log) :
			controller(host, target, target.bounds), _target(target), _log(log)
		{
		}

		~logged_controller() override { _log.order += 'D'; }

	protected:
		void released() noexcept override
		{
			if (_log.element_gone) _log.order += '!';
			else _target.touch();
		}

	private:
		const logged_element& _target;
		teardown_log& _log;
	};

	// A host whose tree is one element holding the one its gestures act on.
	class gesture_test_host final : public windowless_test_host
	{
	public:
		std::unique_ptr<holding_element> holder = std::make_unique<holding_element>();

		explicit gesture_test_host(teardown_log& log) : _log(log)
		{
			holder->bounds = {0, 0, 200, 200};
			holder->held = std::make_unique<logged_element>(log);
			resize({200, 400});
		}

		// Destroyed in place, it lets its gesture go before its tree goes.
		~gesture_test_host() override { reset_controller(); }

		// A gesture on the element held, as the pointer over it makes one.
		bool point()
		{
			send_event(ui::pointer_move_event{{.loc = {10, 10}, .captured = false}});
			return active_controller() != nullptr;
		}

		void controller_changed() override {}
		void invalidate_element(const ui::element& /*e*/) override {}
		void invalidate(const ui::host_invalid /*what*/) override {}

		void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override
		{
			if (holder) visit(*holder, {});
		}

		ui::controller_ptr controller_from_location(const core::pointi loc, ui::hit_test_context& /*ctx*/) override
		{
			const auto* const target = holder ? dynamic_cast<const logged_element*>(holder->held.get()) : nullptr;
			if (!target || !target->bounds.contains(loc)) return nullptr;
			return std::make_unique<logged_controller>(*this, *target, _log);
		}

	private:
		teardown_log& _log;
	};

	// An element host drawing in a pane, which owns it, and which says when its destructor runs.
	class logged_pane_host final : public ui::element_host
	{
	public:
		logged_pane_host(ui::pane& pane, teardown_log& log) : _pane(pane), _log(log) {}

		~logged_pane_host() override
		{
			_log.host_gone = true;
			_log.order += 'H';
		}

		void touch() const { _log.order += 'C'; }

		ui::frame& frame() const override { return _pane.frame(); }
		ui::frame& owner() override { return frame(); }
		void on_window_layout(render::measure_context& /*mc*/, core::sizei /*extent*/, bool /*minimized*/) override {}
		void on_window_paint(render::draw_context& /*dc*/) override {}
		void track_menu(core::recti /*bounds*/, const std::vector<ui::command_ptr>& /*commands*/) override {}
		void controller_changed() override {}
		void invalidate_element(const ui::element& /*e*/) override {}
		void invalidate(const ui::host_invalid /*what*/) override {}
		ui::controller_ptr controller_from_location(core::pointi loc, ui::hit_test_context& ctx) override;

	private:
		ui::pane& _pane;
		teardown_log& _log;
	};

	using logged_pane = ui::pane_of<logged_pane_host>;

	// A gesture over the pane as a whole, which refers to its host alone and reaches it as it is let go of, saying so if
	// the host has gone by then; its destructor only says it ran.
	class pane_gesture final : public ui::controller
	{
	public:
		pane_gesture(logged_pane_host& host, teardown_log& log) :
			controller(host, {0, 0, 100, 100}), _host(host), _log(log)
		{
		}

		~pane_gesture() override { _log.order += 'D'; }

	protected:
		void released() noexcept override
		{
			if (_log.host_gone) _log.order += '!';
			else _host.touch();
		}

	private:
		logged_pane_host& _host;
		teardown_log& _log;
	};

	ui::controller_ptr logged_pane_host::controller_from_location(core::pointi /*loc*/, ui::hit_test_context& /*ctx*/)
	{
		return std::make_unique<pane_gesture>(*this, _log);
	}
}

// A gesture is let go of before what it acts on goes, so it may hold references to it and use them as it is let go
// of: deleting the element it names as its target, or what holds that, lets it go first, and a host deleted lets its
// own gesture go before any of it goes - at once, even during an event, when the gesture's destructor waits for the
// event to return and reaches nothing.
static void should_let_a_gesture_go_before_what_it_acts_on()
{
	{
		teardown_log log;
		gesture_test_host host(log);
		assert_equal(true, host.point(), "the pointer over the element makes a gesture for it");
		host.holder->held.reset();
		assert_equal(std::string("CDE"), log.order, "deleting the element lets its gesture go first, reaching it");
		assert_equal(true, host.active_controller() == nullptr, "and the host holds no gesture");
	}
	{
		teardown_log log;
		gesture_test_host host(log);
		host.point();
		host.holder.reset();
		assert_equal(std::string("CDE"), log.order, "deleting what holds the element does the same");
		assert_equal(true, host.active_controller() == nullptr, "leaving the host no gesture");
	}
	{
		teardown_log log;
		gesture_test_host host(log);
		host.point();
		{
			const platform::dispatch_scope event;
			host.holder->held.reset();
			assert_equal(std::string("C"), log.order, "deleted during an event, the gesture is let go of at once");
			assert_equal(true, host.active_controller() == nullptr, "leaving the host no gesture");
		}
		assert_equal(std::string("CDE"), log.order, "and it and the element are destroyed once the event returns");
	}
	{
		teardown_log log;
		auto pane = std::make_unique<logged_pane>(ui::frame_style{}, log);
		pane->host().send_event(ui::pointer_move_event{{.loc = {10, 10}, .captured = false}});
		assert_equal(true, pane->host().active_controller() != nullptr, "a pane's host makes a gesture");
		pane.reset();
		assert_equal(std::string("CDH"), log.order,
		             "deleted, the pane lets its host's gesture go before its host goes");
	}
	{
		teardown_log log;
		{
			logged_pane pane(ui::frame_style{}, log);
			pane.host().send_event(ui::pointer_move_event{{.loc = {10, 10}, .captured = false}});
		}
		assert_equal(std::string("CDH"), log.order, "and so does a pane destroyed in place");
	}
	{
		teardown_log log;
		{
			const platform::dispatch_scope event;
			logged_pane pane(ui::frame_style{}, log);
			pane.host().send_event(ui::pointer_move_event{{.loc = {10, 10}, .captured = false}});
		}
		assert_equal(std::string("CHD"), log.order,
		             "and one destroyed in place during an event, its gesture let go of while its host is there and "
		             "destroyed after it, reaching nothing");
	}
}

// A child's handler may add to, take from or clear the list it is in - a click that rebuilds the panel holding it: the
// walk goes on over the children there as it began, passing over those taken away, none of which goes until it ends,
// and leaving those added to the next walk.
static void should_walk_children_as_a_handler_changes_them()
{
	struct walked final : ui::element
	{
		std::string& log;
		char name;
		std::function<void()> on_event;

		walked(std::string& walk_log, const char element_name) : log(walk_log), name(element_name) {}

		~walked() override
		{
			log += '~';
			log += name;
		}

		void dispatch_event(const ui::element_event& /*event*/) override
		{
			log += name;
			if (on_event) on_event();
		}
	};

	const ui::element_event invoke{ui::element_event_type::invoke, nullptr};
	std::string log;
	ui::elements parent;
	const auto add = [&](const char name) -> walked&
	{
		auto e = std::make_unique<walked>(log, name);
		auto& result = *e;
		parent.add(std::move(e));
		return result;
	};

	auto& a = add('a');
	add('b');
	add('c');
	a.on_event = [&]
	{
		parent.clear();
		add('d');
	};
	parent.dispatch_event(invoke);
	assert_equal(true, log == "a~a~b~c" || log == "a~c~b~a",
	             "a child clearing its list is walked to its end, then they all go");
	log.clear();
	parent.dispatch_event(invoke);
	assert_equal(std::string("d"), log, "and what it added is walked next time");

	log.clear();
	parent.clear();
	log.clear();
	add('e');
	auto& f = add('f');
	add('g');
	f.on_event = [&]
	{
		parent.clear();
	};
	parent.dispatch_event(invoke);
	assert_equal(true, log == "ef~e~f~g" || log == "ef~g~f~e",
	             "a sibling taken away later in the list is passed over");
}

// A region containing the pointer stops the walk; one that does not is cut away instead. Confining
// is neither: it narrows to a region already chosen, whichever side of the pointer it lies.
static void should_separate_occlusion_from_exclusion()
{
	ui::hit_test_context ctx{{50, 50}, core::recti(0, 0, 200, 400)};

	assert_equal(false, ctx.occluded(core::recti{}), "an empty region is not in the way");
	assert_equal(200, ctx.stability().right, "an empty region cuts nothing");

	assert_equal(false, ctx.occluded(core::recti(120, 0, 160, 400)), "a region beside the pointer is not in the way");
	assert_equal(120, ctx.stability().right, "a region beside the pointer is cut away");

	assert_equal(true, ctx.occluded(core::recti(40, 40, 60, 60)), "a region under the pointer is in the way");
	assert_equal(120, ctx.stability().right, "a region under the pointer cuts nothing, having stopped the walk");

	ctx.confine(core::recti(0, 0, 80, 400));
	assert_equal(80, ctx.stability().right, "confining narrows to the chosen region");
	assert_equal(true, ctx.stability().contains(core::pointi(50, 50)), "and never cuts the pointer out");
}

// An element that holds others hands the pointer to them, as it draws them and offers them the wheel, so a
// composite that adds nothing of its own - a search box over its results - needs no hit testing to pass it on.
static void should_hand_the_pointer_to_what_an_element_holds()
{
	detached_test_host host;
	host.resize({200, 400});

	auto held_owned = std::make_unique<invoke_counting_element>();
	auto* const held = held_owned.get();
	const auto holder = std::make_unique<holding_element>();
	holder->held = std::move(held_owned);
	holder->bounds = core::recti(0, 0, 200, 200);
	holder->moved = {10, 10};

	ui::hit_test_context ctx{{50, 50}, core::recti(0, 0, 200, 400)};
	const auto controller = holder->controller_from_location(host, {50, 50}, {}, ctx);
	assert_equal(true, controller != nullptr, "what it holds answers");
	controller->send_event(ui::pointer_down_event{{.loc = {50, 50}}});
	controller->send_event(ui::pointer_up_event{{.loc = {50, 50}}});
	assert_equal(1, held->invokes, "and is invoked");

	assert_equal(true, holder->is_control_area({50, 50}, {}), "a press there is a control's");
	assert_equal(false, holder->is_control_area({5, 5}, {}), "not before what it holds, moved as it moves it");
	assert_equal(false, holder->is_control_area({150, 150}, {}), "nor beside it");

	ui::hit_test_context moved_ctx{{5, 5}, core::recti(0, 0, 200, 400)};
	assert_equal(true, holder->controller_from_location(host, {5, 5}, {}, moved_ctx) == nullptr,
	             "where it moved what it holds away from, nothing answers");

	held->is_visible(false);
	ui::hit_test_context hidden_ctx{{50, 50}, core::recti(0, 0, 200, 400)};
	assert_equal(true, holder->controller_from_location(host, {50, 50}, {}, hidden_ctx) == nullptr,
	             "a hidden element answers nothing");
	assert_equal(false, holder->is_control_area({50, 50}, {}), "and is no control's ground");
}

static void should_resize_shared_element_tables()
{
	ui::test::fake_measure_context mc;
	const auto table = std::make_unique<ui::table_element>();
	table->headings({{"A"}, {"B"}, {"C"}});
	auto first_owned = std::make_unique<flex_test_element>(core::sizei{50, 20});
	auto second_owned = std::make_unique<flex_test_element>(core::sizei{100, 20});
	auto third_owned = std::make_unique<flex_test_element>(core::sizei{100, 20});
	auto* const first = first_owned.get();
	auto* const third = third_owned.get();
	table->add(std::move(first_owned), std::move(second_owned), std::move(third_owned));
	table->add("name", "value", "other");
	table->layout(mc, {20, 30, 420, 120});
	const auto widths = table->column_widths();
	assert_equal(400, std::accumulate(widths.begin(), widths.end(), 0), "element table fills its allocated width");
	const auto grip = table->divider_bounds(1);
	assert_equal(true, table->heading_bounds().contains(grip.center()), "a column is resized from its heading");
	detached_test_host host;
	const core::pointi offset{7, 11};
	const auto point = grip.center() + offset;
	ui::hit_test_context ctx(point, {0, 0, 500, 300});
	const auto controller = table->controller_from_location(host, point, offset, ctx);
	assert_equal(true, controller != nullptr && controller->cursor() == platform::cursor::left_right,
	             "element table exposes a resize controller");
	assert_equal(true, controller->bounds() == grip.offset(offset), "divider bounds include the element offset once");
	controller->send_event(ui::pointer_down_event{{.loc = point}});
	controller->send_event(ui::pointer_move_event{{.loc = {point.x + 40, point.y + 500}}});
	table->layout(mc, {20, 30, 420, 120});
	assert_equal(widths[0], table->column_widths()[0], "earlier columns stay where they were");
	assert_equal(widths[1] + 40, table->column_widths()[1],
	             "element table follows a captured pointer outside its bounds");
	assert_equal(widths[2] - 40, table->column_widths()[2], "last column makes the room");
	auto replacement = std::make_unique<ui::table_element>();
	const auto refill = [&]
	{
		replacement->add(std::make_unique<flex_test_element>(core::sizei{50, 20}),
		                 std::make_unique<flex_test_element>(core::sizei{100, 20}),
		                 std::make_unique<flex_test_element>(core::sizei{100, 20}));
	};
	replacement->restore_column_sizes(table->user_column_sizes());
	replacement->measure(mc, 400);
	refill();
	replacement->layout(mc, {20, 30, 420, 120});
	assert_equal(widths[1] + 40, replacement->column_widths()[1], "column sizes can be restored before rows arrive");
	replacement->clear();
	replacement->measure(mc, 400);
	refill();
	replacement->layout(mc, {20, 30, 420, 120});
	assert_equal(widths[1] + 40, replacement->column_widths()[1], "clearing and refreshing rows preserves user sizes");
	mc.scale_factor = 2.0;
	replacement->layout(mc, {20, 30, 820, 120});
	assert_equal((widths[1] + 40) * 2, replacement->column_widths()[1], "restored widths are logical units");
	mc.scale_factor = 1.0;
	replacement->reset_column_sizes();
	replacement->layout(mc, {20, 30, 420, 120});
	assert_equal(widths[1], replacement->column_widths()[1], "an explicit reset returns to content sizing");
	assert_equal(true, controller->send_event(ui::escape_event{}), "element table cancels a drag");
	controller->send_event(ui::pointer_up_event{{.loc = {point.x + 40, point.y}}});
	table->layout(mc, {20, 30, 420, 120});
	assert_equal(widths[1], table->column_widths()[1], "cancelled release cannot change the size");
	assert_equal(true, host.invalidations > 0, "table asks its host to lay out and repaint");
	assert_equal(true, table->divider_bounds(2).is_empty(), "last column has no resize grip");
	table->layout(mc, {0, 0, 1, 50});
	assert_equal(1, std::accumulate(table->column_widths().begin(), table->column_widths().end(), 0),
	             "tiny element table stays within its bounds");
	assert_equal(true, first->bounds.left >= 0 && third->bounds.right <= 1, "tiny cells never acquire negative widths");
}

static void should_keep_table_cells_in_the_element_tree()
{
	struct painted_cell : ui::element
	{
		core::sizei measure(render::measure_context&, int) const override { return {80, 20}; }
		void render(render::draw_context& dc, const core::pointi offset) const override
		{
			dc.draw_text("child", bounds.offset(offset), render::font_face::dialog, render::text_style::single_line, {},
			             {});
		}
	};
	ui::test::fake_measure_context mc;
	const auto table = std::make_unique<ui::table_element>();
	auto edit_owned = ui::detail::make_edit({}, "editable", [](const std::string&) {});
	auto* const edit = edit_owned.get();
	table->headings({{"Label"}, {"Edit"}, {"Drawn"}});
	table->add("Name", std::move(edit_owned), std::make_unique<painted_cell>());
	table->layout(mc, {10, 20, 410, 100});
	int found = 0;
	table->visit_children([&](ui::element& child)
	{
		if (&child == edit) ++found;
	});
	assert_equal(1, found, "a table keeps its drawn controls discoverable for focus and keyboard input");
	const auto grip = table->divider_bounds(1);
	assert_equal(true, edit->bounds.right < grip.center().x, "resize grip does not overlap the editable cell");
	edit->select(0, -1);
	edit->send_event(ui::text_event{"changed"});
	assert_equal_strict("changed", edit->text(), "table layout does not take editing away from its cell");
	ui::test::fake_draw_context dc({0, 0, 500, 200});
	table->render(dc, {});
	assert_equal(true, dc.drawn_text().contains("child"), "table renders the children its tree exposes");
	assert_equal(true, dc.drawn_text().contains("Label"), "and the headings over them");
	table->clear();
	std::vector<ui::element_ptr> ten;
	ten.reserve(10);
	for (auto i = 0; i < 10; ++i) ten.push_back(std::make_unique<flex_test_element>(core::sizei{30, 20}));
	table->add(std::move(ten));
	table->layout(mc, {0, 0, 300, 100});
	assert_equal(10u, static_cast<unsigned>(table->column_widths().size()),
	             "tables safely handle more columns than fixed flags");
	table->clear();
	table->add(core::text_t{"Label"}, std::string("value"), "source");
	table->add(icon_index{}, core::text_t{"Keys"}, core::text_t{"Description"});
	table->add("Colour", core::rgba(1, 2, 3), "value", "extra");
	int cells = 0;
	table->visit_children([&](ui::element&) { ++cells; });
	assert_equal(8, cells, "translated labels, strings, icon rows and coloured labels use the common table API");
}

// A table's headings sort its rows - by each row's key for the column, a first click the column's own way and a
// second the other - and resize its columns. A table without them draws no band and no dividers, so its first
// row never reads as one.
static void should_sort_a_table_from_its_headings()
{
	ui::test::fake_measure_context mc;
	const auto table = std::make_unique<ui::table_element>();
	table->headings({{"Name"}, {"Size", true, true, false}, {"Note", false, false}});
	const auto name = [](const std::string_view text)
	{
		return std::make_unique<ui::text_element>(text);
	};
	auto b_owned = name("b");
	auto a_owned = name("a10");
	auto c_owned = name("c");
	auto plain_owned = name("plain");
	auto* const b = b_owned.get();
	auto* const a = a_owned.get();
	auto* const c = c_owned.get();
	auto* const plain = plain_owned.get();
	const auto make_row = [](ui::element_ptr e0, ui::element_ptr e1, ui::element_ptr e2)
	{
		std::vector<ui::element_ptr> row;
		row.push_back(std::move(e0));
		row.push_back(std::move(e1));
		row.push_back(std::move(e2));
		return row;
	};
	table->add_row(make_row(std::move(b_owned), name("2"), name("x")), {"b", 2});
	table->add_row(make_row(std::move(a_owned), name("10"), name("y")), {"a10", 10});
	table->add_row(make_row(std::move(c_owned), name(""), name("z")), {"c"});
	table->add(std::move(plain_owned), name(""), name(""));
	auto changes = 0;
	table->on_user_change = [&changes](const ui::table_element&)
	{
		++changes;
	};

	const core::recti area{0, 0, 400, 300};
	table->layout(mc, area);
	const auto band = table->heading_bounds();
	assert_equal(true, !band.is_empty() && band.top == area.top, "the headings are a band over the rows");
	assert_equal(true, b->bounds.top >= band.bottom, "with the rows below it");
	const auto order = [&]
	{
		table->layout(mc, area);
		return std::vector{b->bounds.top, a->bounds.top, c->bounds.top, plain->bounds.top};
	};
	const auto in_order = [](const std::vector<int>& tops, const std::array<int, 4> ranks)
	{
		for (auto i = 0; i < 4; ++i)
			for (auto j = 0; j < 4; ++j)
				if ((ranks[i] < ranks[j]) != (tops[i] < tops[j]) && i != j) return false;
		return true;
	};
	assert_equal(true, in_order(order(), {0, 1, 2, 3}), "rows start in the order they were added");

	detached_test_host host;
	const auto click = [&](const int column, const core::pointi release)
	{
		const auto at = table->heading_cell_bounds(column).center();
		ui::hit_test_context ctx(at, area);
		const auto controller = table->controller_from_location(host, at, {}, ctx);
		if (!controller) return false;
		controller->send_event(ui::pointer_down_event{{.loc = at}});
		controller->send_event(ui::pointer_up_event{{.loc = release.x < 0 ? at : release}});
		return controller->cursor() == platform::cursor::link;
	};

	assert_equal(true, click(1, {-1, -1}), "a heading answers a click");
	assert_equal(1, table->sort_column(), "and sorts by its column");
	assert_equal(false, table->sort_ascending(), "the way its column sorts first");
	assert_equal(true, in_order(order(), {1, 0, 2, 3}), "largest first, and rows without a key last");
	assert_equal(1, changes, "the owner is told");
	click(1, {-1, -1});
	assert_equal(true, in_order(order(), {0, 1, 2, 3}), "a second click sorts the other way, keyless rows still last");
	click(1, {-1, -1});
	assert_equal(-1, table->sort_column(), "a third click gives the rows back their own order");
	click(0, {-1, -1});
	assert_equal(true, table->sort_ascending() && in_order(order(), {1, 0, 2, 3}), "text sorts as it is read");

	click(1, {area.right + 50, area.bottom + 50});
	assert_equal(0, table->sort_column(), "a press released away from its heading sorts nothing");
	const auto unsortable = table->heading_cell_bounds(2).center();
	ui::hit_test_context unsortable_ctx(unsortable, area);
	assert_equal(true, table->controller_from_location(host, unsortable, {}, unsortable_ctx) == nullptr,
	             "a heading that cannot sort is not a button");

	click(0, {-1, -1});
	assert_equal(true, !table->sort_ascending() && in_order(order(), {1, 2, 0, 3}),
	             "a second click on the names sorts them from the end, keyless rows still last");
	click(0, {-1, -1});
	assert_equal(true, table->sort_column() == -1 && in_order(order(), {0, 1, 2, 3}),
	             "and a third puts the rows back in the order they were added in");
	click(0, {-1, -1});
	assert_equal(true, table->sort_column() == 0 && table->sort_ascending(),
	             "a fourth starts again from the column's own way");

	table->clear();
	auto b2_owned = name("b");
	auto a2_owned = name("a10");
	auto* const b2 = b2_owned.get();
	auto* const a2 = a2_owned.get();
	table->add_row(make_row(std::move(b2_owned), name("2"), name("x")), {"b", 2});
	table->add_row(make_row(std::move(a2_owned), name("10"), name("y")), {"a10", 10});
	table->layout(mc, area);
	assert_equal(true, a2->bounds.top < b2->bounds.top, "refreshed rows arrive in the order the user chose");
	table->sort(-1, true);
	table->layout(mc, area);
	assert_equal(true, b2->bounds.top < a2->bounds.top, "and no sort is the order they were added in");

	const auto bare = std::make_unique<ui::table_element>();
	auto first_owned = name("first");
	auto* const first = first_owned.get();
	bare->add(std::move(first_owned), name("second"));
	bare->layout(mc, area);
	assert_equal(true, bare->heading_bounds().is_empty(), "a table without headings has no band");
	assert_equal(true, bare->divider_bounds(0).is_empty(), "and no dividers on its first row");
	assert_equal(true, first->bounds.top < area.top + 8, "which starts at its top");
}

// A last column that may not shrink and is stretched to fill the table makes the room a resized column takes,
// down to what it holds, as any column after the divider does.
static void should_widen_a_column_beside_a_filled_fixed_one()
{
	ui::test::fake_measure_context mc;
	const auto table = std::make_unique<ui::table_element>();
	table->headings({{"#"}, {"Name"}, {"Notes", true}});
	table->no_shrink_col[0] = true;
	table->no_shrink_col[2] = true;
	table->add(std::make_unique<flex_test_element>(core::sizei{20, 20}),
	           std::make_unique<flex_test_element>(core::sizei{80, 20}),
	           std::make_unique<flex_test_element>(core::sizei{40, 20}));
	const core::recti area{0, 0, 400, 100};
	table->layout(mc, area);
	const auto widths = table->column_widths();
	const auto grip = table->divider_bounds(1);
	detached_test_host host;
	ui::hit_test_context ctx(grip.center(), area);
	const auto controller = table->controller_from_location(host, grip.center(), {}, ctx);
	assert_equal(true, controller != nullptr, "the name column's divider is reachable");
	controller->send_event(ui::pointer_down_event{{.loc = grip.center()}});
	controller->send_event(ui::pointer_move_event{{.loc = {grip.center().x + 60, grip.center().y}}});
	controller->send_event(ui::pointer_up_event{{.loc = {grip.center().x + 60, grip.center().y}}});
	table->layout(mc, area);
	assert_equal(widths[1] + 60, table->column_widths()[1], "a column widens into the room the last one was given");
	assert_equal(widths[2] - 60, table->column_widths()[2], "which the last column gives back");
}

// A mark on a scroll bar is under the thumb just while what it marks shows: where the thumb's centre is with the thing
// in the middle of the view. Marks that would touch are one, a column's run across it and a strip's down it, and
// content that fits its view has no scroll bar to mark.
static void should_mark_where_things_lie_on_a_scroll_bar()
{
	// A track of 100 for a view of 100 over content of 1000: the thumb is 10 long and travels 90.
	const std::vector<int> centres{50, 500, 505, 950};
	const auto column = ui::scroll_mark_bounds({0, 0, 10, 100}, 10, 100, 1000, centres, 2, false);
	assert_equal(3u, static_cast<unsigned>(column.size()), "marks that would touch are drawn as one");
	assert_equal(true, column[0] == core::recti(0, 4, 10, 6), "the first thing is marked where the thumb starts");
	assert_equal(49, column[1].top, "a thing in the middle of the content is marked in the middle of the track");
	assert_equal(true, column[2] == core::recti(0, 94, 10, 96), "and the last where the thumb ends");

	const auto thumb_top = core::mul_div(450, 90, 900);
	assert_equal(true, column[1].top >= thumb_top && column[1].bottom <= thumb_top + 10,
	             "a mark is under the thumb while what it marks is in view");

	const auto strip = ui::scroll_mark_bounds({0, 0, 100, 10}, 10, 100, 1000, centres, 2, true);
	assert_equal(true, !strip.empty() && strip[0] == core::recti(4, 0, 6, 10), "a strip's marks run down its track");
	assert_equal(true, ui::scroll_mark_bounds({0, 0, 10, 100}, 10, 100, 100, centres, 2, false).empty(),
	             "and content that fits has nothing to mark");
}

static void should_keep_a_scrolled_table_alive_during_capture()
{
	ui::test::fake_measure_context mc;
	mc.scroll_width = 16;
	auto table = std::make_unique<ui::table_element>();
	table->can_scroll = true;
	for (int i = 0; i < 8; ++i)
		table->add(std::make_unique<flex_test_element>(core::sizei{50, 20}),
		           std::make_unique<flex_test_element>(core::sizei{50, 20}));
	table->layout(mc, {20, 30, 320, 90});
	detached_test_host host;
	const core::pointi offset{40, 100};
	const core::pointi point{352, 155};
	ui::hit_test_context ctx(point, {0, 0, 500, 300});
	auto controller = table->controller_from_location(host, point, offset, ctx);
	auto* const scroll = dynamic_cast<ui::scroll_controller*>(controller.get());
	assert_equal(true, scroll != nullptr, "a table exposes its shared scrollbar controller");
	assert_equal(true, scroll->origin() == offset, "scroll capture uses the same origin as rendering");
	assert_equal(false, scroll->scrolled().moves_pixels, "an offset element never scrolls unrelated frame pixels");
	assert_equal(true, scroll->scrolled().scroll_child_controls,
	             "scrolling relocates editable cells in the input tree");
	controller->send_event(ui::pointer_down_event{{.loc = point}});
	controller->send_event(ui::pointer_move_event{{.loc = {point.x, point.y + 20}}});
	assert_equal(true, scroll->scrolled().scroll_offset().y > 0, "thumb capture scrolls the table");
	assert_equal(true, controller->send_event(ui::escape_event{}), "scroll capture can be cancelled");
	assert_equal(0, scroll->scrolled().scroll_offset().y, "cancel restores the table scroll");
	controller->send_event(ui::pointer_up_event{{.loc = point}});
}

static void should_measure_flex_children_only_as_needed()
{
	flex_test_measure_context mc;
	std::vector<ui::element_ptr> children;
	std::vector<flex_test_element*> measured;
	for (auto i = 0; i < 1000; ++i)
	{
		auto child = std::make_unique<flex_test_element>(core::sizei{20, 16});
		measured.emplace_back(child.get());
		children.emplace_back(std::move(child));
	}
	const auto result = ui::calc_flex_layout(children, mc, {400, -1}, {});
	auto calls = 0;
	for (const auto* const child : measured) calls += child->measure_calls;
	std::printf("Width-sensitive flex: %d calls for %zu children\n", calls, children.size());
	assert_equal(2000, calls, "width-sensitive children are measured at their resolved width");
	assert_equal(400, result.extent.cx, "twenty children fill a line");
	assert_equal(800, result.extent.cy, "fifty lines retain their complete height");
	for (auto* const child : measured)
	{
		child->measure_calls = 0;
		child->set_style_bit(ui::element_style::fixed_measure_height, true);
	}
	const auto fixed = ui::calc_flex_layout(children, mc, {400, -1}, {});
	calls = 0;
	for (const auto* const child : measured) calls += child->measure_calls;
	std::printf("Fixed-height flex: %d calls for %zu children\n", calls, children.size());
	assert_equal(1000, calls, "fixed-height leaves need one virtual measurement, not two");
	assert_equal(true, result.layout_bounds == fixed.layout_bounds, "avoiding remeasurement preserves every rectangle");
	auto line = std::make_unique<ui::text_element>("single", render::text_style::single_line);
	auto paragraph = std::make_unique<ui::text_element>("wrapped", render::text_style::multiline);
	assert_equal(true, line->is_style_bit_set(ui::element_style::fixed_measure_height),
	             "single-line text declares its stable height");
	assert_equal(false, paragraph->is_style_bit_set(ui::element_style::fixed_measure_height),
	             "wrapped text still reflows");
	ui::elements container(ui::element_options{line->style});
	assert_equal(false, container.is_style_bit_set(ui::element_style::fixed_measure_height),
	             "a container cannot inherit a leaf's fixed-height measurement promise");
}

static void should_keep_elements_and_layout_records_compact()
{
	assert_equal(1_z, sizeof(ui::flex_direction), "layout enums use one byte");
	if constexpr (sizeof(void*) == 8)
	{
		std::printf("UI sizes: element=%zu, container=%zu, item=%zu, layout=%zu\n", sizeof(ui::element),
		            sizeof(ui::elements), sizeof(ui::flex_item_layout), sizeof(ui::flex_container_layout));
		// The id that names an element for as long as the process runs takes a word of its own, and so does the
		// lifetime what borrows or guards it checks.
		assert_equal(true, sizeof(ui::element) <= 104, "inactive elements do not carry a second background colour");
		assert_equal(true, sizeof(ui::elements) <= 128 + sizeof(std::vector<ui::element_ptr>),
		             "containers keep compact layout data alongside the standard library's iterator bookkeeping");
		assert_equal(true, sizeof(ui::panel_element) == sizeof(ui::elements),
		             "shared panel chrome adds no per-panel fields");
		assert_equal(true, sizeof(ui::flex_item_layout) <= 32,
		             "item flags retain full-width dimensions without extra words");
		assert_equal(true, sizeof(ui::flex_container_layout) <= 20, "container layout is compact");
	}
}

static void should_keep_background_targets_with_active_animations()
{
	ui::stop_animations();
	const auto enabled = render::animations_enabled();
	const core::scope_exit restore([enabled]
	{
		ui::stop_animations();
		render::enable_animations(enabled);
	});
	// A frame of this length closes half the distance to a fade's target.
	const auto half_way = std::log(2.0) / ui::alpha_fade_rate;
	render::enable_animations(true);
	auto item = std::make_unique<ui::element>();
	detached_test_host host;
	item->background_color = core::color(0.2f, 0.3f, 0.4f, 0.5f);
	auto expected = item->background_color;
	auto target = core::color(ui::style::colors.important_background, 1.0f);
	item->set_style_bit(ui::element_style::important, true, host);
	assert_equal(true, ui::is_animating(item.get()), "a changing background owns an active transition");
	ui::step_animations(half_way);
	expected += (target - expected) * 0.5f;
	assert_equal(true, (item->background_color - expected).abs_sum() < core::color::color_epsilon,
	             "the current colour follows its target");
	item->set_style_bit(ui::element_style::important, false, host);
	target.a = 0;
	ui::step_animations(half_way);
	expected += (target - expected) * 0.5f;
	assert_equal(true, (item->background_color - expected).abs_sum() < core::color::color_epsilon,
	             "fading out retains the prior target's RGB");
	item->set_style_bit(ui::element_style::has_tooltip, true, host);
	ui::step_animations(half_way);
	expected += (target - expected) * 0.5f;
	assert_equal(true, (item->background_color - expected).abs_sum() < core::color::color_epsilon,
	             "an unrelated flag does not change a fade's colour");
	item->update_background_color();
	ui::step_animations(half_way);
	assert_equal(true, item->background_color.a == 0, "an immediate style update also updates an active target");
	render::enable_animations(false);
	item->set_style_bit(ui::element_style::info, true, host);
	ui::step_animations(half_way);
	assert_equal(true,
	             (item->background_color - core::color(ui::style::colors.info_background, 1.0f)).abs_sum() <
	                 core::color::color_epsilon,
	             "software rendering still takes the target immediately");
	item->cancel_background_animation();
	assert_equal(false, ui::is_animating(item.get()), "custom animation can cancel the automatic background fade");
	ui::animate(item.get(), [] { return false; });
	item->cancel_background_animation();
	assert_equal(true, ui::is_animating(item.get()),
	             "cancelling a background does not erase another kind of animation");
}

// Each animation runs once a frame until it answers false, and one may start, replace or stop another - its own
// owner's among them - as it runs.
static void should_step_each_animation_until_it_finishes()
{
	ui::stop_animations();
	const core::scope_exit restore([] { ui::stop_animations(); });
	int first = 0;
	int second = 0;
	int replacement = 0;
	ui::animate(&first, [&first] { return ++first < 3; });
	ui::animate(&second, [&second, &replacement]
	{
		++second;
		ui::animate(&second, [&replacement] { return ++replacement < 2; });
		return true;
	});
	assert_equal(2, static_cast<int>(ui::animation_count()), "two run");
	assert_equal(true, ui::step_animations(1.0 / 60.0), "and go on after a frame");
	assert_equal(1, second, "a step that starts another for its own owner runs once");
	assert_equal(true, ui::step_animations(1.0 / 60.0) && replacement == 1, "and its replacement runs from then on");
	assert_equal(false, ui::step_animations(1.0 / 60.0), "each finishing when it answers false");
	assert_equal(3, first, "after as many frames as it asked for");
	// A fade an application steps on its own clock closes as much in a frame of the same length.
	assert_equal(ui::animation_step(1.0 / 60.0), ui::animation_step(), "the frame's step is a frame of its length's");
	assert_near(0.333, ui::animation_step(1.0 / 60.0), 1e-3, "a third of the way at 60Hz");
}

// A fade does not own its element or its view: destroying either stops the fade at once.
static void should_let_an_element_and_its_view_go_while_its_background_fades()
{
	ui::stop_animations();
	const core::scope_exit restore([] { ui::stop_animations(); });

	ui::element kept;
	{
		detached_test_host dropped;
		kept.set_style_bit(ui::element_style::important, true, dropped);
		assert_equal(true, ui::is_animating(&kept), "a changing background fades");
	}
	assert_equal(false, ui::is_animating(&kept), "dropping the view it fades in stops the fade at once");

	detached_test_host host;
	auto item = std::make_unique<ui::element>();
	const auto key = reinterpret_cast<uintptr_t>(item.get());
	item->set_style_bit(ui::element_style::important, true, host);
	assert_equal(true, ui::is_animating(reinterpret_cast<const void*>(key)), "an element fades in the view it is in");
	item.reset();
	assert_equal(false, ui::is_animating(reinterpret_cast<const void*>(key)),
	             "destroying the element stops its fade at once");
}

void register_render_elements_tests(test_registry& tests)
{
	tests.add("Should keep background targets with active animations"s,
	          should_keep_background_targets_with_active_animations);
	tests.add("Should let an element and its view go while its background fades"s,
	          should_let_an_element_and_its_view_go_while_its_background_fades);
	tests.add("Should step each animation until it finishes"s, should_step_each_animation_until_it_finishes);
	tests.add("Should measure flex children only as needed"s, should_measure_flex_children_only_as_needed);
	tests.add("Should keep elements and layout records compact"s, should_keep_elements_and_layout_records_compact);
	tests.add("Should resize shared element tables"s, should_resize_shared_element_tables);
	tests.add("Should keep table cells in the element tree"s, should_keep_table_cells_in_the_element_tree);
	tests.add("Should sort a table from its headings"s, should_sort_a_table_from_its_headings);
	tests.add("Should widen a column beside a filled fixed one"s, should_widen_a_column_beside_a_filled_fixed_one);
	tests.add("Should keep a scrolled table alive during capture"s, should_keep_a_scrolled_table_alive_during_capture);
	tests.add("Should mark where things lie on a scroll bar"s, should_mark_where_things_lie_on_a_scroll_bar);
	tests.add("Should layout flex elements"s, should_layout_flex_elements);
	tests.add("Should preserve view scroller anchor across layout"s,
	          should_preserve_view_scroller_anchor_across_layout);
	tests.add("Should map the view scroller track to the list"s, should_map_the_view_scroller_track_to_the_list);
	tests.add("Should drag view scroller thumb from grab point"s, should_drag_view_scroller_thumb_from_grab_point);
	tests.add("Should close view scroller bands over track"s, should_close_view_scroller_bands_over_track);
	tests.add("Should name scroll bar bands after a list's runs"s, should_name_scroll_bar_bands_after_a_lists_runs);
	tests.add("Should wrap scroll bar band names where there is room"s,
	          should_wrap_scroll_bar_band_names_where_there_is_room);
	tests.add("Should draw the scroll map behind the section labels"s,
	          should_draw_the_scroll_map_behind_the_section_labels);
	tests.add("Should paint a list's entries into a scroll map as blocks"s,
	          should_paint_a_lists_entries_into_a_scroll_map_as_blocks);
	tests.add("Should draw a minimap as a guide to the list"s, should_draw_a_minimap_as_a_guide_to_the_list);
	tests.add("Should keep a list's proportions on a minimap"s, should_keep_a_lists_proportions_on_a_minimap);
	tests.add("Should size a minimap bar to its list"s, should_size_a_minimap_bar_to_its_list);
	tests.add("Should survive a host with no window"s, should_survive_a_host_with_no_window);
	tests.add("Should not perform a cancelled gesture on release"s, should_not_perform_a_cancelled_gesture_on_release);
	tests.add("Should offer escape to an idle controller"s, should_offer_escape_to_an_idle_controller);
	tests.add("Should bound a reused hit test controller by what it passed over"s,
	          should_bound_a_reused_controller_by_what_it_passed_over);
	tests.add("Should not clip a hit test controller to what covers it"s,
	          should_not_clip_a_controller_to_what_covers_it);
	tests.add("Should keep a partly covered control clickable"s, should_keep_a_partly_covered_control_clickable);
	tests.add("Should not invoke an escaped click"s, should_not_invoke_an_escaped_click);
	tests.add("Should destroy a replaced pointer target after its controller"s,
	          should_destroy_a_replaced_pointer_target_after_its_controller);
	tests.add("Should let a gesture go before what it acts on"s, should_let_a_gesture_go_before_what_it_acts_on);
	tests.add("Should walk children as a handler changes them"s, should_walk_children_as_a_handler_changes_them);
	tests.add("Should separate hit test occlusion from exclusion"s, should_separate_occlusion_from_exclusion);
	tests.add("Should hand the pointer to what an element holds"s, should_hand_the_pointer_to_what_an_element_holds);
}
