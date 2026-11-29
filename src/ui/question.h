// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn question that stands in where the system's message boxes are missing or foreign: a title, an icon,
// a message and a row of buttons, answered with the id of the button pressed - what platform::message_box and
// platform::show_choice show on Linux, and what the file picker asks before it replaces a file. Internal to ui:
// platform's prompts reach it through the hook create_app_frame installs.

#pragma once

#include "dialog.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/dialogs.h"
#include "libdesktop/ui/views/view_theme.h"

namespace ui
{
	// What a question asks, and the answers it offers in the order they show: each button's id and its label, whose &
	// marks its mnemonic.
	struct question
	{
		std::string title;
		// Shown in the title's place, where there is one; the title then names the window alone.
		std::string heading;
		std::string message;
		platform::message_box_icon icon = platform::message_box_icon::none;
		std::vector<std::pair<int, std::string>> buttons;
		// The button the keyboard starts on, which Enter presses: the first where no button has this id.
		int default_id = 0;
		// What Escape and closing the dialog answer.
		int cancel_id = 0;
	};

	// The dialog: the icon beside its heading, by which it is moved; the message, which scrolls where the dialog is too
	// short for it; and the buttons. The keyboard starts on the default button; Enter and Space press the button that
	// has it, the arrows move it along the buttons and Tab through them, a button's marked letter presses it, and Escape
	// answers cancel_id. Every control is in the tree its host offers, so the keyboard, an agent and a test reach each.
	class question_dialog final : public dialog_host, public std::enable_shared_from_this<question_dialog>
	{
	public:
		explicit question_dialog(question asked);
		~question_dialog() override;

		question_dialog(const question_dialog&) = delete;
		question_dialog& operator=(const question_dialog&) = delete;

		// The id of the button pressed, or cancel_id where none was.
		[[nodiscard]] int answer() const { return _answer; }
		// Whether it had a window to show in.
		[[nodiscard]] bool shown() const { return _shown; }
		// For whoever works the dialog from outside it - an agent, a test: the button that answers id, or null.
		[[nodiscard]] button_ptr button_for(int id) const;

		// dialog_host
		void attach(const dialog_frame_ptr& frame) override;
		void focus_initial() override;
		[[nodiscard]] bool accepted() const override { return _answered; }
		[[nodiscard]] int fitted_height(int width) const override;
		[[nodiscard]] std::string message_text() const override { return _question.message; }

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		void on_window_destroy() override;
		bool key_down(char32_t key, platform::key_state keys) override;
		bool is_caption_area(core::pointi loc) const override;
		void visit_elements(const std::function<void(const element_ptr&, core::pointi)>& visit) override;

	private:
		void build();
		void choose(int id);

		question _question;
		view_theme _theme;
		dialog_frame_ptr _frame;
		elements_ptr _root;
		elements_ptr _header;
		std::shared_ptr<dialog_message> _message;
		std::vector<std::pair<int, button_ptr>> _buttons;
		int _answer = 0;
		bool _answered = false;
		bool _shown = false;
	};

	// Asks it over `parent`, which it blocks until the dialog closes: the id of the button pressed, cancel_id where the
	// user pressed Escape or closed the dialog, and nullopt where there was no dialog to show or no button to offer.
	std::optional<int> ask_question(const frame_ptr& parent, question asked);

	// platform's message box and choice, asked over `parent` as the system's ask them: show_message_box and show_choice,
	// declared in ui/dialogs.h.

	// Installs them as platform's message boxes. parent_of names the frame each is shown over, given the window the call
	// named - null where it named none - and null where there is none; the prompt answers as unavailable then.
	void install_message_boxes(std::function<frame_ptr(platform::window* owner)> parent_of);
}
