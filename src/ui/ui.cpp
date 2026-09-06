// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The UI layer's own definitions: its globals and hooks, and the theme's colours.

#include "libdesktop/ui.h"

#include "animation_internal.h"

core_assert_pod(core::color);
core_assert_movable(core::const_surface_ptr);

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	std::atomic_int commands_running = 0;
	std::atomic_int menus_open = 0;
	core::date_t started;

	ui::style::theme installed_theme;
	ui::chrome_icon_set installed_chrome_icons{};

	// A step is moved out of its entry while it runs, so it may start, replace or stop any animation - its own among
	// them - and the generation says whether the entry it returns to is still the one it left.
	struct animation_entry
	{
		std::function<bool()> step;
		uint64_t generation = 0;
	};

	struct animation_registry
	{
		std::unordered_map<const void*, animation_entry> running;
		uint64_t generation = 0;
		int64_t last_step_us = 0;
		// Matches alpha_fade_rate at 60Hz until the first frame sets it.
		float step = 0.333f;
		bool frame_asked = false;
	};

	animation_registry& animations()
	{
		static animation_registry registry;
		return registry;
	}

	void ask_for_frame()
	{
		auto& registry = animations();
		if (registry.frame_asked || registry.running.empty()) return;
		// Outside run's loop nothing is called: a test or a headless caller steps the animations itself.
		registry.frame_asked = platform::request_frame([]
		{
			animations().frame_asked = false;
			ui::step_animations();
			ask_for_frame();
		});
	}

	bool step_each(const double seconds)
	{
		auto& registry = animations();
		registry.step = ui::animation_step(seconds);

		std::vector<const void*> owners;
		owners.reserve(registry.running.size());
		// NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order): each animation steps on its own
		for (const auto& entry : registry.running) owners.push_back(entry.first);

		for (const auto* const owner : owners)
		{
			const auto found = registry.running.find(owner);
			if (found == registry.running.end() || !found->second.step) continue;
			const auto generation = found->second.generation;
			auto step = std::move(found->second.step);
			const auto more = step();
			const auto again = registry.running.find(owner);
			if (again == registry.running.end() || again->second.generation != generation) continue;
			if (more) again->second.step = std::move(step);
			else registry.running.erase(again);
		}

		return !registry.running.empty();
	}
}

bool ui::is_command_active()
{
	return commands_running.load() > 0;
}

bool ui::is_command_running()
{
	// A menu's scope counts it as a command too, so the commands beyond the open menus are the ones running.
	return commands_running.load() > menus_open.load();
}

bool ui::is_menu_active()
{
	return menus_open.load() > 0;
}

ui::command_scope::command_scope()
{
	++commands_running;
}

ui::command_scope::~command_scope()
{
	--commands_running;
}

ui::menu_scope::menu_scope()
{
	++menus_open;
}

ui::menu_scope::~menu_scope()
{
	--menus_open;
}

core::date_t ui::session_start()
{
	return started;
}

void ui::app::mark_session_start()
{
	started = core::utc_now();
}

std::function<bool()>* ui::detail::running_animation(const void* const owner)
{
	auto& running = animations().running;
	const auto found = running.find(owner);
	return found == running.end() ? nullptr : &found->second.step;
}

void ui::detail::stop_animations_where(const core::function_ref<bool(std::function<bool()>& step)> pred)
{
	std::erase_if(animations().running, [&pred](auto& entry) { return entry.second.step && pred(entry.second.step); });
}

void ui::animate(const void* const owner, std::function<bool()> step)
{
	if (!owner || !step) return;
	auto& registry = animations();
	registry.running[owner] = {std::move(step), ++registry.generation};
	ask_for_frame();
}

void ui::stop_animation(const void* const owner)
{
	animations().running.erase(owner);
}

void ui::stop_animations()
{
	animations().running.clear();
}

bool ui::is_animating(const void* const owner)
{
	return animations().running.contains(owner);
}

size_t ui::animation_count()
{
	return animations().running.size();
}

bool ui::step_animations()
{
	auto& registry = animations();
	const auto now = core::now_us();
	const auto seconds = registry.last_step_us == 0
	                         ? 1.0 / 60.0
	                         : std::clamp(static_cast<double>(now - registry.last_step_us) / 1'000'000.0, 1.0 / 240.0,
	                                      1.0 / 15.0);
	registry.last_step_us = now;
	return step_each(seconds);
}

bool ui::step_animations(const double seconds)
{
	animations().last_step_us = core::now_us();
	return step_each(std::max(0.0, seconds));
}

float ui::animation_step()
{
	return animations().step;
}

float ui::animation_step(const double seconds)
{
	return static_cast<float>(1.0 - std::exp(-ui::alpha_fade_rate * std::max(0.0, seconds)));
}

void ui::set_chrome_icons(const chrome_icon_set& icons)
{
	installed_chrome_icons = icons;
}

const ui::chrome_icon_set& ui::chrome_icons()
{
	return installed_chrome_icons;
}

const ui::style::theme& ui::style::colors = installed_theme;

void ui::style::set_palette(const theme& value)
{
	installed_theme = value;
}

void ui::style::install(const system_colors& system)
{
	constexpr core::color32 red = 0xaa2211;
	constexpr core::color32 green = 0x2E8B33;
	constexpr core::color32 orange = 0xCC6611;
	constexpr core::color32 blue = 0x0288D1;
	constexpr core::color32 blue2 = 0x117799;

	auto& t = installed_theme;
	t.dialog_text = 0x00eeeeee;
	t.dialog_selected_text = 0x00ffffff;
	t.dialog_background = 0x00555555;
	t.dialog_selected_background = core::bgr(0x005588EE);
	t.button_background = 0x00444444;
	t.edit_background = system.edit_background;
	t.edit_text = system.edit_text;

	t.sidebar_background = 0x00333333;
	t.bubble_background = 0x00333333;
	t.group_background = 0x00444444;
	t.toolbar_background = 0x00666666;

	t.important_background = core::bgr(orange);
	t.warning_background = core::bgr(red);
	t.success_background = core::bgr(green);
	t.info_background = core::bgr(blue2);

	t.view_background = 0x00333333;
	t.view_selected_background = core::bgr(blue);
	t.view_text = 0x00eeeeee;
	t.match_text = core::rgb(255, 170, 60);

	t.menu_background = 0x00444444;
	t.menu_text = 0x00eeeeee;
	t.menu_shortcut_text = core::bgr(0x006699EE);

	t.desktop_background = system.desktop_background;
}
