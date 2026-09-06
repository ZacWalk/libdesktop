// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Panes - regions of a window drawn by hosts they own - worked through the frame layer in a headless window:
// placed where the tree holding them puts them, given the pointer over them and the keys while they have the
// keyboard, ticked, drawing again their own region of the window, and gone with the tree that owns them, even from
// inside their own event.

#include "libdesktop/ui.h"
#include "libdesktop/ui/pane.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"
#include "controls_internal.h"

using namespace std::literals;

namespace
{
	// What draws in a window or a pane, counted, and the elements it holds, each laid out at the bounds it was placed
	// at.
	class counting_host : public ui::frame_host
	{
	public:
		std::vector<std::pair<ui::element_ptr, core::recti>> placed;
		int layouts = 0;
		int ticks = 0;
		int downs = 0;
		int keys = 0;
		core::pointi pointer;
		// What a press does besides being counted.
		std::function<void()> pressed;

		template <class T> T& place(std::unique_ptr<T> e, const core::recti bounds)
		{
			auto& result = *e;
			placed.emplace_back(std::move(e), bounds);
			return result;
		}

		// Takes e out of the tree, which destroys it.
		void remove(const ui::element& e)
		{
			std::erase_if(placed, [&e](const auto& p) { return p.first.get() == &e; });
		}

		void on_window_layout(render::measure_context& mc, core::sizei, bool) override
		{
			++layouts;
			for (const auto& [e, r] : placed) e->layout(mc, r);
		}

		void on_window_paint(render::draw_context&) override {}

		bool on_event(const ui::frame_event& event) override
		{
			return ui::dispatch(event, [this](const ui::tick_event&) { ++ticks; },
			                    [this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				pointer = e.loc;
				++downs;
				if (pressed) pressed();
			}, [this](const ui::key_event&) -> bool
			{
				++keys;
				return true;
			});
		}

		void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override
		{
			for (const auto& [e, r] : placed) visit(*e, {});
		}
	};

	// What draws in a pane, which owns it.
	class pane_content final : public counting_host
	{
	public:
		explicit pane_content(ui::pane& pane) : _pane(pane) {}

		// What it shows has changed: its region of the window is drawn again.
		void changed() const { _pane.frame().invalidate(); }

	private:
		ui::pane& _pane;
	};

	using content_pane = ui::pane_of<pane_content>;

	ui::frame_style focusable()
	{
		ui::frame_style style;
		style.can_focus = true;
		return style;
	}

	void press(ui::frame& window, const core::pointi loc)
	{
		ui::post_pointer(window, platform::pointer_action::down, platform::pointer_button::left, loc);
		ui::post_pointer(window, platform::pointer_action::up, platform::pointer_button::left, loc);
	}

	// A window's host that owns its window's frame and then, declared after it so destroyed before it, what the frame
	// serves: an edit and a pane. What the frame asks of it once its destructor has begun is counted in late, which
	// outlives it, and answered with nothing, as an application's half-destroyed parts could not answer.
	class owning_host final : public ui::frame_host
	{
	public:
		ui::window_frame_ptr window;
		ui::edit_ptr edit;
		std::unique_ptr<content_pane> pane;
		int focus_reports = 0;

		explicit owning_host(int& late) : _late(late) {}
		~owning_host() override { _ending = true; }

		void on_window_layout(render::measure_context& mc, core::sizei, bool) override
		{
			if (_ending)
			{
				++_late;
				return;
			}
			if (edit) edit->layout(mc, {0, 0, 200, 30});
			if (pane) pane->layout(mc, {0, 40, 200, 140});
		}

		void on_window_paint(render::draw_context&) override {}

		void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override
		{
			if (_ending)
			{
				++_late;
				return;
			}
			if (edit) visit(*edit, {});
			if (pane) visit(*pane, {});
		}

		bool on_event(const ui::frame_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const ui::focus_changed_event&)
			{
				if (_ending) ++_late;
				else ++focus_reports;
			}, [this](const ui::pane_focus_changed_event&)
			{
				if (_ending) ++_late;
				else ++focus_reports;
			});
		}

	private:
		int& _late;
		bool _ending = false;
	};
}

// A pane in a window's tree is laid out where its holder places it, and its host draws in pixels of its own: the
// pointer over it arrives there, and the keys while it has the keyboard, neither reaching the window's host.
static void should_give_a_pane_its_region_of_the_window()
{
	ui::test::fake_app app;
	counting_host host;
	const auto window = ui::test::make_headless_window(app, host, {400, 300});
	auto& pane = host.place(std::make_unique<content_pane>(focusable()), {100, 50, 300, 250});
	window->layout();

	assert_equal(true, pane.host().layouts > 0, "the window lays out the pane's host");
	assert_equal(true, pane.frame().client_extent() == core::sizei{200, 200}, "at the size its holder placed it");

	press(*window, {130, 70});
	assert_equal(1, pane.host().downs, "a press over the pane reaches its host");
	assert_equal(true, pane.host().pointer == core::pointi{30, 20}, "in the pane's own pixels");
	assert_equal(0, host.downs, "and not the window's host");

	ui::post_focus(*window, true);
	pane.frame().focus();
	ui::send_key(*window, platform::key::k);
	assert_equal(true, pane.frame().has_focus(), "the pane takes the keyboard");
	assert_equal(1, pane.host().keys, "and has the keys sent to its window");
	assert_equal(0, host.keys, "before the window's host");
}

// What a pane's host draws again is the pane's region of the window, which the headless window records.
static void should_draw_again_a_panes_region_of_the_window()
{
	ui::test::fake_app app;
	counting_host host;
	const auto window = ui::test::make_headless_window(app, host, {400, 300});
	auto& pane = host.place(std::make_unique<content_pane>(), {100, 50, 300, 250});
	window->layout();

	auto& record = ui::test::record(*window);
	record.invalidated.clear();
	pane.host().changed();
	assert_equal(1, static_cast<int>(record.invalidated.size()), "the pane's change invalidates the window once");
	assert_equal(true, record.invalidated.front() == core::recti{100, 50, 300, 250}, "over the pane's region alone");
}

// A pane with a timer of its own ticks its host each time its window's timers fire; one with none leaves its host
// unticked.
static void should_tick_a_pane_with_a_timer_of_its_own()
{
	ui::test::fake_app app;
	counting_host host;
	const auto window = ui::test::make_headless_window(app, host, {400, 300});
	ui::frame_style style;
	style.timer = 10ms;
	auto& timed = host.place(std::make_unique<content_pane>(style), {0, 0, 100, 100});
	auto& untimed = host.place(std::make_unique<content_pane>(), {100, 0, 200, 100});
	window->layout();

	ui::test::fire_timers(*window);
	ui::test::fire_timers(*window);
	assert_equal(2, timed.host().ticks, "the timed pane's host ticks with each");
	assert_equal(0, untimed.host().ticks, "the untimed one's does not");
}

// A pane goes with the tree that owns it, and its host with it: its frame is found no more, and the keyboard it held
// returns to its window, whose host has the keys from then on and hears it has the keyboard once the loop next runs.
static void should_let_a_pane_go_with_its_tree()
{
	ui::test::fake_app app;
	counting_host host;
	const auto window = ui::test::make_headless_window(app, host, {400, 300});
	auto& pane = host.place(std::make_unique<content_pane>(focusable()), {100, 50, 300, 250});
	window->layout();
	ui::post_focus(*window, true);
	pane.frame().focus();
	const auto id = pane.frame().id();

	host.remove(pane);
	ui::send_key(*window, platform::key::k);
	assert_equal(true, ui::find_frame(id) == nullptr, "the pane's frame is found no more");
	assert_equal(1, host.keys, "the window's host has the keys");
	platform::pump_ui_tasks();
	assert_equal(true, window->has_focus(), "and the keyboard is the window's");
}

// An application destroys what its window serves as it is itself destroyed - a focused control, a pane holding the
// keyboard - before the window's frame, or the frame before them: the frame calls nothing of it while it goes, in
// either order, and what it would have reported is dropped once the window has gone with it.
static void should_call_nothing_of_a_host_while_it_is_destroyed()
{
	ui::test::fake_app app;
	auto late = 0;

	auto with_edit = std::make_unique<owning_host>(late);
	with_edit->window = ui::test::make_headless_window(app, *with_edit, {400, 300});
	with_edit->edit = ui::detail::make_edit({}, "text", {});
	with_edit->window->layout();
	ui::post_focus(*with_edit->window, true);
	with_edit->edit->focus();
	assert_equal(true, with_edit->edit->has_focus(), "the edit has the keyboard");
	with_edit.reset();
	assert_equal(0, late, "destroying a focused control calls nothing of its host meanwhile");

	auto with_pane = std::make_unique<owning_host>(late);
	with_pane->window = ui::test::make_headless_window(app, *with_pane, {400, 300});
	with_pane->pane = std::make_unique<content_pane>(focusable());
	with_pane->window->layout();
	ui::post_focus(*with_pane->window, true);
	with_pane->pane->frame().focus();
	assert_equal(true, with_pane->pane->frame().has_focus(), "the pane has the keyboard");
	with_pane.reset();
	assert_equal(0, late, "nor does destroying a pane holding the keyboard");

	platform::pump_ui_tasks();
	assert_equal(0, late, "and nothing is reported once the window has gone with it");
}

// A focused control destroyed while its window's host stands leaves the keyboard with the window, whose host hears
// so once the loop next runs rather than from inside the control's destructor.
static void should_report_the_keyboard_back_once_the_loop_runs()
{
	ui::test::fake_app app;
	auto late = 0;
	owning_host host(late);
	host.window = ui::test::make_headless_window(app, host, {400, 300});
	host.edit = ui::detail::make_edit({}, "text", {});
	host.window->layout();
	ui::post_focus(*host.window, true);
	host.edit->focus();
	const auto reports = host.focus_reports;

	host.edit.reset();
	assert_equal(reports, host.focus_reports, "the host hears nothing from inside the destructor");
	platform::pump_ui_tasks();
	assert_equal(reports + 1, host.focus_reports, "and that the window has the keyboard once the loop runs");
	assert_equal(true, host.window->has_focus(), "which it has");
}

// A pane's host may take the pane out of the tree from inside the pane's own event: the pane and its host last until
// the event returns, and then go.
static void should_let_a_pane_go_from_inside_its_own_event()
{
	ui::test::fake_app app;
	counting_host host;
	const auto window = ui::test::make_headless_window(app, host, {400, 300});
	auto& pane = host.place(std::make_unique<content_pane>(), {100, 50, 300, 250});
	window->layout();
	const auto id = pane.frame().id();
	auto still_there = false;
	pane.host().pressed = [&host, &pane, &still_there]
	{
		host.remove(pane);
		still_there = pane.host().downs == 1;
	};

	press(*window, {130, 70});
	assert_equal(true, still_there, "the pane's host is still there for the rest of its event");
	assert_equal(true, host.placed.empty() && ui::find_frame(id) == nullptr, "and the pane has gone after it");
	press(*window, {130, 70});
	assert_equal(1, host.downs, "the window's host has the pointer where the pane was");
}

void register_ui_pane_tests(test_registry& tests)
{
	tests.add("Should give a pane its region of the window"s, should_give_a_pane_its_region_of_the_window);
	tests.add("Should draw again a pane's region of the window"s, should_draw_again_a_panes_region_of_the_window);
	tests.add("Should tick a pane with a timer of its own"s, should_tick_a_pane_with_a_timer_of_its_own);
	tests.add("Should let a pane go with its tree"s, should_let_a_pane_go_with_its_tree);
	tests.add("Should let a pane go from inside its own event"s, should_let_a_pane_go_from_inside_its_own_event);
	tests.add("Should call nothing of a host while it is destroyed"s,
	          should_call_nothing_of_a_host_while_it_is_destroyed);
	tests.add("Should report the keyboard back once the loop runs"s,
	          should_report_the_keyboard_back_once_the_loop_runs);
}
