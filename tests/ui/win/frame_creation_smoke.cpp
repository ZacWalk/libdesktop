// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Makes frames over an offscreen application window - a dialog, a popup, and panes, the elements of its tree
// drawn by hosts of their own - and checks their layout, painting, input, focus and timers, the ticks their controls are
// given, a control's drag ending with the pointer taken from it, the keys a typing control has first and those it passes
// on, and input sent from outside - presses, keys, text and a context menu worked inside its loop. No window is visible
// on the desktop.

#include "libdesktop/platform.h"
#include "libdesktop/platform/win32.h"
#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/menu.h"
#include "libdesktop/ui/menu_bar.h"
#include "libdesktop/ui/pane.h"

#include <chrono>
#include <cstring>
#include <format>
#include <thread>

namespace
{
	// What a host hears, counted - a window's host, or a pane's - and the tree it draws: the elements it
	// is given, controls and panes among them, each laid out where it was placed.
	template <class Host> class recording : public Host
	{
	public:
		using Host::Host;

		std::vector<std::pair<ui::element_ptr, core::recti>> placed;
		int layouts = 0;
		int paints = 0;
		int ticks = 0;
		int downs = 0;
		int ups = 0;
		int wheels = 0;
		int keys = 0;
		core::pointi pointer;
		bool tracking = false;
		bool handles_wheel = false;
		std::vector<ui::command_ptr> menu_commands;

		// Puts e in the tree at bounds, where the next layout of the frame drawing the tree finds it.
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

		void on_window_paint(render::draw_context& dc) override
		{
			++paints;
			for (const auto& [e, r] : placed)
				if (e->is_visible()) e->render(dc, {});
		}

		bool on_event(const ui::frame_event& event) override
		{
			return ui::dispatch(event, [this](const ui::tick_event&) { ++ticks; },
			                    [this](const ui::pointer_move_event& e)
			{
				pointer = e.loc;
				tracking = e.captured;
			},
			                    [this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				pointer = e.loc;
				++downs;
			},
			                    [this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				pointer = e.loc;
				++ups;
			},
			                    [this](const ui::wheel_event& e) -> bool
			{
				if (e.axis != platform::wheel_axis::vertical) return false;
				pointer = e.loc;
				++wheels;
				return handles_wheel;
			}, [this](const ui::key_event&) -> bool
			{
				++keys;
				return true;
			});
		}
		std::vector<ui::command_ptr> menu(core::pointi) override { return menu_commands; }

		void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override
		{
			for (const auto& [e, r] : placed)
				if (e) visit(*e, {});
		}
	};

	// A window's host - the application's, a dialog's or a popup's - that, as an application's does, holds the frame made
	// for it only once the call making it has returned.
	class recording_host final : public recording<ui::frame_host>
	{
	public:
		ui::frame_ptr frame;
		int layouts_before_frame = 0;

		void on_window_layout(render::measure_context& mc, const core::sizei extent, const bool minimized) override
		{
			if (!frame) ++layouts_before_frame;
			recording::on_window_layout(mc, extent, minimized);
		}
	};

	// What draws in a pane - a region of a window that is an element of the tree of whatever holds it - and is owned by
	// the pane.
	class pane_recording final : public recording<ui::frame_host>
	{
	public:
		explicit pane_recording(ui::pane&) {}
	};

	using recording_pane = ui::pane_of<pane_recording>;

	// An element that holds another where it is laid out, as a panel holds what it shows.
	class holding_element final : public ui::element
	{
	public:
		template <class T> T& hold(std::unique_ptr<T> e)
		{
			auto& result = *e;
			_held = std::move(e);
			return result;
		}

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			bounds = bounds_in;
			if (_held) _held->layout(mc, bounds_in);
		}

		void visit_children(core::function_ref<void(ui::element&)> visit) const override
		{
			if (_held) visit(*_held);
		}

	private:
		ui::element_ptr _held;
	};

	// A control that counts the ticks it is given.
	class tick_probe final : public ui::control_with_features<tick_probe>
	{
	public:
		int ticks = 0;

		core::sizei measure_content(render::measure_context&, int) const override { return {10, 10}; }
		void paint(render::draw_context&, bool) const override {}
		void on_control_tick() { ++ticks; }
	};

	class frame_creation_check final : public ui::app
	{
	public:
		bool init(std::string_view) override
		{
			ui::frame_style style;
			style.offscreen = true;
			style.drawn_caption = false;
			style.client_size = {320, 200};
			_main.frame = ui::create_app_frame(*this, nullptr, _main, style);
			check(_main.frame != nullptr, "an application window is made");
			if (_main.frame)
			{
				check(_main.layouts > 0, "the application's window is laid out as it is made");
				check_key_release();
				check_modal_key_release();
				check_dialog();
				check_popup();
				check_pane();
				check_embedded_panes();
				check_embedded_input_state();
				check_control_ticks();
				check_capture_loss();
				check_typing_keys();
				check_forwarded_keys();
				check_sent_input();
			}

			// The windows the application's window made go first, then its panes - the elements of its tree - and then it.
			for (auto* const host : {&_untimed_popup, &_popup, &_dialog})
			{
				if (host->frame) host->frame->destroy();
				host->frame.reset();
				host->placed.clear();
			}
			_main.placed.clear();
			if (_main.frame) _main.frame->destroy();
			_main.frame.reset();
			platform::write_stdout(std::format("Frame creation: {} checks, {} failed\n", _checks, _failures));
			platform::quit(_failures == 0 ? 0 : 1);
			return false;
		}

		bool wants_gpu() const override { return false; }
		bool key_down(const platform::key key, platform::key_state) override
		{
			_offered.push_back(key);
			return false;
		}
		bool key_up(const platform::key key, platform::key_state) override
		{
			_released = key;
			return false;
		}
		bool text_input(std::string_view) override { return false; }
		ui::focus_mode focus_mode() const override { return ui::focus_mode::none; }
		void track_menu(ui::frame& frame, const core::recti bounds,
		                const std::vector<ui::command_ptr>& commands) override
		{
			if (_shows_menus) frame.track_menu(bounds, commands);
		}

	private:
		// The application's window's host, whose tree holds the panes the checks place in it.
		recording_host _main;
		recording_host _dialog;
		recording_host _popup;
		// A popup with no timer of its own, which holds a control that counts its ticks.
		recording_host _untimed_popup;
		int _failures = 0;
		int _checks = 0;
		platform::key _released = platform::key::none;
		// Whether a context menu asked for is shown, as a drawn menu whose loop runs inside the call.
		bool _shows_menus = false;
		// The keys offered to the application, in order.
		std::vector<platform::key> _offered;

		void check(const bool ok, const std::string_view what)
		{
			++_checks;
			platform::write_stdout(std::format("{} {}\n", ok ? "PASS" : "FAIL", what));
			if (!ok) ++_failures;
		}

		// An application that reads held keys hears each one let go, as it heard it go down.
		void check_key_release()
		{
			const auto window = _main.frame->handle().as<HWND>(platform::native_window_kind::win32);
			SendMessageW(window, WM_SETFOCUS, 0, 0);
			SendMessageW(window, WM_KEYDOWN, 'J', 0);
			SendMessageW(window, WM_KEYUP, 'J', 0xC0000001);
			check(_released == platform::key::j, "the application hears a key let go");
			// The checks after count the main window's keys from none.
			_main.keys = 0;
		}

		// An open menu's loop takes every release, which its filter may pass on to the application.
		void check_modal_key_release()
		{
			auto released = platform::key::none;
			auto on_key_up = [&released](const platform::key key, platform::key_state)
			{
				released = key;
			};
			platform::modal_filter filter{.key_up = on_key_up};

			const auto window = _main.frame->handle().as<HWND>(platform::native_window_kind::win32);
			_released = platform::key::none;
			PostMessageW(window, WM_KEYUP, 'Q', 0xC0000001);
			platform::run_modal_loop([&released] { return released != platform::key::none; }, &filter,
			                         std::chrono::seconds{2});
			check(released == platform::key::q, "a modal loop's filter hears a key let go");
			check(_released == platform::key::none, "which reaches no window");
		}

		void check_dialog()
		{
			_dialog.frame = _main.frame->create_dlg(_dialog);
			check(_dialog.frame != nullptr, "a dialog is made over the application's window");
			if (!_dialog.frame) return;
			check(_dialog.layouts_before_frame == 0, "a dialog is not laid out before its host holds it");

			const auto before = _dialog.layouts;
			_dialog.frame->window_bounds({0, 0, 240, 120}, false);
			check(_dialog.layouts > before, "placing a dialog lays it out");
			_dialog.frame->layout();
			check(_dialog.layouts > before + 1, "a dialog is laid out when asked");

			_dialog.frame->window_bounds({40, 40, 280, 160}, true);
			check(is_offscreen(*_dialog.frame), "a dialog of a window nobody sees is not put on the desktop");
		}

		// How an offscreen window is kept from the desktop: cloaked, by the application.
		static bool is_offscreen(ui::frame& f) { return ui::is_hidden_from_desktop(f); }

		// A popup is a window of its own over the application's, made by a frame for its host.
		void check_popup()
		{
			ui::frame_style style;
			style.no_focus = true;
			_popup.frame = _main.frame->create_frame(_popup, style);
			check(_popup.frame != nullptr, "a popup is made in the application's window");
			if (!_popup.frame) return;
			auto& popup = *_popup.frame;
			check(popup.handle().has_value(), "a popup retains a native window");
			check(_popup.layouts_before_frame == 0, "a popup is not laid out before its host holds it");

			const auto before = _popup.layouts;
			const core::recti placement{19, 23, 179, 103};
			popup.window_bounds(placement, false);
			check(_popup.layouts > before, "placing a popup lays it out");
			const core::pointi point{7, 11};
			const auto origin = popup.client_to_screen({});
			check(popup.client_to_screen(point) == origin + point,
			      "a popup maps physical client pixels to screen pixels");
			check(popup.screen_to_client(origin + point) == point,
			      "a popup maps screen pixels back to its client pixels");
			check(popup.client_extent() == placement.extent(), "a popup is the size it was placed at");
			check(is_offscreen(popup), "a popup of a window nobody sees is not put on the desktop");
			check(ui::native_window(popup) != nullptr && ui::native_window(popup) != ui::native_window(*_main.frame),
			      "a popup owns what is shown over it in a window of its own");
		}

		// A pane is an element of its window's tree, which the window places where its layout puts the element: a
		// region of the window, drawn by a host of its own, with no native window.
		void check_pane()
		{
			const core::recti placement{19, 23, 179, 103};
			auto& pane = _main.place(std::make_unique<recording_pane>(), placement);
			// Placed hidden, as what a window puts away to show again is, so it takes none of the input the checks after
			// send over it.
			pane.is_visible(false);
			auto& frame = pane.frame();
			check(!frame.handle().has_value(), "a pane creates no native window");
			check(pane.host().layouts == 0, "a pane is not laid out before its window places it");

			_main.frame->layout();
			check(pane.host().layouts > 0, "placing a pane lays it out");
			const core::pointi point{7, 11};
			const auto origin = frame.client_to_screen({});
			check(frame.client_to_screen(point) == origin + point,
			      "a pane maps physical client pixels to screen pixels");
			check(frame.screen_to_client(origin + point) == point,
			      "a pane maps screen pixels back to its client pixels");
			check(frame.client_extent() == placement.extent(), "a pane is the size it was placed at");
			check(origin == _main.frame->client_to_screen(placement.top_left()),
			      "a pane includes the application's screen position");
			check(ui::native_window(frame) == ui::native_window(*_main.frame),
			      "a pane shares its parent's native window");
		}

		static int child_window_count(const HWND parent)
		{
			int count = 0;
			EnumChildWindows(parent, [](HWND, const LPARAM value) -> BOOL
			{
				++*reinterpret_cast<int*>(value);
				return TRUE;
			}, reinterpret_cast<LPARAM>(&count));
			return count;
		}

		void check_embedded_panes()
		{
			const auto window = _main.frame->handle().as<HWND>(platform::native_window_kind::win32);
			const auto children = child_window_count(window);
			ui::frame_style style;
			style.can_focus = true;
			style.timer = std::chrono::milliseconds(10);
			const core::recti outer{189, 29, 309, 179};
			const core::recti inner{7, 11, 77, 71};
			auto& embedded = _main.place(std::make_unique<recording_pane>(style), outer);
			auto& nested = embedded.host().place(std::make_unique<recording_pane>(style), inner);
			check(embedded.host().layouts == 0 && nested.host().layouts == 0,
			      "embedded panes are not laid out before their window places them");

			_main.frame->layout();
			check(embedded.frame().is_visible(), "an embedded pane is placed in its window");
			check(nested.frame().is_visible(), "an embedded pane can contain another");
			const auto windowless = !embedded.frame().handle().has_value() && !nested.frame().handle().has_value();
			check(windowless, "embedded panes have no native handles");
			check(ui::native_window(nested.frame()) == ui::native_window(*_main.frame),
			      "what is shown over an embedded pane is owned by the window it draws in");
			check(child_window_count(window) == children, "embedded panes create no native child windows");
			if (!windowless) return;

			const auto origin = outer.top_left() + inner.top_left();
			const core::pointi point{13, 17};
			check(embedded.host().layouts > 0 && nested.host().layouts > 0, "placing embedded panes lays them out");
			check(nested.frame().client_to_screen(point) == _main.frame->client_to_screen(origin + point),
			      "nested embedded panes include every parent offset exactly once");

			const auto paints = embedded.host().paints;
			const auto nested_paints = nested.host().paints;
			_main.frame->redraw_now();
			check(embedded.host().paints > paints && nested.host().paints > nested_paints,
			      "redrawing the native owner paints its embedded descendants");

			// Offscreen windows never take native focus; supply the notification without activating one.
			SendMessageW(window, WM_SETFOCUS, 0, 0);
			embedded.frame().focus();
			check(embedded.frame().has_focus() && !_main.frame->has_focus(),
			      "an embedded pane can hold the native owner's keyboard focus");
			nested.frame().focus();
			check(nested.frame().has_focus() && !embedded.frame().has_focus(),
			      "focus moves independently between embedded panes");

			const auto loc = origin + point;
			SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(loc.x, loc.y));
			check(nested.host().pointer == point, "pointer input arrives in embedded client coordinates");
			SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(loc.x, loc.y));
			const core::pointi outside{3, 5};
			SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(outside.x, outside.y));
			check(nested.host().downs == 1 && nested.host().tracking && nested.host().pointer == outside - origin,
			      "a captured drag stays with its embedded pane outside its bounds");
			SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(outside.x, outside.y));
			check(nested.host().ups == 1 && nested.host().pointer == outside - origin,
			      "the embedded pane receives the captured release");

			const auto screen = _main.frame->client_to_screen(loc);
			nested.host().handles_wheel = true;
			SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(screen.x, screen.y));
			check(nested.host().wheels == 1 && embedded.host().wheels == 0 && _main.wheels == 0 &&
			          nested.host().pointer == point,
			      "a handled wheel stays in the embedded pane");
			nested.host().handles_wheel = false;
			_main.handles_wheel = true;
			SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(screen.x, screen.y));
			check(nested.host().wheels == 2 && embedded.host().wheels == 1 && _main.wheels == 1 && _main.pointer == loc,
			      "an unhandled wheel reaches each composed parent and the native owner once");

			check(platform::run_modal_loop([&embedded, &nested]
			{ return embedded.host().ticks > 0 && nested.host().ticks > 0; }, nullptr, std::chrono::seconds{2}),
			      "embedded panes receive independent timers through their native owner");

			// Hidden in its window's tree, a pane takes what it holds with it.
			const auto hidden_paints = embedded.host().paints;
			const auto hidden_nested_paints = nested.host().paints;
			embedded.is_visible(false);
			_main.frame->layout();
			_main.frame->redraw_now();
			check(embedded.host().paints == hidden_paints && nested.host().paints == hidden_nested_paints &&
			          !nested.frame().is_visible(),
			      "hiding an embedded pane also hides its descendants without destroying them");
		}

		// Windows gives the keyboard to the parent of a child window it hides, disables or destroys, and passes a disabled
		// child's pointer input to its parent. A pane has no native window to do it, so its window does the same for a
		// pane hidden, disabled or taken out of the tree holding it: disabled with its element, or with an element holding
		// it, as everything under a disabled element is, or by its frame, as its host may ask.
		void check_embedded_input_state()
		{
			const auto window = _main.frame->handle().as<HWND>(platform::native_window_kind::win32);
			ui::frame_style style;
			style.can_focus = true;
			const core::recti outer_bounds{11, 13, 151, 133};
			auto& holder = _main.place(std::make_unique<holding_element>(), outer_bounds);
			auto& outer = holder.hold(std::make_unique<recording_pane>(style));
			auto& inner = outer.host().place(std::make_unique<recording_pane>(style), {5, 7, 65, 57});
			_main.frame->layout();
			check(outer.frame().is_visible() && inner.frame().is_visible(),
			      "embedded panes are placed to hide, disable and destroy");

			// The window reads what is enabled in its tree as it lays it out.
			const auto set_enabled = [this](ui::element& e, const bool enabled)
			{
				e.enable(enabled);
				_main.frame->layout();
			};
			const auto key = [window]
			{
				SendMessageW(window, WM_KEYDOWN, 'K', 0);
			};
			const auto loc = outer_bounds.top_left() + core::pointi{100, 90};
			const auto down = [window, loc]
			{
				SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(loc.x, loc.y));
			};
			const auto up = [window, loc]
			{
				SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(loc.x, loc.y));
			};

			SendMessageW(window, WM_SETFOCUS, 0, 0);
			inner.frame().focus();
			key();
			check(inner.frame().has_focus() && inner.host().keys == 1, "a focused embedded pane receives keys");

			outer.is_visible(false);
			_main.frame->layout();
			key();
			check(!inner.frame().has_focus() && _main.frame->has_focus() && inner.host().keys == 1 && _main.keys == 1,
			      "hiding a pane gives the keyboard from the pane it holds to the nearest one shown");

			outer.is_visible(true);
			_main.frame->layout();
			inner.frame().focus();
			inner.is_visible(false);
			outer.frame().layout();
			key();
			check(outer.frame().has_focus() && outer.host().keys == 1 && inner.host().keys == 1,
			      "a hidden embedded pane gives the keyboard to its parent");

			inner.is_visible(true);
			outer.frame().layout();
			inner.frame().focus();
			const auto inner_id = inner.frame().id();
			outer.host().remove(inner);
			key();
			check(ui::find_frame(inner_id) == nullptr && outer.frame().has_focus() && outer.host().keys == 2,
			      "a destroyed embedded pane gives the keyboard to its parent, and is found no more");

			set_enabled(outer, false);
			down();
			up();
			key();
			check(!outer.frame().is_enabled() && outer.host().downs == 0 && _main.downs == 1 && _main.keys == 2,
			      "a pane whose element is disabled gives up the keyboard and passes clicks to its parent");

			set_enabled(outer, true);
			down();
			set_enabled(holder, false);
			up();
			check(!outer.frame().is_enabled() && outer.host().downs == 1 && outer.host().ups == 0 && _main.ups == 2,
			      "disabling an element holding a pane disables it, ending the drag it holds");

			set_enabled(holder, true);
			outer.frame().focus();
			outer.frame().enable(false);
			down();
			up();
			key();
			check(!outer.frame().is_enabled() && outer.host().downs == 1 && _main.downs == 2 && _main.keys == 3,
			      "and so does a pane whose frame its host disables");

			outer.frame().enable(true);
			outer.frame().focus();
			_main.remove(holder);
			key();
			check(_main.frame->has_focus() && _main.keys == 4,
			      "destroying a focused embedded pane gives the keyboard to its native window");
		}

		// A pane ticks its host only as often as its style asks. The controls in one that asks for none - and in a popup,
		// which has none - tick with the window holding it, so an edit waiting on a dictionary or a word it added hears
		// of it; a pane with a timer of its own ticks its controls with its host, once a tick.
		void check_control_ticks()
		{
			auto& popup_probe = _untimed_popup.place(std::make_unique<tick_probe>(), {0, 0, 10, 10});
			_untimed_popup.frame = _main.frame->create_frame(_untimed_popup, {});
			auto& untimed = _main.place(std::make_unique<recording_pane>(), {230, 150, 250, 170});
			auto& untimed_probe = untimed.host().place(std::make_unique<tick_probe>(), {0, 0, 10, 10});
			ui::frame_style style;
			style.timer = std::chrono::milliseconds(10);
			auto& timed = _main.place(std::make_unique<recording_pane>(style), {260, 150, 280, 170});
			auto& timed_probe = timed.host().place(std::make_unique<tick_probe>(), {0, 0, 10, 10});
			_main.frame->layout();
			const auto made = _untimed_popup.frame && untimed.frame().is_visible() && timed.frame().is_visible();
			check(made, "a popup and panes with and without timers are made");
			if (!made) return;

			_untimed_popup.frame->window_bounds({200, 150, 220, 170}, true);

			const auto ticked = [&]
			{
				return popup_probe.ticks > 0 && untimed_probe.ticks > 0 && timed_probe.ticks > 2;
			};
			check(platform::run_modal_loop(ticked, nullptr, std::chrono::seconds{2}),
			      "the controls of popups and panes with no timer of their own tick with their window");
			check(_untimed_popup.ticks == 0 && untimed.host().ticks == 0, "though their hosts do not");
			check(timed_probe.ticks == timed.host().ticks,
			      "and a pane's own timer ticks its controls with its host, once a tick");
		}

		// A message box shown mid-drag, or another window taking the pointer, ends the drag a control was making: a
		// slider settles where it was, and the pointer moving on drags it no further.
		void check_capture_loss()
		{
			std::vector<std::pair<int, bool>> reports;
			auto& capture = _main.place(std::make_unique<recording_pane>(), {10, 100, 210, 130});
			// The slider reports into this check, so it goes with it.
			const core::scope_exit remove([this, &capture] { _main.remove(capture); });
			auto slider = ui::slider(0, 0, 100, [&reports](const int pos, const bool tracking)
			{ reports.emplace_back(pos, tracking); });
			capture.host().place(std::move(slider), {0, 0, 200, 30});
			_main.frame->layout();
			check(capture.frame().is_visible() && _dialog.frame != nullptr, "a pane is made for a slider");
			if (!_dialog.frame) return;

			const auto window = _main.frame->handle().as<HWND>(platform::native_window_kind::win32);
			const auto send = [window](const UINT message, const WPARAM buttons, const int x)
			{
				SendMessageW(window, message, buttons, MAKELPARAM(10 + x, 115));
			};

			send(WM_LBUTTONDOWN, MK_LBUTTON, 100);
			check(GetCapture() == window && !reports.empty() && reports.back().second,
			      "a press on a slider drags it, holding the pointer");
			SendMessageW(window, WM_CANCELMODE, 0, 0);
			check(!reports.empty() && !reports.back().second && GetCapture() != window,
			      "a message box's cancel settles the drag and lets the pointer go");
			auto settled = reports.size();
			send(WM_MOUSEMOVE, MK_LBUTTON, 180);
			send(WM_LBUTTONUP, 0, 180);
			check(reports.size() == settled, "after which the pointer drags it no further");

			send(WM_LBUTTONDOWN, MK_LBUTTON, 50);
			SetCapture(_dialog.frame->handle().as<HWND>(platform::native_window_kind::win32));
			check(!reports.back().second, "another window taking the pointer settles the drag too");
			settled = reports.size();
			ReleaseCapture();
			send(WM_MOUSEMOVE, MK_LBUTTON, 150);
			send(WM_LBUTTONUP, 0, 150);
			check(reports.size() == settled, "and the drag ends there");
		}

		// A typing control has first the keys it works with. An edit's open list takes Down and Return before the
		// application, which has them first otherwise; and a key AltGr types a character with is text, neither a
		// shortcut nor a menu's marked letter, though Windows reports AltGr as Ctrl+Alt.
		void check_typing_keys()
		{
			auto menus = 0;
			const auto file = std::make_shared<ui::command>();
			file->text = "&File";
			file->menu = [&menus]
			{
				++menus;
				return std::vector<ui::command_ptr>{};
			};
			ui::edit_styles styles;
			styles.auto_complete_list = {"apple", "apricot"};
			auto& typing = _main.place(std::make_unique<recording_pane>(), {10, 130, 310, 200});
			// The menu counts into this check, so it goes with it.
			const core::scope_exit remove([this, &typing] { _main.remove(typing); });
			typing.host().place(ui::make_menu_bar({file}), {0, 0, 300, 30});
			auto& edit = typing.host().place(ui::text_input({}, {}, styles), {0, 40, 300, 70});
			_main.frame->layout();
			check(typing.frame().is_visible(), "a pane is made for an edit and a menu bar");

			auto* const events = dynamic_cast<platform::window_events*>(_main.frame.get());
			SendMessageW(_main.frame->handle().as<HWND>(platform::native_window_kind::win32), WM_SETFOCUS, 0, 0);
			edit.focus();
			check(events && edit.has_focus(), "the edit has the keyboard");
			if (!events || !edit.has_focus()) return;

			_offered.clear();
			events->on_event(platform::window_key_down_event{platform::key::enter, {}, false});
			check(_offered == std::vector<platform::key>{platform::key::enter},
			      "with no list open, Return is offered to the application first");

			events->on_event(platform::window_text_event{"ap"});
			_offered.clear();
			events->on_event(platform::window_key_down_event{platform::key::down, {}, false});
			events->on_event(platform::window_key_down_event{platform::key::enter, {}, false});
			check(_offered.empty() && edit.text() == "apple",
			      "an open list has Down and Return before the application");

			platform::key_state alt_graph;
			alt_graph.control = true;
			alt_graph.alt = true;
			alt_graph.alt_graph = true;
			events->on_event(platform::window_key_down_event{platform::key::f, alt_graph, false});
			events->on_event(platform::window_text_event{"\xC4\x99"});
			check(_offered.empty() && menus == 0 && edit.text() == "apple\xC4\x99",
			      "a key AltGr types with is text: no menu opens, and the application is not asked first");

			platform::key_state control_alt;
			control_alt.control = true;
			control_alt.alt = true;
			events->on_event(platform::window_key_down_event{platform::key::left, control_alt, false});
			check(_offered == std::vector<platform::key>{platform::key::left},
			      "while Ctrl+Alt+Left, which types nothing, is still the application's shortcut");
		}

		// An edit made to pass keys on gives the application those it has no use for - its shortcuts - after it, and
		// takes first the keys its owner claims for a list of its own, as it does those of its own list.
		void check_forwarded_keys()
		{
			const auto captured = std::make_shared<std::vector<platform::key>>();
			ui::edit_styles styles;
			styles.forwards_unhandled_keys = true;
			styles.claims_key = [](const platform::key key, platform::key_state)
			{
				return key == platform::key::escape;
			};
			styles.capture_key_down = [captured](const platform::key key, platform::key_state)
			{
				captured->push_back(key);
				return key == platform::key::escape;
			};
			auto& forwarding = _main.place(std::make_unique<recording_pane>(), {10, 100, 310, 130});
			auto& edit = forwarding.host().place(ui::text_input("text", {}, styles), {0, 0, 300, 30});
			_main.frame->layout();
			check(forwarding.frame().is_visible(), "a pane is made for an edit that passes keys on");

			auto* const events = dynamic_cast<platform::window_events*>(_main.frame.get());
			SendMessageW(_main.frame->handle().as<HWND>(platform::native_window_kind::win32), WM_SETFOCUS, 0, 0);
			edit.focus();
			check(events && edit.has_focus(), "the edit that passes keys on has the keyboard");
			if (!events || !edit.has_focus()) return;

			platform::key_state control;
			control.control = true;
			_offered.clear();
			events->on_event(platform::window_key_down_event{platform::key::p, control, false});
			check(_offered == std::vector<platform::key>{platform::key::p},
			      "a shortcut the edit has no use for reaches the application after it");

			_offered.clear();
			events->on_event(platform::window_key_down_event{platform::key::a, control, false});
			check(_offered.empty(), "one it uses, select all, does not");

			_offered.clear();
			captured->clear();
			events->on_event(platform::window_key_down_event{platform::key::escape, {}, false});
			check(_offered.empty() && *captured == std::vector<platform::key>{platform::key::escape},
			      "and a key its owner claims is the edit's before the application's");
		}

		// Input sent from outside - an agent's, a test's - takes real input's path. A press on a drawn button presses
		// it; one on an edit gives it the keyboard, though nobody sees the window, and the text and keys sent reach
		// it. A right press raises the window's context menu, whose loop has the input first: a row is pressed where
		// its popup shows it, a press outside closes it, keys work it and text goes nowhere. A window a dialog holds
		// takes none of it, the dialog taking the keys.
		void check_sent_input()
		{
			auto pressed = 0;
			auto& sent = _main.place(std::make_unique<recording_pane>(), {10, 120, 310, 190});
			// The button counts into this check, so it goes with it.
			const core::scope_exit remove([this, &sent] { _main.remove(sent); });
			sent.host().place(ui::push_button("Go", [&pressed] { ++pressed; }), {0, 0, 100, 30});
			auto& edit = sent.host().place(ui::text_input({}), {0, 40, 300, 70});
			_main.frame->layout();
			check(sent.frame().is_visible(), "a pane is made for input sent from outside");
			if (!_dialog.frame) return;

			auto& frame = sent.frame();
			const auto press = [&frame](const core::pointi loc)
			{
				const auto down = ui::send_pointer(frame, platform::pointer_action::down,
				                                   platform::pointer_button::left, loc);
				const auto up = ui::send_pointer(frame, platform::pointer_action::up, platform::pointer_button::left,
				                                 loc);
				return down && up;
			};

			check(press({50, 15}) && pressed == 1, "a press sent to a drawn button presses it");

			const auto window = _main.frame->handle().as<HWND>(platform::native_window_kind::win32);
			SendMessageW(window, WM_KILLFOCUS, 0, 0);
			check(press({150, 55}) && edit.has_focus(),
			      "one on an edit gives it the keyboard, though nobody sees the window");
			check(ui::send_text(frame, "hello") && ui::send_key(frame, platform::key::backspace) &&
			          edit.text() == "hell",
			      "and the text and keys sent reach it");

			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			const auto idle_before = platform::seconds_since_user_action() >= 0.025;
			ui::send_key(frame, platform::key::right);
			const auto key_reset = platform::seconds_since_user_action() < 0.025;
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			ui::send_pointer(frame, platform::pointer_action::move, platform::pointer_button::left, {150, 55});
			check(idle_before && key_reset && platform::seconds_since_user_action() < 0.025,
			      "sent keys and pointer input both count as user activity");

			const auto uia_result = SendMessageW(window, WM_GETOBJECT, 0, static_cast<LPARAM>(-25));
			check(uia_result != 0, "the window serves a UI Automation root provider for WM_GETOBJECT");

			struct menu_state
			{
				std::vector<ui::menu_level_state> levels;
				bool outside_taken = false;
				bool closed_by_outside = false;
				bool typed = false;
			};
			const auto state = std::make_shared<menu_state>();
			auto first = 0;
			auto second = 0;
			_main.menu_commands = {std::make_shared<ui::command>(
									   ui::command{.text = "&First", .invoke = [&first] { ++first; }}),
			                       std::make_shared<ui::command>(
									   ui::command{.text = "&Second", .invoke = [&second] { ++second; }})};
			_shows_menus = true;

			// Each runs inside the menu's loop, as an agent's call does. A menu it leaves open is closed, so a failure
			// cannot leave the loop waiting.
			const auto in_menu = [](std::function<void(ui::menu_session&)> work)
			{
				platform::run_ui([work = std::move(work)]
				{
					auto* const session = ui::open_menu_session();
					if (!session) return;
					work(*session);
					if (!session->done()) session->cancel();
				});
			};

			in_menu([state](ui::menu_session& session)
			{
				state->levels = session.levels();
				if (state->levels.size() != 1 || state->levels.front().rows.size() != 2) return;
				const auto& level = state->levels.front();
				auto* const popup = ui::find_frame(level.popup);
				if (!popup) return;
				const auto at = ui::menu_row_bounds(level.rows[1]).center();
				ui::send_pointer(*popup, platform::pointer_action::move, platform::pointer_button::left, at);
				ui::send_pointer(*popup, platform::pointer_action::down, platform::pointer_button::left, at);
				ui::send_pointer(*popup, platform::pointer_action::up, platform::pointer_button::left, at);
			});
			const auto raised = ui::send_context_menu(frame, {50, 15});
			check(raised && state->levels.size() == 1 && state->levels.front().rows.size() == 2 &&
			          ui::menu_row_text(state->levels.front().rows[1]) == "Second",
			      "a right press raises the context menu, whose rows are found where its popup shows them");
			check(second == 1 && first == 0 && pressed == 1, "and a press on a row chooses it");

			// Queued, these find the pane's frame by its id when they run.
			in_menu([state, sent_id = frame.id()](ui::menu_session& session)
			{
				auto* const target = ui::find_frame(sent_id);
				if (!target) return;
				state->outside_taken = ui::send_pointer(*target, platform::pointer_action::down,
				                                        platform::pointer_button::left, {50, 15});
				state->closed_by_outside = session.done();
				ui::send_pointer(*target, platform::pointer_action::up, platform::pointer_button::left, {50, 15});
			});
			ui::send_context_menu(frame, {50, 15});
			check(state->outside_taken && state->closed_by_outside && pressed == 1 && first + second == 1,
			      "a press outside the open menu closes it, pressing nothing under it");

			in_menu([state, sent_id = frame.id()](ui::menu_session&)
			{
				auto* const target = ui::find_frame(sent_id);
				if (!target) return;
				state->typed = ui::send_text(*target, "x");
				ui::send_key(*target, platform::key::down);
				ui::send_key(*target, platform::key::enter);
			});
			ui::send_context_menu(frame, {50, 15});
			_shows_menus = false;
			_main.menu_commands.clear();
			check(first == 1 && !state->typed && edit.text() == "hell",
			      "keys sent work the open menu, and text sent goes nowhere");

			EnableWindow(window, FALSE);
			const auto refused = !press({50, 15}) && !ui::send_text(frame, "z");
			const auto dialog_keys = _dialog.keys;
			const auto to_dialog = ui::send_key(*_dialog.frame, platform::key::d);
			EnableWindow(window, TRUE);
			check(refused && pressed == 1 && edit.text() == "hell", "a window a dialog holds takes none of it");
			check(to_dialog && _dialog.keys == dialog_keys + 1,
			      "while the dialog takes the keys sent, as the platform gives it the keyboard");

			// Sent to the application's window, a press goes where the platform would send a real one: to the pane under
			// it, which has the release after it wherever that is.
			auto& under = _main.place(std::make_unique<recording_pane>(), {250, 20, 310, 60});
			_main.frame->layout();
			const auto main_downs = _main.downs;
			const auto sent_down = ui::send_pointer(*_main.frame, platform::pointer_action::down,
			                                        platform::pointer_button::left, {270, 40});
			check(sent_down && under.host().downs == 1 && _main.downs == main_downs &&
			          under.host().pointer == core::pointi(20, 20),
			      "a press sent to the window reaches the pane under it");
			ui::send_pointer(*_main.frame, platform::pointer_action::up, platform::pointer_button::left, {100, 100});
			check(under.host().ups == 1 && under.host().pointer == core::pointi(-150, 80),
			      "which has the release, though it is let go of outside it");
		}
	};
}

int main(const int argc, char** argv)
{
	if (argc != 2 || std::strcmp(argv[1], "--check-frame-creation") != 0) return 1;
	core::set_app_name("libdesktop-ui-smoke");
	frame_creation_check application;
	return platform::run(application, argc, argv);
}
