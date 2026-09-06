// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Read-only document view policy layered over the shared document view.

#pragma once

#include "libdesktop/ui/views/doc_view.h"

#include <algorithm>

namespace ui
{
	class read_only_doc_view : public doc_view
	{
	public:
		read_only_doc_view(view_host& host, const view_theme& theme, view_context& context = view_context::none(),
		                   text_clipboard& clipboard = text_clipboard::system()) :
			doc_view(host, theme, context, clipboard)
		{
			traits.typing = false;
			traits.focus_on_click = true;
		}

		read_only_doc_view(const view_theme& theme, view_context& context = view_context::none(),
		                   text_clipboard& clipboard = text_clipboard::system()) : doc_view(theme, context, clipboard)
		{
			traits.typing = false;
			traits.focus_on_click = true;
		}

		// The theme outlives the view, so a temporary one is refused.
		template <class... Rest> read_only_doc_view(view_host&, const view_theme&&, Rest&&...) = delete;
		template <class... Rest> read_only_doc_view(const view_theme&&, Rest&&...) = delete;

		~read_only_doc_view() override = default;

		[[nodiscard]] bool has_caret() const override { return false; }
		[[nodiscard]] bool allows_drag_selection() const override { return false; }

		[[nodiscard]] bool at_bottom() const
		{
			return _scroll_offset.y >= std::max(0, max_scroll_pixel() - _font_extent.cy);
		}

		void scroll_to_end() { scroll_content_to_end(); }

		void set_word_wrap(bool /*enabled*/) override {}
		void toggle_word_wrap() override {}

		void recalc_horz_scrollbar() override
		{
			_scroll_offset.x = 0;
			_hscroll.update(0, 0, 0);
		}

		bool on_event(const control_event& event) override
		{
			return ui::dispatch_or(event, [this](const control_event& e) { return doc_view::on_event(e); },
			                       [this](const wheel_event& e) -> bool
			{
				if (e.keys.primary())
				{
					_context.on_zoom(e.delta > 0 ? 2 : -2);
					return true;
				}
				if (e.delta == 0 || max_scroll_pixel() <= 0) return false;
				set_scroll_pixel(_scroll_offset.y - wheel_scroll_pixels(e.delta));
				return true;
			}, [this](const key_event& e) -> bool
			{
				// Shift does not turn a read-only viewport into a caret editor.
				if (e.key == platform::key::up)
				{
					scroll_by(-1);
					return true;
				}
				if (e.key == platform::key::down)
				{
					scroll_by(1);
					return true;
				}
				if (e.key == platform::key::page_up)
				{
					scroll_by(-_screen_lines);
					return true;
				}
				if (e.key == platform::key::page_down)
				{
					scroll_by(_screen_lines);
					return true;
				}
				if (e.key == platform::key::home)
				{
					scroll_content_to_top();
					recalc_vert_scrollbar();
					_host.invalidate_status();
					invalidate();
					return true;
				}
				if (e.key == platform::key::end)
				{
					scroll_content_to_end();
					return true;
				}
				return doc_view::on_event(e);
			});
		}

	protected:
		void scroll_content_to_top() override
		{
			_scroll_offset = {};
			recalc_vert_scrollbar();
			_host.invalidate_status();
		}

		void scroll_content_to_end() override { set_scroll_pixel(max_scroll_pixel()); }

		[[nodiscard]] int max_scroll_pixel() const
		{
			return std::max(0, _content_extent.cy - (_view_extent.cy - text_top()));
		}

		static int safe_cols(const int width, const int char_width)
		{
			return char_width > 0 ? std::max(1, width / char_width) : 1;
		}
	};
}
