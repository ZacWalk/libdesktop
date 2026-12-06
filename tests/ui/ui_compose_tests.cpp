// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: An interface composed with compose.h, worked headlessly in ui::test::fake_window: columns, rows, stacks and
// scrolled regions laid out as their options say; tab views and strips worked by the pointer and the keys; the
// drop-down list chosen from by the keys, the wheel and its menu; a radio group moved along by the arrows; the progress
// bar drawn; and the chrome drawn as shapes where the application gave it no glyphs, and as its glyphs where it did.

#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/app_bars.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

using namespace std::literals;

namespace
{
	// As large as it is made, so a layout test sees only the arrangement the layout chose.
	class sized_element final : public ui::element
	{
		core::sizei _desired;

	public:
		explicit sized_element(const core::sizei desired) : _desired(desired) { padding(0); }

		core::sizei measure(render::measure_context& /*mc*/, const int width_limit) const override
		{
			return {std::min(_desired.cx, width_limit), _desired.cy};
		}
	};

	std::unique_ptr<sized_element> sized(const int cx, const int cy)
	{
		return std::make_unique<sized_element>(core::sizei{cx, cy});
	}

	platform::key_state control_key(const bool shift = false)
	{
		platform::key_state keys;
		keys.control = true;
		keys.shift = shift;
		return keys;
	}

	core::pointi middle_of(const core::recti r)
	{
		return r.center();
	}

	// The controls of a kind a tree holds, in its order.
	template <class T> std::vector<T*> controls_in(ui::element& root)
	{
		std::vector<T*> found;
		ui::walk_tree(root, {}, true, [&found](ui::element& e, core::pointi, bool, bool)
		{
			if (e.kind != ui::element_kind::control) return;
			if (auto* const typed = dynamic_cast<T*>(&e)) found.push_back(typed);
		});
		return found;
	}

	// What a control draws, laid out at bounds.
	void paint(ui::test::fake_draw_context& dc, ui::control& c, const core::recti bounds)
	{
		ui::test::fake_measure_context mc;
		c.layout(mc, bounds);
		c.render(dc, {});
	}

	// Whether a colour is the one asked for, give or take its float channels' rounding.
	bool close_to(const core::color c, const core::color32 expected)
	{
		const auto near = [](const float channel, const uint32_t wanted)
		{
			return std::abs(channel * 255.0f - static_cast<float>(wanted)) < 1.5f;
		};
		return near(c.r, core::get_r(expected)) && near(c.g, core::get_g(expected)) && near(c.b, core::get_b(expected));
	}

	bool drew_text_in(const ui::test::fake_draw_context& dc, const render::font_face font)
	{
		return std::ranges::any_of(dc.texts, [font](const auto& t) { return t.font == font && !t.text.empty(); });
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Layout
///////////////////////////////////////////////////////////////////////////////////////////////////

// A column stacks what it holds across its width, a row centres it across its height, and their gap, padding and
// justification are the flex container's.
static void should_lay_out_columns_and_rows_as_their_options_say()
{
	ui::test::fake_measure_context mc;

	sized_element* a = nullptr;
	sized_element* b = nullptr;
	const auto column = ui::column({.gap = 8, .padding = 16}, ui::bind(a, sized(100, 20)), nullptr,
	                               ui::bind(b, sized(60, 30)));
	assert_equal(2_z, column->size(), "a null is left out");
	assert_equal(true, column->measure(mc, 400) == core::sizei(400, 90), "as tall as what it holds, gaps and padding");
	column->layout(mc, {0, 0, 400, 300});
	assert_equal(true, a->bounds == core::recti(16, 16, 384, 36),
	             "each stretched across the column inside its padding");
	assert_equal(true, b->bounds == core::recti(16, 44, 384, 74), "the next below it, a gap apart");

	sized_element* c = nullptr;
	sized_element* d = nullptr;
	const auto row = ui::row({.justify = ui::flex_justify::end, .gap = 8}, ui::bind(c, sized(100, 20)),
	                         ui::bind(d, sized(60, 30)));
	row->layout(mc, {0, 0, 400, 30});
	assert_equal(true, c->bounds == core::recti(232, 5, 332, 25),
	             "a row's justified to its end, each centred across it");
	assert_equal(true, d->bounds == core::recti(340, 0, 400, 30), "the last at the end");

	sized_element* f = nullptr;
	const auto spaced = ui::row(sized(50, 10), ui::spacer(), ui::bind(f, sized(50, 10)));
	spaced->layout(mc, {0, 0, 300, 10});
	assert_equal(true, f->bounds == core::recti(250, 0, 300, 10), "a spacer takes what the row leaves");

	sized_element* h = nullptr;
	const auto grown_row = ui::row(sized(50, 10), ui::spacer(20), ui::grow(ui::bind(h, sized(50, 10))));
	grown_row->layout(mc, {0, 0, 300, 10});
	assert_equal(true, h->bounds == core::recti(70, 0, 300, 10), "a fixed spacer keeps its length and grow the rest");

	std::vector<ui::element_ptr> cells;
	cells.push_back(sized(60, 10));
	cells.push_back(sized(60, 10));
	sized_element* cell2 = nullptr;
	cells.push_back(ui::bind(cell2, sized(60, 10)));
	const auto wrapped = ui::row({.wrap = true, .gap = 4}, std::move(cells));
	wrapped->layout(mc, {0, 0, 130, 40});
	assert_equal(true, cell2->bounds == core::recti(0, 14, 60, 24), "a wrapping row starts another line");

	ui::elements* growing = nullptr;
	const auto col = ui::column(ui::bind(growing, ui::row({.grow = true}, sized(10, 10))), sized(10, 10));
	col->layout(mc, {0, 0, 100, 100});
	assert_equal(90, growing->bounds.height(), "a row that grows takes what its column leaves");
}

// A stack overlays what it holds, each filling it or placed as it is aligned, and the pointer goes to the one in front.
static void should_overlay_what_a_stack_holds()
{
	ui::test::fake_measure_context mc;

	sized_element* back = nullptr;
	auto badge_owned = sized(20, 10);
	badge_owned->flex.align_self = ui::flex_align::end;
	auto* const badge = badge_owned.get();
	const auto overlaid = ui::stack(ui::bind(back, sized(100, 50)), std::move(badge_owned));
	overlaid->layout(mc, {0, 0, 200, 100});
	assert_equal(true, back->bounds == core::recti(0, 0, 200, 100), "the first fills the stack");
	assert_equal(true, badge->bounds == core::recti(180, 90, 200, 100), "one aligned to the end sits in its corner");

	sized_element* middle = nullptr;
	const auto centred = ui::stack(ui::flex_align::center, ui::bind(middle, sized(20, 10)));
	assert_equal(true, centred->measure(mc, 100) == core::sizei(20, 10), "as large as the largest it holds");
	centred->layout(mc, {0, 0, 100, 50});
	assert_equal(true, middle->bounds == core::recti(40, 20, 60, 30), "centred both ways");

	auto pressed = 0;
	ui::test::fake_window window(ui::stack(ui::push_button("Under", [&pressed] { pressed += 1; }),
	                                       ui::push_button("Over", [&pressed] { pressed += 10; })),
	                             {200, 100});
	window.click({100, 50});
	assert_equal(10, pressed, "a press goes to the control in front");
}

// A scrolled region is as tall as the room it is given, and the wheel moves what it holds - the controls among it found
// where they are drawn.
static void should_scroll_a_region_taller_than_its_room()
{
	auto pressed = 0;
	sized_element* top = nullptr;
	ui::button* button = nullptr;
	ui::element* region = nullptr;
	ui::test::fake_window window(ui::column(
									 ui::bind(region,
	                                          ui::scroll(ui::column(ui::bind(top, sized(100, 300)),
	                                                                ui::bind(button, ui::push_button("Go", [&pressed]
	{ ++pressed; })))))),
	                             {200, 100});

	assert_equal(100, region->bounds.height(), "the region shrinks to the room its column has");
	assert_equal(true, top->bounds.width() == 200 - window.measure_context.scroll_width,
	             "what it holds makes way for the bar");
	const auto before = button->frame_bounds();
	assert_equal(true, before.top >= 300, "a control below the room is out of sight");
	assert_equal(true, button->hit_bounds().is_empty(), "a scrolled-out control is clipped out of hit bounds");
	window.click(before.center());
	assert_equal(0, pressed, "pressing where a scrolled-out control lies does not activate it");

	// Focusing the scrolled-out control scrolls the region to reveal it.
	window.input->focus(button);
	assert_equal(true, button->frame_bounds().bottom <= region->bounds.bottom,
	             "focusing a scrolled-out control reveals it");
	assert_equal(false, button->hit_bounds().is_empty(), "and makes it hittable");

	// Scroll back to the top, then scroll down with the wheel to verify wheel scrolling too.
	region->wheel({50, 50}, {}, 1000);
	window.input->layout();
	assert_equal(before.top, button->frame_bounds().top, "the wheel scrolls back to the top");

	// The content is 332 tall in 100 of room, so it scrolls no further than 232.
	assert_equal(true, region->wheel({50, 50}, {}, -240), "the wheel scrolls it");
	window.input->layout();
	assert_equal(before.top - 232, button->frame_bounds().top, "the control moved with what it is in, to its end");
	window.click(button->frame_bounds().center());
	assert_equal(1, pressed, "and is pressed where it is drawn");
	assert_equal(false, region->wheel({50, 50}, {}, 1000) && region->wheel({50, 50}, {}, 1000),
	             "and it stops at the top");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Tabs
///////////////////////////////////////////////////////////////////////////////////////////////////

// A tab view shows one page at a time: a press on a tab or the keys on the strip choose another, and Ctrl+Tab reaches
// it from a control on the page, whose keyboard goes to the strip as its page is put away.
static void should_switch_tab_pages_by_click_and_keys()
{
	std::vector<int> heard;
	ui::button* general = nullptr;
	auto view = ui::tabs({{"One", ui::column(ui::label("First"))},
	                      {"Two", ui::column(ui::bind(general, ui::checkbox("Wrap", false)))},
	                      {"Three", ui::column(ui::label("Third"))}},
	                     {.selected = [&heard](const int index) { heard.push_back(index); }});
	ui::test::fake_window window(*view, {400, 200});
	auto* const strip = view->strip();

	assert_equal(0, view->selected(), "the first page shows first");
	assert_equal(true, view->page(0)->is_visible() && !view->page(1)->is_visible(), "and it alone");
	assert_equal(true, strip->bounds.height() > 0 && view->page(0)->bounds.top == strip->bounds.bottom,
	             "under its strip");

	const auto layouts = window.layouts;
	window.click(middle_of(strip->tab_bounds(1)));
	assert_equal(1, view->selected(), "a press on a tab shows its page");
	assert_equal(true, view->page(1)->is_visible() && !view->page(0)->is_visible(), "putting the other away");
	assert_equal(true, heard == std::vector<int>{1}, "and the owner hears which");
	assert_equal(true, window.layouts > layouts, "and the window lays it out again");
	assert_equal(true, window.input->focused() == strip, "the strip takes the keyboard from the press");

	window.key(platform::key::right);
	assert_equal(2, view->selected(), "Right chooses the next");
	window.key(platform::key::right);
	assert_equal(0, view->selected(), "and goes round from the last to the first");
	window.key(platform::key::left);
	assert_equal(2, view->selected(), "and Left back round");
	window.key(platform::key::tab, control_key());
	assert_equal(0, view->selected(), "Ctrl+Tab goes round to the first");
	window.key(platform::key::tab, control_key(true));
	assert_equal(2, view->selected(), "and Ctrl+Shift+Tab back to the last");
	window.key(platform::key::home);
	assert_equal(0, view->selected(), "Home chooses the first");
	window.key(platform::key::page_up, control_key());
	assert_equal(2, view->selected(), "and Ctrl+Page Up the one before, round");
	window.key(platform::key::page_down, control_key());
	assert_equal(0, view->selected(), "Ctrl+Page Down the next");

	view->select(1);
	assert_equal(1, view->selected(), "code shows a page");
	assert_equal(true, heard.back() == 0, "which the owner is not told of");
	assert_equal(1, strip->selected(), "and the strip shows its tab chosen");

	general->focus();
	assert_equal(true, window.input->focused() == general, "a control on the page has the keyboard");
	assert_equal(true, window.key(platform::key::tab, control_key()), "Ctrl+Tab reaches the view from it");
	assert_equal(2, view->selected(), "and shows the next page");
	assert_equal(true, window.input->focused() == strip, "the keyboard going to the strip as its page went");

	window.key(platform::key::tab);
	assert_equal(true, window.input->focused() == strip, "Tab passes over the controls of pages put away");
	view->select(1);
	window.key(platform::key::tab);
	assert_equal(true, window.input->focused() == general, "and on to those of the page shown");
}

// A tab view of closable tabs takes a page out by its tab's button or a middle click, and the strip measures its
// tabs again.
static void should_close_and_add_a_tab_views_pages()
{
	auto added = 0;
	ui::tab_events events;
	events.add = [&added]
	{
		++added;
	};
	const auto view = ui::tabs({{"One", ui::label("1")}, {"Two", ui::label("2")}, {"Three", ui::label("3")}},
	                           std::move(events), {.closable = true, .add_button = true});
	view->select(2);
	ui::test::fake_window window(*view, {600, 200});
	auto* const strip = view->strip();
	assert_equal(2, view->selected(), "the page asked for shows first");

	window.click(middle_of(strip->close_bounds(0)));
	assert_equal(2_z, view->size(), "a tab's button closes its page");
	assert_equal(1, view->selected(), "the one shown keeping its place");
	assert_equal_strict("Two", strip->titles().front(), "and the strip shows those left");

	window.middle_click(middle_of(strip->tab_bounds(1)));
	assert_equal(1_z, view->size(), "and so does a middle click on its tab");
	assert_equal(0, view->selected(), "the one before it shown where it was");
	assert_equal(true, view->page(0)->is_visible(), "and visible");

	window.click(middle_of(strip->add_bounds()));
	assert_equal(1, added, "the add button asks the owner for a page");
	view->add({"Four", ui::label("4")});
	assert_equal(2, static_cast<int>(strip->titles().size()), "which it adds");
	assert_equal(0, view->selected(), "leaving the page shown");
	view->title(1, "Renamed");
	assert_equal_strict("Renamed", strip->titles().back(), "and a page renamed renames its tab");
}

// A strip alone - over a document an application shows itself - leaves the keyboard where it was when pressed, asks
// its owner to close a tab or add one, and draws the chosen tab raised, with its accent.
static void should_work_a_strip_of_document_tabs()
{
	std::vector<int> chosen;
	std::vector<int> closed;
	auto added = 0;
	const auto strip = ui::make_tab_strip({"a.fdr", "b.fdr", "c.fdr"}, 0,
	                                      {.selected = [&chosen](const int i) { chosen.push_back(i); },
	                                       .close = [&closed](const int i) { closed.push_back(i); },
	                                       .add = [&added] { ++added; }},
	                                      {.look = ui::tab_look::page,
	                                       .closable = true,
	                                       .add_button = true,
	                                       .takes_keyboard = false,
	                                       .max_tab_width = 120,
	                                       .accent = 0x00bd6c0f});
	ui::test::fake_window window(*strip, {600, 34});

	assert_equal(true, strip->tab_bounds(1) == core::recti(120, 0, 240, 34), "the tabs share the strip to their most");
	assert_equal(true, strip->add_bounds() == core::recti(360, 0, 394, 34), "the add button follows the last");
	window.click(middle_of(strip->tab_bounds(1)));
	assert_equal(true, chosen == std::vector<int>{1}, "a press chooses a tab");
	assert_equal(true, window.input->focused() == nullptr, "leaving the keyboard where it was");
	window.key(platform::key::tab);
	assert_equal(true, window.input->focused() == nullptr, "as Tab does");
	window.click(middle_of(strip->close_bounds(2)));
	window.middle_click(middle_of(strip->tab_bounds(0)));
	assert_equal(true, closed == std::vector<int>{2, 0}, "its button and a middle click ask to close a tab");
	assert_equal(3, static_cast<int>(strip->titles().size()), "which only the owner does");
	window.click(middle_of(strip->add_bounds()));
	assert_equal(1, added, "and the add button asks for one");

	strip->tabs({"a.fdr", "b.fdr \xE2\x80\xA2"}, 1);
	assert_equal(true, chosen.size() == 1, "tabs given from code are not reported");

	ui::test::fake_draw_context dc;
	window.paint(dc);
	assert_equal(true, !dc.polygons.empty(), "the chosen tab is raised");
	assert_equal(true, std::ranges::any_of(dc.fills, [](const auto& f) { return close_to(f.color, 0x00bd6c0f); }),
	             "with a line of its accent");
	assert_equal(true, std::ranges::any_of(dc.texts, [](const auto& t) { return t.text == "b.fdr \xE2\x80\xA2"; }),
	             "and its title");
	assert_equal(6_z, dc.lines.size(), "a cross on each tab's close button, and the add button's plus");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Drop-down list, radio group and progress
///////////////////////////////////////////////////////////////////////////////////////////////////

// A drop-down list chooses by the arrows, Home and End, by the wheel while it has the keyboard, and from the menu a
// press drops down; what code chooses is not reported.
static void should_choose_from_a_dropdown_by_keys_wheel_and_click()
{
	std::vector<int> heard;
	ui::dropdown_list* list = nullptr;
	ui::test::fake_window window(ui::column(ui::bind(list, ui::dropdown({"Red", "Green", "Blue"}, 0,
	                                                                    [&heard](const int i) { heard.push_back(i); })),
	                                        ui::push_button("Other", {})),
	                             {300, 200});

	assert_equal(true, list->bounds.height() > 0 && list->bounds.width() > 0, "it is as large as it asks");
	assert_equal(false, window.wheel(list->frame_bounds().center(), -120),
	             "the wheel passes over it without the keyboard");
	assert_equal(0, list->selected(), "choosing nothing");

	list->focus();
	window.key(platform::key::down);
	assert_equal(1, list->selected(), "Down chooses the next");
	window.key(platform::key::end);
	assert_equal(2, list->selected(), "End the last");
	window.key(platform::key::down);
	assert_equal(2, list->selected(), "and Down stops there");
	assert_equal(true, window.wheel(list->frame_bounds().center(), 120), "the wheel turned away from the user");
	assert_equal(1, list->selected(), "chooses the one before while it has the keyboard");
	assert_equal(true, heard == std::vector<int>{1, 2, 1}, "and the owner hears each");
	assert_equal_strict("Green", list->text(), "showing it");

	window.click(list->frame_bounds().center());
	assert_equal(1_z, window.menus.size(), "a press drops the list down");
	const auto& menu = window.menus.front();
	assert_equal(3_z, menu.size(), "every one of it");
	assert_equal(true, menu[1]->checked && !menu[0]->checked, "the one chosen checked");
	menu[2]->invoke();
	assert_equal(2, list->selected(), "and the one picked from it is chosen");
	assert_equal(2, heard.back(), "which the owner hears");

	list->select(0);
	list->items({"Small", "Large"}, 1);
	assert_equal(true, heard.size() == 4, "what code chooses is not reported");
	assert_equal_strict("Large", list->text(), "and another list shows its own");
}

// The buttons of a radio group are a group of their own: one checked, the arrows moving along it, round, checking each
// they land on, and the owner hearing the option.
static void should_move_along_a_radio_group_by_arrows()
{
	std::vector<int> sizes;
	std::vector<int> colours;
	ui::elements* size = nullptr;
	ui::elements* colour = nullptr;
	ui::test::fake_window window(ui::column(ui::bind(size,
	                                                 ui::radio_group({"Small", "Medium", "Large"}, 1,
	                                                                 [&sizes](const int i) { sizes.push_back(i); })),
	                                        ui::bind(colour, ui::radio_group({"Red", "Blue"}, 0, [&colours](const int i)
	{ colours.push_back(i); }, ui::flex_direction::row))),
	                             {400, 300});
	const auto buttons = controls_in<ui::button>(*size);
	const auto others = controls_in<ui::button>(*colour);
	assert_equal(3_z, buttons.size(), "a button an option");
	assert_equal(true, !buttons[0]->checked() && buttons[1]->checked(), "the one selected checked");

	window.click(buttons[0]->frame_bounds().center());
	assert_equal(true, sizes == std::vector<int>{0}, "a press checks one");
	assert_equal(true, !buttons[1]->checked(), "unchecking the one before");
	window.key(platform::key::down);
	assert_equal(true, sizes.back() == 1 && buttons[1]->has_focus(), "Down moves along and checks");
	window.key(platform::key::down);
	window.key(platform::key::down);
	assert_equal(0, sizes.back(), "round from the last to the first");
	window.key(platform::key::up);
	assert_equal(2, sizes.back(), "and Up back round");
	assert_equal(true, others[0]->checked() && colours.empty(), "the other group is left alone");
	assert_equal(true, others[0]->traits.radio_group != buttons[0]->traits.radio_group, "being a group of its own");
}

// A progress bar draws its pill along it, filled as far as the work has got; one sliding while how much is unknown is
// drawn again each tick.
static void should_draw_progress()
{
	auto bar_owned = ui::progress(0.5);
	auto* const bar = bar_owned.get();
	ui::test::fake_draw_context dc;
	paint(dc, *bar, {0, 0, 200, 8});
	assert_equal(2_z, dc.fills.size(), "a track and what is done");
	assert_equal(200, dc.fills[0].rect.width(), "the track along the bar");
	assert_equal(100, dc.fills[1].rect.width(), "and half of it done");
	assert_equal(false, bar->can_focus(), "it takes no keyboard");

	bar->value(1.0);
	dc.reset();
	bar->render(dc, {});
	assert_equal(200, dc.fills.back().rect.width(), "done, it is full");

	ui::progress_bar* busy = nullptr;
	ui::test::fake_window window(ui::column(std::move(bar_owned), ui::bind(busy, ui::progress(std::nullopt))),
	                             {200, 40});
	window.invalidated.clear();
	window.input->tick();
	assert_equal(true,
	             std::ranges::any_of(window.invalidated,
	                                 [busy](const core::recti& r) { return r == busy->frame_bounds(); }),
	             "one sliding is drawn again each tick");
	assert_equal(false,
	             std::ranges::any_of(window.invalidated,
	                                 [bar](const core::recti& r) { return r == bar->frame_bounds(); }),
	             "one that is not, is not");
	assert_equal(false, busy->value().has_value(), "how much is unknown");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The chrome
///////////////////////////////////////////////////////////////////////////////////////////////////

// With no glyphs from the application, check boxes, radio buttons and the caption buttons are drawn as shapes, so a
// new application's are seen; with its glyphs, they are drawn as its glyphs and nothing else.
static void should_draw_the_chrome_as_shapes_without_glyphs()
{
	const auto saved = ui::chrome_icons();
	const core::scope_exit restore([saved] { ui::set_chrome_icons(saved); });
	ui::set_chrome_icons({});

	ui::test::fake_draw_context dc;
	paint(dc, *ui::checkbox("Off", false), {0, 0, 200, 30});
	assert_equal(1_z, dc.polygons.size(), "an unchecked box is outlined");
	assert_equal(true, dc.polygons[0].style.has_border() && !dc.polygons[0].style.fill.is_visible(), "and empty");

	dc.reset();
	paint(dc, *ui::checkbox("On", true), {0, 0, 200, 30});
	assert_equal(true, dc.polygons.size() == 1 && dc.polygons[0].style.fill.is_visible(), "a checked one is filled");
	assert_equal(1_z, dc.polylines.size(), "and ticked");

	const auto radio_box = ui::radio_group({"No", "Yes"}, 1);
	const auto radios = controls_in<ui::button>(*radio_box);
	dc.reset();
	paint(dc, *radios[0], {0, 0, 200, 30});
	assert_equal(1_z, dc.polygons.size(), "a radio button is a ring");
	dc.reset();
	paint(dc, *radios[1], {0, 0, 200, 30});
	assert_equal(2_z, dc.polygons.size(), "with its middle filled while checked");

	const auto caption = ui::make_toolbar({}, ui::make_caption_commands(ui::no_frame()));
	dc.reset();
	paint(dc, *caption, {0, 0, 300, 40});
	assert_equal(3_z, dc.lines.size(), "minimize is a line and close a cross");
	assert_equal(1_z, dc.polygons.size(), "and maximize a square");
	assert_equal(false, drew_text_in(dc, render::font_face::small_icons), "drawn with no glyph");

	constexpr auto glyph = [](const uint32_t code)
	{
		return static_cast<icon_index>(code);
	};
	ui::set_chrome_icons({.check = glyph(0xE001),
	                      .checkbox_off = glyph(0xE002),
	                      .checkbox_on = glyph(0xE003),
	                      .radio_off = glyph(0xE004),
	                      .radio_on = glyph(0xE005),
	                      .close = glyph(0xE006),
	                      .maximize = glyph(0xE007),
	                      .minimize = glyph(0xE008),
	                      .restore = glyph(0xE009)});

	for (const auto checked : {false, true})
	{
		const auto button = ui::checkbox(checked ? "On" : "Off", checked);
		dc.reset();
		paint(dc, *button, {0, 0, 200, 30});
		assert_equal(true, dc.polygons.empty() && dc.polylines.empty(), "a box with its glyph draws no shape");
		assert_equal(true, drew_text_in(dc, render::font_face::icons), "but the glyph");
		assert_equal(checked, !dc.fills.empty(), "over the accent where it is checked, as it always was");
	}

	dc.reset();
	paint(dc, *radios[1], {0, 0, 200, 30});
	assert_equal(true, dc.polygons.empty() && drew_text_in(dc, render::font_face::icons), "and so does a radio button");

	const auto glyphs = ui::make_toolbar({}, ui::make_caption_commands(ui::no_frame()));
	dc.reset();
	paint(dc, *glyphs, {0, 0, 300, 40});
	assert_equal(true, dc.lines.empty() && dc.polygons.empty(), "caption buttons with glyphs draw no shapes");
	assert_equal(true, drew_text_in(dc, render::font_face::small_icons), "but their glyphs");
}

static void should_accept_move_only_callbacks_and_tag_cast_controls()
{
	auto clicks = 0;
	auto token = std::make_unique<int>(7);
	auto btn = ui::push_button("Go", [&clicks, owned = std::move(token)] { clicks += *owned; });
	auto radio_pick = -1;
	auto rtoken = std::make_unique<int>(10);
	auto radios = ui::radio_group({"A", "B"}, 0, [&radio_pick, owned = std::move(rtoken)](const int idx)
	{ radio_pick = idx + *owned; });
	auto box = ui::text_input("hi", [owned = std::make_unique<int>(1)](const std::string&) { (void)*owned; });

	ui::control* raw_btn = btn.get();
	ui::control* raw_edit = box.get();
	assert_equal(true, ui::control_cast<ui::button>(raw_btn) == btn.get(), "control_cast matches button");
	assert_equal(true, ui::control_cast<ui::edit>(raw_btn) == nullptr, "control_cast rejects mismatched kind");
	assert_equal(true, ui::control_cast<ui::edit>(raw_edit) == box.get(), "control_cast matches edit");

	btn->click();
	assert_equal(7, clicks, "move-only push_button callback ran");
	const auto radio_buttons = controls_in<ui::button>(*radios);
	ui::test::fake_window window(std::move(radios), {200, 120});
	window.click(middle_of(radio_buttons[1]->window_bounds()));
	assert_equal(11, radio_pick, "move-only radio_group callback ran");
}

void register_ui_compose_tests(test_registry& tests)
{
	tests.add("Should lay out columns and rows as their options say"s,
	          should_lay_out_columns_and_rows_as_their_options_say);
	tests.add("Should overlay what a stack holds"s, should_overlay_what_a_stack_holds);
	tests.add("Should scroll a region taller than its room"s, should_scroll_a_region_taller_than_its_room);
	tests.add("Should switch tab pages by click and keys"s, should_switch_tab_pages_by_click_and_keys);
	tests.add("Should close and add a tab view's pages"s, should_close_and_add_a_tab_views_pages);
	tests.add("Should work a strip of document tabs"s, should_work_a_strip_of_document_tabs);
	tests.add("Should choose from a dropdown by keys, wheel and click"s,
	          should_choose_from_a_dropdown_by_keys_wheel_and_click);
	tests.add("Should move along a radio group by arrows"s, should_move_along_a_radio_group_by_arrows);
	tests.add("Should draw progress"s, should_draw_progress);
	tests.add("Should draw the chrome as shapes without glyphs"s, should_draw_the_chrome_as_shapes_without_glyphs);
	tests.add("Should accept move-only callbacks and tag-cast controls"s,
	          should_accept_move_only_callbacks_and_tag_cast_controls);
}
