// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Hierarchical key-value property tree with connector spines, expandable containers,
// prose/raw text details, embedded detail elements, copy-as-text, and a numeric matrix element.

#pragma once

#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/selectable_text.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ui
{
	// A container is opened by default only while it stays small enough to read at a glance; beyond
	// that the user asks for it.
	inline constexpr int default_property_tree_auto_expand_limit = 32;

	// Persistent expand/collapse state shared across rebuilds of a property tree.
	struct property_tree_state
	{
		std::unordered_map<std::string, bool> expanded;
		std::function<void()> invalidate;
		// The selection the prose of the tree shares with the other texts of the panel it is in, which the panel's
		// owner answers Copy from: one of the tree's own where it is not given one.
		selectable_texts_ptr texts;
	};

	using property_tree_state_ptr = std::shared_ptr<property_tree_state>;

	struct property_tree_row
	{
		std::string key;
		std::string value;
		std::string shape;
		std::string detail;
		std::string id;
		int depth = 0;
		bool container = false;
		bool open_by_default = false;
		bool is_raw = false; // detail holds original packet text rather than a formatted dump
		// value is a one-line preview; detail holds the full prose text, which opens as a selectable_text named by id
		// where there is no detail_element.
		bool prose = false;
		element_ptr detail_element;
	};

	// Renders an array of 16-bit unsigned integers as a right-aligned grid in the code font.
	class numeric_table_element final : public element
	{
		std::vector<uint16_t> _values;
		int _columns = 1;
		mutable int _cell_width = 0;
		mutable int _line_height = 0;
		mutable int _table_width = 0;

	public:
		numeric_table_element(std::vector<uint16_t> values, int columns);

		void render(render::draw_context& dc, core::pointi element_offset) const override;
		core::sizei measure(render::measure_context& mc, int width_limit) const override;
	};

	// Nesting is carried by connector lines drawn from each parent down through its children, so the
	// listing owns its own rows, measurement, hit testing and expansion rather than composing cells.
	class property_tree_element : public element
	{
		static constexpr int col_padding = 8;
		// One bit of spines per connector column. Deeper rows draw no spine beyond the last column.
		static constexpr int max_spine_columns = 32;

		struct row
		{
			std::string key;
			std::string value;
			std::string shape;
			std::string detail;
			std::string id;
			int depth = 0;
			int child_count = 0;
			bool container = false;
			bool expandable = false;
			bool last_sibling = true;
			bool default_open = false;
			bool is_raw = false;
			bool prose = false;
			element_ptr detail_element;
		};

		struct visible_row
		{
			int index = 0;
			int top = 0;
			int height = 0;
			int detail_height = 0;
			int detail_width = 0;
			uint32_t spines = 0;
			bool open = false;
		};

		std::vector<row> _rows;
		property_tree_state_ptr _tree_state;
		int _auto_expand_limit = default_property_tree_auto_expand_limit;

		mutable std::vector<visible_row> _visible;
		mutable int _line_height = 0;
		mutable int _indent = 0;
		mutable int _key_width = 0;
		mutable int _value_width = 0;
		mutable int _shape_width = 0;
		mutable int _detail_left = 0;
		mutable int _total_height = 0;
		int _hot = -1;

		[[nodiscard]] bool is_row_open(const row& r) const;

	public:
		property_tree_element(std::vector<property_tree_row> rows, property_tree_state_ptr tree_state,
		                      const element_options& options = flex_item::stretch,
		                      int auto_expand_limit = default_property_tree_auto_expand_limit);

		void dispatch_event(const element_event& event) override;
		void visit_children(core::function_ref<void(element&)> visit) const override;
		core::pointi children_offset() const override { return bounds.top_left(); }
		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		controller_ptr controller_from_location(element_host& host, core::pointi loc, core::pointi element_offset,
		                                        hit_test_context& ctx) override;

		// Reproduces the listing as text: every row indented as drawn, with prose and raw packets included.
		[[nodiscard]] std::string copy_text(std::string_view title) const;
		[[nodiscard]] int row_from_location(core::pointi loc, core::pointi element_offset) const;
		[[nodiscard]] int hot() const noexcept { return _hot; }
		void set_hot(const int visible_index) noexcept { _hot = visible_index; }
		void toggle(int visible_index);
		[[nodiscard]] size_t row_count() const noexcept { return _rows.size(); }
		[[nodiscard]] size_t visible_row_count() const noexcept { return _visible.size(); }
		[[nodiscard]] bool is_visible_row_open(size_t visible_index) const;
		// The line of each expandable visible row, in the element's coordinate space.
		[[nodiscard]] std::vector<core::recti> expandable_part_bounds() const;
		// Where each link in the prose of the open rows starts, as selectable_text::link_bounds, in the element's
		// coordinate space.
		[[nodiscard]] std::vector<core::recti> link_bounds() const;
	};
}
