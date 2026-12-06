// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements the Diffractor-style search-and-results modal dialog: header with icon and previews, full-width
// title-sized search edit with optional inline browse button, and a ui::scroller-backed fuzzy-highlighted results list
// filling the dialog body.

#include "search_dialog.h"
#include "controls_internal.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/list_selection.h"
#include "libdesktop/ui/scroller.h"
#include "libdesktop/ui/text/table_layout.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace ui
{
	namespace
	{
		constexpr int preview_max_height = 68;
		constexpr int header_icon_size = 28;
		constexpr int wheel_rows = 3;

		void add_highlights(std::vector<render::text_highlight_t>& out, const std::vector<core::fuzzy::span>& spans,
		                    const size_t length, const core::color c)
		{
			out.clear();
			for (const auto& s : spans)
			{
				if (s.offset >= length) break;
				out.push_back({s.offset, std::min<uint32_t>(s.length, static_cast<uint32_t>(length - s.offset)), c});
			}
		}

		// Dialog icon drawn beside the heading, matching Diffractor's title_control2.
		class header_icon_element final : public element
		{
		public:
			explicit header_icon_element(const icon_index icon) : _icon(icon)
			{
				padding(0);
				margin(0);
				flex.shrink = 0;
				flex.align_self = flex_align::center;
			}

			core::sizei measure(render::measure_context& mc, int) const override
			{
				const auto side = drawn::scaled(header_icon_size, mc.scale_factor);
				return {side, side};
			}

			void render(render::draw_context& dc, const core::pointi element_offset) const override
			{
				const auto area = bounds.offset(element_offset);
				if (area.is_empty() || _icon == icon_index{}) return;
				draw_icon(dc, _icon, area, drawn::solid(dc.colors.foreground, dc.colors.alpha), {});
			}

		private:
			icon_index _icon{};
		};

		// Preview strip drawn at the top of the dialog, matching modal_dialog's preview_element.
		class search_preview_element final : public element
		{
		public:
			explicit search_preview_element(const platform::modal_preview& preview)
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
				const auto fit = std::min({1.0, std::max(1, width_limit) / cx, preview_max_height * scale / cy});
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

		// Tags the search edit container so agent_state labels the search input predictably as "Search".
		class search_input_row final : public elements
		{
		public:
			search_input_row()
			{
				padding(0);
				margin(0);
				flex_container.direction = flex_direction::row;
				flex_container.wrap = flex_wrap::no_wrap;
				flex_container.align_items = flex_align::center;
				flex_container.gap = {6, 0};
			}
		};
	}

	// Scrollable results list using ui::scroller, styled to match Diffractor's results_list with fuzzy match
	// highlights, icons, dimmed descriptions, right-aligned badges and section dividers.
	class search_results_view final : public control
	{
	public:
		std::function<void(int row, bool from_click)> on_selected;
		std::function<void(int row)> on_activated;
		std::function<void(std::string_view text)> on_typed;

		explicit search_results_view(const int rows_shown) : _rows_shown(std::max(4, rows_shown))
		{
			traits.typing = true;
			traits.local_coordinates = true;
			traits.focus_on_click = false;
			_scroller.moves_pixels = false;
		}

		[[nodiscard]] const std::vector<search_dialog_item>& items() const { return _results.items; }
		[[nodiscard]] int selected_index() const { return _selected; }
		[[nodiscard]] const search_dialog_item* selected_item() const
		{
			return _selected >= 0 && _selected < static_cast<int>(_results.items.size())
			           ? &_results.items[static_cast<size_t>(_selected)]
			           : nullptr;
		}
		[[nodiscard]] int row_count() const { return static_cast<int>(_results.items.size()); }

		void set_results(search_dialog_results results, const bool auto_select_first, const bool preserve_state = false)
		{
			const auto prev_selected_value = preserve_state && _user_interacted && selected_item()
			                                     ? std::optional<std::string>(selected_item()->value)
			                                     : std::nullopt;
			const auto prev_scroll = preserve_state ? _scroller.scroll_offset() : core::pointi{};
			const auto keep_user_state = preserve_state && _user_interacted;
			if (!preserve_state) _user_interacted = false;

			_results = std::move(results);
			_hovered = -1;
			_icons = std::ranges::any_of(_results.items,
			                             [](const search_dialog_item& i) { return i.icon != icon_index{}; });
			const auto count = row_count();
			if (keep_user_state)
			{
				auto restored = -1;
				if (prev_selected_value)
				{
					for (int i = 0; i < count; ++i)
					{
						if (_results.items[static_cast<size_t>(i)].value == *prev_selected_value)
						{
							restored = i;
							break;
						}
					}
				}
				_selected = restored;
			}
			else if (_results.selected >= 0 && _results.selected < count)
			{
				_selected = _results.selected;
			}
			else
			{
				_selected = auto_select_first && count > 0 ? 0 : -1;
			}

			if (preserve_state) _scroller.scroll_offset(prev_scroll);
			else _scroller.reset();
			relayout_scroller();
			if (_selected >= 0 && !keep_user_state) reveal(_selected);
			invalidate();
		}

		void select(const int row, const bool notify, const bool from_click)
		{
			const auto count = row_count();
			const auto next = row >= 0 && row < count ? row : -1;
			_selected = next;
			_user_interacted = true;
			if (next >= 0) reveal(next);
			invalidate();
			if (notify && next >= 0 && on_selected) on_selected(next, from_click);
		}

		void step(const platform::key key)
		{
			const auto count = row_count();
			if (count == 0) return;
			const auto page = std::max(1, visible_rows() - 1);
			const auto next = step_list_cursor(_selected, count, key, page, false);
			if (next >= 0) select(next, true, false);
		}

		void choose_from_agent(const int row)
		{
			if (row < 0 || row >= row_count()) return;
			select(row, true, true);
		}

		platform::ui_scope& agent_scope() { return _agent_scope; }

		bool can_focus() const override { return false; }

		platform::cursor cursor_at(const core::pointi loc) const override
		{
			if (_tracking_scroll || (_scroller.can_scroll() && _scroller.scroll_bounds().contains(loc)))
				return platform::cursor::up_down;
			return platform::cursor::normal;
		}

		core::sizei measure_content(render::measure_context& mc, const int width_limit) const override
		{
			const auto rh = compute_row_height(mc);
			const auto pad = mc.padding2;
			const auto border = std::max(1, core::round(mc.scale_factor));
			return {width_limit, _rows_shown * rh + pad * 2 + border * 2};
		}

		void paint(render::draw_context& dc, bool) const override
		{
			const auto alpha = dc.colors.alpha;
			const core::recti area{0, 0, _extent.cx, _extent.cy};
			if (area.is_empty()) return;

			const auto bg = core::lerp(style::colors.dialog_background, style::colors.dialog_text, 0.03f);
			const auto edge = core::lerp(style::colors.dialog_background, style::colors.dialog_text, 0.2f);
			dc.draw_rounded_rect(area, drawn::solid(bg, alpha), dc.padding1);
			dc.draw_border(area.inflate(-_border), area, drawn::solid(edge, alpha), drawn::solid(edge, alpha));

			const auto client = content_area();
			if (_results.items.empty())
			{
				const auto msg = _results.message.empty() ? std::string("Type to search...") : _results.message;
				draw_empty_message(dc, client.inflate(-dc.padding2), msg);
				return;
			}

			{
				const render::scoped_clip clip(dc, client);
				const auto offset_y = _scroller.scroll_offset().y;
				const auto first = std::max(0, (offset_y - _pad) / std::max(1, _row_height));
				const auto last = std::min(row_count(), first + visible_rows() + 2);
				for (auto i = first; i < last; ++i)
				{
					const auto top = client.top + _pad + i * _row_height - offset_y;
					const core::recti row{client.left + dc.padding1, top, client.right - dc.padding1,
					                      top + _row_height};
					const auto& item = _results.items[static_cast<size_t>(i)];
					const auto new_section = !item.section.empty() &&
					                         (i == 0 ||
					                          _results.items[static_cast<size_t>(i) - 1].section != item.section);
					draw_row(dc, item, row, i == _selected, i == _hovered, new_section, i == 0);
				}
			}

			_scroller.draw_scroll(dc);
		}

		bool on_event(const control_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const placed_event& e)
			{
				_extent = bounds.extent();
				auto& mc = e.mc();
				_row_height = compute_row_height(mc);
				_pad = mc.padding1;
				_border = std::max(1, core::round(mc.scale_factor));
				_scroll_width = mc.scroll_width;
				relayout_scroller();
			},
			                    [this](const pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (_scroller.can_scroll() && _scroller.scroll_bounds().contains(e.loc))
				{
					_tracking_scroll = true;
					_user_interacted = true;
					const auto thumb = _scroller.thumb_bounds();
					if (thumb.is_empty() || e.loc.y < thumb.top || e.loc.y >= thumb.bottom)
					{
						const auto track = _scroller.track_bounds();
						const auto ext = _scroller.scroll_extent();
						const auto half = ext.cy > 0 ? core::mul_div(_scroller.client_bounds().height(), track.height(),
						                                             ext.cy) /
						                                   2
						                             : 0;
						scroll_to(_scroller.scrollbar_pos_to_logical(e.loc.y - half));
					}
					_scroll_grab = e.loc.y - _scroller.thumb_origin();
					_scroller.pointer_state(true, true);
					invalidate();
					return;
				}
				if (const auto row = row_at(e.loc); row >= 0) select(row, true, true);
			},
			                    [this](const double_click_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (_scroller.can_scroll() && _scroller.scroll_bounds().contains(e.loc)) return;
				if (const auto row = row_at(e.loc); row >= 0)
				{
					select(row, true, false);
					if (on_activated) on_activated(row);
				}
			},
			                    [this](const pointer_move_event& e)
			{
				if (_tracking_scroll)
				{
					scroll_to(_scroller.scrollbar_pos_to_logical(e.loc.y - _scroll_grab));
					return;
				}
				const auto over_scroll = _scroller.can_scroll() && _scroller.scroll_bounds().contains(e.loc);
				const auto hover_row = over_scroll ? -1 : row_at(e.loc);
				const auto changed = hover_row != _hovered || over_scroll != _scroller.is_active();
				_hovered = hover_row;
				_scroller.pointer_state(over_scroll, false);
				if (changed) invalidate();
			},
			                    [this](const pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left || !_tracking_scroll) return;
				scroll_to(_scroller.scrollbar_pos_to_logical(e.loc.y - _scroll_grab));
				_tracking_scroll = false;
				_scroller.pointer_state(_scroller.can_scroll() && _scroller.scroll_bounds().contains(e.loc), false);
				invalidate();
			},
			                    [this](const pointer_leave_event&)
			{
				if (_tracking_scroll) return;
				const auto changed = _hovered != -1 || _scroller.is_active();
				_hovered = -1;
				_scroller.pointer_state(false, false);
				if (changed) invalidate();
			},
			                    [this](const capture_lost_event&)
			{
				if (!_tracking_scroll) return;
				_tracking_scroll = false;
				_scroller.pointer_state(false, false);
				invalidate();
			},
			                    [this](const wheel_event& e) -> bool
			{
				if (e.axis != platform::wheel_axis::vertical || !_scroller.can_scroll()) return false;
				if (const auto steps = platform::accumulate_wheel_steps(_wheel, e.delta); steps != 0)
				{
					_user_interacted = true;
					scroll_to(_scroller.scroll_offset().y - steps * wheel_rows * _row_height);
				}
				return true;
			}, [this](const text_event& e) -> bool
			{
				if (!on_typed) return false;
				on_typed(e.text);
				return true;
			});
		}

	private:
		[[nodiscard]] static int compute_row_height(render::measure_context& mc)
		{
			return std::max(mc.icon_cxy, mc.text_line_height(render::font_face::dialog)) + mc.padding1 * 2;
		}

		[[nodiscard]] core::recti inner_area() const
		{
			return core::recti{0, 0, _extent.cx, _extent.cy}.inflate(-_border);
		}

		[[nodiscard]] core::recti content_area() const
		{
			auto area = inner_area();
			if (_scroller.can_scroll()) area.right = std::max(area.left, area.right - _scroll_width);
			return area;
		}

		[[nodiscard]] int visible_rows() const
		{
			const auto inner = inner_area();
			return _row_height > 0 ? std::max(1, (inner.height() - _pad * 2) / _row_height) : _rows_shown;
		}

		void relayout_scroller()
		{
			const auto inner = inner_area();
			const auto content_h = row_count() * _row_height + _pad * 2;
			const auto needs_scroll = content_h > inner.height() && inner.height() > 0;
			const core::recti scroll_rect = needs_scroll ? core::recti{inner.right - _scroll_width, inner.top,
			                                                           inner.right, inner.bottom}
			                                             : core::recti{};
			const core::recti client_rect{inner.left, inner.top,
			                              needs_scroll ? std::max(inner.left, inner.right - _scroll_width)
			                                           : inner.right,
			                              inner.bottom};
			_scroller.layout({client_rect.width(), content_h}, client_rect, scroll_rect);
		}

		void scroll_to(const int y)
		{
			const auto max_y = std::max(0, _scroller.scroll_extent().cy - _scroller.client_bounds().height());
			const auto next = std::clamp(y, 0, max_y);
			if (next == _scroller.scroll_offset().y) return;
			_scroller.scroll_offset({0, next});
			invalidate();
		}

		void reveal(const int row)
		{
			if (row < 0 || _row_height <= 0) return;
			const auto top = _pad + row * _row_height;
			const auto bottom = top + _row_height;
			const auto view_h = _scroller.client_bounds().height();
			if (view_h <= 0) return;
			const auto offset = _scroller.scroll_offset().y;
			if (top < offset) scroll_to(top - _pad);
			else if (bottom > offset + view_h) scroll_to(bottom + _pad - view_h);
		}

		[[nodiscard]] int row_at(const core::pointi loc) const
		{
			const auto client = content_area();
			if (_row_height <= 0 || !client.contains(loc)) return -1;
			const auto y = loc.y - client.top - _pad + _scroller.scroll_offset().y;
			if (y < 0) return -1;
			const auto row = y / _row_height;
			return row >= 0 && row < row_count() ? row : -1;
		}

		void draw_row(render::draw_context& dc, const search_dialog_item& item, const core::recti row,
		              const bool selected, const bool row_hovered, const bool new_section, const bool first) const
		{
			const auto alpha = dc.colors.alpha;
			const auto bg = style::colors.dialog_background;
			const auto plain = style::colors.dialog_text;
			const auto sel_bg = style::colors.dialog_selected_background;
			const auto sel_fg = style::colors.dialog_selected_text;
			const auto text_clr = selected ? sel_fg : plain;
			const auto dim_clr = selected ? core::lerp(sel_fg, sel_bg, 0.25f) : core::lerp(plain, bg, 0.42f);
			const auto match_base = style::colors.match_text;
			const auto match_clr = selected ? core::lerp(match_base, sel_fg, 0.45f) : match_base;

			if (selected)
			{
				dc.draw_rounded_rect(row, drawn::solid(sel_bg, alpha), dc.padding1);
			}
			else if (row_hovered)
			{
				dc.draw_rounded_rect(row, handle_color(false, true, false, true, true, core::color(bg)).aa(alpha),
				                     dc.padding1);
			}

			if (new_section && !first)
			{
				dc.draw_rect({row.left, row.top, row.right, row.top + std::max(1, core::round(dc.scale_factor))},
				             drawn::solid(core::lerp(bg, plain, 0.18f), alpha));
			}

			const auto font = render::font_face::dialog;
			const auto pad = dc.padding2;
			const auto line = dc.text_line_height(font);
			const auto top = row.top + (row.height() - line) / 2;
			auto x = row.left + pad;
			auto right = row.right - pad;

			if (_icons)
			{
				const core::recti box(x, row.top, x + dc.icon_cxy, row.bottom);
				if (item.icon != icon_index{})
					draw_icon(dc, item.icon, box, drawn::solid(selected ? sel_fg : dim_clr, alpha), {});
				x = box.right + pad;
			}

			const auto draw_trailing = [&](const std::string& value)
			{
				if (value.empty() || right <= x) return;
				const auto width = dc.measure_text(value, font, render::text_style::single_line, right - x).cx;
				if (width + pad > right - x) return;
				dc.draw_text(value, {right - width, top, right, top + line}, font, render::text_style::single_line,
				             drawn::solid(dim_clr, alpha), {});
				right -= width + pad * 2;
			};

			draw_trailing(item.detail);
			if (new_section && item.detail.empty()) draw_trailing(item.section);

			const auto draw_matched = [&](const std::string& value, const std::vector<core::fuzzy::span>& spans,
			                              const core::color32 clr, const int left, const int limit) -> int
			{
				if (value.empty() || limit <= left) return 0;
				const auto width = dc.measure_text(value, font, render::text_style::single_line, 100000).cx;
				const auto fits = width <= limit - left;
				const auto shown = fits ? std::string() : table_layout::fit_text(dc, value, limit - left, font);
				const std::string_view drawn_text = fits ? std::string_view(value) : std::string_view(shown);
				// Never highlight the trailing UTF-8 ellipsis appended by table_layout::fit_text.
				constexpr std::string_view ellipsis = "\xE2\x80\xA6";
				const auto highlight_limit = !fits && drawn_text.ends_with(ellipsis)
				                                 ? drawn_text.size() - ellipsis.size()
				                                 : drawn_text.size();
				add_highlights(_highlights, spans, highlight_limit, drawn::solid(match_clr, alpha));
				const auto used = fits ? width : limit - left;
				dc.draw_text(drawn_text, _highlights, {left, top, left + used, top + line}, font,
				             render::text_style::single_line, drawn::solid(clr, alpha), {});
				return used;
			};

			const auto used = draw_matched(item.text, item.text_spans, text_clr, x, right);
			if (!item.description.empty())
				draw_matched(item.description, item.description_spans, dim_clr, x + used + pad, right);
		}

		int _rows_shown = 14;
		search_dialog_results _results;
		scroller _scroller;
		core::sizei _extent;
		int _row_height = 24;
		int _pad = 4;
		int _border = 1;
		int _scroll_width = 12;
		int _selected = -1;
		int _hovered = -1;
		bool _icons = false;
		bool _user_interacted = false;
		bool _tracking_scroll = false;
		int _scroll_grab = 0;
		double _wheel = 0.0;
		mutable std::vector<render::text_highlight_t> _highlights;
		platform::ui_scope _agent_scope;
	};
}

bool ui::describe_search_dialog_element(const element& e, agent_element& description)
{
	if (dynamic_cast<const search_input_row*>(&e))
	{
		description.label = "Search";
		return true;
	}
	if (auto* const list = dynamic_cast<search_results_view*>(const_cast<element*>(&e)))
	{
		const auto& items = list->items();
		for (size_t i = 0; i < items.size(); ++i)
		{
			const auto& item = items[i];
			const auto row_text = !item.edit_text.empty() ? item.edit_text : item.text;
			const auto selected = list->selected_index() == static_cast<int>(i);
			description.rows.push_back(
				{row_text, selected,
			     list->agent_scope().guard([list, row = static_cast<int>(i)] { list->choose_from_agent(row); })});
		}
		return true;
	}
	return false;
}

ui::search_dialog::search_dialog(search_dialog_definition definition) : _definition(std::move(definition))
{
}

ui::search_dialog::~search_dialog() = default;

void ui::search_dialog::attached()
{
	frame().title(_definition.title);
	build();
	trigger_search(_definition.initial_text, true);
}

void ui::search_dialog::build()
{
	_root = make_container(flex_direction::column);
	_root->flex_container.padding = {18, 16};
	_root->flex_container.gap = {0, 8};

	const auto add_fixed = [this](element_ptr e)
	{
		e->flex.shrink = 0;
		_root->add(std::move(e));
	};

	// Header: icon + title + summary message, with optional thumbnail preview strip underneath.
	auto header = make_container(flex_direction::column);
	header->flex_container.gap = {0, 6};
	{
		auto title_row = make_container(flex_direction::row, flex_align::center);
		title_row->flex_container.gap = {10, 0};
		if (_definition.icon != icon_index{}) title_row->add(std::make_unique<header_icon_element>(_definition.icon));

		auto titles = make_container(flex_direction::column);
		titles->flex = flex_item::grow | flex_item::shrink;
		titles->flex.basis = 0;
		titles->flex_container.gap = {0, 2};
		titles->add(std::make_unique<text_element>(_definition.title, render::font_face::title,
		                                           render::text_style::single_line, element_options{}));
		if (!_definition.message.empty())
		{
			auto msg = std::make_unique<text_element>(_definition.message, render::font_face::dialog,
			                                          render::text_style::multiline, element_options{});
			msg->foreground_color(core::lerp(style::colors.dialog_text, style::colors.dialog_background, 0.22f));
			titles->add(std::move(msg));
		}
		title_row->add(std::move(titles));
		header->add(std::move(title_row));
	}
	for (const auto& preview : _definition.previews)
	{
		if (search_preview_element::can_show(preview)) header->add(std::make_unique<search_preview_element>(preview));
	}
	_header = header.get();
	add_fixed(std::move(header));
	add_fixed(std::make_unique<divider_element>());

	// Top full-width search box (title font, matching Diffractor's search_control) + optional inline browse button.
	{
		auto search_row = std::make_unique<search_input_row>();
		edit_styles styles;
		styles.font = render::font_face::title;
		styles.rounded_corners = true;
		styles.cue = _definition.placeholder;
		styles.capture_key_down = [this](const platform::key key, const platform::key_state keys)
		{
			return on_edit_key(key, keys);
		};
		auto edit_ctrl = detail::make_edit(styles, _definition.initial_text,
		                                   [this](const std::string& text) { on_edit_changed(text); });
		edit_ctrl->flex = flex_item::grow | flex_item::shrink;
		edit_ctrl->flex.basis = 0;
		edit_ctrl->flex.min_size = {0, 38};
		_edit = edit_ctrl.get();
		search_row->add(std::move(edit_ctrl));

		if (_definition.show_browse_button && _definition.on_browse)
		{
			auto browse_cmd = std::make_shared<command>();
			browse_cmd->icon = _definition.browse_icon;
			browse_cmd->text = _definition.browse_tooltip;
			browse_cmd->tooltip_text = _definition.browse_tooltip;
			browse_cmd->invoke = _scope.guard([this] { run_browse(); });
			toolbar_styles tb_styles;
			tb_styles.button_extent = {36, 36};
			auto tb = make_toolbar(tb_styles, {std::move(browse_cmd)});
			tb->flex.shrink = 0;
			_browse_bar = tb.get();
			search_row->add(std::move(tb));
		}
		add_fixed(std::move(search_row));
	}

	// Whole-dialog results list.
	{
		auto results = std::make_unique<search_results_view>(_definition.rows_shown);
		results->flex = flex_item::grow | flex_item::shrink;
		results->on_selected = [this](const int row, const bool from_click)
		{
			on_row_selected(row, from_click);
		};
		results->on_activated = [this](const int row)
		{
			on_row_activated(row);
		};
		results->on_typed = [this](const std::string_view text)
		{
			on_typed_over_results(text);
		};
		_results = results.get();
		_root->add(std::move(results));
	}

	// Optional checkbox beneath results (e.g. "Open the destination folder afterwards").
	if (!_definition.checkbox_label.empty())
	{
		auto check = checkbox(_definition.checkbox_label, _definition.checkbox_value);
		_checkbox = check.get();
		add_fixed(std::move(check));
	}

	// Validation problem line (hidden until needed).
	{
		auto problem = std::make_unique<text_element>(std::string{}, render::font_face::dialog,
		                                              render::text_style::multiline, element_options{});
		problem->foreground_color(style::tone_text(style::tone::failed));
		problem->is_visible(false);
		_problem_text = problem.get();
		add_fixed(std::move(problem));
	}

	add_fixed(std::make_unique<divider_element>());

	auto footer = make_container(flex_direction::row, flex_align::center);
	footer->flex_container.gap = {8, 0};
	footer->flex_container.justify = flex_justify::end;

	if (!_definition.cancel.empty())
	{
		auto cancel = push_button(_definition.cancel, [this] { frame().close(true); });
		cancel->room = {24, 0};
		cancel->flex.shrink = 0;
		_cancel = cancel.get();
		footer->add(std::move(cancel));
	}

	{
		auto accept_btn = push_button(_definition.accept, [this] { accept(); }, button_role::primary);
		accept_btn->room = {24, 0};
		accept_btn->flex.shrink = 0;
		_accept = accept_btn.get();
		footer->add(std::move(accept_btn));
	}

	add_fixed(std::move(footer));
}

void ui::search_dialog::trigger_search(const std::string_view text, const bool initial)
{
	if (!_definition.search) return;
	const auto gen = ++_generation;
	_latest->store(gen, std::memory_order_release);

	search_dialog_query query;
	query.text = std::string(text);
	query.initial = initial;
	query.generation = gen;
	query.latest = _latest;

	auto deliver = _scope.guard([this, gen](search_dialog_results results) { apply_results(gen, std::move(results)); });
	_definition.search(query, std::move(deliver));
}

void ui::search_dialog::apply_results(const uint64_t generation, search_dialog_results results)
{
	if (generation != _generation || !_results) return;
	const auto preserve = _delivered_generation == generation;
	_delivered_generation = generation;
	_results->set_results(std::move(results), _definition.auto_select_first, preserve);
	frame().invalidate();
}

void ui::search_dialog::on_edit_changed(const std::string& text)
{
	if (_suppress_edit_change) return;
	if (!_problem.empty()) show_problem({});
	trigger_search(text, false);
}

bool ui::search_dialog::on_edit_key(const platform::key key, const platform::key_state keys)
{
	if (keys.has_command_modifier()) return false;
	if (key == platform::key::up || key == platform::key::down || key == platform::key::page_up ||
	    key == platform::key::page_down)
	{
		if (_results) _results->step(key);
		return true;
	}
	if (key == platform::key::tab && !keys.shift && _definition.on_tab && _edit)
	{
		const auto* const sel = _results ? _results->selected_item() : nullptr;
		if (auto completed = _definition.on_tab(_edit->text(), sel); completed && !completed->empty())
		{
			_suppress_edit_change = true;
			_edit->text(*completed);
			_edit->select(static_cast<int>(completed->size()), static_cast<int>(completed->size()));
			_suppress_edit_change = false;
			if (!_problem.empty()) show_problem({});
			trigger_search(*completed, false);
			return true;
		}
	}
	return false;
}

void ui::search_dialog::on_row_selected(const int row, const bool from_click)
{
	if (!_results || row < 0 || row >= _results->row_count()) return;
	const auto* const item = _results->selected_item();
	if (!item) return;

	if (_definition.select_updates_edit && _edit && !item->edit_text.empty())
	{
		_suppress_edit_change = true;
		_edit->text(item->edit_text);
		_edit->select(static_cast<int>(item->edit_text.size()), static_cast<int>(item->edit_text.size()));
		_suppress_edit_change = false;
	}
	if (!_problem.empty()) show_problem({});

	if (from_click && _definition.click_accepts) accept();
}

void ui::search_dialog::on_row_activated(const int row)
{
	if (!_results || row < 0 || row >= _results->row_count()) return;
	accept();
}

void ui::search_dialog::on_typed_over_results(const std::string_view text)
{
	if (!_edit) return;
	_edit->focus();
	const auto next = _edit->text() + std::string(text);
	_edit->text(next);
	_edit->select(static_cast<int>(next.size()), static_cast<int>(next.size()));
	on_edit_changed(next);
}

void ui::search_dialog::run_browse()
{
	if (!_definition.on_browse || !_edit) return;
	if (const auto chosen = _definition.on_browse(frame(), _edit->text()); !chosen.empty())
	{
		_suppress_edit_change = true;
		_edit->text(chosen);
		_edit->select_all();
		_edit->focus();
		_suppress_edit_change = false;
		if (!_problem.empty()) show_problem({});
		trigger_search(chosen, false);
	}
}

void ui::search_dialog::accept()
{
	const auto text = _edit ? _edit->text() : std::string{};
	const auto* const selected = _results ? _results->selected_item() : nullptr;

	if (_definition.validate)
	{
		if (auto message = _definition.validate(text, selected))
		{
			show_problem(std::move(*message));
			return;
		}
	}

	search_dialog_result out;
	out.text = text;
	if (selected) out.selected = *selected;
	out.checkbox_value = _checkbox ? _checkbox->checked() : _definition.checkbox_value;
	_result = std::move(out);
	frame().close(false);
}

void ui::search_dialog::show_problem(std::string message)
{
	_problem = std::move(message);
	if (!_problem_text) return;
	_problem_text->text(_problem);
	_problem_text->is_visible(!_problem.empty());
	refit();
}

void ui::search_dialog::refit()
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
	auto wanted = height + (now.height() - _extent.cy);
	const auto work = platform::monitor_work_area(now);
	if (!work.is_empty()) wanted = std::min(wanted, work.height() * 9 / 10);
	auto top = now.top + (now.height() - wanted) / 2;
	if (!work.is_empty()) top = std::clamp(top, work.top, std::max(work.top, work.bottom - wanted));
	window.position({now.left, top, now.right, top + wanted});
	window.invalidate();
}

int ui::search_dialog::fitted_height(const int width) const
{
	auto* const mc = _accept ? _accept->metrics() : nullptr;
	return mc && _root ? _root->measure(*mc, width).cy : 0;
}

void ui::search_dialog::focus_initial()
{
	if (!_edit)
	{
		if (_accept) _accept->focus();
		return;
	}
	_edit->focus();
	if (_definition.select_all_initial && !_edit->text().empty()) _edit->select_all();
}

void ui::search_dialog::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool minimized)
{
	_extent = extent;
	if (_root && !minimized) _root->layout(mc, core::recti(extent));
}

void ui::search_dialog::on_window_paint(render::draw_context& dc)
{
	if (_root) _root->render(dc, {});
}

bool ui::search_dialog::on_event(const frame_event& /*event*/)
{
	return false;
}

bool ui::search_dialog::is_caption_area(const core::pointi loc) const
{
	return _header && loc.y < _header->bounds.bottom;
}

void ui::search_dialog::visit_elements(core::function_ref<void(element&, core::pointi)> visit)
{
	if (_root) visit(*_root, {});
}

std::optional<ui::search_dialog_result> ui::show_search_dialog(frame& parent, search_dialog_definition definition)
{
	const auto width = std::max(360, definition.width);
	search_dialog dialog(std::move(definition));
	if (!show_dialog(parent, dialog, {width, 0})) return std::nullopt;
	return dialog.result();
}
