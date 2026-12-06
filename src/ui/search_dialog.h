// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor-style search-and-results modal dialog: prominent search input at the top with optional inline
// browse button, scrollable fuzzy-highlighted results filling the body, optional previews and footer checkbox.

#pragma once

#include "dialog.h"
#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/dialogs.h"

namespace ui
{
	class search_results_view;

	class search_dialog final : public dialog_host_of<search_dialog>
	{
	public:
		explicit search_dialog(search_dialog_definition definition);
		~search_dialog() override;

		search_dialog(const search_dialog&) = delete;
		search_dialog& operator=(const search_dialog&) = delete;

		[[nodiscard]] const std::optional<search_dialog_result>& result() const { return _result; }
		[[nodiscard]] const std::string& problem() const { return _problem; }
		[[nodiscard]] edit* search_edit() const { return _edit; }
		[[nodiscard]] search_results_view* results_view() const { return _results; }
		[[nodiscard]] button* checkbox_control() const { return _checkbox; }
		[[nodiscard]] button* accept_button() const { return _accept; }
		[[nodiscard]] button* cancel_button() const { return _cancel; }

		void accept();
		void trigger_search(std::string_view text, bool initial = false);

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
		void build();
		void on_edit_changed(const std::string& text);
		bool on_edit_key(platform::key key, platform::key_state keys);
		void on_row_selected(int row, bool from_click);
		void on_row_activated(int row);
		void on_typed_over_results(std::string_view text);
		void run_browse();
		void apply_results(uint64_t generation, search_dialog_results results);
		void show_problem(std::string message);
		void refit();

		search_dialog_definition _definition;
		elements_ptr _root;
		element* _header = nullptr;
		edit* _edit = nullptr;
		toolbar* _browse_bar = nullptr;
		search_results_view* _results = nullptr;
		button* _checkbox = nullptr;
		text_element* _problem_text = nullptr;
		button* _cancel = nullptr;
		button* _accept = nullptr;
		core::sizei _extent;
		std::string _problem;
		std::optional<search_dialog_result> _result;
		std::shared_ptr<std::atomic<uint64_t>> _latest = std::make_shared<std::atomic<uint64_t>>(0);
		uint64_t _generation = 0;
		uint64_t _delivered_generation = 0;
		bool _suppress_edit_change = false;
		platform::ui_scope _scope;
	};

	// Lets agent_state.cpp label the dialog's search box and expose every result row for ui_state and dialog_respond.
	bool describe_search_dialog_element(const element& e, agent_element& description);
}
