// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The home folder, and on Linux the file and folder pickers, the form dialog and the message boxes: unavailable
// until a layer above installs them - the message boxes SDL's - then handed what each prompt was given. Windows' own are
// the system's, so none is shown here.

#include "libdesktop/platform.h"
#include "test.h"

using namespace std::literals;

namespace
{
	void should_name_the_home_folder()
	{
		const auto home = platform::known_path(platform::known_folder::home);
		assert_equal(true, !home.is_empty(), "home is named");
		assert_equal(true, platform::is_directory(home), "home is a folder");
	}

#ifndef _WIN32
	// What a hook was last asked, and what it answers.
	struct hook_record
	{
		int calls = 0;
		std::string kind;
		platform::window* owner = nullptr;
		std::string title;
		bool allow_multiple = false;
		std::vector<platform::file_dialog_filter> filters;
		bool answer = true;
	};

	platform::file_pickers recording_pickers(hook_record& record)
	{
		platform::file_pickers pickers;
		pickers.browse_for_folder =
			[&record](platform::window* owner, core::folder_path& path, const std::string_view title)
		{
			++record.calls;
			record.kind = "folder";
			record.owner = owner;
			record.title = std::string(title);
			path = core::folder_path("/tmp/chosen");
			return record.answer;
		};
		pickers.open_paths = [&record](platform::window* owner, std::vector<core::file_path>& paths,
		                               const std::vector<platform::file_dialog_filter>& filters,
		                               const bool allow_multiple, const std::string_view title)
		{
			++record.calls;
			record.kind = "open";
			record.owner = owner;
			record.title = std::string(title);
			record.allow_multiple = allow_multiple;
			record.filters = filters;
			paths = {core::file_path("/tmp/one.png"), core::file_path("/tmp/two.png")};
			return record.answer;
		};
		pickers.save_path = [&record](platform::window* owner, core::file_path& path,
		                              const std::vector<platform::file_dialog_filter>& filters,
		                              const std::string_view title)
		{
			++record.calls;
			record.kind = "save";
			record.owner = owner;
			record.title = std::string(title);
			record.filters = filters;
			path = core::file_path("/tmp/saved.png");
			return record.answer;
		};
		return pickers;
	}

#ifdef __linux__
	void should_answer_pickers_unavailable_until_a_layer_installs_them()
	{
		platform::set_file_pickers({});

		core::folder_path folder("/tmp/start");
		core::file_path file("/tmp/start/a.png");
		std::vector<core::file_path> files = {file};
		const std::vector<platform::file_dialog_filter> filters = {{"Images", "*.png"}};
		auto* const owner = reinterpret_cast<platform::window*>(&folder);

		assert_equal(false, platform::browse_for_folder(folder), "no folder picker");
		assert_equal(false, platform::browse_for_folder(owner, folder, "Title"), "no folder picker over a window");
		assert_equal(false, platform::prompt_for_save_path(file, filters), "no save picker with types");
		assert_equal(false, platform::prompt_for_save_path(owner, file, filters, "Title"),
		             "no save picker with a title");
		assert_equal(false, platform::prompt_for_open_paths(files, filters, true), "no open picker");
		assert_equal(false, platform::prompt_for_open_paths(owner, files, filters, true, "Title"),
		             "no open picker over a window");

		assert_equal_strict("/tmp/start", folder.text().sv(), "the folder is as it was");
		assert_equal_strict("/tmp/start/a.png", file.str(), "the file is as it was");
		assert_equal(1, static_cast<int>(files.size()), "the files are as they were");

		// A hook with only some pickers leaves the others unavailable.
		platform::file_pickers some;
		some.browse_for_folder = [](platform::window*, core::folder_path&, std::string_view)
		{
			return true;
		};
		platform::set_file_pickers(std::move(some));
		assert_equal(true, platform::browse_for_folder(folder), "the picker it has answers");
		assert_equal(false, platform::prompt_for_save_path(file, filters), "the picker it lacks is still unavailable");
		platform::set_file_pickers({});
	}
#endif

	void should_hand_each_prompt_to_the_installed_picker()
	{
		hook_record record;
		platform::set_file_pickers(recording_pickers(record));
		const core::scope_exit remove([] { platform::set_file_pickers({}); });

		core::folder_path folder("/tmp/start");
		assert_equal(true, platform::browse_for_folder(folder), "the folder picker answers");
		assert_equal_strict("/tmp/chosen", folder.text().sv(), "the folder chosen is given back");
		assert_equal_strict("folder", record.kind, "the folder picker was asked");
		assert_equal(true, record.owner == nullptr, "a prompt without an owner names none");

		int placeholder = 0;
		auto* const owner = reinterpret_cast<platform::window*>(&placeholder);
		assert_equal(true, platform::browse_for_folder(owner, folder, "Pick one"), "the folder picker over a window");
		assert_equal(true, record.owner == owner, "the owner is passed on");
		assert_equal_strict("Pick one", record.title, "the title is passed on");

		std::vector<core::file_path> files = {core::file_path("/tmp/start/a.png")};
		const std::vector<platform::file_dialog_filter> filters = {{"Images", "*.png;*.jpg"}, {"All", "*.*"}};
		assert_equal(true, platform::prompt_for_open_paths(owner, files, filters, true, "Open these"),
		             "the open picker answers");
		assert_equal_strict("open", record.kind, "the open picker was asked");
		assert_equal(true, record.allow_multiple, "multiple files are allowed as asked");
		assert_equal_strict("Open these", record.title, "the open title is passed on");
		assert_equal(2, static_cast<int>(record.filters.size()), "the types are passed on");
		assert_equal_strict("*.png;*.jpg", record.filters.front().extensions, "the type's patterns are passed on");
		assert_equal(2, static_cast<int>(files.size()), "every file chosen is given back");
		assert_equal_strict("/tmp/two.png", files.back().str(), "in the order they were chosen");

		core::file_path file("/tmp/start/a.png");
		assert_equal(true, platform::prompt_for_save_path(file, filters), "the save picker answers");
		assert_equal_strict("save", record.kind, "the save picker was asked");
		assert_equal_strict("/tmp/saved.png", file.str(), "the file chosen is given back");
		assert_equal(2, static_cast<int>(record.filters.size()), "the save types are passed on");
		assert_equal(true, record.owner == nullptr, "a save without an owner names none");
		assert_equal(4, record.calls, "each prompt reached the picker once");
	}

	void should_leave_what_a_cancelled_picker_was_given_as_it_was()
	{
		hook_record record;
		record.answer = false;
		platform::set_file_pickers(recording_pickers(record));
		const core::scope_exit remove([] { platform::set_file_pickers({}); });

		// The picker wrote its answer before it was cancelled, which the prompt does not pass on.
		core::folder_path folder("/tmp/start");
		std::vector<core::file_path> files = {core::file_path("/tmp/start/a.png")};
		core::file_path file("/tmp/start/b.png");

		assert_equal(false, platform::browse_for_folder(folder), "a cancelled folder picker");
		assert_equal(false, platform::prompt_for_open_paths(files, {}, false), "a cancelled open picker");
		assert_equal(false, platform::prompt_for_save_path(file, {}), "a cancelled save picker");
		assert_equal(3, record.calls, "each picker was asked");

		assert_equal_strict("/tmp/start", folder.text().sv(), "the folder is as it was");
		assert_equal(1, static_cast<int>(files.size()), "the files are as they were");
		assert_equal_strict("/tmp/start/a.png", files.front().str(), "the file is as it was");
		assert_equal_strict("/tmp/start/b.png", file.str(), "the saved path is as it was");
	}

	// A form with a field, a preview and a validator.
	platform::modal_definition form()
	{
		platform::modal_definition definition;
		definition.title = "Title";
		definition.message = "Message";
		definition.accept = "Go";
		definition.cancel = "Stop";
		platform::modal_field field;
		field.id = 7;
		field.label = "&Choice:";
		field.spec = platform::modal_choice_field{.value = 2, .choices = {{"One", 1}, {"Two", 2}}};
		field.enabled = false;
		definition.fields.push_back(std::move(field));
		definition.previews.push_back({2, 1, {0xff102030, 0xff405060}});
		definition.validate = [](const std::map<uint32_t, platform::modal_value>&) -> std::optional<std::string>
		{
			return "Refused";
		};
		return definition;
	}

	void should_answer_the_form_dialog_unavailable_until_a_layer_installs_one()
	{
		platform::set_modal_dialog({});

		int placeholder = 0;
		auto* const owner = reinterpret_cast<platform::window*>(&placeholder);
		assert_equal(false, platform::show_modal_dialog(nullptr, form()).has_value(), "no form dialog");
		assert_equal(false, platform::show_modal_dialog(owner, form()).has_value(), "nor one over a window");
	}

	void should_hand_the_form_dialog_what_it_was_given()
	{
		auto calls = 0;
		platform::window* named = nullptr;
		platform::modal_definition given;
		platform::set_modal_dialog(
			[&](platform::window* owner,
		        platform::modal_definition definition) -> std::optional<std::map<uint32_t, platform::modal_value>>
		{
			++calls;
			named = owner;
			given = std::move(definition);
			// A dialog showing finishes with the one it began with, whatever is set meanwhile.
			platform::set_modal_dialog({});
			return std::map<uint32_t, platform::modal_value>{{7, int64_t{1}}};
		});
		const core::scope_exit remove([] { platform::set_modal_dialog({}); });

		int placeholder = 0;
		auto* const owner = reinterpret_cast<platform::window*>(&placeholder);
		const auto values = platform::show_modal_dialog(owner, form());
		assert_equal(1, calls, "the form dialog was asked");
		assert_equal(true, named == owner, "over the window the call named");
		assert_equal_strict("Title", given.title, "with the title");
		assert_equal_strict("Message", given.message, "the message");
		assert_equal(true, given.accept == "Go" && given.cancel == "Stop", "the answers' names");
		assert_equal(1, static_cast<int>(given.fields.size()), "the fields");
		if (!given.fields.empty())
		{
			const auto& field = given.fields.front();
			const auto* const choice = std::get_if<platform::modal_choice_field>(&field.spec);
			assert_equal(true, field.id == 7 && choice != nullptr, "each as it was");
			assert_equal_strict("&Choice:", field.label, "with its label");
			assert_equal(true, choice && choice->value == 2 && choice->choices.size() == 2, "value and choices");
			assert_equal(false, field.enabled, "and whether it is enabled");
		}
		assert_equal(true, given.previews.size() == 1 && given.previews.front().bgra_pixels.size() == 2,
		             "the previews");
		assert_equal(true, given.validate && given.validate({}) == "Refused", "and the validator");

		assert_equal(true, values.has_value(), "what the dialog answered is the answer");
		if (values) assert_equal(1, static_cast<int>(std::get<int64_t>(values->at(7))), "value by value");
		assert_equal(false, platform::show_modal_dialog(nullptr, form()).has_value(),
		             "and once it is taken away there is none");
	}

	// Without a hook the message boxes are SDL's, which a test cannot answer, so only the hook's are asked here.
	void should_hand_message_boxes_and_choices_to_the_installed_hook()
	{
		auto calls = 0;
		platform::window* named = nullptr;
		std::string text;
		std::string title;
		platform::message_box_style style;
		platform::choice_definition given;

		platform::message_boxes boxes;
		boxes.message_box = [&](platform::window* owner, const std::string_view t, const std::string_view ti,
		                        const platform::message_box_style s)
		{
			++calls;
			named = owner;
			text = t;
			title = ti;
			style = s;
			return platform::message_box_result::retry;
		};
		boxes.show_choice = [&](platform::window* owner, const platform::choice_definition& definition)
		{
			++calls;
			named = owner;
			given = definition;
			// A prompt showing finishes with the hook it began with, whatever is set meanwhile.
			platform::set_message_boxes({});
			return 42;
		};
		platform::set_message_boxes(std::move(boxes));
		const core::scope_exit remove([] { platform::set_message_boxes({}); });

		int placeholder = 0;
		auto* const owner = reinterpret_cast<platform::window*>(&placeholder);
		const auto answer = platform::message_box(owner, "Text", "Title",
		                                          {platform::message_box_buttons::retry_cancel,
		                                           platform::message_box_icon::error});
		assert_equal(1, calls, "the message box was asked");
		assert_equal(true, named == owner, "over the window the call named");
		assert_equal(true, text == "Text" && title == "Title", "with the text and the title");
		assert_equal(true,
		             style.buttons == platform::message_box_buttons::retry_cancel &&
		                 style.icon == platform::message_box_icon::error,
		             "and the style");
		assert_equal(true, answer == platform::message_box_result::retry, "what it answered is the answer");

		assert_equal(0, platform::show_choice(owner, {}), "a choice with no buttons is not asked");
		assert_equal(1, calls, "of the hook either");

		platform::choice_definition definition;
		definition.title = "Title";
		definition.heading = "Heading";
		definition.message = "Message";
		definition.buttons = {{3, "&Keep"}, {4, "Replace"}};
		definition.default_id = 4;
		definition.warning = true;
		assert_equal(42, platform::show_choice(nullptr, definition), "a choice answers what the hook did");
		assert_equal(true, calls == 2 && named == nullptr, "which was asked with no window named");
		assert_equal(true,
		             given.title == "Title" && given.heading == "Heading" && given.message == "Message" &&
		                 given.buttons == definition.buttons && given.default_id == 4 && given.warning,
		             "and the choice as it was");
	}
#endif
}

void register_platform_picker_tests(test_registry& tests)
{
	tests.add("Should name the home folder"s, should_name_the_home_folder);
#ifdef __linux__
	tests.add("Should answer pickers unavailable until a layer installs them"s,
	          should_answer_pickers_unavailable_until_a_layer_installs_them);
#endif
#ifndef _WIN32
	tests.add("Should hand each prompt to the installed picker"s, should_hand_each_prompt_to_the_installed_picker);
	tests.add("Should leave what a cancelled picker was given as it was"s,
	          should_leave_what_a_cancelled_picker_was_given_as_it_was);
	tests.add("Should answer the form dialog unavailable until a layer installs one"s,
	          should_answer_the_form_dialog_unavailable_until_a_layer_installs_one);
	tests.add("Should hand the form dialog what it was given"s, should_hand_the_form_dialog_what_it_was_given);
	tests.add("Should hand message boxes and choices to the installed hook"s,
	          should_hand_message_boxes_and_choices_to_the_installed_hook);
#endif
}
