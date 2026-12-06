// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn controls and menu, driven without a window: a host stands in for the window layer,
// text is 8 pixels a byte and 20 high so positions are arithmetic, and the models the controls edit
// with - moved here with their tests from Diffractor - are checked on their own.

#include "libdesktop/ui.h"
#include "libdesktop/ui/app_bars.h"
#include "libdesktop/ui/bubble.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/edit_model.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/menu.h"
#include "libdesktop/render/software.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"
#include "controls_internal.h"

using namespace std::literals;

#include <condition_variable>
#include <format>
#include <mutex>
#include <set>
#include <thread>

namespace
{
	class fixed_layout final : public render::text_layout
	{
	public:
		std::string text;
		int* updates = nullptr;

		explicit fixed_layout(int& update_count) : updates(&update_count) {}

		void update(const std::string_view text_in, render::text_style) override
		{
			text = text_in;
			++*updates;
		}

		core::sizei measure_text(const int cx, int) override
		{
			return {std::min(cx, static_cast<int>(text.size()) * 8), 20};
		}

		std::vector<int> offset_xs(const std::span<const size_t> utf8_offsets, int, int) override
		{
			std::vector<int> result;
			result.reserve(utf8_offsets.size());
			for (const auto offset : utf8_offsets) result.emplace_back(static_cast<int>(offset) * 8);
			return result;
		}
	};

	// Every byte 8 pixels wide and every line 20 high.
	class fixed_measure final : public render::measure_context
	{
	public:
		int layout_updates = 0;
		int prefix_measures = 0;

		fixed_measure() { bind_measure(*this); }

		core::sizei measure_text(const std::string_view text, render::font_face, const render::text_style style,
		                         const int cx, int)
		{
			++prefix_measures;
			const auto natural = static_cast<int>(text.size()) * 8;
			const auto wraps = style == render::text_style::multiline || style == render::text_style::multiline_center;
			const auto lines = wraps && cx > 0 ? std::max(1, (natural + cx - 1) / cx) : 1;
			return {std::min(std::max(cx, 1), natural), 20 * lines};
		}

		int text_line_height(render::font_face) { return 20; }

		render::text_layout_ptr create_text_layout(render::font_face)
		{
			return std::make_shared<fixed_layout>(layout_updates);
		}
	};

	// What a bubble shown from a popup was given to show, kept by the test.
	struct bubble_record
	{
		ui::element_ptr content;
		core::recti anchor;
		int x_focus = 0;
		bool beside = false;
		bool visible = false;
	};

	// The bubble a popup's owner keeps, writing what it is given into the test's record.
	class recording_bubble final : public ui::bubble_frame
	{
	public:
		explicit recording_bubble(bubble_record& record) : _record(record) {}

		void show(ui::element_ptr shown, const core::recti bounds, const int focus, int, const bool horizontal) override
		{
			_record.content = std::move(shown);
			_record.anchor = bounds;
			_record.x_focus = focus;
			_record.beside = horizontal;
			_record.visible = true;
		}

		void hide() override { _record.visible = false; }
		bool is_visible() const override { return _record.visible; }

	private:
		bubble_record& _record;
	};

	// What the window layer was asked of a popup, kept by the test once the popup has gone.
	struct popup_record
	{
		ui::frame_id id = 0;
		core::recti bounds;
		bool visible = false;
		bool destroyed = false;
		int invalidations = 0;
		// The bubbles made from it, the last of them the one shown now.
		std::vector<std::unique_ptr<bubble_record>> bubbles;
		bubble_record* bubble = nullptr;

		// What draws in it and is given its pointer, as a window would give it, while the popup is there.
		[[nodiscard]] ui::frame_host* content() const
		{
			auto* const frame = ui::find_frame(id);
			return frame ? frame->listener() : nullptr;
		}
	};

	// A popup the menu or a control owns, writing what it is asked into the test's record.
	class recording_frame final : public ui::null_frame
	{
	public:
		recording_frame(popup_record& record, ui::frame_host& content) : _record(record), _content(content)
		{
			_record.id = id();
		}

		ui::frame_host* listener() const override { return &_content; }

		ui::bubble_window_ptr create_bubble() override
		{
			_record.bubbles.push_back(std::make_unique<bubble_record>());
			_record.bubble = _record.bubbles.back().get();
			return std::make_unique<recording_bubble>(*_record.bubble);
		}

		void destroy() override
		{
			_record.destroyed = true;
			_record.visible = false;
		}

		bool is_visible() const override { return _record.visible; }
		core::recti window_bounds() const override { return _record.bounds; }

		void window_bounds(const core::recti b, const bool v) override
		{
			_record.bounds = b;
			_record.visible = v;
		}

		void show(const bool s) override { _record.visible = s; }
		void invalidate(core::recti, bool) override { ++_record.invalidations; }
		bool is_enabled() const override { return true; }
		bool is_occluded() const override { return false; }
		core::pointi cursor_location() override { return {}; }

	private:
		popup_record& _record;
		ui::frame_host& _content;
	};
	// The window's host: its tree, each root at where its content sits, and what it is told.
	class recording_listener final : public ui::frame_host
	{
	public:
		std::vector<std::pair<ui::element_ptr, core::pointi>> roots;
		std::vector<std::pair<bool, ui::control*>> focus;
		std::vector<ui::command_ptr> hovered;

		void visit_elements(core::function_ref<void(ui::element&, core::pointi)> visit) override
		{
			for (const auto& [e, offset] : roots)
				if (e) visit(*e, offset);
		}

		void on_window_layout(render::measure_context&, core::sizei, bool) override {}
		void on_window_paint(render::draw_context&) override {}

		bool on_event(const ui::frame_event& event) override
		{
			return ui::dispatch(event, [this](const ui::focus_changed_event& e) {
				focus.emplace_back(e.has_focus, e.child);
			}, [this](const ui::command_hover_event& e) { hovered.push_back(e.command); });
		}
	};

	// The window layer, as the controls see it: client pixels map to the screen 1000 across and 500 down.
	class test_host final
	{
	public:
		fixed_measure fixed;
		render::measure_context* metrics = &fixed;
		// Before the tree, whose controls own the popups that write into them.
		std::vector<std::unique_ptr<popup_record>> popups;
		ui::input_manager_ptr input;
		std::unique_ptr<recording_listener> events = std::make_unique<recording_listener>();
		std::vector<core::recti> invalidated;
		std::vector<std::vector<ui::command_ptr>> menus;
		std::vector<core::recti> menu_bounds;
		bool keyboard = false;
		bool captured = false;
		bool dialog = false;
		bool closed = false;
		bool cancelled = false;
		bool typing = false;
		bool caption = false;
		core::recti caret;

		test_host() : input(std::make_unique<ui::input_manager>(*this)) {}

		~test_host() { input->detach(); }

		// A control at the root of the window's tree, found by its input manager as a layout finds it.
		template <class T> T* add(std::unique_ptr<T> c)
		{
			auto* const raw = c.get();
			events->roots.emplace_back(std::move(c), core::pointi{});
			input->layout();
			return raw;
		}

		ui::edit* create_edit(const ui::edit_styles& styles, const std::string_view text,
		                      std::function<void(const std::string&)> changed)
		{
			return add(ui::detail::make_edit(styles, text, std::move(changed)));
		}

		ui::slider_control* create_slider(const int min, const int max, std::function<void(int, bool)> changed)
		{
			return add(ui::detail::make_slider(min, max, std::move(changed)));
		}

		ui::toolbar* create_toolbar(const ui::toolbar_styles& styles, const std::vector<ui::command_ptr>& buttons)
		{
			return add(ui::make_toolbar(styles, buttons));
		}

		ui::button* create_button(const icon_index icon, const std::string_view title, const std::string_view details,
		                          std::function<void()> invoke, const bool default_button)
		{
			return add(ui::detail::make_button(icon, title, details, std::move(invoke), default_button));
		}

		ui::button* create_check_button(const bool val, const std::string_view text, const bool is_radio,
		                                std::function<void(bool)> changed, const int radio_group)
		{
			return add(ui::detail::make_check_button(val, text, is_radio, std::move(changed), radio_group));
		}

		ui::date_time_control* create_date_time_control(const core::date_t val,
		                                                std::function<void(core::date_t)> changed,
		                                                const bool include_time)
		{
			return add(ui::detail::make_date_time_control(val, std::move(changed), include_time));
		}

		// Where a layout puts a control, and whether it is shown; then found there.
		void place(ui::control* const c, const core::recti bounds, const bool visible)
		{
			c->is_visible(visible);
			c->layout(fixed, bounds);
			input->layout();
		}

		// The tree, drawn as the window's host draws it.
		void paint(render::draw_context& dc) const
		{
			for (const auto& [e, offset] : events->roots)
			{
				if (e->is_visible()) e->render(dc, offset);
			}
		}

		// Moves the content of the window's tree, as a scrolled region does; then found there.
		void scroll(const int dx, const int dy)
		{
			for (auto& root : events->roots) root.second = root.second + core::pointi{dx, dy};
			input->layout();
		}

		static constexpr core::pointi screen_origin{1000, 500};

		render::measure_context* measure() { return metrics; }
		void invalidate(const core::recti bounds) { invalidated.push_back(bounds); }
		bool has_keyboard_focus() const { return keyboard; }

		void take_keyboard_focus()
		{
			if (keyboard) return;
			keyboard = true;
			input->keyboard_focus(true);
		}

		void lose_keyboard_focus()
		{
			keyboard = false;
			input->keyboard_focus(false);
		}

		void capture_pointer(const bool capture) { captured = capture; }
		void set_cursor(platform::cursor) {}
		core::pointi client_to_screen(const core::pointi loc) const { return loc + screen_origin; }

		void track_menu(const core::recti screen_bounds, const std::vector<ui::command_ptr>& commands)
		{
			menus.push_back(commands);
			menu_bounds.push_back(screen_bounds);
		}

		ui::frame_ptr create_popup(ui::frame_host& content, const render::color_style&)
		{
			popups.push_back(std::make_unique<popup_record>());
			return std::make_unique<recording_frame>(*popups.back(), content);
		}

		ui::frame_host* listener() const { return events.get(); }

		// The window itself took the keyboard back from a control.
		int keyboard_to_frame_count = 0;
		void keyboard_to_frame() { ++keyboard_to_frame_count; }

		void text_input(const bool active, const core::recti c)
		{
			typing = active;
			caret = c;
		}

		void caret_timer(bool, std::chrono::milliseconds) {}
		bool is_dialog() const { return dialog; }

		void close(const bool cancel)
		{
			closed = true;
			cancelled = cancel;
		}

		bool presents_caption_button() const { return caption; }

		void type(const std::string_view text) const { input->text_input(text); }

		bool key(const platform::key k, const platform::key_state keys = {}) const { return input->key_down(k, keys); }

		void click(const core::pointi loc, const platform::key_state keys = {}) const
		{
			input->pointer_down({.loc = loc, .keys = keys});
			input->pointer_up({.loc = loc, .keys = keys});
		}
	};

	platform::key_state shift_key()
	{
		platform::key_state keys;
		keys.shift = true;
		return keys;
	}

	platform::key_state control_key()
	{
		return platform::key_state::primary_only();
	}

	std::string command_texts(const std::vector<ui::command_ptr>& commands)
	{
		std::string result;

		for (const auto& c : commands)
		{
			if (!result.empty()) result += "|";
			result += c ? c->text : "-";
		}

		return result;
	}

	// Controls or a window painted into the software canvas, read back a pixel at a time as 0xRRGGBB.
	class painted_canvas
	{
		render::software_present_target_ptr _target = render::create_memory_present_target();
		render::draw_context_device_ptr _ctx;
		core::sizei _extent;
		render::software_buffer _buffer;

	public:
		explicit painted_canvas(const core::sizei extent) : _extent(extent)
		{
			ui::style::install({});
			_ctx = render::create_software_draw_context(render::create_text_engine(render::default_font_size), _target,
			                                            render::default_font_size);
		}

		// A set's controls, over a host's colours.
		painted_canvas(test_host& host, const core::sizei extent, const render::color_style& colors) :
			painted_canvas(extent)
		{
			_ctx->colors = colors;
			host.metrics = _ctx.get();
		}

		void paint(const test_host& host)
		{
			_ctx->begin_draw(_extent, render::default_font_size, {});
			_ctx->clear(core::color(_ctx->colors.background, 1.0f));
			host.paint(*_ctx);
			_ctx->render();
			_buffer = _target->acquire_buffer(_extent);
		}

		// A window, which paints the whole of itself.
		void paint(ui::frame_host& window)
		{
			_ctx->begin_draw(_extent, render::default_font_size, {});
			window.on_window_paint(*_ctx);
			_ctx->render();
			_buffer = _target->acquire_buffer(_extent);
		}

		uint32_t pixel(const int x, const int y) const
		{
			const auto* const p = _buffer.bits + y * _buffer.stride + x * 4;
			return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16;
		}

		static uint32_t rgb(const core::color32 c)
		{
			return core::get_r(c) << 16 | core::get_g(c) << 8 | core::get_b(c);
		}

		int count(const core::recti r, const uint32_t rgb) const
		{
			auto result = 0;
			for (auto y = r.top; y < r.bottom; ++y)
			{
				for (auto x = r.left; x < r.right; ++x)
					if (pixel(x, y) == rgb) ++result;
			}
			return result;
		}
	};

	// The largest difference in one channel: how far apart two colours read.
	int channel_distance(const uint32_t a, const uint32_t b)
	{
		auto result = 0;
		for (const auto shift : {0, 8, 16})
		{
			result = std::max(result,
			                  std::abs(static_cast<int>(a >> shift & 0xff) - static_cast<int>(b >> shift & 0xff)));
		}
		return result;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Models
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_edit_single_line_text()
{
	ui::text_edit_model edit;
	edit.text("Hello world");
	edit.select(6, 11);
	edit.insert("Diffractor");
	assert_equal_strict("Hello Diffractor", edit.text(), "replace selection");

	edit.move_left(true);
	assert_equal(true, edit.has_selection(), "shift-left selects");
	edit.move_left();
	assert_equal(false, edit.has_selection(), "left collapses selection");
	assert_equal(15_z, edit.caret(), "left collapses to selection start");

	edit.text("A\u00e9B");
	edit.move_left();
	edit.backspace();
	assert_equal_strict("AB", edit.text(), "backspace removes one UTF-8 code point");
	assert_equal(1_z, edit.caret(), "caret remains on UTF-8 boundary");

	edit.select_all();
	edit.insert("one\r\ntwo\nthree");
	assert_equal_strict("one two three", edit.text(), "paste is normalized to one line");

	edit.text("keep selection");
	edit.select(5, 14);
	assert_equal(false, edit.paste_from_clipboard([]() -> std::optional<std::string> { return std::nullopt; }),
	             "unavailable clipboard text is not pasted");
	assert_equal_strict("keep selection", edit.text(), "unavailable paste preserves text");
	assert_equal(true, edit.has_selection(), "unavailable paste preserves selection");
	assert_equal(true, edit.paste_from_clipboard([] { return std::optional<std::string>{""}; }),
	             "valid empty clipboard text is pasteable");
	assert_equal_strict("keep ", edit.text(), "valid empty paste erases selection");
	edit.undo();
	assert_equal_strict("keep selection", edit.text(), "empty paste remains undoable");

	edit.select(5, 14);
	assert_equal(false, edit.cut_to_clipboard([](std::string_view) { return false; }),
	             "failed cut publication is reported");
	assert_equal_strict("keep selection", edit.text(), "failed cut preserves text");
	assert_equal(true, edit.has_selection(), "failed cut preserves selection");
	std::string cut_text;
	assert_equal(true,
	             edit.cut_to_clipboard(
					 [&cut_text](const std::string_view value)
	{
		cut_text = value;
		return true;
	}),
	             "successful cut is reported");
	assert_equal_strict("selection", cut_text, "cut publishes selection before erasing");
	assert_equal_strict("keep ", edit.text(), "successful cut erases selection");

	edit.text("one two three");
	edit.move_word_left();
	assert_equal(8_z, edit.caret(), "control-left moves to previous word");
	edit.backspace_word();
	assert_equal_strict("one three", edit.text(), "control-backspace removes previous word");
	edit.undo();
	assert_equal_strict("one two three", edit.text(), "undo restores word deletion");
	edit.redo();
	assert_equal_strict("one three", edit.text(), "redo reapplies word deletion");

	edit.text("alpha beta");
	edit.select_word(7);
	assert_equal_strict("beta", edit.selected_text(), "double-click model selects a word");
	edit.erase_selection();
	assert_equal_strict("alpha ", edit.text(), "cut removes selected word");
	edit.undo();
	assert_equal_strict("alpha beta", edit.text(), "undo restores cut text");

	edit.begin_edit();
	edit.select_all();
	edit.insert("changed");
	edit.cancel_edit();
	assert_equal_strict("alpha beta", edit.text(), "cancel restores edit-start value");

	// Single-line text() normalizes line breaks, and typed words coalesce into one undo step per word.
	edit.text("line1\r\nline2");
	assert_equal_strict("line1 line2", edit.text(), "single-line text() normalizes line breaks");

	edit.text("");
	for (const char ch : std::string_view("hello world")) edit.insert(std::string_view(&ch, 1));
	assert_equal_strict("hello world", edit.text(), "typed words build the string");
	edit.undo();
	assert_equal_strict("hello ", edit.text(), "first undo removes the second typed word");
	edit.undo();
	assert_equal_strict("", edit.text(), "second undo removes the first typed word");
}

// A multi-line model keeps the breaks it is given, as one kind, and knows where each paragraph runs.
static void should_keep_line_breaks_in_multi_line_text()
{
	ui::text_edit_model edit(true);
	edit.text("one\r\ntwo\rthree");
	assert_equal_strict("one\ntwo\nthree", edit.text(), "every break is kept as a line feed");

	edit.move_to(5);
	assert_equal(4_z, edit.paragraph_start(edit.caret()), "the paragraph starts after the break before it");
	assert_equal(7_z, edit.paragraph_end(edit.caret()), "and ends at the break after it");

	edit.insert("\r\n");
	assert_equal_strict("one\nt\nwo\nthree", edit.text(), "typed breaks are line feeds too");
}

static void should_edit_a_segmented_date()
{
	using seg = ui::date_segment;

	// Order and separators follow the display locale, so the field is built from it rather than
	// from one hard-coded arrangement.
	{
		const ui::date_edit_model dmy(ui::date_field_order::dmy, false);
		assert_equal(true, dmy.segments() == std::vector{seg::day, seg::month, seg::year}, "day first");

		const ui::date_edit_model mdy(ui::date_field_order::mdy, false);
		assert_equal(true, mdy.segments() == std::vector{seg::month, seg::day, seg::year}, "month first");

		const ui::date_edit_model ymd(ui::date_field_order::ymd, true);
		assert_equal(true,
		             ymd.segments() ==
		                 std::vector{seg::year, seg::month, seg::day, seg::hour, seg::minute, seg::second},
		             "year first, and a clock is always most significant first");
	}

	ui::date_edit_model m(ui::date_field_order::dmy, true);
	m.value(core::date_t(2025, 8, 16, 18, 11, 56));

	// Left and Right walk the segments and stop at the ends, so the arrows stay inside the field and
	// Tab has a false answer to act on.
	assert_equal(true, m.active_segment() == seg::day, "the field opens on its first segment");
	assert_equal(false, m.move(-1), "and there is nothing to the left of it");
	assert_equal(true, m.move(1), "Right moves on");
	assert_equal(true, m.active_segment() == seg::month, "to the next segment in locale order");
	m.active(5);
	assert_equal(false, m.move(1), "and stops at the last segment rather than wrapping");

	// Every segment is padded to its width, so the field does not change shape as it is edited.
	assert_equal_strict("16", m.text(0), "day");
	assert_equal_strict("08", m.text(1), "month is padded");
	assert_equal_strict("2025", m.text(2), "year is four digits");
	assert_equal_strict("18", m.text(3), "hour");
	assert_equal_strict("11", m.text(4), "minute");
	assert_equal_strict("56", m.text(5), "second");

	// One step is one unit of the active segment applied to the whole date, so a bound rolls into
	// the neighbour rather than wrapping the segment on its own. That is what a clock does.
	m.value(core::date_t(2025, 12, 31, 23, 59, 59));
	m.active(5);
	m.step(1);
	assert_equal(core::date_t(2026, 1, 1, 0, 0, 0), m.value(), "a second rolls the whole date over");

	m.value(core::date_t(2025, 12, 31, 0, 0, 0));
	m.active(1);
	m.step(1);
	assert_equal(core::date_t(2026, 1, 31, 0, 0, 0), m.value(), "December rolls into January of the next year");

	m.value(core::date_t(2026, 1, 1, 0, 0, 0));
	m.active(1);
	m.step(-1);
	assert_equal(core::date_t(2025, 12, 1, 0, 0, 0), m.value(), "and back the other way");

	// A month step can land on a day the new month does not have. 31 April is not a date, so the
	// day is clamped rather than the whole value being refused or silently rolled into May.
	m.value(core::date_t(2025, 1, 31, 0, 0, 0));
	m.active(1);
	m.step(1);
	assert_equal(core::date_t(2025, 2, 28, 0, 0, 0), m.value(), "31 January steps to the end of February");

	m.value(core::date_t(2024, 1, 31, 0, 0, 0));
	m.active(1);
	m.step(1);
	assert_equal(core::date_t(2024, 2, 29, 0, 0, 0), m.value(), "and a leap year has the extra day");

	// Stepping the year off a leap day does the same.
	m.value(core::date_t(2024, 2, 29, 0, 0, 0));
	m.active(2);
	m.step(1);
	assert_equal(core::date_t(2025, 2, 28, 0, 0, 0), m.value(), "29 February steps to the 28th");

	// Digits type left to right and the segment advances when it can hold no more, so a date is
	// typed straight through without reaching for a separator key.
	m.value(core::date_t(2025, 8, 16, 0, 0, 0));
	m.active(0);
	m.type_digit('0');
	m.type_digit('4');
	assert_equal(4, m.field(seg::day), "two digits fill the day");
	assert_equal(true, m.active_segment() == seg::month, "and the field moves on by itself");

	m.type_digit('7');
	assert_equal(7, m.field(seg::month), "a digit no second digit could follow finishes the segment");
	assert_equal(true, m.active_segment() == seg::year, "so that one advances too");

	m.type_digit('1');
	m.type_digit('9');
	m.type_digit('9');
	m.type_digit('9');
	assert_equal(1999, m.field(seg::year), "a year takes four");
	assert_equal(core::date_t(1999, 7, 4, 0, 0, 0), m.value(), "and the typed date is the value");

	// A value the segment cannot hold starts again from that digit rather than being refused, which
	// is what a user retyping a wrong month means by it.
	m.value(core::date_t(2025, 8, 16, 0, 0, 0));
	m.active(1);
	m.type_digit('1');
	assert_equal(1, m.field(seg::month), "1 could still become 10, 11 or 12");
	m.type_digit('9');
	assert_equal(9, m.field(seg::month), "19 is not a month, so 9 starts the segment again");

	// Only the month has a name, so it is the only segment worth a drop menu.
	m.active(1);
	assert_equal(true, m.active_has_menu(), "the month offers its names");
	m.active(0);
	assert_equal(false, m.active_has_menu(), "a day is a number faster to type than to pick");
	m.active(2);
	assert_equal(false, m.active_has_menu(), "and so is a year");
}

static void should_replace_the_full_trailing_spelling_word()
{
	const auto invalid = [](const std::string_view word)
	{
		return word != "teh" && word != "x";
	};

	const auto replace_first = [](std::string text, const std::vector<ui::spelling_range>& ranges)
	{
		assert_equal(1_z, ranges.size(), "one misspelling is found");
		text.replace(ranges.front().start, ranges.front().end - ranges.front().start, "the");
		return text;
	};

	assert_equal_strict("the", replace_first("teh", ui::spelling_ranges("teh", invalid)),
	                    "a final word includes its last character");
	assert_equal_strict("prefix the", replace_first("prefix teh", ui::spelling_ranges("prefix teh", invalid)),
	                    "surrounding prefix text is untouched");
	assert_equal_strict("the ", replace_first("teh ", ui::spelling_ranges("teh ", invalid)),
	                    "a word followed by whitespace keeps the separator");

	const auto one = ui::spelling_ranges("x", invalid);
	assert_equal(1_z, one.size(), "a one-character final word is found");
	assert_equal(0_z, one.front().start, "one-character start");
	assert_equal(1_z, one.front().end, "one-character end remains exclusive");

	const auto accented = ui::spelling_ranges("caf\xc3\xa9 teh", invalid);
	assert_equal(1_z, accented.size(), "a word in another script is one word");
	assert_equal(6_z, accented.front().start, "offsets are UTF-8 bytes");
}

namespace
{
	class listed_dictionary final : public ui::spelling_dictionary
	{
	public:
		mutable std::vector<std::string> asked;
		std::vector<std::string> added;

		void queue_load() override {}

		bool is_word_valid(const std::string_view word) const override
		{
			asked.emplace_back(word);
			return word != "teh" || std::ranges::find(added, word) != added.end();
		}

		std::vector<std::string> suggest(const std::string_view word) const override
		{
			return word == "teh" ? std::vector<std::string>{"the", "ten"} : std::vector<std::string>{};
		}

		void add_word(const std::string_view word, std::function<void()> done) override
		{
			added.emplace_back(word);
			if (done) done();
		}
	};
}

// The control checks words against the dictionary it is given and knows of no other: the application
// supplies spell checking, and without it nothing is underlined.
static void should_check_edit_words_against_the_supplied_dictionary()
{
	listed_dictionary dictionary;
	const auto unknown = ui::unknown_words("the teh cat", &dictionary);

	assert_equal(1_z, unknown.size(), "the word the dictionary rejects is underlined");
	assert_equal_strict("teh", unknown.front().word, "which word");
	assert_equal(4_z, unknown.front().start, "where it starts");
	assert_equal(7_z, unknown.front().end, "where it ends");
	assert_equal(3_z, dictionary.asked.size(), "every word is asked of the dictionary");
	assert_equal(true, ui::unknown_words("the teh cat", nullptr).empty(), "without a dictionary nothing is underlined");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The edit
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_type_into_the_focused_edit_and_report_each_change()
{
	test_host host;
	std::vector<std::string> changes;
	const auto edit = host.create_edit({}, {}, [&changes](const std::string& text) { changes.push_back(text); });
	host.place(edit, {0, 0, 200, 28}, true);

	host.type("lost");
	assert_equal(true, changes.empty(), "typing reaches no edit until one has the focus");

	edit->focus();
	assert_equal(true, host.keyboard, "focusing an edit takes the window's keyboard");
	assert_equal(true, edit->has_focus(), "and the edit has the focus");
	assert_equal(true, host.typing, "so the window expects typing");

	host.type("ab");
	host.type("\x01");
	assert_equal_strict("ab", edit->text(), "what is typed is the text, without control characters");
	assert_equal(true, host.key(platform::key::backspace), "Backspace is the edit's");
	assert_equal_strict("a", edit->text(), "and takes the last character");
	assert_equal(2_z, changes.size(), "each change is reported once");
	assert_equal_strict("a", changes.back(), "with the text as it now is");

	assert_equal(false, host.key(platform::key::f5), "a key the edit has no use for is not taken");

	edit->text("set");
	assert_equal_strict("set", edit->text(), "text set from code replaces the text");
	assert_equal(2_z, changes.size(), "and is the owner's own value, so it is not reported back");
	host.type("s");
	assert_equal_strict("sets", changes.back(), "typing after it is, from the end it leaves the caret at");

	assert_equal(true, host.key(platform::key::a, control_key()), "Ctrl+A is the edit's");
	host.type("all");
	assert_equal_strict("all", edit->text(), "and selects the whole text");

	host.lose_keyboard_focus();
	assert_equal(false, edit->has_focus(), "an edit has the focus only while its window has the keyboard");
	assert_equal(false, host.typing, "and nothing is typed into it");
}

// The native edit placed the caret where it was pressed, extended a selection by dragging and with
// Shift, and selected a word on a double press.
static void should_place_the_caret_where_it_is_pressed()
{
	test_host host;
	const auto edit = host.create_edit({}, "hello world", {});
	host.place(edit, {0, 0, 300, 28}, true);

	// The text starts 4 pixels in, and every byte is 8 wide.
	const auto at = [](const int offset)
	{
		return core::pointi{4 + offset * 8, 14};
	};

	host.input->pointer_down({.loc = at(6)});
	host.input->pointer_move({.loc = at(11)});
	host.input->pointer_up({.loc = at(11)});
	host.type("there");
	assert_equal_strict("hello there", edit->text(), "a drag selects what it passes over");

	host.click(at(5));
	host.click(at(0), shift_key());
	host.type("Oh");
	assert_equal_strict("Oh there", edit->text(), "Shift and a press extend the selection");

	host.input->double_click({.loc = at(4)});
	host.input->pointer_up({.loc = at(4)});
	host.type("hi");
	assert_equal_strict("Oh hi", edit->text(), "a double press selects a word");

	// A press within a character of more than one byte lands on the nearer side of it, never inside it.
	edit->text("A\xc3\xa9"
	           "B");
	host.click({4 + 15, 14});
	host.type("x");
	assert_equal_strict("Ax\xc3\xa9"
	                    "B",
	                    edit->text(), "nearer its start, before it");
	edit->text("A\xc3\xa9"
	           "B");
	host.click({4 + 17, 14});
	host.type("x");
	assert_equal_strict("A\xc3\xa9"
	                    "xB",
	                    edit->text(), "nearer its end, after it");
}

// The address and filter boxes select everything when they take the focus, and the press that gave
// it them keeps that selection; the next press places the caret.
static void should_keep_the_selection_a_focusing_press_made()
{
	test_host host;
	ui::edit_styles styles;
	styles.select_all_on_focus = true;
	const auto edit = host.create_edit(styles, "search", {});
	host.place(edit, {0, 0, 300, 28}, true);

	host.click({4 + 3 * 8, 14});
	host.type("x");
	assert_equal_strict("x", edit->text(), "the press that focused the edit left everything selected");

	edit->text("search");
	host.click({4 + 3 * 8, 14});
	host.type("x");
	assert_equal_strict("seaxrch", edit->text(), "a press in a focused edit places the caret");
}

// An owner's key handler sees each key before the edit edits with it, and a key it takes goes no
// further: the address box runs a search on Return.
static void should_offer_keys_to_the_owner_first()
{
	test_host host;
	std::vector<platform::key> offered;
	ui::edit_styles styles;
	styles.capture_key_down = [&offered](const platform::key key, platform::key_state)
	{
		offered.push_back(key);
		return key == platform::key::enter;
	};

	const auto edit = host.create_edit(styles, "abc", {});
	host.place(edit, {0, 0, 300, 28}, true);
	edit->focus();

	assert_equal(true, host.key(platform::key::enter), "a key the owner takes is taken");
	assert_equal(true, host.key(platform::key::left), "and the edit still edits with the rest");
	assert_equal(2_z, offered.size(), "the owner saw both");
	assert_equal(true, offered.front() == platform::key::enter, "in the order they came");
}

// Selection offsets count the bytes of the UTF-8 text, and a negative offset is its end. One that falls
// inside a character moves to its start.
static void should_select_by_byte_offsets()
{
	test_host host;
	const auto edit = host.create_edit({}, "\xc3\xa9\xf0\x9f\x98\x80x", {});
	host.place(edit, {0, 0, 300, 28}, true);
	edit->focus();

	edit->select(6, -1);
	host.type("y");
	assert_equal_strict("\xc3\xa9\xf0\x9f\x98\x80y", edit->text(),
	                    "an accented letter is two bytes and an emoji four, and -1 is the end");

	edit->select(0, 2);
	host.type("e");
	assert_equal_strict("e\xf0\x9f\x98\x80y", edit->text(), "a selection from the start");

	edit->select(3, 3);
	host.type("z");
	assert_equal_strict("ez\xf0\x9f\x98\x80y", edit->text(), "an offset inside a character moves to its start");
}

// Text is the same on every platform: lines end in '\n' however they were given.
static void should_report_line_breaks_as_new_lines()
{
	test_host host;
	ui::edit_styles styles;
	styles.multi_line = true;
	styles.want_return = true;
	std::string last;
	const auto edit = host.create_edit(styles, {}, [&last](const std::string& text) { last = text; });
	host.place(edit, {0, 0, 300, 100}, true);
	edit->focus();

	host.type("a");
	assert_equal(true, host.key(platform::key::enter), "Return is a new line in an edit that takes it");
	host.type("b");
	assert_equal_strict("a\nb", edit->text(), "lines end LF");
	assert_equal_strict(edit->text(), last, "and the change reports the same");

	edit->text("one\r\ntwo");
	assert_equal_strict("one\ntwo", edit->text(), "a CR LF given from code reads back as LF");
	edit->select(4, -1);
	host.type("z");
	assert_equal_strict("one\nz", edit->text(), "and offsets count the line break as one byte");
}

// A long paragraph wraps after the last space that fits, and Up and Down move between the lines it
// wraps to, keeping the caret's column.
static void should_wrap_lines_and_move_between_them()
{
	test_host host;
	ui::edit_styles styles;
	styles.multi_line = true;
	const auto edit = host.create_edit(styles, "aaa bbb ccc", {});

	// 60 pixels of text across: "aaa " is 32 and "aaa bbb" 56, "aaa bbb " 64.
	host.place(edit, {0, 0, 68, 100}, true);
	edit->focus();

	const auto first = ui::probe_edit_range_bounds(edit, 0, 3);
	const auto second = ui::probe_edit_range_bounds(edit, 8, 11);
	assert_equal(true, !first.is_empty() && !second.is_empty(), "both lines are laid out");
	assert_equal(true, second.top > first.top, "the last word wraps to a line of its own");

	edit->select(1, 1);
	host.key(platform::key::down);
	host.type("X");
	assert_equal_strict("aaa bbb cXcc", edit->text(), "Down keeps the column on the next line");

	host.key(platform::key::home);
	host.type("Y");
	assert_equal_strict("aaa bbb YcXcc", edit->text(), "Home goes to the start of the line, not the text");

	host.key(platform::key::up);
	host.key(platform::key::end);
	host.type("Z");
	assert_equal_strict("aaa bbbZ YcXcc", edit->text(), "End stops before the space a line wrapped at");
}

static void should_hit_test_the_last_trailing_spelling_character()
{
	test_host host;
	listed_dictionary dictionary;
	ui::edit_styles styles;
	styles.spelling = &dictionary;
	const auto edit = host.create_edit(styles, "prefix teh", {});
	host.place(edit, {0, 0, 220, 30}, true);

	const auto bounds = ui::probe_edit_range_bounds(edit, 7, 10);
	assert_equal(true, !bounds.is_empty(), "the spelling bounds include a trailing word whose end is exclusive");
	assert_equal(true, bounds.contains({4 + 9 * 8 + 1, 15}), "the spelling hit-test reaches the final character");
	assert_equal(false, bounds.contains({4 + 10 * 8 + 1, 15}), "and stops after it");
}

// The context menu offers the dictionary's suggestions for a word it does not know, under the pointer,
// and the ordinary editing commands everywhere.
static void should_offer_spelling_suggestions_over_a_misspelled_word()
{
	test_host host;
	listed_dictionary dictionary;
	ui::edit_styles styles;
	styles.spelling = &dictionary;
	std::string last;
	const auto edit = host.create_edit(styles, "prefix teh", [&last](const std::string& text) { last = text; });
	host.place(edit, {0, 0, 220, 30}, true);

	const core::pointi on_word{4 + 8 * 8, 15};
	const core::pointi elsewhere{4 + 2 * 8, 15};

	const auto over = ui::probe_edit_context_commands(edit, on_word);
	assert_equal_strict("the|ten|-|Add 'teh'|-|Cut|Copy|Paste|Delete|-|Select All", command_texts(over),
	                    "suggestions, then adding the word, then editing");

	const auto plain = ui::probe_edit_context_commands(edit, elsewhere);
	assert_equal_strict("Cut|Copy|Paste|Delete|-|Select All", command_texts(plain),
	                    "a correctly spelled word offers editing alone");
	assert_equal(false, plain.front()->enable, "and Cut needs a selection");

	over.front()->invoke();
	assert_equal_strict("prefix the", edit->text(), "a suggestion replaces the whole word");
	assert_equal_strict("prefix the", last, "and is reported as a change");
	assert_equal_strict("Cut|Copy|Paste|Delete|-|Undo|Select All",
	                    command_texts(ui::probe_edit_context_commands(edit, elsewhere)),
	                    "with something to undo, Undo follows Cut, Copy and Paste, which stay first");

	edit->text("teh");
	const auto add = ui::probe_edit_context_commands(edit, {4 + 8, 15});
	const auto add_word = std::ranges::find_if(add,
	                                           [](const ui::command_ptr& c) { return c && c->text == "Add 'teh'"; });
	assert_equal(true, add_word != add.end(), "a word can be added to the dictionary");
	(*add_word)->invoke();
	assert_equal(1_z, dictionary.added.size(), "and the dictionary is given it");
	host.input->tick();
	assert_equal(true, ui::probe_edit_context_commands(edit, {4 + 8, 15}).front()->text == "Cut",
	             "after which it is no longer underlined");

	assert_equal(true, host.input->context_menu(on_word), "a right press shows the menu");
	assert_equal(1_z, host.menus.size(), "through the window");
	assert_equal(true, host.menu_bounds.front().top_left() == on_word + test_host::screen_origin,
	             "at the press, in screen pixels");
}

// A suggestion, and the word offered to the dictionary, are shown as they are spelled under either rule the
// application's labels are read by: an ampersand in them marks nothing, and the suggestion chosen is the word itself.
static void should_show_a_suggestion_s_ampersand_as_it_is()
{
	class ampersand_dictionary final : public ui::spelling_dictionary
	{
	public:
		void queue_load() override {}
		bool is_word_valid(const std::string_view word) const override { return word != "rnb"; }
		std::vector<std::string> suggest(const std::string_view) const override { return {"R&B"}; }

		void add_word(const std::string_view, std::function<void()> done) override
		{
			if (done) done();
		}
	};

	const auto saved = ui::current_mnemonic_rule();
	const core::scope_exit restore([saved] { ui::set_mnemonic_rule(saved); });
	test_host host;
	ampersand_dictionary dictionary;
	ui::edit_styles styles;
	styles.spelling = &dictionary;
	const auto edit = host.create_edit(styles, "rnb", {});
	host.place(edit, {0, 0, 220, 30}, true);

	for (const auto rule : {ui::mnemonic_rule::anywhere, ui::mnemonic_rule::word_start})
	{
		ui::set_mnemonic_rule(rule);
		const auto rows = ui::probe_edit_context_commands(edit, {4 + 8, 15});
		assert_equal(true, !rows.empty() && rows.front(), "the suggestion is offered");
		if (rows.empty() || !rows.front()) return;
		assert_equal_strict("R&B", ui::parse_mnemonic(rows.front()->text).text, "shown as it is spelled");
		assert_equal(0, static_cast<int>(ui::parse_mnemonic(rows.front()->text).key), "marking nothing");
	}

	ui::probe_edit_context_commands(edit, {4 + 8, 15}).front()->invoke();
	assert_equal_strict("R&B", edit->text(), "and the word chosen is the suggestion itself");
}

static void should_shape_edit_text_once_per_change()
{
	test_host host;
	const auto edit = host.create_edit({}, {}, {});
	host.place(edit, {0, 0, 120, 28}, true);
	auto& mc = host.fixed;

	auto text = std::string(2048, 'a');
	edit->text(text);
	const auto after_first = mc.layout_updates;
	assert_equal(true, after_first >= 1, "the text is shaped");
	assert_equal(0, mc.prefix_measures, "prefix measuring is not used when shaping succeeds");

	host.click({119, 14});
	host.type("b");
	assert_equal(after_first + 1, mc.layout_updates, "one change is shaped once");
	assert_equal(2049_z, edit->text().size(), "the caret reached the end of long text");

	host.place(edit, {0, 0, 120, 28}, false);
	host.place(edit, {0, 0, 120, 28}, true);
	host.input->blink();
	const auto settled = mc.layout_updates;
	edit->text(edit->text());
	assert_equal(settled, mc.layout_updates, "an unchanged text is not shaped again");
}

// The list of suggestions shows eight rows at a time and scrolls to show the row the keys choose, and with the
// wheel and its scrollbar, so every suggestion it holds can be reached and chosen.
static void should_scroll_a_list_of_suggestions_to_what_the_keys_choose()
{
	test_host host;
	ui::edit_styles styles;
	for (auto i = 0; i < 20; ++i) styles.auto_complete_list.push_back(std::format("item {:02}", i));
	const auto edit = host.create_edit(styles, {}, {});
	host.place(edit, {0, 0, 200, 28}, true);
	edit->focus();

	// A row is a line and 6 pixels, inside a border of one.
	const auto row_y = [](const int shown)
	{
		return 1 + shown * 26 + 13;
	};
	const auto open = [&host, &edit]
	{
		edit->text({});
		host.type("i");
		return host.popups.empty() ? nullptr : host.popups.front()->content();
	};

	auto list = open();
	assert_equal(true, list != nullptr && host.popups.front()->visible, "typing drops the list down");
	assert_equal(8 * 26 + 2, host.popups.front()->bounds.height(), "with room for eight of its twenty rows");

	for (auto i = 0; i < 12; ++i) host.key(platform::key::down);
	list->send_event(ui::pointer_down_event{{.loc = {20, row_y(7)}}});
	assert_equal_strict("item 11", edit->text(), "Down scrolls the twelfth row into the last place shown");

	(void)open();
	host.key(platform::key::page_down);
	host.key(platform::key::page_down);
	host.key(platform::key::enter);
	assert_equal_strict("item 15", edit->text(), "Page Down moves a page of rows at a time");

	list = open();
	const auto handled = list->send_event(ui::wheel_event{{.loc = {20, row_y(0)}, .delta = -120}});
	list->send_event(ui::pointer_down_event{{.loc = {20, row_y(0)}}});
	assert_equal(true, handled, "the list takes the wheel");
	assert_equal_strict("item 03", edit->text(), "and scrolls three rows a detent");

	// The scrollbar runs down the right inside the border, its thumb a page long at the top.
	list = open();
	list->send_event(ui::pointer_down_event{{.loc = {195, row_y(7)}}});
	list->send_event(ui::pointer_down_event{{.loc = {20, row_y(0)}}});
	assert_equal_strict("item 08", edit->text(), "a press on the scrollbar below its thumb shows the next page");

	// A drag of the thumb whose pointer is taken before the release ends there, and the rows follow the pointer.
	list = open();
	list->send_event(ui::pointer_down_event{{.loc = {195, row_y(0)}}});
	list->send_event(ui::pointer_move_event{{.loc = {20, row_y(2)}, .captured = false}});
	host.key(platform::key::enter);
	assert_equal_strict("item 02", edit->text(), "a move no longer tracked ends the thumb's drag");
}

// A typed path's folders are listed on a worker, once for each folder whatever is typed in it. Neither typing nor
// letting go of the edit waits for a slow drive to answer: had either waited, the drive would have answered late.
static void should_list_a_typed_path_s_folders_on_a_worker()
{
	struct slow_drive
	{
		std::mutex lock;
		std::condition_variable answered;
		bool answer = false;
		bool late = false;
		std::vector<std::string> asked;
	};

	const auto drive = std::make_shared<slow_drive>();
	ui::test_folder_lister([drive](const std::string& folder)
	{
		std::unique_lock lock(drive->lock);
		drive->asked.push_back(folder);
		if (!drive->answered.wait_for(lock, 5s, [&drive] { return drive->answer; })) drive->late = true;
		return std::vector<std::string>{"Albatross", "Alpha", "Beta"};
	});
	const core::scope_exit restore([] { ui::test_folder_lister({}); });

	const auto asked = [&drive]
	{
		std::lock_guard lock(drive->lock);
		return drive->asked.size();
	};
	const auto wait_until_asked = [&asked](const size_t count)
	{
		for (auto i = 0; i < 500 && asked() < count; ++i) std::this_thread::sleep_for(10ms);
		return asked();
	};
	const auto answer = [&drive](const bool now)
	{
		{
			std::lock_guard lock(drive->lock);
			drive->answer = now;
		}
		drive->answered.notify_all();
	};

	test_host host;
	ui::edit_styles styles;
	styles.file_system_auto_complete = true;
	const auto edit = host.create_edit(styles, {}, {});
	host.place(edit, {0, 0, 300, 28}, true);
	edit->focus();

	host.type("C:\\Photos\\");
	assert_equal(1_z, wait_until_asked(1), "the folder a path names is listed on a worker");
	host.type("A");
	host.type("l");
	assert_equal(1_z, asked(), "and the names typed in it wait for that listing rather than list it again");
	assert_equal(true, host.popups.empty(), "nothing is offered until it answers");

	answer(true);
	platform::pump_ui_tasks(std::chrono::milliseconds(5000));
	assert_equal(true, !host.popups.empty() && host.popups.front()->visible, "its answer is offered as it arrives");
	host.key(platform::key::down);
	host.key(platform::key::down);
	host.key(platform::key::enter);
	assert_equal_strict("C:\\Photos\\Alpha", edit->text(),
	                    "offering the folders whose names start with what was typed after the separator");

	answer(false);
	auto other = host.create_edit(styles, {}, {});
	host.place(other, {0, 40, 300, 68}, true);
	other->focus();
	host.type("D:\\");
	assert_equal(2_z, wait_until_asked(2), "another folder is listed");
	host.events->roots.pop_back();
	host.input->layout();
	answer(true);
	platform::pump_ui_tasks(std::chrono::milliseconds(5000));

	std::lock_guard lock(drive->lock);
	assert_equal(false, drive->late, "and the drive answered every listing in time");
}

// While its list is open, an edit takes the keys that work the list before the window offers them to its
// application: Up and Down, Escape, and Return once a row is chosen. Down drops whole a list the edit has.
static void should_take_the_keys_of_an_open_list_first()
{
	test_host host;
	ui::edit_styles styles;
	styles.auto_complete_list = {"apple", "apricot"};
	const auto edit = host.create_edit(styles, {}, {});
	host.place(edit, {0, 0, 200, 28}, true);
	edit->focus();
	const auto claims = [&host](const platform::key key, const platform::key_state keys = {})
	{
		return host.input->claims_key(key, keys);
	};

	assert_equal(false, claims(platform::key::enter), "with no list open, Return is the window's");
	assert_equal(false, claims(platform::key::escape), "as is Escape");
	assert_equal(true, claims(platform::key::down), "while Down drops the list the edit has");

	host.type("ap");
	assert_equal(true, claims(platform::key::down) && claims(platform::key::up), "an open list takes Up and Down");
	assert_equal(true, claims(platform::key::escape), "and Escape, which closes it");
	assert_equal(false, claims(platform::key::enter), "but not Return before a row is chosen");
	assert_equal(false, claims(platform::key::tab), "nor Tab");
	host.key(platform::key::down);
	assert_equal(true, claims(platform::key::enter), "Return chooses the row the keys reached");
	assert_equal(false, claims(platform::key::down, control_key()), "and a key held with Ctrl is the window's");

	host.key(platform::key::escape);
	assert_equal(false, claims(platform::key::escape), "a closed list takes nothing");
	edit->text("zebra");
	assert_equal(false, claims(platform::key::down), "nor Down where the list has nothing to show");
}

// An edit completing the word before its caret offers what its owner answers for that word, in a list under the line
// the caret is on, and the completion chosen replaces that word alone, keeping the text before it and after the caret.
// Return is the owner's until a row is chosen, and the caret moved elsewhere closes the list.
static void should_complete_the_word_before_the_caret()
{
	test_host host;
	ui::edit_styles styles;
	styles.multi_line = true;
	size_t asked_at = 0;
	styles.complete_word = [&asked_at](const std::string_view text, const size_t caret)
	{
		asked_at = caret;
		const auto space = caret == 0 ? std::string_view::npos : text.rfind(' ', caret - 1);
		ui::word_completions result;
		result.start = space == std::string_view::npos ? 0 : space + 1;
		const auto word = text.substr(result.start, caret - result.start);

		for (const std::string_view offer : {"beach", "beachball", "boat"})
			if (!word.empty() && offer.starts_with(word) && offer != word) result.offers.emplace_back(offer);

		return result;
	};
	const auto edit = host.create_edit(styles, {}, {});
	// Four lines of 20 inside 4 pixels of padding, the client's origin at 1000, 500 on the screen.
	host.place(edit, {0, 0, 200, 88}, true);
	edit->focus();
	const auto claims = [&host](const platform::key key)
	{
		return host.input->claims_key(key, {});
	};
	const auto shown = [&host]
	{
		return !host.popups.empty() && host.popups.front()->visible;
	};

	host.type("sea b");
	assert_equal(5_z, asked_at, "the owner is asked with the caret after what was typed");
	assert_equal(true, shown(), "a word that begins some of the owner's words is offered them");
	assert_equal(524, host.popups.front()->bounds.top, "under the caret's line rather than the whole edit");
	assert_equal(false, claims(platform::key::enter), "Return is the owner's until a row is chosen");
	host.key(platform::key::down);
	host.key(platform::key::down);
	host.key(platform::key::enter);
	assert_equal_strict("sea beachball", edit->text(), "the one chosen replaces the word alone");
	assert_equal(false, shown(), "and the list goes");

	edit->text("x tail");
	edit->select(1, 1);
	host.type(" bo");
	assert_equal(true, shown(), "a word typed before others is completed too");
	host.key(platform::key::down);
	host.key(platform::key::enter);
	assert_equal_strict("x boat tail", edit->text(), "keeping what follows the caret");

	host.type(" b");
	assert_equal(true, shown(), "the list drops again for the next word");
	host.key(platform::key::left);
	assert_equal(false, shown(), "and the caret moved elsewhere closes it");
}

// A multi-line edit taller than it shows scrolls with the wheel, three lines a detent, as far as its text goes, when
// the wheel is left to what holds the edit; and by the scrollbar it then shows, paged by a press beside the thumb and
// dragged by the thumb. None of it moves the caret.
static void should_scroll_a_multi_line_edit_with_the_wheel_and_its_scrollbar()
{
	test_host host;
	ui::edit_styles styles;
	styles.multi_line = true;
	const auto edit = host.create_edit(styles, "1\n2\n3\n4\n5\n6\n7\n8\n9\n10", {});
	// Four of the ten lines of 20, inside 4 pixels of padding.
	host.place(edit, {0, 0, 200, 88}, true);
	edit->select(2, 2);
	const auto top = [&edit]
	{
		return ui::probe_edit_range_bounds(edit, 0, 1).top;
	};

	assert_equal(4, top(), "the text shows from its first line");
	assert_equal(true, host.input->wheel({.loc = {50, 40}, .delta = -120}), "the wheel scrolls the text");
	assert_equal(4 - 60, top(), "three lines a detent");
	host.input->wheel({.loc = {50, 40}, .delta = -120});
	assert_equal(4 - 120, top(), "as far as its last line");
	assert_equal(false, host.input->wheel({.loc = {50, 40}, .delta = -120}),
	             "past which the wheel is left to what holds the edit");
	assert_equal(true, host.input->wheel({.loc = {50, 40}, .delta = 60}), "and back, part of a detent at a time");
	assert_equal(4 - 90, top(), "by part of three lines");

	// The thumb runs down the right inside the padding: 80 pixels of track for 200 of text, 80 of them shown.
	host.click({192, 6});
	assert_equal(4 - 30, top(), "a press above the thumb pages up a view less a line");
	host.input->pointer_down({.loc = {192, 30}});
	host.input->pointer_move({.loc = {192, 54}});
	host.input->pointer_up({.loc = {192, 54}});
	assert_equal(4 - 90, top(), "and the thumb drags the text with it");

	host.type("X");
	assert_equal_strict("1\nX2\n3\n4\n5\n6\n7\n8\n9\n10", edit->text(), "none of which moved the caret");
	assert_equal(4 - 20, top(), "which typing brings back into view");
}

// Text given to a multi-line edit without the focus reads from its first line. Its caret, at the end, comes into
// view with the focus from the keyboard; a press that gives it the focus puts the caret where it lands in the text
// as shown.
static void should_show_the_text_a_multi_line_edit_is_given_from_its_first_line()
{
	test_host host;
	ui::edit_styles styles;
	styles.multi_line = true;
	const auto edit = host.create_edit(styles, {}, {});
	host.place(edit, {0, 0, 200, 88}, true);
	const auto top_of = [&edit](const size_t offset)
	{
		return ui::probe_edit_range_bounds(edit, offset, offset + 1).top;
	};

	edit->text("1\n2\n3\n4\n5\n6\n7\n8\n9\n10");
	assert_equal(4, top_of(0), "text given to an edit without the focus shows from its start");

	host.click({4 + 4, 4 + 20 + 10});
	host.type("X");
	assert_equal_strict("1\nX2\n3\n4\n5\n6\n7\n8\n9\n10", edit->text(),
	                    "a press that gives it the focus puts the caret where it lands");

	edit->text("a\nb\nc\nd\ne\nf\ng");
	assert_equal(4 + 3 * 20, top_of(12), "text given while it has the focus shows its caret, at the end");

	const auto other = host.create_edit({}, "other", {});
	host.place(other, {0, 100, 200, 128}, true);
	other->focus();
	edit->text("1\n2\n3\n4\n5\n6\n7\n8\n9\n10");
	assert_equal(4, top_of(0), "given again once the focus has gone, it reads from the start");
	host.key(platform::key::tab, shift_key());
	assert_equal(4 + 3 * 20, top_of(18), "and Tab back to it brings the caret into view");
}

// A press whose pointer is taken before the button is let go - by a message box, another window, the system - ends
// with no release: a slider settles where it was dragged, a button presses nothing and an edit selects no further.
// The window lets go of the pointer even for a control its owner let go of mid-press.
static void should_end_a_press_whose_pointer_is_taken()
{
	test_host host;
	std::vector<std::pair<int, bool>> reports;
	auto pressed = 0;
	const auto slider = host.create_slider(0, 100, [&reports](const int pos, const bool tracking)
	{ reports.emplace_back(pos, tracking); });
	const auto button = host.create_button(icon_index{}, "Go", {}, [&pressed] { ++pressed; }, false);
	const auto edit = host.create_edit({}, "hello world", {});
	host.place(slider, {0, 0, 200, 30}, true);
	host.place(button, {0, 40, 100, 70}, true);
	host.place(edit, {0, 80, 300, 108}, true);

	host.input->pointer_down({.loc = {100, 15}});
	assert_equal(true, host.captured && !reports.empty() && reports.back().second,
	             "a press on a slider drags it, holding the pointer");
	host.input->cancel_capture();
	assert_equal(false, host.captured, "taken, the pointer is let go of");
	assert_equal(false, reports.back().second, "and the slider settles where it was, as a release settles it");
	const auto settled = reports.size();
	host.input->pointer_move({.loc = {180, 15}});
	host.input->pointer_up({.loc = {180, 15}});
	assert_equal(settled, reports.size(), "after which the pointer moving and let go of drags it no further");

	host.input->pointer_down({.loc = {50, 55}});
	host.input->cancel_capture();
	host.input->pointer_up({.loc = {50, 55}});
	assert_equal(0, pressed, "a button whose press was taken presses nothing");

	host.input->pointer_down({.loc = {4, 94}});
	host.input->cancel_capture();
	host.input->pointer_move({.loc = {4 + 5 * 8, 94}});
	host.type("X");
	assert_equal_strict("Xhello world", edit->text(), "and an edit selects no further than the press");

	auto gone = host.create_button(icon_index{}, "Gone", {}, {}, false);
	host.place(gone, {0, 120, 100, 150}, true);
	host.input->pointer_down({.loc = {50, 135}});
	assert_equal(true, host.captured, "a press holds the pointer");
	host.events->roots.pop_back();
	host.input->pointer_up({.loc = {50, 135}});
	assert_equal(false, host.captured, "and its release lets go of it though the control has gone");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The set
///////////////////////////////////////////////////////////////////////////////////////////////////

static void should_move_focus_with_tab_in_creation_order()
{
	test_host host;
	const auto first = host.create_edit({}, "one", {});
	const auto disabled = host.create_button(icon_index{}, "Off", {}, {}, false);
	const auto second = host.create_edit({}, "two", {});
	const auto hidden = host.create_button(icon_index{}, "Hidden", {}, {}, false);
	const auto check = host.create_check_button(false, "Check", false, {}, ui::radio_group_default);

	host.place(first, {0, 0, 100, 20}, true);
	host.place(disabled, {0, 20, 100, 40}, true);
	host.place(second, {0, 40, 100, 60}, true);
	host.place(hidden, {0, 60, 100, 80}, false);
	host.place(check, {0, 80, 100, 100}, true);
	disabled->enable(false);

	assert_equal(true, host.input->focus_first(), "the first edit takes the focus");
	assert_equal(true, first->has_focus(), "the first in creation order");

	host.key(platform::key::tab);
	assert_equal(true, second->has_focus(), "Tab passes over a disabled control");
	host.type("x");
	assert_equal_strict("x", second->text(), "and an edit Tab reaches has all its text selected");

	host.key(platform::key::tab);
	assert_equal(true, check->has_focus(), "Tab passes over a hidden control");
	host.key(platform::key::tab);
	assert_equal(true, first->has_focus(), "and wraps to the start");
	host.key(platform::key::tab, shift_key());
	assert_equal(true, check->has_focus(), "Shift+Tab goes back");

	const auto& focus = host.events->focus;
	assert_equal(true, !focus.empty() && focus.back().first && focus.back().second == static_cast<ui::control*>(check),
	             "the owner is told which control has the focus");
}

// A window that loses the keyboard to another application has its control back on return, as a
// dialog box's did; one that loses it to another of the application's windows does not, as a native
// control lost the focus then.
static void should_give_the_focus_back_only_after_the_application_had_it()
{
	test_host host;
	const auto edit = host.create_edit({}, "search", {});
	host.place(edit, {0, 0, 100, 20}, true);
	edit->focus();
	auto& focus = host.events->focus;
	const auto told = [&focus](const bool has, const ui::control* const c)
	{
		return !focus.empty() && focus.back().first == has && focus.back().second == c;
	};

	host.lose_keyboard_focus();
	assert_equal(true, told(false, edit), "losing the keyboard takes it from the control");
	host.take_keyboard_focus();
	assert_equal(true, told(true, edit), "and having it back gives it back");
	assert_equal(true, edit->has_focus(), "so typing goes on where it was");

	host.lose_keyboard_focus();
	const auto heard = focus.size();
	host.input->clear_focus();
	assert_equal(heard, focus.size(), "a control that already lost the keyboard is not told again");
	host.take_keyboard_focus();
	assert_equal(heard, focus.size(), "and the window takes the keyboard back for itself");
	assert_equal(true, host.input->focused() == nullptr, "with no control focused");
	assert_equal(false, host.input->is_typing(), "so keys are the window's");
}

// A region of a window that scrolls moves the controls drawn in it: what is hit, and the caret an input
// method follows, are where they are drawn.
static void should_move_the_controls_with_a_scrolled_window()
{
	test_host host;
	auto pressed = 0;
	const auto edit = host.create_edit({}, "text", {});
	const auto button = host.create_button(icon_index{}, "Go", {}, [&pressed] { ++pressed; }, false);
	host.place(edit, {0, 0, 100, 20}, true);
	host.place(button, {0, 40, 100, 60}, true);
	edit->focus();
	const auto caret = host.caret;

	host.scroll(0, -30);
	assert_equal(true, host.caret == caret.offset(0, -30), "the input method follows the caret");
	assert_equal(true, button->window_bounds() == core::recti(0, 10, 100, 30).offset(test_host::screen_origin),
	             "the button is on screen where it is drawn");

	host.click({50, 50});
	assert_equal(0, pressed, "where the button was is empty");
	host.click({50, 20});
	assert_equal(1, pressed, "and it is pressed where it is drawn");
}

static void should_press_the_default_button_and_close_on_escape_in_a_dialog()
{
	test_host host;
	auto pressed = 0;
	auto other = 0;
	const auto edit = host.create_edit({}, "name", {});
	const auto ok = host.create_button(icon_index{}, "OK", {}, [&pressed] { ++pressed; }, true);
	const auto cancel = host.create_button(icon_index{}, "Cancel", {}, [&other] { ++other; }, false);
	host.place(edit, {0, 0, 100, 20}, true);
	host.place(ok, {0, 30, 100, 50}, true);
	host.place(cancel, {0, 60, 100, 80}, true);
	edit->focus();

	assert_equal(false, host.key(platform::key::enter), "outside a dialog Return presses nothing");
	assert_equal(false, host.key(platform::key::escape), "and Escape closes nothing");

	host.dialog = true;
	assert_equal(true, host.key(platform::key::enter), "in a dialog Return presses the default button");
	assert_equal(1, pressed, "once");

	cancel->focus();
	host.key(platform::key::enter);
	assert_equal(1, other, "Return presses the button that has the focus");
	host.key(platform::key::space);
	assert_equal(2, other, "and so does Space");

	assert_equal(true, host.key(platform::key::escape), "Escape is taken");
	assert_equal(true, host.closed && host.cancelled, "and cancels the dialog");
}

// Dialog buttons are labelled as native ones were: '&' marks the key that presses them and is not
// drawn, and the dialog manager's keyboard reaches them by it.
static void should_press_a_dialog_button_with_the_key_its_label_marks()
{
	assert_equal_strict("OK", ui::parse_mnemonic("&OK").text, "the marker is not shown");
	assert_equal(static_cast<int>('O'), static_cast<int>(ui::parse_mnemonic("&OK").key), "it marks the key");
	assert_equal_strict("R&B", ui::parse_mnemonic("R&&B").text, "a doubled marker is an ampersand");
	assert_equal(0, static_cast<int>(ui::parse_mnemonic("R&&B").key), "and marks nothing");
	assert_equal_strict("R&B", ui::parse_mnemonic("R&B", ui::mnemonic_rule::word_start).text,
	                    "by the word rule an ampersand inside a word is text");
	assert_equal_strict("Fitness & Workout", ui::parse_mnemonic("Fitness & Workout").text,
	                    "and so is one between words");
	const auto cjk = ui::parse_mnemonic("\xe5\x88\x86\xe6\x9e\x90(&A)");
	assert_equal_strict("\xe5\x88\x86\xe6\x9e\x90(A)", cjk.text, "a translation's bracketed marker is one");
	assert_equal(static_cast<int>('A'), static_cast<int>(cjk.key), "with the letter it brackets");
	assert_equal(static_cast<int>('C'), static_cast<int>(ui::parse_mnemonic("x (&c)").key),
	             "a marked letter is its key in either case");
	assert_equal(0,
	             static_cast<int>(ui::parse_mnemonic("&\xd0\x9e"
	                                                 "K")
	                                  .key),
	             "a character no key code names marks nothing");
	assert_equal_strict("\xd0\x9e"
	                    "K",
	                    ui::parse_mnemonic("&\xd0\x9e"
	                                       "K")
	                        .text,
	                    "but is still shown whole");
	assert_equal(0_z, ui::parse_mnemonic("&OK").offset, "the underline goes under the marked letter");
	assert_equal(3_z, ui::parse_mnemonic("As &JPEG").offset, "wherever it is in the label");
	assert_equal(7_z, cjk.offset, "counted in the shown text's bytes");
	assert_equal(true, ui::parse_mnemonic("R&&B").offset == std::string::npos, "and nothing is underlined unmarked");

	test_host host;
	host.dialog = true;
	auto pressed = 0;
	auto checked = false;
	const auto edit = host.create_edit({}, {}, {});
	const auto check = host.create_check_button(false, "&Remember", false, [&checked](const bool v) { checked = v; },
	                                            ui::radio_group_default);
	const auto ok = host.create_button(icon_index{}, "&OK", {}, [&pressed] { ++pressed; }, true);
	host.place(edit, {0, 0, 100, 20}, true);
	host.place(check, {0, 30, 100, 50}, true);
	host.place(ok, {0, 60, 100, 80}, true);
	assert_equal_strict("&OK", ok->text(), "the label keeps its marker");

	edit->focus();
	host.key(platform::key::o);
	assert_equal(0, pressed, "a letter typed into an edit is the edit's");
	platform::key_state alt;
	alt.alt = true;
	assert_equal(true, host.key(platform::key::o, alt), "Alt and the marked letter are taken");
	assert_equal(1, pressed, "and press the button");

	check->focus();
	host.key(platform::key::r);
	assert_equal(true, checked, "with no typing to take it, the letter alone toggles a check box");
	assert_equal(true, check->has_focus(), "which takes the focus");
	host.key(platform::key::o);
	assert_equal(2, pressed, "and presses a button");
	assert_equal(false, host.key(platform::key::z), "a letter nothing is marked with is left alone");
}

// An application that writes its labels as Windows does - the rule they are read by unless it sets another - marks a
// letter inside a word - "E&xit", "Cu&t" - and doubles the ampersands of a name or an address it shows; an ampersand
// before a space is shown, as nobody marks a space. The rule is the application's, and a label read by the other rule
// is read as that one reads it.
static void should_mark_a_letter_inside_a_word_by_windows_rule()
{
	const auto saved = ui::current_mnemonic_rule();
	const core::scope_exit restore([saved] { ui::set_mnemonic_rule(saved); });
	assert_equal(true, saved == ui::mnemonic_rule::anywhere, "an application reads labels by Windows' rule at first");
	ui::set_mnemonic_rule(ui::mnemonic_rule::anywhere);

	const auto exit = ui::parse_mnemonic("E&xit");
	assert_equal_strict("Exit", exit.text, "the marker inside a word is not shown");
	assert_equal(static_cast<int>('X'), static_cast<int>(exit.key), "and marks the letter after it");
	assert_equal(1_z, exit.offset, "which is underlined");
	assert_equal(static_cast<int>('L'), static_cast<int>(ui::parse_mnemonic("Save A&ll").key), "after a word too");
	assert_equal_strict("R&B", ui::parse_mnemonic("R&&B").text, "a doubled marker is an ampersand");
	assert_equal_strict("Fitness & Workout", ui::parse_mnemonic("Fitness & Workout").text,
	                    "and so is one before a space");
	assert_equal(0, static_cast<int>(ui::parse_mnemonic("Fitness & Workout").key), "which marks nothing");
	assert_equal_strict("Rock &", ui::parse_mnemonic("Rock &").text, "nor does one at the end");
	assert_equal_strict("RB", ui::parse_mnemonic("R&B").text, "a name shown as it is has its ampersands doubled");
	assert_equal_strict("R&B", ui::parse_mnemonic(ui::escape_mnemonic("R&B")).text, "as escape_mnemonic doubles them");
	assert_equal(0, static_cast<int>(ui::parse_mnemonic(ui::escape_mnemonic("a=1&b=2")).key), "leaving nothing marked");
	const auto cyrillic = ui::parse_mnemonic("\xd0\x9e&\xd1\x82\xd0\xba");
	assert_equal_strict("\xd0\x9e\xd1\x82\xd0\xba", cyrillic.text, "a letter no key code names is shown whole");
	assert_equal(2_z, cyrillic.offset, "and underlined, though it is no key");

	assert_equal_strict("R&B", ui::parse_mnemonic("R&B", ui::mnemonic_rule::word_start).text,
	                    "read by the word rule, an ampersand inside a word is text");
	ui::set_mnemonic_rule(ui::mnemonic_rule::word_start);
	assert_equal(static_cast<int>('X'), static_cast<int>(ui::parse_mnemonic("E&xit", ui::mnemonic_rule::anywhere).key),
	             "and read by Windows' rule, it marks the letter after it");
}

// Each group of radio buttons keeps one checked, and every member hears its state, as the native
// auto-radio buttons did. Another group is left alone.
// A push button laid out shorter than its name and padding keeps the name centred on it, so what does not fit is cut
// evenly rather than the line pushed down and lost below the button.
static void should_centre_a_short_push_button_s_name()
{
	test_host host;
	const auto button = host.create_button(icon_index{}, "Go", {}, {}, false);
	host.place(button, {0, 0, 100, 10}, true);
	ui::test::fake_draw_context draw({0, 0, 200, 100});
	host.paint(draw);
	const auto found = std::ranges::find_if(draw.texts, [](const auto& t) { return t.text == "Go"; });
	assert_equal(true, found != draw.texts.end(), "the name is drawn");
	if (found != draw.texts.end())
		assert_equal(5, found->clip.center().y, "centred on the button, not pushed below its padding");
}

static void should_check_one_radio_button_in_its_group()
{
	test_host host;
	std::vector<std::pair<char, bool>> heard;
	const auto make = [&](const char name, const bool checked, const int group)
	{
		return host.create_check_button(checked, std::string(1, name), true,
		                                [&heard, name](const bool v) { heard.emplace_back(name, v); }, group);
	};

	constexpr auto scope_group = 1;
	constexpr auto format_group = 2;
	const auto a = make('a', true, scope_group);
	const auto b = make('b', false, scope_group);
	const auto c = make('c', true, format_group);
	host.place(a, {0, 0, 100, 20}, true);
	host.place(b, {0, 20, 100, 40}, true);
	host.place(c, {0, 40, 100, 60}, true);

	host.click({50, 30});
	assert_equal(2_z, heard.size(), "both members of the group hear");
	assert_equal(true, heard[0] == std::pair{'a', false} && heard[1] == std::pair{'b', true},
	             "the old one off, the new on");

	heard.clear();
	host.key(platform::key::up);
	assert_equal(true, a->has_focus(), "an arrow moves along the group");
	assert_equal(true, heard.size() == 2 && heard[0] == std::pair{'a', true}, "and checks the button it lands on");

	heard.clear();
	host.click({50, 50});
	assert_equal(1_z, heard.size(), "the other group is not told");
}

static void should_report_slider_changes_while_dragging_and_once_released()
{
	test_host host;
	host.fixed.padding2 = 8;
	std::vector<std::pair<int, bool>> changes;
	const auto slider = host.create_slider(0, 100, [&changes](const int v, const bool tracking)
	{ changes.emplace_back(v, tracking); });
	host.place(slider, {0, 0, 100, 20}, true);
	slider->value(100);
	assert_equal(true, changes.empty(), "setting the position reports nothing");

	// The thumb is 12 across, so the track runs from 6 to 94.
	host.input->pointer_down({.loc = {94, 10}});
	assert_equal(true, changes.empty(), "pressing the maximum thumb where it is drawn keeps the maximum");
	host.input->pointer_move({.loc = {50, 10}});
	assert_equal(50, slider->value(), "the track's midpoint is the range's");
	assert_equal(true, changes.back() == std::pair{50, true}, "reported while dragging");
	host.input->pointer_move({.loc = {6, 10}});
	host.input->pointer_up({.loc = {6, 10}});
	assert_equal(0, slider->value(), "the track's start is the minimum");
	assert_equal(true, changes.back() == std::pair{0, false}, "and the release settles it");

	// The thumb is where it is drawn wherever the slider is placed, and at any scale.
	host.place(slider, {20, 0, 120, 20}, true);
	slider->value(100);
	changes.clear();
	host.input->pointer_down({.loc = {114, 10}});
	assert_equal(100, slider->value(), "an offset slider keeps its maximum under its drawn thumb");
	assert_equal(true, changes.empty(), "and reports nothing");
	host.input->pointer_up({.loc = {114, 10}});

	host.fixed.scale_factor = 2.0;
	host.input->scale_changed();
	host.place(slider, {0, 0, 200, 40}, true);
	slider->value(0);
	host.input->pointer_down({.loc = {188, 20}});
	assert_equal(100, slider->value(), "at twice the scale the track ends where the larger thumb is drawn");
	host.input->pointer_up({.loc = {188, 20}});

	host.fixed.scale_factor = 1.0;
	host.input->scale_changed();
	host.place(slider, {0, 0, 100, 20}, true);
	slider->value(0);

	slider->focus();
	changes.clear();
	host.key(platform::key::right);
	assert_equal(1, slider->value(), "Right steps up");
	host.key(platform::key::end);
	assert_equal(100, slider->value(), "End goes to the maximum");
	assert_equal(true, std::ranges::all_of(changes, [](const auto& c) { return !c.second; }),
	             "keys report settled values");

	// Dense ranges put several values on one pixel; dragging to either end must still reach it.
	for (const auto& [track_width, max_value] : {std::pair{40, 100}, std::pair{25, 100}, std::pair{100, 1000}})
	{
		const core::recti dense_track{10, 0, 10 + track_width, 4};
		assert_equal(max_value, ui::slider_track_x_to_value(dense_track, dense_track.right, 0, max_value, 0),
		             "dragging from the minimum to the right end reaches the maximum");
		assert_equal(0, ui::slider_track_x_to_value(dense_track, dense_track.left, 0, max_value, max_value),
		             "dragging from the maximum to the left end reaches the minimum");

		const auto mid_x = dense_track.left + track_width / 2;
		const auto proportional = core::round(static_cast<double>(track_width / 2) * max_value / track_width);
		const auto mid_value = ui::slider_track_x_to_value(dense_track, mid_x, 0, max_value, 0);
		assert_equal(ui::slider_value_to_track_x(dense_track, mid_value, 0, max_value), mid_x,
		             "a mid-track drag lands on a value painted under the pointer");
		assert_equal(proportional, mid_value, "a mid-track drag stays proportional");
	}

	const core::recti track_bounds{6, 8, 94, 12};
	for (auto expected = 0; expected <= 100; ++expected)
	{
		const auto thumb_x = ui::slider_value_to_track_x(track_bounds, expected, 0, 100);
		assert_equal(expected, ui::slider_track_x_to_value(track_bounds, thumb_x, 0, 100, expected),
		             "pressing each painted thumb centre preserves its value");
	}
}

static void should_invoke_a_toolbar_command_on_a_release_over_its_button()
{
	test_host host;
	auto invoked = 0;
	const auto run = std::make_shared<ui::command>();
	run->icon = static_cast<icon_index>(0xE000);
	run->invoke = [&invoked]
	{
		++invoked;
	};

	const auto more = std::make_shared<ui::command>();
	more->icon = static_cast<icon_index>(0xE001);
	more->menu = []
	{
		return std::vector<ui::command_ptr>{
			std::make_shared<ui::command>(ui::command{.text = "Item", .invoke = [] {}})};
	};

	ui::toolbar_styles styles;
	styles.button_extent = {30, 40};
	const auto toolbar = host.create_toolbar(styles, {run, nullptr, more});
	const auto extent = toolbar->measure_toolbar(host.fixed, 1000);
	assert_equal(true, extent == core::sizei(30 + 8 + 30, 40), "fixed buttons, and a separator between");
	host.place(toolbar, {10, 10, 10 + extent.cx, 10 + extent.cy}, true);

	host.input->pointer_move({.loc = {20, 20}});
	assert_equal(true, !host.events->hovered.empty() && host.events->hovered.back() == run,
	             "the owner hears which command is under the pointer");

	host.input->pointer_down({.loc = {20, 20}});
	host.input->pointer_move({.loc = {300, 20}});
	host.input->pointer_up({.loc = {300, 20}});
	assert_equal(0, invoked, "a press dragged off its button invokes nothing");

	host.click({20, 20});
	assert_equal(1, invoked, "a press and release over it invokes the command once");
	assert_equal(false, toolbar->has_focus(), "a toolbar does not take the focus from a press");

	host.input->pointer_down({.loc = {10 + 38 + 15, 20}});
	assert_equal(1_z, host.menus.size(), "a button with a menu drops it on the press");
	assert_equal_strict("Item", command_texts(host.menus.front()), "with the command's menu");
	assert_equal(true, host.menu_bounds.front() == toolbar->button_bounds(more), "beside the button, in screen pixels");
	assert_equal(false, host.captured, "having let go of the pointer for it");

	more->visible = false;
	toolbar->update_button_state(true, false);
	assert_equal(true, toolbar->measure_toolbar(host.fixed, 1000).cx == 30 + 8, "a hidden command takes no room");
}

// The button the keys act on is lit only while the toolbar has the keyboard. Another frame of the window taking the
// keyboard - Tab moving on through the window - leaves none lit, as no key reaches it, and the same button is lit
// again when the keyboard comes back.
static void should_light_a_toolbar_s_button_only_while_it_has_the_keyboard()
{
	test_host host;
	const auto command = [](const int icon)
	{
		auto c = std::make_shared<ui::command>();
		c->icon = static_cast<icon_index>(icon);
		c->invoke = [] {};
		return c;
	};
	const auto first = command(0xE000);
	const auto second = command(0xE001);

	ui::toolbar_styles styles;
	styles.button_extent = {30, 40};
	const auto toolbar = host.create_toolbar(styles, {first, second});
	host.place(toolbar, {10, 10, 70, 50}, true);

	host.take_keyboard_focus();
	toolbar->focus();
	host.key(platform::key::right);
	assert_equal(true, host.events->hovered.back() == second, "the keys light the second button");

	host.lose_keyboard_focus();
	assert_equal(true, host.events->hovered.back() == nullptr, "which goes out when the keyboard goes elsewhere");

	host.take_keyboard_focus();
	assert_equal(true, host.events->hovered.back() == second, "and is lit again when it comes back");
}

// A bar measures its toolbars for the slots it gives them before a frame has found them, as a view's bar
// is when the view first opens. Measured then, a button's text must count, or it is clipped once drawn.
static void should_measure_a_toolbar_s_text_before_a_frame_finds_it()
{
	fixed_measure mc;
	const auto save = std::make_shared<ui::command>();
	save->icon = static_cast<icon_index>(0xE000);
	save->toolbar_text = "Save";

	ui::toolbar_styles styles;
	styles.button_extent = {0, 0};
	auto toolbar_owned = ui::make_toolbar(styles, {save});
	const auto measured = toolbar_owned->measure_toolbar(mc, 1000);
	assert_equal(true, measured.cx > mc.measure_text("Save", {}, {}, 1000, 0).cx,
	             "the text is measured, with the icon beside it");

	toolbar_owned->layout(mc, core::recti({0, 0}, measured));

	test_host host;
	auto* const toolbar = host.add(std::move(toolbar_owned));
	assert_equal(true, toolbar->measure_toolbar(host.fixed, 1000) == measured,
	             "found by a frame, it is the size it was measured");
}

// Whoever works a toolbar from outside it - an agent, a test - reads its buttons as they show: each one's command,
// name, state, and where it is in its frame, at which a press runs it.
static void should_describe_a_toolbar_s_buttons_where_they_show()
{
	test_host host;
	auto runs = 0;
	const auto command = [](const int icon, const std::string_view text)
	{
		auto c = std::make_shared<ui::command>();
		c->icon = static_cast<icon_index>(icon);
		c->text = text;
		c->invoke = [] {};
		return c;
	};
	const auto run = command(0xE000, "&Run");
	run->invoke = [&runs]
	{
		++runs;
	};
	const auto dimmed = command(0xE001, "Dimmed");
	dimmed->enable = false;
	const auto checked = command(0xE002, "Checked");
	checked->checked = true;
	checked->toolbar_text = "Shown";
	const auto hidden = command(0xE003, "Hidden");
	hidden->visible = false;

	ui::toolbar_styles styles;
	styles.button_extent = {30, 40};
	const auto toolbar = host.create_toolbar(styles, {run, nullptr, dimmed, checked, hidden});
	host.place(toolbar, {10, 10, 10 + 30 + 8 + 30 + 30, 50}, true);

	const auto shown = toolbar->buttons();
	assert_equal(4_z, shown.size(), "a button for each command, and none for the separator");
	assert_equal(true, shown[0].command == run, "each with its command");
	assert_equal_strict("Run", shown[0].text, "named without the marker");
	assert_equal(true, shown[0].bounds == core::recti(10, 10, 40, 50), "where it is in its frame");
	assert_equal(true, shown[0].visible && shown[0].enabled && !shown[0].checked, "shown, enabled and unchecked");
	assert_equal(true, shown[1].bounds.left == 48 && !shown[1].enabled, "past the separator, a dimmed one says so");
	assert_equal(true, shown[2].checked, "as does a checked one");
	assert_equal_strict("Shown", shown[2].text, "named as the toolbar names it");
	assert_equal(true, !shown[3].visible && shown[3].bounds.is_empty(), "and a hidden one is nowhere");

	host.click(shown[0].bounds.center());
	assert_equal(1, runs, "a press where a button is runs its command");
}

// An application counting what has been used hears of each control used: a button pressed, a toolbar's command run -
// with that command - and an edit's text typed, but not text the application set itself.
static void should_tell_the_application_of_each_control_used()
{
	test_host host;
	std::vector<std::pair<const ui::control*, ui::command_ptr>> used;
	ui::on_control_used([&used](const ui::control& c, const ui::command_ptr& command)
	{ used.emplace_back(&c, command); });
	const core::scope_exit stop_counting([] { ui::on_control_used({}); });

	const auto button = host.create_button(icon_index{}, "Go", {}, [] {}, false);
	const auto run = std::make_shared<ui::command>();
	run->icon = static_cast<icon_index>(0xE000);
	run->invoke = [] {};
	ui::toolbar_styles styles;
	styles.button_extent = {30, 40};
	const auto toolbar = host.create_toolbar(styles, {run});
	const auto edit = host.create_edit({}, {}, {});
	host.place(button, {0, 0, 100, 20}, true);
	host.place(toolbar, {0, 30, 30, 70}, true);
	host.place(edit, {0, 80, 200, 108}, true);

	host.click({50, 10});
	assert_equal(1_z, used.size(), "a press on a button is told");
	assert_equal(true, used.back().first == button && !used.back().second, "with no command");

	host.click({15, 50});
	assert_equal(2_z, used.size(), "a press on a toolbar's button is told");
	assert_equal(true, used.back().first == toolbar && used.back().second == run, "with the command it ran");

	edit->focus();
	host.type("a");
	assert_equal(3_z, used.size(), "typing into an edit is told");
	assert_equal(true, used.back().first == edit, "as the edit's");
	edit->text("set");
	assert_equal(3_z, used.size(), "text the application sets is not");

	ui::on_control_used({});
	host.click({50, 10});
	assert_equal(3_z, used.size(), "and with no listener, nothing is told");
}

static void should_invoke_the_maximize_caption_button_only_on_a_release_over_its_press()
{
	ui::caption_button_tracker t;

	assert_equal(true, t.hover(7), "resting on the button lights it");
	assert_equal(false, t.hover(7), "moving within it changes nothing");
	assert_equal(0, t.release(7), "a release without a press invokes nothing");

	assert_equal(true, t.press(7), "pressing shows it pressed");
	assert_equal(7, t.release(7), "a release over the pressed button invokes it");
	assert_equal(0, t.pressed_id, "the press ends with the release");
	assert_equal(0, t.hover_id, "invoking forgets the hover, because the frame moves under the pointer");

	t.press(7);
	assert_equal(true, t.leave(), "leaving puts the light out");
	assert_equal(0, t.release(7), "a press abandoned by leaving invokes nothing");

	t.press(7);
	assert_equal(true, t.hover(0), "resting off the button redraws it");
	assert_equal(0, t.release(7), "a press abandoned by resting elsewhere invokes nothing");

	t.press(7);
	assert_equal(0, t.release(8), "a release over another button invokes nothing");
}

// Windows 11 offers snap layouts over a window's maximize button, so a frame that has one reports the
// toolbar button for maximizing as that caption button, and Windows sends the button its own
// messages: a release over the button the press began on invokes it, and nothing else does.
static void should_answer_as_the_caption_button_only_for_maximize()
{
	test_host host;
	auto maximized = 0;
	const auto other = std::make_shared<ui::command>();
	other->icon = static_cast<icon_index>(0xE000);
	const auto maximize = std::make_shared<ui::command>();
	maximize->icon = static_cast<icon_index>(0xE001);
	maximize->caption = ui::caption_glyph::maximize;
	maximize->invoke = [&maximized]
	{
		++maximized;
	};

	ui::toolbar_styles styles;
	styles.button_extent = {40, 40};
	const auto toolbar = host.create_toolbar(styles, {other, maximize});
	host.place(toolbar, {0, 0, 80, 40}, true);

	assert_equal(0, host.input->caption_button_at({60, 20}),
	             "a frame that offers no snap layouts has no caption button");

	host.caption = true;
	const auto id = host.input->caption_button_at({60, 20});
	assert_equal(true, id != 0, "the maximize button answers as the caption button");
	assert_equal(0, host.input->caption_button_at({20, 20}), "an ordinary button stays a toolbar button");

	host.input->caption_hover(id);
	assert_equal(id, host.input->caption().hover_id, "resting on it lights it");
	host.input->caption_press(id);
	host.input->caption_release(id);
	assert_equal(1, maximized, "a press and release over it invokes the command once");
	assert_equal(0, host.input->caption().hover_id, "and forgets the hover, as the frame moves under the pointer");

	host.input->caption_press(id);
	host.input->caption_leave();
	host.input->caption_release(id);
	assert_equal(1, maximized, "a press abandoned by leaving invokes nothing");
}

static void should_step_and_type_a_date_field()
{
	test_host host;
	std::vector<core::date_t> changes;
	const auto date = host.create_date_time_control(core::date_t(2025, 8, 16, 18, 11, 56),
	                                                [&changes](const core::date_t d) { changes.push_back(d); }, false);
	host.place(date, {0, 0, 160, 28}, true);
	const auto next = host.create_edit({}, {}, {});
	host.place(next, {0, 40, 160, 68}, true);
	date->focus();
	assert_equal(true, host.typing, "a date field takes typing");

	const auto before = changes.size();
	host.key(platform::key::up);
	assert_equal(before + 1, changes.size(), "Up steps the segment and reports the date");

	const auto texts_before = date->text();
	host.type("0");
	host.type("1");
	assert_equal(true, date->text() != texts_before, "digits type into the field");
	assert_equal(true, changes.size() >= before + 3, "and each is reported");

	// The locale decides which segment comes first, so the walk starts from the first, whichever that is.
	host.key(platform::key::home);
	assert_equal(true, host.key(platform::key::tab), "Tab moves to the next segment while there is one");
	assert_equal(true, date->has_focus(), "and stays in the field");
	host.key(platform::key::tab);
	assert_equal(true, date->has_focus(), "through every segment");
	host.key(platform::key::tab);
	assert_equal(true, next->has_focus(), "from the last segment it leaves the field");
}

static void should_set_a_date_field_from_code()
{
	test_host host;
	std::vector<core::date_t> changes;
	const auto date = host.create_date_time_control(core::date_t(2025, 8, 16, 18, 11, 56),
	                                                [&changes](const core::date_t d) { changes.push_back(d); }, true);
	host.place(date, {0, 0, 240, 28}, true);
	const auto next = host.create_edit({}, {}, {});
	host.place(next, {0, 40, 160, 68}, true);
	date->focus();
	host.key(platform::key::home);
	host.type("1");

	const auto chosen = core::date_t(1985, 7, 14, 10, 30, 0);
	date->value(chosen);
	assert_equal(true, date->value() == chosen, "the field holds the date given");
	assert_equal(true, !changes.empty() && changes.back() == chosen, "and its owner hears of it");
	assert_equal(true, date->text().contains("1985"), "and shows it");

	next->focus();
	assert_equal(true, date->value() == chosen, "a digit typed before it was set is not applied afterwards");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The menu
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	class test_menu_host final
	{
	public:
		fixed_measure fixed;
		core::recti work{0, 0, 1920, 1040};
		std::vector<std::unique_ptr<popup_record>> popups;
		std::function<void(ui::menu_session&)> drive;

		render::measure_context* menu_measure() { return &fixed; }

		ui::frame_ptr create_menu_popup(ui::frame_host& content, ui::frame*)
		{
			popups.push_back(std::make_unique<popup_record>());
			return std::make_unique<recording_frame>(*popups.back(), content);
		}

		core::recti menu_work_area(core::recti) { return work; }

		void run_menu_loop(ui::menu_session& session)
		{
			if (drive) drive(session);
		}
	};

	ui::command_ptr menu_command(const std::string_view text, int& invoked)
	{
		return std::make_shared<ui::command>(
			ui::command{.text = std::string(text), .invoke = [&invoked] { ++invoked; }});
	}

	// Content of a fixed size, which remembers where it was laid out.
	class fixed_content final : public ui::element
	{
	public:
		core::sizei extent{100, 40};
		core::recti laid_out;

		core::sizei measure(render::measure_context&, int) const override { return extent; }
		void layout(render::measure_context&, const core::recti bounds_in) override { laid_out = bounds_in; }
		void render(render::draw_context&, core::pointi) const override {}
	};
}

static void should_choose_a_menu_command_with_the_keyboard()
{
	auto first = 0;
	auto second = 0;
	auto nested = 0;
	const auto hidden = std::make_shared<ui::command>(ui::command{.text = "Hidden", .invoke = [] {}});
	hidden->visible = false;
	const auto submenu = std::make_shared<ui::command>(ui::command{.text = "More"});
	submenu->menu = [&nested]
	{
		return std::vector<ui::command_ptr>{menu_command("Deep", nested)};
	};

	const std::vector<ui::command_ptr> commands = {menu_command("First", first),   nullptr, hidden, nullptr,
	                                               menu_command("Second", second), submenu};

	test_menu_host host;
	host.drive = [&host](ui::menu_session& session)
	{
		assert_equal(1_z, session.popups().size(), "the menu opens one popup");
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::enter, {});
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(0, first, "the first item is passed by");
	assert_equal(1, second, "Down passes over the separator, doubled where a command is hidden, to the second");
	assert_equal(true, host.popups.front()->destroyed, "and the menu is gone before the command runs");

	host.popups.clear();
	host.drive = [](ui::menu_session& session)
	{
		session.key_down(platform::key::end, {});
		session.key_down(platform::key::right, {});
		assert_equal(2_z, session.popups().size(), "Right opens the submenu");
		session.key_down(platform::key::enter, {});
	};
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(1, nested, "and Return chooses from it");

	host.drive = [](ui::menu_session& session)
	{
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::escape, {});
		assert_equal(true, session.done(), "Escape closes the menu");
	};
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(0, first, "and chooses nothing");
}

// An open menu counts as active, as a running command does, and as an open menu beside it, so an application
// can tell its commands being shown from one of them running: the chosen command runs once the menu has gone.
static void should_tell_an_open_menu_from_the_command_it_runs()
{
	assert_equal(false, ui::is_command_active() || ui::is_menu_active(), "nothing is active before");
	auto open_command = false;
	auto open_menu = false;
	auto open_running = true;
	auto running_command = false;
	auto running_menu = true;
	auto running_running = false;
	const auto chosen = std::make_shared<ui::command>(ui::command{.text = "Chosen",
	                                                              .invoke = [&]
	{
		running_command = ui::is_command_active();
		running_menu = ui::is_menu_active();
		running_running = ui::is_command_running();
	}});

	test_menu_host host;
	host.drive = [&](ui::menu_session& session)
	{
		open_command = ui::is_command_active();
		open_menu = ui::is_menu_active();
		open_running = ui::is_command_running();
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::enter, {});
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, {chosen});
	assert_equal(true, open_command, "an open menu counts as active");
	assert_equal(true, open_menu, "and as an open menu");
	assert_equal(false, open_running, "but runs no command");
	assert_equal(true, running_command, "the command it runs is active");
	assert_equal(true, running_running, "and running");
	assert_equal(false, running_menu, "with the menu no longer open");
	assert_equal(false, ui::is_command_active() || ui::is_menu_active(), "and nothing is left raised");

	{
		const ui::command_scope command;
		const ui::menu_scope menu;
		assert_equal(true, ui::is_command_running(), "a menu opened from a running command's dialog leaves it running");
	}
}

static void should_open_a_menu_beside_its_button_and_inside_the_display()
{
	auto invoked = 0;
	const std::vector<ui::command_ptr> commands = {menu_command("One", invoked), menu_command("Two", invoked)};
	test_menu_host host;
	core::recti shown;
	host.drive = [&host, &shown](ui::menu_session&)
	{
		shown = host.popups.back()->bounds;
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(true, shown.top == 120 && shown.left == 100, "below a button in the top half of its window");

	ui::track_drawn_menu(host, {100, 500, 140, 520}, {0, 0, 800, 600}, commands);
	assert_equal(true, shown.bottom == 500, "above one in the bottom half");

	ui::track_drawn_menu(host, {700, 100, 740, 120}, {0, 0, 800, 600}, commands);
	assert_equal(true, shown.right == 740, "right-aligned to one in the right half");

	ui::track_drawn_menu(host, core::recti(core::pointi{1910, 1030}, core::sizei{}), {0, 0, 800, 600}, commands);
	assert_equal(true,
	             host.work.contains(shown.top_left()) && shown.right <= host.work.right &&
	                 shown.bottom <= host.work.bottom,
	             "a menu at a point near the corner stays on the display");
	assert_equal(true, shown.right <= 1910 && shown.bottom <= 1030, "opening up and to the left of it");
}

// Resting on another item that has a submenu replaces the open submenu with that item's. The selection
// follows the pointer at once, so it cannot be what says whose submenu is open: taken for that, the first
// submenu stayed open over every other item the pointer rested on.
static void should_open_the_submenu_of_the_next_item_the_pointer_rests_on()
{
	auto invoked = 0;
	const auto submenu = [&invoked](const std::string_view text)
	{
		auto c = std::make_shared<ui::command>(ui::command{.text = std::string(text)});
		c->menu = [&invoked]
		{
			return std::vector<ui::command_ptr>{menu_command("Item", invoked)};
		};
		return c;
	};
	const std::vector<ui::command_ptr> commands = {submenu("Colors"), submenu("Sizes"), menu_command("Plain", invoked)};

	// Rows are 28 high under a 3 pixel border with this host's text.
	const auto row = [](const int i)
	{
		return core::pointi{20, 3 + 28 * i + 14};
	};

	test_menu_host host;
	host.drive = [&host, &row](ui::menu_session& session)
	{
		const auto root = host.popups.front()->content();
		root->send_event(ui::pointer_move_event{{.loc = row(0), .captured = false}});
		root->send_event(ui::pointer_down_event{{.loc = row(0)}});
		assert_equal(2_z, session.popups().size(), "a press opens the first item's submenu");
		const auto first = host.popups.back().get();

		root->send_event(ui::pointer_move_event{{.loc = row(1), .captured = false}});
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		root->send_event(ui::tick_event{});
		assert_equal(2_z, session.popups().size(), "resting on the next item still shows one submenu");
		assert_equal(true, first->destroyed, "the first item's has gone");
		assert_equal(28, host.popups.back()->bounds.top - first->bounds.top, "and the next item's is beside it");

		// The pointer crosses the plain item on its way into the open submenu, which leaves that item lit
		// rather than the one whose submenu it is.
		root->send_event(ui::pointer_move_event{{.loc = row(2), .captured = false}});
		root->send_event(ui::pointer_leave_event{{.loc = row(2)}});
		session.key_down(platform::key::left, {});
		session.key_down(platform::key::enter, {});
		assert_equal(2_z, session.popups().size(), "so Return there opens that submenu again");
		session.cancel();
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(0, invoked, "and nothing was chosen");
}

// The caption buttons' glyphs are drawn a size down, as the native controls drew them, so they sit level
// with the icons beside them.
static void should_draw_the_caption_glyphs_a_size_down()
{
	ui::chrome_icon_set chrome;
	chrome.minimize = static_cast<icon_index>(0xE001);
	chrome.maximize = static_cast<icon_index>(0xE002);
	chrome.restore = static_cast<icon_index>(0xE003);
	chrome.close = static_cast<icon_index>(0xE004);
	chrome.check = static_cast<icon_index>(0xE005);

	for (const auto icon : {chrome.minimize, chrome.maximize, chrome.restore, chrome.close})
	{
		assert_equal(true, ui::icon_face(icon, chrome) == render::font_face::small_icons, "a caption glyph");
	}

	assert_equal(true, ui::icon_face(chrome.check, chrome) == render::font_face::icons,
	             "any other icon is drawn full size");
	assert_equal(true, ui::icon_face(chrome.close, {}) == render::font_face::icons,
	             "as is every icon when no caption glyphs are named");
}

// A row of buttons stands in a menu as cut, copy and paste do along the top of a context menu: the
// keyboard reaches it as one row and moves along it with Left and Right, and a press chooses the button
// under the pointer.
static void should_choose_from_a_row_of_buttons_in_a_menu()
{
	auto cut = 0;
	auto copy = 0;
	auto paste = 0;
	auto rename = 0;
	const auto row = std::make_shared<ui::command>();
	row->buttons = {menu_command("Cut", cut), menu_command("Copy", copy), menu_command("Paste", paste)};
	const std::vector<ui::command_ptr> commands = {row, nullptr, menu_command("Rename", rename)};

	test_menu_host host;
	host.drive = [](ui::menu_session& session)
	{
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::right, {});
		session.key_down(platform::key::enter, {});
	};
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(1, copy, "Down reaches the row, Right moves to its second button and Return chooses it");
	assert_equal(0, cut, "and not the first");

	// With this host's text the widest name, Paste, asks for 60 pixels, so the three buttons share the menu
	// 60 each inside its 3 pixel border and 4 pixel inset: the third spans 127 to 187.
	host.drive = [&host](ui::menu_session&)
	{
		const auto popup = host.popups.back()->content();
		popup->send_event(ui::pointer_move_event{{.loc = {150, 20}, .captured = false}});
		popup->send_event(ui::pointer_up_event{{.loc = {150, 20}}});
	};
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(1, paste, "a click chooses the button under the pointer");

	host.drive = [](ui::menu_session& session)
	{
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::enter, {});
	};
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(1, rename, "the items after the row are a step down from it");
}

// A row of buttons is drawn as a command bar draws one: an equal share of the menu each, each name under
// its icon, and a line between neighbours as tall as their icons and names - but not beside the selected
// button, whose share is lit.
static void should_draw_a_row_of_buttons_as_a_command_bar_does()
{
	auto invoked = 0;
	const auto row = std::make_shared<ui::command>();
	row->buttons = {menu_command("Cut", invoked), menu_command("Copy", invoked), menu_command("Paste", invoked)};

	test_menu_host host;
	host.drive = [&host](ui::menu_session& session)
	{
		const auto popup = host.popups.back()->content();
		painted_canvas canvas(host.popups.back()->bounds.extent());
		const auto background = painted_canvas::rgb(ui::style::colors.menu_background);
		const auto rule = painted_canvas::rgb(
			core::average(ui::style::colors.menu_background, ui::style::colors.view_background));
		const auto lit = painted_canvas::rgb(core::lighten(ui::style::colors.menu_background, 0.22f));
		const auto ink = [&canvas, background](const core::recti r)
		{
			return r.width() * r.height() - canvas.count(r, background);
		};

		// The buttons span 7 to 67, 67 to 127 and 127 to 187, from 3 to 65: a 10 pixel margin, an 18 pixel
		// icon, a 4 pixel gap, a 20 pixel name and a 10 pixel margin.
		canvas.paint(*popup);
		assert_equal(true, canvas.pixel(67, 34) == rule && canvas.pixel(127, 34) == rule,
		             "a line between each two buttons");
		assert_equal(true, canvas.pixel(67, 12) == background && canvas.pixel(67, 55) == background,
		             "as tall as their icons and names");
		assert_equal(true, ink({77, 35, 117, 55}) > 0, "the second button's name is under its icon");
		assert_equal(0, ink({68, 3, 127, 35}), "and nothing is drawn above it but the icon it does not have");

		session.key_down(platform::key::down, {});
		canvas.paint(*popup);
		assert_equal(true, canvas.pixel(10, 5) == lit && canvas.pixel(66, 64) == lit,
		             "the selected button's whole share is lit");
		assert_equal(background, canvas.pixel(67, 34), "with no line beside it");
		assert_equal(rule, canvas.pixel(127, 34), "while the others keep theirs");
		session.cancel();
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, {row});
	assert_equal(0, invoked, "and nothing was chosen");
}

// A button of a row shows its tooltip once the pointer has rested on it, as a toolbar's button does - its name, its
// keys and why it is dimmed - and moving off it hides it again.
static void should_show_a_row_button_s_tooltip_once_the_pointer_rests()
{
	auto invoked = 0;
	const auto cut = menu_command("&Cut", invoked);
	cut->accelerator_text = "Ctrl+X";
	cut->enable = false;
	cut->disabled_reason = "Nothing is selected";
	const auto row = std::make_shared<ui::command>();
	row->buttons = {cut, menu_command("Copy", invoked), menu_command("Paste", invoked)};

	const auto texts_of = [](const ui::element_ptr& content)
	{
		std::vector<std::string> result;
		if (content)
			content->visit_children([&result](ui::element& child)
			{
				if (const auto* const text = dynamic_cast<const ui::text_element_base*>(&child))
					result.push_back(text->text());
			});
		return result;
	};

	test_menu_host host;
	auto shown_at_once = true;
	auto hidden_after = false;
	std::vector<std::string> said;
	core::recti anchor;
	core::recti cell;
	int menu_focus = 0;
	popup_record toolbar_record;
	recording_listener toolbar_content;
	recording_frame toolbar_frame(toolbar_record, toolbar_content);
	ui::command_tooltips toolbar_tooltips;
	host.drive = [&](ui::menu_session& session)
	{
		const auto frame = host.popups.back().get();
		const auto popup = host.popups.back()->content();
		cell = std::get<ui::menu_buttons_row>(session.levels().front().rows.front())
		           .cells.front()
		           .bounds.offset(frame->bounds.top_left());
		toolbar_tooltips.hover(toolbar_frame, cut, cell);
		popup->send_event(ui::pointer_move_event{{.loc = {20, 20}, .captured = false}});
		popup->send_event(ui::tick_event{});
		shown_at_once = frame->bubble && frame->bubble->visible;
		std::this_thread::sleep_for(ui::command_tooltips::delay + std::chrono::milliseconds{50});
		popup->send_event(ui::tick_event{});
		if (frame->bubble && frame->bubble->visible)
		{
			said = texts_of(frame->bubble->content);
			anchor = frame->bubble->anchor;
			menu_focus = frame->bubble->x_focus;
		}
		popup->send_event(ui::pointer_move_event{{.loc = {20, 100}, .captured = false}});
		hidden_after = frame->bubble && !frame->bubble->visible;
		session.cancel();
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, {row});
	toolbar_tooltips.tick();
	assert_equal(false, shown_at_once, "a button's tooltip waits for the pointer to rest");
	assert_equal(-1, menu_focus, "the menu tooltip requests the button's centre, not a screen coordinate offset");
	assert_equal(true,
	             toolbar_record.bubble && toolbar_record.bubble->anchor == cell && toolbar_record.bubble->x_focus == -1,
	             "a toolbar tooltip centres on its screen-space button too");
	assert_equal(2_z, said.size(), "then says what it is and why it is dimmed");
	if (said.size() == 2)
	{
		assert_equal_strict("Cut  (Ctrl+X)", said[0], "its name and its keys");
		assert_equal_strict("Nothing is selected", said[1], "and why it is dimmed");
	}
	assert_equal(true, anchor == cell, "beside the button");
	assert_equal(true, hidden_after, "and moving off the button hides it");
	assert_equal(0, invoked, "and nothing was chosen");
}

// A label's '&' marks the letter that chooses it, as a native menu's does: underlined, not shown as an
// ampersand; the one item marking a letter is chosen at once, and several take turns being selected. A
// checked item still shows its check when the application gave the chrome no check glyph.
static void should_choose_a_menu_item_by_its_marked_letter()
{
	auto open = 0;
	auto print = 0;
	auto paste = 0;
	auto wrap = 0;
	const auto wrap_command = menu_command("&Wrap lines", wrap);
	wrap_command->checked = true;
	const std::vector<ui::command_ptr> commands = {menu_command("&Open...", open), menu_command("&Print", print),
	                                               menu_command("&Paste", paste), wrap_command};

	const auto saved_icons = ui::chrome_icons();
	const core::scope_exit restore_icons([saved_icons] { ui::set_chrome_icons(saved_icons); });
	ui::set_chrome_icons({});

	test_menu_host host;
	host.drive = [&host](ui::menu_session& session)
	{
		const auto popup = host.popups.back()->content();
		ui::test::fake_draw_context draw({0, 0, 800, 600});
		if (popup) popup->on_window_paint(draw);
		assert_equal(true, !draw.drawn_text().contains('&'), "the marker is not shown");
		assert_equal(true, draw.drawn_text().contains("Open..."), "the label is");
		assert_equal(true, !draw.lines.empty(), "the marked letters are underlined");
		assert_equal(true, !draw.polylines.empty(), "the check is stroked");
		session.key_down(platform::key::o, {});
	};
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(1, open, "the one item marking a letter is chosen at once");

	host.drive = [](ui::menu_session& session)
	{
		session.key_down(platform::key::p, {});
		assert_equal(false, session.done(), "a letter two items mark selects rather than chooses");
		session.key_down(platform::key::p, {});
		session.key_down(platform::key::enter, {});
	};
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(0, print, "the first is passed over");
	assert_equal(1, paste, "for the second");
}

// A dimmed item is only dimmed: the menu is no taller or wider for why, which a bubble beside the menu says once the
// pointer rests on the item, and which is read with the row. A dimmed item is still not chosen.
static void should_say_why_a_menu_item_is_dimmed()
{
	auto invoked = 0;
	const auto convert = menu_command("Convert", invoked);
	convert->enable = false;

	test_menu_host host;
	core::recti shown;
	core::recti row_bounds;
	std::string drawn;
	ui::menu_item_row described;
	auto bubbled = false;
	auto beside = false;
	core::recti anchor;
	std::string said;
	host.drive = [&](ui::menu_session& session)
	{
		const auto frame = host.popups.back().get();
		shown = frame->bounds;
		ui::test::fake_draw_context draw({0, 0, 800, 600});
		const auto popup = host.popups.back()->content();
		if (popup) popup->on_window_paint(draw);
		drawn = draw.drawn_text();
		described = std::get<ui::menu_item_row>(session.levels().front().rows.front());
		row_bounds = described.bounds.offset(shown.top_left());
		if (popup)
		{
			popup->send_event(ui::pointer_move_event{{.loc = described.bounds.center(), .captured = false}});
			std::this_thread::sleep_for(ui::command_tooltips::delay + std::chrono::milliseconds{50});
			popup->send_event(ui::tick_event{});
		}
		bubbled = frame->bubble && frame->bubble->visible;
		said.clear();
		if (bubbled)
		{
			beside = frame->bubble->beside;
			anchor = frame->bubble->anchor;
			if (frame->bubble->content)
				frame->bubble->content->visit_children([&said](ui::element& child)
				{
					if (const auto* const text = dynamic_cast<const ui::text_element_base*>(&child))
						said += text->text();
				});
		}
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::enter, {});
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, {convert});
	const auto plain = shown;
	assert_equal(true, described.reason.empty(), "with no reason given, a dimmed item says none");
	assert_equal(false, bubbled, "nor shows a bubble");

	convert->disabled_reason = std::string(100, 'x');
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, {convert});
	assert_equal(true, !drawn.contains("xxxx"), "with one, the menu does not draw it");
	assert_equal(true, shown == plain, "and is no taller or wider for it");
	assert_equal_strict(convert->disabled_reason, described.reason, "it is read with the row");
	assert_equal(true, bubbled, "and shown once the pointer rests on the item");
	assert_equal_strict(convert->disabled_reason, said, "the reason alone, as the name is on the row");
	assert_equal(true, anchor == row_bounds && beside, "beside the item, clear of the rows");
	assert_equal(0, invoked, "a dimmed item is still not chosen");

	convert->enable = true;
	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, {convert});
	assert_equal(false, bubbled, "an item not dimmed shows nothing of a reason it keeps");
	assert_equal(true, described.reason.empty(), "nor reads it");
	assert_equal(1, invoked, "and is chosen");
}

// Content its owner draws takes a row of the menu, laid out across it, and is passed over by the keyboard
// and the pointer: it is shown, not chosen.
static void should_show_content_in_a_menu_without_choosing_it()
{
	auto invoked = 0;
	auto content_owned = std::make_unique<fixed_content>();
	auto* const content = content_owned.get();
	const auto heading = std::make_shared<ui::command>();
	heading->content = std::move(content_owned);
	const std::vector<ui::command_ptr> commands = {heading, menu_command("First", invoked)};

	test_menu_host host;
	core::recti shown;
	host.drive = [&host, &shown](ui::menu_session& session)
	{
		shown = host.popups.back()->bounds;
		const auto popup = host.popups.back()->content();
		popup->send_event(ui::pointer_up_event{{.loc = {20, 20}}});
		assert_equal(false, session.done(), "a click on the content chooses nothing");
		session.key_down(platform::key::down, {});
		session.key_down(platform::key::enter, {});
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(1, invoked, "Down passes over the content to the first command");
	assert_equal(true, content->laid_out == core::recti(7, 7, shown.width() - 7, 47),
	             "the content is laid out across the top of the menu, inside its border and inset");
}

// Whoever works a menu from outside it - an agent, a test - finds it open and reads its levels as they show: each
// row's kind, its text without the marker, its keys and state, a row of buttons cell by cell, and where the level's
// popup shows it; a submenu's level says which row it opened from. A press where a row shows works it as the
// pointer would.
static void should_describe_an_open_menu_where_its_popups_show_it()
{
	auto cut = 0;
	auto copy = 0;
	auto open = 0;
	auto dimmed_runs = 0;
	auto deep = 0;
	const auto clipboard = std::make_shared<ui::command>();
	clipboard->buttons = {menu_command("&Cut", cut), menu_command("&Copy", copy)};
	const auto open_command = menu_command("&Open...", open);
	open_command->accelerator_text = "Ctrl+O";
	open_command->checked = true;
	const auto dimmed = menu_command("Dimmed", dimmed_runs);
	dimmed->enable = false;
	const auto more = std::make_shared<ui::command>(ui::command{.text = "&More"});
	more->menu = [&deep]
	{
		return std::vector<ui::command_ptr>{menu_command("Deep", deep)};
	};
	const std::vector<ui::command_ptr> commands = {clipboard, nullptr, open_command, dimmed, more};

	assert_equal(true, ui::open_menu_session() == nullptr, "no menu is open before one is shown");

	test_menu_host host;
	host.drive = [&](ui::menu_session& session)
	{
		assert_equal(true, ui::open_menu_session() == &session, "the menu is found open while its loop runs");

		auto levels = session.levels();
		assert_equal(1_z, levels.size(), "it opens as one level");
		const auto& first = levels.front();
		assert_equal(true, first.popup == host.popups.front()->id, "drawn in its popup");
		assert_equal(-1, first.opened_from, "and opened from no row");
		assert_equal(5_z, first.rows.size(), "a row for each command, and one for the separator");

		const auto* const buttons = std::get_if<ui::menu_buttons_row>(&first.rows[0]);
		assert_equal(true, buttons != nullptr && buttons->cells.size() == 2, "a row of buttons, cell by cell");
		assert_equal_strict("Cut", buttons->cells[0].text, "each named without its marker");
		assert_equal(true, buttons->cells[1].command == clipboard->buttons[1], "with its command");
		assert_equal(true, buttons->cells[1].bounds.left >= buttons->cells[0].bounds.right, "beside the one before");
		assert_equal(true, std::holds_alternative<ui::menu_separator_row>(first.rows[1]), "a separator");

		const auto* const open_row = std::get_if<ui::menu_item_row>(&first.rows[2]);
		assert_equal(true, open_row != nullptr && open_row->command == open_command, "an item and its command");
		assert_equal_strict("Open...", open_row->text, "named without its marker");
		assert_equal_strict("Ctrl+O", open_row->keys, "with its keys");
		assert_equal(true, open_row->enabled && open_row->checked && !open_row->submenu, "and its state");
		assert_equal(true, open_row->bounds.top >= buttons->bounds.bottom, "below the rows before it");
		assert_equal(false, std::get<ui::menu_item_row>(first.rows[3]).enabled, "a dimmed item says so");
		assert_equal(true, std::get<ui::menu_item_row>(first.rows[4]).submenu, "as does one opening a submenu");

		const auto root = host.popups.front()->content();
		const auto more_at = ui::menu_row_bounds(first.rows[4]).center();
		root->send_event(ui::pointer_move_event{{.loc = more_at, .captured = false}});
		root->send_event(ui::pointer_down_event{{.loc = more_at}});
		levels = session.levels();
		assert_equal(2_z, levels.size(), "a press where the submenu's item shows opens it");
		assert_equal(true, std::get<ui::menu_item_row>(levels[0].rows[4]).selected, "lighting the item");
		assert_equal(4, levels[1].opened_from, "which the second level says it opened from");
		assert_equal(true, levels[1].popup == host.popups.back()->id, "drawn in a popup of its own");

		const auto nested = host.popups.back()->content();
		const auto deep_at = ui::menu_row_bounds(levels[1].rows.front()).center();
		nested->send_event(ui::pointer_move_event{{.loc = deep_at, .captured = false}});
		nested->send_event(ui::pointer_down_event{{.loc = deep_at}});
		nested->send_event(ui::pointer_up_event{{.loc = deep_at}});
	};

	ui::track_drawn_menu(host, {100, 100, 140, 120}, {0, 0, 800, 600}, commands);
	assert_equal(1, deep, "and a press where its item shows chooses it");
	assert_equal(true, ui::open_menu_session() == nullptr, "after which no menu is open");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Controls in the element tree
///////////////////////////////////////////////////////////////////////////////////////////////////

// A control is an element of the tree: as large as it asks with room added, at least its share of the width
// it is measured in, and placed where flex lays it out - two buttons in a centred row sit the gap apart, as
// tall as the row - with no element standing in for it. Its window finds it in the tree, and a hidden row
// hides it.
static void should_lay_out_controls_as_elements()
{
	test_host host;
	auto pressed = 0;
	auto ok_owned = ui::detail::make_button(icon_index{}, "OK", {}, [&pressed] { ++pressed; }, true);
	auto cancel_owned = ui::detail::make_button(icon_index{}, "Cancel", {}, {}, false);
	auto* const ok = ok_owned.get();
	auto* const cancel = cancel_owned.get();
	const auto ok_extent = ok->measure(host.fixed, 400);
	const auto cancel_extent = cancel->measure(host.fixed, 400);

	for (auto* const b : {ok, cancel}) b->room = {8, 8};
	ok->min_share = 5;

	auto row_owned = std::make_unique<ui::elements>();
	row_owned->flex_container.wrap = ui::flex_wrap::no_wrap;
	row_owned->flex_container.justify = ui::flex_justify::center;
	row_owned->flex_container.align_items = ui::flex_align::stretch;
	row_owned->flex_container.gap = {8, 0};
	row_owned->add(std::move(ok_owned));
	row_owned->add(std::move(cancel_owned));

	const auto extent = row_owned->measure(host.fixed, 400);
	assert_equal(400, extent.cx, "the row is as wide as it is given");
	assert_equal(std::max(ok_extent.cy, cancel_extent.cy) + 8, extent.cy,
	             "and as tall as its tallest control with room added");

	row_owned->layout(host.fixed, core::recti(10, 20, 410, 20 + extent.cy));
	auto* const row = host.add(std::move(row_owned));

	const auto cancel_width = cancel_extent.cx + 8;
	const auto left = 10 + (400 - (80 + 8 + cancel_width)) / 2;
	assert_equal(true, ok->bounds == core::recti(left, 20, left + 80, 20 + extent.cy),
	             "the first a fifth of the width, centred with the second");
	assert_equal(true, cancel->bounds == core::recti(left + 88, 20, left + 88 + cancel_width, 20 + extent.cy),
	             "the second its own width with room, the gap after the first");

	host.click(ok->bounds.center());
	assert_equal(1, pressed, "and the window finds it there in the tree");

	row->is_visible(false);
	host.input->layout();
	host.click(ok->bounds.center());
	assert_equal(1, pressed, "a hidden row hides the controls it holds, though they are not hidden themselves");
	row->is_visible(true);

	auto visited = 0;
	row->visit_children([&visited](ui::element&) { ++visited; });
	assert_equal(2, visited, "both are the row's children");
}

// A control is made apart from any window: it holds what it is given and measures as any other, and asked
// for the focus it takes it once a window finds it in its tree.
static void should_make_controls_apart_from_any_window()
{
	const auto button = ui::detail::make_button(icon_index{}, "Save", {}, {}, true);
	auto edit_owned = ui::detail::make_edit({}, "draft", {});
	auto* const edit = edit_owned.get();

	test_host host;
	const auto placed = host.create_button(icon_index{}, "Save", {}, {}, true);
	assert_equal(true, button->measure(host.fixed, 400) == placed->measure(host.fixed, 400),
	             "a button measures as one in a window does");

	edit->text("kept");
	assert_equal("kept"s, edit->text(), "an edit holds its text");

	edit->focus();
	assert_equal(false, edit->has_focus(), "no window, no focus");

	host.add(std::move(edit_owned));
	host.place(edit, {0, 0, 100, 20}, true);
	assert_equal(true, edit->has_focus(), "found, it takes the focus it asked for");
}

// A disabled element disables the controls it holds, which take no input and dim, until it is enabled.
static void should_disable_the_controls_a_disabled_element_holds()
{
	test_host host;
	auto pressed = 0;
	auto button_owned = ui::detail::make_button(icon_index{}, "Go", {}, [&pressed] { ++pressed; }, false);
	auto* const button = button_owned.get();
	auto panel_owned = std::make_unique<ui::elements>();
	panel_owned->add(std::move(button_owned));
	auto* const panel = host.add(std::move(panel_owned));
	host.place(button, {0, 0, 100, 20}, true);

	panel->enable(false);
	host.input->layout();
	assert_equal(false, button->enabled, "under a disabled panel a button is disabled");
	assert_equal(true, button->is_enabled(), "though it is not disabled itself");
	host.click({50, 10});
	assert_equal(0, pressed, "and a click does nothing");

	panel->enable(true);
	host.input->layout();
	host.click({50, 10});
	assert_equal(1, pressed, "enabled again, it is pressed");
}

// Tab follows the tree, not the order the controls were made in.
static void should_tab_in_the_order_of_the_tree()
{
	test_host host;
	auto second_owned = ui::detail::make_edit({}, "second", {});
	auto first_owned = ui::detail::make_edit({}, "first", {});
	auto* const second = second_owned.get();
	auto* const first = first_owned.get();
	auto column_owned = std::make_unique<ui::elements>();
	column_owned->add(std::move(first_owned));
	column_owned->add(std::move(second_owned));
	host.add(std::move(column_owned));
	host.place(first, {0, 0, 100, 20}, true);
	host.place(second, {0, 30, 100, 50}, true);

	first->focus();
	host.key(platform::key::tab);
	assert_equal(true, second->has_focus(), "Tab goes to the next in the tree");
	host.key(platform::key::tab);
	assert_equal(true, first->has_focus(), "and round to the first");
}

// A panel rebuilt or dropped takes its controls with it. The focus one of them held comes back to the window
// itself, which says so, so the keys go where its host sends them rather than to a control that is gone.
static void should_give_the_keyboard_back_to_the_frame_when_its_control_goes()
{
	test_host host;
	auto* const edit = host.add(ui::detail::make_edit({}, "template", {}));
	host.place(edit, {0, 0, 100, 20}, true);
	host.take_keyboard_focus();
	edit->focus();
	assert_equal(true, edit->has_focus(), "the panel's edit holds the keyboard");

	host.events->roots.clear();
	host.events->focus.clear();
	host.input->layout();
	assert_equal(true, host.input->focused() == nullptr, "no control holds it once its edit has gone");
	assert_equal(0, host.keyboard_to_frame_count, "the window hears nothing from inside the edit's destructor");
	platform::pump_ui_tasks();
	assert_equal(1, host.keyboard_to_frame_count, "and says it has the keyboard itself once the loop runs");
	assert_equal(false, host.typing, "and nothing is typed into");

	host.input->layout();
	platform::pump_ui_tasks();
	assert_equal(1, host.keyboard_to_frame_count, "said once");

	// A control attached directly via found() must be detached when its input_manager dies first.
	auto standalone = ui::detail::make_edit({}, "standalone", {});
	{
		ui::test::fake_control_host direct_host;
		auto direct_input = std::make_unique<ui::input_manager>(direct_host);
		standalone->found(*direct_input, {}, true);
		assert_equal(true, standalone->input() == direct_input.get(), "direct found() attaches the control");
	}
	assert_equal(true, standalone->input() == nullptr, "destroying input_manager detaches directly attached controls");
}

// A focus callback may tear down the next control or itself; input_manager::focus must re-resolve by id rather than
// dereferencing a dangling control pointer.
static void should_survive_control_destruction_inside_focus_callbacks()
{
	struct callback_control final : ui::control
	{
		std::function<void(bool)> on_focus_fn;

		core::sizei measure_content(render::measure_context&, int) const override { return {50, 20}; }
		void paint(render::draw_context&, bool) const override {}

		bool on_event(const ui::control_event& event) override
		{
			return ui::dispatch(event, [this](const ui::focus_event& e)
			{
				if (const auto fn = on_focus_fn) fn(e.focused);
			});
		}
	};

	// Case 1: old control's on_focus(false) destroys the proposed next control.
	{
		test_host host;
		auto first_owned = std::make_unique<callback_control>();
		auto second_owned = std::make_unique<callback_control>();
		auto* const first = first_owned.get();
		auto* const second = second_owned.get();
		host.add(std::move(first_owned));
		host.add(std::move(second_owned));
		host.place(first, {0, 0, 50, 20}, true);
		host.place(second, {60, 0, 110, 20}, true);
		host.take_keyboard_focus();

		host.input->focus(first);
		assert_equal(true, host.input->focused() == first, "first initially holds focus");

		const auto second_id = second->id();
		bool second_gained = false;
		second->on_focus_fn = [&](const bool gained)
		{
			second_gained = gained;
		};
		first->on_focus_fn = [&](const bool gained)
		{
			if (!gained)
			{
				host.events->roots.erase(host.events->roots.begin() + 1);
				host.input->control_gone(second_id);
			}
		};

		host.input->focus(second);
		assert_equal(false, second_gained, "destroyed target never receives on_focus(true)");
		assert_equal(true, host.input->focused() == nullptr, "focus is cleared after target destruction");
	}

	// Case 2: target control destroys itself inside its own on_focus(true).
	{
		test_host host;
		auto target_owned = std::make_unique<callback_control>();
		auto* const target = target_owned.get();
		const auto target_id = target->id();
		host.add(std::move(target_owned));
		host.place(target, {0, 0, 50, 20}, true);
		host.take_keyboard_focus();

		target->on_focus_fn = [&](const bool gained)
		{
			if (gained)
			{
				host.events->roots.clear();
				host.input->control_gone(target_id);
			}
		};

		host.input->focus(target);
		assert_equal(true, host.input->focused() == nullptr, "self-destroyed target leaves no dangling focus");
	}

	// Case 3: target control clears focus inside on_focus(true) while still alive; must not report stale focus_changed
	// or claim keyboard focus.
	{
		test_host host;
		auto target_owned = std::make_unique<callback_control>();
		auto* const target = target_owned.get();
		host.add(std::move(target_owned));
		host.place(target, {0, 0, 50, 20}, true);
		host.events->focus.clear();

		target->on_focus_fn = [&](const bool gained)
		{
			if (gained) host.input->clear_focus();
		};

		host.input->focus(target);
		assert_equal(true, host.input->focused() == nullptr, "re-entrant clear_focus leaves focus cleared");
		assert_equal(false, host.keyboard, "cleared focus does not take keyboard focus");
		assert_equal(true, host.events->focus.empty(), "no stale focus_changed(true) after re-entrant clear_focus");
	}
}

// A control disabled while it holds the focus - a panel a task's run disables - lets it go to the window.
static void should_give_the_keyboard_back_to_the_frame_when_its_control_is_disabled()
{
	test_host host;
	auto edit_owned = ui::detail::make_edit({}, "name", {});
	auto* const edit = edit_owned.get();
	auto panel_owned = std::make_unique<ui::elements>();
	panel_owned->add(std::move(edit_owned));
	auto* const panel = host.add(std::move(panel_owned));
	host.place(edit, {0, 0, 100, 20}, true);
	host.take_keyboard_focus();
	edit->focus();

	panel->enable(false);
	host.input->refresh();
	assert_equal(false, edit->has_focus(), "a disabled edit gives up the focus");
	assert_equal(true, host.input->focused() == nullptr, "which no control holds then");
	assert_equal(1, host.keyboard_to_frame_count, "the window has it itself");
	assert_equal(true,
	             !host.events->focus.empty() && !host.events->focus.back().first &&
	                 host.events->focus.back().second == edit,
	             "and its host heard the edit lose it");
}

// The frame focusing itself - a press on its ground, or its owner giving it the keyboard - takes the focus
// from the control that held it, though the window had the keyboard all along.
static void should_give_the_frame_the_keyboard_from_its_control()
{
	test_host host;
	auto* const edit = host.add(ui::detail::make_edit({}, "name", {}));
	host.place(edit, {0, 0, 100, 20}, true);
	host.take_keyboard_focus();
	edit->focus();

	host.input->clear_focus();
	assert_equal(false, edit->has_focus(), "the edit lets it go");
	assert_equal(1, host.keyboard_to_frame_count, "to the window itself");

	host.input->clear_focus();
	assert_equal(1, host.keyboard_to_frame_count, "which had it already the second time");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The bubble
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	// Captures the popup a drawn bubble creates without needing a real window frame.
	struct test_bubble_host
	{
		fixed_measure fixed;
		core::recti work{0, 0, 1000, 800};
		std::vector<std::unique_ptr<popup_record>> records;
		popup_record* popup = nullptr;
		int popups_made = 0;

		ui::bubble_ops ops()
		{
			return {
				.create_popup = [this](ui::frame_host& content) -> ui::frame_ptr
			{
				++popups_made;
				records.push_back(std::make_unique<popup_record>());
				popup = records.back().get();
				return std::make_unique<recording_frame>(*popup, content);
			},
				.measure = [this](ui::frame&) -> render::measure_context* { return &fixed; },
				.work_area = [this](core::recti) -> core::recti { return work; },
			};
		}
	};
}

// A bubble opens above what it points at, or to its left, and on the other side where the work area has
// no room; its arrow points at the anchor, and even its shadow stays inside the work area.
static void should_place_a_bubble_beside_what_it_points_at()
{
	const core::recti work{0, 0, 1000, 800};
	const core::recti anchor{400, 400, 440, 420};

	const auto above = ui::place_bubble({100, 40}, anchor, -1, false, work);
	assert_equal(152, above.bounds.width(), "the content's width with the shadow and padding either side");
	assert_equal(84, above.bounds.height(), "and its height");
	assert_equal(anchor.top, above.bounds.bottom, "above the anchor");
	assert_equal(anchor.center().x, above.bounds.center().x, "centred on it");
	assert_equal(anchor.top + 5, above.focus.y, "its arrow pointing down at it");

	const auto below = ui::place_bubble({100, 40}, {400, 20, 440, 40}, -1, false, work);
	assert_equal(40, below.bounds.top, "below an anchor with no room above it");
	assert_equal(35, below.focus.y, "pointing up at it");

	const auto left = ui::place_bubble({100, 40}, anchor, -1, true, work);
	assert_equal(anchor.left, left.bounds.right, "to the left of the anchor when horizontal");
	const auto right = ui::place_bubble({100, 40}, {20, 400, 40, 420}, -1, true, work);
	assert_equal(40, right.bounds.left, "to its right where there is no room on the left");

	const auto edge = ui::place_bubble({100, 40}, {980, 400, 1000, 420}, -1, false, work);
	assert_equal(work.right, edge.bounds.right, "the whole popup, including its shadow, fits");
	assert_equal(990, edge.focus.x, "clamping the popup does not change what the arrow aims at");
	const auto offset = ui::place_bubble({100, 40}, anchor, 8, false, work);
	assert_equal(anchor.left + 8, offset.focus.x, "an explicit arrow offset is relative to the anchor");

	const core::recti secondary{-1280, -240, -780, 100};
	const auto oversized = ui::place_bubble({2400, 1300}, {-810, 75, -780, 105}, -1, true, secondary);
	assert_equal(true, oversized.bounds == secondary, "oversized content stays on the anchor's monitor");
	const auto across = ui::place_bubble({100, 40}, {100, 150, 410, 180}, -1, true, {0, 0, 500, 400});
	assert_equal(150, across.bounds.bottom, "uses the room above rather than covering the anchor");
}

// The bubble draws in a layered popup the window layer makes once, shown where place_bubble puts it with
// its content laid out in the middle, and hidden again.
static void should_show_a_bubble_in_its_popup_and_hide_it()
{
	test_bubble_host host;
	const auto bubble = ui::create_drawn_bubble(host.ops());
	auto content1 = std::make_unique<fixed_content>();
	auto* const c1 = content1.get();
	const core::recti anchor{400, 400, 440, 420};

	assert_equal(false, bubble->is_visible(), "a bubble starts hidden");
	bubble->show(std::move(content1), anchor, -1, 300, false);
	assert_equal(true, host.popup && host.popup->visible, "showing it shows its popup");
	assert_equal(true, host.popup->bounds == ui::place_bubble(c1->extent, anchor, -1, false, host.work).bounds,
	             "where place_bubble puts it");
	assert_equal(true, c1->laid_out == core::center_rect(c1->extent, host.popup->bounds.extent()),
	             "with its content laid out in the middle");
	assert_equal(true, bubble->is_visible(), "so the bubble is visible");

	bubble->show(std::make_unique<fixed_content>(), {100, 400, 140, 420}, -1, 300, false);
	assert_equal(1, host.popups_made, "showing it again moves the same popup");

	host.work = {-300, 0, -100, 120};
	auto content3 = std::make_unique<fixed_content>();
	content3->extent = {1000, 800};
	auto* const c3 = content3.get();
	bubble->show(std::move(content3), {-150, 30, -130, 50}, -1, 600, true);
	assert_equal(true, host.popup->bounds == host.work && c3->laid_out == core::recti(26, 22, 174, 98),
	             "fixed-size content gets the available space instead of being centred offscreen");

	bubble->hide();
	assert_equal(false, bubble->is_visible(), "hiding it hides the popup");
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Painting
///////////////////////////////////////////////////////////////////////////////////////////////////

// Every control draws into the software canvas, more than a flat fill, and only inside its bounds.
static void should_draw_every_control_into_the_software_canvas()
{
	constexpr core::sizei extent{400, 320};
	ui::style::install({});
	const auto target = render::create_memory_present_target();
	const auto ctx = render::create_software_draw_context(render::create_text_engine(render::default_font_size), target,
	                                                      render::default_font_size);
	ctx->colors = {0x00202020, 0x00f0f0f0, 0x00c08040};

	test_host host;
	host.metrics = ctx.get();

	const auto button = host.create_button(icon_index{}, "Press", {}, {}, true);
	const auto check = host.create_check_button(true, "Check", false, {}, ui::radio_group_default);
	const auto slider = host.create_slider(0, 10, {});
	const auto edit = host.create_edit({}, "Typed text", {});
	const auto date = host.create_date_time_control(core::date_t(2025, 8, 16, 0, 0, 0), {}, false);
	const auto run = std::make_shared<ui::command>();
	run->toolbar_text = "Run";
	run->checked = true;
	const auto toolbar = host.create_toolbar({}, {run});

	const std::vector<std::pair<ui::control*, core::recti>> placed = {
		{button, {10, 10, 190, 50}}, {check, {10, 60, 190, 90}},  {slider, {10, 100, 190, 130}},
		{edit, {10, 140, 190, 170}}, {date, {10, 180, 190, 210}}, {toolbar, {10, 220, 190, 260}},
	};

	for (const auto& [c, r] : placed) host.place(c, r, true);
	edit->focus();
	slider->value(5);

	ctx->begin_draw(extent, render::default_font_size, {});
	ctx->clear(core::color(0x00202020, 1.0f));
	host.paint(*ctx);
	ctx->render();

	const auto buffer = target->acquire_buffer(extent);
	const auto pixel = [&buffer](const int x, const int y)
	{
		const auto* const p = buffer.bits + y * buffer.stride + x * 4;
		return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16;
	};

	const auto background = pixel(300, 300);
	const char* const names[] = {"button", "check", "slider", "edit", "date", "toolbar"};
	auto index = 0;

	for (const auto& [c, r] : placed)
	{
		std::set<uint32_t> colours;
		auto painted = 0;

		for (auto y = r.top; y < r.bottom; ++y)
		{
			for (auto x = r.left; x < r.right; ++x)
			{
				const auto p = pixel(x, y);
				colours.insert(p);
				if (p != background) ++painted;
			}
		}

		const std::string name = names[index++];
		assert_equal(true, painted > 0, name + " draws");
		assert_equal(true, colours.size() > 1, name + " draws more than a flat fill");
	}

	auto outside = 0;
	for (auto y = 0; y < extent.cy; ++y)
	{
		for (auto x = 200; x < extent.cx; ++x)
			if (pixel(x, y) != background) ++outside;
	}
	assert_equal(0, outside, "and nothing draws outside its bounds");
}

// A slider's handle is seen whatever panel the slider is on. The idle handle was a fixed shade that
// matched the dialog background, so the edit view's sliders showed no handle until one had the focus.
static void should_draw_the_slider_handle_apart_from_the_panel_it_is_on()
{
	ui::style::install({});
	// The panels the application puts sliders on: dialogs and the edit view, the bars, groups and views.
	const render::color_style panels[] = {
		{ui::style::colors.dialog_background, ui::style::colors.dialog_text,
	     ui::style::colors.dialog_selected_background},
		{ui::style::colors.toolbar_background, ui::style::colors.view_text, ui::style::colors.view_selected_background},
		{ui::style::colors.group_background, ui::style::colors.view_text, ui::style::colors.view_selected_background},
		{ui::style::colors.view_background, ui::style::colors.view_text, ui::style::colors.view_selected_background},
	};

	for (const auto& colors : panels)
	{
		test_host host;
		painted_canvas canvas(host, {200, 40}, colors);
		const auto slider = host.create_slider(0, 10, {});
		host.place(slider, {0, 0, 200, 40}, true);
		slider->value(5);
		canvas.paint(host);

		const auto background = painted_canvas::rgb(colors.background);
		assert_equal(true, channel_distance(canvas.pixel(100, 20), background) >= 0x30,
		             "the idle handle stands out from the panel");
		assert_equal(true, channel_distance(canvas.pixel(100, 20), canvas.pixel(30, 20)) >= 0x30,
		             "and from the track it slides along");
	}
}

// An edit shows its selection only while it has the focus, and is drawn again when it loses it. Tab
// selects all of an edit's text, and the edit Tab left kept showing it in the focus colour.
static void should_hide_the_selection_of_an_edit_that_loses_the_focus()
{
	test_host host;
	painted_canvas canvas(host, {200, 80}, {0x00202020, 0x00f0f0f0, 0x00c08040});
	const auto first = host.create_edit({}, "Typed text", {});
	const auto second = host.create_edit({}, "Other", {});
	host.place(first, {0, 0, 200, 30}, true);
	host.place(second, {0, 40, 200, 70}, true);
	const auto selection = painted_canvas::rgb(ui::style::colors.dialog_selected_background);

	host.take_keyboard_focus();
	host.input->focus_first();
	canvas.paint(host);
	assert_equal(true, canvas.count({0, 0, 200, 30}, selection) > 50, "the focused edit shows its text selected");

	host.invalidated.clear();
	host.key(platform::key::tab);
	const auto drawn_again = [&host](const core::recti bounds)
	{
		return std::ranges::any_of(host.invalidated, [bounds](const core::recti& r) { return r == bounds; });
	};
	assert_equal(true, drawn_again({0, 0, 200, 30}), "the edit Tab left is drawn again");
	canvas.paint(host);
	assert_equal(0, canvas.count({0, 0, 200, 30}, selection), "the edit Tab left shows nothing in the focus colour");
	assert_equal(true, canvas.count({0, 40, 200, 70}, selection) > 50, "and the one it reached does");

	host.invalidated.clear();
	host.lose_keyboard_focus();
	assert_equal(true, drawn_again({0, 40, 200, 70}), "as is one whose window lost the keyboard");
	canvas.paint(host);
	assert_equal(0, canvas.count({0, 40, 200, 70}, selection), "nor does one whose window lost the keyboard");
}

// Drawing a multi-line edit leaves its text where the wheel scrolled it, the caret out of view, until typing brings
// the caret back. An edit with the focus was scrolled back to its caret each time it was drawn.
static void should_leave_a_multi_line_edit_where_the_wheel_scrolled_it()
{
	test_host host;
	painted_canvas canvas(host, {200, 140}, {0x00202020, 0x00f0f0f0, 0x00c08040});
	ui::edit_styles styles;
	styles.multi_line = true;
	const auto edit = host.create_edit(styles, "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12", {});
	host.place(edit, {0, 0, 200, 100}, true);
	edit->focus();
	canvas.paint(host);
	const auto top = [&edit]
	{
		return ui::probe_edit_range_bounds(edit, 0, 1).top;
	};
	const auto first = top();

	assert_equal(true, host.input->wheel({.loc = {50, 50}, .delta = -120}),
	             "the wheel scrolls the edit with the focus");
	const auto scrolled = top();
	assert_equal(true, scrolled < first, "its text moving up from the caret");
	canvas.paint(host);
	assert_equal(scrolled, top(), "and drawing it leaves it there");
	host.type("x");
	assert_equal(first, top(), "until typing brings the caret back into view");
}

// An application's own palette replaces the one the platform installed, whole.
static void should_install_an_applications_own_palette()
{
	const auto installed = ui::style::colors;
	auto own = installed;
	own.menu_background = installed.menu_background ^ 0x00ffffffu;
	own.toolbar_background = installed.toolbar_background ^ 0x00ffffffu;

	ui::style::set_palette(own);
	const auto menu = ui::style::colors.menu_background;
	const auto toolbar = ui::style::colors.toolbar_background;
	ui::style::set_palette(installed);

	assert_equal(own.menu_background, menu, "the menu background is the application's");
	assert_equal(own.toolbar_background, toolbar, "and so is the toolbar's");
	assert_equal(installed.menu_background, ui::style::colors.menu_background, "until it puts the first back");
}

// An edit's field is the palette's as it is drawn, so an application that installs another - light to dark - changes
// the fields it has already made. An edit kept the field it was made with, and under a dark palette showed its white
// text on it.
static void should_draw_an_edits_field_in_the_palette_installed_after_it()
{
	test_host host;
	painted_canvas canvas(host, {200, 40}, {0x00808080, 0x00f0f0f0, 0x00c08040});
	const auto installed = ui::style::colors;
	const auto edit = host.create_edit({}, {}, {});
	host.place(edit, {0, 0, 200, 30}, true);

	auto dark = installed;
	dark.edit_background = ui::style::dark_edit_background;
	dark.edit_text = ui::style::dark_edit_text;
	ui::style::set_palette(dark);
	canvas.paint(host);
	const auto dark_field = canvas.pixel(100, 15);

	ui::style::set_palette(installed);
	canvas.paint(host);
	const auto installed_field = canvas.pixel(100, 15);

	constexpr core::color32 pinned = 0x00336699;
	edit->set_background(pinned);
	ui::style::set_palette(dark);
	canvas.paint(host);
	const auto pinned_field = canvas.pixel(100, 15);
	ui::style::set_palette(installed);

	assert_equal(painted_canvas::rgb(ui::style::dark_edit_background), dark_field,
	             "an edit made under one palette draws its field in the one installed after it");
	assert_equal(painted_canvas::rgb(installed.edit_background), installed_field,
	             "and in the first again once that is back");
	assert_equal(painted_canvas::rgb(pinned), pinned_field, "while a colour the application pins stays");
}

static void should_draw_ime_composition_preedit_in_edit_without_mutating_text()
{
	test_host host;
	int changed_calls = 0;
	auto* const edit_ptr = host.create_edit({}, "hi", [&](const std::string&) { ++changed_calls; });
	edit_ptr->bounds = {0, 0, 240, 32};
	host.input->layout();
	host.input->keyboard_focus(true);
	host.input->focus(edit_ptr, false);

	assert_equal(true, host.input->text_editing("nihon", 0, 5), "focused edit accepts IME composition preedit");
	assert_equal_strict("hi", edit_ptr->text(), "preedit does not mutate committed text");
	assert_equal(0, changed_calls, "preedit does not fire change callback");

	ui::test::fake_draw_context during({0, 0, 240, 32});
	edit_ptr->paint(during, true);
	assert_equal(true, during.drawn_text().contains("nihon"), "preedit text is drawn inline");

	assert_equal(true, host.input->text_input("日本"), "commit inserts committed UTF-8 text");
	assert_equal_strict("日本hi", edit_ptr->text(), "committed text is inserted at the caret");
	assert_equal(1, changed_calls, "commit fires change callback once");

	ui::test::fake_draw_context after({0, 0, 240, 32});
	edit_ptr->paint(after, true);
	assert_equal(true, !after.drawn_text().contains("nihon"), "commit clears preedit");

	assert_equal(true, host.input->text_editing("temp", 0, 4), "second composition starts");
	host.input->keyboard_focus(false);
	ui::test::fake_draw_context unfocused({0, 0, 240, 32});
	edit_ptr->paint(unfocused, true);
	assert_equal(true, !unfocused.drawn_text().contains("temp"), "losing keyboard clears preedit");
}

void register_render_controls_tests(test_registry& tests)
{
	tests.add("Should install an application's own palette"s, should_install_an_applications_own_palette);
	tests.add("Should draw an edit's field in the palette installed after it"s,
	          should_draw_an_edits_field_in_the_palette_installed_after_it);
	tests.add("Should edit single-line text"s, should_edit_single_line_text);
	tests.add("Should keep line breaks in multi-line text"s, should_keep_line_breaks_in_multi_line_text);
	tests.add("Should edit a segmented date"s, should_edit_a_segmented_date);
	tests.add("Should replace the full trailing spelling word"s, should_replace_the_full_trailing_spelling_word);
	tests.add("Should check edit words against the supplied dictionary"s,
	          should_check_edit_words_against_the_supplied_dictionary);
	tests.add("Should type into the focused edit and report each change"s,
	          should_type_into_the_focused_edit_and_report_each_change);
	tests.add("Should place the caret where it is pressed"s, should_place_the_caret_where_it_is_pressed);
	tests.add("Should keep the selection a focusing press made"s, should_keep_the_selection_a_focusing_press_made);
	tests.add("Should offer keys to the owner first"s, should_offer_keys_to_the_owner_first);
	tests.add("Should select by byte offsets"s, should_select_by_byte_offsets);
	tests.add("Should report line breaks as new lines"s, should_report_line_breaks_as_new_lines);
	tests.add("Should wrap lines and move between them"s, should_wrap_lines_and_move_between_them);
	tests.add("Should hit-test the last trailing spelling character"s,
	          should_hit_test_the_last_trailing_spelling_character);
	tests.add("Should offer spelling suggestions over a misspelled word"s,
	          should_offer_spelling_suggestions_over_a_misspelled_word);
	tests.add("Should show a suggestion's ampersand as it is"s, should_show_a_suggestion_s_ampersand_as_it_is);
	tests.add("Should shape edit text once per change"s, should_shape_edit_text_once_per_change);
	tests.add("Should scroll a list of suggestions to what the keys choose"s,
	          should_scroll_a_list_of_suggestions_to_what_the_keys_choose);
	tests.add("Should list a typed path's folders on a worker"s, should_list_a_typed_path_s_folders_on_a_worker);
	tests.add("Should take the keys of an open list first"s, should_take_the_keys_of_an_open_list_first);
	tests.add("Should complete the word before the caret"s, should_complete_the_word_before_the_caret);
	tests.add("Should scroll a multi-line edit with the wheel and its scrollbar"s,
	          should_scroll_a_multi_line_edit_with_the_wheel_and_its_scrollbar);
	tests.add("Should show the text a multi-line edit is given from its first line"s,
	          should_show_the_text_a_multi_line_edit_is_given_from_its_first_line);
	tests.add("Should end a press whose pointer is taken"s, should_end_a_press_whose_pointer_is_taken);
	tests.add("Should move focus with Tab in creation order"s, should_move_focus_with_tab_in_creation_order);
	tests.add("Should give the focus back only after the application had it"s,
	          should_give_the_focus_back_only_after_the_application_had_it);
	tests.add("Should move the controls with a scrolled window"s, should_move_the_controls_with_a_scrolled_window);
	tests.add("Should press the default button and close on Escape in a dialog"s,
	          should_press_the_default_button_and_close_on_escape_in_a_dialog);
	tests.add("Should press a dialog button with the key its label marks"s,
	          should_press_a_dialog_button_with_the_key_its_label_marks);
	tests.add("Should mark a letter inside a word by Windows' rule"s,
	          should_mark_a_letter_inside_a_word_by_windows_rule);
	tests.add("Should centre a short push button's name"s, should_centre_a_short_push_button_s_name);
	tests.add("Should check one radio button in its group"s, should_check_one_radio_button_in_its_group);
	tests.add("Should report slider changes while dragging and once released"s,
	          should_report_slider_changes_while_dragging_and_once_released);
	tests.add("Should invoke a toolbar command on a release over its button"s,
	          should_invoke_a_toolbar_command_on_a_release_over_its_button);
	tests.add("Should light a toolbar's button only while it has the keyboard"s,
	          should_light_a_toolbar_s_button_only_while_it_has_the_keyboard);
	tests.add("Should measure a toolbar's text before a frame finds it"s,
	          should_measure_a_toolbar_s_text_before_a_frame_finds_it);
	tests.add("Should describe a toolbar's buttons where they show"s,
	          should_describe_a_toolbar_s_buttons_where_they_show);
	tests.add("Should tell the application of each control used"s, should_tell_the_application_of_each_control_used);
	tests.add("Should invoke the maximize caption button only on a release over its press"s,
	          should_invoke_the_maximize_caption_button_only_on_a_release_over_its_press);
	tests.add("Should answer as the caption button only for maximize"s,
	          should_answer_as_the_caption_button_only_for_maximize);
	tests.add("Should step and type a date field"s, should_step_and_type_a_date_field);
	tests.add("Should set a date field from code"s, should_set_a_date_field_from_code);
	tests.add("Should choose a menu command with the keyboard"s, should_choose_a_menu_command_with_the_keyboard);
	tests.add("Should tell an open menu from the command it runs"s, should_tell_an_open_menu_from_the_command_it_runs);
	tests.add("Should open a menu beside its button and inside the display"s,
	          should_open_a_menu_beside_its_button_and_inside_the_display);
	tests.add("Should open the submenu of the next item the pointer rests on"s,
	          should_open_the_submenu_of_the_next_item_the_pointer_rests_on);
	tests.add("Should draw the caption glyphs a size down"s, should_draw_the_caption_glyphs_a_size_down);
	tests.add("Should choose from a row of buttons in a menu"s, should_choose_from_a_row_of_buttons_in_a_menu);
	tests.add("Should draw a row of buttons as a command bar does"s,
	          should_draw_a_row_of_buttons_as_a_command_bar_does);
	tests.add("Should show a row button's tooltip once the pointer rests"s,
	          should_show_a_row_button_s_tooltip_once_the_pointer_rests);
	tests.add("Should say why a menu item is dimmed"s, should_say_why_a_menu_item_is_dimmed);
	tests.add("Should choose a menu item by its marked letter"s, should_choose_a_menu_item_by_its_marked_letter);
	tests.add("Should show content in a menu without choosing it"s, should_show_content_in_a_menu_without_choosing_it);
	tests.add("Should describe an open menu where its popups show it"s,
	          should_describe_an_open_menu_where_its_popups_show_it);
	tests.add("Should lay out controls as elements"s, should_lay_out_controls_as_elements);
	tests.add("Should make controls apart from any window"s, should_make_controls_apart_from_any_window);
	tests.add("Should disable the controls a disabled element holds"s,
	          should_disable_the_controls_a_disabled_element_holds);
	tests.add("Should tab in the order of the tree"s, should_tab_in_the_order_of_the_tree);
	tests.add("Should give the keyboard back to the frame when its control goes"s,
	          should_give_the_keyboard_back_to_the_frame_when_its_control_goes);
	tests.add("Should survive control destruction inside focus callbacks"s,
	          should_survive_control_destruction_inside_focus_callbacks);
	tests.add("Should give the keyboard back to the frame when its control is disabled"s,
	          should_give_the_keyboard_back_to_the_frame_when_its_control_is_disabled);
	tests.add("Should give the frame the keyboard from its control"s,
	          should_give_the_frame_the_keyboard_from_its_control);
	tests.add("Should place a bubble beside what it points at"s, should_place_a_bubble_beside_what_it_points_at);
	tests.add("Should show a bubble in its popup and hide it"s, should_show_a_bubble_in_its_popup_and_hide_it);
	tests.add("Should draw every control into the software canvas"s,
	          should_draw_every_control_into_the_software_canvas);
	tests.add("Should draw the slider handle apart from the panel it is on"s,
	          should_draw_the_slider_handle_apart_from_the_panel_it_is_on);
	tests.add("Should hide the selection of an edit that loses the focus"s,
	          should_hide_the_selection_of_an_edit_that_loses_the_focus);
	tests.add("Should leave a multi-line edit where the wheel scrolled it"s,
	          should_leave_a_multi_line_edit_where_the_wheel_scrolled_it);
	tests.add("Should draw IME composition preedit in edit without mutating text"s,
	          should_draw_ime_composition_preedit_in_edit_without_mutating_text);
}
