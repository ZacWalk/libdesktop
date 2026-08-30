// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The simple application: one window, a menu bar over its content, and - for a game or an
// emulator - a loop that steps it at a fixed rate, with the keys it holds and the pictures it presents; its agent mode,
// which serve_agent turns on; and run, which names an application and runs it.

#pragma once

#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/app_bars.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/menu_bar.h"

namespace ui
{
	// The keys a realtime application reads each step: those held, and those pressed or released since the last
	// step. A tap shorter than a step is both pressed and released in one, so none is lost. Key codes are
	// platform::keys values, below 256.
	class key_input
	{
	public:
		// A key going down; a repeat while held changes nothing.
		void down(char32_t key);
		void up(char32_t key);
		// The keyboard went elsewhere: everything held is let go.
		void release_all();
		// The step that read them is done: pressed and released start again.
		void next_step();

		bool held(char32_t key) const;
		bool pressed(char32_t key) const;
		bool released(char32_t key) const;

	private:
		static constexpr size_t key_count = 256;
		std::array<bool, key_count> _held{};
		std::array<bool, key_count> _pressed{};
		std::array<bool, key_count> _released{};
	};

	// Says when a realtime application's next step of a fixed length is due. By the wall clock: whole steps as time
	// passes, but no more than max_steps at once, so a stall longer than that is dropped rather than caught up. By an
	// audio stream each step writes its sound to: a step whenever the stream has room for another block - the sound
	// card's clock, which the wall clock drifts from until the stream runs dry or overflows. The shell paces its loop
	// with one; an application stepping on a thread of its own - an emulator that sounds on while its window is
	// dragged - paces that thread with another.
	class step_pacer
	{
	public:
		explicit step_pacer(double steps_per_second, int max_steps = 5);

		// The steps due now, elapsed seconds after the last call: by a stream, one while it has room and none while it
		// is full; by the clock, its whole steps, what is short of a step waiting.
		int due(double elapsed);
		// How long to wait before asking again, where none was due, rounded up to whole milliseconds.
		std::chrono::milliseconds wait() const;
		// Steps keep the stream's time from now; null keeps the clock's again, from now.
		void pace_by(platform::audio_stream_ptr stream);
		const platform::audio_stream_ptr& stream() const { return _stream; }
		// The time that passed is not caught up: after a pause, or a window that stood minimized.
		void restart() { _pending = 0.0; }
		double step_seconds() const { return _step; }
		// A new rate from the next step on; the time already waiting counts towards it.
		void rate(double steps_per_second);

	private:
		platform::audio_stream_ptr _stream;
		double _step = 1.0;
		double _pending = 0.0;
		int _max_steps;
	};

	// Each member has an initializer, so a designated initializer naming only some leaves GCC's -Wextra quiet.
	struct shell_options
	{
		// The window's title; the application's name when empty.
		std::string title{};
		// The client area at first and the least it may be, in pixels at 100% scale.
		core::sizei client_size{800, 600};
		core::sizei minimum_client{320, 240};
		bool resizable = true;
		// Direct3D where it works, or the software renderer.
		bool gpu = false;
		// The window's background, text and selection colours; the view's palette when unset.
		std::optional<render::color_style> colors{};
		// Files may be dropped on the window.
		bool accepts_drops = false;
		// Steps a second for a realtime application, which then owns the loop: step() at that rate, and the content
		// presented after them. 0 for an application that waits for events.
		double steps_per_second = 0.0;
		// A realtime application steps on while its window is minimized, as an emulator playing a tune does;
		// otherwise it stands still, minimized() says so, and the time is not caught up after.
		bool run_minimized = false;
		// Where the window was is remembered in the application's settings, and the window opened there again.
		bool remember_placement = true;
		// A real window that paints without appearing or taking the keyboard: a headless run.
		bool offscreen = false;
		// The application draws the window's caption - a title_bar (ui/app_bars.h) at the top of its content, its
		// caption buttons from make_caption_commands - and answers frame_host::is_caption_area; otherwise the
		// platform's own title bar and system menu frame the window.
		bool drawn_caption = false;
	};

	// An application in one window: its menus' bar over its content, opened where it was last time, or centred,
	// with keys offered to its commands' chords and accelerators before the application. Everything a ui::app and an
	// element_host must answer is answered here, and what an agent session asks of it (agent_app); an application
	// overrides what it uses.
	class shell : public app, public element_host, public agent_app, public std::enable_shared_from_this<shell>
	{
	public:
		explicit shell(shell_options options);

		// What the window shows below the menu bar, made once just after the window is - before anyone sees it -
		// so it can read frame()'s scale.
		virtual element_ptr make_content() = 0;
		// The menu bar's menus, made once just before the content; none for no menu bar.
		virtual std::vector<command_ptr> make_menus() { return {}; }
		// Once the window is made and laid out, before it shows: false ends the application. A window that cannot
		// be made ends it with exit code 1 before this.
		virtual bool start(std::string_view /*command_line*/) { return true; }
		// Advances a realtime application by one step; keys() says what is held and was pressed during it.
		virtual void step(double /*seconds*/) {}
		// After the steps of one pass of the loop: by default the content is painted again.
		virtual void present();
		// A key the accelerators did not take: true when the application used it. Alt combinations reach
		// here before the menu bar takes them, so an application answers false for those it does not use.
		// A realtime application's held key repeats here, never a menu command it invoked. The shell's own
		// key_down offers each key to its commands' chords and accelerators first, and cannot be overridden: this is
		// where an application's keys go.
		virtual bool key(char32_t /*key*/, platform::key_state /*keys*/) { return false; }
		// A realtime application's window was minimized and its steps stand still: what would carry on without
		// them - a looping sound - stops here.
		virtual void minimized() {}
		// The window is closing: what the application keeps is saved here.
		virtual void stop() {}

		const shell_options& options() const { return _options; }
		key_input& keys() { return _keys; }
		// The commands its keys run: its menus, searched as they stand, and any the application adds of its own - with
		// the hooks of their two-key chords (command::chord), which a key reaches before the accelerators.
		command_set& commands() { return _commands; }
		// A realtime application's steps a second from the next step on, as a game's speed setting changes.
		void step_rate(double steps_per_second);
		// A realtime application's steps keep an audio stream's time from now: a step whenever the stream it writes
		// each step's sound to has room for another block. Null - after the stream refused a write, say - keeps the
		// wall clock's again.
		void pace_by(platform::audio_stream_ptr stream);
		// The stream the steps keep time with; null while the wall clock paces them.
		const platform::audio_stream_ptr& paced_by() const { return _pacer.stream(); }
		// A realtime application's steps stand still while paused, as they do minimized, and the time is not caught
		// up after; a key pressed meanwhile is held, not newly pressed, when they go on.
		void pause(bool paused);
		bool paused() const { return _paused; }
		// Runs count steps one after another as fast as they go, events pumped and the content presented between
		// them: a capture or a test, which lands on the same steps however long each takes. script, where there is
		// one, is called before each step with its number - to hold keys, queue input or check what the last step
		// did - and false from it ends the run there. The steps run: fewer than count where the window closed, quit
		// was called or script ended it.
		int run_steps(int count, const std::function<bool(int step)>& script = {});
		// Ends the application once the current event or step is handled; the process exits with code.
		void quit(int code = 0);
		const element_ptr& content() const { return _content; }
		const std::vector<command_ptr>& menus() const { return _commands.menus(); }
		// Where the content sits in the window's client area.
		core::recti content_bounds() const { return _content ? _content->bounds : core::recti{}; }

		// The agent mode (ui/agent.h, docs/agent.md), where the command line asks for it: -mcp serves a session on
		// stdin and stdout, its window out of sight and drawn by the software renderer unless -mcp-ui:visible, and
		// -tool: calls one tool, which run_console_mode answers. An application answers parse_command_line with it, and
		// adds tools of its own to agent(), null where neither switch was given.
		bool serve_agent(std::string_view command_line);
		const agent_host_ptr& agent() const { return _agent; }

		// app
		bool init(std::string_view command_line) override;
		// The -tool: call serve_agent read.
		int run_console_mode() override;
		core::mcp::server_ptr agent_server() override { return ui::agent_server(_agent); }
		bool owns_loop() const override { return _options.steps_per_second > 0; }
		int main_loop() override;
		// Saves where the window is; an application that may refuse to close answers first and calls this when
		// it agrees.
		bool can_exit() override;
		void exit() override;
		void final_exit() override;
		// A lost graphics device frees the content's textures, which it makes again as it next paints. An application
		// that answers system events itself calls this too.
		void system_event(platform::os_event_type event) override;
		bool wants_gpu() const override { return _options.gpu; }
		// Its commands' chords and accelerators, then key: final, so no application's own takes the keys from them.
		bool key_down(char32_t c, platform::key_state keys) override final;
		bool key_up(char32_t c, platform::key_state keys) override;
		bool text_input(std::string_view /*text*/) override { return false; }
		ui::focus_mode focus_mode() const override { return ui::focus_mode::none; }
		void track_menu(const frame_ptr& parent, core::recti bounds, const std::vector<command_ptr>& commands) override;

		// element_host
		void track_menu(core::recti bounds, const std::vector<command_ptr>& commands) override;
		void controller_changed() override;
		const frame_ptr frame() const override { return window(); }
		// The application's window: its title, placement, caption and the system's commands. No window, before it is
		// made or after it has gone, answers ui::no_frame().
		window_frame_ptr window() const { return _frame ? _frame : no_frame(); }
		const frame_ptr owner() override { return frame(); }
		controller_ptr controller_from_location(core::pointi loc, hit_test_context& ctx) override;
		void invalidate_element(const element_ptr& e) override;
		void invalidate(host_invalid what) override;

		// frame_host
		void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) override;
		void on_window_paint(render::draw_context& dc) override;
		// The pointer moving over content with nothing to answer it, or leaving it, paints nothing again.
		void on_pointer_move(const platform::pointer_event& /*e*/) override;
		void on_pointer_leave(const platform::pointer_event& /*e*/) override;
		// The wheel goes to the element under the pointer that scrolls.
		bool on_wheel(const platform::wheel_event& /*e*/) override;
		void visit_elements(const std::function<void(const element_ptr&, core::pointi)>& visit) override;
		void activate(bool is_active) override;
		void focus_changed(bool has_focus, const control_ptr& child) override;
		// A toolbar's button shows its command's tooltip once the pointer rests on it (command_tooltips). An
		// application that answers these itself shows its own.
		void command_hover(const command_ptr& c, core::recti window_bounds) override;
		void tick() override;

		// agent_app
		window_frame_ptr agent_window() override { return window(); }
		frame_host* agent_window_host() override { return this; }
		// Its commands, each named by its id, and its menus' rows that have none by their path, in lower case with _
		// between words: "file_open".
		std::vector<agent_command> agent_commands() override;
		// What the window's elements offer, then the content as a whole - window/content/content - which a game's
		// scene or an emulator's screen draws with no controls of its own: ui_act points into it, presses, drags and
		// turns the wheel over it, and gives it the keyboard.
		void agent_targets(agent_walk& walk) override;

	protected:
		bool is_minimized() const { return _minimized; }
		// What init makes the window with, for an application to settle from its command line or settings
		// before then - an offscreen run, a size it remembers.
		shell_options& initial_options() { return _options; }

	private:
		void save_placement();
		void free_graphics();

		shell_options _options;
		key_input _keys;
		command_set _commands;
		step_pacer _pacer;
		window_frame_ptr _frame;
		elements_ptr _root;
		element_ptr _content;
		agent_host_ptr _agent;
		command_tooltips _tooltips;
		// Keys whose press a menu command took, so their repeats do not invoke it again.
		std::array<bool, 256> _accelerated{};
		bool _minimized = false;
		bool _paused = false;
		bool _quitting = false;
		int _exit_code = 0;
	};

	// Draws what its callback draws, clipped to its bounds, as it grows to fill what its container leaves: a
	// game's scene, a chart. The callback is handed the context and where to draw.
	class canvas_element final : public element
	{
	public:
		using draw_function = std::function<void(render::draw_context& dc, core::recti bounds)>;

		explicit canvas_element(draw_function draw);
		void render(render::draw_context& dc, core::pointi element_offset) const override;

	private:
		draw_function _draw;
	};

	// Shows a picture the application makes - an emulator's screen, a software renderer's frame - scaled to fit
	// its bounds and centred on its background. A new picture of the same size updates the texture in place and
	// re-presents the window's scene over the picture alone, without painting anything again.
	class surface_element final : public element
	{
	public:
		struct style
		{
			core::color background{0.0f, 0.0f, 0.0f, 1.0f};
			// Scales by whole multiples where the bounds allow one, so every source pixel is as big as the next.
			bool whole_multiples = false;
			// A source pixel's height over its width, for a machine whose pixels are not square.
			double pixel_aspect = 1.0;
			render::texture_sampler sampler = render::texture_sampler::point;
		};

		explicit surface_element(style s);
		explicit surface_element() : surface_element(style{}) {}

		// The next picture, in frame's window.
		void present(const core::const_surface_ptr& picture, const frame_ptr& frame);
		// The next picture from pixels another holds - an emulator's frame - copied into a surface the element keeps
		// and reuses: false, presenting nothing new, for a view surface::assign refuses.
		bool present(const core::surface_view& picture, const frame_ptr& frame);
		const core::const_surface_ptr& picture() const { return _picture; }
		// Where the picture is drawn, in the element's coordinates, in place of fitting it to the bounds: a zoom of it,
		// larger than the bounds or smaller, clipped to them. None fits it again.
		void place(std::optional<core::recti> where) { _placed = where; }
		// Where the picture is drawn in the window's client area, and where a client point falls on it, in its
		// own pixels; nullopt beside it.
		core::recti picture_bounds() const;
		std::optional<core::pointi> picture_point(core::pointi client) const;

		void render(render::draw_context& dc, core::pointi element_offset) const override;
		void dispatch_event(const element_event& event) override;

	private:
		style _style;
		core::const_surface_ptr _picture;
		std::optional<core::recti> _placed;
		// The surface a view is copied into, reused while nothing else holds it.
		core::surface_ptr _copy;
		// Each picture presented, and the last of them the texture holds: an application may draw every
		// picture into the same surface.
		uint64_t _generation = 0;
		mutable uint64_t _uploaded = 0;
		mutable render::texture_ptr _texture;
		mutable core::sizei _texture_extent;
		mutable core::recti _drawn;
	};

	// Where a picture of extent goes in bounds: scaled to fit, by whole multiples where they fit, and centred.
	core::recti fit_picture(core::sizei extent, core::recti bounds, bool whole_multiples, double pixel_aspect);

	// Lays root out at extent and draws it with the software renderer into a new surface, with no window: a
	// headless capture. On the UI thread, as any drawing is: inside platform::run, or after
	// platform::set_ui_thread() in a test's own main.
	core::surface_ptr render_to_surface(const element_ptr& root, core::sizei extent, core::color background,
	                                    double scale = 1.0);

	// What an application's main returns: names the application - its log, its settings and its folders are named
	// from it, so before it is made - then makes it with args and runs it until it ends.
	template <class App, class... Args>
	int run(const std::string_view name, const int argc, char** argv, Args&&... args)
	{
		core::set_app_name(name);
		return platform::run(std::make_shared<App>(std::forward<Args>(args)...), argc, argv);
	}
}
