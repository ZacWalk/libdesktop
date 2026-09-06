// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI commands, edit and toolbar styles, and chrome icons.

#pragma once

#include "libdesktop/render.h"
#include "libdesktop/ui/fwd.h"

namespace ui
{
	// The dictionary an edit control checks its words against. The application supplies it, so the
	// control knows nothing of which spell checker that is.
	class spelling_dictionary
	{
	public:
		virtual ~spelling_dictionary() = default;
		virtual void queue_load() = 0;
		virtual bool is_word_valid(std::string_view word) const = 0;
		virtual std::vector<std::string> suggest(std::string_view word) const = 0;
		// done runs once the word is added, or adding it has failed, on whichever thread finished.
		virtual void add_word(std::string_view word, std::function<void()> done) = 0;
	};

	// What completes the word being typed in an edit: where the word starts, as a byte offset into its text, and what
	// may replace it, from there to the caret, in the order offered. Nothing offered drops no list.
	struct word_completions
	{
		size_t start = 0;
		std::vector<std::string> offers{};
	};

	// How an edit behaves. Each member has an initializer, so a designated initializer naming only some leaves GCC's
	// -Wextra quiet.
	struct edit_styles
	{
		bool align_center = false;
		bool number = false;
		bool password = false;
		bool multi_line = false;
		// Words are checked against this while it is set; it outlives the control.
		spelling_dictionary* spelling = nullptr;
		// A multi-line edit takes Return as a line break, rather than leaving it to the dialog.
		bool want_return = false;
		bool file_system_auto_complete = false;
		bool rounded_corners = false;
		bool select_all_on_focus = false;
		render::font_face font = render::font_face::dialog;
		std::function<bool(platform::key k, platform::key_state keys)> capture_key_down{};
		std::vector<std::string> auto_complete_list{};
		std::string cue{};
		// Keys the edit's owner works something of its own with - a list of suggestions it shows - which the edit
		// takes before the application, as it does those of the list it drops down itself: Escape, Tab, Return, Up
		// and Down. Its capture_key_down is then given them.
		std::function<bool(platform::key k, platform::key_state keys)> claims_key{};
		// A key the edit has no use for - an application's shortcut - is offered to the application after the edit,
		// outside a dialog.
		bool forwards_unhandled_keys = false;
		// Completes the word before the caret, in an edit of one line or many: asked as text is typed, given the text
		// and the caret's offset, it answers where the word starts and what may replace it, which the edit drops down
		// under the caret's line as it does auto_complete_list's. The one chosen replaces the word; until one is chosen
		// with the keys, Return is the owner's. Moving the caret any other way closes the list.
		std::function<word_completions(std::string_view text, size_t caret)> complete_word{};
	};

	struct toolbar_styles
	{
		// Buttons that do not fit the width go on to another row.
		bool wrap = false;
		core::sizei button_extent = {0, 0};
	};

	// Which of the window's own buttons a command is: drawn with the chrome's glyph for it or, where the application
	// gave none, as a shape.
	enum class caption_glyph : uint8_t
	{
		none,
		minimize,
		maximize,
		restore,
		close,
	};

	// Something the user can run - from a menu, a toolbar, a key or an agent - and how it shows. An aggregate: name the
	// members it sets, in their order, as ui::command{.id = "file_open", .text = "&Open...", .invoke = open}.
	class command
	{
	public:
		// What names the command wherever its text does not - an agent's command_run, a test, a key binding - in lower
		// case with _ between words, the same in every language: "file_open". Empty for a row that only opens a menu,
		// or one made for a single showing of a menu.
		std::string id{};
		std::string text{};
		std::string toolbar_text{};
		std::string tooltip_text{};
		// Why the command is dimmed right now; empty while it is enabled.
		std::string disabled_reason{};
		// The keys a menu shows for it where they are not its accelerators - "Ctrl+Wheel" - or empty for those
		// (accelerator_text).
		std::string accelerator_text{};
		std::vector<platform::keyboard_accelerator_t> accelerators{};
		// The first of two keys pressed one after the other - Ctrl+K of Ctrl+K Ctrl+O, as VS Code's chords are - whose
		// second is in accelerators: a command with one is reached by no key alone (command_set).
		platform::keyboard_accelerator_t chord{};

		bool visible = true;
		bool enable = true;
		bool checked = false;
		bool checkable = false;
		// Paints the toolbar button with the accent fill so it reads as the one thing asking to be pressed.
		bool highlight = false;
		// The window's own button it is, which a toolbar draws as a shape where its icon is none. A toolbar button for
		// maximize or restore is the frame's maximize caption button, the one Windows 11 offers snap layouts over.
		caption_glyph caption = caption_glyph::none;
		// Standard application-menu role (About, Settings, Quit) hoisted into the macOS Application menu regardless of
		// localized label text. When left none, publish_app_menu_bar infers common English ids/titles.
		platform::app_menu_role role = platform::app_menu_role::none;

		bool text_can_change = false;
		bool icon_can_change = false;

		// Value-initialized, which is icon_index::none: the UI knows the type and the application
		// its values.
		icon_index icon{};
		// Tints the row's text in a menu; 0 for none.
		core::color32 color = 0;

		std::function<void()> invoke{};
		// Brings the command's state up to date - enable, checked, visible, its text and why it is dimmed - just before
		// a menu shows it, a key runs it or an agent reads it; none for a command whose owner keeps it up to date.
		std::function<void(command&)> update{};
		std::function<std::vector<command_ptr>()> menu{};

		// In a menu, the commands shown side by side, each name under its icon, as one row of buttons in
		// place of this one - as cut, copy and paste are along the top of a context menu - each chosen like
		// an item.
		std::vector<command_ptr> buttons{};
		// In a menu, an element shown in place of this command's row - a heading, a preview, more about
		// what the menu acts on - which is shown, not chosen.
		element_ptr content{};
	};

	// The keys a command is pressed with: its accelerator_text, or else its chord and its first accelerator - "ctrl+K
	// ctrl+O" - or every accelerator as platform::format_keyboard_accelerator writes them, as a keyboard reference
	// lists them.
	std::string accelerator_text(const command& c);
	// The keys a menu row and a bubble show: as accelerator_text, but the first accelerator alone, where it has several.
	std::string primary_accelerator_text(const command& c);

	// Whether the command is the window's maximize or restore button: a toolbar's button for it answers as the frame's
	// caption button.
	inline bool is_maximize_caption(const command& c)
	{
		return c.caption == caption_glyph::maximize || c.caption == caption_glyph::restore;
	}

	// Brings a command's state up to date through its update, where it has one.
	inline void update_command(command& c)
	{
		if (c.update) c.update(c);
	}

	enum class command_outcome
	{
		ran,
		not_run,
		failed,
	};

	struct command_result
	{
		command_outcome outcome = command_outcome::not_run;
		std::string diagnostic;
		explicit operator bool() const { return outcome == command_outcome::ran; }
	};

	// Refreshes and invokes an enabled command. An exception is logged and returned as a failure.
	// Whether input was handled is independent of whether the action succeeded.
	command_result run_command(command_ptr c);
	// Told after each command run_command runs, on the UI thread: for an application that brings what it shows up to date
	// once a command has run. One listener; an empty one stops the telling.
	void on_command_run(std::function<void(const command&)> listener);
	// Told just before each command run_command runs is invoked, on the UI thread: for a log line that says what was being
	// run should it never return. One listener; an empty one stops the telling.
	void on_command_start(std::function<void(const command&)> listener);

	// The glyphs the platform's own chrome draws - a menu's check mark, check boxes, radio buttons, the caption
	// buttons, and the parts of an address - from the icon font, whose code points the application's icon_index
	// names. The application defines it; each it leaves none is drawn as a shape or a character instead.
	struct chrome_icon_set
	{
		icon_index check{};
		icon_index checkbox_off{};
		icon_index checkbox_on{};
		icon_index radio_off{};
		icon_index radio_on{};
		icon_index close{};
		icon_index maximize{};
		icon_index minimize{};
		icon_index restore{};
		// Between the parts of an address, pointing on to the next.
		icon_index chevron{};
		// In place of what gave way for want of room.
		icon_index more{};
		// Where typing searches.
		icon_index search{};
	};

	void set_chrome_icons(const chrome_icon_set& icons);
	const chrome_icon_set& chrome_icons();

	// An icon drawn mirrored left to right - an arrow to the screen on the left from a font whose glyph points right.
	// The mark rides on the icon itself, so whatever carries one - a command, a toolbar's button, a menu's row - draws
	// it the way it was given.
	constexpr uint32_t icon_mirrored_flag = 0x40000000u;

	constexpr icon_index mirrored(const icon_index i)
	{
		return static_cast<icon_index>(static_cast<uint32_t>(i) | icon_mirrored_flag);
	}

	constexpr bool is_mirrored(const icon_index i)
	{
		return (static_cast<uint32_t>(i) & icon_mirrored_flag) != 0;
	}

	// The text that draws an icon: its code point in the icon font, as UTF-8, repeated where asked. A mirrored icon's
	// text is its glyph's, drawn the font's way round.
	inline std::string icon_to_utf8(const icon_index i)
	{
		std::string result;
		core::char32_to_utf8(std::back_inserter(result), static_cast<uint32_t>(i) & ~icon_mirrored_flag);
		return result;
	}

	inline std::string icon_to_utf8(const icon_index i, const size_t repeat)
	{
		const auto single = icon_to_utf8(i);
		std::string text;
		text.reserve(single.size() * repeat);
		for (size_t n = 0; n < repeat; ++n) text += single;
		return text;
	}

}
