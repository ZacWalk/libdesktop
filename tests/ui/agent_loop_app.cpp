// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A realtime application - a shell that owns its loop, stepping sixty times a second as a game or an emulator
// does - with the agent mode, which tools/test_agent_session.py serves a session from: its tools run from the loop's
// pump_events, its window is out of sight, and the steps it counts, the keys pressed and held, the pointer in its scene,
// a button, its menus, a command gone once it has run, its context menu and its window minimized show the session
// reaching it.

#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/shell.h"

namespace
{
	class loop_app final : public ui::shell
	{
	public:
		loop_app() : shell({.title = "Loop", .client_size = {360, 240}, .steps_per_second = 60.0}) {}

		bool parse_command_line(const std::string_view command_line) override { return serve_agent(command_line); }

		// A Game menu - Pause, checked while it is paused, which its update says, and Restart - and Restart again on the
		// context menu.
		std::vector<ui::command_ptr> make_menus() override
		{
			_pause = std::make_shared<ui::command>();
			_pause->text = "&Pause";
			_pause->checkable = true;
			_pause->update = [this](ui::command& c)
			{
				c.checked = _paused;
			};
			_pause->invoke = [this]
			{
				_paused = !_paused;
			};

			_restart = std::make_shared<ui::command>();
			_restart->text = "&Restart";
			_restart->invoke = [this]
			{
				_steps = 0;
				++_restarts;
			};

			auto game = std::make_shared<ui::command>();
			game->text = "&Game";
			game->menu = [this]
			{
				return std::vector{_pause, _restart};
			};

			// A Test menu: Once, which is gone once it has run, and Minimize.
			_once = std::make_shared<ui::command>();
			_once->text = "&Once";
			_once->invoke = [this]
			{
				_once->visible = false;
			};
			auto minimize = std::make_shared<ui::command>();
			minimize->text = "&Minimize";
			minimize->invoke = [this]
			{
				window().sys_command(platform::sys_command_type::minimize);
			};
			auto test = std::make_shared<ui::command>();
			test->text = "&Test";
			test->menu = [this, minimize]
			{
				return std::vector{_once, minimize};
			};
			return {game, test};
		}

		std::vector<ui::command_ptr> menu(core::pointi /*loc*/) override { return {_restart}; }

		ui::element_ptr make_content() override
		{
			auto scene = std::make_unique<ui::canvas_element>([this](render::draw_context& dc, core::recti bounds)
			{
				// A square crossing the scene as the steps go by.
				const auto side = std::max(1, bounds.height() / 4);
				const auto span = static_cast<uint64_t>(std::max(1, bounds.width() - side));
				const auto left = bounds.left + static_cast<int>(_steps % span);
				dc.draw_rect({left, bounds.top + side, left + side, bounds.top + 2 * side},
				             core::color(_paused ? 0.8f : 0.2f, 0.6f, 0.9f, 1.0f));
			});

			return ui::column({.gap = 8, .padding = 12}, ui::bind(_count, ui::label("0 steps")),
			                  ui::push_button("Pause", [this] { _paused = !_paused; }), ui::grow(std::move(scene)));
		}

		void step(double /*seconds*/) override
		{
			if (keys().held(platform::key::right)) ++_right_steps;
			if (!_paused) ++_steps;
		}

		void present() override
		{
			_count->text(std::format("{} steps", _steps));
			invalidate(ui::host_invalid::layout | ui::host_invalid::redraw);
		}

		// Space pauses, as it would a game. Each key pressed is kept, as its code and an s where Shift was held: 41s.
		bool key(const platform::key key, const platform::key_state keys) override
		{
			if (!keys.repeat)
				_typed += std::format("{}{:x}{}", _typed.empty() ? "" : " ",
				                      static_cast<uint32_t>(std::to_underlying(key)), keys.shift ? "s" : "");
			if (key != platform::key::space) return false;
			_paused = !_paused;
			return true;
		}

		// The pointer in the scene: presses, moves with the button down, and the wheel.
		bool on_event(const ui::frame_event& event) override
		{
			return ui::dispatch_or(event, [this](const ui::frame_event& e) { return shell::on_event(e); },
			                       [this](const ui::pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				shell::on_event(ui::pointer_down_event{{.loc = e.loc, .keys = e.keys}});
				++_presses;
				_pressing = true;
			},
			                       [this](const ui::pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				shell::on_event(ui::pointer_up_event{{.loc = e.loc, .keys = e.keys}});
				_pressing = false;
			},
			                       [this](const ui::pointer_move_event& e)
			{
				shell::on_event(ui::pointer_move_event{{.loc = e.loc, .captured = e.captured}});
				if (_pressing) ++_dragged;
			}, [this](const ui::wheel_event& e) -> bool
			{
				if (e.axis != platform::wheel_axis::vertical) return false;
				const auto handled = shell::on_event(e);
				_wheel += e.delta;
				return handled;
			});
		}

		std::string agent_view(core::json::writer& json, size_t /*listed*/) override
		{
			json.integer("steps", static_cast<int64_t>(_steps))
				.boolean("paused", _paused)
				.integer("restarts", _restarts);
			json.text("keys", _typed).boolean("right_held", keys().held(platform::key::right));
			json.integer("right_steps", static_cast<int64_t>(_right_steps));
			json.integer("presses", _presses).integer("dragged", _dragged).integer("wheel", _wheel);
			json.boolean("minimized", is_minimized());
			return std::format("{} steps{}, {} restarts", _steps, _paused ? ", paused" : "", _restarts);
		}

		std::vector<std::pair<std::string, int64_t>> agent_counters() override
		{
			return {{"steps", static_cast<int64_t>(_steps)}};
		}

	private:
		ui::text_element* _count = nullptr;
		ui::command_ptr _pause;
		ui::command_ptr _restart;
		ui::command_ptr _once;
		uint64_t _steps = 0;
		uint64_t _right_steps = 0;
		int64_t _restarts = 0;
		bool _paused = false;
		std::string _typed;
		int64_t _presses = 0;
		int64_t _dragged = 0;
		int64_t _wheel = 0;
		bool _pressing = false;
	};
}

int main(const int argc, char** argv)
{
	return ui::run<loop_app>("LibDesktop-Loop", argc, argv);
}
