// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The form dialog - its choices drawn as drop-down lists, a search list's rows and the previews, laid out with
// the message over a frame as a form, and how its keys and values answer - and the entry point platform's dialog reaches
// it through.

#include "modal_dialog.h"
#include "libdesktop/ui/list_selection.h"
#include "libdesktop/ui/views/list_view.h"
#include "controls_internal.h"
#include "libdesktop/ui/compose.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace
{
	// In logical units, which the window's scale makes pixels.
	constexpr int dialog_width = 520;
	constexpr int label_width = 160;
	constexpr int edit_height = 34;
	constexpr int preview_height = 96;
	constexpr int rows_height = 132;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What the dialog shows
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace ui
{
	// A search list's rows: the choices its box leaves, one of them chosen. Text typed over them is the box's, a
	// double-click accepts the dialog, and Enter and Escape are the dialog's.
	class modal_options final : public list_view
	{
	public:
		std::function<void(int row)> on_chosen;
		std::function<void()> on_activated;
		std::function<void(std::string_view text)> on_typed;

		explicit modal_options(const view_theme& theme) : list_view(theme)
		{
			traits.typing = true;
			// A dialog's text is the dialog's face, whatever face the theme names.
			_list_face = render::font_face::dialog;
			_list_face_valid = true;
		}

		void set_rows(const std::vector<std::string>& labels, const int chosen)
		{
			_items.clear();
			_items.reserve(labels.size());

			for (const auto& label : labels)
			{
				auto item = std::make_shared<list_item>();
				item->text = label;
				_items.push_back(std::move(item));
			}

			_selected_item = nullptr;
			_selected_index = -1;
			_anchor_index = -1;
			_hover_item = nullptr;
			_scroll_offset.y = 0;
			layout_list();
			show_chosen(chosen);
		}

		void show_chosen(const int row)
		{
			if (row < 0 || row >= row_count())
			{
				if (!_selected_item) return;
				set_selected(-1);
				invalidate();
				return;
			}

			if (selected_index() == row) return;
			set_selected(row);
			ensure_visible(_selected_item);
			invalidate();
		}

		[[nodiscard]] int page_rows() const
		{
			const auto row = std::max(1, _font_extent.cy + _theme.padding_y * 2);
			return std::max(1, (_view_extent.cy - _header_height) / row);
		}

		// The box over the rows moves the choice too: it shows as the one the keyboard is on while the box has it.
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

		bool on_key(const char32_t key, const platform::key_state keys) override
		{
			if (keys.alt || key == platform::keys::RETURN || key == platform::keys::ESCAPE) return false;

			if (!keys.control &&
			    (key == platform::keys::UP || key == platform::keys::DOWN || key == platform::keys::HOME ||
			     key == platform::keys::END || key == platform::keys::PRIOR || key == platform::keys::NEXT))
			{
				move_to(step_list_cursor(selected_index(), row_count(), key, page_rows(), false));
				return true;
			}

			return list_view::on_key(key, keys);
		}

		bool on_text(const std::string_view text) override
		{
			if (!on_typed) return false;
			on_typed(text);
			return true;
		}

		// One choice is chosen at a time.
		void on_pointer_down(const platform::pointer_event& e) override
		{
			auto press = e;
			press.keys.shift = false;
			list_view::on_pointer_down(press);
		}

		void on_double_click(const platform::pointer_event& e) override
		{
			on_pointer_down(e);
			if (selection_from_point({e.loc.x, e.loc.y + _scroll_offset.y}) && on_activated) on_activated();
		}

		std::vector<command_ptr> context_commands(core::pointi /*loc*/) override { return {}; }

	protected:
		void on_item_selected(const list_item_ptr& /*item*/, const bool /*activated*/) override
		{
			if (on_chosen) on_chosen(selected_index());
		}

	private:
		[[nodiscard]] int row_count() const { return static_cast<int>(_items.size()); }

		void move_to(const int row)
		{
			if (row < 0) return;
			set_selected(row);
			ensure_visible(_selected_item);
			invalidate();
			if (on_chosen) on_chosen(row);
		}

		void show_as_focused()
		{
			const auto shown = _held || _following;
			if (_focused == shown) return;
			_focused = shown;
			invalidate();
		}

		bool _held = false;
		bool _following = false;
	};

	namespace
	{
		// A preview: its picture as large as its pixels at the dialog's scale, made smaller to fit the dialog's width and
		// the height a preview has, and opaque, as the system's dialog shows one.
		class preview_element final : public element
		{
		public:
			explicit preview_element(const platform::modal_preview& preview)
			{
				padding(0);
				margin(0);
				flex.align_self = flex_align::start;
				flex.shrink = 0;

				auto picture = std::make_shared<core::surface>();
				picture->alloc(preview.width, preview.height, core::pixel_format::bgra8);
				const auto width = static_cast<size_t>(preview.width);

				for (auto y = 0; y < preview.height; ++y)
				{
					auto* const line = picture->pixels_line(y);
					std::memcpy(line, preview.bgra_pixels.data() + static_cast<size_t>(y) * width,
					            width * sizeof(uint32_t));
					for (size_t x = 0; x < width; ++x) line[x * 4 + 3] = 0xff;
				}

				_picture = std::move(picture);
			}

			// What the system's dialog shows too: a picture with pixels to fill it.
			static bool can_show(const platform::modal_preview& preview)
			{
				if (preview.width <= 0 || preview.height <= 0) return false;
				const auto width = static_cast<size_t>(preview.width);
				const auto height = static_cast<size_t>(preview.height);
				return width <= std::numeric_limits<size_t>::max() / height &&
				       preview.bgra_pixels.size() >= width * height;
			}

			core::sizei measure(render::measure_context& mc, const int width_limit) const override
			{
				const auto scale = std::max(0.25, mc.scale_factor);
				const auto cx = _picture->width() * scale;
				const auto cy = _picture->height() * scale;
				const auto fit = std::min({1.0, std::max(1, width_limit) / cx, preview_height * scale / cy});
				return {std::max(1, core::round(cx * fit)), std::max(1, core::round(cy * fit))};
			}

			void render(render::draw_context& dc, const core::pointi element_offset) const override
			{
				const auto area = bounds.offset(element_offset);
				if (area.is_empty()) return;

				if (!_texture)
				{
					_texture = dc.create_texture();
					if (_texture && _texture->update(_picture) == render::texture_update_result::failed)
						_texture.reset();
				}

				if (_texture) dc.draw_texture(_texture, area, 1.0f, render::texture_sampler::bilinear);
			}

			void dispatch_event(const element_event& event) override
			{
				if (event.type == element_event_type::free_graphics_resources) _texture.reset();
			}

		private:
			core::const_surface_ptr _picture;
			mutable render::texture_ptr _texture;
		};

		// What a choice or a search list shows chosen at first: the choice whose value the field holds, or none.
		int chosen_at_first(const platform::modal_field& field)
		{
			const auto* const value = std::get_if<int64_t>(&field.value);
			if (!value) return -1;

			for (size_t i = 0; i < field.choices.size(); ++i)
				if (field.choices[i].second == *value) return static_cast<int>(i);

			return -1;
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The dialog
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::modal_dialog::modal_dialog(platform::modal_definition definition) : _definition(std::move(definition))
{
	_theme.padding_y = 4;
	// The rows scroll to their end, not past it.
	_theme.list_scroll_pad = 0;
}

ui::modal_dialog::~modal_dialog() = default;

void ui::modal_dialog::attach(const dialog_frame_ptr& frame)
{
	_frame = frame;
	_frame->title(_definition.title);
	build();
}

void ui::modal_dialog::build()
{
	const auto weak = weak_from_this();

	_root = make_container(flex_direction::column);
	_root->flex_container.padding = {18, 16};
	_root->flex_container.gap = {0, 10};

	// What does not give way when the dialog is too short for everything, which only the message does.
	const auto add_fixed = [this](const element_ptr& e)
	{
		e->flex.shrink = 0;
		_root->add(e);
	};

	_heading = std::make_shared<text_element>(_definition.title, render::font_face::title,
	                                          render::text_style::single_line, element_options{});
	add_fixed(_heading);

	if (!_definition.message.empty())
	{
		_message = std::make_shared<dialog_message>(_theme, _definition.message);
		_message->flex.shrink = 1;
		_root->add(_message);
	}

	for (const auto& preview : _definition.previews)
		if (preview_element::can_show(preview)) add_fixed(std::make_shared<preview_element>(preview));

	_fields.resize(_definition.fields.size());
	for (size_t i = 0; i < _fields.size(); ++i) add_fixed(make_field(i));

	_problem_text = std::make_shared<text_element>(std::string{}, render::font_face::dialog,
	                                               render::text_style::multiline, element_options{});
	_problem_text->foreground_color(style::tone_text(style::tone::failed));
	_problem_text->is_visible(false);
	add_fixed(_problem_text);

	add_fixed(std::make_shared<divider_element>());

	// Cancel beside the default button, as the pickers have them; a dialog whose cancel has no name has no button
	// for it, and Escape still cancels.
	const auto footer = make_container(flex_direction::row, flex_align::center);
	footer->flex_container.gap = {8, 0};
	footer->flex_container.justify = flex_justify::end;

	if (!_definition.cancel.empty())
	{
		_cancel = push_button(_definition.cancel, [weak]
		{
			const auto self = weak.lock();
			if (self && self->_frame) self->_frame->close(true);
		});
		footer->add(_cancel);
	}

	_accept = push_button(_definition.accept, [weak]
	{
		if (const auto self = weak.lock()) self->accept();
	}, button_role::primary);
	footer->add(_accept);

	for (const auto& b : {_cancel, _accept})
	{
		if (!b) continue;
		b->room = {24, 0};
		b->flex.shrink = 0;
	}

	add_fixed(footer);
}

ui::element_ptr ui::modal_dialog::make_field(const size_t index)
{
	const auto& field = _definition.fields[index];
	auto& view = _fields[index];
	const auto weak = weak_from_this();

	// A check box and an action are buttons named by their labels, from the start of the row.
	if (field.kind == platform::modal_field_kind::check_box)
	{
		const auto* const checked = std::get_if<bool>(&field.value);
		view.button = checkbox(field.label, checked && *checked);
		view.button->enable(field.enabled);
		return view.button;
	}

	if (field.kind == platform::modal_field_kind::action)
	{
		view.button = push_button(field.label, [weak, index]
		{
			if (const auto self = weak.lock()) self->run_action(index);
		});
		view.button->room = {24, 0};
		view.button->flex.align_self = flex_align::start;
		view.button->enable(field.enabled);
		return view.button;
	}

	// The rest are a label - its & marking a mnemonic, as a dialog's label's does - beside the control.
	const auto label = std::make_shared<text_element>(parse_mnemonic(field.label).text, render::font_face::dialog,
	                                                  render::text_style::multiline, element_options{});
	label->flex.basis = label_width;
	label->flex.shrink = 0;

	element_ptr body;

	if (field.kind == platform::modal_field_kind::choice)
	{
		std::vector<std::string> labels;
		labels.reserve(field.choices.size());
		for (const auto& choice : field.choices) labels.push_back(choice.first);
		view.choice = dropdown(std::move(labels), chosen_at_first(field));
		view.choice->enable(field.enabled);
		body = view.choice;
	}
	else if (field.kind == platform::modal_field_kind::search_list)
	{
		edit_styles styles;
		styles.cue = std::string(platform::text().picker_filter_cue.sv());
		styles.capture_key_down = [weak, index](const char32_t key, const platform::key_state keys)
		{
			const auto self = weak.lock();
			return self && self->search_key(index, key, keys);
		};
		view.edit = detail::make_edit(styles, {}, [weak, index](const std::string& typed)
		{
			if (const auto self = weak.lock()) self->filter(index, typed);
		});

		view.options = std::make_shared<modal_options>(_theme);
		view.options->flex.basis = rows_height;
		view.options->flex.shrink = 0;
		view.options->on_chosen = [weak, index](const int row)
		{
			if (const auto self = weak.lock()) self->choose(index, row);
		};
		view.options->on_activated = [weak]
		{
			if (const auto self = weak.lock()) self->accept();
		};
		view.options->on_typed = [weak, index](const std::string_view typed)
		{
			if (const auto self = weak.lock()) self->typed_over_rows(index, typed);
		};

		view.edit->enable(field.enabled);
		view.options->enable(field.enabled);

		for (size_t i = 0; i < field.choices.size(); ++i) view.shown.push_back(i);
		view.chosen = chosen_at_first(field);
		show_rows(index);

		const auto box = make_container(flex_direction::column);
		box->flex_container.gap = {0, 6};
		box->add(view.edit);
		box->add(view.options);
		body = box;
	}
	else
	{
		const auto* const text = std::get_if<std::string>(&field.value);
		edit_styles styles;
		styles.file_system_auto_complete = field.folder_completion;
		view.edit = detail::make_edit(styles, text ? std::string_view(*text) : std::string_view{}, {});
		view.edit->enable(field.enabled);
		body = view.edit;
	}

	// The control takes what the label leaves of the row, and an edit is as tall as its owner makes it.
	body->flex = flex_item::grow | flex_item::shrink;
	body->flex.basis = 0;
	if (view.edit) view.edit->flex.min_size = {0, edit_height};

	const auto tall = field.kind == platform::modal_field_kind::search_list;
	const auto row = make_container(flex_direction::row, tall ? flex_align::start : flex_align::center);
	row->flex_container.gap = {12, 0};
	row->add(label);
	row->add(body);
	return row;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What the user does
///////////////////////////////////////////////////////////////////////////////////////////////////

// The rows left are those whose labels hold every word typed, in any case, and the first of them is chosen, as a search
// box over a list chooses, so Enter takes it.
void ui::modal_dialog::filter(const size_t index, const std::string_view text)
{
	auto& view = _fields[index];
	const auto& choices = _definition.fields[index].choices;
	const auto words = core::split(text, false, [](const char c) { return c == ' ' || c == '\t'; });

	view.shown.clear();

	for (size_t i = 0; i < choices.size(); ++i)
	{
		const auto& label = choices[i].first;
		if (std::ranges::all_of(words, [&label](const std::string_view word)
		{ return core::ifind(label, word) != std::string_view::npos; }))
			view.shown.push_back(i);
	}

	view.chosen = view.shown.empty() ? -1 : static_cast<int>(view.shown.front());
	show_rows(index);
}

void ui::modal_dialog::choose(const size_t index, const int row)
{
	auto& view = _fields[index];
	const auto shown = row >= 0 && static_cast<size_t>(row) < view.shown.size();
	view.chosen = shown ? static_cast<int>(view.shown[static_cast<size_t>(row)]) : -1;
	if (view.options) view.options->show_chosen(shown ? row : -1);
}

void ui::modal_dialog::show_rows(const size_t index)
{
	const auto& view = _fields[index];
	const auto& choices = _definition.fields[index].choices;
	std::vector<std::string> labels;
	labels.reserve(view.shown.size());
	auto chosen_row = -1;

	for (const auto i : view.shown)
	{
		if (static_cast<int>(i) == view.chosen) chosen_row = static_cast<int>(labels.size());
		labels.push_back(choices[i].first);
	}

	if (view.options) view.options->set_rows(labels, chosen_row);
	if (_frame) _frame->invalidate();
}

// The keys that move through the rows are theirs while the box over them has the keyboard; the rest are the box's,
// and Enter, Escape and Tab the dialog's.
bool ui::modal_dialog::search_key(const size_t index, const char32_t key, const platform::key_state keys)
{
	if (keys.alt || keys.control) return false;
	if (key != platform::keys::UP && key != platform::keys::DOWN && key != platform::keys::PRIOR &&
	    key != platform::keys::NEXT)
		return false;

	const auto& view = _fields[index];
	const auto at = std::ranges::find(view.shown, static_cast<size_t>(view.chosen));
	const auto row = view.chosen < 0 || at == view.shown.end() ? -1 : static_cast<int>(at - view.shown.begin());
	const auto page = view.options ? view.options->page_rows() : 1;
	const auto to = step_list_cursor(row, static_cast<int>(view.shown.size()), key, page, false);
	if (to >= 0) choose(index, to);
	return true;
}

// Text typed over a search list's rows is for its box, as a search box over a list takes it.
void ui::modal_dialog::typed_over_rows(const size_t index, const std::string_view text)
{
	const auto& view = _fields[index];
	if (!view.edit) return;

	view.edit->focus();
	const auto typed = view.edit->text() + std::string(text);
	view.edit->text(typed);
	filter(index, typed);
}

void ui::modal_dialog::run_action(const size_t index)
{
	const auto& field = _definition.fields[index];
	if (field.action) field.action();
	if (!field.fill) return;

	auto filled = values();
	field.fill(filled);
	show_values(filled);
}

// Shows the values given for the fields they name, as if the user had entered them.
void ui::modal_dialog::show_values(const std::map<uint32_t, platform::modal_value>& given)
{
	for (size_t i = 0; i < _fields.size(); ++i)
	{
		const auto& field = _definition.fields[i];
		auto& view = _fields[i];
		const auto found = given.find(field.id);
		if (found == given.end()) continue;
		const auto& value = found->second;

		switch (field.kind)
		{
		case platform::modal_field_kind::text:
			if (const auto* const text = std::get_if<std::string>(&value);
			    text && view.edit && view.edit->text() != *text)
				view.edit->text(*text);
			break;
		case platform::modal_field_kind::check_box:
			if (const auto* const checked = std::get_if<bool>(&value); checked && view.button)
				view.button->checked(*checked);
			break;
		case platform::modal_field_kind::choice:
		case platform::modal_field_kind::search_list:
			if (const auto* const number = std::get_if<int64_t>(&value))
			{
				const auto at = std::ranges::find_if(field.choices,
				                                     [number](const auto& choice) { return choice.second == *number; });
				if (at == field.choices.end()) break;
				const auto chosen = static_cast<int>(at - field.choices.begin());
				if (view.choice) view.choice->select(chosen);
				else
				{
					view.chosen = chosen;
					show_rows(i);
				}
			}
			break;
		case platform::modal_field_kind::action: break;
		}
	}

	if (_frame) _frame->invalidate();
}

void ui::modal_dialog::accept()
{
	auto answers = values();

	if (_definition.validate)
	{
		if (auto message = _definition.validate(answers))
		{
			show_problem(std::move(*message));
			return;
		}
	}

	_result = std::move(answers);
	if (_frame) _frame->close(false);
}

void ui::modal_dialog::show_problem(std::string message)
{
	_problem = std::move(message);
	if (!_problem_text) return;

	_problem_text->text(_problem);
	_problem_text->is_visible(!_problem.empty());
	refit();
}

// The dialog grows or shrinks about its middle to hold what it shows now, on the screen it is on.
void ui::modal_dialog::refit()
{
	if (!_frame) return;

	const auto height = fitted_height(_extent.cx);
	const auto now = _frame->window_bounds();

	if (height <= 0 || now.is_empty() || height == _extent.cy)
	{
		_frame->layout();
		_frame->invalidate();
		return;
	}

	// The window's bounds hold any frame the system draws round its client area.
	auto wanted = height + (now.height() - _extent.cy);
	const auto work = platform::monitor_work_area(now);
	if (!work.is_empty()) wanted = std::min(wanted, work.height() * 9 / 10);

	auto top = now.top + (now.height() - wanted) / 2;
	if (!work.is_empty()) top = std::clamp(top, work.top, std::max(work.top, work.bottom - wanted));
	_frame->position({now.left, top, now.right, top + wanted});
	_frame->invalidate();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What it answers
///////////////////////////////////////////////////////////////////////////////////////////////////

std::map<uint32_t, platform::modal_value> ui::modal_dialog::values() const
{
	std::map<uint32_t, platform::modal_value> result;

	for (size_t i = 0; i < _fields.size(); ++i)
	{
		const auto& field = _definition.fields[i];
		const auto& view = _fields[i];

		switch (field.kind)
		{
		case platform::modal_field_kind::text:
			if (view.edit) result[field.id] = view.edit->text();
			break;
		case platform::modal_field_kind::check_box:
			if (view.button) result[field.id] = view.button->checked();
			break;
		case platform::modal_field_kind::choice:
			if (view.choice && view.choice->selected() >= 0)
				result[field.id] = field.choices[static_cast<size_t>(view.choice->selected())].second;
			break;
		case platform::modal_field_kind::search_list:
			if (view.chosen >= 0) result[field.id] = field.choices[static_cast<size_t>(view.chosen)].second;
			break;
		case platform::modal_field_kind::action: break;
		}
	}

	return result;
}

ui::control_ptr ui::modal_dialog::field_control(const uint32_t id) const
{
	for (size_t i = 0; i < _fields.size(); ++i)
	{
		if (_definition.fields[i].id != id) continue;
		const auto& view = _fields[i];
		if (view.edit) return view.edit;
		if (view.button) return view.button;
		return view.choice;
	}

	return nullptr;
}

std::vector<std::string> ui::modal_dialog::shown_choices(const uint32_t id) const
{
	std::vector<std::string> result;

	for (size_t i = 0; i < _fields.size(); ++i)
	{
		if (_definition.fields[i].id != id) continue;
		for (const auto shown : _fields[i].shown) result.push_back(_definition.fields[i].choices[shown].first);
		break;
	}

	return result;
}

int ui::modal_dialog::fitted_height(const int width) const
{
	// Measured as the frame measures, with the context its controls were found with.
	auto* const mc = _accept ? _accept->metrics() : nullptr;
	return mc && _root ? _root->measure(*mc, width).cy : 0;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The frame's host
///////////////////////////////////////////////////////////////////////////////////////////////////

// The keyboard starts in the first field the user fills in, rather than on a button that would act on Enter.
void ui::modal_dialog::focus_initial()
{
	for (size_t i = 0; i < _fields.size(); ++i)
	{
		if (_definition.fields[i].kind == platform::modal_field_kind::action) continue;
		const auto& view = _fields[i];
		const control_ptr first = view.edit     ? control_ptr(view.edit)
		                          : view.button ? control_ptr(view.button)
		                                        : control_ptr(view.choice);
		if (!first || !first->can_focus()) continue;

		first->focus();
		// What a text holds is typed over, as Tab leaves it, unless the form names what of it to select.
		if (view.edit && _definition.fields[i].kind == platform::modal_field_kind::text)
		{
			if (const auto& range = _definition.fields[i].selection)
				view.edit->select(static_cast<int>(range->first), static_cast<int>(range->second));
			else view.edit->select_all();
		}
		return;
	}

	if (_accept) _accept->focus();
}

void ui::modal_dialog::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool minimized)
{
	_extent = extent;
	if (_root && !minimized) _root->layout(mc, core::recti(extent));
}

void ui::modal_dialog::on_window_paint(render::draw_context& dc)
{
	if (_root) _root->render(dc, {});
}

void ui::modal_dialog::on_window_destroy()
{
	_frame.reset();
}

bool ui::modal_dialog::key_down(const char32_t key, const platform::key_state keys)
{
	// Page Up and Page Down scroll a message too long to show whole, wherever the keyboard is that has no use for them.
	if (_message && !keys.alt && !keys.control && (key == platform::keys::PRIOR || key == platform::keys::NEXT))
		return _message->page(key == platform::keys::NEXT);

	return false;
}

void ui::modal_dialog::focus_changed(const bool /*has_focus*/, const control_ptr& /*child*/)
{
	for (const auto& view : _fields)
		if (view.options && view.edit) view.options->follow_keyboard(view.edit->has_focus());
}

// The dialog has no caption, so its title is the ground it is moved by.
bool ui::modal_dialog::is_caption_area(const core::pointi loc) const
{
	return _heading && loc.y < _heading->bounds.bottom + _heading->porch().cy;
}

void ui::modal_dialog::visit_elements(const std::function<void(const element_ptr&, core::pointi)>& visit)
{
	if (_root) visit(_root, {});
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Showing it, and the entry point
///////////////////////////////////////////////////////////////////////////////////////////////////

std::optional<std::map<uint32_t, platform::modal_value>> ui::show_modal_dialog(const frame_ptr& parent,
                                                                               platform::modal_definition definition)
{
	const auto dialog = std::make_shared<modal_dialog>(std::move(definition));
	if (!show_dialog(parent, dialog, {dialog_width, 0})) return std::nullopt;
	return dialog->result();
}

void ui::install_modal_dialog(std::function<frame_ptr(platform::window* owner)> parent_of)
{
	platform::set_modal_dialog(
		[parent_of = std::move(parent_of)](platform::window* owner, platform::modal_definition definition)
			-> std::optional<std::map<uint32_t, platform::modal_value>>
	{
		// A window can be made on the UI thread alone, which is where the dialog is shown.
		if (!platform::is_ui_thread())
		{
			core::log("modal dialog", "A dialog is shown on the UI thread only");
			return std::nullopt;
		}

		const auto over = parent_of ? parent_of(owner) : nullptr;
		if (!over) return std::nullopt;
		return ui::show_modal_dialog(over, std::move(definition));
	});
}
