// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Internal frame_impl declaration and shared frame-layer state split across frame.cpp, frame_input.cpp,
// and frame_popups.cpp.

#pragma once

#include "libdesktop/ui.h"
#include "libdesktop/ui/accessibility.h"
#include "libdesktop/ui/bubble.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/menu.h"
#include "libdesktop/ui/pane.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/render/device.h"
#include "libdesktop/render/software.h"

namespace ui::frame_detail
{
	class frame_impl;

	// The frame - a window, or a pane in one - holding the keyboard, the window holding it, and those an agent's press and
	// hover went to, by id: one gone since is passed over.
	extern frame_id keyboard_frame;
	extern frame_id keyboard_window;
	extern frame_id sent_press_window;
	extern frame_id sent_hover_window;
	// The drawn menu whose loop runs now, and the filter its loop takes input through: set by run_menu_loop for as long
	// as the loop runs, which both live in.
	extern ui::menu_session* open_menu;
	extern platform::modal_filter* open_menu_filter;

	constexpr uint32_t frame_timer_id = 0x100u;
	constexpr uint32_t fade_timer_id = 0x101u;
	constexpr uint32_t caret_timer_id = 0x43415254u;
	constexpr uint32_t hidden_standby_timer_id = 0xD1FFu;

	uint32_t allocate_pane_timer_id();
	bool takes_keyboard(platform::window_kind kind);

	// The frame_impl with this id while it lives; null once it has gone, or for a frame of another kind.
	frame_impl* find(frame_id id);
	// Every frame_impl alive, in the order they were made.
	std::vector<frame_impl*> all_frames();

	class frame_impl final : public ui::dialog_frame, public platform::window_events
	{
	public:
		enum class kind
		{
			app,
			dialog,
			popup,
			pane
		};

	private:
		const kind _kind;
		ui::frame_style _style;
		// What it draws for: a window's host, which outlives it; or the pane it is the frame of, which owns it, and whose
		// host is asked of it as it is needed - the pane makes its host after its frame.
		std::variant<std::reference_wrapper<ui::frame_host>, std::reference_wrapper<ui::pane>> _host;
		// The application, for a window; a pane's is its window's.
		std::optional<std::reference_wrapper<ui::app>> _app;
		// For a pane, the frame whose tree holds it, as its last layout found it; for a dialog or a popup, the frame
		// that made it.
		frame_id _parent = 0;

		platform::window_ptr _window;
		render::window_device_ptr _device;
		// What a headless window - a test's stand-in for the platform's - measures with, having no device.
		std::unique_ptr<render::measure_context> _headless_measure;
		core::sizei _extent;
		core::recti _bounds;
		bool _visible = false;
		int _disable_count = 0;
		// A pane whose element, or something holding it, is disabled.
		bool _tree_disabled = false;
		std::string _text;
		platform::cursor _cursor = platform::cursor::normal;
		bool _destroyed = false;
		// Being destroyed by its owner: its host hears nothing more.
		bool _destroying = false;
		bool _minimized = false;

		ui::input_manager_ptr _controls;
		// The panes its last layout placed, so one taken out of the tree since hides.
		std::vector<frame_id> _placed_panes;
		bool _over_controls = false;
		bool _updating_control_cursor = false;
		bool _tracking = false;
		bool _native_focus = false;
		bool _has_focus = false;
		// The frames - this window or panes within it - that hold its keyboard, its pointer since a press or a
		// capture, the pointer's hover, a pan and the caption buttons' input, by id.
		frame_id _focus_frame = 0;
		frame_id _capture_frame = 0;
		frame_id _tracking_frame = 0;
		frame_id _hover_frame = 0;
		frame_id _pan_frame = 0;
		frame_id _caption_input = 0;

		bool _control_text_input = false;
		core::recti _control_caret;
		frame_id _caret_owner = 0;
		// The frame each of its window's timers ticks, by id.
		std::unordered_map<uint32_t, frame_id> _timers;
		uint32_t _timer_id = 0;
		uint32_t _fade_timer_id = 0;
		int _alpha = 255;
		int _alpha_target = 255;
		bool _close_signalled = false;
		ui::close_result _modal_result = ui::close_result::ok;
		platform::accessibility_provider _a11y;

		ui::frame_host& host() const;
		// The host, or null once the frame is being destroyed - a pane's host goes before its frame does.
		ui::frame_host* live_host() const;
		ui::app* app() const;
		// A pane, or a popup: a frame that reports its focus to the frame that holds or made it, and passes its menus up.
		bool is_pane_kind() const { return _kind == kind::pane || _kind == kind::popup; }
		frame_impl* parent() const;
		// The panes in this frame's host's tree, each the frame of a pane, outermost first in the tree's order; those
		// within them are their own.
		std::vector<frame_impl*> panes() const;
		// The dialogs and popups this frame made that still live.
		std::vector<frame_impl*> owned_windows() const;
		frame_impl* native_owner();
		const frame_impl* native_owner() const;
		core::pointi origin_in_native() const;
		core::pointi local_from_native(core::pointi loc) const;
		core::sizei extent() const;
		bool is_shown() const;
		bool is_enabled_here() const;
		bool holds(const frame_impl* frame) const;
		bool refuses_keyboard() const;
		void release_input(bool pointer, bool destroying = false);
		void refocus_later(frame_impl* next);
		render::measure_context* measure_context();
		// What its own window measures with: its device's context, or a headless window's stand-in.
		render::measure_context* own_measure() const;
		frame_impl* focus_target();
		const frame_impl* focus_target() const;
		bool owns_focus() const;
		void update_text_input();
		void sync_popup_scale();
		void update_resize_scale();
		void report_focus(bool has_focus);
		void focus_gained();
		void focus_lost();
		void change_focus(frame_impl* next);
		frame_impl* frame_at(core::pointi loc);
		std::pair<frame_impl*, core::pointi> hit_target(core::pointi loc);
		frame_impl* event_target(core::pointi loc);
		core::pointi target_loc(const frame_impl* target, core::pointi loc) const;
		frame_impl* menu_owner();
		bool is_in_dialog() const;
		void set_cursor_direct(platform::cursor cursor);
		void apply_frame_placement(const ui::input_manager::frame_placement& placement);
		void layout_host(bool minimized);
		void paint_region(render::draw_context& dc, core::pointi origin, core::recti visible);
		void paint_native(render::draw_context_device& dc);
		void stop_timer(uint32_t id);
		void start_timer(uint32_t& slot, uint32_t id, std::chrono::milliseconds interval);
		void fire_timer();
		void tick_untimed_panes();
		void fade_to(bool visible);
		void step_fade();
		void show_app_menu(core::recti bounds, const std::vector<ui::command_ptr>& commands);
		void leave_frame(core::pointi native_loc);
		bool wheel_frame(core::pointi local, int delta, platform::wheel_axis axis, platform::key_state keys);
		void cancel_pointer_capture(bool destroying = false);
		void destroy_owned_windows();
		void collect_shown_windows(std::vector<ui::shown_window>& result) const;
		// Whether the platform would give it input now: its top-level window - the application's, a dialog's or a
		// popup's - is enabled, which a dialog holding the application's window is not.
		bool takes_input() const;
		void take_keyboard_as_if_pressed();
		frame_impl* keyboard_target();
		// The window input at loc, in this frame's client pixels, reaches, and loc in that window's client pixels.
		std::pair<frame_impl*, core::pointi> native_window_at(core::pointi loc);
		frame_impl* top_level_window();
		void activate_as_if_pressed();
		// The frame whose native window this is, among this one and the windows it made.
		frame_impl* find_window(const platform::window* window);
		// Starts drawing in window, made for this frame; a popup takes its scale from parent.
		void attach_window(platform::window_ptr window, platform::window* parent);

	public:
		// A window - the application's, a dialog or a popup - drawing for host.
		frame_impl(ui::frame_host& host, ui::app& app, kind k, const ui::frame_style& style, frame_id parent = 0);
		// The frame of a pane, which owns it.
		frame_impl(ui::pane& pane, const ui::frame_style& style);
		~frame_impl() override;
		void released() noexcept override;
		platform::window* native_window() const;
		ui::input_manager* keyboard_controls() const;
		// The frame a drawn dialog - a file or folder picker, the form dialog - is shown over: the one holding the
		// window the prompt named, else the one holding the keyboard, else the application's latest window; null where
		// there is none.
		static frame_impl* dialog_parent(platform::window* owner);
		// A key let go of while a menu has the keyboard: the application hears it, as it heard the press, and nothing
		// else does.
		void offer_key_up(platform::key key, platform::key_state keys);
		bool initialise_native(const platform::window_options& options);
		// Over a test's stand-in for the platform's window, measuring with measure and drawing nothing.
		void initialise_headless(platform::window_ptr window, std::unique_ptr<render::measure_context> measure);
		// The frame of a pane, placed by the frame whose tree holds it.
		void place_pane(frame_id parent);
		// The pane this is the frame of is going: it gives up the keyboard and the pointer, and its host hears nothing more.
		void detach_pane();
		// Input as its window's events give it, from an agent or a test (ui::send_pointer and the rest); false where
		// the platform would not give it either.
		bool deliver_pointer(platform::pointer_action action, platform::pointer_button button, core::pointi loc,
		                     platform::key_state keys);
		bool deliver_wheel(core::pointi loc, int delta, platform::key_state keys);
		bool deliver_context_menu(core::pointi loc);
		bool deliver_key(platform::key key, platform::key_state keys);
		bool deliver_key_down(platform::key key, platform::key_state keys);
		bool deliver_key_up(platform::key key, platform::key_state keys);
		bool deliver_text(std::string_view utf8);
		bool deliver_text_editing(std::string_view utf8, int start, int length);
		// Input queued on the native window that draws this frame (ui::post_key and the rest): loc in this frame's
		// client pixels.
		bool post_key(platform::key key, bool down, bool repeat) const;
		bool post_pointer(platform::pointer_action action, platform::pointer_button button, core::pointi loc) const;
		bool post_focus(bool focused) const;
		bool hidden_from_desktop() const;
		platform::window* owner_window() const;
		[[nodiscard]] kind frame_kind() const { return _kind; }

		platform::native_window_handle handle() const override;
		void destroy() override;
		void enable(bool enable) override;
		std::string title() const override;
		void title(std::string_view value) override;
		void focus() override;
		bool is_visible() const override;
		bool has_focus() const override;
		core::recti window_bounds() const override;
		void window_bounds(core::recti bounds, bool visible) override;
		void show(bool show) override;
		void options_changed() override;
		void invalidate(core::recti bounds = {}, bool erase = false) override;
		void layout() override;
		void redraw(core::recti bounds = {}) override;
		void redraw_now() override;
		void scroll(int dx, int dy, core::recti bounds) override;
		void track_menu(core::recti bounds, const std::vector<ui::command_ptr>& buttons) override;
		void close(bool cancel = false) override;
		bool is_enabled() const override;
		bool is_maximized() const override;
		bool is_minimized() const override;
		bool is_occluded() const override;
		void set_cursor(platform::cursor cursor) override;
		void reset_graphics() override;
		core::pointi cursor_location() override;
		double scale_factor() const override;
		void sys_command(platform::sys_command_type command) override;
		void full_screen(bool full) override;
		platform::titlebar_insets native_titlebar_insets() const override;
		void focus_first() override;
		ui::control* focused_control() const override;
		ui::dialog_frame_ptr create_dlg(ui::frame_host& host) override;
		ui::frame_ptr create_frame(ui::frame_host& host, const ui::frame_style& style, bool menu);
		ui::frame_ptr create_frame(ui::frame_host& host, const ui::frame_style& style) override;
		ui::bubble_window_ptr create_bubble() override;
		std::vector<ui::shown_window> shown_windows() const override;
		core::surface_ptr capture() const override;
		ui::close_result wait_for_close(std::chrono::milliseconds timeout) override;
		bool is_canceled() const override;
		void position(core::recti bounds) override;
		void save_placement(platform::setting_file_ptr& store) override;

		bool on_event(const platform::window_event& event) override;

		void created(platform::window&);
		void destroyed();
		void size_changed(core::sizei client, bool minimized);
		void paint(core::recti damage);
		void scale_changed(double scale);
		void pointer_move(core::pointi loc, platform::key_state keys);
		void pointer_leave();
		void pointer_down(platform::pointer_button button, core::pointi loc, platform::key_state keys);
		void pointer_up(platform::pointer_button button, core::pointi loc, platform::key_state keys);
		void double_click(platform::pointer_button button, core::pointi loc, platform::key_state keys);
		bool wheel(core::pointi loc, int delta, platform::wheel_axis axis, platform::key_state keys);
		bool pinch(core::pointi loc, int delta, bool begins);
		void pan_start(core::pointi loc);
		void pan(core::pointi start, core::pointi current);
		void pan_end(core::pointi start, core::pointi end);
		bool touch_double_tap(core::pointi loc);
		bool key_down(platform::key key, platform::key_state keys, bool system);
		bool key_up(platform::key key, platform::key_state keys, bool system);
		void text(std::string_view utf8);
		void text_editing(std::string_view utf8, int start, int length);
		void focus_changed(bool has_focus);
		void activated(bool active);
		void close_requested();
		void context_menu(core::pointi screen, bool from_keyboard);
		void cancel_mode();
		void timer(uint32_t id);
		platform::hit_region hit_test(core::pointi loc) override;
		void caption_button(platform::caption_button_action action, core::pointi loc);
		platform::drop_effect drag_over(const platform::clipboard_data& data, platform::key_state keys,
		                                core::pointi loc) override;
		platform::drop_effect drag_drop(platform::clipboard_data& data, platform::key_state keys,
		                                core::pointi loc) override;
		void drag_leave();
		void system_event(platform::os_event_type event);

		render::measure_context* measure();
		bool has_keyboard_focus() const;
		void take_keyboard_focus();
		void capture_pointer(bool capture) override;
		core::pointi client_to_screen(core::pointi loc) const override;
		core::pointi screen_to_client(core::pointi loc) const override;
		core::sizei client_extent() const override;
		std::optional<platform::window_placement> placement() const override;
		void dark_caption(bool dark) override;
		ui::frame_ptr create_popup(ui::frame_host& content, const render::color_style& colors);
		void menu_title_hovered();
		ui::frame_host* listener() const override;
		void keyboard_to_frame();
		void text_input(bool active, core::recti caret);
		void caret_timer(bool on, std::chrono::milliseconds interval);
		bool is_dialog() const;
		bool presents_caption_button() const;
		void invalidate_layout();

		render::measure_context* menu_measure();
		ui::frame_ptr create_menu_popup(ui::frame_host& content, ui::frame* parent);
		core::recti menu_work_area(core::recti bounds);
		void run_menu_loop(ui::menu_session& session);
		ui::frame_ptr create_bubble_popup(ui::frame_host& content);
		render::measure_context* bubble_measure(ui::frame& popup);
		core::recti bubble_work_area(core::recti anchor);

		// Accessibility helpers bound into _a11y (no virtual inheritance).
		std::vector<platform::a11y_node> accessibility_nodes();
		int32_t accessibility_focused_id();
		int32_t accessibility_hit_test(core::pointi screen_point);
		bool accessibility_invoke(int32_t id);
		bool accessibility_set_focus(int32_t id);
		bool accessibility_set_value(int32_t id, std::string_view value);
		bool accessibility_set_range_value(int32_t id, double value);
	};
}
