// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tab strip and tab view controls: tab appearance, events, standalone tab strips and
// multi-page tab views.

#pragma once

#include "libdesktop/ui/controls.h"

namespace ui
{
	// How a tab strip draws its tabs. Each is the looks every strip's entries share, so a selection never reads as a
	// hover and the keyboard's ring is round what it is on.
	enum class tab_look : uint8_t
	{
		// Each tab an entry of the strip: the chosen one in selection_fill and the one under the pointer in hover_fill,
		// over a rule along the strip's foot.
		strip,
		// The chosen tab raised into the page it shows - the strip's ground lightened - with a line of the accent
		// along its top, as a document's tabs are drawn.
		page,
	};

	// How a tab strip draws its tabs and what it offers. Lengths are logical units, and a colour of 0 is the one the
	// palette and the colours the strip is drawn in give.
	struct tab_styles
	{
		tab_look look = tab_look::strip;
		// Each tab has a button that asks to close it, as a middle click on it does: a document's tabs.
		bool closable = false;
		// A button after the last tab asks for a new one.
		bool add_button = false;
		// The strip takes the keyboard - by a press on a tab, by Tab - to choose with the keys, as a page's tabs do; a
		// document's leave it with the document, whose application steps through them.
		bool takes_keyboard = true;
		// The tabs share the strip's width alike rather than each being as wide as its title; none is wider than
		// max_tab_width where that is set.
		bool fill = false;
		int max_tab_width = 0;
		// The strip's height; 0 for a line of its font with room round it.
		int height = 0;
		// How far the page look rounds a tab's top corners, and how far below the strip's top its tabs start.
		int corner_radius = 0;
		int top_inset = 4;
		render::font_face font = render::font_face::dialog;
		// The chosen tab's font; none for font.
		render::font_face selected_font{};
		// The page look's colours: the chosen tab, the line along its top, its title, the other tabs' titles, and the
		// tab under the pointer.
		core::color32 page = 0;
		core::color32 accent = 0;
		core::color32 text = 0;
		core::color32 dim_text = 0;
		core::color32 hover = 0;

		bool operator==(const tab_styles&) const = default;
	};

	// What a tab strip tells its owner: the tab the user chose, by a press or the keys; and what the user asks of it -
	// to close a tab, by its button or a middle click, or for a new one - which the owner does, or does not, and gives
	// the strip its tabs again. Each member has an initializer, so a designated initializer naming only some leaves
	// GCC's -Wextra quiet.
	struct tab_events
	{
		std::function<void(int)> selected{};
		std::function<void(int)> close{};
		std::function<void()> add{};
	};

	// A row of tabs, one chosen: what a tab view shows over its pages, or alone over what an application shows of the
	// tab chosen itself - a document's view. A press chooses a tab. While it has the keyboard, Left and Right, and
	// Ctrl+Tab, Ctrl+Page Down, Ctrl+Shift+Tab and Ctrl+Page Up, choose the next and the one before, round from one end
	// to the other, and Home and End the first and the last.
	class tab_strip : public control
	{
	public:
		// The tabs it shows and the one chosen, -1 for none, as its owner's model has them: nothing is reported.
		void tabs(std::vector<std::string> titles, int selected);
		[[nodiscard]] const std::vector<std::string>& titles() const;
		[[nodiscard]] int selected() const;
		// Chooses a tab from code, which is not reported.
		void select(int index);
		// How it draws its tabs and what it offers, which an application whose fonts follow its scale gives it again as
		// the scale changes; laid out again then, it arranges its tabs anew.
		[[nodiscard]] const tab_styles& styles() const;
		void styles(const tab_styles& value);
		// Where a tab is, its close button and the button that adds one, in the frame's client pixels - empty where
		// there is none - for whoever works the strip from outside it: an agent, a test.
		[[nodiscard]] core::recti tab_bounds(int index) const;
		[[nodiscard]] core::recti close_bounds(int index) const;
		[[nodiscard]] core::recti add_bounds() const;

	protected:
		tab_strip() noexcept { traits.kind = control_kind::tab_strip; }
	};

	using tab_strip_ptr = std::unique_ptr<tab_strip>;

	// A page of a tab view: its tab's title, and what it shows while its tab is chosen.
	struct tab_page
	{
		std::string title;
		element_ptr content;
	};

	// A tab strip over the page of the tab chosen, one page shown at a time. It is as tall as its tallest page, so
	// choosing another moves nothing round it. Ctrl+Tab and the keys beside it reach it from any control on a page that
	// leaves them, and the keyboard on a page that is put away goes to the strip.
	class tab_view : public element
	{
	public:
		[[nodiscard]] int selected() const;
		// Shows another page from code; the owner is not told.
		void select(int index);
		[[nodiscard]] size_t size() const;
		[[nodiscard]] element* page(int index) const;
		void add(tab_page added);
		// Takes a page out: the one after it shows where it was shown, or else the one before.
		void remove(int index);
		void title(int index, std::string_view text);
		[[nodiscard]] tab_strip* strip() const;

	protected:
		tab_view() = default;
	};

	using tab_view_ptr = std::unique_ptr<tab_view>;

	// A strip of tabs made apart from any frame, over what the application shows of the one chosen.
	tab_strip_ptr make_tab_strip(std::vector<std::string> titles, int selected, tab_events events,
	                             const tab_styles& styles = {});
}
