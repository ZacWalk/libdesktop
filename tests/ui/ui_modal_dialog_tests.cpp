// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn form dialog, with no window: a field of each kind made and worked as a user works it - typed in,
// checked, chosen, searched and pressed - through the input a frame gives its controls, in a frame that stands in for a
// window; what accepting answers, and what a validator's message does; previews and a message too long to show whole;
// and the dialog shown over a frame and as platform's own.

#include "libdesktop/ui.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/test_support.h"
#include "libdesktop/ui/views/list_view.h"
#include "dialog_frame.h"
#include "modal_dialog.h"
#include "test.h"

using namespace std::literals;

namespace
{
	constexpr uint32_t name_id = 1;
	constexpr uint32_t open_id = 2;
	constexpr uint32_t format_id = 3;
	constexpr uint32_t app_id = 4;
	constexpr uint32_t browse_id = 5;

	const std::vector<std::pair<std::string, int64_t>> formats = {{"JPEG", 10}, {"PNG", 20}, {"WebP & more", 30}};
	const std::vector<std::pair<std::string, int64_t>> apps = {{"Image Viewer", 100},
	                                                           {"Paint", 101},
	                                                           {"Photo Editor", 102},
	                                                           {"Text Editor", 103},
	                                                           {"Paint Shop", 104}};

	platform::modal_field field_of(const uint32_t id, std::string label, platform::modal_field_spec spec)
	{
		return {.id = id, .label = std::move(label), .spec = std::move(spec)};
	}

	// A form with a field of every kind: a name, a check box, a choice of format, a search list of applications and an
	// action that counts how often it ran.
	platform::modal_definition every_kind(int& browsed, const bool enabled = true)
	{
		platform::modal_definition definition;
		definition.title = "Save Copy";
		definition.message = "Where the copy goes & what it is called.";
		definition.fields.push_back(field_of(name_id, "&Name:", platform::modal_text_field{.value = "photo"s}));
		definition.fields.push_back(
			field_of(open_id, "&Open it afterwards", platform::modal_check_field{.value = true}));
		definition.fields.push_back(
			field_of(format_id, "&Format:", platform::modal_choice_field{.value = 20, .choices = formats}));
		definition.fields.push_back(
			field_of(app_id, "Open &with:", platform::modal_search_list_field{.value = 100, .choices = apps}));
		definition.fields.push_back(
			field_of(browse_id, "&Browse...", platform::modal_action_field{.action = [&browsed] { ++browsed; }}));
		for (auto& field : definition.fields) field.enabled = enabled;
		return definition;
	}

	platform::key_state with_alt()
	{
		platform::key_state keys;
		keys.alt = true;
		return keys;
	}

	platform::key_state with_shift()
	{
		platform::key_state keys;
		keys.shift = true;
		return keys;
	}

	platform::key_state with_control()
	{
		return platform::key_state::primary_only();
	}

	// The dialog and its frame, placed and with the keyboard where it starts, as showing it leaves it.
	struct shown_dialog
	{
		std::unique_ptr<ui::modal_dialog> dialog;
		// The dialog's window, which the dialog owns.
		test_dialog* frame = nullptr;

		explicit shown_dialog(platform::modal_definition definition, const core::sizei extent = {520, 600},
		                      render::measure_context* measurer = nullptr)
		{
			dialog = std::make_unique<ui::modal_dialog>(std::move(definition));
			auto window = std::make_unique<test_dialog>(*dialog);
			frame = window.get();
			frame->extent = extent;
			if (measurer) frame->measurer = measurer;
			dialog->attach(std::move(window));
			frame->position({});
			dialog->focus_initial();
		}

		~shown_dialog() { frame->controls.input->detach(); }

		shown_dialog(const shown_dialog&) = delete;
		shown_dialog& operator=(const shown_dialog&) = delete;

		[[nodiscard]] ui::control* field(const uint32_t id) const { return dialog->field_control(id); }
		void click(const ui::control* const c) const { frame->click(c->frame_bounds().center()); }
		[[nodiscard]] ui::control* focused() const { return frame->controls.input->focused(); }
		[[nodiscard]] ui::list_view* rows() const { return controls_of<ui::list_view>(dialog).at(0); }

		// Every piece of text the dialog shows: its text elements', and what its controls draw.
		[[nodiscard]] std::string drawn() const
		{
			std::string result;
			dialog->visit_elements([&result](ui::element& root, const core::pointi offset)
			{
				ui::walk_tree(root, offset, false, [&result](ui::element& e, core::pointi, bool, bool)
				{
					if (const auto* const text = dynamic_cast<const ui::text_element*>(&e))
						result += text->text() + "|";
				});
			});

			ui::test::fake_draw_context dc;
			dialog->on_window_paint(dc);
			for (const auto& text : dc.texts) result += text.text + "|";
			return result;
		}

		[[nodiscard]] bool says(const std::string_view text) const { return drawn().contains(text); }
	};

	template <class T> const T* value_of(const std::map<uint32_t, platform::modal_value>& values, const uint32_t id)
	{
		const auto found = values.find(id);
		return found == values.end() ? nullptr : std::get_if<T>(&found->second);
	}

	// What a choice or a search list answers, as a number the assertions compare; -1 for none.
	int chosen_value(const std::map<uint32_t, platform::modal_value>& values, const uint32_t id)
	{
		const auto* const value = value_of<int64_t>(values, id);
		return value ? static_cast<int>(*value) : -1;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// The form
	///////////////////////////////////////////////////////////////////////////////////////////////

	void should_lay_a_field_of_every_kind_out_as_a_form()
	{
		auto browsed = 0;
		const shown_dialog shown(every_kind(browsed));
		const auto& dialog = shown.dialog;

		assert_equal_strict("Save Copy", shown.frame->title(), "the window is titled");
		assert_equal(true, shown.says("Save Copy"), "and the title is drawn, as the dialog has no caption");
		assert_equal(true, shown.says("Where the copy goes & what it is called."), "the message is said as it is");
		assert_equal(true, shown.says("Name:") && shown.says("Format:") && shown.says("Open with:"),
		             "the fields are labelled");
		assert_equal(false, shown.says("&Name:"), "with no mnemonic marker shown");

		assert_equal(2, static_cast<int>(controls_of<ui::edit>(dialog).size()), "a text and a search list's box");
		assert_equal(1, static_cast<int>(controls_of<ui::list_view>(dialog).size()), "the search list's rows");
		assert_equal(true, button_called(dialog, "&Open it afterwards") != nullptr, "a check box is a button");
		assert_equal(true, button_called(dialog, "&Browse...") != nullptr, "and so is an action");
		assert_equal(true, button_called(dialog, "OK") && button_called(dialog, "Cancel"), "the answers are there");
		assert_equal(true, shown.says("PNG"), "the choice shows the format it holds");
		assert_equal(true, shown.says("Image Viewer") && shown.says("Paint Shop"), "and the list every application");
		for (const auto& c : controls_of<ui::control>(dialog))
			assert_equal(false, c->frame_bounds().is_empty(), "every control has the room to be seen and used");

		assert_equal(true, shown.field(name_id)->has_focus(), "the keyboard starts in the first field");
		const auto values = dialog->values();
		assert_equal_strict("photo", *value_of<std::string>(values, name_id), "each holds the value it was given");
		assert_equal(true, *value_of<bool>(values, open_id), "the check box is checked");
		assert_equal(20, chosen_value(values, format_id), "the choice is the one whose value it held");
		assert_equal(100, chosen_value(values, app_id), "and so is the search list's");
		assert_equal(true, !values.contains(browse_id), "an action has no value");

		// A dialog whose cancel has no name has no button for it.
		platform::modal_definition closing;
		closing.title = "About";
		closing.accept = "Close";
		closing.cancel.clear();
		const shown_dialog about(std::move(closing));
		assert_equal(true, button_called(about.dialog, "Close") != nullptr, "the dialog closes");
		assert_equal(1, static_cast<int>(controls_of<ui::button>(about.dialog).size()), "with its one button");
		assert_equal(true, about.focused() == button_called(about.dialog, "Close"),
		             "which has the keyboard where there is no field");
	}

	void should_answer_each_field_s_value_by_id_when_accepted()
	{
		auto browsed = 0;
		const shown_dialog shown(every_kind(browsed));
		auto& frame = *shown.frame;

		// The name's text is selected, so typing replaces it.
		frame.type("holiday");
		frame.key(platform::key::tab);
		frame.key(platform::key::space);
		frame.key(platform::key::tab);
		frame.key(platform::key::down);
		frame.key(platform::key::tab);
		frame.type("editor");
		assert_equal(true, shown.field(app_id)->has_focus(), "each field was reached by Tab");

		frame.key(platform::key::enter);
		assert_equal(true, frame.closed && !frame.canceled, "Enter accepts");
		const auto& result = shown.dialog->result();
		assert_equal(true, result.has_value() && shown.dialog->accepted(), "with an answer");
		if (!result) return;
		assert_equal_strict("holiday", *value_of<std::string>(*result, name_id), "the text typed");
		assert_equal(false, *value_of<bool>(*result, open_id), "the check box as Space left it");
		assert_equal(30, chosen_value(*result, format_id), "the choice Down moved to");
		assert_equal(102, chosen_value(*result, app_id), "the first application the search left");
		assert_equal(4, static_cast<int>(result->size()), "and nothing for the action");
		assert_equal(0, browsed, "whose callback never ran");
	}

	void should_keep_the_dialog_open_with_the_validator_s_message()
	{
		auto browsed = 0;
		auto definition = every_kind(browsed);
		std::vector<std::string> validated;
		definition.validate =
			[&validated](const std::map<uint32_t, platform::modal_value>& values) -> std::optional<std::string>
		{
			const auto* const name = value_of<std::string>(values, name_id);
			validated.push_back(name ? *name : "none");
			if (name && !name->empty()) return std::nullopt;
			return "Type a name for the copy."s;
		};
		const shown_dialog shown(std::move(definition));
		auto& frame = *shown.frame;
		const auto before = shown.dialog->fitted_height(frame.extent.cx);

		frame.key(platform::key::backspace);
		frame.key(platform::key::enter);
		assert_equal(false, frame.closed, "a value the validator refuses keeps the dialog open");
		assert_equal(1, static_cast<int>(validated.size()), "it was asked");
		assert_equal_strict("", validated.front(), "about the values the dialog holds");
		assert_equal_strict("Type a name for the copy.", shown.dialog->problem(), "and its message is the problem");
		assert_equal(true, shown.says("Type a name for the copy."), "which the dialog shows");
		const auto grown = shown.dialog->fitted_height(frame.extent.cx);
		assert_equal(true, grown > before, "growing to hold it");
		assert_equal(true, frame.placements == 2 && frame.placed.height() == grown, "and placed again, as tall");
		assert_equal(true, !shown.dialog->result(), "with no answer yet");

		frame.type("copy");
		frame.key(platform::key::enter);
		assert_equal(true, frame.closed && !frame.canceled, "a value it takes closes the dialog");
		assert_equal_strict("copy", *value_of<std::string>(*shown.dialog->result(), name_id), "with the values");
		assert_equal(2, static_cast<int>(validated.size()), "once the validator has said so");
	}

	void should_cancel_by_escape_and_the_cancel_button()
	{
		auto browsed = 0;
		{
			const shown_dialog shown(every_kind(browsed));
			shown.frame->key(platform::key::escape);
			assert_equal(true, shown.frame->closed && shown.frame->canceled, "Escape cancels from a text");
			assert_equal(true, !shown.dialog->result() && !shown.dialog->accepted(), "with no answer");
		}
		{
			const shown_dialog shown(every_kind(browsed));
			shown.rows()->focus();
			shown.frame->key(platform::key::escape);
			assert_equal(true, shown.frame->closed && shown.frame->canceled, "and from a search list's rows");
		}
		{
			const shown_dialog shown(every_kind(browsed));
			shown.click(button_called(shown.dialog, "Cancel"));
			assert_equal(true, shown.frame->closed && shown.frame->canceled, "the Cancel button cancels");
			assert_equal(true, !shown.dialog->result(), "with no answer");
		}
	}

	void should_run_an_action_s_callback_and_stay_open()
	{
		auto browsed = 0;
		const shown_dialog shown(every_kind(browsed));
		auto& frame = *shown.frame;

		shown.click(shown.field(browse_id));
		assert_equal(1, browsed, "a click on an action runs its callback");
		assert_equal(false, frame.closed, "and the dialog stays open");

		// An action's button with the keyboard is pressed by Enter, as a dialog's focused push button is.
		shown.field(browse_id)->focus();
		frame.key(platform::key::enter);
		assert_equal(2, browsed, "Enter on it runs it again");
		frame.key(platform::key::b, with_alt());
		assert_equal(3, browsed, "and so does the key its label marks");
		assert_equal(false, frame.closed, "still open");
	}

	void should_select_part_of_a_text_and_let_an_action_fill_the_form_in()
	{
		auto browsed = 0;
		auto definition = every_kind(browsed);
		auto& name_spec = std::get<platform::modal_text_field>(definition.fields[0].spec);
		name_spec.value = "photo.jpg"s;
		name_spec.selection = std::pair<size_t, size_t>{0, 5};
		std::vector<std::string> seen;
		std::get<platform::modal_action_field>(definition.fields[4].spec).fill =
			[&seen](std::map<uint32_t, platform::modal_value>& values)
		{
			const auto* const name = value_of<std::string>(values, name_id);
			seen.push_back(name ? *name : "none");
			values[name_id] = "C:/Chosen/folder"s;
			values[open_id] = false;
			values[format_id] = int64_t{30};
		};
		const shown_dialog shown(std::move(definition));
		auto& frame = *shown.frame;

		frame.type("holiday");
		assert_equal_strict("holiday.jpg", *value_of<std::string>(shown.dialog->values(), name_id),
		                    "typing replaces only the part of the text the form selected");

		shown.click(shown.field(browse_id));
		assert_equal(1, browsed, "the action's own callback runs");
		assert_equal(1, static_cast<int>(seen.size()), "and then the one that fills the form in");
		assert_equal_strict("holiday.jpg", seen.front(), "given the values as they stood");
		const auto values = shown.dialog->values();
		assert_equal_strict("C:/Chosen/folder", *value_of<std::string>(values, name_id), "the text it filled shows");
		assert_equal(false, *value_of<bool>(values, open_id), "as does the check box it cleared");
		assert_equal(30, chosen_value(values, format_id), "and the choice it made");
		assert_equal(true, shown.says("WebP & more"), "which the choice draws");
		assert_equal(false, frame.closed, "and the dialog stays open");
	}

	void should_narrow_a_search_list_as_its_box_is_typed_in()
	{
		auto browsed = 0;
		const shown_dialog shown(every_kind(browsed));
		auto& frame = *shown.frame;
		const auto& dialog = shown.dialog;
		const auto chosen = [&dialog]
		{
			return chosen_value(dialog->values(), app_id);
		};

		shown.field(app_id)->focus();
		frame.type("pAINT");
		assert_equal(2, static_cast<int>(dialog->shown_choices(app_id).size()), "typing narrows the list, in any case");
		assert_equal_strict("Paint", dialog->shown_choices(app_id).front(), "to the labels that hold it");
		assert_equal(101, chosen(), "and chooses the first");

		frame.key(platform::key::down);
		assert_equal(104, chosen(), "Down in the box moves the choice down the rows");
		frame.key(platform::key::down);
		assert_equal(104, chosen(), "and stops at the last");
		frame.key(platform::key::up);
		assert_equal(101, chosen(), "Up moves it back");

		frame.type(" shop");
		assert_equal(1, static_cast<int>(dialog->shown_choices(app_id).size()), "a row holds every word typed");
		frame.type("x");
		assert_equal(true, dialog->shown_choices(app_id).empty(), "or is not shown");
		assert_equal(true, !dialog->values().contains(app_id), "and with nothing shown, nothing is chosen");

		frame.key(platform::key::a, with_control());
		frame.key(platform::key::backspace);
		assert_equal(5, static_cast<int>(dialog->shown_choices(app_id).size()), "an empty box shows every row");
		assert_equal(100, chosen(), "and chooses the first");

		// What is typed over the rows is for the box.
		shown.rows()->focus();
		frame.key(platform::key::end);
		assert_equal(104, chosen(), "End in the rows chooses the last");
		frame.type("photo");
		assert_equal(true, shown.field(app_id)->has_focus(), "typing over the rows goes to the box");
		assert_equal(1, static_cast<int>(dialog->shown_choices(app_id).size()), "which narrows them");

		// A double-click on a row accepts it.
		frame.key(platform::key::a, with_control());
		frame.key(platform::key::backspace);
		const auto rows = shown.rows();
		const auto row = rows->frame_bounds().top_left() + core::pointi{8, 8};
		frame.double_click(row);
		assert_equal(true, frame.closed && !frame.canceled, "a double-click on a row accepts");
		assert_equal(100, chosen_value(*dialog->result(), app_id), "with the row under it");
	}

	void should_choose_from_a_choice_by_its_keys_and_its_menu()
	{
		auto browsed = 0;
		const shown_dialog shown(every_kind(browsed));
		auto& frame = *shown.frame;
		const auto& dialog = shown.dialog;
		const auto chosen = [&dialog]
		{
			return chosen_value(dialog->values(), format_id);
		};
		const auto choice = shown.field(format_id);

		choice->focus();
		frame.key(platform::key::up);
		assert_equal(10, chosen(), "Up chooses the one before");
		frame.key(platform::key::up);
		assert_equal(10, chosen(), "and stops at the first");
		frame.key(platform::key::end);
		assert_equal(30, chosen(), "End chooses the last");
		frame.key(platform::key::home);
		assert_equal(10, chosen(), "and Home the first");
		assert_equal(true, frame.menus.empty(), "without a menu");

		shown.click(choice);
		assert_equal(1, static_cast<int>(frame.menus.size()), "a click drops the choices down in a menu");
		const auto& menu = frame.menus.front();
		assert_equal(3, static_cast<int>(menu.size()), "every one of them");
		assert_equal_strict("WebP && more", menu[2]->text, "named as given, with an & made plain");
		assert_equal(true, menu[0]->checked && !menu[1]->checked, "the one chosen checked");
		menu[1]->invoke();
		assert_equal(20, chosen(), "and the one picked from it is chosen");
		assert_equal(true, shown.says("PNG"), "and shown");

		frame.key(platform::key::space);
		frame.key(platform::key::f4);
		frame.key(platform::key::down, with_alt());
		assert_equal(4, static_cast<int>(frame.menus.size()), "Space, F4 and Alt+Down drop it down too");

		frame.key(platform::key::enter);
		assert_equal(true, frame.closed && !frame.canceled, "and Enter is the dialog's, which accepts");
	}

	void should_leave_disabled_fields_as_they_were()
	{
		auto browsed = 0;
		const shown_dialog shown(every_kind(browsed, false));
		auto& frame = *shown.frame;
		const auto& dialog = shown.dialog;

		assert_equal(true, shown.focused() == button_called(dialog, "OK"),
		             "the keyboard starts on the default button where no field takes it");
		frame.key(platform::key::tab);
		assert_equal(true, shown.focused() == button_called(dialog, "Cancel"), "Tab passes the fields over");

		shown.click(shown.field(open_id));
		shown.click(shown.field(browse_id));
		shown.click(shown.field(format_id));
		shown.click(shown.field(name_id));
		frame.type("typed");
		assert_equal(0, browsed, "a disabled action does not run");
		assert_equal(true, frame.menus.empty(), "a disabled choice does not drop down");

		const auto values = dialog->values();
		assert_equal_strict("photo", *value_of<std::string>(values, name_id), "nor is a disabled text typed in");
		assert_equal(true, *value_of<bool>(values, open_id), "or a disabled check box changed");
		assert_equal(20, chosen_value(values, format_id), "or a disabled choice");
		assert_equal(100, chosen_value(values, app_id), "or a disabled search list");

		shown.click(button_called(dialog, "OK"));
		assert_equal(true, frame.closed && !frame.canceled, "OK accepts");
		assert_equal(4, static_cast<int>(dialog->result()->size()), "with the values the fields were given");
	}

	void should_move_through_the_fields_by_tab()
	{
		auto browsed = 0;
		const shown_dialog shown(every_kind(browsed));
		auto& frame = *shown.frame;
		const auto& dialog = shown.dialog;
		const std::vector<ui::control*> order = {shown.field(name_id),
		                                         shown.field(open_id),
		                                         shown.field(format_id),
		                                         shown.field(app_id),
		                                         shown.rows(),
		                                         shown.field(browse_id),
		                                         button_called(dialog, "Cancel"),
		                                         button_called(dialog, "OK")};

		for (size_t i = 1; i <= order.size(); ++i)
		{
			frame.key(platform::key::tab);
			assert_equal(true, shown.focused() == order[i % order.size()], "Tab goes to the next, and round");
		}

		for (size_t i = order.size(); i > 0; --i)
		{
			frame.key(platform::key::tab, with_shift());
			assert_equal(true, shown.focused() == order[i - 1], "Shift+Tab goes back");
		}
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// Previews and a long message
	///////////////////////////////////////////////////////////////////////////////////////////////

	platform::modal_preview preview_of(const int width, const int height, const uint32_t pixel)
	{
		return {width, height, std::vector<uint32_t>(static_cast<size_t>(width) * static_cast<size_t>(height), pixel)};
	}

	void should_show_each_preview_as_large_as_it_is_and_no_larger_than_fits()
	{
		platform::modal_definition definition;
		definition.title = "Previews";
		definition.previews.push_back(preview_of(40, 20, 0x00112233));
		definition.previews.push_back(preview_of(1000, 300, 0x80445566));
		definition.previews.push_back({8, 8, std::vector<uint32_t>(10, 0)});
		definition.previews.push_back({0, 8, {}});
		const shown_dialog shown(std::move(definition));

		ui::test::recording_draw_context dc;
		shown.dialog->on_window_paint(dc);
		assert_equal(2, static_cast<int>(dc.textures.size()), "each preview with the pixels it needs is shown");
		if (dc.textures.size() != 2) return;

		const auto& small = dc.textures[0];
		assert_equal(true, small.bounds.extent() == core::sizei(40, 20), "one that fits as large as it is");
		assert_equal(true, small.texture && small.texture->surface, "from its pixels");
		if (small.texture && small.texture->surface)
		{
			const auto* const pixels = reinterpret_cast<const uint32_t*>(small.texture->surface->pixels_line(0));
			assert_equal(true, pixels[0] == 0xff112233u, "opaque, in the colour it was given");
		}

		const auto& large = dc.textures[1];
		assert_equal(true, large.bounds.extent() == core::sizei(320, 96), "one that does not, made smaller to fit");
		assert_equal(true, large.bounds.top > small.bounds.bottom, "under the one before it");
	}

	void should_scroll_a_message_too_long_for_the_dialog()
	{
		std::string message;
		for (auto i = 0; i < 60; ++i) message += std::format("Line {} of what happened.\n", i);
		platform::modal_definition definition;
		definition.title = "Results";
		definition.message = message;
		definition.fields.push_back(field_of(open_id, "Keep", platform::modal_check_field{}));
		paragraph_measure_context paragraphs;
		const shown_dialog shown(std::move(definition), {520, 300}, &paragraphs);
		auto& frame = *shown.frame;

		const auto views = controls_of<ui::view_base>(shown.dialog);
		assert_equal(1, static_cast<int>(views.size()), "the message scrolls as a view does");
		if (views.empty()) return;
		const auto& view = views.front();
		assert_equal(true, view->view_extent().cy < view->content_extent().cy, "cut short where the dialog is");
		const auto ok = button_called(shown.dialog, "OK");
		assert_equal(true, ok->frame_bounds().bottom <= frame.extent.cy && !ok->frame_bounds().is_empty(),
		             "rather than the buttons under it");

		shown.field(open_id)->focus();
		frame.key(platform::key::page_down);
		assert_equal(true, view->scroll_offset().y > 0, "Page Down scrolls it");
		frame.key(platform::key::page_up);
		assert_equal(0, view->scroll_offset().y, "and Page Up back");
		frame.controls.input->wheel({.loc = view->frame_bounds().center(), .delta = -120});
		assert_equal(true, view->scroll_offset().y > 0, "so does the wheel");
		assert_equal(true, shown.focused() == shown.field(open_id), "the keyboard never goes to it");
	}

	void should_scroll_fields_when_the_dialog_is_too_short()
	{
		platform::modal_definition definition;
		definition.title = "Many fields";
		for (uint32_t i = 1; i <= 12; ++i)
			definition.fields.push_back(field_of(i, std::format("Field {}", i), platform::modal_text_field{}));
		const shown_dialog shown(std::move(definition), {520, 260});
		auto& frame = *shown.frame;

		const auto ok = button_called(shown.dialog, "OK");
		assert_equal(true, ok->frame_bounds().bottom <= frame.extent.cy && !ok->frame_bounds().is_empty(),
		             "OK stays visible when many fields exceed the dialog height");
		const auto last = shown.field(12);
		assert_equal(true, last->hit_bounds().is_empty(), "the last field starts scrolled out of sight");
		last->focus();
		assert_equal(false, last->hit_bounds().is_empty(), "focusing the last field scrolls it into view");
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// Showing it, and installing it
	///////////////////////////////////////////////////////////////////////////////////////////////

	ui::modal_dialog* dialog_of(const test_dialog& frame)
	{
		return dynamic_cast<ui::modal_dialog*>(&frame.host);
	}

	void should_show_the_dialog_over_a_frame_and_give_back_what_was_accepted()
	{
		auto browsed = 0;
		parent_frame parent;

		parent.script = [&parent](test_dialog& frame)
		{
			const auto dialog = dialog_of(frame);
			assert_equal(1, parent.disabled, "the window under the dialog takes no input while it is up");
			assert_equal(true, frame.placed.height() == dialog->fitted_height(frame.placed.width()),
			             "which is as tall as what it holds");
			const auto showing = ui::shown_dialogs();
			assert_equal(1, static_cast<int>(showing.size()), "the dialog is listed as showing");
			if (!showing.empty())
			{
				assert_equal_strict("Save Copy", showing.back().title, "with its title");
				assert_equal_strict("Where the copy goes & what it is called.", showing.back().message,
				                    "and its message");
				assert_equal(true, ui::find_frame(showing.back().frame) == &frame,
				             "and its host, which holds its controls");
			}
			frame.type("x");
			frame.key(platform::key::enter);
		};
		const auto values = ui::show_modal_dialog(parent, every_kind(browsed));
		assert_equal(true, values.has_value(), "an accepted dialog answers");
		if (values) assert_equal_strict("x", *value_of<std::string>(*values, name_id), "with its values");
		assert_equal(true, ui::shown_dialogs().empty(), "a dialog that has closed is not listed");
		assert_equal_strict("Save Copy", parent.dialog->title, "the dialog's window is titled");
		assert_equal(0, parent.disabled, "the window under it is enabled again");
		assert_equal(true, parent.dialog->destroyed, "and the dialog's window is gone");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::escape);
		};
		assert_equal(false, ui::show_modal_dialog(parent, every_kind(browsed)).has_value(), "a cancelled one does not");
		assert_equal(0, parent.disabled, "and leaves the window enabled");

		parent.script = {};
		assert_equal(false, ui::show_modal_dialog(parent, every_kind(browsed)).has_value(),
		             "nor does one closed without an answer");

		parent.refuse = true;
		assert_equal(false, ui::show_modal_dialog(parent, every_kind(browsed)).has_value(),
		             "a dialog that cannot be made answers nothing");
		assert_equal(0, parent.disabled, "and leaves the window enabled");
	}

#ifndef _WIN32
	// Windows' own dialog answers there, so this is not run where the call would put one on screen.
	void should_answer_the_platform_s_dialog_with_the_drawn_one()
	{
		auto browsed = 0;
		parent_frame parent;
		platform::window* named = nullptr;
		ui::install_modal_dialog([&](platform::window* owner) -> ui::frame*
		{
			named = owner;
			return &parent;
		});
		const core::scope_exit remove([] { platform::set_modal_dialog({}); });

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::enter);
		};
		const auto values = platform::show_modal_dialog(nullptr, every_kind(browsed));
		assert_equal(true, values.has_value(), "the platform's dialog is the drawn one");
		assert_equal(true, values && values->size() == 4 && named == nullptr, "over the window the application has");

		int placeholder = 0;
		auto* const owner = reinterpret_cast<platform::window*>(&placeholder);
		assert_equal(true, platform::show_modal_dialog(owner, every_kind(browsed)).has_value(),
		             "and over the window a call names");
		assert_equal(true, named == owner, "which the drawn dialog is told of");

		ui::install_modal_dialog([](platform::window*) -> ui::frame* { return nullptr; });
		assert_equal(false, platform::show_modal_dialog(nullptr, every_kind(browsed)).has_value(),
		             "a dialog with no window to show it over is unavailable");
	}
#endif

	void should_search_select_and_accept_in_search_dialog()
	{
		const std::vector<std::string> catalog = {"C:\\Photos\\Holiday", "C:\\Photos\\Archive", "C:\\Downloads"};
		auto make_def = [&]()
		{
			ui::search_dialog_definition def;
			def.title = "Copy to folder";
			def.message = "2 items will be copied.";
			def.initial_text = "C:\\Photos\\Holiday";
			def.auto_select_first = false;
			def.select_updates_edit = true;
			def.checkbox_label = "&Open destination afterwards";
			def.checkbox_value = false;
			def.accept = "Copy";
			def.search = [&catalog](const ui::search_dialog_query& q,
			                        const std::function<void(ui::search_dialog_results)>& deliver)
			{
				ui::search_dialog_results out;
				for (const auto& folder : catalog)
				{
					if (q.initial || q.text.empty() || core::ifind(folder, q.text) != std::string_view::npos)
					{
						ui::search_dialog_item item;
						item.text = folder;
						item.edit_text = folder;
						item.value = folder;
						out.items.push_back(std::move(item));
					}
				}
				deliver(std::move(out));
			};
			def.validate = [](const std::string_view text, const ui::search_dialog_item*) -> std::optional<std::string>
			{
				return text.empty() ? std::optional<std::string>("Enter a folder.") : std::nullopt;
			};
			return def;
		};

		parent_frame parent;
		parent.script = [](test_dialog& frame)
		{
			// Initial text is selected, so typing replaces it and filters results.
			frame.type("arch");
			frame.key(platform::key::down);
			frame.key(platform::key::enter);
		};
		const auto picked = ui::show_search_dialog(parent, make_def());
		assert_equal(true, picked.has_value(), "search_dialog accepts filtered arrow selection");
		if (picked)
		{
			assert_equal_strict("C:\\Photos\\Archive", picked->text, "arrowing updates edit text to the chosen folder");
			assert_equal(true, picked->selected.has_value() && picked->selected->value == "C:\\Photos\\Archive",
			             "and reports the selected item");
		}

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::escape);
		};
		assert_equal(false, ui::show_search_dialog(parent, make_def()).has_value(), "Escape cancels search_dialog");

		// An async follow-up delivery for the same generation must preserve the row the user already selected.
		std::function<void(ui::search_dialog_results)> pending_deliver;
		auto async_def = make_def();
		async_def.search = [&catalog, &pending_deliver](const ui::search_dialog_query& q,
		                                                std::function<void(ui::search_dialog_results)> deliver)
		{
			ui::search_dialog_results out;
			for (const auto& folder : catalog)
			{
				if (q.initial || q.text.empty() || core::ifind(folder, q.text) != std::string_view::npos)
				{
					ui::search_dialog_item item;
					item.text = folder;
					item.edit_text = folder;
					item.value = folder;
					out.items.push_back(std::move(item));
				}
			}
			deliver(out);
			pending_deliver = std::move(deliver);
		};
		parent.script = [&pending_deliver, &catalog](test_dialog& frame)
		{
			// Move to the second row (Archive), then deliver an updated result set with an extra folder prepended.
			frame.key(platform::key::down);
			frame.key(platform::key::down);
			ui::search_dialog_results enriched;
			ui::search_dialog_item extra;
			extra.text = "C:\\Extra";
			extra.edit_text = "C:\\Extra";
			extra.value = "C:\\Extra";
			enriched.items.push_back(std::move(extra));
			for (const auto& folder : catalog)
			{
				ui::search_dialog_item item;
				item.text = folder;
				item.edit_text = folder;
				item.value = folder;
				enriched.items.push_back(std::move(item));
			}
			if (pending_deliver) pending_deliver(std::move(enriched));
			frame.key(platform::key::enter);
		};
		const auto async_picked = ui::show_search_dialog(parent, std::move(async_def));
		assert_equal(true,
		             async_picked.has_value() && async_picked->selected.has_value() &&
		                 async_picked->selected->value == "C:\\Photos\\Archive",
		             "async result enrichment keeps the user's selected row instead of resetting to row 0");
	}
}

void register_ui_modal_dialog_tests(test_registry& tests)
{
	tests.add("Should lay a field of every kind out as a form"s, should_lay_a_field_of_every_kind_out_as_a_form);
	tests.add("Should answer each field's value by id when accepted"s,
	          should_answer_each_field_s_value_by_id_when_accepted);
	tests.add("Should keep the dialog open with the validator's message"s,
	          should_keep_the_dialog_open_with_the_validator_s_message);
	tests.add("Should cancel by Escape and the Cancel button"s, should_cancel_by_escape_and_the_cancel_button);
	tests.add("Should run an action's callback and stay open"s, should_run_an_action_s_callback_and_stay_open);
	tests.add("Should select part of a text and let an action fill the form in"s,
	          should_select_part_of_a_text_and_let_an_action_fill_the_form_in);
	tests.add("Should narrow a search list as its box is typed in"s,
	          should_narrow_a_search_list_as_its_box_is_typed_in);
	tests.add("Should choose from a choice by its keys and its menu"s,
	          should_choose_from_a_choice_by_its_keys_and_its_menu);
	tests.add("Should leave disabled fields as they were"s, should_leave_disabled_fields_as_they_were);
	tests.add("Should move through the fields by Tab"s, should_move_through_the_fields_by_tab);
	tests.add("Should show each preview as large as it is and no larger than fits"s,
	          should_show_each_preview_as_large_as_it_is_and_no_larger_than_fits);
	tests.add("Should scroll a message too long for the dialog"s, should_scroll_a_message_too_long_for_the_dialog);
	tests.add("Should scroll fields when the dialog is too short"s, should_scroll_fields_when_the_dialog_is_too_short);
	tests.add("Should show the dialog over a frame and give back what was accepted"s,
	          should_show_the_dialog_over_a_frame_and_give_back_what_was_accepted);
#ifndef _WIN32
	tests.add("Should answer the platform's dialog with the drawn one"s,
	          should_answer_the_platform_s_dialog_with_the_drawn_one);
#endif
	tests.add("Should search, select and accept in search_dialog"s, should_search_select_and_accept_in_search_dialog);
}
