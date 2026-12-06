// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The portable drawn menu bar control, the command set an application binds its keys through, and two-key
// chords.

#pragma once

#include "libdesktop/ui/controls.h"

#include <optional>

namespace ui
{
	// Creates a row of top-level commands. Each command supplies its title and menu through menu().
	control_ptr make_menu_bar(std::vector<command_ptr> menus);

	// Converts top-level command menus into platform::app_menu_item trees, honouring explicit command::role hints
	// before falling back to English id/title heuristics.
	std::vector<platform::app_menu_item> build_app_menu_items(std::span<const command_ptr> menus);

	// Publishes top-level command menus to the OS global menu bar (macOS NSMenu) with live update/submenu refresh
	// hooks. No-op on platforms where !platform::has_global_menu_bar(). Both ui::shell and custom-frame applications
	// (diffractor, imagewalker, rethinkify) call this so macOS always gets a live native menu bar.
	void publish_app_menu_bar(std::span<const command_ptr> menus);
	void publish_app_menu_bar(const command_ptr& menu);
	void publish_app_menu_bar(const class command_set& commands);

	// A key as an accelerator names it: the key and the modifiers held with it.
	platform::keyboard_accelerator_t pressed_key(platform::key key, platform::key_state keys);
	// Whether an accelerator names a key pressed with these modifiers, the keypad's digits answering for the top row's.
	bool accelerator_matches(const platform::keyboard_accelerator_t& accelerator, platform::key key,
	                         platform::key_state keys);
	// A chord's two keys as a menu shows them: "ctrl+K ctrl+O".
	std::string format_chord(const platform::keyboard_accelerator_t& first,
	                         const platform::keyboard_accelerator_t& second);

	// Two keys pressed one after the other, as VS Code's Ctrl+K Ctrl+O: the first is no command's alone, and waits for
	// the second, which completes the chord or ends it as no command. A modifier pressed on its own, or the first key
	// held down, is neither; Escape ends it quietly, and so does the keyboard going to another window (cancel). The
	// second key held down after a chord completes repeats nothing. A command_set keeps one, and offers it each key
	// before the accelerators.
	class key_chords
	{
	public:
		// What the keys are bound to: whether a key begins a chord, and the command two keys complete - run where it
		// can be - answering whether one is bound, run or not.
		struct bindings
		{
			std::function<bool(const platform::keyboard_accelerator_t& first)> begins;
			std::function<bool(const platform::keyboard_accelerator_t& first,
			                   const platform::keyboard_accelerator_t& second)>
				complete;
		};

		// Told the first key, as text, when it is pressed and the second awaited, for the application to say so -
		// "(ctrl+K) was pressed. Waiting for the second key of the chord..." - and told nothing when the chord is over,
		// however it ended.
		std::function<void(std::string_view first)> waiting;
		// Told both keys, as text, when the second completes no chord: "The key combination (ctrl+K, X) is not a
		// command."
		std::function<void(std::string_view first, std::string_view second)> unknown;

		// Takes the key where it begins a chord or ends the one begun: false for any other, which the application
		// dispatches as it would.
		bool key(platform::key key, platform::key_state keys, const bindings& bound);
		// The keyboard went to another window: the chord begun is over.
		void cancel();
		// The first key of the chord begun, while the second is awaited.
		const std::optional<platform::keyboard_accelerator_t>& pending() const { return _pending; }

	private:
		std::optional<platform::keyboard_accelerator_t> _pending;
		// The second key of the chord just completed, whose repeats while it is held are its own.
		std::optional<platform::keyboard_accelerator_t> _held;
	};

	// The commands an application offers, and the keys that run them. A command added is found by its id and runs by
	// its own accelerators and chord while it is enabled, whether or not a menu or a toolbar shows it; a menu added is
	// searched as it stands when a key arrives - its rows, their submenus and their rows of buttons - so a menu made
	// afresh each time it opens is searched as it is now, and its rows answer while they are shown and enabled. ui::shell
	// keeps one over its menus; an application with commands of its own adds them.
	class command_set
	{
	public:
		// Adds a command, which replaces one added before under the same id.
		void add(command_ptr command);
		void add(const std::vector<command_ptr>& commands);
		// Menus searched as they stand, after the commands added.
		void add_menus(std::vector<command_ptr> menus);

		// The command added under id, or else the first row of the menus with it; null where there is none.
		command_ptr find(std::string_view id) const;
		const std::vector<command_ptr>& added() const { return _added; }
		const std::vector<command_ptr>& menus() const { return _menus; }

		// A key pressed: taken where it begins or completes a chord, or else runs the first command - added, then in the
		// menus - whose accelerator it is, through run_command. Only commands may_run accepts are reached, where it is
		// given. True where the key was taken.
		bool key(platform::key key, platform::key_state keys, core::function_ref<bool(const command&)> may_run = {});
		// The keyboard went to another window: a chord begun is over.
		void cancel() { _chords.cancel(); }
		// The chords' hooks, which say that a chord waits for its second key and that one completed no command.
		key_chords& chords() { return _chords; }

	private:
		std::vector<command_ptr> _added;
		std::vector<command_ptr> _menus;
		key_chords _chords;
	};

	// A title of a menu bar as it shows now - the command whose menu it opens, its text without its mnemonic marker,
	// and where it is in its frame's client pixels - for whoever works the bar from outside it: an agent, a test.
	struct menu_bar_title
	{
		command_ptr menu;
		std::string text;
		core::recti bounds;
	};

	// The titles a menu bar shows, in order; none for a control that is no menu bar.
	std::vector<menu_bar_title> menu_bar_titles(const control& bar);
}
