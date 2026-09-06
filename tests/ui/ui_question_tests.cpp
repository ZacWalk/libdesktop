// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn question, with no window: a message box's buttons in the system's order for each style, its
// default and what Escape and closing it answer; the keys that move along and press the buttons; the icon each kind
// draws; a choice's heading, buttons and default; a message too long to show whole; the file picker's question before
// it replaces a file; and the question shown over a frame and as platform's own message box and choice.

#include "libdesktop/ui.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/test_support.h"
#include "dialog_frame.h"
#include "file_picker.h"
#include "question.h"
#include "test.h"

using namespace std::literals;

namespace
{
	using result = platform::message_box_result;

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

	ui::question_dialog* question_of(const test_dialog& frame)
	{
		return dynamic_cast<ui::question_dialog*>(&frame.host);
	}

	ui::control* focused(const test_dialog& frame)
	{
		return frame.controls.input->focused();
	}

	ui::button* button_answering(const test_dialog& frame, const result answer)
	{
		const auto dialog = question_of(frame);
		return dialog ? dialog->button_for(static_cast<int>(answer)) : nullptr;
	}

	// Every piece of text the dialog shows: its text elements', and what its controls draw.
	std::string drawn_text(ui::frame_host& dialog)
	{
		std::string text;
		dialog.visit_elements([&text](ui::element& root, const core::pointi offset)
		{
			ui::walk_tree(root, offset, false, [&text](ui::element& e, core::pointi, bool, bool)
			{
				if (const auto* const element = dynamic_cast<const ui::text_element*>(&e))
					text += element->text() + "|";
			});
		});

		ui::test::fake_draw_context dc;
		dialog.on_window_paint(dc);
		for (const auto& t : dc.texts) text += t.text + "|";
		return text;
	}

	// The question and its frame, placed and with the keyboard on its default button, as showing it leaves them.
	struct shown_question
	{
		std::unique_ptr<ui::question_dialog> dialog;
		// The dialog's window, which the dialog owns.
		test_dialog* frame = nullptr;

		explicit shown_question(ui::question asked, const core::sizei extent = {460, 400},
		                        render::measure_context* measurer = nullptr)
		{
			dialog = std::make_unique<ui::question_dialog>(std::move(asked));
			auto window = std::make_unique<test_dialog>(*dialog);
			frame = window.get();
			frame->extent = extent;
			if (measurer) frame->measurer = measurer;
			dialog->attach(std::move(window));
			frame->position({});
			dialog->focus_initial();
		}

		~shown_question() { frame->controls.input->detach(); }

		shown_question(const shown_question&) = delete;
		shown_question& operator=(const shown_question&) = delete;
	};

	ui::question asked_with(const platform::message_box_icon icon)
	{
		ui::question asked;
		asked.title = "Title";
		asked.message = "Message & more";
		asked.icon = icon;
		asked.buttons = {{1, "OK"}};
		asked.default_id = 1;
		asked.cancel_id = 1;
		return asked;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// The message box
	///////////////////////////////////////////////////////////////////////////////////////////////

	void should_offer_each_style_s_buttons_in_the_system_s_order()
	{
		struct style_case
		{
			platform::message_box_buttons buttons;
			std::vector<std::string> labels;
			result first;
			result escape;
		};

		const std::vector<style_case> cases = {
			{platform::message_box_buttons::ok, {"OK"}, result::ok, result::ok},
			{platform::message_box_buttons::ok_cancel, {"OK", "Cancel"}, result::ok, result::cancel},
			{platform::message_box_buttons::yes_no, {"&Yes", "&No"}, result::yes, result::no},
			{platform::message_box_buttons::yes_no_cancel, {"&Yes", "&No", "Cancel"}, result::yes, result::cancel},
			{platform::message_box_buttons::retry_cancel, {"&Retry", "Cancel"}, result::retry, result::cancel},
		};

		for (const auto& c : cases)
		{
			parent_frame parent;
			const platform::message_box_style style{c.buttons, platform::message_box_icon::none};
			std::vector<std::string> labels;
			auto starts_on_first = false;

			parent.script = [&labels, &starts_on_first](test_dialog& frame)
			{
				const auto buttons = controls_of<ui::button>(frame.host);
				for (const auto& b : buttons) labels.push_back(b->text());
				starts_on_first = !buttons.empty() && focused(frame) == buttons.front();
				frame.key(platform::key::enter);
			};
			const auto answer = ui::show_message_box(parent, "Text", "Title", style);
			assert_equal(true, labels == c.labels, "the system's buttons, in its order");
			assert_equal(true, starts_on_first, "the keyboard starts on the first");
			assert_equal(true, answer == c.first, "which Enter presses");

			parent.script = [](test_dialog& frame)
			{
				frame.key(platform::key::escape);
			};
			assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == c.escape,
			             "Escape answers Cancel, or where there is none the last button");

			// As the window's close button or the window manager closes it.
			parent.script = [](test_dialog& frame)
			{
				frame.close(true);
			};
			assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == c.escape,
			             "and so does closing the dialog");
		}
	}

	void should_move_along_the_buttons_and_press_the_one_with_the_keyboard()
	{
		parent_frame parent;
		const platform::message_box_style style{platform::message_box_buttons::yes_no_cancel,
		                                        platform::message_box_icon::question};

		parent.script = [](test_dialog& frame)
		{
			const auto yes = button_answering(frame, result::yes);
			const auto no = button_answering(frame, result::no);
			const auto cancel = button_answering(frame, result::cancel);

			frame.key(platform::key::right);
			assert_equal(true, focused(frame) == no, "Right goes to the next button");
			frame.key(platform::key::down);
			assert_equal(true, focused(frame) == cancel, "and so does Down");
			frame.key(platform::key::right);
			assert_equal(true, focused(frame) == yes, "round from the last to the first");
			frame.key(platform::key::left);
			assert_equal(true, focused(frame) == cancel, "Left goes back, round from the first");
			frame.key(platform::key::up);
			assert_equal(true, focused(frame) == no, "and so does Up");
			frame.key(platform::key::tab);
			assert_equal(true, focused(frame) == cancel, "Tab goes to the next");
			frame.key(platform::key::tab, with_shift());
			assert_equal(true, focused(frame) == no, "and Shift+Tab back");
			assert_equal(false, frame.closed, "none of which answers");
			frame.key(platform::key::enter);
		};
		assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == result::no,
		             "Enter presses the button with the keyboard");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::left);
			frame.key(platform::key::space);
		};
		assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == result::cancel, "and so does Space");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::n);
		};
		assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == result::no,
		             "the key a button's label marks presses it");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::y, with_alt());
		};
		assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == result::yes, "with Alt too");

		parent.script = [](test_dialog& frame)
		{
			const auto cancel = button_answering(frame, result::cancel);
			frame.click(cancel->frame_bounds().center());
		};
		assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == result::cancel,
		             "and a click presses the button clicked");
	}

	void should_draw_the_title_the_message_and_each_kind_of_icon()
	{
		ui::style::install({});

		struct drawn_icon
		{
			bool accent_disc = false;
			bool failed_disc = false;
			bool caution_triangle = false;
			bool curl = false;
			int shapes = 0;
		};

		const auto draw = [](const platform::message_box_icon icon)
		{
			const shown_question shown(asked_with(icon));
			ui::test::fake_draw_context dc;
			shown.dialog->on_window_paint(dc);

			drawn_icon found;
			const auto& colors = ui::style::colors;
			for (const auto& e : dc.ellipses)
			{
				found.accent_disc |= e.filled && e.color.rgb() == colors.dialog_selected_background;
				found.failed_disc |= e.filled && e.color.rgb() == colors.warning_background;
			}
			auto icon_polygons = 0;
			for (const auto& p : dc.polygons)
			{
				found.caution_triangle |= p.points.size() == 3 &&
				                          p.style.fill.primary_color().rgb() == colors.important_background;
				if (p.style.fill.is_solid()) ++icon_polygons;
			}
			found.curl = !dc.polylines.empty();
			found.shapes = static_cast<int>(dc.ellipses.size() + dc.polylines.size() + dc.lines.size()) + icon_polygons;
			return found;
		};

		const auto info = draw(platform::message_box_icon::info);
		assert_equal(true, info.accent_disc && !info.curl, "information is a disc in the accent colour");
		const auto question = draw(platform::message_box_icon::question);
		assert_equal(true, question.accent_disc && question.curl, "a question too, with its mark's curl");
		const auto warning = draw(platform::message_box_icon::warning);
		assert_equal(true, warning.caution_triangle && !warning.accent_disc, "a warning is a triangle");
		const auto error = draw(platform::message_box_icon::error);
		assert_equal(true, error.failed_disc && !error.accent_disc, "an error a disc in the failure colour");
		assert_equal(0, draw(platform::message_box_icon::none).shapes, "and none is no icon");

		const shown_question shown(asked_with(platform::message_box_icon::warning));
		assert_equal_strict("Title", shown.frame->title(), "the window is titled");
		const auto text = drawn_text(*shown.dialog);
		assert_equal(true, text.contains("Title|"), "and the title drawn, as it has no caption");
		assert_equal(true, text.contains("Message & more|"), "the message is said as it is");
		for (const auto& c : controls_of<ui::control>(shown.dialog))
			assert_equal(false, c->frame_bounds().is_empty(), "every control has the room to be seen and used");
	}

	void should_scroll_a_message_too_long_for_the_dialog()
	{
		auto asked = asked_with(platform::message_box_icon::info);
		asked.message.clear();
		for (auto i = 0; i < 60; ++i) asked.message += std::format("Line {} of what went wrong.\n", i);
		paragraph_measure_context paragraphs;
		const shown_question shown(std::move(asked), {460, 300}, &paragraphs);
		auto& frame = *shown.frame;

		const auto views = controls_of<ui::view_base>(shown.dialog);
		assert_equal(1, static_cast<int>(views.size()), "the message scrolls as a view does");
		if (views.empty()) return;
		const auto& view = views.front();
		assert_equal(true, view->view_extent().cy < view->content_extent().cy, "cut short where the dialog is");
		const auto ok = shown.dialog->button_for(1);
		assert_equal(true, ok->frame_bounds().bottom <= frame.extent.cy && !ok->frame_bounds().is_empty(),
		             "rather than the buttons under it");

		frame.key(platform::key::page_down);
		assert_equal(true, view->scroll_offset().y > 0, "Page Down scrolls it");
		frame.key(platform::key::page_up);
		assert_equal(0, view->scroll_offset().y, "and Page Up back");
		assert_equal(true, focused(frame) == ok, "the keyboard stays on the button");
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// The choice
	///////////////////////////////////////////////////////////////////////////////////////////////

	platform::choice_definition undo_choice()
	{
		platform::choice_definition definition;
		definition.title = "Undo file task";
		definition.heading = "Undo the rename?";
		definition.message = "Files changed since are refused.";
		definition.buttons = {{7, "&Undo"}, {9, "Keep"}};
		definition.default_id = 9;
		definition.warning = true;
		return definition;
	}

	void should_offer_a_choice_s_buttons_with_its_heading_and_default()
	{
		parent_frame parent;
		std::string text;
		std::vector<std::string> labels;
		auto starts_on_default = false;

		parent.script = [&](test_dialog& frame)
		{
			const auto dialog = question_of(frame);
			text = drawn_text(frame.host);
			for (const auto& b : controls_of<ui::button>(frame.host)) labels.push_back(b->text());
			starts_on_default = focused(frame) == dialog->button_for(9);
			frame.key(platform::key::enter);
		};
		assert_equal(9, ui::show_choice(parent, undo_choice()), "Enter presses the default the choice names");
		assert_equal_strict("Undo file task", parent.dialog->title, "the window has the title");
		assert_equal(true, text.contains("Undo the rename?|"), "the heading is drawn in its place");
		assert_equal(true, text.contains("Files changed since are refused.|"), "under it the message");
		assert_equal(true, labels == std::vector<std::string>{"&Undo", "Keep"},
		             "the buttons are the choice's, in order");
		assert_equal(true, starts_on_default, "with the keyboard on the default");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::escape);
		};
		assert_equal(0, ui::show_choice(parent, undo_choice()), "Escape answers 0, as a cancelled choice does");

		parent.script = [](test_dialog& frame)
		{
			frame.close(true);
		};
		assert_equal(0, ui::show_choice(parent, undo_choice()), "and so does closing it");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::u);
		};
		assert_equal(7, ui::show_choice(parent, undo_choice()), "a button answers its own id");

		auto unnamed = undo_choice();
		unnamed.default_id = 0;
		unnamed.heading.clear();
		parent.script = [&text](test_dialog& frame)
		{
			text = drawn_text(frame.host);
			frame.key(platform::key::enter);
		};
		assert_equal(7, ui::show_choice(parent, unnamed), "where the default names no button, the first is");
		assert_equal(true, text.contains("Undo file task|"), "and without a heading the title heads it");
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// Showing it, the picker's question, and installing it
	///////////////////////////////////////////////////////////////////////////////////////////////

	void should_show_over_a_frame_and_answer_as_unavailable_without_one()
	{
		parent_frame parent;
		const platform::message_box_style style{platform::message_box_buttons::ok_cancel,
		                                        platform::message_box_icon::error};

		parent.script = [&parent](test_dialog& frame)
		{
			const auto dialog = question_of(frame);
			assert_equal(1, parent.disabled, "the window under the question takes no input while it is up");
			assert_equal(true,
			             frame.placed.height() > 0 &&
			                 frame.placed.height() == dialog->fitted_height(frame.placed.width()),
			             "which is as tall as what it holds");
			frame.key(platform::key::enter);
		};
		assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == result::ok, "it answers");
		assert_equal(0, parent.disabled, "the window under it is enabled again");
		assert_equal(true, parent.dialog->destroyed, "and the question's window is gone");

		parent.refuse = true;
		assert_equal(true, ui::show_message_box(parent, "Text", "Title", style) == result::none,
		             "a message box that cannot be made is unavailable");
		assert_equal(0, ui::show_choice(parent, undo_choice()), "and so is a choice");
		assert_equal(0, parent.disabled, "leaving the window enabled");
		// What stands in for a window that does not exist makes a dialog that never appears, which the user did not agree
		// to.
		assert_equal(true, ui::show_message_box(ui::no_frame(), "Text", "Title", style) == result::cancel,
		             "one shown over no window answers as cancelled");
		assert_equal(0, ui::show_choice(ui::no_frame(), undo_choice()), "and so does a choice");
		assert_equal(false, ui::ask_question(parent, {}).has_value(), "a question with no answers is not asked");
	}

	void should_ask_before_a_file_is_replaced_with_cancel_the_default()
	{
		parent_frame parent;
		std::string text;
		auto starts_on_cancel = false;

		parent.script = [&](test_dialog& frame)
		{
			text = drawn_text(frame.host);
			starts_on_cancel = focused(frame) == button_called(frame.host, "&Cancel");
			frame.key(platform::key::enter);
		};
		assert_equal(false, ui::ask_to_replace(parent, "photo.png"), "Enter keeps the file");
		assert_equal(true, starts_on_cancel, "since the keyboard starts on Cancel");
		assert_equal(true, text.contains("'photo.png' already exists. Do you want to replace it?|"),
		             "the question names the file");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::r);
		};
		assert_equal(true, ui::ask_to_replace(parent, "photo.png"), "the key Replace marks replaces it");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::escape);
		};
		assert_equal(false, ui::ask_to_replace(parent, "photo.png"), "and Escape keeps it");
	}

#ifndef _WIN32
	// Windows' own message boxes answer there, so this is not run where the call would put one on screen.
	void should_answer_the_platform_s_message_box_and_choice_with_the_drawn_ones()
	{
		parent_frame parent;
		int placeholder = 0;
		auto* const owner = reinterpret_cast<platform::window*>(&placeholder);
		platform::window* named = owner;
		ui::install_message_boxes([&](platform::window* called) -> ui::frame*
		{
			named = called;
			return &parent;
		});
		const core::scope_exit remove([] { platform::set_message_boxes({}); });

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::n);
		};
		const auto answer = platform::message_box(nullptr, "Delete it?", "Title",
		                                          {platform::message_box_buttons::yes_no,
		                                           platform::message_box_icon::question});
		assert_equal(true, answer == result::no, "the platform's message box is the drawn one");
		assert_equal(true, named == nullptr, "over the window the application has");

		parent.script = [](test_dialog& frame)
		{
			frame.key(platform::key::enter);
		};
		assert_equal(9, platform::show_choice(owner, undo_choice()), "and so is its choice");
		assert_equal(true, named == owner, "over the window a call names, which the drawn one is told of");

		ui::install_message_boxes([](platform::window*) -> ui::frame* { return nullptr; });
		assert_equal(true, platform::message_box(nullptr, "Text", "Title") == result::none,
		             "a message box with no window to show it over is unavailable");
		assert_equal(0, platform::show_choice(nullptr, undo_choice()), "and so is a choice");
	}
#endif
}

void register_ui_question_tests(test_registry& tests)
{
	tests.add("Should offer each style's buttons in the system's order"s,
	          should_offer_each_style_s_buttons_in_the_system_s_order);
	tests.add("Should move along the buttons and press the one with the keyboard"s,
	          should_move_along_the_buttons_and_press_the_one_with_the_keyboard);
	tests.add("Should draw the title, the message and each kind of icon"s,
	          should_draw_the_title_the_message_and_each_kind_of_icon);
	tests.add("Should scroll a message too long for the question"s, should_scroll_a_message_too_long_for_the_dialog);
	tests.add("Should offer a choice's buttons with its heading and default"s,
	          should_offer_a_choice_s_buttons_with_its_heading_and_default);
	tests.add("Should show over a frame and answer as unavailable without one"s,
	          should_show_over_a_frame_and_answer_as_unavailable_without_one);
	tests.add("Should ask before a file is replaced, with Cancel the default"s,
	          should_ask_before_a_file_is_replaced_with_cancel_the_default);
#ifndef _WIN32
	tests.add("Should answer the platform's message box and choice with the drawn ones"s,
	          should_answer_the_platform_s_message_box_and_choice_with_the_drawn_ones);
#endif
}
