// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The file picker's dialog - the controls over the model, how a key or a double-click acts on them, the
// question asked before a file is replaced - and the entry points platform's prompts reach it through.

#include "file_picker.h"
#include "question.h"
#include "libdesktop/ui/list_selection.h"
#include "libdesktop/ui/views/list_view.h"
#include "controls_internal.h"
#include "libdesktop/ui/compose.h"

namespace
{
	// In logical units, which the window's scale makes pixels.
	constexpr core::sizei picker_size{860, 600};
	constexpr int edit_height = 34;
	constexpr int places_width = 176;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The list
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace ui
{
	// The list a picker shows its rows and its places in: a list_view that answers what a picker asks of one - Home
	// and End, Backspace to go up, a double-click that opens, text typed over it that goes to the filter box - and
	// selects a run of rows only where more than one may be chosen.
	class picker_list final : public list_view
	{
	public:
		std::function<void(bool activated)> on_selected;
		std::function<void()> on_activated;
		std::function<void()> on_up;
		std::function<void(std::string_view text)> on_typed;
		std::function<void(int column, bool ascending)> on_sorted;

		picker_list(const view_theme& theme, const bool ranges, const bool takes_typing) :
			list_view(theme), _ranges(ranges)
		{
			traits.typing = takes_typing;
			// The picker's text is the dialog's, whatever face the theme names.
			_list_face = render::font_face::dialog;
			_list_face_valid = true;
		}

		void set_rows(std::vector<list_item_ptr> rows)
		{
			_items = std::move(rows);
			_selected_item = nullptr;
			_selected_index = -1;
			_anchor_index = -1;
			_hover_item = nullptr;
			_scroll_offset.y = 0;
			layout_list();
			fit_extent();
		}

		// Another control, the filter box over the list, moves the selection too: it shows as the one the keyboard
		// is on while that control has the keyboard.
		void follow_keyboard(const bool following)
		{
			_following = following;
			show_as_focused();
		}

		void on_focus(const bool focused, const bool select_all) override
		{
			list_view::on_focus(focused, select_all);
			_held = focused;
			show_as_focused();
		}

		void paint(render::draw_context& dc, const bool focused) const override
		{
			list_view::paint(dc, focused || _following);
		}

		void scale_changed() override
		{
			list_view::scale_changed();
			fit_extent();
		}

		// Shows the rows from first to last selected, or none.
		void show_selection(const int first, const int last)
		{
			if (first < 0 || last < 0 || _items.empty())
			{
				if (!_selected_item) return;
				set_selected(-1);
				invalidate();
				return;
			}

			const auto range = selected_range();
			if (range.first == first && range.second == last) return;

			set_selected(last);
			_anchor_index = first;
			ensure_visible(_selected_item);
			invalidate();
		}

		// Where a row is, in the list's own pixels: scrolled as it is shown.
		core::recti row_rect(const size_t index) const
		{
			if (index >= _items.size()) return {};
			const auto row = _items[index]->bounds.offset(0, -_scroll_offset.y);
			const auto visible = core::recti(0, _header_height, _view_extent.cx, _view_extent.cy);
			return row.intersects(visible) ? row.crop(visible) : core::recti{};
		}

		core::recti row_frame_bounds(const size_t index) const
		{
			const auto row = row_rect(index);
			return row.is_empty() ? row : row.offset(origin());
		}

		int page_rows() const
		{
			const auto row = std::max(1, _font_extent.cy + _theme.padding_y * 2);
			return std::max(1, (_view_extent.cy - _header_height) / row);
		}

		int row_count() const { return static_cast<int>(_items.size()); }

		void on_placed(render::measure_context& mc) override
		{
			list_view::on_placed(mc);
			// The header is as tall as the face now measured.
			layout_list(mc);
			fit_extent();
		}

		bool on_key(const char32_t key, const platform::key_state keys) override
		{
			if (keys.alt)
			{
				if (key != platform::keys::UP) return false;
				if (on_up) on_up();
				return true;
			}

			if (keys.control)
			{
				if (key != U'A' || !_ranges || _items.empty()) return list_view::on_key(key, keys);
				set_selected(row_count() - 1);
				_anchor_index = 0;
				invalidate();
				if (on_selected) on_selected(false);
				return true;
			}

			if (key == platform::keys::BACK)
			{
				if (on_up) on_up();
				return true;
			}

			// A dialog's Escape is its own, unless the list is holding a column's drag.
			if (key == platform::keys::ESCAPE) return _column_drag.active() ? list_view::on_key(key, keys) : false;

			if (key == platform::keys::DOWN || key == platform::keys::UP)
			{
				navigate_next(key == platform::keys::DOWN, false, _ranges && keys.shift);
				return true;
			}

			if (key == platform::keys::HOME || key == platform::keys::END || key == platform::keys::PRIOR ||
			    key == platform::keys::NEXT)
			{
				move_to(step_list_cursor(selected_index(), row_count(), key, page_rows(), false), keys.shift);
				return true;
			}

			return list_view::on_key(key, keys);
		}

		bool on_text(const std::string_view text) override
		{
			if (!traits.typing || !on_typed) return false;
			on_typed(text);
			return true;
		}

		void on_pointer_down(const platform::pointer_event& e) override
		{
			auto press = e;
			if (!_ranges) press.keys.shift = false;
			list_view::on_pointer_down(press);
		}

		void on_double_click(const platform::pointer_event& e) override
		{
			if (e.loc.y < _header_height || column_divider_at(e.loc) >= 0)
			{
				list_view::on_double_click({.loc = e.loc, .keys = e.keys});
				return;
			}

			on_pointer_down({.loc = e.loc, .keys = e.keys});
			if (selection_from_point({e.loc.x, e.loc.y + _scroll_offset.y}) && on_activated) on_activated();
		}

		std::vector<command_ptr> context_commands(core::pointi /*loc*/) override { return {}; }

	protected:
		void on_item_selected(const list_item_ptr& /*item*/, const bool activated) override
		{
			if (on_selected) on_selected(activated);
		}

		void on_item_activated() override
		{
			if (on_activated) on_activated();
		}

		void on_sort_changed(const int column, const bool ascending) override
		{
			if (on_sorted) on_sorted(column, ascending);
		}

	private:
		// The selection is drawn as the keyboard's when the list has the focus or its follower does.
		void show_as_focused()
		{
			const auto shown = _held || _following;
			if (_focused == shown) return;
			_focused = shown;
			invalidate();
		}

		// list_view counts its header in the height it scrolls, so rows that fit would still scroll by a header's
		// height: what scrolls here is the rows alone.
		void fit_extent()
		{
			const auto end = _items.empty() ? _header_height + _theme.list_top_pad : _items.back()->bounds.bottom;
			_content_extent.cy = end - _header_height + _theme.list_scroll_pad;
			_scroll_offset.y = std::clamp(_scroll_offset.y, 0,
			                              std::max(0,
			                                       _content_extent.cy - std::max(0, _view_extent.cy - _header_height)));
			update_scrollbar();
		}

		// The cursor to row `to`, extending the run from where it started when asked to.
		void move_to(const int to, const bool extend)
		{
			if (to < 0) return;
			const auto anchor = extend && _ranges && _anchor_index >= 0 ? _anchor_index : to;
			set_selected(to);
			_anchor_index = anchor;
			ensure_visible(_selected_item);
			invalidate();
			if (on_selected) on_selected(false);
		}

		bool _ranges;
		bool _held = false;
		bool _following = false;
	};
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The question asked before a file is replaced
///////////////////////////////////////////////////////////////////////////////////////////////////

bool ui::ask_to_replace(const frame_ptr& parent, const std::string& name)
{
	constexpr int keep = 1;
	constexpr int replace = 2;
	const auto& text = platform::text();

	question asked;
	asked.title = text.picker_replace_title.sv();
	asked.message = str_format(text.picker_replace_fmt.sv(), name);
	asked.icon = platform::message_box_icon::warning;
	asked.buttons = {{keep, std::string(text.picker_button_cancel.sv())},
	                 {replace, std::string(text.picker_button_replace.sv())}};
	// What is asked is whether to destroy something, so the answer pressing Enter gives is no.
	asked.default_id = keep;
	asked.cancel_id = keep;
	return ask_question(parent, std::move(asked)) == replace;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The picker
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::file_picker::file_picker(picker_options options, std::string title, picker_services services) :
	_services(std::move(services)), _model(std::make_shared<picker_model>(std::move(options), _services.io)),
	_title(std::move(title))
{
	if (!_services.confirm_replace) _services.confirm_replace = ask_to_replace;
	_theme.padding_y = 4;
	// The rows scroll to their end, not past it.
	_theme.list_scroll_pad = 0;
}

ui::file_picker::~file_picker()
{
	if (_model)
	{
		_model->changed = {};
		_model->outcome = {};
	}
}

void ui::file_picker::attach(const dialog_frame_ptr& frame)
{
	_frame = frame;
	_frame->title(_title);
	build();

	_model->changed = [this]
	{
		refresh();
	};
	_model->outcome = [this](const picker_outcome result)
	{
		on_outcome(result);
	};
	_model->start();
}

void ui::file_picker::build()
{
	const auto& text = platform::text();
	const auto kind = _model->kind();
	const auto weak = std::weak_ptr(shared_from_this());

	// What a control does is the picker's, which it may no longer be by the time one is told.
	const auto act = [weak](void (file_picker::*action)())
	{
		return [weak, action]
		{
			if (const auto self = weak.lock()) ((*self).*action)();
		};
	};

	_root = make_container(flex_direction::column);
	_root->flex_container.padding = {18, 16};
	_root->flex_container.gap = {0, 10};

	_heading = std::make_shared<text_element>(_title, render::font_face::title, render::text_style::single_line,
	                                          element_options{});
	_root->add(_heading);

	// The path, which can be typed or pasted into, and the way up.
	edit_styles path_styles;
	path_styles.select_all_on_focus = true;
	path_styles.file_system_auto_complete = true;
	path_styles.capture_key_down = [weak](const char32_t key, const platform::key_state keys)
	{
		const auto self = weak.lock();
		return self && self->path_key(key, keys);
	};
	_path = detail::make_edit(path_styles, {}, {});
	_path->flex = flex_item::grow | flex_item::shrink;
	_path->flex.basis = 0;
	_path->flex.min_size = {160, edit_height};

	_up = push_button(text.picker_button_up.sv(), act(&file_picker::go_up));
	_up->room = {16, 0};
	_up->flex.shrink = 0;

	const auto path_row = make_container(flex_direction::row);
	path_row->flex_container.gap = {8, 0};
	path_row->add(_path);
	path_row->add(_up);
	_root->add(path_row);

	// The places beside what the folder holds.
	_places = std::make_shared<picker_list>(_theme, false, false);
	_places->flex = flex_item::stretch;
	_places->flex.basis = places_width;
	_places->flex.min_size = {places_width, 120};
	_places->on_selected = [weak](const bool activated)
	{
		const auto self = weak.lock();
		if (!self || !activated) return;
		self->activate_place();
	};
	_places->on_activated = [weak]
	{
		if (const auto self = weak.lock()) self->activate_place();
	};
	_places->on_up = act(&file_picker::go_up);

	edit_styles filter_styles;
	filter_styles.cue = std::string(text.picker_filter_cue.sv());
	filter_styles.capture_key_down = [weak](const char32_t key, const platform::key_state keys)
	{
		const auto self = weak.lock();
		return self && self->filter_key(key, keys);
	};
	_filter = detail::make_edit(filter_styles, {}, [weak](const std::string& typed)
	{
		if (const auto self = weak.lock()) self->_model->set_filter_text(typed);
	});
	_filter->flex = flex_item::stretch;
	_filter->flex.basis = edit_height;
	_filter->flex.shrink = 0;

	_files = std::make_shared<picker_list>(_theme, _model->allows_multiple(), true);
	_files->flex = flex_item::grow | flex_item::shrink | flex_item::stretch;
	_files->flex.basis = 0;
	_files->flex.min_size = {240, 120};
	_files->set_columns({{std::string(text.picker_column_name.sv()), 6, false, true},
	                     {std::string(text.picker_column_size.sv()), 2, true, false},
	                     {std::string(text.picker_column_modified.sv()), 4, false, false}});
	_files->set_sort(0, true);
	_files->on_selected = [weak](const bool /*activated*/)
	{
		const auto self = weak.lock();
		if (!self) return;
		self->_model->select_rows(self->_files->selected_range().first, self->_files->selected_range().second);
	};
	_files->on_activated = act(&file_picker::activate);
	_files->on_up = act(&file_picker::go_up);
	_files->on_sorted = [weak](const int column, const bool ascending)
	{
		if (const auto self = weak.lock()) self->_model->sort(column, ascending);
	};
	_files->on_typed = [weak](const std::string_view typed)
	{
		if (const auto self = weak.lock()) self->typed_in_list(typed);
	};

	_status = std::make_shared<text_element>(std::string{}, render::font_face::dialog, render::text_style::single_line,
	                                         element_options{});
	_status->foreground_color(style::tone_text(style::tone::muted));

	const auto rows = make_container(flex_direction::column);
	rows->flex = flex_item::grow | flex_item::shrink | flex_item::stretch;
	rows->flex.basis = 0;
	rows->flex_container.gap = {0, 8};
	rows->add(_filter);
	rows->add(_files);

	const auto body = make_container(flex_direction::row);
	body->flex = flex_item::grow | flex_item::shrink | flex_item::stretch;
	body->flex.basis = 0;
	body->flex.min_size = {0, 200};
	body->flex_container.gap = {12, 0};
	body->add(_places);
	body->add(rows);
	_root->add(body);
	_root->add(_status);

	// A save is named.
	edit_styles name_styles;
	_name = detail::make_edit(name_styles, _model->name(), [weak](const std::string& typed)
	{
		if (const auto self = weak.lock()) self->_model->set_name(typed);
	});
	_name->flex = flex_item::grow | flex_item::shrink;
	_name->flex.basis = 0;
	_name->flex.min_size = {160, edit_height};

	auto name_label = std::make_shared<text_element>(std::string(text.picker_name_label.sv()),
	                                                 render::font_face::dialog, render::text_style::single_line,
	                                                 element_options{});
	name_label->flex.shrink = 0;

	const auto name_row = make_container(flex_direction::row, flex_align::center);
	name_row->flex_container.gap = {8, 0};
	name_row->add(name_label);
	name_row->add(_name);
	name_row->is_visible(kind == picker_kind::save_file);
	_root->add(name_row);

	_root->add(std::make_shared<divider_element>());

	// The type, and the answers.
	_type = push_button(std::string_view{}, act(&file_picker::show_filter_menu));
	_type->room = {16, 0};
	_type->flex.shrink = 1;
	_type->is_visible(kind != picker_kind::folder);

	const auto cancel = push_button(text.picker_button_cancel.sv(), [weak]
	{
		if (const auto self = weak.lock()) self->close(false);
	});
	const auto commit_label = kind == picker_kind::folder      ? text.picker_button_select.sv()
	                          : kind == picker_kind::save_file ? text.picker_button_save.sv()
	                                                           : text.picker_button_open.sv();
	const auto commit = push_button(commit_label, [weak]
	{
		if (const auto self = weak.lock()) self->_model->commit();
	}, button_role::primary);

	for (const auto& b : {cancel, commit})
	{
		b->room = {28, 0};
		b->flex.shrink = 0;
	}

	// Pushes the answers to the right of the type.
	cancel->flex.main_start_auto = true;

	const auto footer = make_container(flex_direction::row, flex_align::center);
	footer->flex_container.gap = {8, 0};
	footer->add(_type);
	footer->add(cancel);
	footer->add(commit);
	_root->add(footer);
}

void ui::file_picker::focus_initial()
{
	if (_model->kind() != picker_kind::save_file)
	{
		_filter->focus();
		return;
	}

	_name->focus();

	// What a person changes is the name, not the extension that says what the file is.
	const auto name = _name->text();
	const auto dot = name.rfind('.');
	_name->select(0, static_cast<int>(dot == std::string::npos || dot == 0 ? name.size() : dot));
}

core::recti ui::file_picker::row_bounds(const size_t shown_index) const
{
	return _files ? _files->row_frame_bounds(shown_index) : core::recti{};
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Showing the model
///////////////////////////////////////////////////////////////////////////////////////////////////

void ui::file_picker::refresh()
{
	if (!_root) return;
	_notice.clear();

	const auto folder = std::string(_model->folder().text().sv());
	if (folder != _shown_folder)
	{
		_shown_folder = folder;
		_path->text(folder);
	}

	if (_filter->text() != _model->filter_text()) _filter->text(_model->filter_text());
	if (_name->text() != _model->name()) _name->text(_model->name());

	refresh_rows();
	refresh_places();
	refresh_status();

	_up->enable(_model->can_go_up());

	// The type's name is what its button is as wide as.
	auto relayout = false;
	if (_model->kind() != picker_kind::folder)
	{
		const auto& filters = _model->filters();
		// A label's & marks a mnemonic, so one the application wrote - a type's name - has its own doubled.
		const auto current = escape_mnemonic(filters.empty() ? std::string_view{}
		                                                     : filters[_model->filter_index()].text);
		if (_type->text() != current)
		{
			_type->text(current);
			relayout = true;
		}

		_type->enable(filters.size() > 1);
	}

	if (_frame)
	{
		if (relayout) _frame->layout();
		_frame->invalidate();
	}
}

void ui::file_picker::refresh_rows()
{
	if (_model->listing_version() != _shown_version)
	{
		_shown_version = _model->listing_version();

		std::vector<list_item_ptr> rows;
		rows.reserve(_model->shown_count());

		for (size_t i = 0; i < _model->shown_count(); ++i)
		{
			const auto& entry = _model->shown(i);
			auto item = std::make_shared<list_item>();
			item->text = entry.name;
			item->is_group = entry.is_folder;
			// A folder says so in its name as well as its colour.
			item->cells = {list_cell(entry.is_folder ? entry.name + core::preferred_path_sep : entry.name),
			               list_cell(entry.size_text), list_cell(entry.modified_text)};
			rows.push_back(std::move(item));
		}

		_files->set_rows(std::move(rows));
	}

	const auto [first, last] = _model->selection();
	_files->show_selection(first, last);
}

void ui::file_picker::refresh_places()
{
	const auto& places = _model->places();
	const auto same = places.size() == _shown_places.size() &&
	                  std::ranges::equal(places, _shown_places, [](const picker_place& a, const picker_place& b)
	{ return a.label == b.label && a.folder == b.folder; });

	if (!same)
	{
		_shown_places = places;

		std::vector<list_item_ptr> rows;
		for (const auto& place : places)
		{
			auto item = std::make_shared<list_item>();
			item->text = place.label;
			rows.push_back(std::move(item));
		}

		_places->set_rows(std::move(rows));
	}

	// The place the picker is in is the one shown selected.
	auto at = -1;
	for (size_t i = 0; i < places.size(); ++i)
	{
		if (places[i].folder == _model->folder())
		{
			at = static_cast<int>(i);
			break;
		}
	}

	_places->show_selection(at, at);
}

void ui::file_picker::refresh_status()
{
	const auto& text = platform::text();
	std::string status;

	if (!_notice.empty()) status = _notice;
	else if (_model->loading()) status = std::string(text.picker_loading.sv());
	else if (_model->problem() == picker_problem::cannot_read)
		status = str_format(text.picker_cannot_read_fmt.sv(), _model->problem_path());
	else if (_model->problem() == picker_problem::not_found)
		status = str_format(text.picker_not_found_fmt.sv(), _model->problem_path());
	else if (_model->entry_count() == 0) status = std::string(text.picker_empty.sv());
	else if (_model->shown_count() == 0)
	{
		const auto folders_only = _model->kind() == picker_kind::folder && _model->filter_text().empty();
		status = std::string((folders_only ? text.picker_no_folders : text.picker_no_match).sv());
	}
	else
	{
		const auto folders = _model->shown_folders();
		status = str_format(text.picker_count_fmt.sv(), folders, _model->shown_count() - folders);
	}

	_status->text(status);
}

void ui::file_picker::on_outcome(const picker_outcome result)
{
	const auto& text = platform::text();

	switch (result)
	{
	case picker_outcome::chosen: close(true); return;
	case picker_outcome::confirm_overwrite:
		if (_services.confirm_replace(_frame, _model->pending_name())) _model->accept_overwrite();
		return;
	case picker_outcome::nothing_chosen:
		_notice = std::string(_model->kind() == picker_kind::save_file ? text.picker_type_name.sv()
		                                                               : text.picker_choose_file.sv());
		break;
	case picker_outcome::invalid_name: _notice = std::string(text.picker_invalid_name.sv()); break;
	}

	refresh_status();
	if (_frame) _frame->invalidate();
}

void ui::file_picker::close(const bool accept)
{
	_accepted = accept;
	if (_frame) _frame->close(!accept);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What the user does
///////////////////////////////////////////////////////////////////////////////////////////////////

void ui::file_picker::go_up()
{
	_model->up();
}

void ui::file_picker::activate()
{
	_model->activate_selection();
}

void ui::file_picker::activate_place()
{
	const auto selected = _places->selected_index();
	const auto& places = _model->places();
	if (selected >= 0 && static_cast<size_t>(selected) < places.size())
		_model->navigate(places[static_cast<size_t>(selected)].folder);
}

// Text typed over the list is for the filter, as a search box over it takes it.
void ui::file_picker::typed_in_list(const std::string_view typed)
{
	_filter->focus();
	_model->set_filter_text(_model->filter_text() + std::string(typed));
}

void ui::file_picker::show_filter_menu()
{
	if (!_frame) return;

	std::vector<command_ptr> commands;
	const auto weak = std::weak_ptr(shared_from_this());
	const auto& filters = _model->filters();

	for (size_t i = 0; i < filters.size(); ++i)
	{
		auto choice = std::make_shared<command>();
		choice->text = escape_mnemonic(filters[i].text);
		choice->checkable = true;
		choice->checked = i == _model->filter_index();
		choice->invoke = [weak, i]
		{
			if (const auto self = weak.lock()) self->_model->select_filter(i);
		};
		commands.push_back(std::move(choice));
	}

	_frame->track_menu(_type->window_bounds(), commands);
}

bool ui::file_picker::filter_key(const char32_t key, const platform::key_state keys)
{
	if (keys.alt) return false;
	if (keys.control) return false;

	if (key == platform::keys::DOWN || key == platform::keys::UP || key == platform::keys::NEXT ||
	    key == platform::keys::PRIOR)
	{
		const auto count = static_cast<int>(_model->shown_count());
		const auto at = _model->selection().second;
		const auto to = step_list_cursor(at, count, key, _files->page_rows(), false);
		if (to >= 0) _model->select_rows(to, to);
		return true;
	}

	if (key == platform::keys::RETURN)
	{
		// With a row to act on, Enter acts on it; with none, it is the dialog's own.
		if (_model->selection().first < 0) return false;
		_model->activate_selection();
		return true;
	}

	// With nothing to delete, Backspace leaves the folder.
	if (key == platform::keys::BACK && _filter->text().empty())
	{
		_model->up();
		return true;
	}

	return false;
}

bool ui::file_picker::path_key(const char32_t key, const platform::key_state keys)
{
	if (key == platform::keys::RETURN && !keys.control && !keys.alt)
	{
		// A suggestion chosen is accepted before the path is gone to.
		if (_path->claims_key(key, keys)) return false;
		_model->navigate_text(_path->text());
		return true;
	}

	return false;
}

bool ui::file_picker::key_down(const char32_t key, const platform::key_state keys)
{
	if (keys.alt && key == platform::keys::UP && !keys.control)
	{
		_model->up();
		return true;
	}

	if (keys.alt || keys.control)
	{
		// Ctrl+L, as a browser has it: to the path.
		if (keys.control && !keys.alt && key == U'L')
		{
			_path->focus();
			_path->select_all();
			return true;
		}

		return false;
	}

	if (key == platform::keys::BACK)
	{
		_model->up();
		return true;
	}

	// Reads the folder again.
	if (key == platform::keys::F5 && !_model->folder().is_empty())
	{
		_model->navigate(_model->folder());
		return true;
	}

	return false;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The frame's host
///////////////////////////////////////////////////////////////////////////////////////////////////

void ui::file_picker::focus_changed(const bool /*has_focus*/, const control_ptr& /*child*/)
{
	if (_files && _filter) _files->follow_keyboard(_filter->has_focus());
}

void ui::file_picker::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool minimized)
{
	_extent = extent;
	if (_root && !minimized) _root->layout(mc, core::recti(extent));
}

void ui::file_picker::on_window_paint(render::draw_context& dc)
{
	if (_root) _root->render(dc, {});
}

void ui::file_picker::on_window_destroy()
{
	_model->changed = {};
	_model->outcome = {};
	_frame.reset();
}

// The dialog has no caption, so its title is the ground it is moved by.
bool ui::file_picker::is_caption_area(const core::pointi loc) const
{
	return _heading && loc.y < _heading->bounds.bottom + _heading->porch().cy;
}

void ui::file_picker::visit_elements(const std::function<void(const element_ptr&, core::pointi)>& visit)
{
	if (_root) visit(_root, {});
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The entry points
///////////////////////////////////////////////////////////////////////////////////////////////////

bool ui::pick_folder(const frame_ptr& parent, core::folder_path& path, const std::string_view title,
                     const picker_services& services)
{
	picker_options options;
	options.kind = picker_kind::folder;
	options.start = picker_start_folders(options.kind, path);
	options.home = platform::known_path(platform::known_folder::home);

	const auto heading = title.empty() ? std::string(platform::text().select_folder.sv()) : std::string(title);
	const auto picker = std::make_shared<file_picker>(std::move(options), heading, services);
	if (!show_dialog(parent, picker, picker_size)) return false;

	path = picker->model().chosen_folder();
	return true;
}

bool ui::pick_open_paths(const frame_ptr& parent, std::vector<core::file_path>& paths,
                         const std::vector<platform::file_dialog_filter>& filters, const bool allow_multiple,
                         const std::string_view title, const picker_services& services)
{
	picker_options options;
	options.kind = picker_kind::open_files;
	options.filters = filters;
	options.allow_multiple = allow_multiple;
	options.start = picker_start_folders(options.kind, paths.empty() ? core::folder_path{} : paths.front().folder());
	options.home = platform::known_path(platform::known_folder::home);

	const auto& text = platform::text();
	const auto heading = title.empty()
	                         ? std::string((allow_multiple ? text.picker_open_files : text.picker_open_file).sv())
	                         : std::string(title);
	const auto picker = std::make_shared<file_picker>(std::move(options), heading, services);
	if (!show_dialog(parent, picker, picker_size)) return false;

	paths = picker->model().chosen_files();
	return !paths.empty();
}

bool ui::pick_save_path(const frame_ptr& parent, core::file_path& path,
                        const std::vector<platform::file_dialog_filter>& filters, const std::string_view title,
                        const picker_services& services)
{
	picker_options options;
	options.kind = picker_kind::save_file;
	options.filters = filters;
	options.start = picker_start_folders(options.kind, path.folder());
	options.home = platform::known_path(platform::known_folder::home);
	options.name = std::string(path.name().sv());

	const auto heading = title.empty() ? std::string(platform::text().picker_save_file.sv()) : std::string(title);
	const auto picker = std::make_shared<file_picker>(std::move(options), heading, services);
	if (!show_dialog(parent, picker, picker_size)) return false;

	if (picker->model().chosen_files().empty()) return false;
	path = picker->model().chosen_files().front();
	return true;
}

void ui::install_file_pickers(std::function<frame_ptr(platform::window* owner)> parent_of)
{
	// A window can be made on the UI thread alone, which is where the dialog is shown.
	const auto parent = [parent_of = std::move(parent_of)](platform::window* owner) -> frame_ptr
	{
		if (!platform::is_ui_thread())
		{
			core::log("file picker", "A picker is shown on the UI thread only");
			return nullptr;
		}

		return parent_of ? parent_of(owner) : nullptr;
	};

	platform::file_pickers pickers;

	pickers.browse_for_folder = [parent](platform::window* owner, core::folder_path& path, const std::string_view title)
	{
		const auto over = parent(owner);
		return over && pick_folder(over, path, title);
	};

	pickers.open_paths = [parent](platform::window* owner, std::vector<core::file_path>& paths,
	                              const std::vector<platform::file_dialog_filter>& filters, const bool allow_multiple,
	                              const std::string_view title)
	{
		const auto over = parent(owner);
		return over && pick_open_paths(over, paths, filters, allow_multiple, title);
	};

	pickers.save_path = [parent](platform::window* owner, core::file_path& path,
	                             const std::vector<platform::file_dialog_filter>& filters, const std::string_view title)
	{
		const auto over = parent(owner);
		return over && pick_save_path(over, path, filters, title);
	};

	platform::set_file_pickers(std::move(pickers));
}
