// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: ui_input (ui/agent.h): parsing scripted input steps and playing them back one step at a time through the
// platform's input path, owned top-down by agent_host and guarded against cancellation and teardown.

#include "libdesktop/ui.h"
#include "libdesktop/ui/menu.h"
#include "agent_internal.h"

using namespace std::literals;
using ui::agent_detail::caught_up_quiet_s;
using ui::agent_detail::caught_up_timeout_s;
using ui::agent_detail::join;
using ui::agent_detail::modal_now;
using ui::agent_detail::opened_since;
using ui::agent_detail::send_click;
using ui::agent_detail::send_context_menu;
using ui::agent_detail::send_key;
using ui::agent_detail::send_key_down;
using ui::agent_detail::send_key_up;
using ui::agent_detail::send_pointer;
using ui::agent_detail::send_text;
using ui::agent_detail::send_wheel;
using ui::agent_detail::wait_property;

namespace
{
	// One step of input: what it is, the words after it, and the line it came from.
	struct input_step
	{
		std::string verb;
		std::vector<std::string> words;
		std::string line;
	};

	// The words of a line: runs without spaces, or 'quoted' text, where \n is a new line and \' a quote.
	std::optional<std::vector<std::string>> split_words(const std::string_view line)
	{
		std::vector<std::string> words;

		for (size_t i = 0; i < line.size();)
		{
			if (line[i] == ' ' || line[i] == '\t')
			{
				++i;
				continue;
			}

			std::string word;

			if (line[i] == '\'')
			{
				auto closed = false;

				for (++i; i < line.size(); ++i)
				{
					if (line[i] == '\\' && i + 1 < line.size())
					{
						++i;
						word += line[i] == 'n' ? '\n' : line[i];
					}
					else if (line[i] == '\'')
					{
						closed = true;
						++i;
						break;
					}
					else
					{
						word += line[i];
					}
				}

				if (!closed) return std::nullopt;
			}
			else
			{
				while (i < line.size() && line[i] != ' ' && line[i] != '\t') word += line[i++];
			}

			words.push_back(std::move(word));
		}

		return words;
	}

	// Where the pointer goes, as a step names it: a fraction of the window (at x y), or of what the application shows
	// on another screen (presentation x y), a target ui_controls lists (control <id>), or the button a command has
	// (button <command>). Where it is in its frame, or why not.
	std::optional<std::pair<ui::frame_id, core::pointi>> find_anchor(ui::agent_host& host,
	                                                                 const std::vector<std::string>& words,
	                                                                 std::string& why)
	{
		if (words.size() >= 3 && words[0] == "at")
		{
			const auto& window = host.app().agent_window();
			const auto x = core::to_double(words[1]);
			const auto y = core::to_double(words[2]);
			const auto extent = window.client_extent();
			return std::pair{window.id(), core::pointi{core::round(x * extent.cx), core::round(y * extent.cy)}};
		}

		if (words.size() >= 3 && words[0] == "presentation")
		{
			const auto shown = host.app().agent_window().shown_windows();
			const auto found = std::ranges::find_if(shown, [](const ui::shown_window& w)
			{ return w.type == ui::shown_window::kind::presentation; });
			if (found == shown.end())
			{
				why = "nothing is shown on another screen";
				return std::nullopt;
			}
			const auto& window = found->frame.get();
			const auto extent = window.client_extent();
			return std::pair{window.id(), core::pointi{core::round(core::to_double(words[1]) * extent.cx),
			                                           core::round(core::to_double(words[2]) * extent.cy)}};
		}

		if (words.size() >= 2 && (words[0] == "control" || words[0] == "button"))
		{
			const auto by_id = words[0] == "control";
			const auto command = by_id ? std::nullopt : host.find_command(words[1]);
			const auto matches = [&](const ui::agent_target& t)
			{
				if (by_id) return t.id == words[1];
				return command && command->command && t.command == command->command &&
				       (t.kind == "button" || t.kind == "menu");
			};

			auto targets = host.targets();
			auto found = std::ranges::find_if(targets, matches);

			if (found != targets.end() && found->reveal && !found->visible.is_empty() &&
			    !found->visible.contains(found->bounds.center()))
			{
				found->reveal(found->bounds);
				if (auto* const frame = ui::find_frame(found->frame)) frame->layout();
				targets = host.targets();
				found = std::ranges::find_if(targets, matches);
			}

			if (found != targets.end()) return std::pair{found->frame, found->bounds.center()};
			why = std::format("nothing shown is {} {}", words[0], words[1]);
			return std::nullopt;
		}

		why = "an anchor is at <x> <y>, presentation <x> <y>, control <id> or button <command>";
		return std::nullopt;
	}

	// How long each key a press step types is held, and the pause after it: long enough for a machine that looks at its
	// keyboard sixty times a second - an emulated computer, a game - to see each key go down and come up.
	constexpr double typed_key_seconds = 0.04;
	constexpr double typed_gap_seconds = 0.04;

	// A key a step holds down - key-down, hold, press - and the window it went down in.
	struct held_key
	{
		ui::frame_id frame = 0;
		platform::key key = platform::key::none;
	};

	std::vector<char32_t> code_points(const std::string_view text)
	{
		std::vector<char32_t> result;
		for (auto i = text.begin(); i < text.end();)
			result.push_back(static_cast<char32_t>(core::pop_utf8_char(i, text.end())));
		return result;
	}

	std::string utf8_of(const char32_t c)
	{
		std::string result;
		core::char32_to_utf8(std::back_inserter(result), c);
		return result;
	}

	// The steps of one ui_input call, acted out a step at a time, each once the window has caught up with the one
	// before, and ended as soon as a dialog or menu opens. Owned top-down by agent_host until finished or torn down,
	// with every deferred callback guarded by _scope so no strong reference cycle exists with _job. A key a step holds
	// is let go of by its step, or as the steps end, however they end.
	class input_player final : public ui::agent_detail::active_operation
	{
		struct running_guard
		{
			int& count;
			explicit running_guard(int& c) noexcept : count(c) { ++count; }
			~running_guard() { --count; }
		};

	public:
		input_player(ui::agent_host& host, ui::agent_job_ptr job, std::vector<input_step> steps) :
			_host(host), _job(std::move(job)), _steps(std::move(steps))
		{
		}

		~input_player() override { release_all(); }

		input_player(const input_player&) = delete;
		input_player& operator=(const input_player&) = delete;

		bool is_done() const override { return _job->is_done() && _running == 0; }

		void start()
		{
			const auto before = modal_now(_host);
			auto stop = _scope.guard([this] { finish({}, true); });

			_job->on_cancel([stop = std::move(stop)]
			{
				if (platform::is_ui_thread()) stop();
				else platform::run_ui(stop);
			});

			auto alive = _scope.guard([] { return true; });
			_host.when([this, before, alive] { return !alive() || _job->is_done() || opened_since(_host, before); },
			           0.0, ui::agent_host::longest_wait_seconds,
			           _scope.guard([this](const bool met)
			{
				if (met) finish("A dialog or menu opened, which ended the steps");
			}));

			next();
		}

	private:
		void next()
		{
			_scope.run_ui([this]
			{
				if (_job->is_done()) return;

				if (_next >= _steps.size())
				{
					finish({});
					return;
				}

				{
					const running_guard guard(_running);
					const auto& step = _steps[_next++];
					_job->progress(static_cast<double>(_next) / static_cast<double>(_steps.size()), step.line);
					act(step);
				}

				if (_job->is_done())
					_host.scope().run_ui([&host = _host] { ui::agent_detail::prune_operations(host); });
			});
		}

		// After a step: once the window has caught up, or once seconds have passed, or once it has settled.
		void then_next(const double seconds = 0.0, const bool settle = false)
		{
			if (_job->is_done()) return;
			auto alive = _scope.guard([] { return true; });
			auto cont = _scope.guard([this](bool) { next(); });

			if (seconds > 0.0)
			{
				_host.when([this, alive] { return !alive() || _job->is_done(); }, 0.0, seconds, std::move(cont));
			}
			else if (settle)
			{
				_host.when([this, alive] {
					return !alive() || _job->is_done() || (_host.settled() && _host.app().agent_caught_up());
				}, 0.3, 60.0, std::move(cont));
			}
			else
			{
				_host.when([this, alive] { return !alive() || _job->is_done() || _host.app().agent_caught_up(); },
				           caught_up_quiet_s, caught_up_timeout_s, std::move(cont));
			}
		}

		// The steps over - all acted out, ended by a dialog or menu, or cancelled - with every key they held let go of.
		void finish(const std::string& ended, const bool cancelled = false)
		{
			if (_job->is_done()) return;
			release_all();
			_job->complete(cancelled ? core::mcp::tool_result::error("ui_input was cancelled") : answer(ended));
			if (_running == 0) _host.scope().run_ui([&host = _host] { ui::agent_detail::prune_operations(host); });
		}

		// then, once seconds have passed, unless the steps have ended meanwhile.
		void after(const double seconds, std::function<void()> then)
		{
			if (_job->is_done()) return;
			auto alive = _scope.guard([] { return true; });
			_host.when([this, alive] { return !alive() || _job->is_done(); }, 0.0, seconds,
			           _scope.guard([this, then = std::move(then)](bool)
			{
				if (_job->is_done()) return;

				{
					const running_guard guard(_running);
					then();
				}

				if (_job->is_done())
					_host.scope().run_ui([&host = _host] { ui::agent_detail::prune_operations(host); });
			}));
		}

		void missed(const input_step& step, const std::string& why)
		{
			_missed.push_back(std::format("{} ({})", step.line, why));
		}

		// Where the keys go: the window the pointer is on, or the application's.
		ui::frame_id keyboard_window() const { return _frame ? _frame : _host.app().agent_window().id(); }

		bool holds(const platform::key key) const
		{
			return std::ranges::any_of(_held, [key](const held_key& h) { return h.key == key; });
		}

		// The modifiers held down, which a key pressed meanwhile is pressed with, as on a keyboard.
		platform::key_state held_modifiers() const
		{
			platform::key_state keys;
			keys.control = holds(platform::key::control);
			keys.shift = holds(platform::key::shift);
			keys.alt = holds(platform::key::alt);
			keys.meta = holds(platform::key::left_meta) || holds(platform::key::right_meta);
			return keys;
		}

		platform::key_state with_held(platform::key_state keys) const
		{
			const auto held = held_modifiers();
			keys.control = keys.control || held.control;
			keys.shift = keys.shift || held.shift;
			keys.alt = keys.alt || held.alt;
			keys.meta = keys.meta || held.meta;
			return keys;
		}

		void press_down(const platform::key key)
		{
			const auto window = keyboard_window();
			_held.push_back({window, key});
			send_key_down(window, key, held_modifiers());
		}

		void let_go(const platform::key key)
		{
			const auto found = std::ranges::find_if(_held, [key](const held_key& h) { return h.key == key; });
			if (found == _held.end()) return;
			const auto frame = found->frame;
			_held.erase(found);
			send_key_up(frame, key, held_modifiers());
		}

		// A chord's key held down after the modifiers it names, each a key of its own, as fingers press them.
		void hold_chord(const platform::key key, const platform::key_state keys)
		{
			using enum platform::key;
			if (keys.control && !holds(control)) press_down(control);
			if (keys.shift && !holds(shift)) press_down(shift);
			if (keys.alt && !holds(alt)) press_down(alt);
			if (keys.meta && !holds(left_meta)) press_down(left_meta);
			if (!holds(key)) press_down(key);
		}

		// A chord's key let go of, then the modifiers it names.
		void release_chord(const platform::key key, const platform::key_state keys)
		{
			using enum platform::key;
			let_go(key);
			if (keys.meta) let_go(left_meta);
			if (keys.alt) let_go(alt);
			if (keys.shift) let_go(shift);
			if (keys.control) let_go(control);
		}

		// A chord pressed and let go as a keyboard sends it: each modifier it names and is not held already pressed
		// as a key of its own before the key, and let go after it, for what reads the keys themselves - an
		// emulator's keyboard - and not only the modifiers each key carries.
		void press_chord(const platform::key key, const platform::key_state keys)
		{
			using enum platform::key;
			std::vector<platform::key> pressed;
			for (const auto& [named, modifier] : {std::pair{keys.control, control}, std::pair{keys.shift, shift},
			                                      std::pair{keys.alt, alt}, std::pair{keys.meta, left_meta}})
			{
				if (!named || key == modifier || holds(modifier)) continue;
				press_down(modifier);
				pressed.push_back(modifier);
			}
			send_key(keyboard_window(), key, with_held(keys));
			for (auto i = pressed.rbegin(); i != pressed.rend(); ++i) let_go(*i);
		}

		void release_all()
		{
			while (!_held.empty()) let_go(_held.back().key);
		}

		// press: each character's key pressed, held a moment and let go - with Shift for one that needs it, as a
		// typist's fingers type it - then the next, a moment later.
		void type_keys(const input_step& step, const std::shared_ptr<const std::vector<char32_t>>& text, size_t at)
		{
			auto key = platform::key::none;
			auto shift = false;

			for (; at < text->size(); ++at)
			{
				if (!ui::key_for_character((*text)[at], key, shift))
					missed(step, std::format("no key types {}", utf8_of((*text)[at])));
				else if (holds(key)) missed(step, std::format("{} is held", utf8_of((*text)[at])));
				else break;
			}

			if (at >= text->size())
			{
				then_next();
				return;
			}

			const auto with_shift = shift && !holds(platform::key::shift);
			if (with_shift) press_down(platform::key::shift);
			press_down(key);

			after(typed_key_seconds, [this, step, text, at, key, with_shift]
			{
				let_go(key);
				if (with_shift) let_go(platform::key::shift);
				after(typed_gap_seconds, [this, step, text, at] { type_keys(step, text, at + 1); });
			});
		}

		void act(const input_step& step)
		{
			const auto left = platform::pointer_button::left;
			const auto& w = step.words;
			auto why = std::string{};

			if (step.verb == "point" || step.verb == "drag")
			{
				const auto anchor = find_anchor(_host, w, why);

				if (!anchor) missed(step, why);
				else if (step.verb == "point" || !_frame)
				{
					_frame = anchor->first;
					_pointer = anchor->second;
					send_pointer(_frame, platform::pointer_action::move, left, _pointer);
				}
				else
				{
					// Pressed where the pointer is, and let go at the anchor in its frame.
					constexpr auto steps = 8;
					const auto from = _pointer;
					const auto to = anchor->second;
					send_pointer(_frame, platform::pointer_action::down, left, from);
					for (auto i = 1; i <= steps; ++i)
						send_pointer(_frame, platform::pointer_action::move, left,
						             {from.x + (to.x - from.x) * i / steps, from.y + (to.y - from.y) * i / steps});
					send_pointer(_frame, platform::pointer_action::up, left, to);
					_pointer = to;
				}
			}
			else if (step.verb == "click" || step.verb == "double-click" || step.verb == "right-click")
			{
				platform::key_state keys;
				keys.control = std::ranges::find(w, "ctrl") != w.end();
				keys.shift = std::ranges::find(w, "shift") != w.end();
				keys.meta = std::ranges::find(w, "cmd") != w.end() || std::ranges::find(w, "meta") != w.end();

				if (!_frame) missed(step, "point first: the pointer is not on the window");
				else if (step.verb == "right-click")
				{
					send_click(_frame, _pointer, platform::pointer_button::right, keys);
					send_context_menu(_frame, _pointer);
				}
				else
				{
					send_click(_frame, _pointer, left, keys);

					if (step.verb == "double-click")
					{
						send_pointer(_frame, platform::pointer_action::double_click, left, _pointer, keys);
						send_pointer(_frame, platform::pointer_action::up, left, _pointer, keys);
					}
				}
			}
			else if (step.verb == "wheel")
			{
				constexpr auto wheel_detent = 120;
				const auto notches = w.size() >= 2 ? std::max(1, core::to_int(w[1])) : 1;
				if (!_frame) missed(step, "point first: the pointer is not on the window");
				else send_wheel(_frame, _pointer, (w.front() == "up" ? notches : -notches) * wheel_detent);
			}
			else if (step.verb == "text" || step.verb == "type")
			{
				const auto window = keyboard_window();

				if (step.verb == "type")
				{
					send_key(window, platform::key::a, platform::key_state::primary_only());
				}

				const auto& text = w.front();
				size_t start = 0;

				for (auto end = text.find('\n'); start <= text.size(); end = text.find('\n', start))
				{
					const auto line = std::string_view(text).substr(start,
					                                                end == std::string::npos ? end : end - start);
					if (!line.empty()) send_text(window, line);
					if (end == std::string::npos) break;
					send_key(window, platform::key::enter, {});
					start = end + 1;
				}
			}
			else if (step.verb == "key")
			{
				auto key = platform::key::none;
				platform::key_state keys;
				ui::parse_key_chord(w.front(), key, keys);
				press_chord(key, keys);
			}
			else if (step.verb == "key-down" || step.verb == "key-up" || step.verb == "hold")
			{
				auto key = platform::key::none;
				platform::key_state keys;
				ui::parse_key_chord(w.front(), key, keys);

				if (step.verb == "key-up")
				{
					if (holds(key)) release_chord(key, keys);
					else missed(step, "it is not held");
				}
				else if (holds(key))
				{
					missed(step, "it is held already");
				}
				else
				{
					hold_chord(key, keys);

					if (step.verb == "hold")
					{
						after(std::clamp(core::to_double(w[1]), 0.0, 60.0), [this, key, keys]
						{
							release_chord(key, keys);
							then_next();
						});
						return;
					}
				}
			}
			else if (step.verb == "press")
			{
				type_keys(step, std::make_shared<const std::vector<char32_t>>(code_points(w.front())), 0);
				return;
			}
			else if (step.verb == "command")
			{
				const auto c = _host.find_command(w.front());

				if (!c || !c->command) missed(step, "there is no such command");
				else if (!c->command->enable)
					missed(step,
					       c->command->disabled_reason.empty() ? "it cannot run now" : c->command->disabled_reason);
				else if (!c->command->invoke && c->command->menu)
				{
					if (!_host.open_command_menu(c->command)) missed(step, "the menu did not open");
				}
				else if (const auto result = _host.app().agent_run(*c); !result) missed(step, result.diagnostic);
			}
			else if (step.verb == "wait")
			{
				then_next(std::clamp(core::to_double(w.front()), 0.0, 60.0));
				return;
			}
			else if (step.verb == "settle")
			{
				then_next(0.0, true);
				return;
			}

			then_next();
		}

		core::mcp::tool_result answer(const std::string& ended) const
		{
			core::json::writer json;
			json.object().boolean("ok", _missed.empty() && ended.empty());
			json.integer("steps", static_cast<int64_t>(_next)).integer("of", static_cast<int64_t>(_steps.size()));
			json.key("missed").array();
			for (const auto& m : _missed) json.text(m);
			json.end_array();
			json.key("window").raw(_host.view_json(10));
			json.key("dialogs").raw(_host.dialogs_json());
			json.key("menu").raw(_host.menu_json());
			json.end_object();

			auto text = std::format("Acted out {} of {} steps", _next, _steps.size());
			if (!ended.empty()) text += ". " + ended;
			if (!_missed.empty()) text += ". Nothing to act on for: " + join(_missed, "; ");
			if (const auto view = _host.view_text(0); !view.empty()) text += ". " + view;
			text += _host.dialogs_text() + _host.menu_text();
			return core::mcp::structured_result(std::move(text), json.str(), !_missed.empty());
		}

		ui::agent_host& _host;
		ui::agent_job_ptr _job;
		std::vector<input_step> _steps;
		size_t _next = 0;
		// The window the pointer is on, by id; none until a step points.
		ui::frame_id _frame = 0;
		core::pointi _pointer;
		std::vector<std::string> _missed;
		std::vector<held_key> _held;
		int _running = 0;
		// Declared last so queued callbacks are invalidated first on destruction.
		platform::ui_scope _scope;
	};

	// The steps, each checked before any is acted out; why not, where one is not a step.
	constexpr size_t max_input_steps = 4096;

	std::vector<input_step> read_steps(const ui::agent_host& host, const std::string_view text, std::string& why)
	{
		std::vector<input_step> steps;
		auto number = 0;

		for (const auto raw : core::split(text, false, [](const char c) { return c == '\n'; }))
		{
			++number;
			const auto line = core::trim(raw);
			if (line.empty() || line.starts_with('#')) continue;

			if (steps.size() >= max_input_steps)
			{
				why = std::format("Too many steps (limit is {})", max_input_steps);
				return {};
			}

			const auto words = split_words(line);

			if (!words || words->empty())
			{
				why = std::format("line {}: a quote is not closed: {}", number, line);
				return {};
			}

			input_step step{core::to_lower((*words)[0]), {words->begin() + 1, words->end()}, std::string(line)};
			const auto& w = step.words;
			const auto& verb = step.verb;
			auto valid = false;

			if (verb == "point" || verb == "drag") valid = !w.empty();
			else if (verb == "click" || verb == "double-click" || verb == "right-click")
				valid = std::ranges::all_of(w, [](const std::string& m) { return m == "ctrl" || m == "shift"; });
			else if (verb == "wheel") valid = !w.empty() && (w[0] == "up" || w[0] == "down");
			else if (verb == "text" || verb == "type" || verb == "press" || verb == "command" || verb == "wait")
				valid = w.size() == 1;
			else if (verb == "settle") valid = w.empty();
			else if (verb == "key" || verb == "key-down" || verb == "key-up" || verb == "hold")
			{
				auto key = platform::key::none;
				platform::key_state keys;
				valid = w.size() == (verb == "hold" ? 2u : 1u) && ui::parse_key_chord(w[0], key, keys) &&
				        (verb != "hold" || core::to_double(w[1]) > 0.0);
			}

			if (!valid)
			{
				why = std::format("line {}: '{}' is not a step: point, click, double-click, right-click, drag, wheel, "
				                  "type, text, press, key, key-down, key-up, hold, command, wait or settle",
				                  number, line);
				return {};
			}

			// A step reaches the commands command_run does, and is held to the same tiers.
			if (verb == "command")
			{
				if (const auto c = host.find_command(w[0]))
				{
					if (auto refused = host.command_refusal(*c); !refused.empty())
					{
						why = std::format("line {}: {}", number, refused);
						return {};
					}
				}
			}

			steps.push_back(std::move(step));
		}

		if (steps.empty()) why = "There are no steps";
		return steps;
	}
}

void ui::agent_detail::add_input_tool(agent_host& host)
{
	core::mcp::tool t;
	t.name = "ui_input";
	t.title = "Act out input";
	t.description =
		"Acts out steps in the window as a user would, one step a line, each once the window has caught up with the "
		"one before: point <anchor> moves the pointer - at <x> <y> (fractions of the window from its top left), "
		"presentation <x> <y> (fractions of what it shows on another screen), control <id> (an id ui_controls lists) "
		"or button <command> - then click [ctrl] [shift], double-click, "
		"right-click, drag <anchor>, wheel up|down [<notches>], type '<text>' (replacing what the box with the keyboard "
		"holds), text '<text>' (typed where the keyboard is), press '<text>' (typed as key presses, each key held a "
		"moment, Shift with those that need it - for what reads keys rather than text: an emulator, a game), key <key> "
		"(ctrl+s, escape, f2, comma or ,), key-down <key> and key-up <key> (a key held down and let go of), hold <key> "
		"<seconds> (a key held that long), command <name>, wait <seconds> and settle. The pointer and keys are given to "
		"the window as its own input, so they reach what a user's would; the user's own pointer and keyboard are not "
		"used. A key held is let go of as the steps end, however they end. A dialog or menu that opens ends the steps, "
		"and ui_state shows it.";
	t.input_schema = std::format(
		R"({{"type":"object","properties":{{"steps":{{"type":"string","description":"One step a line"}},{}}},"required":["steps"],"additionalProperties":false}})",
		wait_property);
	t.annotations.destructive = true;
	t.handler = [&host](const core::mcp::call_ptr& call)
	{
		if (host.refused_while_modal(call)) return;

		std::string why;
		auto steps = read_steps(host, call->text("steps"), why);

		if (!why.empty())
		{
			call->finish(core::mcp::tool_result::error(std::move(why)));
			return;
		}

		const auto job = host.start_job("ui_input");
		auto player = std::make_unique<input_player>(host, job, std::move(steps));
		auto* const raw = player.get();
		own_operation(host, std::move(player));
		raw->start();
		host.wait(call, job, agent_host::wait_seconds(*call), false);
	};
	host.add(std::move(t), agent_tier::write, true);
}
