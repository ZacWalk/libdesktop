// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Headless tests for the document control's layout, selection, wrapping and editing seams.

#include "libdesktop/ui/views.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

#include <memory>
#include <string>

using namespace std::literals;

namespace
{
	struct doc_probe : ui::doc_view
	{
		using ui::doc_view::doc_view;
		using ui::doc_view::text_to_client;
	};

	struct edit_probe : ui::edit_doc_view
	{
		using ui::edit_doc_view::edit_doc_view;
		using ui::edit_doc_view::cut_text_to_clipboard;
	};

	void layout(ui::control& view, render::measure_context& measure, const core::sizei extent)
	{
		view.layout(measure, core::recti(extent));
	}

	void should_round_trip_document_locations()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		doc_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("hello world\nsecond line\nthird");
		view.set_buffer(buffer, ui::syntax::for_language(ui::syntax::language::plain));

		ui::test::fake_measure_context measure;
		layout(view, measure, {400, 320});
		view.layout();

		for (const auto location :
		     {ui::text_location{0, 0}, ui::text_location{6, 0}, ui::text_location{3, 1}, ui::text_location{5, 2}})
		{
			const auto point = view.text_to_client(location);
			const auto back = view.text_at(point);
			assert_equal(location.y, back.y, "document line", "text point round trip");
			assert_equal(location.x, back.x, "document offset", "text point round trip");
		}

		const auto past_end = view.text_at({5000, view.text_to_client({0, 0}).y});
		assert_equal(0, past_end.y, "clamped line", "hit testing past a line");
		assert_equal(11, past_end.x, "clamped offset", "hit testing past a line");
	}

	void should_wrap_without_changing_the_buffer()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		doc_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		const std::string source = "aaa bbb ccc ddd eee fff ggg hhh iii jjj kkk lll mmm nnn ooo";
		buffer->set_text(source);
		view.set_buffer(buffer, {});
		view.set_word_wrap(true);

		ui::test::fake_measure_context measure;
		layout(view, measure, {160, 320});
		view.layout();

		assert_equal(1, static_cast<int>(buffer->size()), "line count", "wrapping is view state");
		assert_equal_strict(source, buffer->str(), "source text", "wrapping is view state");
		view.set_word_wrap(false);
		view.layout();
		view.set_word_wrap(true);
		view.layout();
		assert_equal(1, static_cast<int>(buffer->size()), "line count after toggling", "wrapping is reversible");
	}

	void should_select_and_copy_document_text()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		doc_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("alpha beta gamma");
		view.set_buffer(buffer, {});
		view.set_selection(ui::text_selection(0, 0, 5, 0));

		assert_equal(true, view.has_current_selection(), "selection", "document selection");
		assert_equal_strict("alpha", view.select_text(), "selected text", "document selection");
		view.select_all_text();
		assert_equal_strict("alpha beta gamma", view.select_text(), "all text", "document selection");
	}

	void should_edit_through_the_document_control()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		edit_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("edit me");
		view.set_buffer(buffer, {});
		buffer->select(ui::text_selection(ui::text_location{7, 0}));
		view.send_event(ui::text_event{"!"});
		assert_equal_strict("edit me!", buffer->str(), "typed text", "editable document view");
		view.send_event(ui::key_event{platform::key::backspace, {}});
		assert_equal_strict("edit me", buffer->str(), "backspace", "editable document view");
		const auto control = platform::key_state::primary_only();
		view.send_event(ui::key_event{platform::key::z, control});
		assert_equal_strict("edit me!", buffer->str(), "undo", "editable document view");
		view.send_event(ui::key_event{platform::key::y, control});
		assert_equal_strict("edit me", buffer->str(), "redo", "editable document view");
	}

	// Return reaches the view only as a key - no platform sends it as text - and breaks the line there.
	void should_break_the_line_at_return()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		edit_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("one two");
		view.set_buffer(buffer, {});
		buffer->select(ui::text_selection(3, 0, 4, 0));

		assert_equal(true, view.send_event(ui::key_event{platform::key::enter, {}}), "taken", "Return");
		assert_equal_strict("one\ntwo", buffer->str(), "the selection replaced by a line break", "Return");
		assert_equal(1, buffer->cursor_pos().y, "caret line", "Return");
		assert_equal(0, buffer->cursor_pos().x, "caret column", "Return");

		view.send_event(ui::key_event{platform::key::enter, {.shift = true}});
		assert_equal_strict("one\n\ntwo", buffer->str(), "Shift+Return breaks the line too", "Return");

		const auto control = platform::key_state::primary_only();
		assert_equal(false, view.send_event(ui::key_event{platform::key::enter, control}), "Ctrl+Return passed on",
		             "Return");
		view.send_event(ui::key_event{platform::key::z, control});
		view.send_event(ui::key_event{platform::key::z, control});
		assert_equal_strict("one two", buffer->str(), "each break one undo", "Return");

		buffer->read_only(true);
		view.send_event(ui::key_event{platform::key::enter, {}});
		assert_equal_strict("one two", buffer->str(), "read-only text unchanged", "Return");
	}

	void should_paint_document_text()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		doc_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("visible text");
		view.set_buffer(buffer, {});
		ui::test::fake_measure_context measure;
		layout(view, measure, {400, 320});
		view.layout();
		ui::test::fake_draw_context draw({0, 0, 400, 320});
		view.paint(draw, false);

		assert_equal(true, draw.drawn_text().contains("visible text"), "painted text", "document drawing");
		assert_equal(true, !draw.fills.empty(), "paint fills", "document drawing");
	}
	void should_not_cut_when_the_clipboard_refuses()
	{
		ui::test::recording_view_host host;
		ui::test::fake_clipboard clipboard;
		const ui::view_theme theme;
		edit_probe view(host, theme, ui::view_context::none(), clipboard);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("keep me");
		view.set_buffer(buffer, {});
		view.select_all_text();
		clipboard.writable = false;

		assert_equal(false, view.cut_text_to_clipboard(), "refused cut", "clipboard seam");
		assert_equal_strict("keep me", buffer->str(), "document text", "clipboard seam");
		assert_equal(true, view.has_current_selection(), "selection", "clipboard seam");
	}
	void should_keep_caret_in_the_document()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		doc_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("caret");
		view.set_buffer(buffer, {});
		view.send_event(ui::focus_event{true, false});
		const auto caret = view.caret_bounds();
		assert_equal(true, caret.width() > 0, "caret width", "caret visibility");
		assert_equal(true, view.caret_visible(), "caret shown", "caret visibility");
		view.send_event(ui::blink_event{});
		assert_equal(false, view.caret_visible(), "caret blink", "caret visibility");
		view.send_event(ui::focus_event{false, false});
		assert_equal(true, view.caret_bounds().width() > 0, "caret geometry", "caret location remains stable");
	}

	void should_keep_scrolled_text_inside_its_margin()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		doc_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text(std::string(200, 'x'));
		view.set_buffer(buffer, {});

		ui::test::fake_measure_context measure;
		layout(view, measure, {400, 320});
		view.set_word_wrap(false);
		view.layout();
		const auto text_left = view.text_to_client({0, 0}).x;
		assert_equal(true, text_left > 0, "document margin");
		view.ensure_visible({200, 0});
		assert_equal(true, view.scroll_offset().x > 0, "long line scrolls horizontally");

		ui::test::fake_draw_context draw({0, 0, 400, 320});
		view.paint(draw, false);
		assert_equal(true, draw.drawn_text().contains('x'), "scrolled text remains drawable");
		assert_equal(true, view.text_to_client({200, 0}).x > view.text_to_client({199, 0}).x,
		             "caret positions remain ordered after scrolling");
	}

	void should_reveal_a_place_out_of_sight_in_the_middle()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		doc_probe view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		std::string text;
		for (auto i = 0; i < 200; ++i) text += std::format("line {}\n", i);
		buffer->set_text(text);
		view.set_buffer(buffer, {});
		ui::test::fake_measure_context measure;
		layout(view, measure, {400, 320});
		view.layout();
		view.recalc_vert_scrollbar();

		const auto line_middle = [&](const int line)
		{
			const auto at = view.text_to_client({0, line});
			return at.y;
		};
		view.reveal({0, 100});
		const auto middle = line_middle(100);
		assert_equal(true, middle > 320 / 3 && middle < 320 * 2 / 3, "a line out of sight comes to the middle");
		const auto scrolled = view.scroll_offset().y;
		view.reveal({0, 103});
		assert_equal(scrolled, view.scroll_offset().y, "and one in sight stays where it is");
		view.reveal({0, 0});
		assert_equal(0, view.scroll_offset().y, "the top goes no further than the top");
	}

	void should_keep_a_message_line_above_its_line()
	{
		for (const auto wrap : {false, true})
		{
			const auto mode = wrap ? "wrapped"s : "unwrapped"s;
			ui::test::recording_view_host host;
			const ui::view_theme theme;
			doc_probe view(host, theme);
			auto buffer = std::make_shared<ui::text_buffer>(host);
			std::string text;
			for (auto i = 0; i < 200; ++i) text += std::format("    line {}\n", i);
			buffer->set_text(text);
			view.set_buffer(buffer, {});
			view.set_word_wrap(wrap);
			ui::test::fake_measure_context measure;
			layout(view, measure, {400, 320});
			view.layout();
			view.recalc_vert_scrollbar();
			const auto row = view.font_extent().cy;
			const auto height = view.content_extent().cy;

			view.set_annotations({{.line = 5, .text = "why this line needs a look"}});
			assert_equal(height + row, view.content_extent().cy, "the message adds a row to the text", mode);
			assert_equal(2 * row, view.text_to_client({0, 5}).y - view.text_to_client({0, 4}).y,
			             "the message takes a row above its line", mode);
			assert_equal(row, view.text_to_client({0, 6}).y - view.text_to_client({0, 5}).y, "and none below it", mode);
			const auto message = core::pointi{100, view.text_to_client({0, 5}).y - row / 2};
			const auto under = core::pointi{100, view.text_to_client({0, 5}).y + row / 2};
			assert_equal(0, view.annotation_at(message), "a point on the message finds it", mode);
			assert_equal(-1, view.annotation_at(under), "the line under it is text", mode);
			assert_equal(5, view.text_at(under).y, "hit testing finds the line below the message", mode);
			assert_equal(6, view.text_at({100, view.text_to_client({0, 6}).y + row / 2}).y, "and the lines after it",
			             mode);

			ui::test::recording_draw_context draw({0, 0, 400, 320});
			view.paint(draw, false);
			assert_equal(true, draw.drawn_text().contains("why this line needs a look"), "the message is drawn", mode);

			buffer->cursor_pos({2, 1});
			(void)view.send_event(ui::pointer_down_event{{.loc = message}});
			(void)view.send_event(ui::pointer_up_event{{.loc = message}});
			assert_equal(1, buffer->cursor_pos().y, "pressing the message leaves the caret where it was", mode);

			view.reveal({0, 150});
			view.reveal({0, 5});
			const auto message_top = view.text_to_client({0, 5}).y - row;
			assert_equal(true, message_top >= 0 && message_top + 2 * row <= 320,
			             "revealing the line brings its message into sight too", mode);

			host.count_changes.clear();
			{
				ui::undo_group group(buffer);
				(void)buffer->insert_text(group, {0, 0}, "new\nnew\n");
			}
			for (const auto& [at, delta] : host.count_changes) view.line_count_changed(at, delta);
			assert_equal(7, view.annotations().front().line, "lines inserted above move it down with its line", mode);
			host.count_changes.clear();
			{
				ui::undo_group group(buffer);
				(void)buffer->delete_text(group, ui::text_selection{{0, 6}, {0, 8}});
			}
			for (const auto& [at, delta] : host.count_changes) view.line_count_changed(at, delta);
			assert_equal(true, view.annotations().empty(), "removing its line removes it", mode);
		}
	}

	void should_offer_document_context_commands()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		ui::test::fake_clipboard clipboard;
		edit_probe editable(host, theme, ui::view_context::none(), clipboard);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("hello world");
		editable.set_buffer(buffer, {});
		editable.select_all_text();

		const auto commands = editable.default_popup_menu();
		assert_equal(5u, static_cast<uint32_t>(commands.size()), "document menu item count");
		if (commands.size() != 5) return;
		assert_equal_strict("Cu&t", commands[0]->text, "cut command");
		assert_equal_strict("&Copy", commands[1]->text, "copy command");
		assert_equal_strict("&Paste", commands[2]->text, "paste command");
		assert_equal(true, commands[3] == nullptr, "a separator, which a menu draws only for no command");
		assert_equal(true, commands[0]->enable, "cut enabled with selection");
		assert_equal(true, commands[1]->enable, "copy enabled with selection");
		assert_equal(true, commands[4]->enable, "select-all enabled");

		doc_probe readonly(host, theme, ui::view_context::none(), clipboard);
		readonly.set_buffer(buffer, {});
		readonly.select_all_text();
		const auto read_only_commands = readonly.default_popup_menu();
		assert_equal(false, read_only_commands[0]->enable, "read-only cut disabled");
		assert_equal(true, read_only_commands[1]->enable, "read-only copy enabled");
		assert_equal(false, read_only_commands[2]->enable, "read-only paste disabled");
	}

}

namespace
{
	void should_keep_document_panels_consistent()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		ui::test::fake_measure_context mc;
		core::recti expected;
		const auto check_panel = [&](std::unique_ptr<ui::doc_view> content_owned, const bool first)
		{
			auto* const content = content_owned.get();
			auto buffer = std::make_shared<ui::text_buffer>(host);
			buffer->set_text("document");
			content->set_buffer(buffer, {});
			ui::document_panel panel(std::move(content_owned));
			const auto extent = panel.measure(mc, 300);
			assert_equal(300, extent.cx, "each document panel fills its column");
			assert_equal(ui::panel_element::content_padding * 2, extent.cy,
			             "each document viewport has the same inset");
			panel.layout(mc, {20, 30, 320, 94});
			assert_equal(true, content->bounds == core::recti(28, 38, 312, 86), "flex applies the common panel inset");
			if (first) expected = content->bounds;
			else assert_equal(true, expected == content->bounds, "text, Markdown and hex share panel geometry");
			int visited = 0;
			panel.visit_children([&](ui::element& child)
			{
				if (&child == content) ++visited;
			});
			assert_equal(1, visited, "panel exposes document input to the element tree");
			ui::test::fake_draw_context dc({0, 0, 500, 300});
			dc.colors.background = 0x808080;
			dc.colors.bg_alpha = 0;
			panel.render(dc, {5, 7});
			assert_equal(true, !dc.texts.empty(), "panel renders its document content");
			assert_equal(true,
			             std::ranges::any_of(dc.fills, [&](const auto& fill)
			{ return fill.rect == panel.bounds.offset(5, 7) && fill.color.a > 0.1f; }),
			             "the document's own panel remains visible independently of overlay background alpha");
			content->select_all_text();
			assert_equal_strict("document", content->select_text(), "panel leaves source selection and copy intact");
		};
		check_panel(std::make_unique<ui::read_only_doc_view>(host, theme), true);
		check_panel(std::make_unique<ui::markdown_view>(host, theme), false);
		check_panel(std::make_unique<ui::hex_view>(host, theme), false);
		mc.scale_factor = 2.0;
		auto content_owned = std::make_unique<ui::read_only_doc_view>(host, theme);
		auto* const content = content_owned.get();
		ui::document_panel panel(std::move(content_owned));
		panel.layout(mc, {0, 0, 300, 100});
		assert_equal(ui::panel_element::content_padding * 2, content->bounds.left, "panel padding scales exactly once");
	}

	void should_draw_minimap_markers_and_overlay_hook()
	{
		struct hook_doc final : ui::doc_view
		{
			mutable int overlay_draws = 0;
			int overlay_clicks = 0;
			hook_doc(ui::view_host& h, const ui::view_theme& t) : ui::doc_view(h, t) {}
			void draw_overlay(render::draw_context&, const core::recti&) const override { ++overlay_draws; }
			bool on_overlay_click(const core::pointi p) override
			{
				if (p.y < 18)
				{
					++overlay_clicks;
					return true;
				}
				return false;
			}
		};

		ui::test::recording_view_host host;
		const ui::view_theme theme;
		hook_doc view(host, theme);
		view.show_minimap(true);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		std::string text;
		for (int i = 0; i < 40; ++i) text += "int line_" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
		buffer->set_text(text);
		view.set_buffer(buffer, {});
		ui::test::fake_measure_context mc;
		static_cast<ui::control&>(view).layout(mc, {0, 0, 480, 200});

		view.set_minimap_markers({{20, core::rgba(230, 70, 70), 1}, {5, core::rgba(70, 200, 110), 0}});
		assert_equal(2_z, view.minimap_markers().size(), "stores sorted minimap markers");
		assert_equal(5, view.minimap_markers()[0].line, "sorts minimap markers by line");

		ui::test::fake_draw_context dc({0, 0, 480, 200});
		view.paint(dc, true);
		assert_equal(1, view.overlay_draws, "calls overlay hook on paint");
		assert_equal(0, view.first_visible_line(), "top visible line starts at 0");

		view.scroll_to_line(15);
		assert_equal(true, view.first_visible_line() >= 10, "first_visible_line tracks vertical scroll");

		view.send_event(ui::pointer_down_event{{.loc = {80, 8}}});
		assert_equal(1, view.overlay_clicks, "overlay intercepts click before text selection");
	}
}

void register_ui_doc_view_tests(test_registry& tests)
{
	tests.add(std::string("Should keep document panels consistent"), should_keep_document_panels_consistent);
	tests.add("Should draw minimap markers and overlay hook"s, should_draw_minimap_markers_and_overlay_hook);
	tests.add("Should round-trip document hit testing"s, should_round_trip_document_locations);
	tests.add("Should wrap without changing document text"s, should_wrap_without_changing_the_buffer);
	tests.add("Should select and copy document text"s, should_select_and_copy_document_text);
	tests.add("Should edit through the document control"s, should_edit_through_the_document_control);
	tests.add("Should break the line at Return"s, should_break_the_line_at_return);
	tests.add("Should keep document caret geometry"s, should_keep_caret_in_the_document);
	tests.add("Should preserve text when cut is refused"s, should_not_cut_when_the_clipboard_refuses);
	tests.add("Should paint document text"s, should_paint_document_text);
	tests.add("Should keep scrolled text inside its margin"s, should_keep_scrolled_text_inside_its_margin);
	tests.add("Should reveal a place out of sight in the middle"s, should_reveal_a_place_out_of_sight_in_the_middle);
	tests.add("Should keep a message line above its line"s, should_keep_a_message_line_above_its_line);
	tests.add("Should offer document context commands"s, should_offer_document_context_commands);
}
