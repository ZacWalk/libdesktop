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

		void paint(render::draw_context& dc, const bool focused) const override
		{
			list_view::paint(dc, focused || _following);
		}

		bool on_event(const control_event& event) override
		{
			return ui::dispatch_or(event, [this](const control_event& e) { return list_view::on_event(e); },
			                       [this](const focus_event& e)
			{
				list_view::on_event(e);
				_held = e.focused;
				show_as_focused();
			},
			                       [this](const key_event& e) -> bool
			{
				if (e.keys.alt || e.keys.meta || e.key == platform::key::enter || e.key == platform::key::escape)
					return false;

				if (!e.keys.control && (e.key == platform::key::up || e.key == platform::key::down ||
				                        e.key == platform::key::home || e.key == platform::key::end ||
				                        e.key == platform::key::page_up || e.key == platform::key::page_down))
				{
					move_to(step_list_cursor(selected_index(), row_count(), e.key, page_rows(), false));
					return true;
				}

				return list_view::on_event(e);
			},
			                       [this](const text_event& e) -> bool
			{
				if (!on_typed) return false;
				on_typed(e.text);
				return true;
			},
			                       // One choice is chosen at a time.
			                       [this](const pointer_down_event& e)
			{
				auto press = e;
				press.keys.shift = false;
				list_view::on_event(press);
			}, [this](const double_click_event& e)
			{
				auto press = pointer_down_event{e};
				press.keys.shift = false;
				list_view::on_event(press);
				if (selection_from_point({e.loc.x, e.loc.y + _scroll_offset.y}) && on_activated) on_activated();
			});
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
		int chosen_at_first(const int64_t value, const std::vector<std::pair<std::string, int64_t>>& choices)
		{
			for (size_t i = 0; i < choices.size(); ++i)
				if (choices[i].second == value) return static_cast<int>(i);
			return -1;
		}

		const std::vector<std::pair<std::string, int64_t>>& choices_of(const platform::modal_field& field)
		{
			static const std::vector<std::pair<std::string, int64_t>> empty;
			if (const auto* c = std::get_if<platform::modal_choice_field>(&field.spec)) return c->choices;
			if (const auto* s = std::get_if<platform::modal_search_list_field>(&field.spec)) return s->choices;
			return empty;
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

void ui::modal_dialog::attached()
{
	frame().title(_definition.title);
	build();
}

// The controls are the dialog's own, so what they call back on goes after they do.
void ui::modal_dialog::build()
{
	_root = make_container(flex_direction::column);
	_root->flex_container.padding = {18, 16};
	_root->flex_container.gap = {0, 10};

	// What does not give way when the dialog is too short for everything, which only the message does.
	const auto add_fixed = [this](element_ptr e)
	{
		e->flex.shrink = 0;
		_root->add(std::move(e));
	};

	{
		auto heading = std::make_unique<text_element>(_definition.title, render::font_face::title,
		                                              render::text_style::single_line, element_options{});
		_heading = heading.get();
		add_fixed(std::move(heading));
	}

	if (!_definition.message.empty())
	{
		auto message = std::make_unique<dialog_message>(_theme, _definition.message);
		// Give the message a higher shrink factor so long text scrolls before fields do.
		message->flex.shrink = 4;
		_message = message.get();
		_root->add(std::move(message));
	}

	auto body = make_container(flex_direction::column);
	body->flex_container.gap = {0, 10};
	auto has_body = false;

	for (const auto& preview : _definition.previews)
	{
		if (preview_element::can_show(preview))
		{
			auto elem = std::make_unique<preview_element>(preview);
			elem->flex.shrink = 0;
			body->add(std::move(elem));
			has_body = true;
		}
	}

	_fields.resize(_definition.fields.size());
	for (size_t i = 0; i < _fields.size(); ++i)
	{
		auto field_elem = make_field(i);
		field_elem->flex.shrink = 0;
		body->add(std::move(field_elem));
		has_body = true;
	}

	if (has_body) _root->add(scroll(std::move(body)));

	{
		auto problem = std::make_unique<text_element>(std::string{}, render::font_face::dialog,
		                                              render::text_style::multiline, element_options{});
		problem->foreground_color(style::tone_text(style::tone::failed));
		problem->is_visible(false);
		_problem_text = problem.get();
		add_fixed(std::move(problem));
	}

	add_fixed(std::make_unique<divider_element>());

	// Cancel beside the default button, as the pickers have them; a dialog whose cancel has no name has no button
	// for it, and Escape still cancels.
	auto footer = make_container(flex_direction::row, flex_align::center);
	footer->flex_container.gap = {8, 0};
	footer->flex_container.justify = flex_justify::end;

	if (!_definition.cancel.empty())
	{
		auto cancel = push_button(_definition.cancel, [this] { frame().close(true); });
		_cancel = cancel.get();
		footer->add(std::move(cancel));
	}

	{
		auto accept = push_button(_definition.accept, [this] { this->accept(); }, button_role::primary);
		_accept = accept.get();
		footer->add(std::move(accept));
	}

	for (auto* const b : {_cancel, _accept})
	{
		if (!b) continue;
		b->room = {24, 0};
		b->flex.shrink = 0;
	}

	add_fixed(std::move(footer));
}

ui::element_ptr ui::modal_dialog::make_field(const size_t index)
{
	const auto& field = _definition.fields[index];
	auto& view = _fields[index];

	// A check box and an action are buttons named by their labels, from the start of the row.
	if (const auto* check = std::get_if<platform::modal_check_field>(&field.spec))
	{
		auto b = checkbox(field.label, check->value);
		b->enable(field.enabled);
		view.button_control = b.get();
		return b;
	}

	if (std::holds_alternative<platform::modal_action_field>(field.spec))
	{
		auto b = push_button(field.label, [this, index] { run_action(index); });
		b->room = {24, 0};
		b->flex.align_self = flex_align::start;
		b->enable(field.enabled);
		view.button_control = b.get();
		return b;
	}

	// The rest are a label - its & marking a mnemonic, as a dialog's label's does - beside the control.
	auto label = std::make_unique<text_element>(parse_mnemonic(field.label).text, render::font_face::dialog,
	                                            render::text_style::multiline, element_options{});
	label->flex.basis = label_width;
	label->flex.shrink = 0;

	auto body = std::visit(core::overloaded{
							   [&](const platform::modal_choice_field& spec) -> element_ptr
	{
		std::vector<std::string> labels;
		labels.reserve(spec.choices.size());
		for (const auto& choice : spec.choices) labels.push_back(choice.first);
		auto choice = dropdown(std::move(labels), chosen_at_first(spec.value, spec.choices));
		choice->enable(field.enabled);
		view.choice = choice.get();
		return choice;
	},
							   [&](const platform::modal_search_list_field& spec) -> element_ptr
	{
		edit_styles styles;
		styles.cue = std::string(platform::text().picker_filter_cue.sv());
		styles.capture_key_down = [this, index](const platform::key key, const platform::key_state keys)
		{
			return search_key(index, key, keys);
		};
		auto edit = detail::make_edit(styles, {}, [this, index](const std::string& typed) { filter(index, typed); });

		auto options = std::make_unique<modal_options>(_theme);
		options->flex.basis = rows_height;
		options->flex.shrink = 0;
		options->on_chosen = [this, index](const int row)
		{
			choose(index, row);
		};
		options->on_activated = [this]
		{
			accept();
		};
		options->on_typed = [this, index](const std::string_view typed)
		{
			typed_over_rows(index, typed);
		};

		edit->enable(field.enabled);
		options->enable(field.enabled);
		view.edit_control = edit.get();
		view.options = options.get();

		for (size_t i = 0; i < spec.choices.size(); ++i) view.shown.push_back(i);
		view.chosen = chosen_at_first(spec.value, spec.choices);
		show_rows(index);

		auto box = make_container(flex_direction::column);
		box->flex_container.gap = {0, 6};
		box->add(std::move(edit));
		box->add(std::move(options));
		return box;
	},
							   [&](const platform::modal_text_field& spec) -> element_ptr
	{
		edit_styles styles;
		styles.file_system_auto_complete = spec.folder_completion;
		auto edit = detail::make_edit(styles, spec.value, {});
		edit->enable(field.enabled);
		view.edit_control = edit.get();
		return edit;
	},
							   [](const auto&) -> element_ptr { return nullptr; },
						   },
	                       field.spec);

	// The control takes what the label leaves of the row, and an edit is as tall as its owner makes it.
	body->flex = flex_item::grow | flex_item::shrink;
	body->flex.basis = 0;
	if (view.edit_control) view.edit_control->flex.min_size = {0, edit_height};

	const auto tall = std::holds_alternative<platform::modal_search_list_field>(field.spec);
	auto row = make_container(flex_direction::row, tall ? flex_align::start : flex_align::center);
	row->flex_container.gap = {12, 0};
	row->add(std::move(label));
	row->add(std::move(body));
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
	const auto& choices = choices_of(_definition.fields[index]);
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
	const auto& choices = choices_of(_definition.fields[index]);
	std::vector<std::string> labels;
	labels.reserve(view.shown.size());
	auto chosen_row = -1;

	for (const auto i : view.shown)
	{
		if (static_cast<int>(i) == view.chosen) chosen_row = static_cast<int>(labels.size());
		labels.push_back(choices[i].first);
	}

	if (view.options) view.options->set_rows(labels, chosen_row);
	frame().invalidate();
}

// The keys that move through the rows are theirs while the box over them has the keyboard; the rest are the box's,
// and Enter, Escape and Tab the dialog's.
bool ui::modal_dialog::search_key(const size_t index, const platform::key key, const platform::key_state keys)
{
	if (keys.has_command_modifier()) return false;
	if (key != platform::key::up && key != platform::key::down && key != platform::key::page_up &&
	    key != platform::key::page_down)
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
	if (!view.edit_control) return;

	view.edit_control->focus();
	const auto typed = view.edit_control->text() + std::string(text);
	view.edit_control->text(typed);
	filter(index, typed);
}

void ui::modal_dialog::run_action(const size_t index)
{
	const auto* const action = std::get_if<platform::modal_action_field>(&_definition.fields[index].spec);
	if (!action) return;
	if (action->action) action->action();
	if (!action->fill) return;

	auto filled = values();
	action->fill(filled);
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

		std::visit(core::overloaded{
					   [&](const platform::modal_text_field&)
		{
			if (const auto* const text = std::get_if<std::string>(&value);
			    text && view.edit_control && view.edit_control->text() != *text)
				view.edit_control->text(*text);
		},
					   [&](const platform::modal_check_field&)
		{
			if (const auto* const checked = std::get_if<bool>(&value); checked && view.button_control)
				view.button_control->checked(*checked);
		},
					   [&](const platform::modal_choice_field& spec)
		{
			if (const auto* const number = std::get_if<int64_t>(&value))
			{
				const auto at = std::ranges::find_if(spec.choices,
				                                     [number](const auto& choice) { return choice.second == *number; });
				if (at != spec.choices.end() && view.choice)
					view.choice->select(static_cast<int>(at - spec.choices.begin()));
			}
		},
					   [&](const platform::modal_search_list_field& spec)
		{
			if (const auto* const number = std::get_if<int64_t>(&value))
			{
				const auto at = std::ranges::find_if(spec.choices,
				                                     [number](const auto& choice) { return choice.second == *number; });
				if (at != spec.choices.end())
				{
					view.chosen = static_cast<int>(at - spec.choices.begin());
					show_rows(i);
				}
			}
		},
					   [](const platform::modal_action_field&) {},
				   },
		           field.spec);
	}

	frame().invalidate();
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
	frame().close(false);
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
	auto& window = frame();
	const auto height = fitted_height(_extent.cx);
	const auto now = window.window_bounds();

	if (height <= 0 || now.is_empty() || height == _extent.cy)
	{
		window.layout();
		window.invalidate();
		return;
	}

	// The window's bounds hold any frame the system draws round its client area.
	auto wanted = height + (now.height() - _extent.cy);
	const auto work = platform::monitor_work_area(now);
	if (!work.is_empty()) wanted = std::min(wanted, work.height() * 9 / 10);

	auto top = now.top + (now.height() - wanted) / 2;
	if (!work.is_empty()) top = std::clamp(top, work.top, std::max(work.top, work.bottom - wanted));
	window.position({now.left, top, now.right, top + wanted});
	window.invalidate();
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

		std::visit(core::overloaded{
					   [&](const platform::modal_text_field&)
		{
			if (view.edit_control) result[field.id] = view.edit_control->text();
		},
					   [&](const platform::modal_check_field&)
		{
			if (view.button_control) result[field.id] = view.button_control->checked();
		},
					   [&](const platform::modal_choice_field& spec)
		{
			if (view.choice && view.choice->selected() >= 0)
				result[field.id] = spec.choices[static_cast<size_t>(view.choice->selected())].second;
		},
					   [&](const platform::modal_search_list_field& spec)
		{
			if (view.chosen >= 0) result[field.id] = spec.choices[static_cast<size_t>(view.chosen)].second;
		},
					   [](const platform::modal_action_field&) {},
				   },
		           field.spec);
	}

	return result;
}

ui::control* ui::modal_dialog::field_control(const uint32_t id) const
{
	for (size_t i = 0; i < _fields.size(); ++i)
	{
		if (_definition.fields[i].id != id) continue;
		const auto& view = _fields[i];
		if (view.edit_control) return view.edit_control;
		if (view.button_control) return view.button_control;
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
		const auto& choices = choices_of(_definition.fields[i]);
		for (const auto shown : _fields[i].shown) result.push_back(choices[shown].first);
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
		if (std::holds_alternative<platform::modal_action_field>(_definition.fields[i].spec)) continue;
		const auto& view = _fields[i];
		control* const first = view.edit_control     ? static_cast<control*>(view.edit_control)
		                       : view.button_control ? static_cast<control*>(view.button_control)
		                                             : static_cast<control*>(view.choice);
		if (!first || !first->can_focus()) continue;

		first->focus();
		// What a text holds is typed over, as Tab leaves it, unless the form names what of it to select.
		if (view.edit_control)
		{
			if (const auto* const text = std::get_if<platform::modal_text_field>(&_definition.fields[i].spec))
			{
				if (const auto& range = text->selection)
					view.edit_control->select(static_cast<int>(range->first), static_cast<int>(range->second));
				else view.edit_control->select_all();
			}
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

bool ui::modal_dialog::on_event(const frame_event& event)
{
	return ui::dispatch(event,
	                    [this](const key_event& e) -> bool
	{
		// Page Up and Page Down scroll a message too long to show whole, wherever the keyboard is that has no use for
		// them.
		if (_message && !e.keys.has_command_modifier() &&
		    (e.key == platform::key::page_up || e.key == platform::key::page_down))
			return _message->page(e.key == platform::key::page_down);

		return false;
	},
	                    // A search list's choice shows as active while its box, which moves it, has the keyboard.
	                    [this](const focus_changed_event&)
	{
		for (const auto& view : _fields)
			if (view.options && view.edit_control) view.options->follow_keyboard(view.edit_control->has_focus());
	});
}

// The dialog has no caption, so its title is the ground it is moved by.
bool ui::modal_dialog::is_caption_area(const core::pointi loc) const
{
	return _heading && loc.y < _heading->bounds.bottom + _heading->porch().cy;
}

void ui::modal_dialog::visit_elements(core::function_ref<void(element&, core::pointi)> visit)
{
	if (_root) visit(*_root, {});
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Showing it, and the entry point
///////////////////////////////////////////////////////////////////////////////////////////////////

std::optional<std::map<uint32_t, platform::modal_value>> ui::show_modal_dialog(ui::frame& parent,
                                                                               platform::modal_definition definition)
{
	modal_dialog dialog(std::move(definition));
	if (!show_dialog(parent, dialog, {dialog_width, 0})) return std::nullopt;
	return dialog.result();
}

void ui::install_modal_dialog(std::function<ui::frame*(platform::window* owner)> parent_of)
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

		auto* const over = parent_of ? parent_of(owner) : nullptr;
		if (!over) return std::nullopt;
		return ui::show_modal_dialog(*over, std::move(definition));
	});
}
