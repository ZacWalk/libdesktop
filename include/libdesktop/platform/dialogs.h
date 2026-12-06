// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Message boxes, choices, modal dialogs and the file pickers: the system's own, or those a layer above
// supplies where the system's are missing or foreign.

#pragma once

#include "libdesktop/core.h"

namespace platform
{
	class window;

	enum class message_box_buttons
	{
		ok,
		ok_cancel,
		yes_no,
		yes_no_cancel,
		retry_cancel
	};

	enum class message_box_icon
	{
		none,
		info,
		warning,
		error,
		question
	};

	struct message_box_style
	{
		message_box_buttons buttons = message_box_buttons::ok;
		message_box_icon icon = message_box_icon::none;
	};

	enum class message_box_result
	{
		none,
		ok,
		cancel,
		yes,
		no,
		retry
	};

	message_box_result message_box(window* owner, std::string_view text, std::string_view title,
	                               message_box_style style = {});

	struct choice_definition
	{
		std::string title;
		std::string heading;
		std::string message;
		std::vector<std::pair<int, std::string>> buttons;
		int default_id = 0;
		bool warning = false;
	};

	// Returns the selected button id, or zero when cancelled or unavailable.
	int show_choice(window* owner, const choice_definition& definition);

	// The message box and choice a layer above supplies for a system whose own are missing or foreign, as ui supplies
	// drawn ones on Linux. Each is called with what message_box or show_choice was given, and answers as that does;
	// owner is null where the call named none, and the hook decides which window the prompt belongs to. A member left
	// empty leaves its prompt to the system's own, SDL's message box on Linux. Windows shows its own whatever is set here.
	struct message_boxes
	{
		std::function<message_box_result(window* owner, std::string_view text, std::string_view title,
		                                 message_box_style style)>
			message_box;
		std::function<int(window* owner, const choice_definition& definition)> show_choice;
	};

	// Replaces them, from any thread; an empty message_boxes takes them away. A prompt already showing finishes with the
	// one it began with.
	void set_message_boxes(message_boxes boxes);

	using modal_value = std::variant<std::string, bool, int64_t>;

	struct modal_preview
	{
		int width = 0;
		int height = 0;
		std::vector<uint32_t> bgra_pixels;
	};

	struct modal_text_field
	{
		std::string value{};
		// A text a folder path is typed into, which drops down the folders the path names as it is typed.
		bool folder_completion = false;
		// What of a text is selected when it first has the keyboard, as UTF-8 byte offsets from its start: all of it
		// where unset. A rename selects the name and leaves its extension.
		std::optional<std::pair<size_t, size_t>> selection{};
	};

	struct modal_check_field
	{
		bool value = false;
	};

	struct modal_choice_field
	{
		int64_t value = 0;
		std::vector<std::pair<std::string, int64_t>> choices{};
	};

	struct modal_search_list_field
	{
		int64_t value = 0;
		std::vector<std::pair<std::string, int64_t>> choices{};
	};

	struct modal_action_field
	{
		std::function<void()> action{};
		// An action that fills the form in: given each field's value as it stands, it changes those it fills - a
		// Browse button its folder's text - and the dialog shows what it changed. Run after action.
		std::function<void(std::map<uint32_t, modal_value>& values)> fill{};
	};

	using modal_field_spec = std::variant<modal_text_field, modal_check_field, modal_choice_field,
	                                      modal_search_list_field, modal_action_field>;

	struct modal_field
	{
		uint32_t id = 0;
		std::string label{};
		modal_field_spec spec{modal_text_field{}};
		bool enabled = true;
	};

	struct modal_definition
	{
		std::string title;
		std::string message;
		std::vector<modal_field> fields;
		std::vector<modal_preview> previews;
		std::string accept = "OK";
		std::string cancel = "Cancel";
		std::function<std::optional<std::string>(const std::map<uint32_t, modal_value>&)> validate;
	};

	// Shows a form over owner, modal to it, until the user accepts or cancels it. Accepting answers each field's value
	// by id once validate, where there is one, has no message for them: a message keeps the dialog open, and says why.
	// Cancelling, closing it, and a system with no dialog to show answer nullopt.
	std::optional<std::map<uint32_t, modal_value>> show_modal_dialog(window* owner, modal_definition definition);

	// The form dialog a layer above supplies for a system that has none of its own, as ui supplies a drawn one on Linux.
	// It is called with what show_modal_dialog was given and answers as it does; owner is null where the call named
	// none, and the hook decides which window the dialog belongs to. Windows shows its own whatever is set here.
	using modal_dialog_function =
		std::function<std::optional<std::map<uint32_t, modal_value>>(window* owner, modal_definition definition)>;

	// Replaces the dialog, from any thread; an empty function takes it away. A dialog already showing finishes with the
	// one it began with.
	void set_modal_dialog(modal_dialog_function dialog);
}

namespace platform
{
	// The file and folder pickers are the system's own on Windows. Linux has none to call, so there they are drawn by
	// the layer above, through set_file_pickers; without one each answers false, as it does when cancelled.
	bool browse_for_folder(core::folder_path& path);
	// Over a window of the application's, its title the platform's where title is empty.
	bool browse_for_folder(window* owner, core::folder_path& path, std::string_view title = {});

	// One entry in a file dialog's type list. `extensions` is the shell's own pattern form,
	// semicolon separated, because that is what every platform's dialog takes.
	struct file_dialog_filter
	{
		std::string text;
		std::string extensions;
	};

	// The pickers a layer above supplies for a system that has none of its own, as ui supplies a drawn set on Linux.
	// Each is called with what the prompt it answers was given, and answers as that prompt does: true with the path or
	// paths chosen, false when the user cancelled. owner is null where the prompt was made without one, and the hook
	// decides which window the picker belongs to. A member left empty is a picker the system lacks still. The hook is
	// used only where the system has no picker: Windows keeps its own whatever is set here.
	struct file_pickers
	{
		std::function<bool(window* owner, core::folder_path& path, std::string_view title)> browse_for_folder;
		std::function<bool(window* owner, std::vector<core::file_path>& paths,
		                   const std::vector<file_dialog_filter>& filters, bool allow_multiple, std::string_view title)>
			open_paths;
		std::function<bool(window* owner, core::file_path& path, const std::vector<file_dialog_filter>& filters,
		                   std::string_view title)>
			save_path;
	};

	// Replaces the pickers, from any thread; an empty file_pickers takes them away. A prompt already showing finishes
	// with those it began with.
	void set_file_pickers(file_pickers pickers);

	// For a file the user names: its types are the application's to name, the first the default. An empty result means
	// the user cancelled. An empty title leaves the platform's own.
	bool prompt_for_open_paths(std::vector<core::file_path>& paths, const std::vector<file_dialog_filter>& filters,
	                           bool allow_multiple);
	bool prompt_for_open_paths(window* owner, std::vector<core::file_path>& paths,
	                           const std::vector<file_dialog_filter>& filters, bool allow_multiple,
	                           std::string_view title = {});
	bool prompt_for_save_path(core::file_path& path, const std::vector<file_dialog_filter>& filters);
	bool prompt_for_save_path(window* owner, core::file_path& path, const std::vector<file_dialog_filter>& filters,
	                          std::string_view title = {});
}
