// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Runs a shell application over an offscreen window - its menu bar and content, its scripted steps and its
// fixed-step loop, the keys its steps read and its menus' accelerators - by queueing real key input on its window, as
// the system queues a person's, and by holding a key from outside, as an agent does. No window is visible on the
// desktop.

#include "libdesktop/platform.h"
#include "libdesktop/ui.h"
#include "libdesktop/ui/shell.h"

#include <format>

namespace
{
	constexpr int steps_per_second = 200;
	// What the shell quits with when every check passed: not 0, so run is seen to return the shell's code.
	constexpr int passed_code = 3;

	class shell_check final : public ui::shell
	{
	public:
		shell_check() : shell(make_options()) {}

		static ui::shell_options make_options()
		{
			ui::shell_options options;
			options.offscreen = true;
			options.remember_placement = false;
			options.client_size = {320, 200};
			options.steps_per_second = steps_per_second;
			return options;
		}

		std::vector<ui::command_ptr> make_menus() override
		{
			auto reload = std::make_shared<ui::command>();
			reload->text = "&Reload";
			reload->accelerators.push_back({platform::key::f5, 0});
			reload->invoke = [this]
			{
				++_accelerated;
			};

			auto file = std::make_shared<ui::command>();
			file->text = "&File";
			file->menu = [reload]
			{
				return std::vector<ui::command_ptr>{reload};
			};
			return {file};
		}

		ui::element_ptr make_content() override
		{
			// Made once the window is: what it needs of the window - its scale - is there to read.
			_content_saw_window = frame().handle().has_value() && frame().scale_factor() > 0.0;

			return std::make_unique<ui::canvas_element>([this](render::draw_context& dc, const core::recti bounds)
			{
				++_paints;
				dc.draw_rect(bounds, core::color(0.2f, 0.4f, 0.6f, 1.0f));
			});
		}

		bool start(std::string_view) override
		{
			const auto content = content_bounds();
			const auto client = frame().window_bounds();
			check(platform::has_global_menu_bar() ? content.top == 0 : content.top > 0,
			      "the content sits below the menu bar");
			check(content.left == 0 && content.width() > 0 && content.height() > 0, "and fills the window across");
			check(!client.is_empty(), "the window is made");
			check(_content_saw_window, "before the content, which can read its scale");
			const auto extent = frame().client_extent();
			check(!extent.is_empty(), "its client area has a size");
			const core::pointi inside{extent.cx / 2, extent.cy / 3};
			check(frame().screen_to_client(frame().client_to_screen(inside)) == inside,
			      "a point taken to the screen and back is where it was");
			const auto placement = window().placement();
			check(placement && !placement->bounds.is_empty() && !placement->maximized,
			      "the window says where it returns to, restored");
			check(ui::is_hidden_from_desktop(frame()), "and is kept from the desktop while it paints");
			check(ui::native_window(frame()) != nullptr, "the frame names the window that owns what it shows");
			// An application's sounds play wherever there is an endpoint to play them through.
			const auto has_endpoint = !platform::list_audio_playback_devices().empty();
			check(platform::sound_init() == has_endpoint, "sound starts when there is an endpoint");
			platform::sound_shutdown();
			check(ui::post_focus(frame(), true), "focus is queued on the window");
			_started = core::now();
			return true;
		}

		bool key(const platform::key key, platform::key_state) override
		{
			if (key == platform::key::a) ++_keyed;
			if (key == platform::key::d) ++_held_keyed;
			return key == platform::key::a;
		}

		// Steps run by number first, as a capture's are, with the script before each holding the keys they read; then
		// the loop that keeps their rate.
		int main_loop() override
		{
			_scripting = true;
			std::vector<int> asked;
			const auto run = run_steps(6, [this, &asked](const int step)
			{
				asked.push_back(step);
				if (step == 2) keys().down(platform::key::s);
				if (step == 4) keys().up(platform::key::s);
				return true;
			});
			check(run == 6 && asked == std::vector<int>{0, 1, 2, 3, 4, 5},
			      "a scripted run takes each step it asks for, in order");
			check(_script_pressed_at == 2 && _script_released_at == 4, "and each step reads the keys its script holds");
			check(run_steps(6, [](const int step) { return step < 2; }) == 2, "the script ends a run where it says");
			_scripting = false;
			_started = core::now();
			return shell::main_loop();
		}

		void step(const double seconds) override
		{
			if (_scripting)
			{
				if (keys().pressed(platform::key::s)) _script_pressed_at = _scripted;
				if (keys().released(platform::key::s)) _script_released_at = _scripted;
				++_scripted;
				return;
			}

			if (_quit_at != 0)
			{
				++_late_steps;
				return;
			}

			++_steps;
			check_once(seconds > 0.0049 && seconds < 0.0051, "each step is a fixed two hundredth of a second");

			// Queued, the keys arrive as a person's would: between steps, when the loop pumps.
			const auto down = [this](const platform::key key, const bool repeat = false)
			{
				ui::post_key(frame(), key, true, repeat);
			};
			const auto up = [this](const platform::key key)
			{
				ui::post_key(frame(), key, false);
			};

			switch (_stage)
			{
			case 0:
				if (_steps == 3)
				{
					down(platform::key::a);
					_stage = 1;
				}
				break;
			case 1:
				if (keys().held(platform::key::a))
				{
					check(keys().pressed(platform::key::a), "a key held is pressed in the first step that sees it");
					check(_keyed == 1, "and offered to the application");
					_stage = 2;
				}
				break;
			case 2:
				check(keys().held(platform::key::a) && !keys().pressed(platform::key::a),
				      "it stays held, pressed only once");
				up(platform::key::a);
				_stage = 3;
				break;
			case 3:
				if (!keys().held(platform::key::a))
				{
					check(keys().released(platform::key::a), "a key let go is released in the first step after");
					// Both reach the window before the next step: that step still sees the tap.
					down(platform::key::b);
					up(platform::key::b);
					_stage = 4;
				}
				break;
			case 4:
				if (keys().pressed(platform::key::b))
				{
					check(keys().released(platform::key::b) && !keys().held(platform::key::b),
					      "a tap between steps is kept");
					// Held, the key repeats; the command it invoked does not.
					down(platform::key::f5);
					down(platform::key::f5, true);
					down(platform::key::f5, true);
					up(platform::key::f5);
					_stage = 5;
				}
				break;
			case 5:
				if (_accelerated > 0)
				{
					check(_accelerated == 1, "a menu's accelerator invokes its command once, held or not");
					check(!keys().pressed(platform::key::f5) && !keys().held(platform::key::f5),
					      "and is not a key the steps read");
					down(platform::key::c);
					_stage = 6;
				}
				break;
			case 6:
				if (keys().held(platform::key::c))
				{
					// Alt alone puts the menu bar in menu mode, which takes the keys - the release of one held from
					// before included - until Escape leaves it.
					down(platform::key::alt);
					up(platform::key::alt);
					up(platform::key::c);
					down(platform::key::escape);
					up(platform::key::escape);
					_stage = 7;
					_menu_mode_at = _steps;
				}
				break;
			case 7:
				if (!keys().held(platform::key::c) || _steps > _menu_mode_at + 40)
				{
					check(!keys().held(platform::key::c),
					      "a key held as the menu bar takes the keyboard is let go of with it");
					// Held from outside, as an agent holds a game's key: down until it is let go, without repeating.
					check(ui::send_key_down(frame(), platform::key::d), "a key is pressed and held from outside");
					_stage = 8;
				}
				break;
			case 8:
				check(keys().held(platform::key::d) && _held_keyed == 1,
				      "the steps see it held, and it does not repeat");
				check(ui::send_key_up(frame(), platform::key::d), "and it is let go of from outside");
				_stage = 9;
				break;
			case 9:
				check(!keys().held(platform::key::d), "which the steps see");
				_stage = 10;
				_finished_at = _steps;
				break;
			default: break;
			}

			if ((_stage == 10 && _steps >= _finished_at + 40) || _steps == 1000)
			{
				const auto elapsed = core::now() - _started;
				check(_stage == 10, "the keys reach the steps that read them");
				check(elapsed > _steps / static_cast<double>(steps_per_second) * 0.8,
				      "the steps keep their rate rather than racing");
				check(_paints > 1, "the content is painted again after its steps");
				platform::write_stdout(std::format("Shell: {} checks, {} failed\n", _checks, _failures));
				quit(_failures == 0 ? passed_code : 1);
				_quit_at = _steps;
			}
		}

		int failures() const { return _failures; }
		int late_steps() const { return _late_steps; }

	private:
		double _started = 0.0;
		int _steps = 0;
		int _stage = 0;
		int _finished_at = 0;
		int _menu_mode_at = 0;
		int _quit_at = 0;
		int _late_steps = 0;
		int _keyed = 0;
		int _held_keyed = 0;
		int _accelerated = 0;
		int _paints = 0;
		int _checks = 0;
		int _failures = 0;
		bool _fixed_step_failed = false;
		bool _fixed_step_checked = false;
		bool _content_saw_window = false;
		bool _scripting = false;
		int _scripted = 0;
		int _script_pressed_at = -1;
		int _script_released_at = -1;

		void check(const bool ok, const std::string_view what)
		{
			++_checks;
			platform::write_stdout(std::format("{} {}\n", ok ? "PASS" : "FAIL", what));
			if (!ok) ++_failures;
		}

		// A check made every step, reported once.
		void check_once(const bool ok, const std::string_view what)
		{
			if (!ok && !_fixed_step_failed)
			{
				_fixed_step_failed = true;
				check(false, what);
			}
			else if (!_fixed_step_checked && _steps == 1)
			{
				_fixed_step_checked = true;
				check(ok, what);
			}
		}
	};
}

int main(const int argc, char** argv)
{
	core::set_app_name("LibDesktop-Shell-Smoke");
	shell_check app;
	const auto result = platform::run(app, argc, argv);
	const auto quit_ok = result == passed_code && app.late_steps() == 0;
	platform::write_stdout(std::format("{} quit ends the steps and run returns its code\n", quit_ok ? "PASS" : "FAIL"));
	return quit_ok && app.failures() == 0 ? 0 : 1;
}
