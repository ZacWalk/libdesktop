// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The file picker's model - where it is, what it lists, the type and text that narrow the rows, what is
// selected and what committing makes of it - and how it reads the system: folders on the worker pool, never the UI
// thread.

#include "file_picker.h"

#include <array>

namespace
{
	constexpr char path_separator = core::preferred_path_sep;

	std::vector<std::string> split_patterns(const std::string_view extensions)
	{
		std::vector<std::string> result;
		for (const auto part : core::split(extensions, false, [](const char c) { return c == ';'; }))
		{
			const auto pattern = core::trim(part);
			if (!pattern.empty()) result.emplace_back(pattern);
		}
		return result;
	}

	// The first filter with a pattern naming the extension of name - "*.png" for "a.png" - or the first filter.
	size_t filter_for_name(const std::vector<std::vector<std::string>>& patterns, const std::string_view name)
	{
		const auto dot = core::find_ext(name);
		if (dot >= name.size()) return 0;

		const auto extension = name.substr(dot + 1);
		for (size_t i = 0; i < patterns.size(); ++i)
		{
			for (const auto& pattern : patterns[i])
			{
				if (pattern.size() > 2 && pattern.starts_with("*.") &&
				    core::icmp(std::string_view(pattern).substr(2), extension) == 0)
					return i;
			}
		}

		return 0;
	}

	// A save's name that is a path instead: it has a folder in it, or leads from the home folder.
	bool names_a_path(const std::string_view name)
	{
		return name.front() == '~' || core::is_path(name) || name.find_first_of("/\\") != std::string_view::npos;
	}

	std::array<core::folder_path, 3>& remembered_folders()
	{
		static std::array<core::folder_path, 3> folders;
		return folders;
	}

	// The wildcard characters, which a pattern's extension must not hold to be one a file can be given.
	bool is_plain_extension(const std::string_view extension)
	{
		return !extension.empty() && extension.find_first_of("*?") == std::string_view::npos;
	}

	void list_into(const core::folder_path folder, ui::picker_location& location)
	{
		const auto contents = platform::iterate_file_items(folder, false);
		location.listed = contents.success;
		if (!contents.success) return;

		location.entries.reserve(contents.folders.size() + contents.files.size());
		for (const auto& f : contents.folders)
			location.entries.push_back({std::string(f.name.sv()), true, 0, f.attributes.modified, {}, {}});
		for (const auto& f : contents.files)
			location.entries.push_back(
				{std::string(f.name.sv()), false, f.attributes.size, f.attributes.modified, {}, {}});

		ui::sort_picker_entries(location.entries, 0, true);
		location.sorted_column = 0;
		location.sorted_ascending = true;
	}

	ui::picker_location read_system_location(const std::string& path)
	{
		ui::picker_location result;
		// A path that is not whole is nothing there, and a folder_path would insist on one.
		if (!core::is_path(path) && !core::folder_path::is_drive(path)) return result;

		const core::folder_path folder(path);
		if (platform::is_directory(folder))
		{
			result.type = ui::picker_location::kind::folder;
			result.folder = folder;
			list_into(folder, result);
			return result;
		}

		const core::file_path file(path);
		const auto parent = file.folder();
		result.name = std::string(file.name().sv());

		if (platform::exists(file))
		{
			result.type = ui::picker_location::kind::file;
			result.folder = parent;
			list_into(parent, result);
		}
		else if (!parent.is_empty() && platform::is_directory(parent))
		{
			result.folder = parent;
		}

		return result;
	}

	std::vector<ui::picker_place> read_system_places()
	{
		const auto& text = platform::text();
		std::vector<ui::picker_place> places;

		const auto add = [&places](const std::string_view label, const platform::known_folder known)
		{
			const auto folder = platform::known_path(known);
			if (!folder.is_empty() && platform::is_directory(folder)) places.push_back({std::string(label), folder});
		};

		add(text.picker_place_home.sv(), platform::known_folder::home);
		add(text.picker_place_desktop.sv(), platform::known_folder::desktop);
		add(text.picker_place_documents.sv(), platform::known_folder::documents);
		add(text.picker_place_downloads.sv(), platform::known_folder::downloads);
		add(text.picker_place_pictures.sv(), platform::known_folder::pictures);
		add(text.picker_place_videos.sv(), platform::known_folder::video);
		add(text.picker_place_music.sv(), platform::known_folder::music);

		for (const auto& drive : platform::scan_drives())
		{
			if (!core::is_path(drive.name)) continue;
			const auto label = drive.vol_name.empty() ? drive.name : std::format("{} ({})", drive.vol_name, drive.name);
			places.push_back({label, core::folder_path(drive.name)});
		}

		return places;
	}
}

ui::picker_io ui::system_picker_io()
{
	picker_io io;

	io.read_location = [](std::string path, std::function<void(picker_location)> done)
	{
		platform::run_async([path = std::move(path), done = std::move(done)]
		{
			auto location = read_system_location(path);
			platform::run_ui([done, location = std::move(location)]() mutable { done(std::move(location)); });
		});
	};

	io.read_places = [](std::function<void(std::vector<picker_place>)> done)
	{
		platform::run_async([done = std::move(done)]
		{
			auto places = read_system_places();
			platform::run_ui([done, places = std::move(places)]() mutable { done(std::move(places)); });
		});
	};

	return io;
}

void ui::sort_picker_entries(std::vector<picker_entry>& entries, const int column, const bool ascending)
{
	const auto before = [column, ascending](const picker_entry& a, const picker_entry& b)
	{
		if (a.is_folder != b.is_folder) return a.is_folder;

		auto order = 0;
		if (column == 0) order = core::icmp_natural(a.name, b.name);
		else if (column == 1 && !a.is_folder) order = a.size < b.size ? -1 : a.size > b.size ? 1 : 0;
		else if (column == 2) order = a.modified < b.modified ? -1 : a.modified > b.modified ? 1 : 0;
		if (!ascending) order = -order;
		if (order != 0) return order < 0;

		// What ties on the column reads in name order, so a listing is the same whichever way it arrived.
		const auto by_name = core::icmp_natural(a.name, b.name);
		return by_name != 0 ? by_name < 0 : a.name < b.name;
	};

	std::ranges::stable_sort(entries, before);
}

std::string ui::picker_resolve_path(std::string_view text, const core::folder_path base, const core::folder_path home)
{
	text = core::trim(text);
	if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'') && text.back() == text.front())
		text = core::trim(text.substr(1, text.size() - 2));
	if (text.empty()) return {};

	std::string full;
	if (text.front() == '~' && (text.size() == 1 || core::is_path_sep(text[1])))
	{
		if (home.is_empty()) return {};
		full = std::string(home.text().sv());
		full.append(text.substr(1));
	}
	else if (core::is_path(text))
	{
		full = text;
	}
	else if (core::folder_path::is_drive(text))
	{
		full = text;
		if (full.size() == 2) full += path_separator;
	}
	else
	{
		if (base.is_empty()) return {};
		full = std::string(base.text().sv());
		full += path_separator;
		full.append(text);
	}

	// The root - "/", "C:\" or "\\server\share" - is kept as it is, and . and .. fold away beneath it.
	size_t root = 0;
	if constexpr (core::windows_path_semantics)
	{
		if (full.size() >= 2 && full[1] == ':')
		{
			root = full.size() >= 3 && core::is_path_sep(full[2]) ? 3 : 2;
		}
		else if (full.size() >= 3 && core::is_path_sep(full[0]) && core::is_path_sep(full[1]))
		{
			size_t i = 2;
			for (auto part = 0; part < 2; ++part)
			{
				while (i < full.size() && !core::is_path_sep(full[i])) ++i;
				if (part == 0 && i < full.size()) ++i;
			}
			root = i;
		}
	}
	else if (!full.empty() && full.front() == '/')
	{
		root = 1;
	}

	const std::string_view rest = std::string_view(full).substr(root);
	std::vector<std::string_view> parts;
	for (size_t i = 0; i < rest.size();)
	{
		while (i < rest.size() && core::is_path_sep(rest[i])) ++i;
		const auto start = i;
		while (i < rest.size() && !core::is_path_sep(rest[i])) ++i;
		if (i == start) break;

		const auto part = rest.substr(start, i - start);
		if (part == ".") continue;
		if (part == "..")
		{
			if (!parts.empty()) parts.pop_back();
			continue;
		}

		parts.push_back(part);
	}

	std::string result(full.substr(0, root));
	for (size_t i = 0; i < parts.size(); ++i)
	{
		if (i > 0 || (!result.empty() && !core::is_path_sep(result.back()))) result += path_separator;
		result.append(parts[i]);
	}

	return result;
}

core::folder_path ui::remembered_picker_folder(const picker_kind kind)
{
	return remembered_folders()[static_cast<size_t>(kind)];
}

void ui::remember_picker_folder(const picker_kind kind, const core::folder_path folder)
{
	remembered_folders()[static_cast<size_t>(kind)] = folder;
}

std::vector<core::folder_path> ui::picker_start_folders(const picker_kind kind, const core::folder_path requested)
{
	std::vector<core::folder_path> result;
	if (!requested.is_empty())
	{
		result.push_back(requested);
		// A folder the user typed that is not there starts at the nearest one that is.
		result.push_back(requested.parent());
	}

	result.push_back(remembered_picker_folder(kind));
	result.push_back(platform::known_path(platform::known_folder::pictures));
	result.push_back(platform::known_path(platform::known_folder::home));
	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The model
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::picker_model::picker_model(picker_options options, picker_io io) : _options(std::move(options)), _io(std::move(io))
{
	_filters = _options.filters;

	// Every file, where none is named. Folders take no filter.
	if (_filters.empty() && _options.kind != picker_kind::folder)
		_filters.push_back({std::string(platform::text().picker_all_files.sv()), "*.*"});

	for (const auto& filter : _filters) _patterns.push_back(split_patterns(filter.extensions));

	_name = _options.name;
	// A save opens on the type its suggested name has, as the system's own does.
	if (_options.kind == picker_kind::save_file) _filter_index = filter_for_name(_patterns, _name);
}

void ui::picker_model::start()
{
	_candidates = _options.start;
	_next_candidate = 0;
	_starting = true;

	if (_io.read_places)
	{
		_io.read_places([weak = weak_from_this()](std::vector<picker_place> places)
		{
			const auto self = weak.lock();
			if (!self) return;
			self->_places = std::move(places);
			self->notify();
		});
	}

	start_next();
}

void ui::picker_model::start_next()
{
	while (_next_candidate < _candidates.size())
	{
		const auto candidate = _candidates[_next_candidate++];
		if (candidate.is_empty()) continue;
		begin_load(std::string(candidate.text().sv()), false);
		return;
	}

	_starting = false;
	_loading = false;
	notify();
}

bool ui::picker_model::can_go_up() const
{
	return !_folder.is_empty() && _folder.parent() != _folder;
}

void ui::picker_model::navigate(const core::folder_path folder)
{
	navigate_to(folder, {});
}

void ui::picker_model::navigate_to(const core::folder_path folder, std::string reveal)
{
	if (folder.is_empty()) return;
	_starting = false;
	_reveal = std::move(reveal);
	begin_load(std::string(folder.text().sv()), false);
}

void ui::picker_model::navigate_text(const std::string_view text)
{
	_starting = false;
	const auto path = picker_resolve_path(text, _folder, _options.home);

	if (path.empty())
	{
		_problem = picker_problem::not_found;
		_problem_path = std::string(core::trim(text));
		notify();
		return;
	}

	_reveal.clear();
	begin_load(path, true);
}

void ui::picker_model::up()
{
	if (!can_go_up()) return;
	navigate_to(_folder.parent(), std::string(_folder.name().sv()));
}

void ui::picker_model::begin_load(const std::string& path, const bool typed)
{
	// A visit that is not this one is stale by the time it answers, and is dropped.
	const auto generation = ++_generation;
	_loading = true;
	_problem = picker_problem::none;
	_problem_path.clear();
	notify();

	if (!_io.read_location)
	{
		fail(picker_problem::cannot_read, path);
		return;
	}

	_io.read_location(path, [weak = weak_from_this(), generation, typed, path](picker_location location)
	{
		const auto self = weak.lock();
		if (self && self->_generation == generation) self->arrived(std::move(location), typed, path);
	});
}

void ui::picker_model::arrived(picker_location location, const bool typed, const std::string& path)
{
	_loading = false;

	switch (location.type)
	{
	case picker_location::kind::folder:
	{
		if (!location.listed)
		{
			fail(picker_problem::cannot_read, path);
			return;
		}

		_starting = false;
		show(std::move(location));
		return;
	}
	case picker_location::kind::file:
	{
		const auto file = location.folder.combine_file(location.name);
		_starting = false;
		show(std::move(location));
		if (!typed) return;

		// A path the user typed names the file they want, so it is not asked for again.
		if (_options.kind == picker_kind::open_files)
		{
			_chosen_files = {file};
			finish_chosen();
		}
		else if (_options.kind == picker_kind::save_file)
		{
			_name = std::string(file.name().sv());
			_pending_name = _name;
			_pending_file = file;
			finish(picker_outcome::confirm_overwrite);
		}

		return;
	}
	case picker_location::kind::missing:
	{
		// A new file typed into a folder that is there is a file to save.
		if (typed && _options.kind == picker_kind::save_file && !location.folder.is_empty() &&
		    platform::is_valid_file_name(location.name))
		{
			_starting = false;
			_chosen_files = {location.folder.combine_file(location.name)};
			finish_chosen();
			return;
		}

		fail(picker_problem::not_found, path);
		return;
	}
	}
}

void ui::picker_model::fail(const picker_problem problem, std::string path)
{
	_loading = false;
	_problem = problem;
	_problem_path = std::move(path);

	// A folder it was to start in that is not there: the next.
	if (_starting)
	{
		start_next();
		return;
	}

	notify();
}

void ui::picker_model::show(picker_location location)
{
	_folder = location.folder;
	_all = std::move(location.entries);

	for (auto& entry : _all)
	{
		entry.size_text = entry.is_folder ? std::string{} : platform::format_size(core::file_size(entry.size));
		entry.modified_text = entry.modified == 0
		                          ? std::string{}
		                          : platform::format_date_time(platform::utc_to_local(core::date_t(entry.modified)));
	}

	if (location.sorted_column != _sort_column || location.sorted_ascending != _sort_ascending)
		sort_picker_entries(_all, _sort_column, _sort_ascending);

	_filter_text.clear();
	_filter_words.clear();
	_problem = picker_problem::none;
	_problem_path.clear();
	rebuild_shown();

	// Going up leaves the folder just left selected, where it is among the rows.
	if (!_reveal.empty())
	{
		for (size_t i = 0; i < _shown.size(); ++i)
		{
			if (_all[_shown[i]].name == _reveal)
			{
				set_selection(static_cast<int>(i), static_cast<int>(i));
				break;
			}
		}

		_reveal.clear();
	}

	notify();
}

bool ui::picker_model::matches_type(const std::string_view name) const
{
	if (_filter_index >= _patterns.size() || _patterns[_filter_index].empty()) return true;

	return std::ranges::any_of(_patterns[_filter_index], [name](const std::string& pattern)
	{ return pattern == "*" || pattern == "*.*" || core::wildcard_icmp(name, pattern); });
}

void ui::picker_model::rebuild_shown()
{
	_shown.clear();
	_shown.reserve(_all.size());

	for (size_t i = 0; i < _all.size(); ++i)
	{
		const auto& entry = _all[i];

		// A folder is chosen from its parent, so its files are no use; a file's type is the filter's to judge.
		if (_options.kind == picker_kind::folder ? !entry.is_folder : (!entry.is_folder && !matches_type(entry.name)))
			continue;

		if (!std::ranges::all_of(_filter_words, [&entry](const std::string& word)
		{ return core::ifind(entry.name, word) != std::string_view::npos; }))
			continue;

		_shown.push_back(i);
	}

	++_version;
	_selection_first = _selection_last = -1;
}

size_t ui::picker_model::shown_folders() const
{
	return static_cast<size_t>(std::ranges::count_if(_shown, [this](const size_t i) { return _all[i].is_folder; }));
}

void ui::picker_model::set_filter_text(std::string text)
{
	if (text == _filter_text) return;
	_filter_text = std::move(text);

	_filter_words.clear();
	for (const auto word : core::split(_filter_text, false, [](const char c) { return c == ' ' || c == '\t'; }))
		_filter_words.emplace_back(word);

	rebuild_shown();
	select_first_match();
	notify();
}

// Typing narrows the rows and chooses the first that remains, as a search box over a list does, so Enter acts on it.
void ui::picker_model::select_first_match()
{
	if (!_filter_words.empty() && !_shown.empty()) set_selection(0, 0);
}

void ui::picker_model::select_filter(const size_t index)
{
	if (index >= _filters.size() || index == _filter_index) return;
	_filter_index = index;
	rebuild_shown();
	select_first_match();
	notify();
}

void ui::picker_model::sort(const int column, const bool ascending)
{
	if (column == _sort_column && ascending == _sort_ascending) return;

	// One row selected stays so through the new order.
	std::string kept;
	const auto selected = selected_entries();
	if (selected.size() == 1) kept = selected.front()->name;

	_sort_column = column;
	_sort_ascending = ascending;
	sort_picker_entries(_all, column, ascending);
	rebuild_shown();

	if (!kept.empty())
	{
		for (size_t i = 0; i < _shown.size(); ++i)
		{
			if (_all[_shown[i]].name == kept)
			{
				set_selection(static_cast<int>(i), static_cast<int>(i));
				break;
			}
		}
	}

	notify();
}

void ui::picker_model::set_selection(const int first, const int last)
{
	_selection_first = first;
	_selection_last = last;
}

void ui::picker_model::select_rows(int first, int last)
{
	const auto count = static_cast<int>(_shown.size());
	if (first < 0 || last < 0 || count == 0)
	{
		clear_selection();
		return;
	}

	first = std::min(first, count - 1);
	last = std::min(last, count - 1);
	if (first > last) std::swap(first, last);
	if (!allows_multiple()) first = last;

	set_selection(first, last);

	// A file selected where a save is named is the name to save as.
	if (_options.kind == picker_kind::save_file && first == last && !shown(static_cast<size_t>(first)).is_folder)
		_name = shown(static_cast<size_t>(first)).name;

	notify();
}

void ui::picker_model::clear_selection()
{
	if (_selection_first < 0) return;
	set_selection(-1, -1);
	notify();
}

std::vector<const ui::picker_entry*> ui::picker_model::selected_entries() const
{
	std::vector<const picker_entry*> result;
	if (_selection_first < 0) return result;

	for (auto i = _selection_first; i <= _selection_last && i < static_cast<int>(_shown.size()); ++i)
		result.push_back(&shown(static_cast<size_t>(i)));

	return result;
}

void ui::picker_model::set_name(std::string name)
{
	_name = std::move(name);
}

void ui::picker_model::activate_selection()
{
	const auto selected = selected_entries();
	if (selected.size() == 1 && selected.front()->is_folder)
	{
		navigate(_folder.combine(selected.front()->name));
		return;
	}

	commit();
}

void ui::picker_model::commit()
{
	switch (_options.kind)
	{
	case picker_kind::folder:
	{
		// A folder selected is the one chosen; with none selected it is the one the picker is in.
		const auto selected = selected_entries();
		_chosen_folder = selected.size() == 1 && selected.front()->is_folder ? _folder.combine(selected.front()->name)
		                                                                     : _folder;
		if (_chosen_folder.is_empty()) finish(picker_outcome::nothing_chosen);
		else finish_chosen();
		return;
	}
	case picker_kind::open_files:
	{
		std::vector<core::file_path> files;
		const picker_entry* folder = nullptr;

		for (const auto* entry : selected_entries())
		{
			if (!entry->is_folder) files.push_back(_folder.combine_file(entry->name));
			else if (!folder) folder = entry;
		}

		if (!files.empty())
		{
			if (!allows_multiple()) files.resize(1);
			_chosen_files = std::move(files);
			finish_chosen();
			return;
		}

		// Open on a folder opens the folder.
		if (folder)
		{
			navigate(_folder.combine(folder->name));
			return;
		}

		finish(picker_outcome::nothing_chosen);
		return;
	}
	case picker_kind::save_file: commit_name(); return;
	}
}

std::string ui::picker_model::with_default_extension(std::string name) const
{
	if (core::find_ext(name) < name.size() || name.ends_with('.')) return name;

	// The type chosen decides what a name without one is given; a type that is every file leaves it to the name the
	// save was suggested.
	std::string extension;
	if (_filter_index < _patterns.size())
	{
		for (const auto& pattern : _patterns[_filter_index])
		{
			if (pattern.starts_with("*.") && is_plain_extension(std::string_view(pattern).substr(2)))
			{
				extension = pattern.substr(2);
				break;
			}
		}
	}

	if (extension.empty())
	{
		const auto dot = core::find_ext(_options.name);
		if (dot < _options.name.size()) extension = _options.name.substr(dot + 1);
	}

	return extension.empty() ? name : name + "." + extension;
}

void ui::picker_model::commit_name()
{
	const auto typed = std::string(core::trim(_name));
	if (typed.empty() || _folder.is_empty())
	{
		finish(picker_outcome::nothing_chosen);
		return;
	}

	// A path in the name is the way to a file in another folder, as the path field takes it.
	if (names_a_path(typed))
	{
		navigate_text(typed);
		return;
	}

	if (!platform::is_valid_file_name(typed))
	{
		finish(picker_outcome::invalid_name);
		return;
	}

	// A name that is a folder opens it.
	if (platform::is_directory(_folder.combine(typed)))
	{
		navigate(_folder.combine(typed));
		return;
	}

	const auto name = with_default_extension(typed);
	const auto file = _folder.combine_file(name);

	if (platform::exists(file))
	{
		_pending_name = name;
		_pending_file = file;
		finish(picker_outcome::confirm_overwrite);
		return;
	}

	_chosen_files = {file};
	finish_chosen();
}

void ui::picker_model::accept_overwrite()
{
	if (_pending_file.is_empty()) return;
	_chosen_files = {_pending_file};
	_pending_file.clear();
	finish_chosen();
}

void ui::picker_model::finish_chosen()
{
	// The folder chosen is shown among the rows next time, so it is the folder holding it that is remembered.
	const auto where = _options.kind == picker_kind::folder ? _chosen_folder.parent() : _chosen_files.front().folder();
	remember_picker_folder(_options.kind, where);
	finish(picker_outcome::chosen);
}

void ui::picker_model::finish(const picker_outcome result)
{
	if (!outcome) return;
	const auto callback = outcome;
	callback(result);
}

void ui::picker_model::notify() const
{
	if (!changed) return;
	const auto callback = changed;
	callback();
}
