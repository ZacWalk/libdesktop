// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Files dropped on a window. SDL's drop events are pushed at offscreen windows and taken from SDL's queue as
// the event loop takes them, and what the windows' events are told is checked against what the Windows drop target
// tells them of an OLE drag: where it is over the window, with which keys, that it left, and the files it dropped.

#include "clipboard_internal.h"
#include "platform/test_support.h"
#include "test.h"
#include "video_session.h"
#include "window_internal.h"

#include <cmath>

using namespace std::literals;
using namespace platform::sdl_detail;

namespace
{
	std::string joined(const std::vector<std::string>& values)
	{
		std::string result;

		for (const auto& value : values)
		{
			if (!result.empty()) result += '|';
			result += value;
		}

		return result;
	}

	// What a window's events were told of a drag.
	class recording_events final : public platform::window_events
	{
	public:
		struct over
		{
			core::pointi location;
			platform::key_state keys;
			bool has_files = false;
			int count = 0;
		};

		struct drop
		{
			core::pointi location;
			platform::key_state keys;
			std::vector<std::string> files;
			platform::drop_effect preferred = platform::drop_effect::none;
			bool is_cut = false;
		};

		platform::drop_effect drag_over(const platform::clipboard_data& data, const platform::key_state keys,
		                                const core::pointi location) override
		{
			over seen;
			seen.location = location;
			seen.keys = keys;
			seen.has_files = data.has_drop_files();
			seen.count = data.files_description().count;
			overs.push_back(seen);
			return platform::drop_effect::copy;
		}

		platform::drop_effect drag_drop(platform::clipboard_data& data, const platform::key_state keys,
		                                const core::pointi location) override
		{
			drop seen;
			seen.location = location;
			seen.keys = keys;
			seen.preferred = data.files_description().preferred_drop_effect;
			for (const auto& path : data.drop_paths()) seen.files.push_back(path.str());
			drops.push_back(std::move(seen));

			// The data a window is handed is the one a paste works from: it can put what it lists in a folder.
			if (!paste_into.is_empty()) pasted = data.drop_files(paste_into, platform::drop_effect::copy);
			return platform::drop_effect::copy;
		}

		bool on_event(const platform::window_event& event) override
		{
			return platform::dispatch_window_event(event,
			                                       [this](const platform::window_drag_leave_event&) { ++leaves; });
		}

		std::vector<over> overs;
		std::vector<drop> drops;
		int leaves = 0;
		core::folder_path paste_into;
		platform::file_op_result pasted;

		int heard() const { return static_cast<int>(overs.size() + drops.size()) + leaves; }
	};

	// An offscreen application window of the test's, and what it hears.
	class drop_window
	{
	public:
		explicit drop_window(const bool accepts_drops)
		{
			platform::window_options options;
			options.spec = platform::app_window_spec{.accepts_drops = accepts_drops};
			options.offscreen = true;
			options.client_size = {320, 200};
			_window = platform::create_window(options, _events);
			_sdl = dynamic_cast<sdl_window*>(_window.get());
		}

		~drop_window()
		{
			if (_window) _window->destroy();
		}

		drop_window(const drop_window&) = delete;
		drop_window& operator=(const drop_window&) = delete;

		bool valid() const { return _sdl != nullptr; }
		SDL_WindowID id() const { return _sdl ? _sdl->id() : 0; }
		platform::window& window() const { return *_window; }
		recording_events& events() const { return _events; }

		// Where a point in the window's own units is, in pixels.
		core::pointi pixels(const float x, const float y) const
		{
			const auto density = _sdl ? SDL_GetWindowPixelDensity(_sdl->native()) : 1.0f;
			return {static_cast<int>(std::lround(x * density)), static_cast<int>(std::lround(y * density))};
		}

	private:
		// Declared before the window, which tells it what it hears for as long as it lives.
		mutable recording_events _events;
		platform::window_ptr _window;
		sdl_window* _sdl = nullptr;
	};

	void push(const SDL_EventType type, const SDL_WindowID window, const float x = 0, const float y = 0,
	          const char* const data = nullptr)
	{
		SDL_Event event{};
		event.type = type;
		event.drop.windowID = window;
		event.drop.x = x;
		event.drop.y = y;
		event.drop.data = data;
		SDL_PushEvent(&event);
	}

	// What the event loop does with SDL's queue, for the events of a drop: each goes to the window it names.
	void deliver()
	{
		SDL_PumpEvents();

		for (SDL_Event event; SDL_PollEvent(&event);)
		{
			const auto is_drop = event.type == SDL_EVENT_DROP_BEGIN || event.type == SDL_EVENT_DROP_POSITION ||
			                     event.type == SDL_EVENT_DROP_FILE || event.type == SDL_EVENT_DROP_TEXT ||
			                     event.type == SDL_EVENT_DROP_COMPLETE;
			if (!is_drop) continue;
			if (auto* const window = window_for(event.drop.windowID)) window->dispatch(event);
		}
	}

	// The keyboard state SDL reports, set for a test and put back.
	class held_keys
	{
	public:
		explicit held_keys(const SDL_Keymod mods) : _before(SDL_GetModState()) { SDL_SetModState(mods); }
		~held_keys() { SDL_SetModState(_before); }
		held_keys(const held_keys&) = delete;
		held_keys& operator=(const held_keys&) = delete;

	private:
		SDL_Keymod _before;
	};

	void should_map_a_drop_onto_the_window_events_as_an_ole_drag_is()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());
		video.say_what_it_cannot_check();

		const auto folder = temps.next_folder("dropped");
		const auto file = folder.combine_file("dropped file.txt");
		const auto tree = folder.combine("dropped folder");
		write_test_file(file, "payload");
		platform::create_folder(tree);
		write_test_file(tree.combine_file("inner.txt"), "inner");
		const auto target = temps.next_folder("drop-target");

		drop_window window(true);
		assert_equal(true, window.valid(), "an offscreen window that accepts drops is made");
		auto& events = window.events();
		events.paste_into = target;

		const held_keys keys(static_cast<SDL_Keymod>(SDL_KMOD_LSHIFT | SDL_KMOD_LCTRL));
		const auto file_text = file.str();
		const auto folder_text = std::string(tree.text()) + "/";

		push(SDL_EVENT_DROP_BEGIN, window.id());
		push(SDL_EVENT_DROP_POSITION, window.id(), 10.4f, 20.6f);
		push(SDL_EVENT_DROP_POSITION, window.id(), 30.5f, 40.0f);
		push(SDL_EVENT_DROP_FILE, window.id(), 30.5f, 40.0f, file_text.c_str());
		push(SDL_EVENT_DROP_FILE, window.id(), 30.5f, 40.0f, folder_text.c_str());
		deliver();

		assert_equal(2, static_cast<int>(events.overs.size()), "over: once for each position");
		assert_equal(true, events.overs[0].location == window.pixels(10.4f, 20.6f), "at the first position, in pixels");
		assert_equal(true, events.overs[1].location == window.pixels(30.5f, 40.0f), "and the next");
		assert_equal(true, events.overs[1].keys.shift && events.overs[1].keys.control && !events.overs[1].keys.alt,
		             "with the keys held");
		assert_equal(false, events.overs[1].has_files, "a drag still over the window names no files");
		assert_equal(0, events.overs[1].count, "none counted");
		assert_equal(0, static_cast<int>(events.drops.size()), "nothing is dropped before SDL ends the drop");

		push(SDL_EVENT_DROP_COMPLETE, window.id(), 0, 0);
		deliver();

		assert_equal(1, static_cast<int>(events.drops.size()), "the drop is delivered once");
		const auto& drop = events.drops.front();
		assert_equal_strict(file_text + "|" + std::string(tree.text()), joined(drop.files),
		                    "with the files, a folder without its trailing separator");
		assert_equal(true, drop.location == window.pixels(30.5f, 40.0f), "where it last was");
		assert_equal(true, drop.keys.shift && drop.keys.control && !drop.keys.alt, "with the keys held at the drop");
		assert_equal(true, drop.preferred == platform::drop_effect::copy,
		             "a drop prefers a copy, as one with no hint does");
		assert_equal(0, events.leaves, "and did not leave");

		assert_equal(true, events.pasted.success(), "the data the window is handed can paste",
		             events.pasted.error_message);
		assert_equal_strict("payload", read_test_file(target.combine_file("dropped file.txt")), "the file");
		assert_equal_strict("inner", read_test_file(target.combine("dropped folder").combine_file("inner.txt")),
		                    "and the folder");
	}

	void should_tell_the_window_when_a_drag_leaves_or_carries_no_files()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		drop_window window(true);
		assert_equal(true, window.valid(), "a window is made");
		auto& events = window.events();

		push(SDL_EVENT_DROP_BEGIN, window.id());
		push(SDL_EVENT_DROP_POSITION, window.id(), 12, 14);
		push(SDL_EVENT_DROP_COMPLETE, window.id(), 12, 14);
		deliver();
		assert_equal(1, static_cast<int>(events.overs.size()), "a drag that leaves was over the window");
		assert_equal(1, events.leaves, "and then left");
		assert_equal(0, static_cast<int>(events.drops.size()), "and dropped nothing");

		const std::string words = "some words";
		push(SDL_EVENT_DROP_BEGIN, window.id());
		push(SDL_EVENT_DROP_POSITION, window.id(), 5, 6);
		push(SDL_EVENT_DROP_TEXT, window.id(), 5, 6, words.c_str());
		push(SDL_EVENT_DROP_COMPLETE, window.id(), 5, 6);
		deliver();
		assert_equal(2, events.leaves, "a drop of text is no drop of files");
		assert_equal(0, static_cast<int>(events.drops.size()), "so nothing is dropped");

		// A drop that was never given a position is where SDL says it ended.
		const std::string path = "/tmp/never positioned.txt";
		push(SDL_EVENT_DROP_BEGIN, window.id());
		push(SDL_EVENT_DROP_FILE, window.id(), 0, 0, path.c_str());
		push(SDL_EVENT_DROP_COMPLETE, window.id(), 5.2f, 7.7f);
		deliver();
		assert_equal(1, static_cast<int>(events.drops.size()), "a drop with no position");
		assert_equal(true, events.drops.front().location == window.pixels(5.2f, 7.7f), "is where it ended");

		// A second drop starts afresh.
		const std::string again = "/tmp/second.txt";
		push(SDL_EVENT_DROP_BEGIN, window.id());
		push(SDL_EVENT_DROP_POSITION, window.id(), 1, 2);
		push(SDL_EVENT_DROP_FILE, window.id(), 1, 2, again.c_str());
		push(SDL_EVENT_DROP_COMPLETE, window.id(), 1, 2);
		deliver();
		assert_equal(2, static_cast<int>(events.drops.size()), "a second drop");
		assert_equal_strict(again, events.drops.back().files.front(), "has its own file");
		assert_equal(1, static_cast<int>(events.drops.back().files.size()), "and not the last drop's");
	}

	void should_keep_the_paths_a_drop_names_that_core_can_hold()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		drop_window window(true);
		assert_equal(true, window.valid(), "a window is made");

		const std::string good = "/tmp/dir with space/caf\xC3\xA9.txt";
		const std::string folder = "/tmp/folder/";
		const std::string backslash = "/tmp/a\\b.txt";
		const std::string relative = "relative.txt";

		push(SDL_EVENT_DROP_BEGIN, window.id());
		push(SDL_EVENT_DROP_POSITION, window.id(), 1, 1);
		push(SDL_EVENT_DROP_FILE, window.id(), 1, 1, good.c_str());
		push(SDL_EVENT_DROP_FILE, window.id(), 1, 1, backslash.c_str());
		push(SDL_EVENT_DROP_FILE, window.id(), 1, 1, relative.c_str());
		push(SDL_EVENT_DROP_FILE, window.id(), 1, 1, folder.c_str());
		push(SDL_EVENT_DROP_COMPLETE, window.id(), 1, 1);
		deliver();

		const auto& drops = window.events().drops;
		assert_equal(1, static_cast<int>(drops.size()), "one drop");
		assert_equal(2, static_cast<int>(drops.front().files.size()), "of the paths core can hold");
		assert_equal_strict(good, drops.front().files[0], "a name outside ASCII, with a space in its folder");
		assert_equal_strict("/tmp/folder", drops.front().files[1], "a folder, without its separator");
	}

	void should_tell_a_window_nothing_of_a_drop_it_does_not_accept()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		drop_window plain(false);
		drop_window accepting(true);
		assert_equal(true, plain.valid() && accepting.valid(), "two windows are made");

		const std::string path = "/tmp/a.txt";

		for (const auto id : {plain.id(), accepting.id()})
		{
			push(SDL_EVENT_DROP_BEGIN, id);
			push(SDL_EVENT_DROP_POSITION, id, 3, 4);
			push(SDL_EVENT_DROP_FILE, id, 3, 4, path.c_str());
			push(SDL_EVENT_DROP_COMPLETE, id, 3, 4);
		}

		deliver();

		assert_equal(0, plain.events().heard(), "a window made without accepts_drops hears nothing");
		assert_equal(1, static_cast<int>(accepting.events().drops.size()), "the one that accepts them hears its own");
		assert_equal(1, static_cast<int>(accepting.events().overs.size()), "and was over");

		// A window that is disabled takes no drop, as on Windows, until it is enabled again.
		accepting.window().enable(false);
		push(SDL_EVENT_DROP_BEGIN, accepting.id());
		push(SDL_EVENT_DROP_POSITION, accepting.id(), 3, 4);
		push(SDL_EVENT_DROP_FILE, accepting.id(), 3, 4, path.c_str());
		push(SDL_EVENT_DROP_COMPLETE, accepting.id(), 3, 4);
		deliver();
		assert_equal(1, static_cast<int>(accepting.events().drops.size()), "a disabled window hears no more");

		accepting.window().enable(true);
		push(SDL_EVENT_DROP_BEGIN, accepting.id());
		push(SDL_EVENT_DROP_POSITION, accepting.id(), 3, 4);
		push(SDL_EVENT_DROP_FILE, accepting.id(), 3, 4, path.c_str());
		push(SDL_EVENT_DROP_COMPLETE, accepting.id(), 3, 4);
		deliver();
		assert_equal(2, static_cast<int>(accepting.events().drops.size()), "until it is enabled");
	}

	void should_accept_drags_only_while_a_window_accepts_drops()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		drop_window plain(false);
		assert_equal(true, plain.valid(), "a window is made");
		assert_equal(false, SDL_EventEnabled(SDL_EVENT_DROP_FILE), "no window accepts files, so SDL takes none");
		assert_equal(false, SDL_EventEnabled(SDL_EVENT_DROP_TEXT), "or text");

		{
			drop_window accepting(true);
			assert_equal(true, accepting.valid(), "a window that accepts drops is made");
			assert_equal(true, SDL_EventEnabled(SDL_EVENT_DROP_FILE), "and SDL takes files");
			assert_equal(true, SDL_EventEnabled(SDL_EVENT_DROP_TEXT), "and text, which is not told");
		}

		assert_equal(false, SDL_EventEnabled(SDL_EVENT_DROP_FILE), "until it is closed");
	}

	void should_leave_dragging_out_of_the_application_unavailable()
	{
		assert_equal(true, platform::perform_drag({}, {}, {}) == platform::drop_effect::none,
		             "a drag out of the application ends with nothing dropped");
		assert_equal(false, platform::begin_file_drag(nullptr, {}), "and one that begins a file drag is refused");
	}
}

void register_drop_tests(test_registry& tests)
{
	tests.add("Should map a drop onto the window events as an OLE drag is",
	          should_map_a_drop_onto_the_window_events_as_an_ole_drag_is);
	tests.add("Should tell the window when a drag leaves or carries no files",
	          should_tell_the_window_when_a_drag_leaves_or_carries_no_files);
	tests.add("Should keep the paths a drop names that core can hold",
	          should_keep_the_paths_a_drop_names_that_core_can_hold);
	tests.add("Should tell a window nothing of a drop it does not accept",
	          should_tell_a_window_nothing_of_a_drop_it_does_not_accept);
	tests.add("Should accept drags only while a window accepts drops",
	          should_accept_drags_only_while_a_window_accepts_drops);
	tests.add("Should leave dragging out of the application unavailable",
	          should_leave_dragging_out_of_the_application_unavailable);
}
