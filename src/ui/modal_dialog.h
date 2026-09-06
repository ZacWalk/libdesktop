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
	class modal_dialog final : public dialog_host_of<modal_dialog>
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
		[[nodiscard]] control* field_control(uint32_t id) const;
		[[nodiscard]] std::vector<std::string> shown_choices(uint32_t id) const;

		// dialog_host
		void attached();
		void focus_initial();
		[[nodiscard]] bool accepted() const { return _result.has_value(); }
		[[nodiscard]] int fitted_height(int width) const;
		[[nodiscard]] std::string message_text() const { return _definition.message; }

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		bool on_event(const frame_event& e) override;
		bool is_caption_area(core::pointi loc) const override;
		void visit_elements(core::function_ref<void(element&, core::pointi)> visit) override;

	private:
		// The controls a field is worked with, by its kind; and a search list's choices it shows, by their index among
		// the field's, and the one chosen, or -1.
		struct field_view
		{
			edit* edit_control = nullptr;
			button* button_control = nullptr;
			dropdown_list* choice = nullptr;
			modal_options* options = nullptr;
			std::vector<size_t> shown;
			int chosen = -1;
		};

		void build();
		element_ptr make_field(size_t index);
		void filter(size_t index, std::string_view text);
		void choose(size_t index, int row);
		void show_rows(size_t index);
		bool search_key(size_t index, platform::key key, platform::key_state keys);
		void typed_over_rows(size_t index, std::string_view text);
		void run_action(size_t index);
		void show_values(const std::map<uint32_t, platform::modal_value>& given);
		void show_problem(std::string message);
		void refit();

		platform::modal_definition _definition;
		view_theme _theme;
		elements_ptr _root;
		text_element* _heading = nullptr;
		dialog_message* _message = nullptr;
		text_element* _problem_text = nullptr;
		std::vector<field_view> _fields;
		button* _cancel = nullptr;
		button* _accept = nullptr;
		core::sizei _extent;
		std::string _problem;
		std::optional<std::map<uint32_t, platform::modal_value>> _result;
	};

	// Shows the form over `parent`, which it blocks until the dialog closes: each field's value by id where the user
	// accepted, and nullopt where they cancelled or there was no dialog to show. Declared in ui/dialogs.h.

	// Installs it as platform's form dialog. parent_of finds the frame the dialog is shown over, given the window the call
	// named - null where it named none - and null where there is none; the dialog answers nullopt then.
	void install_modal_dialog(std::function<ui::frame*(platform::window* owner)> parent_of);
}
