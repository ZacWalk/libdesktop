// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application bars with no window: how a bar's parts give way from either end, where the title bar puts
// its address box and the toolbars round it as the window narrows, which part of the title bar drags the window, how
// the status bar gives its text what its parts leave, which caption button shows, and how the title bar draws the
// application's logo.

#include "libdesktop/ui.h"
#include "libdesktop/ui/app_bars.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"
#include "controls_internal.h"

using namespace std::literals;

namespace
{
	ui::toolbar_ptr toolbar_of(const int buttons, const core::sizei extent = {30, 40})
	{
		std::vector<ui::command_ptr> commands;
		for (auto i = 0; i < buttons; ++i)
		{
			auto command = std::make_shared<ui::command>();
			command->text = std::format("Button {}", i);
			commands.push_back(std::move(command));
		}
		ui::toolbar_styles styles;
		styles.button_extent = extent;
		return ui::make_toolbar(styles, commands);
	}

	// The bars right-align their parts and give what is left to the title or the status. Short of room, a bar gives
	// up what is optional, then narrows what can narrow, and then drops whole parts from the leading end - the
	// trailing end, where the commands are, is the last to go, and the last part standing is clipped rather than lost.
	void should_arrange_a_bar_from_its_trailing_end()
	{
		constexpr core::recti bounds(10, 0, 410, 40);
		constexpr auto gap = 4;
		const std::vector<ui::bar_slot> slots = {
			{{100, 20}, 0, true}, // optional, like the thumbnail size
			{{150, 30}, 80},      // narrows, like the filter box
			{{120, 36}},          // fixed, like a toolbar
		};

		const auto roomy = ui::arrange_bar(bounds, slots, gap);
		assert_equal(true, roomy.slots[2] == core::recti(290, 2, 410, 38), "the last slot ends the bar, centred in it");
		assert_equal(true, roomy.slots[1] == core::recti(136, 5, 286, 35), "the one before it sits a gap to its left");
		assert_equal(true, roomy.slots[0] == core::recti(32, 10, 132, 30), "and so on, in declared order");
		assert_equal(true, roomy.remainder == core::recti(10, 0, 28, 40), "the leading end keeps what is left");

		const auto tight = ui::arrange_bar(core::recti(10, 0, 310, 40), slots, gap);
		assert_equal(true, tight.slots[0].is_empty(), "an optional slot is the first given up");
		assert_equal(150, tight.slots[1].width(), "while the others still fit at their size");
		assert_equal(true, tight.slots[2] == core::recti(190, 2, 310, 38), "and the trailing slot has not moved");

		const auto tighter = ui::arrange_bar(core::recti(10, 0, 220, 40), slots, gap);
		assert_equal(true, tighter.slots[0].is_empty(), "the optional slot stays given up");
		assert_equal(86, tighter.slots[1].width(), "a narrowing slot gives up width next");
		assert_equal(120, tighter.slots[2].width(), "before the trailing slot loses any");
		assert_equal(0, tighter.remainder.width(), "nothing is left for the status");

		const auto cramped = ui::arrange_bar(core::recti(10, 0, 150, 40), slots, gap);
		assert_equal(true, cramped.slots[1].is_empty(), "past its minimum a leading slot goes whole");
		assert_equal(true, cramped.slots[2] == core::recti(30, 2, 150, 38), "so the trailing slot still fits whole");

		const auto clipped = ui::arrange_bar(core::recti(10, 0, 70, 40), slots, gap);
		assert_equal(60, clipped.slots[2].width(), "a lone slot wider than the bar is cut to the bar");
		assert_equal(true, clipped.slots[2].right == 70, "from its leading end");

		const auto empty = ui::arrange_bar(bounds, {}, gap);
		assert_equal(true, empty.remainder == bounds, "a bar with nothing declared is all remainder");
	}

	// The status bar starts from both ends. What a view starts it with is arranged from the leading end, in the room
	// its trailing controls leave, by the same rules mirrored: short of room, the part furthest from the end it starts
	// from goes first. A part with nothing to show takes no room, not even the gap beside it.
	void should_arrange_a_bar_from_its_leading_end()
	{
		constexpr core::recti bounds(10, 0, 410, 40);
		constexpr auto gap = 4;
		const std::vector<ui::bar_slot> slots = {
			{{120, 36}}, // a toolbar, like the one Items starts its status bar with
			{{0, 0}},    // nothing to show
			{{150, 30}}, // text, like the totals
		};

		const auto roomy = ui::arrange_bar(bounds, slots, gap, ui::bar_alignment::leading);
		assert_equal(true, roomy.slots[0] == core::recti(10, 2, 130, 38),
		             "the first slot starts the bar, centred in it");
		assert_equal(true, roomy.slots[1].is_empty(), "a slot with nothing to show is not placed");
		assert_equal(true, roomy.slots[2] == core::recti(134, 5, 284, 35), "so the next sits one gap after the first");
		assert_equal(true, roomy.remainder == core::recti(288, 0, 410, 40), "and the trailing end keeps what is left");

		const auto cramped = ui::arrange_bar(core::recti(10, 0, 200, 40), slots, gap, ui::bar_alignment::leading);
		assert_equal(true, cramped.slots[2].is_empty(), "short of room the slot furthest from the start goes");
		assert_equal(true, cramped.slots[0] == core::recti(10, 2, 130, 38), "while the first keeps its place");

		const auto trailing = ui::arrange_bar(bounds, slots, gap);
		assert_equal(true, trailing.slots[1].is_empty(), "nor is one at the trailing end");
		assert_equal(true, trailing.slots[0] == core::recti(136, 2, 256, 38), "which leaves no gap for it either");
	}

	// A wide window centres the address box, half as wide as the toolbars leave and no wider than 1000 pixels, with the
	// history before it and what follows after it. Narrowed, the address keeps its width off centre and what follows
	// gives way to the main menu; narrower still, the history gives way to Back, and the address never runs into the
	// caption buttons.
	void should_centre_the_address_until_the_window_narrows()
	{
		ui::test::fake_measure_context mc({8, 16});
		auto leading = toolbar_of(5);
		auto leading_compact = toolbar_of(1);
		auto trailing = toolbar_of(3);
		auto trailing_compact = toolbar_of(1);
		auto caption = toolbar_of(3, {40, 40});
		ui::title_bar_parts parts;
		parts.leading = leading.get();
		parts.leading_compact = leading_compact.get();
		parts.trailing = trailing.get();
		parts.trailing_compact = trailing_compact.get();
		parts.caption = caption.get();

		const auto wide = ui::arrange_title_bar(mc, core::recti(0, 0, 3000, 48), parts);
		assert_equal(1000, wide.address.width(), "a wide window gives the address its most");
		assert_equal(1500, wide.address.center().x, "centred in the bar");
		assert_equal(true, wide.leading.get() == leading.get() && wide.trailing.get() == trailing.get(),
		             "with the whole history before it and all that follows after it");
		assert_equal(true, wide.leading_bounds.right < wide.address.left, "the history ends before the address");
		assert_equal(true, wide.trailing_bounds.left > wide.address.right, "what follows starts after it");
		assert_equal(true, wide.caption.right <= 3000 && wide.caption.width() == 120,
		             "the caption buttons end the bar");
		assert_equal(true, wide.title.right < wide.leading_bounds.left, "the name has the room before the history");

		const auto narrow = ui::arrange_title_bar(mc, core::recti(0, 0, 700, 48), parts);
		assert_equal(true, narrow.trailing.get() == trailing_compact.get(),
		             "narrowed, what follows gives way to the menu");
		assert_equal(true, narrow.address.right < narrow.trailing_bounds.left, "the address ends before the menu");
		if (platform::caption_buttons_on_left())
			assert_equal(true, narrow.caption.right < narrow.leading_bounds.left && narrow.trailing_bounds.right <= 700,
			             "caption leads on the left and menu ends within the bar");
		else assert_equal(true, narrow.trailing_bounds.right < narrow.caption.left, "which ends before the caption");
		assert_equal(true, narrow.leading_bounds.right < narrow.address.left, "and the history still starts it");

		const auto narrower = ui::arrange_title_bar(mc, core::recti(0, 0, 480, 48), parts);
		assert_equal(true, narrower.leading.get() == leading_compact.get(), "narrower, the history gives way to Back");
		if (platform::caption_buttons_on_left())
			assert_equal(true, narrower.caption.right < narrower.address.left && narrower.address.right <= 480,
			             "and the address stays off the left caption");
		else
			assert_equal(true, narrower.address.right < narrower.caption.left, "and the address stays off the caption");
	}

	// The title bar drags the window by its own ground: the name and the empty bar, not its toolbars or the address
	// box, which take their presses. Hiding the navigation puts the task's commands by the caption.
	void should_drag_the_window_by_the_title_bar_s_ground()
	{
		ui::test::fake_measure_context mc({8, 16});
		auto leading = toolbar_of(5);
		auto trailing = toolbar_of(2);
		auto trailing_compact = toolbar_of(1);
		auto caption = toolbar_of(3, {40, 40});
		ui::title_bar_parts parts;
		parts.leading = leading.get();
		parts.trailing = trailing.get();
		parts.trailing_compact = trailing_compact.get();
		parts.caption = caption.get();
		const auto bar = std::make_unique<ui::title_bar>(parts);
		bar->name(icon_index{}, "Application");
		ui::edit_styles styles;
		const auto address = ui::detail::make_edit(styles, "address", {});
		bar->address(address.get());

		const auto height = bar->measure(mc, 2000).cy;
		assert_equal(true, height >= ui::address_height(mc), "the bar is taller than its address box");
		bar->layout(mc, core::recti(0, 0, 2000, height));
		const auto& placed = bar->arrangement();
		assert_equal(true, address->is_visible() && address->bounds == placed.address,
		             "the address box holds the edit");
		assert_equal(false, bar->is_caption_area(placed.address.center()), "a press on the address is the edit's");
		assert_equal(false, bar->is_caption_area(placed.leading_bounds.center()), "one on a toolbar is the toolbar's");
		assert_equal(false, bar->is_caption_area(placed.caption.center()), "as one on a caption button is");
		assert_equal(true, bar->is_caption_area(bar->name_bounds().center()), "the name drags the window");
		assert_equal(true, bar->is_caption_area({placed.address.right + 2, 1}), "and so does the bar's own ground");
		assert_equal(false, bar->is_caption_area({10, height + 5}), "but nothing below the bar");
		assert_equal(4, static_cast<int>(bar->shown().size()), "the history, address, what follows and the caption");

		const auto task = toolbar_of(1, {60, 30});
		bar->navigation(false, task.get());
		bar->layout(mc, core::recti(0, 0, 2000, height));
		assert_equal(false, address->is_visible(), "a task hides the address");
		if (platform::caption_buttons_on_left())
			assert_equal(true, task->is_visible() && task->bounds.right == 2000 - mc.padding1 - mc.padding2,
			             "and puts its own bar at the right");
		else
			assert_equal(true, task->is_visible() && task->bounds.right == placed.caption.left - mc.padding2,
			             "and puts its own bar at the right, next to the caption buttons");
		const auto shown = bar->shown();
		assert_equal(true, std::ranges::find(shown, static_cast<ui::control*>(trailing_compact.get())) != shown.end(),
		             "keeping the menu");
		assert_equal(false, leading->is_visible(), "while the history goes");
	}

	void should_place_the_main_menu_with_the_address_bar_buttons()
	{
		ui::test::fake_measure_context mc({8, 16});
		auto opened = 0;
		const auto more = std::make_shared<ui::command>();
		more->text = "Settings and more";
		more->menu = [&opened]
		{
			++opened;
			return std::vector<ui::command_ptr>{std::make_shared<ui::command>()};
		};
		ui::toolbar_styles styles;
		styles.button_extent = {40, 40};

		auto leading = toolbar_of(5);
		auto leading_compact = toolbar_of(1);
		auto trailing = toolbar_of(3);
		auto menu = ui::make_toolbar(styles, {more});
		auto caption = toolbar_of(3, {40, 40});
		ui::title_bar_parts parts;
		parts.leading = leading.get();
		parts.leading_compact = leading_compact.get();
		parts.trailing = trailing.get();
		parts.menu = menu.get();
		parts.caption = caption.get();

		const auto wide = ui::arrange_title_bar(mc, core::recti(0, 0, 3000, 48), parts);
		assert_equal(40, wide.menu.width(), "the main menu's button has its place");
		assert_equal(wide.trailing_bounds.right + mc.padding1, wide.menu.left, "beside the address tools");
		if (platform::caption_buttons_on_left())
			assert_equal(true, wide.caption.right < wide.leading_bounds.left && wide.menu.right <= 3000,
			             "away from the left caption buttons");
		else assert_equal(true, wide.caption.left - wide.menu.right > mc.padding2, "away from the caption buttons");
		assert_equal(1500, wide.address.center().x, "and the address is still centred");

		const auto narrow = ui::arrange_title_bar(mc, core::recti(0, 0, 480, 48), parts);
		assert_equal(40, narrow.menu.width(), "narrowed, the window keeps it");
		assert_equal(narrow.trailing_bounds.right + mc.padding1, narrow.menu.left,
		             "and it stays beside the address tools without overlapping");
		auto no_tools = parts;
		no_tools.trailing = nullptr;
		const auto menu_alone = ui::arrange_title_bar(mc, core::recti(0, 0, 3000, 48), no_tools);
		assert_equal(menu_alone.address.right + mc.padding1, menu_alone.menu.left,
		             "the menu follows the address directly with no other tools");

		auto none = parts;
		none.menu = nullptr;
		const auto without = ui::arrange_title_bar(mc, core::recti(0, 0, 3000, 48), none);
		if (platform::caption_buttons_on_left())
			assert_equal(true, without.menu.is_empty() && without.trailing_bounds.right <= 3000,
			             "a bar with no such button has no place for one");
		else
			assert_equal(true, without.menu.is_empty() && without.trailing_bounds.right < without.caption.left,
			             "a bar with no such button has no place for one");

		const auto bar = std::make_unique<ui::title_bar>(parts);
		bar->name(icon_index{}, "Application");
		const auto height = bar->measure(mc, 1200).cy;
		ui::test::fake_window window(*bar, {1200, height});
		window.click(menu->button_bounds(more).center());
		assert_equal(1_z, window.menus.size(), "a press on the button drops its menu down");
		assert_equal(true, menu->open_menu(more), "and so does a key");
		assert_equal(2_z, window.menus.size(), "from the button");
		assert_equal(2, opened, "made as it opens each time");
		assert_equal(false, menu->open_menu(std::make_shared<ui::command>()), "a command it has no button for");

		const auto task = toolbar_of(1, {60, 30});
		bar->navigation(false, task.get());
		window.layout();
		const auto& hidden = bar->arrangement();
		const auto task_ok = platform::caption_buttons_on_left()
		                         ? hidden.caption.right < hidden.menu.left && hidden.menu.right < task->bounds.left &&
		                               task->bounds.right <= 1200
		                         : hidden.menu.right < task->bounds.left && task->bounds.right < hidden.caption.left;
		assert_equal(true, menu->is_visible() && !trailing->is_visible() && task_ok,
		             "a task keeps the menu, hides navigation-only trailing tools, and puts its own button next to "
		             "the window caption");
	}

	// The status bar's parts are kept clear of the corner the window is resized by; an optional part is the first
	// given up as the bar narrows, and the status text has what is left between the ends.
	void should_give_the_status_what_the_bar_s_parts_leave()
	{
		ui::test::fake_measure_context mc({8, 16});
		const auto bar = std::make_unique<ui::status_bar>();
		const auto lead = toolbar_of(1);
		const auto view = toolbar_of(3);
		const auto slider = ui::detail::make_slider(0, 10, {});
		bar->leading({{lead.get()}});
		bar->trailing({{view.get()}, {slider.get(), 100, true}});
		bar->text("12 photos");

		const auto height = bar->measure(mc, 1000).cy;
		bar->layout(mc, core::recti(0, 0, 1000, height));
		assert_equal(true, slider->is_visible() && slider->bounds.right <= 1000 - 2 * mc.handle_cxy,
		             "the trailing controls keep clear of the entire resize corner without insetting the bar");
		assert_equal(true, view->bounds.right < slider->bounds.left, "in the order given");
		assert_equal(true, bar->text_bounds().left > lead->bounds.right && bar->text_bounds().right < view->bounds.left,
		             "and the status sits between the ends");

		bar->layout(mc, core::recti(0, 0, 200, height));
		assert_equal(false, slider->is_visible(), "the optional part is the first to go");
		assert_equal(true, view->is_visible(), "before the commands");
	}

	// A bar borrows its parts from the application, which may let one go first, even between the bar's layout and its
	// drawing: the bar leaves it out of what it shows, draws and walks from then on, and never reaches it again.
	void should_leave_out_a_part_its_owner_has_let_go_of()
	{
		ui::test::fake_measure_context mc({8, 16});
		auto leading = toolbar_of(2);
		auto trailing = toolbar_of(1);
		auto caption = toolbar_of(3, {40, 40});
		ui::title_bar_parts parts;
		parts.leading = leading.get();
		parts.trailing = trailing.get();
		parts.caption = caption.get();
		const auto title = std::make_unique<ui::title_bar>(parts);
		title->name(icon_index{}, "Application");
		const auto height = title->measure(mc, 2000).cy;
		title->layout(mc, core::recti(0, 0, 2000, height));
		assert_equal(3_z, title->shown().size(), "the history, what follows and the caption");

		trailing.reset();
		ui::test::recording_draw_context dc;
		title->render(dc, {});
		auto walked = 0;
		title->visit_children([&walked](ui::element&) { ++walked; });
		assert_equal(2_z, title->shown().size(), "what the application let go of is left out of what the bar shows");
		assert_equal(2, walked, "and of its walk");
		assert_equal(false, static_cast<bool>(title->arrangement().trailing), "and of its arrangement");
		title->layout(mc, core::recti(0, 0, 2000, height));
		assert_equal(2_z, title->shown().size(), "laid out again, the bar arranges what is left");

		const auto status = std::make_unique<ui::status_bar>();
		const auto lead = toolbar_of(1);
		auto view = toolbar_of(3);
		status->leading({{lead.get()}});
		status->trailing({{view.get()}});
		status->text("12 photos");
		status->layout(mc, core::recti(0, 0, 1000, status->measure(mc, 1000).cy));
		view.reset();
		status->render(dc, {});
		const auto shown = status->shown();
		assert_equal(true, shown.size() == 1 && shown.front() == lead.get(), "the status bar keeps what is left");
	}

	// Maximize shows while the window is restored and Restore while it is maximized, each the button snap layouts are
	// offered over; close runs what the application says closing means.
	void should_show_the_caption_button_that_applies()
	{
		auto closed = 0;
		const auto commands = ui::make_caption_commands(ui::no_frame(), [&closed] { ++closed; });
		assert_equal(4, static_cast<int>(commands.size()), "minimize, maximize, restore and close");
		const size_t max_i = platform::caption_buttons_on_left() ? 2 : 1;
		const size_t res_i = platform::caption_buttons_on_left() ? 3 : 2;
		const size_t cls_i = platform::caption_buttons_on_left() ? 0 : 3;
		assert_equal(true, commands[max_i]->visible && !commands[res_i]->visible,
		             "a window not maximized offers Maximize");
		assert_equal(true, ui::is_maximize_caption(*commands[max_i]) && ui::is_maximize_caption(*commands[res_i]),
		             "both are the maximize caption button");
		commands[cls_i]->invoke();
		assert_equal(1, closed, "close runs the application's close");
		assert_equal(false, ui::update_caption_commands(commands, ui::no_frame()),
		             "nothing changed, nothing to update");
	}

	// Artwork as platform::load_app_icon gives it, 128 pixels square with straight alpha: an opaque red square in the
	// middle of a transparent ground whose colour is black.
	core::surface_ptr red_square_artwork()
	{
		auto artwork = std::make_shared<core::surface>();
		artwork->alloc(128, 128, core::pixel_format::bgra8);
		for (auto y = 0; y < 128; ++y)
		{
			auto* pixel = artwork->pixels_line(y);
			for (auto x = 0; x < 128; ++x, pixel += 4)
			{
				const uint8_t inside = x >= 40 && x < 88 && y >= 40 && y < 88 ? 255 : 0;
				pixel[0] = 0;
				pixel[1] = 0;
				pixel[2] = inside;
				pixel[3] = inside;
			}
		}
		return artwork;
	}

	// The application's artwork comes before the name and larger than an icon, as Diffractor draws its logo: a line of
	// the title face and its padding square, centred in the bar. It is reduced to the size it is shown at with its
	// colours weighted by their alpha, so its antialiased edges keep their colour rather than darkening towards the
	// transparent ground, and it is reduced once, until the graphics it was made for are freed.
	void should_draw_the_application_s_logo_before_its_name()
	{
		ui::test::fake_measure_context mc({8, 16});
		auto leading = toolbar_of(2);
		auto trailing = toolbar_of(1);
		auto caption = toolbar_of(3, {40, 40});
		ui::title_bar_parts parts;
		parts.leading = leading.get();
		parts.trailing = trailing.get();
		parts.caption = caption.get();
		const auto bar = std::make_unique<ui::title_bar>(parts);
		bar->name(icon_index{}, "Application");
		bar->logo(red_square_artwork());

		const auto side = mc.text_line_height(render::font_face::title) + mc.padding2;
		const auto height = bar->measure(mc, 2000).cy;
		bar->layout(mc, core::recti(0, 0, 2000, height));
		const auto name = bar->name_bounds();
		assert_equal(true, side > mc.icon_cxy, "the logo is larger than an icon");
		assert_equal(side, name.height(), "and the name is as tall as the logo");

		ui::test::recording_draw_context dc;
		bar->render(dc, {});
		assert_equal(1, static_cast<int>(dc.textures.size()), "the logo is drawn");
		const auto drawn = dc.textures.front();
		const auto top = (height - side) / 2;
		assert_equal(true, drawn.bounds == core::recti(name.left, top, name.left + side, top + side),
		             "at the start of the name, centred in the bar");
		const auto reduced = drawn.texture ? drawn.texture->surface : nullptr;
		assert_equal(true, reduced && reduced->dimensions() == core::sizei{side, side},
		             "reduced to the size it is shown at");
		const auto text = std::ranges::find(dc.texts, std::string("Application"),
		                                    &ui::test::fake_draw_context::text_draw::text);
		assert_equal(true, text != dc.texts.end() && text->x >= drawn.bounds.right + mc.padding2,
		             "with the name after it");

		auto edges = 0;
		auto darkened = 0;
		for (auto y = 0; reduced && y < side; ++y)
		{
			const auto* pixel = reduced->pixels_line(y);
			for (auto x = 0; x < side; ++x, pixel += 4)
			{
				if (pixel[3] == 0 || pixel[3] == 255) continue;
				++edges;
				if (pixel[2] < 240) ++darkened;
			}
		}
		assert_equal(true, edges > 0, "the square's edges are antialiased");
		assert_equal(0, darkened, "and keep its red rather than darkening towards the transparent ground");

		bar->render(dc, {});
		assert_equal(true, dc.textures.back().texture == drawn.texture && drawn.texture->updates == 1,
		             "drawn again, the reduction is not made again");
		bar->dispatch_event({ui::element_event_type::free_graphics_resources, {}});
		bar->render(dc, {});
		assert_equal(true, dc.textures.back().texture && dc.textures.back().texture != drawn.texture,
		             "until the graphics it was made for are freed");
	}

	void should_place_caption_buttons_on_the_left_when_requested()
	{
		ui::test::fake_measure_context mc({8, 16});
		auto leading = toolbar_of(5);
		auto leading_compact = toolbar_of(1);
		auto trailing = toolbar_of(3);
		auto trailing_compact = toolbar_of(1);
		auto menu = toolbar_of(1, {40, 40});
		auto caption = toolbar_of(3, {40, 40});
		ui::title_bar_parts parts;
		parts.leading = leading.get();
		parts.leading_compact = leading_compact.get();
		parts.trailing = trailing.get();
		parts.trailing_compact = trailing_compact.get();
		parts.menu = menu.get();
		parts.caption = caption.get();

		const auto wide = ui::arrange_title_bar(mc, core::recti(0, 0, 1600, 48), parts, true);
		assert_equal(mc.padding1, wide.caption.left, "left-side caption starts at the leading edge");
		assert_equal(120, wide.caption.width(), "keeping its full width");
		assert_equal(true, wide.title.left > wide.caption.right, "title begins after the left-side caption");
		assert_equal(true, wide.leading_bounds.left > wide.caption.right, "history sits to the right of the caption");
		assert_equal(true, wide.address.right < wide.trailing_bounds.left, "trailing tools follow the address");
		assert_equal(true, wide.menu.right <= 1600 - mc.padding1, "menu stays within the trailing edge");

		const auto narrow = ui::arrange_title_bar(mc, core::recti(0, 0, 560, 48), parts, true);
		assert_equal(mc.padding1, narrow.caption.left, "narrowed, left-side caption keeps its leading place");
		assert_equal(true, narrow.address.left >= narrow.caption.right,
		             "and the address never overlaps the left-side caption");
		assert_equal(true, narrow.menu.right <= 560 - mc.padding1, "nor overflows the right edge");

		auto native_parts = parts;
		native_parts.native_insets = {.left = 92, .right = 0, .height = 36, .native_buttons = true};
		const auto native_wide = ui::arrange_title_bar(mc, core::recti(0, 0, 1600, 48), native_parts, true);
		assert_equal(true, native_wide.caption.is_empty(), "native OS traffic lights omit custom caption buttons");
		assert_equal(true, native_wide.title.left >= 92 + mc.padding2,
		             "title starts clear of the native traffic-light inset");
	}

	void should_wire_title_bar_from_window_frame()
	{
		struct inset_frame final : ui::null_frame
		{
			platform::titlebar_insets native_titlebar_insets() const override
			{
				return {.left = 88, .right = 0, .height = 32, .native_buttons = true};
			}
		};

		inset_frame frame;
		auto address = ui::detail::make_edit({}, "hello", {});
		auto menu_cmd = std::make_shared<ui::command>();
		menu_cmd->text = "Menu";

		auto bar = ui::make_title_bar(frame, {}, icon_index{}, "Demo", address.get(), menu_cmd);
		assert_equal_strict("Demo"s, bar->name(), "make_title_bar sets the bar name");
		assert_equal(true, bar->address() == address.get(), "make_title_bar binds the address control");
		assert_equal(true, bar->native_insets().native_buttons, "make_title_bar copies native titlebar insets");
		assert_equal(88, bar->native_insets().left, "preserving the native inset width");
	}
}

void register_ui_app_bars_tests(test_registry& tests)
{
	tests.add("Should arrange a bar from its trailing end"s, should_arrange_a_bar_from_its_trailing_end);
	tests.add("Should arrange a bar from its leading end"s, should_arrange_a_bar_from_its_leading_end);
	tests.add("Should centre the address until the window narrows"s,
	          should_centre_the_address_until_the_window_narrows);
	tests.add("Should drag the window by the title bar's ground"s, should_drag_the_window_by_the_title_bar_s_ground);
	tests.add("Should place the main menu with the address bar buttons"s,
	          should_place_the_main_menu_with_the_address_bar_buttons);
	tests.add("Should give the status what the bar's parts leave"s, should_give_the_status_what_the_bar_s_parts_leave);
	tests.add("Should leave out a part its owner has let go of"s, should_leave_out_a_part_its_owner_has_let_go_of);
	tests.add("Should show the caption button that applies"s, should_show_the_caption_button_that_applies);
	tests.add("Should draw the application's logo before its name"s,
	          should_draw_the_application_s_logo_before_its_name);
	tests.add("Should place caption buttons on the left when requested"s,
	          should_place_caption_buttons_on_the_left_when_requested);
	tests.add("Should wire title bar from window frame"s, should_wire_title_bar_from_window_frame);
}
