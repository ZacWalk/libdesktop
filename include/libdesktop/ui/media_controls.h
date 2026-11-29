// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The controls a media player is worked with, drawn as the other controls are: play and pause; a scrubber that
// seeks - the time played and the length either side of its track, the time under the pointer in a bubble with the
// picture there where the owner has one, a press and drag that asks for the frames it passes, and keys and the wheel
// that step - the sound's mute and volume; and the streams a file offers, as a menu. They know nothing of what plays:
// an owner tells them where playback is and is told what was asked of it, and makes the bubble's pictures through
// media_previews.

#pragma once

#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/elements.h"

#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace ui
{
	// The symbols the controls draw, from the application's icon font as the chrome's are: icon_index is the
	// application's.
	struct media_icons
	{
		icon_index play{};
		icon_index pause{};
		icon_index volume{};
		icon_index muted{};
		icon_index streams{};
	};

	// What the controls are called, and the keys an owner works them with as well, for their bubbles. English unless
	// an owner says otherwise.
	struct media_text
	{
		std::string play = "Play";
		std::string pause = "Pause";
		std::string play_keys{};
		std::string mute = "Mute";
		std::string unmute = "Unmute";
		std::string mute_keys{};
		std::string volume = "Volume";
		std::string streams = "Video, audio and subtitles";
		std::string video = "Video";
		std::string audio = "Audio";
		std::string subtitles = "Subtitles";
		std::string no_subtitles = "Off";
		// The keys an owner steps the playhead with wherever the keyboard is, which the scrubber's bubble names under
		// the time. None by default: the scrubber's own keys work only while it has the keyboard.
		std::string seek_keys{};
	};

	// How far the scrubber's keys and the wheel turned over it step the playhead unless its owner says otherwise.
	inline constexpr double default_media_seek_step = 5.0;

	enum class media_stream_kind : uint8_t
	{
		video,
		audio,
		subtitle
	};

	// One of the streams a file offers: what it is, the player's own number for it, how a menu names it, and whether
	// it plays now.
	struct media_stream
	{
		media_stream_kind kind = media_stream_kind::video;
		int id = -1;
		std::string name;
		bool selected = false;

		friend bool operator==(const media_stream&, const media_stream&) = default;
	};

	// Where playback is, as the owner reports it. Times are seconds on the media's timeline.
	struct media_transport_state
	{
		bool can_play = false;
		bool playing = false;
		bool can_seek = false;
		double start = 0.0;
		// Where the timeline ends; no later than start while that is not known.
		double end = 0.0;
		double position = 0.0;
		bool has_audio = false;
		// From 0 to 1.
		double volume = 1.0;
		bool muted = false;
		std::vector<media_stream> streams;

		bool has_length() const { return end > start; }
	};

	// What the controls ask of their owner.
	struct media_transport_events
	{
		std::function<void()> play_pause;
		// A seek to a time. While a press drags the playhead it is scrubbing - frames shown as fast as they come,
		// without sound - and the press's last position is asked for again without, to be found exactly.
		std::function<void(double seconds, bool scrubbing)> seek;
		std::function<void(double volume)> volume;
		std::function<void(bool muted)> mute;
		// A stream chosen; a subtitle id of -1 is none.
		std::function<void(media_stream_kind kind, int id)> select_stream;
		// The picture at a time, for the bubble over the scrubber while the pointer rests on it: none where the owner
		// has none, or none yet - it calls media_transport::preview_ready when one comes, as media_previews does.
		// Optional.
		std::function<core::const_surface_ptr(double seconds)> preview;
	};

	// A time as a player shows it: m:ss, or h:mm:ss for a timeline an hour or longer. Negative is 0:00.
	std::string format_media_time(double seconds, double longest = 0.0);

	// The scrubber's parts within its bounds: the track, the time played before it and the length after it, or, too
	// narrow for three labels' width, the track over a line holding both.
	struct scrubber_parts
	{
		core::recti track;
		core::recti elapsed;
		core::recti length;
		bool stacked = false;
	};

	scrubber_parts arrange_scrubber(core::recti bounds, int label_width);
	// The time at x on the track, and where a time is: clamped to the track and the timeline.
	double scrubber_time_at(core::recti track, int x, double start, double end);
	int scrubber_x_of(core::recti track, double time, double start, double end);
	// Where a key the scrubber has moves the playhead: Left and Right a step - one second with Ctrl - and so do , and .,
	// the keys under < and >, pressed alone; Page Up and Page Down a tenth of the timeline and at least ten seconds,
	// Home and End to either end. Nothing for any other key, or a timeline of no length.
	std::optional<double> scrubber_key_seek(char32_t key, platform::key_state keys, double position, double start,
	                                        double end, double step = default_media_seek_step);
	// Where turning the wheel over the scrubber moves the playhead: a step on for each notch turned away from the user
	// or to the right, and a step back for each the other way. Nothing for no notch, or a timeline of no length.
	std::optional<double> scrubber_wheel_seek(int notches, double position, double start, double end,
	                                          double step = default_media_seek_step);

	class media_transport;
	using media_transport_ptr = std::shared_ptr<media_transport>;

	// The playhead's track, with the time played and the length beside it. A press seeks there and a drag scrubs
	// through what it passes; the pointer resting over it shows the time there in a bubble, and the wheel turned over it
	// steps through the timeline (scrubber_wheel_seek). With the keyboard, the keys scrubber_key_seek names step
	// through the timeline, and Space plays or pauses.
	class media_scrubber final : public control
	{
	public:
		struct model;
		explicit media_scrubber(std::shared_ptr<model> shared);
		~media_scrubber() override;
		media_scrubber(const media_scrubber&) = delete;
		media_scrubber& operator=(const media_scrubber&) = delete;

		// Whether a press is dragging the playhead, and where to; the time shown is the drag's while it does.
		bool dragging() const { return _dragging; }
		double shown_position() const;
		// The time the pointer rests over, as the bubble says it; none while it is elsewhere.
		std::optional<double> hover_time() const { return _hover; }
		scrubber_parts parts() const;
		void hide_bubble();
		void refresh_bubble();

		core::sizei measure_content(render::measure_context& mc, int width_limit) const override;
		void paint(render::draw_context& dc, bool focused) const override;
		bool can_focus() const override;
		bool on_key(char32_t key, platform::key_state keys) override;
		void on_pointer_down(const platform::pointer_event& /*e*/) override;
		void on_pointer_move(const platform::pointer_event& /*e*/) override;
		void on_pointer_up(const platform::pointer_event& /*e*/) override;
		void on_pointer_leave(const platform::pointer_event& /*e*/) override;
		void on_capture_lost() override;
		bool on_wheel(const platform::wheel_event& e) override;
		void on_focus(bool focused, bool select_all) override;
		void on_placed(render::measure_context& mc) override;

	private:
		void drag_to(int x, bool scrubbing);
		void step_to(double time);
		void show_bubble(int x);

		std::shared_ptr<model> _model;
		bool _dragging = false;
		double _drag_time = 0.0;
		// What a touchpad has turned short of a whole notch, carried to the next turn.
		double _wheel_pending = 0.0;
		std::optional<double> _hover;
		int _hover_x = 0;
		mutable int _label_width = 0;
		bubble_window_ptr _bubble;
		std::shared_ptr<element> _preview;
	};

	// A player's controls in a row: play or pause, the scrubber taking what the row leaves, mute and the volume, and
	// the streams the file offers where it offers a choice. An owner places it like any element, offers it among its
	// elements so its frame gives its controls the pointer and the keyboard, and updates it as playback moves; it
	// gives up the volume first, then the streams, as it narrows.
	class media_transport final : public element, public std::enable_shared_from_this<media_transport>
	{
	public:
		media_transport(const media_icons& icons, media_transport_events events, media_text text);

		void update(const media_transport_state& state);
		const media_transport_state& state() const;
		// The frame the scrubber's bubble is shown from: its owner's.
		void tooltip_frame(const frame_ptr& frame);
		// How far the scrubber's keys and the wheel turned over it step the playhead, in seconds:
		// default_media_seek_step until an owner sets its own.
		void seek_step(double seconds);
		// The picture the owner had none of when asked now has one.
		void preview_ready();

		const std::shared_ptr<media_scrubber>& scrubber() const { return _scrubber; }
		const command_ptr& play_command() const { return _play; }
		const command_ptr& mute_command() const { return _mute; }
		const command_ptr& streams_command() const { return _streams; }
		const slider_control_ptr& volume_slider() const { return _volume; }
		// The rows the streams button drops down: each kind with a choice under its heading.
		std::vector<command_ptr> streams_menu() const;

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		void visit_children(const std::function<void(const element_ptr&)>& visit) const override;

	private:
		void refresh_commands(bool resize);

		std::shared_ptr<media_scrubber::model> _model;
		media_icons _icons;
		command_ptr _play;
		command_ptr _mute;
		command_ptr _streams;
		toolbar_ptr _play_bar;
		toolbar_ptr _sound_bar;
		toolbar_ptr _streams_bar;
		slider_control_ptr _volume;
		std::shared_ptr<media_scrubber> _scrubber;
		bool _show_volume = true;
		bool _show_streams = true;
		bool _refreshed = false;
	};

	media_transport_ptr make_media_transport(const media_icons& icons, media_transport_events events,
	                                         media_text text = {});

	// The pictures a scrubber's bubble shows, made on a thread of their own as the pointer moves over it: the time
	// asked for last is made next and those passed over are not, each one made is kept by the step of the timeline it
	// is in, and the last one made stands in for the one asked for until it comes. An owner makes one for each file it
	// plays, saying how a picture is made, and answers media_transport_events::preview with at.
	class media_previews
	{
	public:
		using maker = std::function<core::const_surface_ptr(double seconds, const std::stop_token& stop)>;

		// make: the picture at a time, on the previews' thread, given up once stop is asked; none where there is none.
		// ready: on the UI thread as each comes, as media_transport::preview_ready. step: the seconds a picture stands
		// for.
		media_previews(maker make, std::function<void()> ready, double step);
		~media_previews();
		media_previews(const media_previews&) = delete;
		media_previews& operator=(const media_previews&) = delete;

		// The picture made for the step a time is in, or the last one made while that one is; none before the first
		// comes. On the UI thread.
		core::const_surface_ptr at(double seconds);

	private:
		struct shared;
		std::shared_ptr<shared> _shared;
		// Stopped and joined before the state it shares goes.
		std::jthread _thread;
	};
}
