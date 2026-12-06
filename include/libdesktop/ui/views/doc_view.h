// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The text-buffer document control: wrapping, selection, editing support, spelling and syntax drawing.

#pragma once

#include "libdesktop/ui/scroll_map.h"
#include "libdesktop/ui/syntax.h"
#include "libdesktop/ui/text/clipboard.h"
#include "libdesktop/ui/text/spell.h"
#include "libdesktop/ui/text/text_buffer.h"
#include "libdesktop/ui/text/view_host.h"
#include "libdesktop/ui/views/view_base.h"
#include "libdesktop/ui/views/view_context.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ui
{
	constexpr auto TIMER_DRAGSEL = 1001;

	// A thin coloured tick overlaid on the document minimap at a 0-based line.
	struct minimap_marker
	{
		int line = 0;
		core::color32 color = 0;
		uint8_t side = 0; // 0 = left edge, 1 = right edge, 2 = full width
	};

	// A row of text the view shows above a line of the document and that is no part of it: a message about the line
	// - why it needs a look - drawn across the view in colours of its own and the lists' face, from the line's
	// indentation. The caret never enters it and editing never touches it; it moves with its line as lines are
	// inserted or removed above, and goes with the line.
	struct line_annotation
	{
		int line = 0;
		std::string text;
		// The view's margin colour and text colour where zero
		core::color32 background = 0;
		core::color32 text_color = 0;
		// A bar down the band's left edge; none where zero
		core::color32 accent = 0;
	};

	class doc_view : public control_with_features<doc_view, view_base>
	{
	protected:
		// Kept as a view_host so the text buffer's notifications reach the view; the control host remains
		// available through control::host() for drawing input.
		view_host& _host;
		// The application's policy and the clipboard, which outlive the view
		view_context& _context;
		text_clipboard& _clipboard;

		bool _focused = false;
		core::sizei _font_extent = {10, 10};
		int _screen_lines = 0;
		mutable render::font_face _body_face = render::font_face::dialog;
		mutable bool _body_face_valid = false;
		bool _caret_visible = true;

		bool _drag_selection = false;
		bool _word_selection = false;
		bool _line_selection = false;
		bool _sel_margin = true;
		uint32_t _drag_sel_timer = 0;

		// Dragging the selection itself: pending until the mouse actually moves.
		bool _drag_text_pending = false;
		bool _drag_text = false;
		core::pointi _drag_text_origin{};
		text_location _drop_location{};
		core::pointi _drag_point{};

		text_buffer_ptr _doc;

		int _screen_chars = 0;
		int _total_visual_rows = 0;

		// Text layout scratch buffers.
		mutable std::vector<text_block> _block_buf;
		mutable std::vector<text_block> _spell_blocks;
		mutable std::string _expand_buf;
		mutable std::string _render_buf;    // line text being drawn / hit-tested
		mutable std::string _highlight_buf; // line text being parsed by the highlighter

		// Word wrap state.
		bool _word_wrap = true;
		std::vector<int> _wrap_breaks; // all break points, concatenated across all lines
		std::vector<int> _wrap_offsets;
		std::vector<int> _wrap_line_y;     // prefix sum: _wrap_line_y[i] = first visual row of doc line i
		std::vector<int> _line_breaks_buf; // scratch for one line's break points

		// Lines whose text changed since the last layout; -1 means none.
		int _wrap_dirty_first = -1;
		int _wrap_dirty_last = -1;
		bool _wrap_dirty_all = true;

		// What a touchpad's deltas came to short of a whole pixel, carried to the next.
		int _wheel_remainder = 0;

		bool _show_minimap = false;
		mutable scroll_map _minimap;
		mutable std::vector<uint32_t> _map_cookies;
		mutable int _map_rows = 0;
		mutable int _map_tab_size = 0;
		mutable core::color32 _map_ink = 0;
		mutable int _map_dirty_first = -1;
		mutable int _map_dirty_last = -1;
		std::vector<minimap_marker> _minimap_markers;
		// Sorted by line; each one row, those of a line in the order given
		std::vector<line_annotation> _annotations;

		// Syntax highlighting — owned by the view, not the document.
		highlight_fn _highlight;
		mutable std::vector<uint32_t> _parse_cookies;
		mutable int _cookies_valid_to = 0; // cookies at or above this line are stale

		// Uncommitted IME/dead-key composition text drawn inline at the caret without mutating _doc.
		struct composition_state
		{
			std::string text;
			int start = 0;
			int length = 0;
			void clear() noexcept
			{
				text.clear();
				start = 0;
				length = 0;
			}
		} _composition;

		void clear_composition()
		{
			if (_composition.text.empty()) return;
			_composition.clear();
			invalidate();
		}

	public:
		doc_view(view_host& host, const view_theme& th, view_context& context = view_context::none(),
		         text_clipboard& clipboard = text_clipboard::system());
		doc_view(const view_theme& th, view_context& context = view_context::none(),
		         text_clipboard& clipboard = text_clipboard::system());
		// The theme outlives the view, so a temporary one is refused.
		template <class... Rest> doc_view(view_host&, const view_theme&&, Rest&&...) = delete;
		template <class... Rest> doc_view(const view_theme&&, Rest&&...) = delete;
		~doc_view() override;

		// Whether this view accepts edits. The application uses it to choose its menu.
		[[nodiscard]] virtual bool is_editable() const { return false; }

		[[nodiscard]] core::sizei font_extent() const { return _font_extent; }
		[[nodiscard]] bool focused() const { return _focused; }
		[[nodiscard]] virtual std::string_view status_text() const;
		[[nodiscard]] int message_bar_height() const;

		// The face is cached because layout and paint ask for it for every line.
		[[nodiscard]] virtual render::font_face body_font() const { return body_face(); }
		[[nodiscard]] const render::font_desc& body_font_desc() const { return _theme.text_font; }

		// The buffer on show, and where a click lands in it. Both are public so an
		// application can build a context menu about the text under the cursor.
		[[nodiscard]] const text_buffer_ptr& buffer() const { return _doc; }
		[[nodiscard]] text_location text_at(const core::pointi& client_pt) const { return client_to_text(client_pt); }

		// What a right-click offers is the application's command table, when supplied,
		// or the view's own verbs when it is hosted without one.
		std::vector<command_ptr> on_popup_menu(core::pointi client_pt);
		[[nodiscard]] std::vector<command_ptr> default_popup_menu();

		[[nodiscard]] virtual bool has_caret() const { return true; }
		// Views that lay text out non-uniformly can override hit testing and keep this
		// enabled; the default is the fixed-grid document behaviour.
		[[nodiscard]] virtual bool allows_drag_selection() const { return true; }
		[[nodiscard]] virtual bool allows_text_drag() const { return false; }

		[[nodiscard]] static text_location adjust_for_removal(const text_selection& sel, const text_location& target);

		// Show a buffer, and say how to highlight it. The view cannot choose a
		// highlighter itself because that depends on where the text came from.
		virtual void set_buffer(const text_buffer_ptr& d, highlight_fn highlight);

		void show_minimap(bool show);
		void set_minimap_markers(std::vector<minimap_marker> markers);
		[[nodiscard]] const std::vector<minimap_marker>& minimap_markers() const noexcept { return _minimap_markers; }
		// The message rows shown above lines of the document, in place of any shown before.
		void set_annotations(std::vector<line_annotation> annotations);
		[[nodiscard]] const std::vector<line_annotation>& annotations() const noexcept { return _annotations; }
		// The annotation a point in the view is on, -1 for none.
		[[nodiscard]] int annotation_at(core::pointi client_pt) const;
		[[nodiscard]] int first_visible_line() const;
		void mark_wrap_dirty_all()
		{
			_wrap_dirty_all = true;
			_map_rows = 0;
		}
		void mark_wrap_dirty(int start, int end);

		// --- Text selection and clipboard ---
		[[nodiscard]] text_selection current_selection() const;
		void set_selection(const text_selection& sel);
		[[nodiscard]] bool has_current_selection() const;
		[[nodiscard]] std::string select_text() const;
		void select_all();
		void select_all_text() { select_all(); }

		[[nodiscard]] bool can_copy_text() const { return has_current_selection(); }
		[[nodiscard]] virtual bool can_cut_text() const { return false; }
		[[nodiscard]] virtual bool can_paste_text() const { return false; }
		[[nodiscard]] virtual bool can_delete_text() const { return false; }

		bool copy_text_to_clipboard();
		virtual bool cut_text_to_clipboard() { return false; }
		virtual bool paste_text_from_clipboard() { return false; }
		virtual bool delete_selected_text() { return false; }

		[[nodiscard]] std::string clipboard_text() const;
		bool set_clipboard(std::string_view text) const;

		// --- Syntax highlighting (view-owned) ---
		void reset_parse_cookies() const;
		[[nodiscard]] bool cookie_valid(int line_index) const;
		void discard_cookies_below(int line_index) const;
		void set_parse_cookie(int line_index, uint32_t cookie) const;
		uint32_t highlight_cookie(int line_index) const;
		uint32_t highlight_line(uint32_t cookie, std::string_view line_text, std::span<text_block> buf,
		                        int& block_count) const;

		// --- The control surface ---
		void paint(render::draw_context& draw, bool focused) const override;
		bool on_event(const control_event& e) override;
		std::vector<command_ptr> context_commands(core::pointi point) override;
		platform::cursor cursor_at(core::pointi point) const override;
		core::recti caret_bounds() const override;
		void on_control_tick();
		void dispatch_event(const element_event& event) override;

		void start_caret_blink();
		void reset_caret_blink();
		void stop_caret_blink();
		void update_caret();
		[[nodiscard]] bool caret_visible() const { return _caret_visible; }

		// --- App-level interface ---
		[[nodiscard]] bool word_wrap() const { return _word_wrap; }
		virtual void set_word_wrap(bool enabled);
		virtual void toggle_word_wrap();
		[[nodiscard]] int wrap_width() const;
		void calc_line_wrap_into(const text_line& line, std::vector<int>& breaks);
		std::span<const int> line_breaks(int line_index) const;
		int line_break_count(int line_index) const;
		int char_to_sub_row(int line_index, int char_index) const;
		int visual_row_to_line_index(int visual_row) const;
		int line_visual_rows(int line_index) const;
		virtual void ensure_visible(const text_location& point);
		// Brings a place out of sight into the middle of the view, as a jump to it - a match found, a definition - wants:
		// one in sight is left where it is
		void reveal(const text_location& point);
		void scroll_to_top();
		void scroll_to_line(int y);
		void set_scroll_pixel(int new_y);
		// Puts the view back where scroll_offset said it was, as after its text was read again
		void scroll_to_pixel(const int y) { set_scroll_pixel(y); }
		[[nodiscard]] int scroll_line() const;
		[[nodiscard]] int scroll_char() const;
		[[nodiscard]] int text_top() const;
		void scroll_by(int delta);
		virtual void recalc_vert_scrollbar();
		virtual void recalc_horz_scrollbar();
		void invalidate_lines(int start, int end);
		void lines_changed(int start, int end);
		void line_count_changed(int at, int delta);
		// Lays the text out again after it or the width changed; the element's own layout is the control's, below.
		virtual void layout();
		using control::layout;

		template <typename AdvanceFn>
		static void calc_word_breaks_into(std::vector<int>& breaks, std::string_view text, int max_cols,
		                                  AdvanceFn&& char_advance)
		{
			breaks.clear();
			const auto len = static_cast<int>(text.size());
			int col = 0;
			int last_break_opportunity = -1;
			int col_at_break = 0;

			for (int i = 0; i < len; ++i)
			{
				const auto advance = char_advance(i, col);
				if (text[static_cast<size_t>(i)] == ' ' || text[static_cast<size_t>(i)] == '\t')
				{
					last_break_opportunity = i + 1;
					col_at_break = col + advance;
				}

				if (col > 0 && col + advance > max_cols)
				{
					if (last_break_opportunity > (breaks.empty() ? 0 : breaks.back()))
					{
						breaks.push_back(last_break_opportunity);
						col = col - col_at_break + advance;
					}
					else
					{
						breaks.push_back(i);
						col = advance;
					}
					last_break_opportunity = -1;
					col_at_break = 0;
				}
				else
				{
					col += advance;
				}
			}
		}

	protected:
		[[nodiscard]] static view_host& default_view_host();
		[[nodiscard]] render::font_face body_face() const;
		void on_escape();
		void zoom(int delta);
		virtual void scroll_content_to_top() { _scroll_offset = {}; }
		virtual void scroll_content_to_end() { set_scroll_pixel(max_scroll_y()); }

		// The following are virtual layout seams for markdown and table views. They
		// describe the same positions used by paint, hit testing and scrolling.
		[[nodiscard]] virtual int client_to_line(const core::pointi& point) const;
		[[nodiscard]] virtual text_location client_to_text(const core::pointi& point) const;
		[[nodiscard]] virtual core::pointi text_to_client(const text_location& point) const;
		[[nodiscard]] virtual int top_content_padding() const;
		[[nodiscard]] virtual int bottom_content_padding() const;
		[[nodiscard]] virtual int right_content_padding() const;
		[[nodiscard]] virtual int line_offset(int line_index) const;
		[[nodiscard]] int line_offset_vrow(int visual_row) const;
		[[nodiscard]] virtual int line_height(int line_index) const;
		// How many characters wide the widest line is drawn, which the horizontal scroll bar spans: the document's
		// widest line, or the columns a view that lays its lines out its own way draws.
		[[nodiscard]] virtual int line_chars() const;
		[[nodiscard]] bool line_fully_selected(int line_index, int length) const;
		[[nodiscard]] virtual int margin_width() const;
		[[nodiscard]] int text_left() const;
		[[nodiscard]] virtual core::color32 line_bg_color(int line_index) const;

		void draw_line(render::draw_context& draw, core::pointi& origin, const core::recti& clip,
		               std::string_view chars, int offset, int count, render::font_face font, core::color32 text_color,
		               core::color32 bg_color) const;
		void draw_line(render::draw_context& draw, core::pointi& origin, const core::recti& clip, text_style style,
		               std::string_view chars, int offset, int count, const text_location& text_pos,
		               render::font_face font, core::color32 text_color, core::color32 bg_color) const;
		void draw_wrapped_line(render::draw_context& draw, const core::recti& rect, int line_index,
		                       render::font_face font) const;
		void draw_line(render::draw_context& draw, const core::recti& rect, int line_index,
		               render::font_face font) const;
		virtual void draw_margin(render::draw_context& draw, const core::recti& rect, int line_index,
		                         render::font_face font) const;
		virtual bool on_margin_click(int line_index, core::pointi point, platform::key_state keys)
		{
			(void)line_index;
			(void)point;
			(void)keys;
			return false;
		}
		// Optional overlay drawn over text (below the message bar) and clicked before text selection.
		virtual void draw_overlay(render::draw_context& draw, const core::recti& client) const
		{
			(void)draw;
			(void)client;
		}
		virtual bool on_overlay_click(core::pointi point)
		{
			(void)point;
			return false;
		}
		// A press on an annotation, which is the application's to answer: the text under it is not moved to.
		virtual void on_annotation_click(int index, core::pointi point, platform::key_state keys)
		{
			(void)index;
			(void)point;
			(void)keys;
		}
		// The rows annotations take above the lines up to and including line_index, and above it alone.
		[[nodiscard]] int annotation_rows_through(int line_index) const;
		[[nodiscard]] int annotation_rows_at(int line_index) const;
		void draw_annotations(render::draw_context& draw, int line_index, int line_y, const core::recti& client) const;
		void draw_view(render::draw_context& draw) const override;
		virtual void draw_caret(render::draw_context& draw) const;
		void draw_drop_marker(render::draw_context& draw) const;

		void set_scroll_char(int x);
		void scroll_to_char(int x);
		void wrap_scroll_by(int delta);
		// The lines a detent of the wheel scrolls, as the system's own text views scroll by default.
		static constexpr int wheel_lines_per_detent = 3;
		// The pixels a wheel delta - 120 to a detent - scrolls the text, positive towards its start.
		[[nodiscard]] int wheel_scroll_pixels(int delta);
		[[nodiscard]] bool can_scroll() const;
		[[nodiscard]] core::recti scrollbar_rect() const;
		[[nodiscard]] core::recti client_rect() const;
		[[nodiscard]] int max_scroll_pixel() const;
		[[nodiscard]] core::color32 document_focus_band_color() const;
		[[nodiscard]] int focus_band_padding() const;
		[[nodiscard]] core::recti full_width_band_rect(int top, int height) const;
		void draw_message_bar(render::draw_context& draw) const;
		void draw_vertical_scrollbar(render::draw_context& draw) const;
		bool on_vertical_scrollbar(core::pointi point) const;
		int minimap_width() const;
		virtual std::span<const text_block> minimap_highlight(int line, std::string_view text) const;

		void clear_wrap_dirty();
		void splice_parse_cookies(int at, int delta) const;
		void splice_wrap(int at, int delta);
		void full_layout(int line_count);
		void relayout_line(int line_index);

		void on_timer_drag_selection();
		void on_left_button_down(core::pointi point, platform::key_state keys);
		void on_left_button_up(core::pointi point, platform::key_state keys);
		void on_left_button_double_click(core::pointi point, platform::key_state keys);
		void on_right_button_down(core::pointi point, platform::key_state keys);
		void drop_selected_text(const text_location& target, bool copy);
		void cancel_text_drag();
		void invalidate_selection();
		void update_cursor(core::pointi point) const;

	private:
		int minimap_row_count() const;
		core::recti minimap_rail() const;
		core::recti vertical_scroll_rect() const;
		void draw_minimap(render::draw_context& draw, core::recti rail) const;
		void update_minimap(core::sizei extent, int rows, core::color32 ink) const;
		int update_minimap_cookies(int start, int end) const;
		void mark_minimap_dirty(int start, int end);
		void splice_minimap_cookies(int at, int delta);
	};
}
