// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Running a command - from a menu, a toolbar, a key, a link or an agent - the keys it shows, and the command
// set that finds commands by id and runs them by their keys and chords.

#include "libdesktop/ui.h"
#include "libdesktop/ui/menu_bar.h"
#include "menu_tree.h"

#include <variant>

namespace
{
	std::function<void(const ui::command&)>& command_listener()
	{
		static std::function<void(const ui::command&)> listener;
		return listener;
	}

	std::function<void(const ui::command&)>& start_listener()
	{
		static std::function<void(const ui::command&)> listener;
		return listener;
	}

	bool same_key(const platform::keyboard_accelerator_t& a, const platform::keyboard_accelerator_t& b)
	{
		return a.key != platform::key::none && platform::normalize_numpad(a.key) == platform::normalize_numpad(b.key) &&
		       a.key_state == b.key_state;
	}

	bool binds(const ui::command& command, const platform::keyboard_accelerator_t& key)
	{
		return std::ranges::any_of(command.accelerators,
		                           [&key](const platform::keyboard_accelerator_t& a) { return same_key(a, key); });
	}

	bool binds(const ui::command& command, const platform::key key, const platform::key_state keys)
	{
		return std::ranges::any_of(command.accelerators, [key, keys](const platform::keyboard_accelerator_t& a)
		{ return ui::accelerator_matches(a, key, keys); });
	}

}

std::string ui::accelerator_text(const command& c)
{
	if (!c.accelerator_text.empty()) return c.accelerator_text;
	if (c.accelerators.empty()) return {};
	if (c.chord.key != platform::key::none) return format_chord(c.chord, c.accelerators.front());
	return platform::format_keyboard_accelerator(c.accelerators);
}

std::string ui::primary_accelerator_text(const command& c)
{
	if (!c.accelerator_text.empty() || c.chord.key != platform::key::none || c.accelerators.size() < 2)
		return accelerator_text(c);
	return platform::format_keyboard_accelerator({c.accelerators.front()});
}

ui::command_result ui::run_command(command_ptr c)
{
	if (!c) return {command_outcome::not_run, "there is no command"};

	command_result result{command_outcome::ran, {}};
	bool attempted = false;
	const auto failed = [&](const std::exception& e)
	{
		core::log("run_command", std::format("{} failed: {}", c->id.empty() ? c->text : c->id, e.what()));
		if (result) result = {command_outcome::failed, e.what()};
	};
	try
	{
		update_command(*c);
		if (!c->enable)
			return {command_outcome::not_run,
			        c->disabled_reason.empty() ? "it is not offered here" : c->disabled_reason};
		if (!c->invoke) return {command_outcome::not_run, "it has no action"};

		command_scope active;
		// What the command runs may change the command itself - a menu rebuilt, a toolbar's commands replaced - so the
		// call is made on a copy.
		const auto invoke = c->invoke;

		if (const auto starting = start_listener()) starting(*c);
		attempted = true;
		invoke();
	}
	catch (const std::exception& e)
	{
		failed(e);
	}

	if (attempted)
	{
		try
		{
			if (const auto listener = command_listener()) listener(*c);
		}
		catch (const std::exception& e)
		{
			failed(e);
		}
	}
	return result;
}

void ui::on_command_run(std::function<void(const command&)> listener)
{
	command_listener() = std::move(listener);
}

void ui::on_command_start(std::function<void(const command&)> listener)
{
	start_listener() = std::move(listener);
}

void ui::command_set::add(command_ptr command)
{
	if (!command) return;

	if (!command->id.empty())
	{
		const auto same = std::ranges::find_if(_added,
		                                       [&command](const command_ptr& c) { return c->id == command->id; });

		if (same != _added.end())
		{
			*same = std::move(command);
			return;
		}
	}

	_added.push_back(std::move(command));
}

void ui::command_set::add(const std::vector<command_ptr>& commands)
{
	for (const auto& c : commands) add(c);
}

void ui::command_set::add_menus(std::vector<command_ptr> menus)
{
	for (auto& m : menus)
		if (m) _menus.push_back(std::move(m));
}

ui::command_ptr ui::command_set::find(const std::string_view id) const
{
	if (id.empty()) return nullptr;
	const auto added = std::ranges::find_if(_added, [id](const command_ptr& c) { return c->id == id; });
	if (added != _added.end()) return *added;
	return detail::walk_menu(_menus, std::monostate{}, [id](const command_ptr& c, auto&)
	{ return c->id == id ? detail::menu_walk::found : detail::menu_walk::descend; });
}

bool ui::command_set::key(const platform::key key, const platform::key_state keys,
                          const core::function_ref<bool(const command&)> may_run)
{
	const auto find_binding = [this, &may_run](const auto& matches, const bool reserves_chord) -> command_ptr
	{
		const auto eligible = [&may_run, reserves_chord](const command& c)
		{
			return (reserves_chord || (c.enable && c.invoke)) && (!may_run || may_run(c));
		};
		for (const auto& c : _added)
		{
			if (!matches(*c)) continue;
			update_command(*c);
			if (eligible(*c)) return c;
		}
		return detail::walk_menu(_menus, std::monostate{}, [&matches, &eligible](const command_ptr& c, auto&)
		{
			update_command(*c);
			if (!c->visible) return detail::menu_walk::prune;
			if (matches(*c) && eligible(*c)) return detail::menu_walk::found;
			return c->enable ? detail::menu_walk::descend : detail::menu_walk::prune;
		});
	};
	const auto find_chord =
		[&find_binding](const platform::keyboard_accelerator_t& first, const platform::keyboard_accelerator_t* second)
	{
		return find_binding([&](const command& c)
		{ return same_key(c.chord, first) && (!second || binds(c, *second)); }, true);
	};

	key_chords::bindings bound;
	bound.begins = [&find_chord](const platform::keyboard_accelerator_t& first)
	{
		return find_chord(first, nullptr) != nullptr;
	};
	bound.complete =
		[&find_chord](const platform::keyboard_accelerator_t& first, const platform::keyboard_accelerator_t& second)
	{
		const auto c = find_chord(first, &second);
		if (!c) return false;
		run_command(c);
		return true;
	};

	if (_chords.key(key, keys, bound)) return true;

	const auto c = find_binding([key, keys](const command& candidate)
	{
		// A chord's second key alone is not the command's.
		return candidate.chord.key == platform::key::none && binds(candidate, key, keys);
	}, false);
	if (!c) return false;
	run_command(c);
	return true;
}
