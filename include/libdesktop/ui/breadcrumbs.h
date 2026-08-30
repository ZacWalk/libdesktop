// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Where something is, as an address box shows it while nobody is typing in it: a part for each step of the
// way down to it - a folder, the folders in it, a file - with a press on a part handed to the application, which
// opens a pick of what is there, and a press beside them asking for the box to be typed in. The parts nearest the
// root give way first, behind one that lists them, so the last always shows. The chrome's search, chevron and more
// glyphs lead, separate and stand for what gave way; where the application gives none, characters stand in.

#pragma once

#include "libdesktop/ui.h"
#include "libdesktop/ui/controls.h"

#include <functional>
#include <string>
#include <vector>

namespace ui
{
	class breadcrumbs final : public control
	{
	public:
		struct crumb
		{
			std::string text;
			icon_index icon{};
		};

		struct events
		{
			// A part was pressed: which, and where it is on screen, for a pick dropped down under it.
			std::function<void(size_t index, core::recti screen_bounds)> pressed;
			// A press beside the parts: the box is to be typed in.
			std::function<void()> edit;
		};

		explicit breadcrumbs(events e);

		void crumbs(std::vector<crumb> value);
		[[nodiscard]] const std::vector<crumb>& crumbs() const { return _crumbs; }
		// Said, dimmed, when there are no parts: what typing here does.
		void cue(std::string text);
		// Said, dimmed, at the end: the key that opens the box. It gives way before any part does.
		void hint(std::string text);
		[[nodiscard]] const std::string& hint() const { return _hint; }

		// How many parts gave way at the start, and where each part, the one listing those and the hint are, in the
		// control's coordinates: empty for one not shown.
		[[nodiscard]] size_t hidden() const { return _hidden; }
		[[nodiscard]] core::recti crumb_bounds(size_t index) const;
		[[nodiscard]] core::recti overflow_bounds() const { return _overflow; }
		[[nodiscard]] core::recti hint_bounds() const { return _hint_bounds; }

		// What a press at loc does, as a click there: public for tests.
		void press(core::pointi loc);

		core::sizei measure_content(render::measure_context& mc, int width_limit) const override;
		void paint(render::draw_context& dc, bool focused) const override;
		bool can_focus() const override { return false; }
		void on_placed(render::measure_context& mc) override;
		void on_pointer_down(const platform::pointer_event& /*e*/) override;
		void on_pointer_move(const platform::pointer_event& /*e*/) override;
		void on_pointer_leave(const platform::pointer_event& /*e*/) override;
		platform::cursor cursor_at(core::pointi loc) const override;

	private:
		void arrange(render::measure_context& mc);
		void show_hidden();
		[[nodiscard]] int crumb_at(core::pointi loc) const;

		events _events;
		std::vector<crumb> _crumbs;
		std::vector<core::recti> _bounds;
		std::vector<core::recti> _separators;
		std::string _cue;
		std::string _hint;
		core::recti _leading;
		core::recti _overflow;
		core::recti _hint_bounds;
		size_t _hidden = 0;
		// The part under the pointer: its index, -2 for the one listing those that gave way, -1 for none.
		int _hot = -1;
	};

	using breadcrumbs_ptr = std::shared_ptr<breadcrumbs>;
}
