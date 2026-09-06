// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: An interface composed in a few lines: columns, rows and stacks of what they hold, laid out by flex; text,
// links and icons; and the controls, each made with what it shows and what it tells, and every style left as it is
// unless asked. Each returns the element or control it makes, which goes on into the tree, and which an application
// that changes it later keeps.

#pragma once

#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/tab_view.h"

#include <concepts>
#include <type_traits>

namespace ui
{
	// How a column or a row lays out what it holds, in logical units. Fields go in this order where they are named.
	struct flex_options
	{
		flex_justify justify = flex_justify::start;
		// How what it holds sits across its line: automatic stretches it across a column and centres it in a row.
		flex_align align = flex_align::automatic;
		// What does not fit the width goes on to another line.
		bool wrap = false;
		int gap = 0;
		// Inside its edges.
		int padding = 0;
		// It takes what its own line leaves.
		bool grow = false;
	};

	// What a column, a row and a stack hold: a unique_ptr element or control, a vector of them, or nothing - a null
	// left out, so an element shown only sometimes is written in place.
	template <class T>
	concept composable = std::convertible_to<T, element_ptr> || std::convertible_to<T, std::vector<element_ptr>>;

	// Captures a non-owning pointer to a composed element or control while transferring ownership into a container:
	//   ui::edit* name = nullptr;
	//   return ui::column(ui::bind(name, ui::text_input("World")), ...);
	template <class E> std::unique_ptr<E> bind(E*& out, std::unique_ptr<E> e) noexcept
	{
		out = e.get();
		return e;
	}

	namespace detail
	{
		elements_ptr make_flex(flex_direction direction, const flex_options& options);
		elements_ptr make_stack(flex_align align);

		template <composable T> void add_composed(elements& to, T&& item)
		{
			if constexpr (std::convertible_to<T, element_ptr>)
			{
				if (element_ptr e = std::forward<T>(item)) to.add(std::move(e));
			}
			else
			{
				std::vector<element_ptr> list = std::forward<T>(item);
				for (auto& e : list)
					if (e) to.add(std::move(e));
			}
		}
	}

	// What it holds one above another, each as wide as the column unless options align it otherwise.
	template <composable... Items> elements_ptr column(const flex_options& options, Items&&... items)
	{
		auto result = detail::make_flex(flex_direction::column, options);
		(detail::add_composed(*result, std::forward<Items>(items)), ...);
		return result;
	}

	template <composable... Items> elements_ptr column(Items&&... items)
	{
		return column(flex_options{}, std::forward<Items>(items)...);
	}

	// What it holds side by side, each centred across the row unless options align it otherwise.
	template <composable... Items> elements_ptr row(const flex_options& options, Items&&... items)
	{
		auto result = detail::make_flex(flex_direction::row, options);
		(detail::add_composed(*result, std::forward<Items>(items)), ...);
		return result;
	}

	template <composable... Items> elements_ptr row(Items&&... items)
	{
		return row(flex_options{}, std::forward<Items>(items)...);
	}

	// What it holds over one another, the first at the back: each fills the stack, or - aligned otherwise, by align
	// or its own align_self - is as large as it asks and sits at that end of the stack, or in its middle. The pointer
	// goes to the one in front.
	template <composable... Items> elements_ptr stack(const flex_align align, Items&&... items)
	{
		auto result = detail::make_stack(align);
		(detail::add_composed(*result, std::forward<Items>(items)), ...);
		return result;
	}

	template <composable... Items> elements_ptr stack(Items&&... items)
	{
		return stack(flex_align::stretch, std::forward<Items>(items)...);
	}

	// The element laid out as layout says besides how it was: ui::item(e, ui::flex_item::shrink).
	template <class E> std::unique_ptr<E> item(std::unique_ptr<E> e, const flex_item_layout& layout)
	{
		if (e) e->flex = e->flex | layout;
		return e;
	}

	// The element taking what its line leaves, shared with others that grow by their weights.
	template <class E> std::unique_ptr<E> grow(std::unique_ptr<E> e, const float weight = 1.0f)
	{
		if (e) e->flex.grow = weight;
		return e;
	}

	// Room: as much as its line leaves, or a fixed length along it.
	element_ptr spacer();
	element_ptr spacer(int length);
	// A line across a column, or down a row.
	element_ptr divider();
	element_ptr vertical_divider();
	// The content, scrolled up and down by the wheel and its bar where it is taller than the room it is given. It
	// shrinks to what its line leaves; grow lets it take more.
	element_ptr scroll(element_ptr content);

	// Text on one line; a heading in the title face; and text wrapped to the width it is given.
	std::unique_ptr<text_element> label(std::string_view text);
	std::unique_ptr<text_element> heading(std::string_view text);
	std::unique_ptr<text_element> text(std::string_view text);
	// Text that runs on_click when clicked.
	std::unique_ptr<link_element> link(std::string_view text, core::move_only_function<void()> on_click);
	// A glyph of the icon font.
	element_ptr icon(icon_index glyph);

	enum class button_role : uint8_t
	{
		normal,
		// The default button, drawn in the accent, which Return presses in a dialog.
		primary,
	};

	// A button; text's & marks the key that presses it in a dialog. With an icon, the glyph before its text.
	button_ptr push_button(std::string_view text, core::move_only_function<void()> on_click,
	                       button_role role = button_role::normal);
	button_ptr push_button(icon_index icon, std::string_view text, core::move_only_function<void()> on_click,
	                       button_role role = button_role::normal);
	// A command link: a large button with an icon, a title and a line of details under it, for a choice a dialog
	// offers among few.
	button_ptr command_link(icon_index icon, std::string_view title, std::string_view details,
	                        core::move_only_function<void()> on_click);
	button_ptr checkbox(std::string_view text, bool checked, core::move_only_function<void(bool)> on_change = {});
	// A radio button of group, the radio buttons a frame shows checking one per group: what an application lays out
	// itself where radio_group's column or row does not serve. Small ids are the application's; radio_group numbers
	// its own apart from them.
	button_ptr radio_button(std::string_view text, bool checked, core::move_only_function<void(bool)> on_change = {},
	                        int group = radio_group_default);
	// Radio buttons, one for each of options with the one selected checked, in a group of their own: the arrows move
	// along the group, checking the button they land on, and on_change hears the option checked. Laid out down a
	// column, or along a row.
	elements_ptr radio_group(const std::vector<std::string>& options, int selected,
	                         core::move_only_function<void(int)> on_change = {},
	                         flex_direction direction = flex_direction::column);
	// An edit of a line of text, which tells on_change of what is typed; and one of many lines, which takes Return.
	edit_ptr text_input(std::string_view text, core::move_only_function<void(const std::string&)> on_change = {},
	                    const edit_styles& styles = {});
	edit_ptr text_area(std::string_view text, core::move_only_function<void(const std::string&)> on_change = {},
	                   edit_styles styles = {});
	// A slider from min to max at value, which tells on_change of each value it is moved to: tracking while a drag
	// goes on, and not once it settles - the drag released, or each step of the keys.
	slider_control_ptr slider(int value, int min, int max,
	                          core::move_only_function<void(int value, bool tracking)> on_change = {});
	date_time_control_ptr date_input(core::date_t value, core::move_only_function<void(core::date_t)> on_change = {},
	                                 bool include_time = false);
	namespace detail
	{
		tab_view_ptr make_tabs(std::vector<tab_page> pages, tab_events events, tab_styles styles);
	}

	// Pages under a strip of their tabs, one shown at a time - the first, until select shows another. events.selected
	// hears the page the user chooses; where events.close is empty, a tab's close button takes its page out.
	template <std::same_as<std::vector<tab_page>> Pages>
	tab_view_ptr tabs(Pages pages, tab_events events = {}, tab_styles styles = {})
	{
		return detail::make_tabs(std::move(pages), std::move(events), std::move(styles));
	}
	template <size_t N> tab_view_ptr tabs(tab_page (&&pages)[N], tab_events events = {}, tab_styles styles = {})
	{
		std::vector<tab_page> vec;
		vec.reserve(N);
		for (auto& page : pages) vec.push_back(std::move(page));
		return detail::make_tabs(std::move(vec), std::move(events), styles);
	}
	// One of items, chosen from a list that drops down; on_change hears the one the user chooses.
	dropdown_list_ptr dropdown(std::vector<std::string> items, int selected = 0,
	                           core::move_only_function<void(int)> on_change = {});
	// How far work has got, from 0 to 1; nullopt slides while how much is unknown.
	progress_bar_ptr progress(std::optional<double> fraction = 0.0);
}
