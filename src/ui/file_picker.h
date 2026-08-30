// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn file and folder picker that stands in where the system has none: the window-free model that holds
// where the picker is, what it lists and what is chosen, and the dialog that shows it over a frame. Internal to ui:
// platform's pickers reach it through the hook create_app_frame installs.

#pragma once

#include "dialog.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/views/view_theme.h"

namespace ui
{
	enum class picker_kind
	{
		folder,
		open_files,
		save_file,
	};

	// One row of a folder's listing.
	struct picker_entry
	{
		std::string name;
		bool is_folder = false;
		uint64_t size = 0;
		// In core::date_t's units; 0 where the system gave no date.
		uint64_t modified = 0;
		// As the list shows them, made when the folder arrives.
		std::string size_text;
		std::string modified_text;
	};

	// A place the picker offers to go to: a folder the user keeps things in, or a drive.
	struct picker_place
	{
		std::string label;
		core::folder_path folder;
	};

	// What was found at a path the picker was asked to show.
	struct picker_location
	{
		enum class kind
		{
			// Nothing is there. `folder` is the folder it would be made in, where that folder is there.
			missing,
			folder,
			file,
		};

		kind type = kind::missing;
		// The folder to show: the path itself where it is one, otherwise the folder holding the file or the missing
		// path.
		core::folder_path folder;
		// The file's name, or the name the missing path ends in.
		std::string name;
		// The folder could be read, and `entries` is what it holds.
		bool listed = false;
		std::vector<picker_entry> entries;
		// The order `entries` is already in - a column and its direction - or -1 for none, which the model then sorts.
		int sorted_column = -1;
		bool sorted_ascending = true;
	};

	// How the picker reaches the system. Each call returns at once and calls done later, on the UI thread: the
	// system's does its reading on the worker pool, so a slow folder never holds up the window, and a test supplies
	// its own.
	struct picker_io
	{
		std::function<void(std::string path, std::function<void(picker_location)> done)> read_location;
		std::function<void(std::function<void(std::vector<picker_place>)> done)> read_places;
	};

	picker_io system_picker_io();

	// How a folder lists: folders first whatever the direction, then by the column - 0 name, 1 size, 2 date - and
	// by name where that ties.
	void sort_picker_entries(std::vector<picker_entry>& entries, int column, bool ascending);

	// What a path field's text names: quotes dropped, a leading ~ taken as `home`, a relative path as beneath
	// `base`, and its . and .. folded away. Empty where it names nothing.
	std::string picker_resolve_path(std::string_view text, core::folder_path base, core::folder_path home);

	// The folder each kind of picker was last used in, for the session: where the next one starts unless it is asked
	// to start somewhere else.
	core::folder_path remembered_picker_folder(picker_kind kind);
	void remember_picker_folder(picker_kind kind, core::folder_path folder);
	// Where a picker of this kind tries to start, best first, when asked to start at `requested`: that, the folder
	// holding it, where the kind was last used, then the pictures folder and home.
	std::vector<core::folder_path> picker_start_folders(picker_kind kind, core::folder_path requested);

	struct picker_options
	{
		picker_kind kind = picker_kind::open_files;
		// The types a file may be chosen as; the first is the default. None lists every file.
		std::vector<platform::file_dialog_filter> filters;
		bool allow_multiple = false;
		// The folders it tries to start in, best first; one that is not there is passed over.
		std::vector<core::folder_path> start;
		// The user's own folder, which a path typed with a leading ~ names.
		core::folder_path home;
		// The name a save starts with.
		std::string name;
	};

	// What committing came to.
	enum class picker_outcome
	{
		// What was chosen is ready: chosen_folder(), or chosen_files().
		chosen,
		// The file to save is already there: accept_overwrite() once the user has said to replace it.
		confirm_overwrite,
		// There is nothing to commit: no file is selected to open, or no name typed to save.
		nothing_chosen,
		// The name typed is not one a file can have.
		invalid_name,
	};

	// Why what the user asked for did not happen, for the picker to say.
	enum class picker_problem
	{
		none,
		// A folder could not be read.
		cannot_read,
		// A path typed is not there.
		not_found,
	};

	// Where a picker is, what it lists and what is chosen, with no window: the dialog shows it and tells it what the
	// user did. A folder is read off the UI thread, so a newer visit discards the answer to an older one.
	class picker_model : public std::enable_shared_from_this<picker_model>
	{
	public:
		picker_model(picker_options options, picker_io io);

		// Told, on the UI thread, when anything the picker shows has changed; and what committing came to.
		std::function<void()> changed;
		std::function<void(picker_outcome)> outcome;

		[[nodiscard]] picker_kind kind() const { return _options.kind; }
		// Whether more than one file may be chosen.
		[[nodiscard]] bool allows_multiple() const
		{
			return _options.kind == picker_kind::open_files && _options.allow_multiple;
		}

		// Reads the places and the first of the folders it may start in that is there.
		void start();

		///////////////////////////////////////////////////////////////////////////////////////////
		// Where it is
		///////////////////////////////////////////////////////////////////////////////////////////

		// The folder listed; empty until one has been read.
		[[nodiscard]] const core::folder_path& folder() const { return _folder; }
		[[nodiscard]] bool loading() const { return _loading; }
		[[nodiscard]] picker_problem problem() const { return _problem; }
		// The path the problem is about.
		[[nodiscard]] const std::string& problem_path() const { return _problem_path; }
		[[nodiscard]] bool can_go_up() const;
		[[nodiscard]] const std::vector<picker_place>& places() const { return _places; }

		void navigate(core::folder_path folder);
		// A path as the user typed it: a folder is gone to; a file is chosen where a file is asked for.
		void navigate_text(std::string_view text);
		// To the folder holding this one, with this one selected there.
		void up();

		///////////////////////////////////////////////////////////////////////////////////////////
		// What it lists
		///////////////////////////////////////////////////////////////////////////////////////////

		// Counts every change to the rows shown, so a view rebuilds only when it must.
		[[nodiscard]] uint64_t listing_version() const { return _version; }
		// Everything in the folder, and the rows shown of it: those that pass the type and the text typed.
		[[nodiscard]] size_t entry_count() const { return _all.size(); }
		[[nodiscard]] size_t shown_count() const { return _shown.size(); }
		[[nodiscard]] const picker_entry& shown(size_t index) const { return _all[_shown[index]]; }
		[[nodiscard]] size_t shown_folders() const;

		[[nodiscard]] const std::string& filter_text() const { return _filter_text; }
		// Narrows the rows to those whose name holds every word typed, and selects the first.
		void set_filter_text(std::string text);

		// The types offered: those it was given, or every file.
		[[nodiscard]] const std::vector<platform::file_dialog_filter>& filters() const { return _filters; }
		[[nodiscard]] size_t filter_index() const { return _filter_index; }
		void select_filter(size_t index);

		[[nodiscard]] int sort_column() const { return _sort_column; }
		[[nodiscard]] bool sort_ascending() const { return _sort_ascending; }
		void sort(int column, bool ascending);

		///////////////////////////////////////////////////////////////////////////////////////////
		// What is chosen
		///////////////////////////////////////////////////////////////////////////////////////////

		// The rows selected - a run of them, first to last - or -1 for none.
		[[nodiscard]] std::pair<int, int> selection() const { return {_selection_first, _selection_last}; }
		// What the user selected. Where a save asks for a name, selecting one file puts its name there.
		void select_rows(int first, int last);
		void clear_selection();
		[[nodiscard]] std::vector<const picker_entry*> selected_entries() const;

		// What a save is to be called.
		[[nodiscard]] const std::string& name() const { return _name; }
		void set_name(std::string name);

		// What Enter and a double-click do: open the folder selected, or commit what is.
		void activate_selection();
		// What the commit button does: chooses the folder, or the files selected, or the name typed.
		void commit();
		// The user agreed to replace the file a confirm_overwrite named.
		void accept_overwrite();
		// The name a replace was asked about.
		[[nodiscard]] const std::string& pending_name() const { return _pending_name; }

		[[nodiscard]] const core::folder_path& chosen_folder() const { return _chosen_folder; }
		[[nodiscard]] const std::vector<core::file_path>& chosen_files() const { return _chosen_files; }

	private:
		void begin_load(const std::string& path, bool typed);
		void arrived(picker_location location, bool typed, const std::string& path);
		void show(picker_location location);
		void fail(picker_problem problem, std::string path);
		void start_next();
		void rebuild_shown();
		void select_first_match();
		void set_selection(int first, int last);
		bool matches_type(std::string_view name) const;
		std::string with_default_extension(std::string name) const;
		void commit_name();
		void finish(picker_outcome result);
		void finish_chosen();
		void notify() const;
		void navigate_to(core::folder_path folder, std::string reveal);

		picker_options _options;
		picker_io _io;
		std::vector<platform::file_dialog_filter> _filters;
		// Each filter's patterns, and whether it takes every file.
		std::vector<std::vector<std::string>> _patterns;
		size_t _filter_index = 0;

		core::folder_path _folder;
		std::vector<picker_entry> _all;
		std::vector<size_t> _shown;
		std::string _filter_text;
		std::vector<std::string> _filter_words;
		std::vector<picker_place> _places;
		int _sort_column = 0;
		bool _sort_ascending = true;
		uint64_t _version = 0;

		int _selection_first = -1;
		int _selection_last = -1;
		std::string _name;
		std::string _reveal;
		std::string _pending_name;
		core::file_path _pending_file;
		core::folder_path _chosen_folder;
		std::vector<core::file_path> _chosen_files;

		// The visit in hand; an answer to any other is stale.
		uint64_t _generation = 0;
		bool _loading = false;
		picker_problem _problem = picker_problem::none;
		std::string _problem_path;
		// Starting: the folders it may start in, and the next to try.
		std::vector<core::folder_path> _candidates;
		size_t _next_candidate = 0;
		bool _starting = false;
	};

	class picker_list;

	// What the picker asks of the rest of the system, which a test replaces.
	struct picker_services
	{
		picker_io io = system_picker_io();
		// Asks, over `parent`, whether to replace the file called name.
		std::function<bool(const frame_ptr& parent, const std::string& name)> confirm_replace;
	};

	// The question confirm_replace asks where it is given none: whether to replace the file called name, with Cancel the
	// answer Enter and Escape give. True where the user chose to replace it.
	bool ask_to_replace(const frame_ptr& parent, const std::string& name);

	// The picker's dialog: a title; the path, which can be typed or pasted; the places beside the folder's rows;
	// a filter box over them that narrows as it is typed in; the file type, and for a save the name; and the buttons.
	// Every control is in the tree its host offers, so the keyboard, an agent and a test reach each.
	class file_picker final : public dialog_host, public std::enable_shared_from_this<file_picker>
	{
	public:
		file_picker(picker_options options, std::string title, picker_services services = {});
		~file_picker() override;

		[[nodiscard]] picker_model& model() { return *_model; }
		[[nodiscard]] const picker_model& model() const { return *_model; }

		// Where a row of the folder's list is, in the dialog's client pixels; empty where it is not shown. For
		// whoever works the dialog from outside it: an agent, a test.
		[[nodiscard]] core::recti row_bounds(size_t shown_index) const;

		// dialog_host
		void attach(const dialog_frame_ptr& frame) override;
		void focus_initial() override;
		[[nodiscard]] bool accepted() const override { return _accepted; }

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		void on_window_destroy() override;
		bool key_down(char32_t key, platform::key_state keys) override;
		// The files' selection shows as active while the filter box, which moves it, has the keyboard.
		void focus_changed(bool has_focus, const control_ptr& child) override;
		bool is_caption_area(core::pointi loc) const override;
		void visit_elements(const std::function<void(const element_ptr&, core::pointi)>& visit) override;

	private:
		void build();
		void refresh();
		void refresh_rows();
		void refresh_places();
		void refresh_status();
		void on_outcome(picker_outcome result);
		void close(bool accepted);
		void go_up();
		void activate();
		void activate_place();
		void typed_in_list(std::string_view text);
		void show_filter_menu();
		bool filter_key(char32_t key, platform::key_state keys);
		bool path_key(char32_t key, platform::key_state keys);

		picker_services _services;
		std::shared_ptr<picker_model> _model;
		std::string _title;
		view_theme _theme;
		dialog_frame_ptr _frame;
		elements_ptr _root;
		std::shared_ptr<text_element> _heading;
		std::shared_ptr<text_element> _status;
		edit_ptr _path;
		edit_ptr _filter;
		edit_ptr _name;
		button_ptr _up;
		button_ptr _type;
		std::shared_ptr<picker_list> _places;
		std::shared_ptr<picker_list> _files;
		core::sizei _extent;
		uint64_t _shown_version = 0;
		std::string _shown_folder;
		std::vector<picker_place> _shown_places;
		// What the status says in place of the folder's count, until the picker next changes.
		std::string _notice;
		bool _accepted = false;
	};

	// The pickers platform's prompts answer with, for a frame to put the dialog over. Each leaves what it was given
	// as it was unless the user chose.
	bool pick_folder(const frame_ptr& parent, core::folder_path& path, std::string_view title,
	                 const picker_services& services = {});
	bool pick_open_paths(const frame_ptr& parent, std::vector<core::file_path>& paths,
	                     const std::vector<platform::file_dialog_filter>& filters, bool allow_multiple,
	                     std::string_view title, const picker_services& services = {});
	bool pick_save_path(const frame_ptr& parent, core::file_path& path,
	                    const std::vector<platform::file_dialog_filter>& filters, std::string_view title,
	                    const picker_services& services = {});

	// Installs these as platform's pickers. parent_of names the frame a picker is shown over, given the window the
	// prompt named - null where it named none - and null where there is none; the pickers answer false then.
	void install_file_pickers(std::function<frame_ptr(platform::window* owner)> parent_of);
}
