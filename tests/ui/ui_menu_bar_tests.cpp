// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Headless menu-bar navigation, system-key routing, and recursive accelerator tests.

#include "libdesktop/ui.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/menu.h"
#include "libdesktop/ui/menu_bar.h"
#include "test.h"

using namespace std::literals;

namespace
{
	class fixed_measure final : public render::measure_context
	{
	public:
		fixed_measure() { bind_measure(*this); }

		core::sizei measure_text(const std::string_view text, const render::font_face, const render::text_style,
		                         const int, const int = 0)
		{
			return {static_cast<int>(text.size()) * 8, 20};
		}

		int text_line_height(const render::font_face) { return 20; }
		render::text_layout_ptr create_text_layout(const render::font_face) { return {}; }
	};

	class recording_listener final : public ui::frame_host
	{
	public:
		std::vector<std::pair<ui::element_ptr, core::pointi>> roots;

		void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override
		{
			for (const auto& [root, offset] : roots)
				if (root) visit(*root, offset);
		}

		void on_window_layout(render::measure_context&, core::sizei, bool) override {}
		void on_window_paint(render::draw_context&) override {}
	};

	class key_probe final : public ui::control
	{
	public:
		int key_count = 0;

		explicit key_probe(const bool typing) { traits.typing = typing; }

		core::sizei measure_content(render::measure_context&, const int) const override { return {120, 24}; }
		void paint(render::draw_context&, const bool) const override {}
		bool on_event(const ui::control_event& event) override
		{
			return ui::dispatch(event, [this](const ui::key_event&) -> bool
			{
				++key_count;
				return false;
			});
		}
	};

	class test_host final
	{
	public:
		fixed_measure metrics_impl;
		std::unique_ptr<recording_listener> events = std::make_unique<recording_listener>();
		ui::input_manager_ptr input;
		std::vector<std::vector<ui::command_ptr>> menus;
		bool keyboard = false;

		test_host() : input(std::make_unique<ui::input_manager>(*this)) {}
		~test_host() { input->detach(); }

		render::measure_context* measure() { return &metrics_impl; }
		void invalidate(core::recti) {}
		bool has_keyboard_focus() const { return keyboard; }
		void take_keyboard_focus()
		{
			keyboard = true;
			input->keyboard_focus(true);
		}
		void capture_pointer(bool) {}
		void set_cursor(platform::cursor) {}
		core::pointi client_to_screen(const core::pointi loc) const { return loc + core::pointi{100, 200}; }
		void track_menu(core::recti, const std::vector<ui::command_ptr>& commands) { menus.push_back(commands); }
		ui::frame_ptr create_popup(ui::frame_host&, const render::color_style&) { return nullptr; }
		ui::frame_host* listener() const { return events.get(); }
		void text_input(bool, core::recti) {}
		void caret_timer(bool, std::chrono::milliseconds) {}
		bool is_dialog() const { return false; }
		void close(bool) {}

		template <class T> T* add(std::unique_ptr<T> control, const core::recti bounds)
		{
			auto* const raw = control.get();
			events->roots.emplace_back(std::move(control), core::pointi{});
			raw->is_visible(true);
			raw->layout(metrics_impl, bounds);
			input->layout();
			return raw;
		}
	};

	ui::command_ptr make_leaf(const platform::key key, const uint32_t modifiers, bool& invoked)
	{
		auto result = std::make_shared<ui::command>();
		result->text = "Open";
		result->accelerators.push_back({key, modifiers});
		result->invoke = [&invoked]
		{
			invoked = true;
		};
		return result;
	}

	ui::command_ptr make_menu(const std::string_view text, std::vector<ui::command_ptr> items)
	{
		auto result = std::make_shared<ui::command>();
		result->text = text;
		result->menu = [items = std::move(items)]
		{
			return items;
		};
		return result;
	}

	platform::key_state alt_key()
	{
		platform::key_state result;
		result.alt = true;
		return result;
	}

	void press_alt(test_host& host)
	{
		assert_equal(true, host.input->system_key(platform::key::alt, {}, true), "Alt down");
		assert_equal(true, host.input->system_key(platform::key::alt, {}, false), "Alt up");
	}

	// A menu's keys reach its rows as the menu stands - nested, and the keypad's digits for the top row's - but not a row
	// that is dimmed or hidden.
	void should_dispatch_nested_accelerators_and_numpad()
	{
		bool invoked = false;
		const auto leaf = make_leaf(platform::key::o, platform::keyboard_accelerator_t::control, invoked);
		ui::command_set file;
		file.add_menus({make_menu("&File", {leaf})});

		platform::key_state control;
		control.control = true;
		assert_equal(true, file.key(platform::key::o, control), "nested accelerator runs");
		assert_equal(true, invoked, "nested command invoked");

		bool disabled_invoked = false;
		bool invisible_invoked = false;
		bool digit_invoked = false;
		const auto disabled = make_leaf(platform::key::d, 0, disabled_invoked);
		const auto invisible = make_leaf(platform::key::i, 0, invisible_invoked);
		const auto digit = make_leaf(platform::key::d1, 0, digit_invoked);
		disabled->enable = false;
		invisible->visible = false;
		ui::command_set state;
		state.add_menus({make_menu("&State", {disabled, invisible, digit})});

		assert_equal(false, state.key(platform::key::d, {}), "disabled command is skipped");
		assert_equal(false, state.key(platform::key::i, {}), "invisible command is skipped");
		assert_equal(true, state.key(platform::key::numpad1, {}), "numpad digit is normalized");
		assert_equal(true, digit_invoked, "numpad command invoked");
		assert_equal(false, disabled_invoked, "disabled command stayed idle");
		assert_equal(false, invisible_invoked, "invisible command stayed idle");

		// A menu's row of buttons - cut, copy and paste - answers the keys of each button.
		bool copied = false;
		bool cut_invoked = false;
		const auto cut = make_leaf(platform::key::x, platform::keyboard_accelerator_t::control, cut_invoked);
		cut->enable = false;
		const auto row = std::make_shared<ui::command>();
		row->buttons = {cut, make_leaf(platform::key::c, platform::keyboard_accelerator_t::control, copied)};
		ui::command_set edit;
		edit.add_menus({make_menu("&Edit", {row})});
		assert_equal(true, edit.key(platform::key::c, control), "a button of a row answers its keys");
		assert_equal(true, copied, "and is invoked");
		assert_equal(false, edit.key(platform::key::x, control), "unless it is dimmed");
		assert_equal(false, cut_invoked, "which stays idle");
	}

	// A command added to a set is found by its id and runs by its own keys while it is enabled, whether or not a menu
	// shows it, brought up to date first; added under an id taken, it replaces the one before. A key reaches only the
	// commands the caller lets it, and an added command answers before a menu's row bound to the same key.
	void should_run_added_commands_by_their_keys()
	{
		constexpr auto ctrl = platform::keyboard_accelerator_t::control;
		platform::key_state control;
		control.control = true;

		auto saved = 0;
		auto allowed = true;
		const auto save = std::make_shared<ui::command>(ui::command{
			.id = "file_save",
			.text = "&Save",
			.accelerators = {{platform::key::s, ctrl}},
			.visible = false,
			.invoke = [&saved] { ++saved; },
			.update = [&allowed](ui::command& c) { c.enable = allowed; },
		});
		auto menu_saved = false;
		const auto menu_save = make_leaf(platform::key::s, ctrl, menu_saved);

		ui::command_set set;
		set.add(save);
		set.add_menus({make_menu("&File", {menu_save})});
		assert_equal(true, set.find("file_save") == save, "an added command is found by its id");
		assert_equal(true, set.find("missing") == nullptr, "and an id no command has finds nothing");

		assert_equal(true, set.key(platform::key::s, control), "its key runs it, though no menu shows it");
		assert_equal(true, saved == 1 && !menu_saved, "before a menu's row bound to the same key");

		allowed = false;
		assert_equal(true, set.key(platform::key::s, control),
		             "brought up to date and dimmed, the key falls to the menu's row");
		assert_equal(true, saved == 1 && menu_saved, "which runs in its place");

		allowed = true;
		menu_saved = false;
		assert_equal(false, set.key(platform::key::s, control, [](const ui::command&) { return false; }),
		             "a key reaches no command the caller does not let it");
		assert_equal(true, saved == 1 && !menu_saved, "so nothing runs");

		auto replaced = 0;
		set.add(std::make_shared<ui::command>(ui::command{.id = "file_save", .invoke = [&replaced] { ++replaced; }}));
		assert_equal(true, set.find("file_save") != save && set.added().size() == 1u,
		             "added again under its id, a command replaces the one before");
	}

	// Every way a command runs - a key, a menu, a toolbar, a link, an agent - goes through run_command: brought up to
	// date, run only while enabled, with ui::is_command_active() true, its exception logged rather than thrown on, and the
	// listeners told before and after.
	void should_run_commands_one_way()
	{
		auto ran = 0;
		auto active = false;
		std::vector<std::string> told;
		ui::on_command_start([&told, &ran](const ui::command& c) { told.push_back(std::format("{} {}", c.id, ran)); });
		ui::on_command_run([&told](const ui::command& c) { told.push_back(c.id); });

		const auto c = std::make_shared<ui::command>(ui::command{.id = "go",
		                                                         .invoke = [&]
		{
			++ran;
			active = ui::is_command_active();
		}});
		assert_equal(true, ui::run_command(c).outcome == ui::command_outcome::ran, "an enabled command runs");
		assert_equal(1, ran, "once");
		assert_equal(true, active, "with a command active");
		assert_equal(true, told == std::vector<std::string>{"go 0", "go"},
		             "and the listeners are told before it is invoked and after");
		told.clear();

		c->update = [](ui::command& self)
		{
			self.enable = false;
		};
		assert_equal(true, ui::run_command(c).outcome == ui::command_outcome::not_run,
		             "a command its update dims does not run");
		assert_equal(1, ran, "so nothing more ran");

		const auto throws = std::make_shared<ui::command>(
			ui::command{.id = "throws", .invoke = [] { throw std::runtime_error("broken"); }});
		const auto failed = ui::run_command(throws);
		assert_equal(true, failed.outcome == ui::command_outcome::failed && failed.diagnostic == "broken",
		             "a command that throws reports the failure");
		assert_equal(false, ui::is_command_active(), "and no longer active after");
		assert_equal(true, told.size() == 2, "and the listeners are told");

		ui::on_command_start({});
		ui::on_command_run({});
		assert_equal(true, ui::run_command(nullptr).outcome == ui::command_outcome::not_run, "no command runs nothing");
	}

	// The keys a command shows: what it names itself, or else its chord with the key that completes it, or its
	// accelerators.
	void should_show_a_commands_keys()
	{
		constexpr auto ctrl = platform::keyboard_accelerator_t::control;
		ui::command c;
		assert_equal_strict("", ui::accelerator_text(c), "a command with no keys shows none");

		c.accelerators = {{platform::key::o, ctrl}};
		assert_equal_strict(platform::format_keyboard_accelerator({{platform::key::o, ctrl}}), ui::accelerator_text(c),
		                    "its accelerator, as the platform names it");

		c.chord = {platform::key::k, ctrl};
		assert_equal_strict(ui::format_chord({platform::key::k, ctrl}, {platform::key::o, ctrl}),
		                    ui::accelerator_text(c), "a chord and the key that completes it");

		c.accelerator_text = "Ctrl+Wheel";
		assert_equal_strict("Ctrl+Wheel", ui::accelerator_text(c), "or what the command names itself");

		c.accelerator_text.clear();
		c.chord = {};
		c.accelerators = {{platform::key::o, ctrl}, {platform::key::f3, 0}};
		assert_equal_strict(platform::format_keyboard_accelerator(c.accelerators), ui::accelerator_text(c),
		                    "every binding, as a keyboard reference lists them");
		assert_equal_strict(platform::format_keyboard_accelerator({{platform::key::o, ctrl}}),
		                    ui::primary_accelerator_text(c), "and the first alone, as a menu row or a bubble shows it");

		for (const auto key : {platform::key::numpad_add, platform::key::numpad0, platform::key::numpad_decimal,
		                       platform::key::slash, platform::key::comma, platform::key::caps_lock})
			assert_equal(true, platform::format_key(key) != "?",
			             std::format("the number pad's keys and punctuation are named ({:#x})",
			                         static_cast<uint32_t>(std::to_underlying(key))));
	}

	// Two keys pressed one after the other, as VS Code's Ctrl+K Ctrl+O, reach the command whose chord they are, through
	// its menu: the first is taken and waits, and the application is told so. A modifier pressed alone, or the first
	// key held down, is neither key; another key ends the chord as no command, saying so; Escape ends it quietly, and
	// so does the keyboard going elsewhere. The second key alone is another command's, and held down after the chord it
	// repeats nothing.
	void should_dispatch_two_key_chords()
	{
		constexpr auto ctrl = platform::keyboard_accelerator_t::control;
		auto folder_opened = false;
		auto file_opened = false;
		const auto folder = make_leaf(platform::key::o, ctrl, folder_opened);
		folder->chord = {platform::key::k, ctrl};
		const auto file = make_leaf(platform::key::o, ctrl, file_opened);
		ui::command_set set;
		set.add_menus({make_menu("&File", {folder, file})});

		auto& chords = set.chords();
		std::vector<std::string> waits;
		std::string unknown;
		chords.waiting = [&waits](const std::string_view first)
		{
			waits.emplace_back(first);
		};
		chords.unknown = [&unknown](const std::string_view first, const std::string_view second)
		{
			unknown = std::format("{} {}", first, second);
		};
		// As a shell offers a key: to its commands' chords, then to their accelerators.
		const auto press = [&](const platform::key key, const platform::key_state keys)
		{
			return set.key(key, keys);
		};

		platform::key_state control;
		control.control = true;
		auto held = control;
		held.repeat = true;
		const auto ctrl_k = platform::format_keyboard_accelerator({{platform::key::k, ctrl}});

		assert_equal(true, press(platform::key::o, control), "Ctrl+O alone runs a command");
		assert_equal(true, file_opened && !folder_opened, "the one bound to it alone");
		file_opened = false;

		assert_equal(true, press(platform::key::k, control), "Ctrl+K begins the chord");
		assert_equal(true, waits.size() == 1 && waits.back() == ctrl_k, "and the application hears it waits");
		assert_equal(true, chords.pending().has_value(), "for the second key");
		assert_equal(true, press(platform::key::control, control), "Ctrl pressed alone is taken");
		assert_equal(true, press(platform::key::k, held), "as is Ctrl+K held down");
		assert_equal(true, chords.pending().has_value(), "neither of which is the second key");
		assert_equal(true, press(platform::key::o, control), "Ctrl+O completes the chord");
		assert_equal(true, folder_opened && !file_opened, "running its command, not Ctrl+O's own");
		assert_equal(true, waits.size() == 2 && waits.back().empty(), "and the wait is over");
		assert_equal(true, press(platform::key::o, held), "Ctrl+O held down after it is taken");
		assert_equal(false, file_opened, "and repeats nothing");

		folder_opened = false;
		press(platform::key::k, control);
		assert_equal(true, press(platform::key::x, {}), "any other second key is taken");
		assert_equal(std::format("{} {}", ctrl_k, platform::format_keyboard_accelerator({{platform::key::x, 0}})),
		             unknown, "and is no command, which the application hears");
		assert_equal(false, folder_opened || file_opened, "so nothing runs");

		unknown.clear();
		press(platform::key::k, control);
		assert_equal(true, press(platform::key::escape, {}), "Escape ends a chord");
		assert_equal(true, unknown.empty() && !chords.pending(), "quietly");

		press(platform::key::k, control);
		set.cancel();
		assert_equal(true, !chords.pending() && waits.back().empty(), "as the keyboard going elsewhere does");
		assert_equal(true, press(platform::key::o, control) && file_opened && !folder_opened,
		             "after which Ctrl+O is its own");

		folder->enable = false;
		file_opened = false;
		press(platform::key::k, control);
		assert_equal(true, press(platform::key::o, control), "a dimmed command's chord is still taken");
		assert_equal(false, folder_opened || file_opened, "and runs nothing");
		assert_equal(false, set.key(platform::key::j, control), "a key that begins no chord is left alone");
	}

	void should_resolve_keys_in_the_current_enabled_menu()
	{
		constexpr auto ctrl = platform::keyboard_accelerator_t::control;
		const platform::key_state control{.control = true};
		bool first_ran = false;
		bool second_ran = false;
		bool shortcut_ran = false;
		const auto first = make_leaf(platform::key::o, ctrl, first_ran);
		const auto second = make_leaf(platform::key::o, ctrl, second_ran);
		first->chord = second->chord = {platform::key::k, ctrl};
		second->id = "current";
		const auto shortcut = make_leaf(platform::key::s, ctrl, shortcut_ran);
		auto current = first;
		auto enabled = false;
		auto branch = std::make_shared<ui::command>();
		branch->update = [&](ui::command& c)
		{
			c.enable = enabled;
		};
		branch->menu = [&]
		{
			return std::vector{current, shortcut};
		};
		ui::command_set set;
		set.add_menus({make_menu("&File", {branch})});

		assert_equal(false, set.key(platform::key::s, control), "an accelerator cannot reach into a dimmed branch");
		assert_equal(false, set.key(platform::key::k, control), "neither can a chord prefix");
		enabled = true;
		assert_equal(true, set.key(platform::key::s, control) && shortcut_ran, "the current enabled branch answers");
		assert_equal(true, set.key(platform::key::k, control), "a chord starts there");
		current = second;
		assert_equal(true, set.find("current") == second, "ID lookup sees the same rebuilt menu");
		assert_equal(true, set.key(platform::key::o, control) && second_ran && !first_ran,
		             "the second key uses the rebuilt menu");
	}

	void should_not_open_speed_for_alt_f4()
	{
		bool invoked = false;
		test_host host;
		host.add(ui::make_menu_bar({make_menu("&Speed", {make_leaf(platform::key::s, 0, invoked)})}), {0, 0, 320, 32});
		host.input->system_key(platform::key::alt, {}, true);
		host.input->system_key(platform::key::f4, alt_key(), true);
		host.input->system_key(platform::key::alt, {}, false);
		assert_equal(0, static_cast<int>(host.menus.size()), "Alt+F4 did not open a mnemonic title");
		assert_equal(false, host.input->in_system_mode(), "Alt+F4 did not enter menu mode");
	}

	void should_not_enter_menu_mode_after_alt_enter()
	{
		test_host host;
		host.add(ui::make_menu_bar({make_menu("&File", {std::make_shared<ui::command>()})}), {0, 0, 320, 32});
		host.input->system_key(platform::key::alt, {}, true);
		host.input->key_down(platform::key::enter, {});
		host.input->system_key(platform::key::alt, {}, false);
		assert_equal(false, host.input->in_system_mode(), "Alt+Enter did not enter menu mode");
	}

	void should_not_enter_menu_mode_after_alt_click()
	{
		test_host host;
		host.add(ui::make_menu_bar({make_menu("&File", {std::make_shared<ui::command>()})}), {0, 0, 320, 32});
		host.input->system_key(platform::key::alt, {}, true);
		host.input->pointer_down({.loc = {300, 300}});
		host.input->system_key(platform::key::alt, {}, false);
		assert_equal(false, host.input->in_system_mode(), "Alt+click did not enter menu mode");
	}

	void should_toggle_menu_mode_with_two_alt_taps()
	{
		test_host host;
		host.add(ui::make_menu_bar({make_menu("&File", {std::make_shared<ui::command>()})}), {0, 0, 320, 32});
		press_alt(host);
		assert_equal(true, host.input->in_system_mode(), "first Alt tap enters menu mode");
		press_alt(host);
		assert_equal(false, host.input->in_system_mode(), "second Alt tap leaves menu mode");
	}

	// Windows reports AltGr as Ctrl+Alt, and a native menu bar answers neither: AltGr+F types a character in some
	// layouts, and a tap of AltGr alone types nothing.
	void should_not_open_menus_for_ctrl_alt()
	{
		auto asked = 0;
		const auto file = std::make_shared<ui::command>();
		file->text = "&File";
		file->menu = [&asked]
		{
			++asked;
			return std::vector<ui::command_ptr>{};
		};

		test_host host;
		host.add(ui::make_menu_bar({file}), {0, 0, 320, 32});
		platform::key_state control;
		control.control = true;
		platform::key_state control_alt = control;
		control_alt.alt = true;

		host.input->system_key(platform::key::alt, control_alt, true);
		host.input->system_key(platform::key::f, control_alt, true);
		assert_equal(0, asked, "Ctrl+Alt+F opens no menu");
		host.input->system_key(platform::key::alt, control, false);
		assert_equal(false, host.input->in_system_mode(), "and letting Alt go with Ctrl held enters no menu mode");

		host.input->system_key(platform::key::alt, control_alt, true);
		host.input->system_key(platform::key::alt, control, false);
		assert_equal(false, host.input->in_system_mode(), "nor does a tap of AltGr alone");

		host.input->system_key(platform::key::f, alt_key(), true);
		assert_equal(1, asked, "while Alt+F opens the menu it marks");
	}

	void should_keep_editor_focus_when_clicking_title()
	{
		test_host host;
		auto* const editor = host.add(std::make_unique<key_probe>(true), {0, 40, 320, 80});
		host.add(ui::make_menu_bar({make_menu("&File", {std::make_shared<ui::command>()})}), {0, 0, 320, 32});
		assert_equal(true, host.input->focus(editor), "editor focused before title click");
		host.input->pointer_down({.loc = {4, 4}});
		assert_equal(true, host.input->focused() == editor, "menu title did not steal editor focus");
	}

	void should_swallow_menu_keys_before_typing_control()
	{
		test_host host;
		auto* const editor = host.add(std::make_unique<key_probe>(true), {0, 40, 320, 80});
		host.add(ui::make_menu_bar({make_menu("&File", {std::make_shared<ui::command>()})}), {0, 0, 320, 32});
		host.input->focus(editor);
		host.input->system_key(platform::key::f10, {}, true);
		assert_equal(true, host.input->focused() == editor, "F10 menu mode keeps editor focus");
		host.input->system_key(platform::key::escape, {}, true);
		host.input->system_key(platform::key::f10, {}, true);
		host.input->system_key(platform::key::z, {}, true);
		host.input->system_key(platform::key::down, {}, true);
		assert_equal(0, editor->key_count, "menu mode swallowed Escape, letters and Down");
	}

	void should_move_titles_and_preserve_popup_horizontal_keys()
	{
		bool first_invoked = false;
		bool second_invoked = false;
		const auto first_item = make_leaf(platform::key::d1, 0, first_invoked);
		const auto second_item = make_leaf(platform::key::d2, 0, second_invoked);
		test_host host;
		host.add(ui::make_menu_bar({make_menu("&File", {first_item}), make_menu("&View", {second_item})}),
		         {0, 0, 320, 32});
		host.input->system_key(platform::key::f10, {}, true);
		host.input->system_key(platform::key::right, {}, true);
		host.input->system_key(platform::key::down, {}, true);
		assert_equal(1, static_cast<int>(host.menus.size()), "Right moved to the next title");
		assert_equal(true, host.menus.front().front() == second_item, "next title opened its menu");

		class menu_probe_host final
		{
		public:
			fixed_measure metrics;
			bool submenu_opened = false;
			bool submenu_closed = false;

			render::measure_context* menu_measure() { return &metrics; }
			ui::frame_ptr create_menu_popup(ui::frame_host&, ui::frame*) { return std::make_unique<ui::null_frame>(); }
			core::recti menu_work_area(core::recti) { return {0, 0, 1000, 800}; }
			void run_menu_loop(ui::menu_session& session)
			{
				session.key_down(platform::key::down, {});
				assert_equal(true, session.takes_horizontal_key(platform::key::right),
				             "Right belongs to a submenu row");
				session.key_down(platform::key::right, {});
				submenu_opened = session.popups().size() == 2;
				assert_equal(true, session.takes_horizontal_key(platform::key::left),
				             "Left belongs to an open submenu");
				session.key_down(platform::key::left, {});
				submenu_closed = session.popups().size() == 1;
				session.cancel();
			}
		};

		const auto child = make_leaf(platform::key::c, 0, first_invoked);
		const auto submenu = make_menu("Submenu", {child});
		menu_probe_host menu_host;
		ui::track_drawn_menu(menu_host, {100, 100, 140, 132}, {0, 0, 500, 500}, {submenu});
		assert_equal(true, menu_host.submenu_opened, "Right opened the selected submenu");
		assert_equal(true, menu_host.submenu_closed, "Left closed the selected submenu");
	}

	void should_honour_explicit_command_menu_role()
	{
		auto localized_quit = std::make_shared<ui::command>();
		localized_quit->text = "&Beenden";
		localized_quit->role = platform::app_menu_role::quit;

		auto localized_settings = std::make_shared<ui::command>();
		localized_settings->text = "&Einstellungen...";
		localized_settings->role = platform::app_menu_role::settings;

		auto english_about = std::make_shared<ui::command>();
		english_about->text = "About Demo";

		const std::array<ui::command_ptr, 3> cmds{localized_quit, localized_settings, english_about};
		const auto items = ui::build_app_menu_items(cmds);
		assert_equal(size_t{3}, items.size(), "all three commands converted");
		assert_equal(true, items[0].role == platform::app_menu_role::quit,
		             "explicit quit role survives localized label");
		assert_equal(true, items[1].role == platform::app_menu_role::settings,
		             "explicit settings role survives localized label");
		assert_equal(true, items[2].role == platform::app_menu_role::about,
		             "unspecified role still falls back to English heuristic");
	}
}

void register_ui_menu_bar_tests(test_registry& tests)
{
	tests.add("Should dispatch nested accelerators and normalize numpad"s,
	          should_dispatch_nested_accelerators_and_numpad);
	tests.add("Should dispatch two-key chords"s, should_dispatch_two_key_chords);
	tests.add("Should resolve keys in the current enabled menu"s, should_resolve_keys_in_the_current_enabled_menu);
	tests.add("Should run added commands by their keys"s, should_run_added_commands_by_their_keys);
	tests.add("Should run commands one way"s, should_run_commands_one_way);
	tests.add("Should show a command's keys"s, should_show_a_commands_keys);
	tests.add("Should reject Alt+F4 as a mnemonic"s, should_not_open_speed_for_alt_f4);
	tests.add("Should reject Alt+Enter as a menu tap"s, should_not_enter_menu_mode_after_alt_enter);
	tests.add("Should reject Alt+click as a menu tap"s, should_not_enter_menu_mode_after_alt_click);
	if (platform::alt_activates_menu_bar)
	{
		tests.add("Should toggle menu mode with two Alt taps"s, should_toggle_menu_mode_with_two_alt_taps);
		tests.add("Should not open menus for Ctrl+Alt"s, should_not_open_menus_for_ctrl_alt);
	}
	tests.add("Should preserve editor focus on title click"s, should_keep_editor_focus_when_clicking_title);
	tests.add("Should swallow menu keys before typing controls"s, should_swallow_menu_keys_before_typing_control);
	if (platform::alt_activates_menu_bar)
		tests.add("Should preserve popup horizontal navigation"s, should_move_titles_and_preserve_popup_horizontal_keys);
	tests.add("Should honour explicit command menu role"s, should_honour_explicit_command_menu_role);
}
