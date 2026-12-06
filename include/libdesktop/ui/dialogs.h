// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn dialogs - the form, the message box and the choice - shown over a frame, the same on every
// platform and in the palette's colours, which platform's own calls reach only where the system has none; and the
// dialogs showing now, for whoever works them from outside.

#pragma once

#include "libdesktop/core/fuzzy.h"
#include "libdesktop/ui.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ui
{
	// One row in a search-and-results modal dialog (Copy/Move destination picker, Open With picker, etc.).
	struct search_dialog_item
	{
		icon_index icon{};
		std::string text;
		std::vector<core::fuzzy::span> text_spans;
		std::string description;
		std::vector<core::fuzzy::span> description_spans;
		// Right-aligned hint/badge (e.g. "Recent", "Favorite", "App", "Tool").
		std::string detail;
		// Optional section heading; a change of section from the row above draws a divider and label.
		std::string section;
		// Text placed into the search box when this row is selected or accepted (e.g. full folder path).
		std::string edit_text;
		// Caller-defined payload identifier returned on accept.
		std::string value;
	};

	struct search_dialog_results
	{
		std::vector<search_dialog_item> items;
		std::string message;
		int selected = -1;
	};

	struct search_dialog_query
	{
		std::string text;
		bool initial = false;
		uint64_t generation = 0;
		std::shared_ptr<const std::atomic<uint64_t>> latest;

		[[nodiscard]] bool overtaken() const noexcept
		{
			return latest && latest->load(std::memory_order_relaxed) != generation;
		}
	};

	struct search_dialog_definition
	{
		std::string title;
		icon_index icon{};
		std::string message;
		std::vector<platform::modal_preview> previews;
		std::string initial_text;
		std::string placeholder;
		bool select_all_initial = true;
		bool auto_select_first = true;
		// When true, arrowing or clicking a row copies its edit_text into the search box without re-querying.
		bool select_updates_edit = false;
		// When true, a single click on a row accepts the dialog immediately; otherwise double-click accepts.
		bool click_accepts = false;
		bool show_browse_button = false;
		icon_index browse_icon{};
		std::string browse_tooltip = "Browse...";
		std::function<std::string(frame& dialog, std::string_view current)> on_browse;
		std::string checkbox_label;
		bool checkbox_value = false;
		std::string accept = "OK";
		std::string cancel = "Cancel";
		int width = 620;
		int rows_shown = 14;
		// Runs on the UI thread for each query. Call deliver(...) synchronously and/or later via platform::run_ui.
		std::function<void(const search_dialog_query&, std::function<void(search_dialog_results)>)> search;
		// Optional validation before closing on accept; returning a non-empty message keeps the dialog open.
		std::function<std::optional<std::string>(std::string_view text, const search_dialog_item* selected)> validate;
		// Optional Tab completion over the current text and selection; returns replacement edit text to search again.
		std::function<std::optional<std::string>(std::string_view text, const search_dialog_item* selected)> on_tab;
	};

	struct search_dialog_result
	{
		std::string text;
		std::optional<search_dialog_item> selected;
		bool checkbox_value = false;
	};

	// Shows a Diffractor-style search-and-results modal dialog over parent: typing box at the top, scrollable results
	// list filling the dialog body, optional browse button, previews and checkbox. Returns nullopt if cancelled.
	std::optional<search_dialog_result> show_search_dialog(frame& parent, search_dialog_definition definition);

	// The form platform::show_modal_dialog describes, drawn over parent, which takes no input until it closes: each
	// field's value by id where the user accepted, and nullopt where they cancelled or there was no window to show it
	// over.
	std::optional<std::map<uint32_t, platform::modal_value>> show_modal_dialog(frame& parent,
	                                                                           platform::modal_definition definition);

	// platform's message box and choice, drawn over parent. A message box has the system's buttons in its order, the
	// first the default, and Escape answers the last - Cancel, or else OK or No. A choice has its own buttons, the
	// default the one it names, an information icon or a warning, and Escape answers 0. Each answers as unavailable -
	// none, 0 - where there was no window to show it over.
	platform::message_box_result show_message_box(frame& parent, std::string_view text, std::string_view title,
	                                              platform::message_box_style style = {});
	int show_choice(frame& parent, const platform::choice_definition& definition);

	// A drawn dialog showing now - a form, a question, a file picker: its window by id, and its title and message. Its
	// window's host (frame::listener) offers its controls (frame_host::visit_elements) in the order Tab visits them.
	struct shown_dialog
	{
		frame_id frame = 0;
		std::string title;
		std::string message;
	};

	// The drawn dialogs showing now, the one in front last. On the UI thread.
	std::vector<shown_dialog> shown_dialogs();
}
