// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements numeric_table_element and property_tree_element (hierarchical key-value tree
// with connector spines, expandable containers/details, copy-as-text, and click/hover interaction).

#include "libdesktop/ui/property_tree.h"

#include <algorithm>
#include <array>
#include <charconv>

namespace ui
{
	numeric_table_element::numeric_table_element(std::vector<uint16_t> values, const int columns) :
		_values(std::move(values)), _columns(std::max(1, columns))
	{
	}

	void numeric_table_element::render(render::draw_context& dc, const core::pointi element_offset) const
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto left = logical_bounds.left + std::max(0, (logical_bounds.width() - _table_width) / 2);
		const auto color = core::color(dc.colors.foreground, dc.colors.alpha * 0.77f);

		for (size_t i = 0; i < _values.size(); ++i)
		{
			std::array<char, 5> text{};
			const auto [end, ec] = std::to_chars(text.data(), text.data() + text.size(), _values[i]);
			if (ec != std::errc{}) continue;

			const auto column = static_cast<int>(i % static_cast<size_t>(_columns));
			const auto row = static_cast<int>(i / static_cast<size_t>(_columns));
			const auto cell = core::recti(left + column * _cell_width, logical_bounds.top + row * _line_height,
			                              left + (column + 1) * _cell_width,
			                              logical_bounds.top + (row + 1) * _line_height);
			dc.draw_text(std::string_view(text.data(), static_cast<size_t>(end - text.data())), cell,
			             render::font_face::code, render::text_style::single_line_far, color, {});
		}
	}

	core::sizei numeric_table_element::measure(render::measure_context& mc, const int width_limit) const
	{
		const auto extent = mc.measure_text("65535", render::font_face::code, render::text_style::single_line,
		                                    width_limit);
		_line_height = extent.cy + core::round(2.0 * mc.scale_factor);
		_cell_width = std::min(extent.cx + core::round(8.0 * mc.scale_factor), width_limit / _columns);
		_table_width = _cell_width * _columns;
		const auto rows = core::round_up(static_cast<int>(_values.size()), _columns);
		return {std::min(width_limit, _table_width), rows * _line_height};
	}

	namespace
	{
		// Hovering and clicking are resolved per row, so the whole listing latches one controller and
		// resolves the row from the pointer each time rather than splitting into per-row elements.
		class property_tree_controller final : public controller
		{
			property_tree_element& _control;
			core::pointi _element_offset;
			int _pressed_row = -1;

			void released() noexcept override
			{
				if (_control.hot() != -1)
				{
					_control.set_hot(-1);
					_host.frame().invalidate(_bounds);
				}
			}

		public:
			property_tree_controller(element_host& host, property_tree_element& control,
			                         const core::pointi element_offset, const core::recti bounds) :
				controller(host, control, bounds), _control(control), _element_offset(element_offset)
			{
			}

			void update_hot(const core::pointi loc)
			{
				_last_loc = loc;
				const auto row = _bounds.contains(loc) ? _control.row_from_location(loc, _element_offset) : -1;

				if (row != _control.hot())
				{
					_control.set_hot(row);
					_host.frame().invalidate(_bounds);
				}
			}

			bool on_event(const controller_event& event) override
			{
				return dispatch(event, [this](const pointer_move_event& e) { update_hot(e.loc); },
				                [this](const pointer_down_event& e)
				{
					if (e.button != platform::pointer_button::left) return;
					_last_loc = e.loc;
					_pressed_row = _bounds.contains(e.loc) ? _control.row_from_location(e.loc, _element_offset) : -1;
				}, [this](const pointer_up_event& e)
				{
					if (e.button != platform::pointer_button::left) return;
					const auto row = _bounds.contains(e.loc) ? _control.row_from_location(e.loc, _element_offset) : -1;

					if (row >= 0 && row == _pressed_row) _control.toggle(row);

					_pressed_row = -1;
				});
			}

			platform::cursor cursor() const override
			{
				return _control.hot() >= 0 ? platform::cursor::link : platform::cursor::normal;
			}
		};
	}

	property_tree_element::property_tree_element(std::vector<property_tree_row> rows,
	                                             property_tree_state_ptr tree_state, const element_options& options,
	                                             const int auto_expand_limit) :
		element(options), _tree_state(std::move(tree_state)), _auto_expand_limit(auto_expand_limit)
	{
		if (!_tree_state) _tree_state = std::make_shared<property_tree_state>();
		if (!_tree_state->texts) _tree_state->texts = std::make_shared<selectable_texts>();

		_rows.reserve(rows.size());
		for (auto& r : rows)
		{
			auto& added = _rows.emplace_back();
			added.key = std::move(r.key);
			added.value = std::move(r.value);
			added.shape = std::move(r.shape);
			added.detail = std::move(r.detail);
			added.id = std::move(r.id);
			added.depth = r.depth;
			added.container = r.container;
			added.default_open = r.open_by_default;
			added.is_raw = r.is_raw;
			added.prose = r.prose;
			added.detail_element = std::move(r.detail_element);

			// Prose is read, so it is selected and copied as text, and the addresses in it open.
			if (added.prose && !added.detail_element && !added.detail.empty())
			{
				added.detail_element = std::make_unique<selectable_text>(added.detail, _tree_state->texts, added.id);
			}
		}

		// A container owns every following row until the depth returns to its own level.
		for (size_t i = 0; i < _rows.size(); ++i)
		{
			if (_rows[i].container)
			{
				auto j = i + 1;
				while (j < _rows.size() && _rows[j].depth > _rows[i].depth) ++j;
				_rows[i].child_count = static_cast<int>(j - i - 1);
			}

			_rows[i].expandable = _rows[i].container || !_rows[i].detail.empty() || _rows[i].detail_element;
		}

		std::vector<bool> seen;

		for (auto i = _rows.size(); i-- > 0;)
		{
			const auto depth = static_cast<size_t>(std::max(0, _rows[i].depth));
			if (seen.size() <= depth) seen.resize(depth + 1, false);
			_rows[i].last_sibling = !seen[depth];
			seen[depth] = true;
			for (auto a = depth + 1; a < seen.size(); ++a) seen[a] = false;
		}
	}

	void property_tree_element::dispatch_event(const element_event& event)
	{
		if (event.type != element_event_type::free_graphics_resources && event.type != element_event_type::dpi_changed)
			return;

		for (const auto& r : _rows)
		{
			if (r.detail_element) r.detail_element->dispatch_event(event);
		}
	}

	void property_tree_element::visit_children(core::function_ref<void(element&)> visit) const
	{
		for (const auto& r : _rows)
		{
			if (r.detail_element) visit(*r.detail_element);
		}
	}

	bool property_tree_element::is_row_open(const row& r) const
	{
		const auto found = _tree_state->expanded.find(r.id);
		if (found != _tree_state->expanded.end()) return found->second;
		if (r.default_open) return true;
		return r.container && r.child_count <= _auto_expand_limit;
	}

	bool property_tree_element::is_visible_row_open(const size_t visible_index) const
	{
		return visible_index < _visible.size() && _visible[visible_index].open;
	}

	std::string property_tree_element::copy_text(const std::string_view title) const
	{
		std::string result(title);
		result += '\n';

		for (const auto& r : _rows)
		{
			result.append(static_cast<size_t>(std::max(0, r.depth)) * 2, ' ');
			result += r.key;

			if (r.prose)
			{
				result += ":\n";
				result += r.detail;
				result += '\n';
				continue;
			}

			if (!r.value.empty())
			{
				result += ": ";
				result += r.value;
			}

			if (!r.shape.empty())
			{
				result += "  [";
				result += r.shape;
				result += ']';
			}

			result += '\n';

			if (r.is_raw)
			{
				result += '\n';
				result += r.detail;
				result += '\n';
			}
		}

		return result;
	}

	int property_tree_element::row_from_location(const core::pointi loc, const core::pointi element_offset) const
	{
		const auto y = loc.y - element_offset.y - bounds.top;

		for (size_t i = 0; i < _visible.size(); ++i)
		{
			if (y >= _visible[i].top && y < _visible[i].top + _line_height)
			{
				return _rows[_visible[i].index].expandable ? static_cast<int>(i) : -1;
			}
		}

		return -1;
	}

	void property_tree_element::toggle(const int visible_index)
	{
		if (visible_index < 0 || static_cast<size_t>(visible_index) >= _visible.size()) return;

		const auto& r = _rows[_visible[static_cast<size_t>(visible_index)].index];
		if (!r.expandable) return;

		_tree_state->expanded[r.id] = !is_row_open(r);
		_hot = -1;
		if (_tree_state->invalidate) _tree_state->invalidate();
	}

	std::vector<core::recti> property_tree_element::expandable_part_bounds() const
	{
		std::vector<core::recti> parts;

		for (const auto& v : _visible)
		{
			if (_rows[v.index].expandable)
				parts.emplace_back(bounds.left, bounds.top + v.top, bounds.right, bounds.top + v.top + _line_height);
		}

		return parts;
	}

	std::vector<core::recti> property_tree_element::link_bounds() const
	{
		std::vector<core::recti> links;

		for (const auto& v : _visible)
		{
			const auto& e = _rows[v.index].detail_element;
			if (v.detail_height <= 0 || !e || e->element_content() != content_kind::selectable_text) continue;

			for (const auto& link : static_cast<const selectable_text&>(*e).link_bounds())
			{
				if (!link.is_empty()) links.push_back(link.offset(children_offset()));
			}
		}

		return links;
	}

	void property_tree_element::layout(render::measure_context& mc, const core::recti bounds_in)
	{
		bounds = bounds_in;
		for (const auto& r : _rows)
		{
			if (r.detail_element) r.detail_element->set_style_bit(element_style::visible, false);
		}
		for (const auto& v : _visible)
		{
			const auto& r = _rows[v.index];
			if (v.detail_height <= 0 || !r.detail_element) continue;
			const auto available = std::max(0, bounds.width() - _detail_left);
			// Prose reads from the left as the key does; anything narrower than the row is centred under it.
			const auto width = v.detail_width > 0 && !r.prose ? std::min(v.detail_width, available) : available;
			const auto left = _detail_left + (available - width) / 2;
			r.detail_element->set_style_bit(element_style::visible, true);
			r.detail_element->layout(mc, {left, v.top + _line_height, left + width, v.top + v.height});
		}
	}

	void property_tree_element::render(render::draw_context& dc, const core::pointi element_offset) const
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);
		const auto clr_dim = core::color(dc.colors.foreground, dc.colors.alpha * 0.55f);
		const auto clr_line = core::color(dc.colors.foreground, dc.colors.alpha * 0.3f);
		const auto thickness = std::max(1, core::round(dc.scale_factor));

		for (size_t i = 0; i < _visible.size(); ++i)
		{
			const auto& v = _visible[i];
			const auto top = logical_bounds.top + v.top;
			const auto& r = _rows[v.index];
			const auto mid = top + _line_height / 2;

			for (auto c = 0; c + 1 < r.depth && c < max_spine_columns; ++c)
			{
				if (v.spines & (1u << c))
				{
					const auto x = logical_bounds.left + c * _indent + _indent / 2;
					dc.draw_rect(core::recti(x, top, x + thickness, top + v.height), clr_line);
				}
			}

			if (r.depth > 0)
			{
				const auto x = logical_bounds.left + (r.depth - 1) * _indent + _indent / 2;
				const auto elbow_bottom = r.last_sibling ? mid : top + v.height;
				dc.draw_rect(core::recti(x, top, x + thickness, elbow_bottom), clr_line);
				dc.draw_rect(core::recti(x, mid, logical_bounds.left + r.depth * _indent, mid + thickness), clr_line);
			}

			// The children of an open container hang from a spine that starts under its own row.
			if (v.open && r.container && r.child_count > 0)
			{
				const auto x = logical_bounds.left + r.depth * _indent + _indent / 2;
				dc.draw_rect(core::recti(x, mid, x + thickness, top + v.height), clr_line);
			}

			if (static_cast<int>(i) == _hot)
			{
				dc.draw_rounded_rect(core::recti(logical_bounds.left, top, logical_bounds.right, top + _line_height),
				                     core::color(ui::style::colors.view_selected_background, dc.colors.alpha * 0.25f),
				                     dc.padding1);
			}

			auto x = logical_bounds.left + r.depth * _indent;
			const auto key_right = logical_bounds.left + _key_width - col_padding;

			if (x < key_right)
			{
				dc.draw_text(r.key, core::recti(x, top, key_right, top + _line_height), render::font_face::dialog,
				             render::text_style::single_line, r.container ? clr : clr_dim, {});
			}

			x = logical_bounds.left + _key_width;
			if (!(r.prose && v.open))
			{
				dc.draw_text(r.value, core::recti(x, top, x + _value_width - col_padding, top + _line_height),
				             render::font_face::dialog, render::text_style::single_line, clr, {});
			}

			if (_shape_width > 0)
			{
				x = logical_bounds.left + _key_width + _value_width;
				dc.draw_text(r.shape, core::recti(x, top, x + _shape_width - col_padding, top + _line_height),
				             render::font_face::dialog, render::text_style::single_line_far, clr_dim, {});
			}

			if (v.detail_height > 0 && !r.detail_element)
			{
				const auto detail_top = top + _line_height;
				dc.draw_text(r.detail,
				             core::recti(logical_bounds.left + _detail_left, detail_top, logical_bounds.right,
				                         detail_top + v.detail_height),
				             r.prose ? render::font_face::dialog : render::font_face::code,
				             render::text_style::multiline, r.prose ? clr : clr_dim, {});
			}
		}
		render_children(dc, element_offset);
	}

	core::sizei property_tree_element::measure(render::measure_context& mc, const int width_limit) const
	{
		const auto text_height = mc.text_line_height(render::font_face::dialog);
		_line_height = text_height + core::round(4.0 * mc.scale_factor);
		_indent = text_height;
		_visible.clear();
		_visible.reserve(_rows.size());

		std::vector<bool> spines;
		auto hidden_below = -1;
		auto key_natural = 0;
		auto value_natural = 0;
		auto shape_natural = 0;

		for (size_t i = 0; i < _rows.size(); ++i)
		{
			const auto& r = _rows[i];

			if (hidden_below >= 0)
			{
				if (r.depth > hidden_below) continue;
				hidden_below = -1;
			}

			const auto open = r.expandable && is_row_open(r);
			if (r.container && !open) hidden_below = r.depth;

			const auto depth = static_cast<size_t>(std::max(0, r.depth));
			if (spines.size() < depth) spines.resize(depth, false);

			uint32_t mask = 0;
			for (size_t c = 0; c + 1 < depth && c < static_cast<size_t>(max_spine_columns); ++c)
			{
				if (spines[c]) mask |= 1u << c;
			}

			if (depth > 0)
			{
				spines[depth - 1] = !r.last_sibling;
			}

			auto& v = _visible.emplace_back();
			v.index = static_cast<int>(i);
			v.spines = mask;
			v.open = open;

			const auto key_size = mc.measure_text(r.key, render::font_face::dialog, render::text_style::single_line,
			                                      width_limit, _line_height);
			key_natural = std::max(key_natural, r.depth * _indent + key_size.cx + col_padding);

			const auto value_size = mc.measure_text(r.value, render::font_face::dialog, render::text_style::single_line,
			                                        width_limit, _line_height);
			value_natural = std::max(value_natural, value_size.cx + col_padding);

			if (!r.shape.empty())
			{
				const auto shape_size = mc.measure_text(r.shape, render::font_face::dialog,
				                                        render::text_style::single_line, width_limit, _line_height);
				shape_natural = std::max(shape_natural, shape_size.cx + col_padding);
			}
		}

		const auto available = std::max(0, width_limit);
		_shape_width = std::min(shape_natural, available / 4);
		_key_width = std::clamp(key_natural, 0, std::max(0, (available - _shape_width) / 2));
		_value_width = std::max(0, available - _key_width - _shape_width);
		_detail_left = std::min(_key_width, _indent * 2);

		_total_height = 0;

		for (auto& v : _visible)
		{
			const auto& r = _rows[v.index];
			v.top = _total_height;
			v.detail_height = 0;

			if (v.open && (!r.detail.empty() || r.detail_element))
			{
				const auto avail_width = std::max(_indent, width_limit - _detail_left);

				if (r.detail_element)
				{
					const auto extent = r.detail_element->measure(mc, avail_width);
					v.detail_height = extent.cy;
					v.detail_width = extent.cx;
				}
				else
				{
					v.detail_height = mc.measure_text(r.detail,
					                                  r.prose ? render::font_face::dialog : render::font_face::code,
					                                  render::text_style::multiline, avail_width)
					                      .cy;
				}
			}

			v.height = _line_height + v.detail_height;
			_total_height += v.height;
		}

		return {width_limit, _total_height};
	}

	controller_ptr property_tree_element::controller_from_location(element_host& host, const core::pointi loc,
	                                                               const core::pointi element_offset,
	                                                               hit_test_context& ctx)
	{
		if (!is_visible() || !bounds.contains(loc - element_offset)) return nullptr;

		if (auto child = element::controller_from_location(host, loc, element_offset, ctx)) return child;

		auto result = std::make_unique<property_tree_controller>(host, *this, element_offset,
		                                                         bounds.offset(element_offset));
		result->update_hot(loc);
		return result;
	}
}
