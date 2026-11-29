// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn file and folder picker, with no window: its model over a folder tree made for each test - how it
// navigates, narrows, selects and commits, and that an answer to an older visit is dropped - and its dialog worked as
// a user works it, through the input a frame would give its controls, in a frame that stands in for a window.

#include "libdesktop/ui.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/test_support.h"
#include "libdesktop/ui/views/list_view.h"
#include "dialog_frame.h"
#include "file_picker.h"
#include "test.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>

using namespace std::literals;

namespace
{
	std::atomic_int tree_counter = 0;

	void write_file(const core::file_path path, const size_t size)
	{
		std::ofstream out(platform::to_stream_path(path), std::ios::binary | std::ios::trunc);
		out << std::string(size, 'x');
	}

	// A folder tree made for one test and removed with it:
	//   alpha/ (deep.txt, inner/)  beta/  empty/  notes.txt  photo.png  photo2.jpg  Zebra.PNG
	// and on Linux the hidden entries .hidden and .secret/.
	class temp_tree
	{
		core::folder_path _root;

	public:
		temp_tree()
		{
			_root = platform::temp_folder().combine(
				std::format("libdesktop-picker-{}-{}", core::now_us(), ++tree_counter));
			for (const auto* name : {"alpha", "alpha/inner", "beta", "empty"})
				std::filesystem::create_directories(platform::to_stream_path(_root.combine(name)));

			write_file(_root.combine("alpha").combine_file("deep.txt"), 1);
			write_file(file("notes.txt"), 11);
			write_file(file("photo.png"), 300);
			write_file(file("photo2.jpg"), 20);
			write_file(file("Zebra.PNG"), 5);
#ifndef _WIN32
			write_file(file(".hidden"), 1);
			std::filesystem::create_directories(platform::to_stream_path(_root.combine(".secret")));
#endif
		}

		~temp_tree()
		{
			std::error_code ec;
			std::filesystem::remove_all(platform::to_stream_path(_root), ec);
		}

		temp_tree(const temp_tree&) = delete;
		temp_tree& operator=(const temp_tree&) = delete;

		const core::folder_path& root() const { return _root; }
		core::folder_path folder(const std::string_view name) const { return _root.combine(name); }
		core::file_path file(const std::string_view name) const { return _root.combine_file(name); }
		// A path in the tree as the path field takes it.
		std::string text(const std::string_view name) const
		{
			return std::string(_root.text().sv()) + core::preferred_path_sep + std::string(name);
		}
	};

	// Waits for what the picker reads on a worker, as a UI thread waits for the answer to be posted back to it.
	template <class Done> void wait_for(const Done done, const std::string_view what)
	{
		const auto deadline = std::chrono::steady_clock::now() + 10s;
		while (!done() && std::chrono::steady_clock::now() < deadline)
			platform::pump_ui_tasks(std::chrono::milliseconds(20));
		assert_equal(true, done(), what);
	}

	void settle(const ui::picker_model& model)
	{
		wait_for([&model] { return !model.loading(); }, "the folder was read");
	}

	std::string names_of(const ui::picker_model& model)
	{
		std::string result;
		for (size_t i = 0; i < model.shown_count(); ++i)
		{
			if (!result.empty()) result += ",";
			result += model.shown(i).name;
		}
		return result;
	}

	std::shared_ptr<ui::picker_model> make_model(const temp_tree& tree, const ui::picker_kind kind,
	                                             std::vector<core::folder_path> start = {},
	                                             const ui::picker_io& io = ui::system_picker_io())
	{
		ui::picker_options options;
		options.kind = kind;
		options.start = start.empty() ? std::vector<core::folder_path>{tree.root()} : std::move(start);
		options.home = tree.root();
		return std::make_shared<ui::picker_model>(std::move(options), io);
	}

	// Reads held until the test answers them, in any order: a slow folder's, and a faster one's.
	struct scripted_io
	{
		struct read
		{
			std::string path;
			std::function<void(ui::picker_location)> done;
		};

		std::vector<read> reads;

		ui::picker_io io()
		{
			ui::picker_io result;
			result.read_location = [this](std::string path, std::function<void(ui::picker_location)> done)
			{
				reads.push_back({std::move(path), std::move(done)});
			};
			return result;
		}

		static ui::picker_location folder(const core::folder_path where, const std::vector<std::string>& names)
		{
			ui::picker_location location;
			location.type = ui::picker_location::kind::folder;
			location.folder = where;
			location.listed = true;
			for (const auto& name : names) location.entries.push_back({name, false, 1, 0, {}, {}});
			return location;
		}
	};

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
		platform::key_state keys;
		keys.control = true;
		return keys;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// The model
	///////////////////////////////////////////////////////////////////////////////////////////////

	void should_resolve_what_is_typed_in_the_path_field()
	{
		const temp_tree tree;
		const auto base = tree.folder("alpha");
		const auto home = tree.folder("beta");
		const auto sep = std::string(1, core::preferred_path_sep);
		const auto text_of = [](const core::folder_path folder)
		{
			return std::string(folder.text().sv());
		};

		assert_equal_strict(text_of(base), ui::picker_resolve_path(text_of(base), base, home),
		                    "a whole path is as it is");
		assert_equal_strict(text_of(base) + sep + "inner", ui::picker_resolve_path("inner", base, home),
		                    "a name is beneath the folder");
		assert_equal_strict(text_of(base) + sep + "inner", ui::picker_resolve_path("  \"inner\"  ", base, home),
		                    "quotes and the space about them are dropped");
		assert_equal_strict(text_of(base) + sep + "inner", ui::picker_resolve_path("./inner/../inner", base, home),
		                    "a . and a .. fold away");
		assert_equal_strict(text_of(tree.root()), ui::picker_resolve_path("..", base, home), "a .. leaves the folder");
		assert_equal_strict(text_of(home), ui::picker_resolve_path("~", base, home), "~ is home");
		assert_equal_strict(text_of(home) + sep + "docs", ui::picker_resolve_path("~/docs", base, home),
		                    "~ leads a path from home");
		assert_equal_strict("", ui::picker_resolve_path("~/docs", base, {}), "~ with no home names nothing");
		assert_equal_strict("", ui::picker_resolve_path("   ", base, home), "nothing typed names nothing");
		assert_equal_strict("", ui::picker_resolve_path("inner", {}, home), "a name beneath no folder names nothing");

		// A .. cannot rise above the root, which is where a path rising that far stops.
		auto top = base;
		while (top.parent() != top) top = top.parent();
		std::string rising;
		for (auto i = 0; i < 80; ++i) rising += "../";
		assert_equal_strict(text_of(top), ui::picker_resolve_path(rising, base, home),
		                    "a path cannot rise above the root");
	}

	void should_sort_folders_first_then_by_the_column()
	{
		std::vector<ui::picker_entry> entries = {{"b.txt", false, 30, 300, {}, {}},  {"A.txt", false, 10, 200, {}, {}},
		                                         {"zeta", true, 0, 100, {}, {}},     {"alpha", true, 0, 400, {}, {}},
		                                         {"file10", false, 20, 100, {}, {}}, {"file9", false, 20, 100, {}, {}}};
		const auto names = [&entries]
		{
			std::string result;
			for (const auto& e : entries) result += (result.empty() ? "" : ",") + e.name;
			return result;
		};

		ui::sort_picker_entries(entries, 0, true);
		assert_equal_strict("alpha,zeta,A.txt,b.txt,file9,file10", names(), "by name, as a person reads numbers");
		ui::sort_picker_entries(entries, 0, false);
		assert_equal_strict("zeta,alpha,file10,file9,b.txt,A.txt", names(), "by name backwards, folders still first");
		ui::sort_picker_entries(entries, 1, false);
		assert_equal_strict("alpha,zeta,b.txt,file9,file10,A.txt", names(), "by size, the largest first, ties by name");
		ui::sort_picker_entries(entries, 2, true);
		assert_equal_strict("zeta,alpha,file9,file10,A.txt,b.txt", names(), "by date, the oldest first");
	}

	void should_list_the_folder_it_starts_in_off_the_ui_thread()
	{
		const temp_tree tree;
		const auto model = make_model(tree, ui::picker_kind::open_files);
		model->start();
		assert_equal(true, model->loading(), "the folder is being read on a worker, not waited for");
		assert_equal(0, static_cast<int>(model->shown_count()), "and nothing is shown until it arrives");

		settle(*model);
		assert_equal(true, model->folder() == tree.root(), "the picker is in the folder it started in");
		assert_equal(true, model->problem() == ui::picker_problem::none, "it read it");
		assert_equal_strict("alpha,beta,empty,notes.txt,photo.png,photo2.jpg,Zebra.PNG", names_of(*model),
		                    "the folders then the files, each by name, and nothing that is hidden");
		assert_equal(3, static_cast<int>(model->shown_folders()), "three are folders");
		assert_equal(11, static_cast<int>(model->shown(3).size), "a file's size");
		assert_equal_strict("", model->shown(0).size_text, "a folder has none to show");
		assert_equal(true, !model->shown(3).size_text.empty() && !model->shown(3).modified_text.empty(),
		             "a file has its size and date as the list shows them");
	}

	void should_start_in_the_first_folder_that_is_there()
	{
		const temp_tree tree;
		const auto model = make_model(tree, ui::picker_kind::open_files,
		                              {tree.folder("missing"), core::folder_path{}, tree.folder("beta")});
		model->start();
		settle(*model);
		assert_equal(true, model->folder() == tree.folder("beta"), "a folder that is not there is passed over");

		const auto nowhere = make_model(tree, ui::picker_kind::open_files, {tree.folder("missing")});
		nowhere->start();
		settle(*nowhere);
		assert_equal(true, nowhere->folder().is_empty(), "with none there it is in none");
		assert_equal(true, nowhere->problem() == ui::picker_problem::not_found, "and says so");
	}

	void should_offer_the_places_that_are_there()
	{
		std::vector<ui::picker_place> places;
		auto read = false;
		ui::system_picker_io().read_places([&](std::vector<ui::picker_place> found)
		{
			places = std::move(found);
			read = true;
		});
		assert_equal(false, read, "the places are read on a worker");
		wait_for([&read] { return read; }, "the places arrived");

		assert_equal(true,
		             !places.empty() && places.front().folder == platform::known_path(platform::known_folder::home),
		             "home is the first");
		assert_equal_strict(std::string(platform::text().picker_place_home.sv()), places.front().label,
		                    "and is called so");
		for (const auto& place : places)
			assert_equal(true, !place.label.empty() && platform::is_directory(place.folder),
			             "each is a folder that is there");
	}

	void should_drop_the_answer_to_an_older_visit()
	{
		const temp_tree tree;
		scripted_io script;
		const auto model = make_model(tree, ui::picker_kind::open_files, {tree.root()}, script.io());
		model->start();
		assert_equal(1, static_cast<int>(script.reads.size()), "the first folder is asked for");
		script.reads[0].done(scripted_io::folder(tree.root(), {"root.txt"}));
		assert_equal_strict("root.txt", names_of(*model), "and shown");

		model->navigate(tree.folder("alpha"));
		model->navigate(tree.folder("beta"));
		assert_equal(3, static_cast<int>(script.reads.size()), "each visit is asked");
		assert_equal(true, model->loading(), "the newer is awaited");

		// The newer answers first, then the older, which is late.
		script.reads[2].done(scripted_io::folder(tree.folder("beta"), {"b1.txt", "b2.txt"}));
		assert_equal(false, model->loading(), "the newer answered");
		script.reads[1].done(scripted_io::folder(tree.folder("alpha"), {"a1.txt"}));
		assert_equal(true, model->folder() == tree.folder("beta"), "the late answer to the older is dropped");
		assert_equal_strict("b1.txt,b2.txt", names_of(*model), "and what is shown is the newer's");

		// An older answer that comes while the newer is awaited changes nothing either.
		model->navigate(tree.folder("empty"));
		model->navigate(tree.folder("alpha"));
		script.reads[3].done(scripted_io::folder(tree.folder("empty"), {"e1.txt"}));
		assert_equal(true, model->loading(), "the older answer is not the one waited for");
		assert_equal_strict("b1.txt,b2.txt", names_of(*model), "and is not shown");
		script.reads[4].done(scripted_io::folder(tree.folder("alpha"), {"a1.txt"}));
		assert_equal(true, model->folder() == tree.folder("alpha") && !model->loading(), "the newer's is");
		assert_equal_strict("a1.txt", names_of(*model), "shown in its place");
	}

	void should_say_when_a_folder_cannot_be_read()
	{
		const temp_tree tree;
		scripted_io script;
		const auto model = make_model(tree, ui::picker_kind::open_files, {tree.root()}, script.io());
		model->start();
		script.reads[0].done(scripted_io::folder(tree.root(), {"root.txt"}));

		model->navigate(tree.folder("alpha"));
		auto unreadable = scripted_io::folder(tree.folder("alpha"), {});
		unreadable.listed = false;
		script.reads[1].done(std::move(unreadable));
		assert_equal(true, model->problem() == ui::picker_problem::cannot_read, "it says the folder cannot be read");
		assert_equal_strict(std::string(tree.folder("alpha").text().sv()), model->problem_path(), "and which");
		assert_equal(true, model->folder() == tree.root() && names_of(*model) == "root.txt",
		             "what was shown stays, to go back from");
	}

	void should_go_up_with_the_folder_left_selected()
	{
		const temp_tree tree;
		const auto model = make_model(tree, ui::picker_kind::open_files, {tree.folder("beta")});
		model->start();
		settle(*model);
		assert_equal(true, model->can_go_up(), "a folder with one above it can go up");

		model->up();
		settle(*model);
		assert_equal(true, model->folder() == tree.root(), "up is the folder above");
		assert_equal(1, model->selection().first, "with the folder left selected where it is among the rows");
		assert_equal(1, model->selection().second, "and no more");
		assert_equal_strict("beta", model->selected_entries().front()->name, "it is the one left");

		auto top = tree.root();
		while (top.parent() != top) top = top.parent();
		const auto at_top = make_model(tree, ui::picker_kind::open_files, {top});
		at_top->start();
		settle(*at_top);
		assert_equal(false, at_top->can_go_up(), "the top of the file system has nothing above it");
	}

	void should_narrow_the_rows_to_the_words_typed()
	{
		const temp_tree tree;
		const auto model = make_model(tree, ui::picker_kind::open_files);
		model->start();
		settle(*model);
		const auto version = model->listing_version();

		model->set_filter_text("OTO");
		assert_equal_strict("photo.png,photo2.jpg", names_of(*model),
		                    "the rows are those whose names hold the text, in any case");
		assert_equal(true, model->listing_version() != version, "and the rows changed");
		assert_equal(0, model->selection().first, "the first is chosen, as Enter acts on it");
		model->set_filter_text("oto 2");
		assert_equal_strict("photo2.jpg", names_of(*model), "every word must be in the name");
		model->set_filter_text("alpha");
		assert_equal_strict("alpha", names_of(*model), "folders are narrowed as files are");
		model->set_filter_text("zzz");
		assert_equal(0, static_cast<int>(model->shown_count()), "nothing may match");
		assert_equal(-1, model->selection().first, "and nothing is selected");
		model->set_filter_text("");
		assert_equal(7, static_cast<int>(model->shown_count()), "no text shows every row again");
		assert_equal(-1, model->selection().first, "with none chosen");

		model->set_filter_text("beta");
		model->navigate(tree.folder("alpha"));
		settle(*model);
		assert_equal_strict("", model->filter_text(), "going to another folder leaves the text behind");
		assert_equal_strict("inner,deep.txt", names_of(*model), "and shows what is there");
	}

	void should_show_the_files_of_the_type_chosen()
	{
		const temp_tree tree;
		ui::picker_options options;
		options.kind = ui::picker_kind::open_files;
		options.start = {tree.root()};
		options.filters = {{"Images", "*.png;*.jpg"}, {"Text", "*.txt"}, {"Everything", "*.*"}};
		const auto model = std::make_shared<ui::picker_model>(options, ui::system_picker_io());
		model->start();
		settle(*model);

		assert_equal(0, static_cast<int>(model->filter_index()), "the first type is the default");
		assert_equal_strict("alpha,beta,empty,photo.png,photo2.jpg,Zebra.PNG", names_of(*model),
		                    "the folders and the files of the type, whatever the case of the extension");
		model->select_filter(1);
		assert_equal_strict("alpha,beta,empty,notes.txt", names_of(*model), "another type shows its own files");
		model->select_filter(2);
		assert_equal(7, static_cast<int>(model->shown_count()), "and *.* shows every file");
		model->select_filter(9);
		assert_equal(2, static_cast<int>(model->filter_index()), "a type that is not there is no type");

		// With none given, every file is shown, under a name of its own.
		const auto plain = make_model(tree, ui::picker_kind::open_files);
		assert_equal(1, static_cast<int>(plain->filters().size()), "a type is offered");
		assert_equal_strict(std::string(platform::text().picker_all_files.sv()), plain->filters().front().text,
		                    "that is every file");

		// A save opens on the type its suggested name has.
		options.kind = ui::picker_kind::save_file;
		options.name = "notes.TXT";
		assert_equal(1, static_cast<int>(ui::picker_model(options, {}).filter_index()),
		             "the type of a suggested name is the one chosen");
	}

	void should_list_folders_alone_to_choose_a_folder()
	{
		const temp_tree tree;
		const auto model = make_model(tree, ui::picker_kind::folder);
		std::vector<ui::picker_outcome> outcomes;
		model->outcome = [&outcomes](const ui::picker_outcome result)
		{
			outcomes.push_back(result);
		};
		model->start();
		settle(*model);
		assert_equal_strict("alpha,beta,empty", names_of(*model), "only folders are shown");
		assert_equal(0, static_cast<int>(model->filters().size()), "and there is no type to choose");

		model->commit();
		assert_equal(true, outcomes.size() == 1 && outcomes.back() == ui::picker_outcome::chosen,
		             "the folder it is in is chosen when no row is");
		assert_equal(true, model->chosen_folder() == tree.root(), "it is this one");

		model->select_rows(0, 0);
		model->commit();
		assert_equal(true, model->chosen_folder() == tree.folder("alpha"), "a folder selected is the one chosen");

		// Enter opens the folder selected instead; it is the button that chooses it.
		outcomes.clear();
		model->activate_selection();
		assert_equal(0, static_cast<int>(outcomes.size()), "Enter chooses nothing");
		settle(*model);
		assert_equal(true, model->folder() == tree.folder("alpha"), "it opens the folder");
		assert_equal(true, ui::remembered_picker_folder(ui::picker_kind::folder) == tree.root(),
		             "the folder holding the one chosen is where the next starts");
		ui::remember_picker_folder(ui::picker_kind::folder, {});
	}

	void should_choose_the_files_selected_to_open()
	{
		const temp_tree tree;
		ui::picker_options options;
		options.kind = ui::picker_kind::open_files;
		options.allow_multiple = true;
		options.start = {tree.root()};
		const auto model = std::make_shared<ui::picker_model>(options, ui::system_picker_io());
		std::vector<ui::picker_outcome> outcomes;
		model->outcome = [&outcomes](const ui::picker_outcome result)
		{
			outcomes.push_back(result);
		};
		model->start();
		settle(*model);

		model->commit();
		assert_equal(true, outcomes.back() == ui::picker_outcome::nothing_chosen,
		             "with nothing selected there is nothing to open");

		// Rows 3 to 5 are notes.txt, photo.png and photo2.jpg.
		model->select_rows(3, 5);
		assert_equal(3, static_cast<int>(model->selected_entries().size()), "a run of rows is selected");
		model->commit();
		assert_equal(true, outcomes.back() == ui::picker_outcome::chosen, "and chosen");
		assert_equal(3, static_cast<int>(model->chosen_files().size()), "every file is");
		assert_equal(true,
		             model->chosen_files()[0] == tree.file("notes.txt") &&
		                 model->chosen_files()[2] == tree.file("photo2.jpg"),
		             "in the order the list shows them");
		assert_equal(true, ui::remembered_picker_folder(ui::picker_kind::open_files) == tree.root(),
		             "the folder they are in is where the next picker starts");

		// A run that takes in a folder opens the files and leaves the folder.
		model->select_rows(2, 4);
		model->commit();
		assert_equal(2, static_cast<int>(model->chosen_files().size()), "a folder in the run is not a file to open");

		// With a folder alone selected, Open opens it.
		outcomes.clear();
		model->select_rows(0, 0);
		model->commit();
		assert_equal(0, static_cast<int>(outcomes.size()), "open on a folder chooses nothing");
		settle(*model);
		assert_equal(true, model->folder() == tree.folder("alpha"), "it goes into the folder");

		// One file at a time where the caller asked for one.
		const auto single = make_model(tree, ui::picker_kind::open_files);
		single->start();
		settle(*single);
		single->select_rows(3, 5);
		assert_equal(1, static_cast<int>(single->selected_entries().size()), "a run is one row where one is asked for");
		assert_equal_strict("photo2.jpg", single->selected_entries().front()->name, "the last reached");
		ui::remember_picker_folder(ui::picker_kind::open_files, {});
	}

	void should_take_a_path_typed_as_a_folder_a_file_or_nothing()
	{
		const temp_tree tree;
		const auto model = make_model(tree, ui::picker_kind::open_files);
		std::vector<ui::picker_outcome> outcomes;
		model->outcome = [&outcomes](const ui::picker_outcome result)
		{
			outcomes.push_back(result);
		};
		model->start();
		settle(*model);

		model->navigate_text(tree.text("alpha"));
		settle(*model);
		assert_equal(true, model->folder() == tree.folder("alpha"), "a folder typed is gone to");
		model->navigate_text("inner");
		settle(*model);
		assert_equal(true, model->folder() == tree.folder("alpha").combine("inner"),
		             "a name typed is beneath the folder");
		model->navigate_text("../../beta");
		settle(*model);
		assert_equal(true, model->folder() == tree.folder("beta"), "a path typed with .. is folded");
		model->navigate_text("~");
		settle(*model);
		assert_equal(true, model->folder() == tree.root(), "~ is home");

		assert_equal(0, static_cast<int>(outcomes.size()), "going to folders chooses nothing");
		model->navigate_text(tree.text("notes.txt"));
		settle(*model);
		assert_equal(true, outcomes.size() == 1 && outcomes.back() == ui::picker_outcome::chosen,
		             "a file typed is the file chosen");
		assert_equal(true, model->chosen_files().size() == 1 && model->chosen_files().front() == tree.file("notes.txt"),
		             "it is the one typed");

		model->navigate_text(tree.text("absent"));
		settle(*model);
		assert_equal(true, model->problem() == ui::picker_problem::not_found, "a path that is not there says so");
		assert_equal(true, model->folder() == tree.root(), "and the picker stays where it was");
		assert_equal(1, static_cast<int>(outcomes.size()), "nothing more is chosen");

		model->navigate_text("   ");
		assert_equal_strict("", model->problem_path(), "nothing typed names no path");
		assert_equal(true, model->problem() == ui::picker_problem::not_found, "and is not there");
		ui::remember_picker_folder(ui::picker_kind::open_files, {});
	}

	void should_save_under_the_name_typed()
	{
		const temp_tree tree;
		ui::picker_options options;
		options.kind = ui::picker_kind::save_file;
		options.start = {tree.root()};
		options.home = tree.root();
		options.filters = {{"Pictures", "*.png"}, {"Text", "*.txt"}};
		options.name = "suggested.png";
		const auto model = std::make_shared<ui::picker_model>(options, ui::system_picker_io());
		std::vector<ui::picker_outcome> outcomes;
		model->outcome = [&outcomes](const ui::picker_outcome result)
		{
			outcomes.push_back(result);
		};
		model->start();
		settle(*model);
		assert_equal_strict("suggested.png", model->name(), "the name starts as suggested");

		model->commit();
		assert_equal(true, outcomes.back() == ui::picker_outcome::chosen, "a name that is not taken is chosen");
		assert_equal(true, model->chosen_files().front() == tree.file("suggested.png"), "in the folder shown");

		model->set_name("report");
		model->commit();
		assert_equal(true, model->chosen_files().front() == tree.file("report.png"),
		             "a name with no extension is given the type's");
		model->select_filter(1);
		model->commit();
		assert_equal(true, model->chosen_files().front() == tree.file("report.txt"), "whichever type is chosen");

		// A file that is there is asked about, and replaced only once the user agrees.
		outcomes.clear();
		model->set_name("photo.png");
		model->commit();
		assert_equal(true, outcomes.size() == 1 && outcomes.back() == ui::picker_outcome::confirm_overwrite,
		             "a file that is there is asked about");
		assert_equal_strict("photo.png", model->pending_name(), "the name it is asked about");
		model->accept_overwrite();
		assert_equal(true,
		             outcomes.back() == ui::picker_outcome::chosen &&
		                 model->chosen_files().front() == tree.file("photo.png"),
		             "and chosen once agreed to");

		outcomes.clear();
		model->set_name("  ");
		model->commit();
		assert_equal(true, outcomes.back() == ui::picker_outcome::nothing_chosen,
		             "a name left empty is nothing to save as");
		model->set_name("..");
		model->commit();
		assert_equal(true, outcomes.back() == ui::picker_outcome::invalid_name, "a name no file can have is refused");

		// A name that is a folder opens it.
		outcomes.clear();
		model->set_name("alpha");
		model->commit();
		settle(*model);
		assert_equal(true, model->folder() == tree.folder("alpha") && outcomes.empty(),
		             "a name that is a folder goes into it");

		// A path typed as the name saves where it says.
		model->navigate(tree.root());
		settle(*model);
		model->set_name(tree.text("beta") + core::preferred_path_sep + "typed.png");
		model->commit();
		wait_for([&outcomes] { return !outcomes.empty(); }, "the path typed was read");
		assert_equal(true,
		             outcomes.back() == ui::picker_outcome::chosen &&
		                 model->chosen_files().front() == tree.folder("beta").combine_file("typed.png"),
		             "a new file in a folder that is there is chosen as typed");

		outcomes.clear();
		model->set_name(tree.text("notes.txt"));
		model->commit();
		wait_for([&outcomes] { return !outcomes.empty(); }, "the path typed was read again");
		assert_equal(true,
		             outcomes.back() == ui::picker_outcome::confirm_overwrite && model->pending_name() == "notes.txt",
		             "one that is there is asked about");

		outcomes.clear();
		model->set_name(tree.text("nowhere") + core::preferred_path_sep + "typed.png");
		model->commit();
		settle(*model);
		assert_equal(true, outcomes.empty() && model->problem() == ui::picker_problem::not_found,
		             "in a folder that is not there it is not saved");

		// A file selected where a name is asked for is the name to save as; a folder is not.
		model->navigate(tree.root());
		settle(*model);
		model->select_filter(0);
		model->select_rows(3, 3);
		assert_equal_strict("photo.png", model->name(), "a file selected is the name to save as");
		model->select_rows(0, 0);
		assert_equal_strict("photo.png", model->name(), "a folder selected is not");
		ui::remember_picker_folder(ui::picker_kind::save_file, {});
	}

	void should_sort_the_rows_by_the_column_clicked_and_keep_the_row_selected()
	{
		const temp_tree tree;
		const auto model = make_model(tree, ui::picker_kind::open_files);
		model->start();
		settle(*model);
		model->select_rows(4, 4);
		assert_equal_strict("photo.png", model->selected_entries().front()->name, "a row is selected");

		model->sort(1, false);
		assert_equal_strict("alpha,beta,empty,photo.png,photo2.jpg,notes.txt,Zebra.PNG", names_of(*model),
		                    "by size, the largest file first");
		assert_equal(3, model->selection().first, "the row selected is still the one selected");
		assert_equal_strict("photo.png", model->selected_entries().front()->name, "wherever it moved");
		model->sort(0, true);
		assert_equal_strict("alpha,beta,empty,notes.txt,photo.png,photo2.jpg,Zebra.PNG", names_of(*model),
		                    "by name again");
	}

	void should_remember_where_each_kind_was_last_used()
	{
		const temp_tree tree;
		ui::remember_picker_folder(ui::picker_kind::open_files, tree.folder("alpha"));
		ui::remember_picker_folder(ui::picker_kind::save_file, tree.folder("beta"));

		const auto open = ui::picker_start_folders(ui::picker_kind::open_files, tree.folder("empty"));
		assert_equal(true, open.size() >= 3 && open[0] == tree.folder("empty") && open[1] == tree.root(),
		             "where it is asked to start, and the folder above it");
		assert_equal(true, open[2] == tree.folder("alpha"), "then where it was last used");
		assert_equal(true, open.back() == platform::known_path(platform::known_folder::home), "and last of all, home");
		assert_equal(true, ui::picker_start_folders(ui::picker_kind::save_file, {})[0] == tree.folder("beta"),
		             "each kind has its own");

		ui::remember_picker_folder(ui::picker_kind::open_files, {});
		ui::remember_picker_folder(ui::picker_kind::save_file, {});
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// The dialog, in a frame that stands in for a window
	///////////////////////////////////////////////////////////////////////////////////////////////

	std::shared_ptr<ui::file_picker> picker_of(const test_dialog& frame)
	{
		return std::dynamic_pointer_cast<ui::file_picker>(frame.host.lock());
	}

	// The text the dialog shows, each piece followed by a bar.
	std::string drawn_text(const std::shared_ptr<ui::file_picker>& picker)
	{
		std::string result;
		picker->visit_elements([&result](const ui::element_ptr& root, const core::pointi offset)
		{
			ui::walk_tree(root, offset, false, [&result](ui::element& e, core::pointi, bool, bool)
			{
				if (const auto* const text = dynamic_cast<const ui::text_element*>(&e)) result += text->text() + "|";
			});
		});
		return result;
	}

	bool says(const std::shared_ptr<ui::file_picker>& picker, const std::string_view text)
	{
		return drawn_text(picker).find(text) != std::string::npos;
	}

	// The dialog and its frame, with the folder read.
	struct shown_picker
	{
		std::shared_ptr<ui::file_picker> picker;
		std::shared_ptr<test_dialog> frame;

		shown_picker(const temp_tree& tree, const ui::picker_kind kind,
		             std::vector<platform::file_dialog_filter> filters = {}, const bool multiple = false,
		             const std::string_view name = {}, ui::picker_services services = {})
		{
			ui::picker_options options;
			options.kind = kind;
			options.filters = std::move(filters);
			options.allow_multiple = multiple;
			options.start = {tree.root()};
			options.home = tree.root();
			options.name = std::string(name);
			picker = std::make_shared<ui::file_picker>(std::move(options), "Title", std::move(services));
			frame = std::make_shared<test_dialog>(picker);
			picker->attach(frame);
			frame->position({});
			picker->focus_initial();
			settle(picker->model());
		}

		~shown_picker() { frame->controls.input->detach(); }

		std::shared_ptr<ui::edit> edit(const size_t index) const { return controls_of<ui::edit>(picker).at(index); }
		std::shared_ptr<ui::list_view> list(const size_t index) const
		{
			return controls_of<ui::list_view>(picker).at(index);
		}
		core::pointi row(const size_t shown_index) const { return picker->row_bounds(shown_index).center(); }
	};

	void should_make_every_control_part_of_the_tree()
	{
		const temp_tree tree;
		const shown_picker shown(tree, ui::picker_kind::open_files, {{"Images", "*.png"}, {"Everything", "*.*"}});
		const auto& picker = shown.picker;

		assert_equal_strict("Title", shown.frame->title(), "the window is titled");
		assert_equal(3, static_cast<int>(controls_of<ui::edit>(picker).size()),
		             "the path, the filter box and the name are edits");
		assert_equal(2, static_cast<int>(controls_of<ui::list_view>(picker).size()),
		             "the places and the folder's rows are lists");
		assert_equal(true,
		             button_called(picker, "&Up") && button_called(picker, "&Open") && button_called(picker, "&Cancel"),
		             "the buttons are there");
		assert_equal(true, button_called(picker, "Images") != nullptr, "and the type chosen names the type button");

		assert_equal_strict(std::string(tree.root().text().sv()), shown.edit(0)->text(), "the path says where it is");
		assert_equal(true, shown.edit(1)->has_focus(), "the keyboard is in the filter box");
		assert_equal(true, says(picker, "3 folders, 2 files"), "the count of what it shows is said");
		assert_equal(true, says(picker, "Title"), "and the title");

		// A folder picker has no type, and a save has a name.
		const shown_picker folder(tree, ui::picker_kind::folder);
		assert_equal(true, button_called(folder.picker, "Select &Folder") != nullptr, "a folder picker selects");
		assert_equal(true, says(folder.picker, "3 folders, 0 files"), "and counts folders alone");
		write_file(tree.folder("beta").combine_file("only.txt"), 3);
		folder.picker->model().navigate(tree.folder("beta"));
		settle(folder.picker->model());
		assert_equal(true, says(folder.picker, "No folders in here"), "and says so of a folder that holds files alone");

		const shown_picker save(tree, ui::picker_kind::save_file, {{"Images", "*.png"}}, false, "a.png");
		assert_equal(true, button_called(save.picker, "&Save") != nullptr, "a save saves");
		assert_equal(true, save.edit(2)->has_focus() && save.edit(2)->text() == "a.png",
		             "in the name field, with its name");
		assert_equal(true, says(save.picker, "Name:"), "which is labelled");

		save.frame->type("b");
		assert_equal_strict("b.png", save.edit(2)->text(), "typing replaces the name and keeps its extension");
	}

	// A folder of `count` files, answered as soon as it is asked for.
	ui::picker_services folder_of(const size_t count)
	{
		ui::picker_services services;
		services.io.read_location =
			[count](const std::string& path, const std::function<void(ui::picker_location)>& done)
		{
			std::vector<std::string> names;
			names.reserve(count);
			for (size_t i = 0; i < count; ++i) names.push_back(std::format("file{:03}.txt", i));
			done(scripted_io::folder(core::folder_path(path), names));
		};
		services.io.read_places = [](const std::function<void(std::vector<ui::picker_place>)>& done)
		{
			done({});
		};
		return services;
	}

	void should_scroll_the_rows_only_once_one_is_cut_off()
	{
		const temp_tree tree;
		auto scrolled_at = 0;

		for (size_t count = 1; count < 80 && scrolled_at == 0; ++count)
		{
			const shown_picker shown(tree, ui::picker_kind::open_files, {}, false, {}, folder_of(count));
			const auto whole = shown.picker->row_bounds(0).height();
			const auto last = shown.picker->row_bounds(count - 1);

			if (shown.list(1)->can_scroll())
			{
				assert_equal(true, last.height() < whole, "the rows scroll when the last is cut off");
				scrolled_at = static_cast<int>(count);
			}
			else assert_equal(true, last.height() == whole, "and not before: every row is shown whole");
		}

		assert_equal(true, scrolled_at > 1, "a long enough folder scrolls");
	}

	void should_narrow_the_list_as_the_filter_box_is_typed_in()
	{
		const temp_tree tree;
		const shown_picker shown(tree, ui::picker_kind::open_files);
		auto& frame = *shown.frame;
		const auto& model = shown.picker->model();

		frame.type("oto");
		assert_equal_strict("photo.png,photo2.jpg", names_of(model), "typing narrows the rows");
		assert_equal(0, model.selection().first, "and chooses the first");
		assert_equal(true, says(shown.picker, "0 folders, 2 files"), "the count follows");
		assert_equal(true, !shown.picker->row_bounds(0).is_empty() && shown.picker->row_bounds(2).is_empty(),
		             "two rows are shown");

		frame.key(platform::keys::DOWN);
		assert_equal(1, model.selection().first, "Down moves the choice through the rows from the box");
		frame.key(platform::keys::DOWN);
		assert_equal(1, model.selection().first, "and stops at the last");
		frame.key(platform::keys::UP);
		frame.key(platform::keys::UP);
		assert_equal(0, model.selection().first, "Up moves it back, and stops at the first");

		// Enter with a row chosen commits it.
		frame.key(platform::keys::RETURN);
		assert_equal(true, frame.closed && !frame.canceled, "Enter opens the file chosen");
		assert_equal(true, shown.picker->accepted(), "which is the answer");
		assert_equal(true, model.chosen_files().size() == 1 && model.chosen_files().front() == tree.file("photo.png"),
		             "it is the first that matched");
		ui::remember_picker_folder(ui::picker_kind::open_files, {});
	}

	void should_open_a_folder_by_enter_and_a_double_click_and_leave_it_by_backspace()
	{
		const temp_tree tree;
		const shown_picker shown(tree, ui::picker_kind::open_files);
		auto& frame = *shown.frame;
		auto& model = shown.picker->model();

		// Typing the start of a folder's name and pressing Enter opens it.
		frame.type("alp");
		assert_equal_strict("alpha", names_of(model), "the folder matches");
		frame.key(platform::keys::RETURN);
		settle(model);
		assert_equal(true, model.folder() == tree.folder("alpha") && !frame.closed,
		             "Enter opens a folder rather than the dialog");
		assert_equal_strict(std::string(tree.folder("alpha").text().sv()), shown.edit(0)->text(), "the path follows");
		assert_equal_strict("", shown.edit(1)->text(), "and the filter box is clear");

		// With the box empty, Backspace has nothing to delete, so it leaves the folder.
		frame.key(platform::keys::BACK);
		settle(model);
		assert_equal(true, model.folder() == tree.root(), "Backspace in an empty box goes up");
		assert_equal(0, model.selection().first, "and selects the folder it left");

		// So does Alt+Up, wherever the keyboard is.
		model.navigate(tree.folder("beta"));
		settle(model);
		frame.key(platform::keys::UP, with_alt());
		settle(model);
		assert_equal(true, model.folder() == tree.root(), "Alt+Up goes up");

		// A double-click on a folder opens it, and Backspace in the list goes up.
		frame.double_click(shown.row(1));
		settle(model);
		assert_equal(true, model.folder() == tree.folder("beta"), "a double-click opens the folder under it");
		shown.list(1)->focus();
		frame.key(platform::keys::BACK);
		settle(model);
		assert_equal(true, model.folder() == tree.root(), "Backspace in the list goes up");

		// A double-click on a file opens it.
		frame.double_click(shown.row(3));
		assert_equal(true, frame.closed && !frame.canceled, "a double-click on a file opens it");
		assert_equal(true, model.chosen_files().front() == tree.file("notes.txt"), "the one under it");
		ui::remember_picker_folder(ui::picker_kind::open_files, {});
	}

	void should_move_through_the_rows_by_the_keys_and_select_a_run_where_many_are_wanted()
	{
		const temp_tree tree;
		const shown_picker shown(tree, ui::picker_kind::open_files, {}, true);
		auto& frame = *shown.frame;
		const auto& model = shown.picker->model();

		shown.list(1)->focus();
		frame.key(platform::keys::DOWN);
		assert_equal(0, model.selection().first, "Down from nothing is the first row");
		frame.key(platform::keys::END);
		assert_equal(6, model.selection().first, "End is the last");
		frame.key(platform::keys::HOME);
		assert_equal(0, model.selection().first, "Home is the first");
		frame.key(platform::keys::NEXT);
		assert_equal(true, model.selection().first > 0, "Page Down goes down a page");
		frame.key(platform::keys::HOME);

		// Shift extends the run from where it began, and Ctrl+A takes every row.
		frame.key(platform::keys::DOWN);
		frame.key(platform::keys::DOWN, with_shift());
		frame.key(platform::keys::DOWN, with_shift());
		assert_equal(1, model.selection().first, "a run is from where it began");
		assert_equal(3, model.selection().second, "to where it reached");

		frame.key(U'A', with_control());
		assert_equal(true, model.selection().first == 0 && model.selection().second == 6, "Ctrl+A selects every row");
		frame.key(platform::keys::RETURN);
		assert_equal(true, frame.closed, "Enter opens them");
		assert_equal(4, static_cast<int>(model.chosen_files().size()), "the files among them");

		// Where one is asked for, Shift selects no run.
		const shown_picker single(tree, ui::picker_kind::open_files);
		single.list(1)->focus();
		single.frame->key(platform::keys::DOWN);
		single.frame->key(platform::keys::DOWN, with_shift());
		assert_equal(true,
		             single.picker->model().selection().first == 1 && single.picker->model().selection().second == 1,
		             "one row is selected where one is wanted");
		ui::remember_picker_folder(ui::picker_kind::open_files, {});
	}

	void should_cancel_on_escape_and_by_the_cancel_button()
	{
		const temp_tree tree;
		{
			const shown_picker shown(tree, ui::picker_kind::open_files);
			shown.frame->key(platform::keys::ESCAPE);
			assert_equal(true, shown.frame->closed && shown.frame->canceled, "Escape cancels");
			assert_equal(false, shown.picker->accepted(), "with no answer");
		}
		{
			const shown_picker shown(tree, ui::picker_kind::open_files);
			shown.list(1)->focus();
			shown.frame->key(platform::keys::ESCAPE);
			assert_equal(true, shown.frame->closed && shown.frame->canceled, "Escape cancels from the list too");
		}
		{
			const shown_picker shown(tree, ui::picker_kind::open_files);
			shown.frame->click(button_called(shown.picker, "&Cancel")->frame_bounds().center());
			assert_equal(true, shown.frame->closed && shown.frame->canceled && !shown.picker->accepted(),
			             "the Cancel button cancels");
		}
	}

	void should_go_to_the_path_typed_and_to_the_places_clicked()
	{
		const temp_tree tree;
		const shown_picker shown(tree, ui::picker_kind::folder);
		auto& frame = *shown.frame;
		auto& model = shown.picker->model();

		shown.edit(0)->focus();
		frame.type(tree.text("alpha"));
		assert_equal(true, model.folder() == tree.root(), "typing in the path goes nowhere");
		frame.key(platform::keys::RETURN);
		settle(model);
		assert_equal(true, model.folder() == tree.folder("alpha") && !frame.closed, "Enter goes to the path typed");

		shown.edit(0)->focus();
		frame.type(tree.text("absent"));
		frame.key(platform::keys::RETURN);
		settle(model);
		assert_equal(true, model.folder() == tree.folder("alpha"), "a path that is not there goes nowhere");
		assert_equal(true, says(shown.picker, "was not found"), "and says so");

		// The places are chosen from their list.
		wait_for([&model] { return !model.places().empty(); }, "the places arrived");
		shown.list(0)->focus();
		frame.key(platform::keys::DOWN);
		frame.key(platform::keys::RETURN);
		settle(model);
		assert_equal(true, model.folder() == model.places().front().folder,
		             "Enter goes to the place chosen in the list");

		// The Up button goes up, where there is a folder above.
		const auto up = button_called(shown.picker, "&Up");
		assert_equal(model.can_go_up(), up->enabled, "the button says whether the folder has one above it");
		if (model.can_go_up())
		{
			frame.click(up->frame_bounds().center());
			settle(model);
			assert_equal(true, model.folder() == model.places().front().folder.parent(), "the Up button goes up");
		}
	}

	void should_ask_before_it_replaces_a_file_and_save_only_when_told_to()
	{
		const temp_tree tree;
		std::vector<std::string> asked;
		auto agree = false;
		ui::picker_services services;
		services.confirm_replace = [&](const ui::frame_ptr&, const std::string& name)
		{
			asked.push_back(name);
			return agree;
		};
		const shown_picker shown(tree, ui::picker_kind::save_file, {{"Pictures", "*.png"}}, false, "photo.png",
		                         std::move(services));
		auto& frame = *shown.frame;

		// Enter in the name field presses the dialog's own button.
		frame.key(platform::keys::RETURN);
		assert_equal(1, static_cast<int>(asked.size()), "the name of a file that is there is asked about");
		assert_equal_strict("photo.png", asked.front(), "it is the file asked about");
		assert_equal(false, frame.closed, "and the dialog stays open while the answer is no");

		agree = true;
		frame.key(platform::keys::RETURN);
		assert_equal(2, static_cast<int>(asked.size()), "it asks again");
		assert_equal(true, frame.closed && !frame.canceled && shown.picker->accepted(),
		             "and saves once the answer is yes");
		assert_equal(true, shown.picker->model().chosen_files().front() == tree.file("photo.png"),
		             "over the file asked about");
		ui::remember_picker_folder(ui::picker_kind::save_file, {});
	}

	void should_save_a_new_name_without_asking()
	{
		const temp_tree tree;
		auto asked = false;
		ui::picker_services services;
		services.confirm_replace = [&asked](const ui::frame_ptr&, const std::string&)
		{
			asked = true;
			return false;
		};
		const shown_picker shown(tree, ui::picker_kind::save_file, {{"Pictures", "*.png"}}, false, "",
		                         std::move(services));

		shown.frame->key(platform::keys::RETURN);
		assert_equal(false, shown.frame->closed, "an empty name saves nothing");
		assert_equal(true, says(shown.picker, platform::text().picker_type_name.sv()), "and says why");
		shown.frame->type("fresh");
		shown.frame->key(platform::keys::RETURN);
		assert_equal(true, shown.frame->closed && !shown.frame->canceled, "a name that is new is saved");
		assert_equal(false, asked, "without asking");
		assert_equal(true, shown.picker->model().chosen_files().front() == tree.file("fresh.png"),
		             "with the type's extension");
		ui::remember_picker_folder(ui::picker_kind::save_file, {});
	}

	void should_choose_the_type_from_a_menu()
	{
		const temp_tree tree;
		const shown_picker shown(tree, ui::picker_kind::open_files, {{"Images", "*.png"}, {"Text & more", "*.txt"}});
		auto& frame = *shown.frame;

		const auto type = button_called(shown.picker, "Images");
		assert_equal(true, type && type->enabled, "the type is a button where there are types to choose");
		frame.click(type->frame_bounds().center());
		assert_equal(1, static_cast<int>(frame.menus.size()), "it opens a menu");
		assert_equal(2, static_cast<int>(frame.menus.front().size()), "of the types");
		assert_equal_strict("Images", frame.menus.front()[0]->text, "named as they were given");
		assert_equal_strict("Text && more", frame.menus.front()[1]->text, "with an & made plain");
		assert_equal(true, frame.menus.front()[0]->checked && !frame.menus.front()[1]->checked,
		             "the one in use is checked");

		frame.menus.front()[1]->invoke();
		assert_equal(1, static_cast<int>(shown.picker->model().filter_index()), "a type chosen is the type");
		assert_equal_strict("alpha,beta,empty,notes.txt", names_of(shown.picker->model()), "and its files are shown");
		assert_equal(true, button_called(shown.picker, "Text && more") != nullptr, "the button names it");

		// With one type there is none to choose.
		const shown_picker plain(tree, ui::picker_kind::open_files);
		const auto all = button_called(plain.picker, std::string(platform::text().picker_all_files.sv()));
		assert_equal(true, all && !all->enabled, "one type is not a choice");
	}

	///////////////////////////////////////////////////////////////////////////////////////////////
	// Showing it, and installing it
	///////////////////////////////////////////////////////////////////////////////////////////////

	void should_show_a_picker_over_a_frame_and_give_back_what_was_chosen()
	{
		const temp_tree tree;
		const auto parent = std::make_shared<parent_frame>();
		const ui::picker_services services;

		// Cancelled, it leaves what it was given as it was.
		parent->script = [](test_dialog& frame)
		{
			settle(picker_of(frame)->model());
			frame.key(platform::keys::ESCAPE);
		};
		auto folder = tree.folder("beta");
		assert_equal(false, ui::pick_folder(parent, folder, "Choose", services), "a cancelled picker answers false");
		assert_equal(true, folder == tree.folder("beta"), "and leaves the folder as it was");
		assert_equal_strict("Choose", parent->dialog->title(), "the title it was given is the window's");
		assert_equal(0, parent->disabled, "the window under it is enabled again");
		assert_equal(true, parent->dialog->destroyed, "and the dialog's window is gone");

		// The title is the system's own where none is given.
		parent->script = [](test_dialog& frame)
		{
			frame.key(platform::keys::ESCAPE);
		};
		assert_equal(false, ui::pick_folder(parent, folder, {}, services), "cancelled again");
		assert_equal_strict(std::string(platform::text().select_folder.sv()), parent->dialog->title(),
		                    "the folder picker's own title");
		std::vector<core::file_path> none;
		assert_equal(false, ui::pick_open_paths(parent, none, {}, true, {}, services), "an open is cancelled");
		assert_equal_strict(std::string(platform::text().picker_open_files.sv()), parent->dialog->title(),
		                    "an open of several has its own");
		assert_equal(0, static_cast<int>(none.size()), "and has chosen nothing");

		// It starts in the folder it is given, and answers with the one chosen.
		parent->script = [&tree](test_dialog& frame)
		{
			const auto picker = picker_of(frame);
			settle(picker->model());
			assert_equal(true, picker->model().folder() == tree.folder("beta"),
			             "the picker starts where it was asked to");
			frame.key(platform::keys::RETURN);
		};
		assert_equal(true, ui::pick_folder(parent, folder, "Choose", services), "a folder is chosen");
		assert_equal(true, folder == tree.folder("beta"), "the folder it was in");

		std::vector<core::file_path> files = {tree.file("photo.png")};
		parent->script = [](test_dialog& frame)
		{
			settle(picker_of(frame)->model());
			frame.type("zebra");
			frame.key(platform::keys::RETURN);
		};
		assert_equal(true, ui::pick_open_paths(parent, files, {}, false, "Open", services), "a file is opened");
		assert_equal(true, files.size() == 1 && files.front() == tree.file("Zebra.PNG"), "the one typed for");

		auto file = tree.file("photo.png");
		parent->script = [](test_dialog& frame)
		{
			const auto picker = picker_of(frame);
			settle(picker->model());
			assert_equal_strict("photo.png", picker->model().name(), "a save starts with the name it was given");
			frame.key(platform::keys::ESCAPE);
		};
		assert_equal(false, ui::pick_save_path(parent, file, {{"Pictures", "*.png"}}, {}, services),
		             "a save can be cancelled");
		assert_equal(true, file == tree.file("photo.png"), "and leaves the path as it was");
		assert_equal_strict(std::string(platform::text().picker_save_file.sv()), parent->dialog->title(),
		                    "the save's own title");

		// A dialog that cannot be made is one the user did not agree to.
		parent->refuse = true;
		assert_equal(false, ui::pick_folder(parent, folder, "Choose", services), "no dialog is no answer");
		assert_equal(0, parent->disabled, "and the window is left enabled");
		assert_equal(false, ui::pick_folder(nullptr, folder, "Choose", services), "nor is no window to show it over");
		ui::remember_picker_folder(ui::picker_kind::folder, {});
		ui::remember_picker_folder(ui::picker_kind::open_files, {});
		ui::remember_picker_folder(ui::picker_kind::save_file, {});
	}

#ifndef _WIN32
	// Windows' own pickers answer there, so this is not run where the prompt would put one on screen.
	void should_answer_the_platform_s_prompts_with_the_drawn_pickers()
	{
		const temp_tree tree;
		const auto parent = std::make_shared<parent_frame>();
		platform::window* named = nullptr;
		ui::install_file_pickers([&](platform::window* owner) -> ui::frame_ptr
		{
			named = owner;
			return parent;
		});
		const core::scope_exit remove([] { platform::set_file_pickers({}); });

		parent->script = [](test_dialog& frame)
		{
			settle(picker_of(frame)->model());
			frame.key(platform::keys::RETURN);
		};

		auto folder = tree.folder("alpha");
		assert_equal(true, platform::browse_for_folder(folder), "the platform's folder picker is the drawn one");
		assert_equal(true, folder == tree.folder("alpha") && named == nullptr, "over the window the application has");

		int placeholder = 0;
		auto* const owner = reinterpret_cast<platform::window*>(&placeholder);
		assert_equal(true, platform::browse_for_folder(owner, folder, "Here"), "and over the window a prompt names");
		assert_equal(true, named == owner, "which the drawn picker is told of");
		assert_equal_strict("Here", parent->dialog->title(), "and the title");

		// With no window to show it over, the prompt is not available.
		ui::install_file_pickers([](platform::window*) -> ui::frame_ptr { return nullptr; });
		assert_equal(false, platform::browse_for_folder(folder),
		             "a prompt with no window to show it over is unavailable");
		ui::remember_picker_folder(ui::picker_kind::folder, {});
	}
#endif
}

void register_ui_file_picker_tests(test_registry& tests)
{
	tests.add("Should resolve what is typed in the path field"s, should_resolve_what_is_typed_in_the_path_field);
	tests.add("Should sort folders first then by the column"s, should_sort_folders_first_then_by_the_column);
	tests.add("Should list the folder it starts in off the UI thread"s,
	          should_list_the_folder_it_starts_in_off_the_ui_thread);
	tests.add("Should start in the first folder that is there"s, should_start_in_the_first_folder_that_is_there);
	tests.add("Should offer the places that are there"s, should_offer_the_places_that_are_there);
	tests.add("Should drop the answer to an older visit"s, should_drop_the_answer_to_an_older_visit);
	tests.add("Should say when a folder cannot be read"s, should_say_when_a_folder_cannot_be_read);
	tests.add("Should go up with the folder left selected"s, should_go_up_with_the_folder_left_selected);
	tests.add("Should narrow the rows to the words typed"s, should_narrow_the_rows_to_the_words_typed);
	tests.add("Should show the files of the type chosen"s, should_show_the_files_of_the_type_chosen);
	tests.add("Should list folders alone to choose a folder"s, should_list_folders_alone_to_choose_a_folder);
	tests.add("Should choose the files selected to open"s, should_choose_the_files_selected_to_open);
	tests.add("Should take a path typed as a folder a file or nothing"s,
	          should_take_a_path_typed_as_a_folder_a_file_or_nothing);
	tests.add("Should save under the name typed"s, should_save_under_the_name_typed);
	tests.add("Should sort the rows by the column clicked and keep the row selected"s,
	          should_sort_the_rows_by_the_column_clicked_and_keep_the_row_selected);
	tests.add("Should remember where each kind was last used"s, should_remember_where_each_kind_was_last_used);
	tests.add("Should make every control part of the tree"s, should_make_every_control_part_of_the_tree);
	tests.add("Should scroll the rows only once one is cut off"s, should_scroll_the_rows_only_once_one_is_cut_off);
	tests.add("Should narrow the list as the filter box is typed in"s,
	          should_narrow_the_list_as_the_filter_box_is_typed_in);
	tests.add("Should open a folder by Enter and a double-click and leave it by Backspace"s,
	          should_open_a_folder_by_enter_and_a_double_click_and_leave_it_by_backspace);
	tests.add("Should move through the rows by the keys and select a run where many are wanted"s,
	          should_move_through_the_rows_by_the_keys_and_select_a_run_where_many_are_wanted);
	tests.add("Should cancel on Escape and by the Cancel button"s, should_cancel_on_escape_and_by_the_cancel_button);
	tests.add("Should go to the path typed and to the places clicked"s,
	          should_go_to_the_path_typed_and_to_the_places_clicked);
	tests.add("Should ask before it replaces a file and save only when told to"s,
	          should_ask_before_it_replaces_a_file_and_save_only_when_told_to);
	tests.add("Should save a new name without asking"s, should_save_a_new_name_without_asking);
	tests.add("Should choose the type from a menu"s, should_choose_the_type_from_a_menu);
	tests.add("Should show a picker over a frame and give back what was chosen"s,
	          should_show_a_picker_over_a_frame_and_give_back_what_was_chosen);
#ifndef _WIN32
	tests.add("Should answer the platform's prompts with the drawn pickers"s,
	          should_answer_the_platform_s_prompts_with_the_drawn_pickers);
#endif
}
