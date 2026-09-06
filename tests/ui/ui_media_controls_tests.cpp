// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The media controls with no window and nothing playing: how a time is shown, the scrubber's arithmetic, its
// keys and the wheel, what its presses and drags ask of the owner, the streams menu, the play button, and the bubble,
// with the owner's keys and the pictures made off the UI thread.

#include "libdesktop/ui.h"
#include "libdesktop/ui/media_controls.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

using namespace std::literals;

namespace
{
	ui::media_icons icons()
	{
		return {static_cast<icon_index>(0xE001), static_cast<icon_index>(0xE002), static_cast<icon_index>(0xE003),
		        static_cast<icon_index>(0xE004), static_cast<icon_index>(0xE005)};
	}

	ui::media_transport_state playing_state()
	{
		ui::media_transport_state state;
		state.can_play = state.can_seek = state.has_audio = true;
		state.end = 100;
		state.position = 40;
		state.streams = {{ui::media_stream_kind::audio, 1, "English", true},
		                 {ui::media_stream_kind::audio, 2, "French", false},
		                 {ui::media_stream_kind::subtitle, 3, "English", false}};
		return state;
	}

	bool pump_until(const std::function<bool()>& done)
	{
		const auto deadline = std::chrono::steady_clock::now() + 10s;
		while (!done() && std::chrono::steady_clock::now() < deadline)
			platform::pump_ui_tasks(std::chrono::milliseconds(10));
		return done();
	}
}

static void should_show_a_time_as_a_player_does()
{
	assert_equal_strict("0:00", ui::format_media_time(0), "the start");
	assert_equal_strict("1:05", ui::format_media_time(65.9), "minutes and whole seconds");
	assert_equal_strict("1:02:05", ui::format_media_time(3725), "hours past the hour");
	assert_equal_strict("0:00:05", ui::format_media_time(5, 4000), "hours on a timeline an hour or longer");
	assert_equal_strict("0:00", ui::format_media_time(-3), "nothing before the start");
}

static void should_place_the_times_either_side_of_the_track()
{
	const auto wide = ui::arrange_scrubber({0, 0, 400, 20}, 50);
	assert_equal(false, wide.stacked, "a wide scrubber has its times beside the track");
	assert_equal(true, wide.track == core::recti(50, 0, 350, 20), "the track between them");
	assert_equal(50, wide.elapsed.right, "the time played before it");
	assert_equal(350, wide.length.left, "the length after it");

	const auto narrow = ui::arrange_scrubber({0, 0, 120, 40}, 50);
	assert_equal(true, narrow.stacked, "a narrow one stacks them");
	assert_equal(120, narrow.track.width(), "the track as wide as the scrubber");
	assert_equal(narrow.track.bottom, narrow.elapsed.top, "the times under it");
}

static void should_map_a_point_on_the_track_to_a_time_and_back()
{
	const core::recti track{100, 0, 300, 10};
	assert_equal(0.0, ui::scrubber_time_at(track, 100, 0, 60), "the track's start is the timeline's");
	assert_equal(30.0, ui::scrubber_time_at(track, 200, 0, 60), "its middle the middle");
	assert_equal(60.0, ui::scrubber_time_at(track, 500, 0, 60), "past its end is the end");
	assert_equal(0.0, ui::scrubber_time_at(track, 0, 0, 60), "before its start the start");
	assert_equal(250, ui::scrubber_x_of(track, 45, 0, 60), "a time is where it is on the track");
	assert_equal(300, ui::scrubber_x_of(track, 90, 0, 60), "and one past the end at the end");
	assert_equal(0.0, ui::scrubber_time_at(track, 200, 0, 0), "a timeline of no length is its start");
}

static void should_step_through_the_timeline_with_the_scrubber_s_keys()
{
	using ui::scrubber_key_seek;
	using k = platform::key;
	assert_equal(35.0, scrubber_key_seek(k::right, {}, 30, 0, 600).value_or(-1), "Right steps five seconds");
	assert_equal(29.0, scrubber_key_seek(k::left, {.control = true}, 30, 0, 600).value_or(-1), "one with Ctrl");
	assert_equal(90.0, scrubber_key_seek(k::page_down, {}, 30, 0, 600).value_or(-1), "Page Down a tenth");
	assert_equal(0.0, scrubber_key_seek(k::page_up, {}, 5, 0, 60).value_or(-1), "at least ten, and no further back");
	assert_equal(60.0, scrubber_key_seek(k::end, {}, 5, 0, 60).value_or(-1), "End to the end");
	assert_equal(0.0, scrubber_key_seek(k::home, {}, 5, 0, 60).value_or(-1), "Home to the start");
	assert_equal(false, scrubber_key_seek(k::up, {}, 5, 0, 60).has_value(), "another key moves nothing");
	assert_equal(false, scrubber_key_seek(k::right, {}, 0, 0, 0).has_value(), "nor does one on no timeline");
	assert_equal(25.0, scrubber_key_seek(k::comma, {}, 30, 0, 600).value_or(-1), ", steps back as Left does");
	assert_equal(35.0, scrubber_key_seek(k::period, {}, 30, 0, 600).value_or(-1), "and . on as Right does");
	assert_equal(false, scrubber_key_seek(k::period, {.shift = true}, 30, 0, 600).has_value(),
	             "but not as the > they type with Shift");
	assert_equal(40.0, scrubber_key_seek(k::period, {}, 30, 0, 600, 10).value_or(-1), "by the owner's step");
	assert_equal(20.0, scrubber_key_seek(k::left, {}, 30, 0, 600, 10).value_or(-1), "as the arrows step");
}

// The wheel turned over the scrubber steps the playhead by the owner's step - on away from the user, back towards -
// a touchpad's part of a notch carried until it makes one; a scrubber that cannot seek leaves the wheel alone.
static void should_step_through_the_timeline_with_the_wheel()
{
	assert_equal(55.0, ui::scrubber_wheel_seek(2, 45, 0, 100).value_or(-1), "two notches away step on twice");
	assert_equal(0.0, ui::scrubber_wheel_seek(-3, 10, 0, 100).value_or(-1), "towards, back no further than the start");
	assert_equal(false, ui::scrubber_wheel_seek(0, 10, 0, 100).has_value(), "no notch moves nothing");

	std::vector<std::pair<double, bool>> seeks;
	ui::media_transport_events events;
	events.seek = [&seeks](const double seconds, const bool scrubbing)
	{
		seeks.emplace_back(seconds, scrubbing);
	};
	const auto transport = ui::make_media_transport(icons(), std::move(events));
	transport->update(playing_state());
	transport->seek_step(10);
	ui::test::fake_measure_context measure;
	transport->layout(measure, {0, 0, 600, 32});
	const auto& scrubber = transport->scrubber();

	assert_equal(true, scrubber->send_event(ui::wheel_event{{.delta = 120}}), "the wheel over the scrubber is its own");
	assert_equal(true,
	             scrubber->send_event(ui::wheel_event{{.delta = -60}}) &&
	                 scrubber->send_event(ui::wheel_event{{.delta = -60}}),
	             "and so are a touchpad's halves of a notch");
	assert_equal(2_z, seeks.size(), "each whole notch seeks once");
	assert_equal(true, seeks.size() == 2 && seeks[0] == std::pair(50.0, false) && seeks[1] == std::pair(40.0, false),
	             "a step on, then a step back, found exactly");

	auto still = playing_state();
	still.can_seek = false;
	transport->update(still);
	assert_equal(false, scrubber->send_event(ui::wheel_event{{.delta = 120}}),
	             "a scrubber that cannot seek leaves the wheel");
	assert_equal(2_z, seeks.size(), "and seeks nothing");
}

// The scrubber's keys seek and Space plays; a press seeks where it is and a drag scrubs, until letting go asks for
// where it let go exactly.
static void should_seek_play_and_scrub_from_the_scrubber()
{
	auto plays = 0;
	std::vector<std::pair<double, bool>> seeks;
	ui::media_transport_events events;
	events.play_pause = [&plays]
	{
		++plays;
	};
	events.seek = [&seeks](const double seconds, const bool scrubbing)
	{
		seeks.emplace_back(seconds, scrubbing);
	};
	const auto transport = ui::make_media_transport(icons(), std::move(events));
	transport->update(playing_state());
	ui::test::fake_measure_context measure;
	transport->layout(measure, {0, 0, 600, 32});
	const auto& scrubber = transport->scrubber();
	const auto bar = scrubber->parts().track;
	using k = platform::key;

	scrubber->send_event(ui::key_event{k::right, {}});
	scrubber->send_event(ui::key_event{k::space, {}});
	scrubber->send_event(ui::pointer_down_event{{.loc = {bar.left + bar.width() / 4, 10}}});
	scrubber->send_event(ui::pointer_move_event{{.loc = {bar.left + bar.width() / 2, 10}, .captured = true}});
	scrubber->send_event(ui::pointer_up_event{{.loc = {bar.left + bar.width() / 2, 10}}});

	assert_equal(4_z, seeks.size(), "a key, a press, a drag and its release each seek");
	assert_equal(true, seeks[0] == std::pair(45.0, false), "Right steps five seconds on");
	assert_equal(1, plays, "Space plays");
	assert_equal(true, seeks[1].second && seeks[2].second, "the press and the drag scrub");
	assert_equal(false, seeks[3].second, "letting go seeks exactly");
	assert_near(50.0, seeks[3].first, 1.0, "where it let go");
}

// Each kind with a choice is listed under its heading, what plays checked, and subtitles with Off; a stream's name is
// shown as the file gives it.
static void should_list_the_streams_under_their_headings()
{
	const auto transport = ui::make_media_transport(icons(), {});
	auto state = playing_state();
	transport->update(state);

	const auto streams = transport->streams_menu();
	const auto checked = std::ranges::count_if(streams, [](const ui::command_ptr& row)
	{ return row && row->checkable && row->checked; });
	assert_equal(true, transport->streams_command()->visible, "a file with a choice offers the streams button");
	assert_equal(7_z, streams.size(), "two sounds and the subtitles, with Off, under their headings");
	assert_equal(2, static_cast<int>(checked), "checking the sound that plays and no subtitles");

	state.streams[1].name = "R&B";
	transport->update(state);
	const auto rows = transport->streams_menu();
	assert_equal(true,
	             std::ranges::any_of(rows, [](const ui::command_ptr& row)
	{ return row && ui::parse_mnemonic(row->text).text == "R&B"; }),
	             "an ampersand in a name is not a mnemonic");

	state.streams.resize(1);
	transport->update(state);
	assert_equal(false, transport->streams_command()->visible, "one sound and no subtitles is no choice");
}

static void should_turn_play_into_pause_while_playing()
{
	const auto transport = ui::make_media_transport(icons(), {});
	auto state = playing_state();
	transport->update(state);
	assert_equal(true, transport->play_command()->icon == icons().play, "a paused player offers Play");
	assert_equal_strict("Play", transport->play_command()->text, "by name");

	state.playing = true;
	transport->update(state);
	assert_equal(true, transport->play_command()->icon == icons().pause, "a playing one Pause");
	assert_equal_strict("Pause", transport->play_command()->text, "by name");
}

// The buttons are shorter than the row the sliders fill, and sit on its middle, as the sliders' tracks do.
static void should_centre_the_buttons_on_the_row()
{
	const auto transport = ui::make_media_transport(icons(), {});
	transport->update(playing_state());
	ui::test::fake_measure_context measure;
	transport->layout(measure, {0, 10, 600, 60});

	std::vector<ui::element*> parts;
	transport->visit_children([&parts](ui::element& part) { parts.push_back(&part); });
	const auto play = parts.front()->bounds;
	assert_equal(true, play.height() > 0 && play.height() < 50, "the play button's bar as tall as its button");
	assert_equal(35, (play.top + play.bottom) / 2, "on the row's middle");
	assert_equal(35, (transport->volume_slider()->bounds.top + transport->volume_slider()->bounds.bottom) / 2,
	             "as the volume is");
}

// The scrubber's bubble points at the time under the pointer: the arrow's x is given from the track's left edge, as a
// bubble takes it, so the bubble stands over the pointer wherever in its window the scrubber is.
static void should_point_the_bubble_at_the_time_under_the_pointer()
{
	// Where the bubble was shown, kept by the frame, which outlives the scrubber that owns the bubble.
	struct bubble_record
	{
		core::recti anchor;
		int x_focus = -2;
		bool shown = false;
	};

	struct recording_bubble final : ui::bubble_frame
	{
		bubble_record& record;

		explicit recording_bubble(bubble_record& r) : record(r) {}

		void show(ui::element_ptr /*content*/, const core::recti bounds, const int x, int /*size*/,
		          bool /*horizontal*/) override
		{
			record.anchor = bounds;
			record.x_focus = x;
			record.shown = true;
		}

		void hide() override { record.shown = false; }
		bool is_visible() const override { return record.shown; }
	};

	struct frame_with_bubble final : ui::null_frame
	{
		bubble_record bubble;
		ui::bubble_window_ptr create_bubble() override { return std::make_unique<recording_bubble>(bubble); }
	};

	frame_with_bubble frame;
	const auto transport = ui::make_media_transport(icons(), {});
	transport->update(playing_state());
	transport->tooltip_frame(frame);
	ui::test::fake_measure_context measure;
	transport->layout(measure, {300, 0, 900, 32});
	const auto& scrubber = transport->scrubber();
	const auto track = scrubber->parts().track;

	scrubber->send_event(ui::pointer_move_event{{.loc = {track.left + track.width() / 4, 10}}});
	assert_equal(true, frame.bubble.shown, "resting on the track shows the time in a bubble");
	assert_equal(track.width() / 4, frame.bubble.x_focus, "its arrow at the pointer, from the track's left edge");
	assert_equal(track.width(), frame.bubble.anchor.width(), "beside the track");
}

// An owner that steps the playhead with keys of its own, wherever the keyboard is, has the scrubber's bubble name them
// under the time; one that does not has the time alone.
static void should_name_the_owner_s_keys_in_the_scrubber_s_bubble()
{
	// Keeps what it is given to show in the frame, which outlives the scrubber that owns the bubble.
	struct content_bubble final : ui::bubble_frame
	{
		ui::element_ptr& content;

		explicit content_bubble(ui::element_ptr& shown_content) : content(shown_content) {}

		void show(ui::element_ptr shown, core::recti /*bounds*/, int /*x*/, int /*size*/, bool /*horizontal*/) override
		{
			content = std::move(shown);
		}

		void hide() override {}
		bool is_visible() const override { return content != nullptr; }
	};

	struct frame_with_bubble final : ui::null_frame
	{
		ui::element_ptr content;
		ui::bubble_window_ptr create_bubble() override { return std::make_unique<content_bubble>(content); }
	};

	const auto bubble_lines = [](const std::string_view keys)
	{
		frame_with_bubble frame;
		ui::media_text text;
		text.seek_keys = keys;
		const auto transport = ui::make_media_transport(icons(), {}, text);
		transport->update(playing_state());
		transport->tooltip_frame(frame);
		ui::test::fake_measure_context measure;
		transport->layout(measure, {0, 0, 600, 32});
		const auto track = transport->scrubber()->parts().track;
		transport->scrubber()->send_event(ui::pointer_move_event{{.loc = {track.left + track.width() / 2, 10}}});

		std::vector<std::string> lines;
		if (frame.content)
			frame.content->visit_children([&lines](ui::element& e)
			{
				if (const auto* const line = dynamic_cast<const ui::text_element*>(&e)) lines.push_back(line->text());
			});
		return lines;
	};

	const auto with_keys = bubble_lines(", or .");
	assert_equal(2_z, with_keys.size(), "the bubble has the time and the keys");
	assert_equal(true, with_keys.size() == 2 && with_keys[0] == "0:50" && with_keys[1] == ", or .",
	             "the keys under the time");
	assert_equal(1_z, bubble_lines({}).size(), "without keys, the time alone");
}

// The bubble's pictures are made off the UI thread: the time asked for last is made next and those passed over are
// given up on, each kept by its step, and the last made stands in for one asked for until it comes.
static void should_make_the_picture_asked_for_last_next()
{
	std::mutex made_mutex;
	std::vector<double> made;
	std::atomic_bool open{false};
	auto ready = 0;
	const auto made_now = [&made_mutex, &made]
	{
		const std::scoped_lock lock(made_mutex);
		return made;
	};
	// As a slow decode would, until the test lets it go or it is given up on.
	const auto slow = [&made_mutex, &made, &open](const double seconds, const std::stop_token& stop)
	{
		{
			const std::scoped_lock lock(made_mutex);
			made.push_back(seconds);
		}
		while (!open && !stop.stop_requested()) std::this_thread::sleep_for(1ms);
		return core::const_surface_ptr(std::make_shared<core::surface>());
	};

	ui::media_previews previews(slow, [&ready] { ++ready; }, 2.0);
	const auto before = previews.at(10.0);
	pump_until([&made_now] { return !made_now().empty(); });
	previews.at(20.0);
	previews.at(30.0);
	open = true;
	pump_until([&ready] { return ready > 0; });
	platform::pump_ui_tasks(std::chrono::milliseconds(50));
	const auto asked = made_now();
	const auto thirty = previews.at(30.0);

	assert_equal(true, before == nullptr, "nothing is shown before the first picture comes");
	assert_equal(1, ready, "the owner hears of each picture made");
	assert_equal(true, asked.size() >= 2 && asked.front() == 10.0, "the first asked for is made");
	assert_equal(30.0, asked.back(), "and then the last, those between given up on");
	assert_equal(true, thirty != nullptr, "the picture made is shown");
	assert_equal(true, previews.at(30.8) == thirty, "for any time in its step");
	assert_equal(true, previews.at(10.0) == thirty, "and in place of one not made");
}

void register_ui_media_controls_tests(test_registry& tests)
{
	tests.add("Should show a time as a player does"s, should_show_a_time_as_a_player_does);
	tests.add("Should place the times either side of the track"s, should_place_the_times_either_side_of_the_track);
	tests.add("Should map a point on the track to a time and back"s,
	          should_map_a_point_on_the_track_to_a_time_and_back);
	tests.add("Should step through the timeline with the scrubber's keys"s,
	          should_step_through_the_timeline_with_the_scrubber_s_keys);
	tests.add("Should step through the timeline with the wheel"s, should_step_through_the_timeline_with_the_wheel);
	tests.add("Should seek, play and scrub from the scrubber"s, should_seek_play_and_scrub_from_the_scrubber);
	tests.add("Should list the streams under their headings"s, should_list_the_streams_under_their_headings);
	tests.add("Should turn Play into Pause while playing"s, should_turn_play_into_pause_while_playing);
	tests.add("Should centre the buttons on the row"s, should_centre_the_buttons_on_the_row);
	tests.add("Should make the picture asked for last next"s, should_make_the_picture_asked_for_last_next);
	tests.add("Should point the bubble at the time under the pointer"s,
	          should_point_the_bubble_at_the_time_under_the_pointer);
	tests.add("Should name the owner's keys in the scrubber's bubble"s,
	          should_name_the_owner_s_keys_in_the_scrubber_s_bubble);
}
