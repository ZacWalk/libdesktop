// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn form dialog that stands in where the system has none: what platform::show_modal_dialog is given -
// a title, a message, previews and fields of text, check boxes, choices, search lists and actions - shown over a frame,
// and answered with each field's value. Internal to ui: platform's dialog reaches it through the hook create_app_frame
// installs.

#pragma once

#include "dialog.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/dialogs.h"
#include "libdesktop/ui/views/view_theme.h"

namespace ui
{
	class modal_options;

	// The dialog: its title, by which it is moved; the message, which scrolls where the dialog is too short for it; the
	// previews; each field - a label beside its control, as a form has it, or a check box or an action's button - and
	// under them why the values were refused; and Cancel beside the default button. Every control is in the tree its
	// host offers, so the keyboard, an agent and a test reach each.
	class modal_dialog final : public dialog_host, public std::enable_shared_from_this<modal_dialog>
	{
	public:
		explicit modal_dialog(platform::modal_definition definition);
		~modal_dialog() override;

		modal_dialog(const modal_dialog&) = delete;
		modal_dialog& operator=(const modal_dialog&) = delete;

		// Each field's value by id as the dialog shows it now: a text's, a check box's, and the value of the choice a
		// choice or a search list has chosen. An action has none, nor has a list with nothing chosen.
		[[nodiscard]] std::map<uint32_t, platform::modal_value> values() const;
		// What the dialog closed with, where the user accepted it.
		[[nodiscard]] const std::optional<std::map<uint32_t, platform::modal_value>>& result() const { return _result; }
		// Why accepting was last refused - the validator's message, which the dialog shows - or empty.
		[[nodiscard]] const std::string& problem() const { return _problem; }
		// What the default button does: the dialog closes with the values once the validator has no message for them,
		// and otherwise stays open and says why.
		void accept();

		// For whoever works the dialog from outside it - an agent, a test: the control a field is worked with - its edit,
		// check box, choice, search box or button - or null for an id no field has; and the labels of the choices a
		// search list shows now.
		[[nodiscard]] control_ptr field_control(uint32_t id) const;
		[[nodiscard]] std::vector<std::string> shown_choices(uint32_t id) const;

		// dialog_host
		void attach(const dialog_frame_ptr& frame) override;
		void focus_initial() override;
		[[nodiscard]] bool accepted() const override { return _result.has_value(); }
		[[nodiscard]] int fitted_height(int width) const override;
		[[nodiscard]] std::string message_text() const override { return _definition.message; }

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		void on_window_destroy() override;
		bool key_down(char32_t key, platform::key_state keys) override;
		// A search list's choice shows as active while its box, which moves it, has the keyboard.
		void focus_changed(bool has_focus, const control_ptr& child) override;
		bool is_caption_area(core::pointi loc) const override;
		void visit_elements(const std::function<void(const element_ptr&, core::pointi)>& visit) override;

	private:
		// The controls a field is worked with, by its kind; and a search list's choices it shows, by their index among
		// the field's, and the one chosen, or -1.
		struct field_view
		{
			edit_ptr edit;
			button_ptr button;
			dropdown_list_ptr choice;
			std::shared_ptr<modal_options> options;
			std::vector<size_t> shown;
			int chosen = -1;
		};

		void build();
		element_ptr make_field(size_t index);
		void filter(size_t index, std::string_view text);
		void choose(size_t index, int row);
		void show_rows(size_t index);
		bool search_key(size_t index, char32_t key, platform::key_state keys);
		void typed_over_rows(size_t index, std::string_view text);
		void run_action(size_t index);
		void show_values(const std::map<uint32_t, platform::modal_value>& given);
		void show_problem(std::string message);
		void refit();

		platform::modal_definition _definition;
		view_theme _theme;
		dialog_frame_ptr _frame;
		elements_ptr _root;
		std::shared_ptr<text_element> _heading;
		std::shared_ptr<dialog_message> _message;
		std::shared_ptr<text_element> _problem_text;
		std::vector<field_view> _fields;
		button_ptr _cancel;
		button_ptr _accept;
		core::sizei _extent;
		std::string _problem;
		std::optional<std::map<uint32_t, platform::modal_value>> _result;
	};

	// Shows the form over `parent`, which it blocks until the dialog closes: each field's value by id where the user
	// accepted, and nullopt where they cancelled or there was no dialog to show. Declared in ui/dialogs.h.

	// Installs it as platform's form dialog. parent_of names the frame the dialog is shown over, given the window the call
	// named - null where it named none - and null where there is none; the dialog answers nullopt then.
	void install_modal_dialog(std::function<frame_ptr(platform::window* owner)> parent_of);
}
