// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Draw the portable menu bar control, name keys as accelerators do, and wait for a chord's second key.

#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/menu_bar.h"
#include "controls_internal.h"

namespace
{
	constexpr int menu_title_padding = 8;

	bool is_modifier(const platform::key key)
	{
		using enum platform::key;
		return key == shift || key == control || key == alt || key == left_meta || key == right_meta ||
		       (key >= left_shift && key <= right_alt);
	}

	class menu_bar_control final : public ui::control_with_features<menu_bar_control>
	{
		std::vector<ui::command_ptr> _menus;
		int _selected = -1;
		bool _menu_mode = false;
		bool _menu_open = false;
		bool _alt_pressed = false;
		bool _alt_used = false;

		bool title_visible(const int index) const
		{
			return index >= 0 && index < static_cast<int>(_menus.size()) && _menus[static_cast<size_t>(index)] &&
			       _menus[static_cast<size_t>(index)]->visible;
		}

		std::vector<int> visible_titles() const
		{
			std::vector<int> result;
			for (int i = 0; i < static_cast<int>(_menus.size()); ++i)
				if (title_visible(i)) result.push_back(i);
			return result;
		}

		int first_title() const
		{
			for (int i = 0; i < static_cast<int>(_menus.size()); ++i)
				if (title_visible(i)) return i;
			return -1;
		}

		int title_width(const ui::command& command, render::measure_context* mc, const double scale) const
		{
			const auto label = ui::parse_mnemonic(command.text);
			const auto text_width =
				mc ? mc->measure_text(label.text, render::font_face::dialog, render::text_style::single_line, 100000).cx
				   : static_cast<int>(label.text.size()) * 8;
			return text_width + ui::drawn::scaled(menu_title_padding * 2, scale);
		}

		core::recti title_bounds(const int index, render::measure_context* mc, const double scale) const
		{
			auto left = bounds.left;
			for (int i = 0; i < static_cast<int>(_menus.size()); ++i)
			{
				if (!title_visible(i)) continue;
				const auto width = title_width(*_menus[static_cast<size_t>(i)], mc, scale);
				if (i == index) return {left, bounds.top, left + width, bounds.bottom};
				left += width;
			}
			return {};
		}

		int title_at(const core::pointi loc) const
		{
			auto* const mc = metrics();
			const auto scale = mc ? mc->scale_factor : 1.0;
			auto left = bounds.left;
			for (int i = 0; i < static_cast<int>(_menus.size()); ++i)
			{
				if (!title_visible(i)) continue;
				const auto right = left + title_width(*_menus[static_cast<size_t>(i)], mc, scale);
				if (loc.x >= left && loc.x < right && loc.y >= bounds.top && loc.y < bounds.bottom) return i;
				left = right;
			}
			return -1;
		}

		int title_for_mnemonic(const platform::key key) const
		{
			for (int i = 0; i < static_cast<int>(_menus.size()); ++i)
			{
				if (!title_visible(i)) continue;
				if (ui::parse_mnemonic(_menus[static_cast<size_t>(i)]->text).key == key) return i;
			}
			return -1;
		}

		void select_title(const int index)
		{
			if (!title_visible(index) || _selected == index) return;
			_selected = index;
			invalidate();
		}

		void enter_menu_mode()
		{
			if (_menu_mode) return;
			const auto first = first_title();
			if (first < 0) return;
			_menu_mode = true;
			_selected = first;
			invalidate();
		}

		void leave_menu_mode()
		{
			if (!_menu_mode && _selected < 0) return;
			_menu_mode = false;
			_selected = -1;
			invalidate();
		}

		void move_title(const int direction)
		{
			const auto titles = visible_titles();
			if (titles.empty()) return;
			const auto current = std::ranges::find(titles, _selected);
			if (current == titles.end())
			{
				_selected = titles.front();
			}
			else
			{
				const auto index = static_cast<int>(current - titles.begin());
				const auto next = (index + (direction > 0 ? 1 : static_cast<int>(titles.size()) - 1)) %
				                  static_cast<int>(titles.size());
				_selected = titles[static_cast<size_t>(next)];
			}
			invalidate();
		}

		void open_title(const int index)
		{
			if (!title_visible(index)) return;
			int current = index;

			for (;;)
			{
				if (!title_visible(current)) break;
				const auto& command = _menus[static_cast<size_t>(current)];
				if (!command->enable || !command->menu) break;

				const auto items = command->menu();
				if (items.empty()) break;

				_selected = current;
				_menu_mode = true;
				_menu_open = true;
				_alt_used = true;
				auto* const mc = metrics();
				const auto scale = mc ? mc->scale_factor : 1.0;
				const auto screen = title_bounds(current, mc, scale).offset(screen_offset());

				if (const auto in = input()) in->track_menu(screen, items);
				else if (const auto h = host()) h->track_menu(screen, items);

				// The frame's menu filter cancels the old session after a left/right title move.
				// Re-enter the loop for the newly selected title without leaving menu mode.
				if (_menu_mode && _selected >= 0 && _selected != current)
				{
					current = _selected;
					continue;
				}
				break;
			}

			_menu_open = false;
			_alt_pressed = false;
			leave_menu_mode();
		}

		bool menu_key(const platform::key key)
		{
			if (!_menu_mode) return false;
			if (key == platform::key::left)
			{
				move_title(-1);
				return true;
			}
			if (key == platform::key::right)
			{
				move_title(1);
				return true;
			}
			if (key == platform::key::down || key == platform::key::enter)
			{
				open_title(_selected >= 0 ? _selected : first_title());
				return true;
			}
			if (key == platform::key::escape)
			{
				leave_menu_mode();
				return true;
			}
			if (const auto title = title_for_mnemonic(key); title >= 0)
			{
				_selected = title;
				open_title(title);
				return true;
			}
			return false;
		}

	public:
		explicit menu_bar_control(std::vector<ui::command_ptr> menus) : _menus(std::move(menus))
		{
			traits.kind = ui::control_kind::menu_bar;
			traits.focus_on_click = false;
			traits.first_focus_candidate = false;
		}

		core::sizei measure_content(render::measure_context& mc, const int) const override
		{
			const auto scale = mc.scale_factor;
			int width = 0;
			for (const auto& command : _menus)
				if (command && command->visible) width += title_width(*command, &mc, scale);
			const auto height = mc.text_line_height(render::font_face::dialog) +
			                    ui::drawn::scaled(menu_title_padding, scale);
			return {width, height};
		}

		void paint(render::draw_context& dc, const bool) const override
		{
			const auto scale = dc.scale_factor;
			dc.draw_rect(bounds, ui::drawn::solid(ui::style::colors.menu_background, dc.colors.alpha));
			auto left = bounds.left;
			for (int i = 0; i < static_cast<int>(_menus.size()); ++i)
			{
				const auto& command = _menus[static_cast<size_t>(i)];
				if (!command || !command->visible) continue;
				const auto width = title_width(*command, &dc, scale);
				const core::recti title(left, bounds.top, left + width, bounds.bottom);
				const auto selected = _menu_mode && _selected == i;
				if (selected)
					dc.draw_rect(title,
					             ui::drawn::solid(ui::style::colors.dialog_selected_background, dc.colors.alpha));
				const auto base = command->enable
				                      ? (selected ? ui::style::colors.dialog_selected_text
				                                  : ui::style::colors.menu_text)
				                      : core::average(ui::style::colors.menu_background, ui::style::colors.menu_text);
				const auto label = ui::parse_mnemonic(command->text);
				dc.draw_text(label.text, title, render::font_face::dialog, render::text_style::single_line_center,
				             ui::drawn::solid(base, dc.colors.alpha), {});

				if (_menu_mode || _alt_pressed)
				{
					const auto text_extent = dc.measure_text(label.text, render::font_face::dialog,
					                                         render::text_style::single_line, 100000);
					ui::drawn::draw_mnemonic_underline(dc, label, title.center().x - text_extent.cx / 2,
					                                   title.center().y - text_extent.cy / 2,
					                                   ui::drawn::solid(base, dc.colors.alpha));
				}
				left += width;
			}
		}

		bool in_system_mode() const { return _menu_mode || _menu_open; }

		void cancel_system_mode()
		{
			_alt_pressed = false;
			_alt_used = true;
			_menu_open = false;
			leave_menu_mode();
			invalidate();
		}

		bool on_system_key(const platform::key key, const platform::key_state keys, const bool down)
		{
			if (!platform::alt_activates_menu_bar || first_title() < 0) return false;

			if (key == platform::key::alt)
			{
				if (down)
				{
					// Alt with Ctrl held is AltGr typing, or a Ctrl+Alt shortcut, and opens no menu: a native menu bar
					// neither shows its marks for it nor enters its menu mode when it is let go.
					_alt_pressed = !keys.control;
					_alt_used = keys.control;
					invalidate();
					return true;
				}
				const auto tap = _alt_pressed && !_alt_used;
				_alt_pressed = false;
				if (tap)
				{
					if (_menu_mode || _menu_open)
					{
						_menu_open = false;
						leave_menu_mode();
					}
					else enter_menu_mode();
				}
				invalidate();
				return true;
			}

			if (down && _alt_pressed) _alt_used = true;

			if (key == platform::key::f10)
			{
				if (down) enter_menu_mode();
				return true;
			}

			if (!down) return _menu_mode || _menu_open;
			if (keys.alt && !keys.control)
			{
				if (const auto title = title_for_mnemonic(key); title >= 0)
				{
					_alt_used = true;
					enter_menu_mode();
					_selected = title;
					open_title(title);
					return true;
				}
			}

			if (_menu_mode || _menu_open)
			{
				(void)menu_key(key);
				return true;
			}
			return false;
		}

		bool on_event(const ui::control_event& event) override
		{
			return ui::dispatch(event, [this](const ui::key_event& e) -> bool { return menu_key(e.key); },
			                    [this](const ui::pointer_down_event& e)
			{
				if (_alt_pressed) _alt_used = true;
				const auto title = title_at(e.loc);
				if (!title_visible(title) || !_menus[static_cast<size_t>(title)]->enable) return;
				enter_menu_mode();
				_selected = title;
				open_title(title);
			}, [this](const ui::pointer_move_event& e)
			{
				if (!_menu_mode && !_menu_open) return;
				const auto title = title_at(e.loc);
				if (title < 0) return;
				if (_menu_open && title != _selected)
					if (auto* const h = host()) h->menu_title_hovered();
				select_title(title);
			});
		}

		std::vector<ui::menu_bar_title> titles() const
		{
			auto* const mc = metrics();
			const auto scale = mc ? mc->scale_factor : 1.0;
			std::vector<ui::menu_bar_title> result;

			for (int i = 0; i < static_cast<int>(_menus.size()); ++i)
			{
				if (!title_visible(i)) continue;
				const auto& command = _menus[static_cast<size_t>(i)];
				result.push_back(
					{command, ui::parse_mnemonic(command->text).text, title_bounds(i, mc, scale).offset(origin())});
			}

			return result;
		}
	};
}

ui::control_ptr ui::make_menu_bar(std::vector<ui::command_ptr> menus)
{
	return std::make_unique<menu_bar_control>(std::move(menus));
}

std::vector<ui::menu_bar_title> ui::menu_bar_titles(const control& bar)
{
	return bar.traits.kind == control_kind::menu_bar ? static_cast<const menu_bar_control&>(bar).titles()
	                                                 : std::vector<menu_bar_title>{};
}

platform::keyboard_accelerator_t ui::pressed_key(const platform::key key, const platform::key_state keys)
{
	uint32_t state = 0;
	if (keys.control) state |= platform::keyboard_accelerator_t::control;
	if (keys.shift) state |= platform::keyboard_accelerator_t::shift;
	if (keys.alt) state |= platform::keyboard_accelerator_t::alt;
	if (keys.meta) state |= platform::keyboard_accelerator_t::meta;
	return {key, state};
}

bool ui::accelerator_matches(const platform::keyboard_accelerator_t& accelerator, const platform::key key,
                             const platform::key_state keys)
{
	const auto normalized = platform::normalize_numpad(key);
	const auto bound = platform::normalize_numpad(accelerator.key);
	if (bound == platform::key::none || bound != normalized) return false;

	const auto state = accelerator.key_state;
	return ((state & platform::keyboard_accelerator_t::control) != 0) == keys.control &&
	       ((state & platform::keyboard_accelerator_t::shift) != 0) == keys.shift &&
	       ((state & platform::keyboard_accelerator_t::alt) != 0) == keys.alt &&
	       ((state & platform::keyboard_accelerator_t::meta) != 0) == keys.meta;
}

std::string ui::format_chord(const platform::keyboard_accelerator_t& first,
                             const platform::keyboard_accelerator_t& second)
{
	return platform::format_keyboard_accelerator({first}) + " " + platform::format_keyboard_accelerator({second});
}

bool ui::key_chords::key(const platform::key key, const platform::key_state keys, const bindings& bound)
{
	if (_held)
	{
		if (keys.repeat && accelerator_matches(*_held, key, keys)) return true;
		_held.reset();
	}

	if (_pending)
	{
		if (is_modifier(key) || (keys.repeat && accelerator_matches(*_pending, key, keys))) return true;

		const auto first = *_pending;
		_pending.reset();
		if (waiting) waiting({});
		if (key == platform::key::escape && !keys.has_command_modifier() && !keys.shift) return true;

		const auto second = pressed_key(key, keys);
		if (bound.complete && bound.complete(first, second)) _held = second;
		else if (unknown)
			unknown(platform::format_keyboard_accelerator({first}), platform::format_keyboard_accelerator({second}));
		return true;
	}

	if (is_modifier(key) || keys.repeat) return false;
	const auto first = pressed_key(key, keys);
	if (!bound.begins || !bound.begins(first)) return false;

	_pending = first;
	if (waiting) waiting(platform::format_keyboard_accelerator({first}));
	return true;
}

void ui::key_chords::cancel()
{
	_held.reset();
	if (!_pending) return;
	_pending.reset();
	if (waiting) waiting({});
}

namespace
{
	platform::app_menu_role infer_menu_role(const ui::command& cmd, const std::string_view clean_title)
	{
		const auto has_token = [](const std::string_view hay, const std::string_view needle)
		{
			return core::icmp(hay, needle) == 0;
		};
		if (has_token(cmd.id, "app_exit") || has_token(cmd.id, "file_exit") || has_token(cmd.id, "exit") ||
		    has_token(cmd.id, "quit") || has_token(clean_title, "Exit") || has_token(clean_title, "Quit"))
			return platform::app_menu_role::quit;
		if (has_token(cmd.id, "app_about") || has_token(cmd.id, "help_about") || has_token(cmd.id, "about") ||
		    (clean_title.size() >= 6 && core::icmp(clean_title.substr(0, 6), "About ") == 0))
			return platform::app_menu_role::about;
		if (has_token(cmd.id, "app_options") || has_token(cmd.id, "app_settings") || has_token(cmd.id, "options") ||
		    has_token(cmd.id, "settings") || has_token(cmd.id, "preferences") || has_token(clean_title, "Options...") ||
		    has_token(clean_title, "Settings...") || has_token(clean_title, "Preferences..."))
			return platform::app_menu_role::settings;
		return platform::app_menu_role::none;
	}
}

std::vector<platform::app_menu_item> ui::build_app_menu_items(const std::span<const command_ptr> cmds)
{
	std::vector<platform::app_menu_item> out;
	out.reserve(cmds.size());
	for (const auto& cmd : cmds)
	{
		if (!cmd)
		{
			out.push_back({.separator = true});
			continue;
		}
		ui::update_command(*cmd);
		if (!cmd->visible) continue;

		if (!cmd->buttons.empty())
		{
			auto sub = build_app_menu_items(cmd->buttons);
			out.insert(out.end(), std::make_move_iterator(sub.begin()), std::make_move_iterator(sub.end()));
			continue;
		}

		platform::app_menu_item item;
		item.title = ui::parse_mnemonic(cmd->text).text;
		item.id = cmd->id;
		item.role = cmd->role != platform::app_menu_role::none ? cmd->role : infer_menu_role(*cmd, item.title);
		item.enabled = cmd->enable;
		item.checked = cmd->checked;
		if (!cmd->accelerators.empty()) item.accelerator = cmd->accelerators.front();

		item.on_update = [cmd](platform::app_menu_item& target)
		{
			ui::update_command(*cmd);
			target.title = ui::parse_mnemonic(cmd->text).text;
			target.enabled = cmd->enable && cmd->visible;
			target.checked = cmd->checked;
			if (!cmd->accelerators.empty()) target.accelerator = cmd->accelerators.front();
			else target.accelerator.reset();
		};

		if (cmd->menu)
		{
			item.children = build_app_menu_items(cmd->menu());
			item.on_open = [cmd]
			{
				return build_app_menu_items(cmd->menu());
			};
		}
		else
		{
			item.invoke = [cmd]
			{
				ui::run_command(cmd);
			};
		}
		out.push_back(std::move(item));
	}
	return out;
}

void ui::publish_app_menu_bar(const std::span<const command_ptr> menus)
{
	if (!platform::has_global_menu_bar()) return;
	const auto items = build_app_menu_items(menus);
	platform::set_app_menu_bar(items);
}

void ui::publish_app_menu_bar(const command_ptr& menu)
{
	if (!menu || !platform::has_global_menu_bar()) return;
	const std::array<command_ptr, 1> menus{menu};
	publish_app_menu_bar(menus);
}

void ui::publish_app_menu_bar(const command_set& commands)
{
	publish_app_menu_bar(commands.menus());
}
