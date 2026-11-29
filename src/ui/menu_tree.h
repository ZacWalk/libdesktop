// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include "libdesktop/ui/command.h"

#include <vector>

namespace ui::detail
{
	enum class menu_walk
	{
		descend,
		prune,
		found,
	};

	// A button row replaces the ordinary menu item. Keep the traversal bounded even if a menu returns itself.
	template <class State, class Visit>
	command_ptr walk_menu(const std::vector<command_ptr>& commands, const State& parent, const Visit& visit,
	                      const int remaining = 8)
	{
		for (const auto& command : commands)
		{
			if (!command) continue;
			auto child = parent;
			const auto action = visit(command, child);
			if (action == menu_walk::found) return command;
			if (action == menu_walk::prune || remaining == 0) continue;

			if (!command->buttons.empty())
			{
				if (auto found = walk_menu(command->buttons, child, visit, remaining - 1)) return found;
			}
			else if (command->menu)
			{
				if (auto found = walk_menu(command->menu(), child, visit, remaining - 1)) return found;
			}
		}
		return {};
	}
}
