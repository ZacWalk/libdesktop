// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Headless render, host, window and clipboard fakes for UI model tests.

#pragma once

#include "libdesktop/ui/app.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/text/clipboard.h"
#include "libdesktop/ui/text/view_host.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ui::test
{
	struct grid_metrics;

	// Lightweight text_layout backed by grid_metrics so ui::text_element / link_element measure and record text in
	// headless fake/recording contexts.
	class fake_text_layout final : public render::text_layout
	{
	public:
		int char_width = 8;
		int char_height = 16;
		render::font_face font = render::font_face::dialog;
		std::string text;
		render::text_style style = render::text_style::single_line;

		fake_text_layout(const int cw, const int ch, const render::font_face f) noexcept :
			render::text_layout(render::resource_backend::recording), char_width(cw), char_height(ch), font(f)
		{
		}

		void update(const std::string_view value, const render::text_style s) override
		{
			text.assign(value);
			style = s;
		}

		core::sizei measure_text(const int cx, const int /*cy*/) override
		{
			int count = 0;
			int lines = 1;
			int cur = 0;
			int maxLine = 0;
			const std::string_view sv(text);
			for (auto it = sv.begin(); it != sv.end();)
			{
				const auto before = it;
				const auto ch = core::pop_utf8_char(it, sv.end());
				if (it == before) break;
				if (ch == '\n')
				{
					maxLine = (std::max)(maxLine, cur);
					cur = 0;
					++lines;
				}
				else
				{
					++cur;
					++count;
				}
			}
			maxLine = (std::max)(maxLine, cur);
			const int rawW = maxLine * char_width;
			const bool multi = style == render::text_style::multiline || style == render::text_style::multiline_center;
			if (multi && cx > 0 && rawW > cx)
			{
				const int perLine = (std::max)(1, cx / (std::max)(1, char_width));
				const int wrapped = (std::max)(lines, (count + perLine - 1) / perLine);
				return {cx, wrapped * char_height};
			}
			return {cx > 0 ? (std::min)(rawW, cx) : rawW, lines * char_height};
		}

		std::vector<int> offset_xs(const std::span<const size_t> utf8_offsets, const int /*cx*/,
		                           const int /*cy*/) override
		{
			std::vector<int> xs;
			xs.reserve(utf8_offsets.size());
			const std::string_view sv(text);
			for (const auto off : utf8_offsets)
			{
				const auto capped = (std::min)(off, sv.size());
				int cp = 0;
				for (auto it = sv.begin(), end = sv.begin() + static_cast<std::ptrdiff_t>(capped); it < end;)
				{
					const auto before = it;
					(void)core::pop_utf8_char(it, end);
					if (it == before) break;
					++cp;
				}
				xs.push_back(cp * char_width);
			}
			return xs;
		}
	};

	// A fixed character cell keeps layout tests independent of the installed font.
	struct grid_metrics
	{
		int char_width = 8;
		int char_height = 16;

		[[nodiscard]] static int codepoint_count(const std::string_view text)
		{
			int count = 0;
			for (auto it = text.begin(); it != text.end();)
			{
				const auto before = it;
				(void)core::pop_utf8_char(it, text.end());
				if (it == before) break;
				++count;
			}
			return count;
		}

		[[nodiscard]] core::sizei measure(const std::string_view text) const
		{
			return {codepoint_count(text) * char_width, char_height};
		}

		core::sizei measure_text(const std::string_view text, render::font_face, render::text_style, int, int = 0) const
		{
			return measure(text);
		}
		int text_line_height(render::font_face) const { return char_height; }
		int text_baseline(render::font_face) const { return core::mul_div(char_height, 4, 5); }
		render::text_layout_ptr create_text_layout(const render::font_face font) const
		{
			return std::make_shared<fake_text_layout>(char_width, char_height, font);
		}
	};

	class fake_measure_context : public render::measure_context
	{
	public:
		grid_metrics metrics;

		fake_measure_context() { bind_measure(metrics); }
		explicit fake_measure_context(const grid_metrics m) : metrics(m) { bind_measure(metrics); }

		core::sizei measure_text(const std::string_view text, render::font_face, render::text_style, int, int = 0) const
		{
			return metrics.measure(text);
		}

		[[nodiscard]] core::sizei measure_text(const std::string_view text, render::font_face) const
		{
			return metrics.measure(text);
		}

		[[nodiscard]] core::sizei measure_char(render::font_face) const
		{
			return {metrics.char_width, metrics.char_height};
		}

		[[nodiscard]] int text_line_height(render::font_face) const { return metrics.char_height; }
		[[nodiscard]] int text_baseline(render::font_face) const { return core::mul_div(metrics.char_height, 4, 5); }
		render::text_layout_ptr create_text_layout(const render::font_face font) const
		{
			return metrics.create_text_layout(font);
		}
	};

	// Records drawing instead of requiring a window or graphics device.
	class fake_draw_context : public render::draw_context
	{
	public:
		struct text_draw
		{
			int x = 0;
			int y = 0;
			std::string text;
			core::color color;
			core::color background;
			core::recti clip;
			render::font_face font = render::font_face::dialog;
		};

		struct rect_fill
		{
			core::recti rect;
			core::color color;
		};

		struct line_draw
		{
			core::pointd a;
			core::pointd b;
			core::color color;
			double width = 1.0;
		};

		struct polyline_draw
		{
			std::vector<core::pointd> points;
			core::color color;
			double width = 1.0;
		};

		struct ellipse_draw
		{
			core::recti bounds;
			core::color color;
			double width = 1.0;
			bool filled = false;
		};

		struct polygon_draw
		{
			std::vector<core::pointd> points;
			render::polygon_style style;
		};

		grid_metrics metrics;
		std::vector<text_draw> texts;
		std::vector<rect_fill> fills;
		std::vector<line_draw> lines;
		std::vector<polyline_draw> polylines;
		std::vector<ellipse_draw> ellipses;
		std::vector<polygon_draw> polygons;

		fake_draw_context() : fake_draw_context(core::recti(0, 0, 1024, 768)) {}
		explicit fake_draw_context(const core::recti clip)
		{
			reset_clip(clip);
			bind_measure(metrics);
			set_command_observer(this, &fake_draw_context::observe_command);
		}

		void reset()
		{
			texts.clear();
			fills.clear();
			lines.clear();
			polylines.clear();
			ellipses.clear();
			polygons.clear();
			clear_commands();
			_clip_stack.clear();
		}

		[[nodiscard]] std::string drawn_text() const
		{
			std::string result;
			for (const auto& text : texts) result += text.text;
			return result;
		}

		core::sizei measure_text(const std::string_view text, render::font_face, render::text_style, int, int = 0) const
		{
			return metrics.measure(text);
		}
		core::sizei measure_text(const std::string_view text, render::font_face) const { return metrics.measure(text); }
		core::sizei measure_char(render::font_face) const { return {metrics.char_width, metrics.char_height}; }
		int text_line_height(render::font_face) const { return metrics.char_height; }
		int text_baseline(render::font_face) const { return core::mul_div(metrics.char_height, 4, 5); }
		render::text_layout_ptr create_text_layout(const render::font_face font) const
		{
			return metrics.create_text_layout(font);
		}

	protected:
		void record_base_command(const render::draw_list& list, const size_t index)
		{
			const auto& cmd = list.cmds[index];
			switch (cmd.op)
			{
			case render::draw_op::clear:
			case render::draw_op::rounded_rect:
			case render::draw_op::fill_rect: fills.push_back({cmd.p.shape.rect, cmd.p.shape.color}); break;
			case render::draw_op::polygon:
			{
				const auto pts = list.points_of(cmd.p.polygon.first, cmd.p.polygon.count);
				polygons.push_back({std::vector<core::pointd>(pts.begin(), pts.end()),
				                    list.polygon_styles[cmd.p.polygon.style_index]});
				break;
			}
			case render::draw_op::text:
			case render::draw_op::text_highlights:
				texts.push_back({cmd.p.text.bounds.left, cmd.p.text.bounds.top, std::string(list.text_of(cmd)),
				                 cmd.p.text.color, cmd.p.text.bg, cmd.p.text.bounds, cmd.font});
				break;
			case render::draw_op::text_layout:
			{
				std::string layoutText;
				auto font = render::font_face::dialog;
				if (cmd.p.layout.layout_index < list.text_layouts.size())
				{
					if (const auto* fake =
					        dynamic_cast<const fake_text_layout*>(list.text_layouts[cmd.p.layout.layout_index].get()))
					{
						layoutText = fake->text;
						font = fake->font;
					}
				}
				texts.push_back({cmd.p.layout.bounds.left, cmd.p.layout.bounds.top, std::move(layoutText),
				                 cmd.p.layout.color, cmd.p.layout.bg, cmd.p.layout.bounds, font});
				break;
			}
			case render::draw_op::border:
				fills.push_back({cmd.p.border.outside, cmd.p.border.c_outside});
				fills.push_back({cmd.p.border.inside, cmd.p.border.c_inside});
				break;
			case render::draw_op::line:
				lines.push_back({cmd.p.line.a, cmd.p.line.b, cmd.p.line.color, cmd.p.line.width});
				break;
			case render::draw_op::polyline:
			{
				const auto pts = list.points_of(cmd.p.polyline.first, cmd.p.polyline.count);
				polylines.push_back(
					{std::vector<core::pointd>(pts.begin(), pts.end()), cmd.p.polyline.color, cmd.p.polyline.width});
				break;
			}
			case render::draw_op::ellipse:
				ellipses.push_back({cmd.p.shape.rect, cmd.p.shape.color, cmd.p.shape.extra, false});
				break;
			case render::draw_op::fill_ellipse:
				ellipses.push_back({cmd.p.shape.rect, cmd.p.shape.color, 0.0, true});
				break;
			default: break;
			}
		}

	private:
		static void observe_command(void* state, const render::draw_list& list, const size_t index)
		{
			static_cast<fake_draw_context*>(state)->record_base_command(list, index);
		}
	};

	// A texture that keeps what it was last given, for a test of what reaches the screen.
	class recording_texture final : public render::texture
	{
	public:
		recording_texture() noexcept : render::texture(render::resource_backend::recording) {}
		core::const_surface_ptr surface;
		int updates = 0;

		render::texture_update_result update(const render::video_frame_ptr&) override
		{
			return render::texture_update_result::failed;
		}

		render::texture_update_result update(const core::const_surface_ptr& value) override
		{
			if (!value || value->empty()) return render::texture_update_result::failed;
			const auto created = !surface || value->dimensions() != _dimensions;
			surface = value;
			_dimensions = value->dimensions();
			_format = value->format();
			_orientation = value->orientation();
			++updates;
			return created ? render::texture_update_result::tex_created : render::texture_update_result::tex_updated;
		}

		render::texture_update_result update(const core::sizei dims, const core::pixel_format format,
		                                     const core::orientation orientation, const uint8_t* pixels,
		                                     const size_t stride, const size_t size) override
		{
			const auto created = dims != _dimensions;
			surface.reset();
			if (pixels && !dims.is_empty() && format == core::pixel_format::bgra8)
			{
				const auto width = static_cast<size_t>(dims.cx) * sizeof(core::color32);
				if (stride < width || size / stride < static_cast<size_t>(dims.cy))
					return render::texture_update_result::failed;
				auto copy = std::make_shared<core::surface>();
				auto* const destination = copy->alloc(dims, format, orientation);
				if (!destination) return render::texture_update_result::failed;
				for (auto y = 0; y < dims.cy; ++y)
					std::copy_n(pixels + y * stride, width, destination + y * copy->stride());
				surface = std::move(copy);
			}
			_dimensions = dims;
			_format = format;
			_orientation = orientation;
			++updates;
			return created ? render::texture_update_result::tex_created : render::texture_update_result::tex_updated;
		}

		bool is_valid() const override { return _dimensions.cx > 0; }
	};

	// A draw context that makes recording textures and keeps each texture drawn and where.
	class recording_draw_context : public fake_draw_context
	{
	public:
		struct texture_draw
		{
			std::shared_ptr<recording_texture> texture;
			core::recti bounds;
		};

		std::vector<texture_draw> textures;

		recording_draw_context() { init_recording(); }
		explicit recording_draw_context(const core::recti clip) : fake_draw_context(clip) { init_recording(); }

	protected:
		void record_texture_command(const render::draw_list& list, const size_t index)
		{
			record_base_command(list, index);
			const auto& cmd = list.cmds[index];
			if (cmd.op == render::draw_op::texture_rect)
			{
				textures.push_back({render::resource_cast<recording_texture, render::resource_backend::recording>(
										list.textures[cmd.p.tex.tex_index]),
				                    cmd.p.tex.dst});
			}
		}

	private:
		struct texture_factory
		{
			render::texture_ptr create_texture() const { return std::make_shared<recording_texture>(); }
		};

		texture_factory _factory;

		void init_recording()
		{
			bind_resources(_factory);
			set_command_observer(this, &recording_draw_context::observe_recording);
		}

		static void observe_recording(void* state, const render::draw_list& list, const size_t index)
		{
			static_cast<recording_draw_context*>(state)->record_texture_command(list, index);
		}
	};

	class recording_view_host : public view_host
	{
	public:
		struct line_range
		{
			int start = 0;
			int end = 0;
		};

		std::vector<line_range> invalidated;
		std::vector<line_range> changed;
		std::vector<std::pair<int, int>> count_changes;
		std::vector<text_location> ensured;
		int invalidate_view_count = 0;
		int invalidate_layout_count = 0;
		int invalidate_caret_count = 0;
		int invalidate_scrollbar_count = 0;
		int invalidate_status_count = 0;

		void reset()
		{
			invalidated.clear();
			changed.clear();
			count_changes.clear();
			ensured.clear();
			invalidate_view_count = 0;
			invalidate_layout_count = 0;
			invalidate_caret_count = 0;
			invalidate_scrollbar_count = 0;
			invalidate_status_count = 0;
		}

		void invalidate_lines(const int start, const int end) override { invalidated.push_back({start, end}); }
		void lines_changed(const int start, const int end) override { changed.push_back({start, end}); }
		void line_count_changed(const int at, const int delta) override { count_changes.emplace_back(at, delta); }
		void ensure_visible(const text_location& pt) override { ensured.push_back(pt); }
		void invalidate_view() override { ++invalidate_view_count; }
		void invalidate_layout() override { ++invalidate_layout_count; }
		void invalidate_caret() override { ++invalidate_caret_count; }
		void invalidate_scrollbar() override { ++invalidate_scrollbar_count; }
		void invalidate_status() override { ++invalidate_status_count; }
	};

	// What a window gives a control, recording what the control asks of it. It offers no tree of elements, so an
	// input manager over it finds no controls: a test that gives controls keys, text or the pointer through an input
	// manager uses fake_window, which lays out and offers a tree.
	class fake_control_host final
	{
	public:
		fake_measure_context measure_context;
		bool focused = false;
		bool focus = false;
		int focus_count = 0;
		bool captured = false;
		bool capture = false;
		int capture_count = 0;
		platform::cursor cursor = platform::cursor::normal;
		core::pointi screen_origin;
		std::vector<core::recti> invalidated;
		std::vector<core::recti> invalidations;
		bool text_input_active = false;
		bool text_input_enabled = false;
		core::recti text_input_caret;
		core::recti caret;
		bool caret_timer_active = false;
		bool caret_timer_on = false;
		std::chrono::milliseconds caret_timer_interval{};
		std::chrono::milliseconds caret_interval{};
		core::recti tracked_menu_bounds;
		std::vector<command_ptr> tracked_menu;
		std::vector<command_ptr> last_menu;
		bool closed = false;
		bool close_cancel = false;
		bool dialog = false;

		void reset()
		{
			focused = focus = false;
			focus_count = 0;
			captured = capture = false;
			capture_count = 0;
			invalidated.clear();
			invalidations.clear();
			tracked_menu.clear();
			last_menu.clear();
			text_input_active = text_input_enabled = false;
			caret_timer_active = caret_timer_on = false;
			closed = false;
			close_cancel = false;
		}

		render::measure_context* measure() { return &measure_context; }
		void invalidate(const core::recti bounds)
		{
			invalidated.push_back(bounds);
			invalidations.push_back(bounds);
		}
		bool has_keyboard_focus() const { return focused || focus; }
		void take_keyboard_focus()
		{
			focused = focus = true;
			++focus_count;
		}
		void capture_pointer(const bool value)
		{
			captured = capture = value;
			++capture_count;
		}
		void set_cursor(const platform::cursor value) { cursor = value; }
		core::pointi client_to_screen(const core::pointi loc) const
		{
			return {loc.x + screen_origin.x, loc.y + screen_origin.y};
		}
		void track_menu(const core::recti bounds, const std::vector<command_ptr>& commands)
		{
			tracked_menu_bounds = bounds;
			tracked_menu = commands;
			last_menu = commands;
		}
		frame_ptr create_popup(frame_host&, const render::color_style&) { return nullptr; }
		frame_host* listener() const { return nullptr; }
		void text_input(const bool active, const core::recti caret_bounds)
		{
			text_input_active = text_input_enabled = active;
			text_input_caret = caret = caret_bounds;
		}
		void caret_timer(const bool on, const std::chrono::milliseconds interval)
		{
			caret_timer_active = caret_timer_on = on;
			caret_timer_interval = caret_interval = interval;
		}
		bool is_dialog() const { return dialog; }
		void close(const bool cancel)
		{
			closed = true;
			close_cancel = cancel;
		}
	};

	class fake_clipboard final : public text_clipboard
	{
	public:
		std::string clipboard;
		bool writable = true;
		bool readable = true;

		fake_clipboard() noexcept :
			text_clipboard(this,
		                   [](void* const state, const std::string_view value)
		{
			auto& self = *static_cast<fake_clipboard*>(state);
			if (!self.writable) return false;
			self.clipboard.assign(value);
			return true;
		}, [](void* const state) -> std::optional<std::string>
		{
			const auto& self = *static_cast<const fake_clipboard*>(state);
			if (!self.readable) return std::nullopt;
			return self.clipboard;
		})
		{
		}
	};

	// A window with none behind it, for a test of what an application composes: it lays a tree out at its extent,
	// finds the controls in it as a frame finds them, and gives them the pointer, the wheel and the keys a frame gives
	// them. A control that asks for a layout has one, and a menu one drops down is kept, its commands for the test to
	// choose from.
	class fake_window final
	{
		class tree_host final : public frame_host
		{
		public:
			element_ptr owned_root;
			element* root = nullptr;

			void on_window_layout(render::measure_context&, core::sizei, bool) override {}
			void on_window_paint(render::draw_context&) override {}

			void visit_elements(core::function_ref<void(element&, core::pointi)> visit) override
			{
				if (root) visit(*root, {});
			}
		};

		mutable tree_host _tree;

	public:
		fake_measure_context measure_context;
		input_manager_ptr input = std::make_unique<input_manager>(*this);
		core::sizei extent;
		bool keyboard = false;
		int layouts = 0;
		std::vector<core::recti> invalidated;
		std::vector<std::vector<command_ptr>> menus;

		explicit fake_window(element_ptr tree_root, const core::sizei window_extent = {640, 480}) :
			extent(window_extent)
		{
			_tree.owned_root = std::move(tree_root);
			_tree.root = _tree.owned_root.get();
			layout();
		}

		explicit fake_window(element& tree_root, const core::sizei window_extent = {640, 480}) : extent(window_extent)
		{
			_tree.root = &tree_root;
			layout();
		}

		~fake_window() { input->detach(); }

		fake_window(const fake_window&) = delete;
		fake_window& operator=(const fake_window&) = delete;

		[[nodiscard]] element* root() const { return _tree.root; }

		// Lays the tree out at the window's extent, and finds its controls where they now are.
		void layout()
		{
			++layouts;
			if (_tree.root) _tree.root->layout(measure_context, core::recti(extent));
			input->layout();
		}

		// The tree, drawn as a frame draws its host's.
		void paint(render::draw_context& dc) const
		{
			input->refresh();
			if (_tree.root && _tree.root->is_visible()) _tree.root->render(dc, {});
		}

		void click(const core::pointi loc, const platform::key_state keys = {}) const
		{
			input->pointer_down({.loc = loc, .keys = keys});
			input->pointer_up({.loc = loc, .keys = keys});
		}

		void middle_click(const core::pointi loc) const
		{
			input->pointer_down({.loc = loc, .button = platform::pointer_button::middle});
			input->pointer_up({.loc = loc, .button = platform::pointer_button::middle});
		}

		bool wheel(const core::pointi loc, const int delta) const { return input->wheel({.loc = loc, .delta = delta}); }
		bool key(const platform::key key_code, const platform::key_state keys = {}) const
		{
			return input->key_down(key_code, keys);
		}
		bool type(const std::string_view text) const { return input->text_input(text); }

		render::measure_context* measure() { return &measure_context; }
		void invalidate(const core::recti bounds) { invalidated.push_back(bounds); }
		bool has_keyboard_focus() const { return keyboard; }

		void take_keyboard_focus()
		{
			if (keyboard) return;
			keyboard = true;
			input->keyboard_focus(true);
		}

		void capture_pointer(bool) {}
		void set_cursor(platform::cursor) {}
		core::pointi client_to_screen(const core::pointi loc) const { return loc; }
		void track_menu(core::recti, const std::vector<command_ptr>& commands) { menus.push_back(commands); }
		frame_ptr create_popup(frame_host&, const render::color_style&) { return nullptr; }
		frame_host* listener() const { return &_tree; }
		void text_input(bool, core::recti) {}
		void caret_timer(bool, std::chrono::milliseconds) {}
		bool is_dialog() const { return false; }
		void close(bool) {}
		void invalidate_layout() { layout(); }
	};

	// An application that takes nothing itself - no key, no text, no menu - for a test's headless window. Made, as any
	// ui::app is, it installs libdesktop's palette and starts the session's clock: a test with a palette of its own
	// installs it after.
	class fake_app : public app
	{
	public:
		bool init(std::string_view) override { return true; }
		bool wants_gpu() const override { return false; }
		bool key_down(platform::key, platform::key_state) override { return false; }
		bool text_input(std::string_view) override { return false; }
		ui::focus_mode focus_mode() const override { return ui::focus_mode::none; }
		void track_menu(frame&, core::recti, const std::vector<command_ptr>&) override {}
	};

	// What a headless window has been asked, and what it holds: its bounds, whether it shows, is enabled, has the
	// keyboard and fills the screen, the pointer and its cursor, the system commands it was given, the timers running
	// by id, and each invalidation in client pixels - the whole window for an empty one - which a test clears to see
	// what one action invalidates.
	struct headless_record
	{
		core::recti bounds;
		bool visible = false;
		bool enabled = true;
		bool focused = false;
		bool captured = false;
		bool destroyed = false;
		bool full_screen = false;
		bool text_input = false;
		core::recti caret;
		core::pointi pointer;
		platform::cursor cursor = platform::cursor::normal;
		std::string title;
		std::vector<platform::sys_command_type> commands;
		std::vector<core::recti> invalidated;
		std::map<uint32_t, std::chrono::milliseconds> timers;
	};

	// The application's window over a stand-in for the platform's, extent pixels in size, for a test of what an
	// application composes - panes and their hosts - through the frame layer itself. Its layout measures with
	// fake_measure_context's grid. Input arrives with ui::send_pointer, ui::send_key and the rest, or as the system would
	// queue it with ui::post_pointer, ui::post_key and ui::post_focus, which arrive at once, inside the call. Nothing is
	// drawn: what would be is in the record's invalidated. It draws at a scale of 1, and what it opens - a popup, a menu,
	// a bubble, a dialog - is a real window, which a test keeps away from. Closed, it asks the application's can_exit
	// and then quits, as the application's window does, so a test that goes on answers false. host outlives the window,
	// as an application's does.
	window_frame_ptr make_headless_window(app& application, frame_host& host, core::sizei extent,
	                                      const frame_style& style = {});
	// What the headless window holding frame - the window, or a pane in it - has been asked; std::invalid_argument for
	// a frame in no headless window.
	headless_record& record(frame& frame);
	// Ticks each timer running in the headless window holding frame once, as their intervals passing would.
	void fire_timers(frame& frame);
}
