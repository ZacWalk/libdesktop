// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for the SDL audio endpoint, played to SDL's dummy driver so no sound device is needed: the format
// it reports, the ring it queues into, the clock of what was played, the waits, device loss, the device list, and the
// mixer playing through it.

#include "audio_internal.h"
#include "test.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <set>
#include <thread>

using namespace std::literals;

namespace
{
	using steady = std::chrono::steady_clock;

	// Runs step until it answers true, for at most limit.
	template <typename F> bool wait_until(F step, const std::chrono::milliseconds limit = 5000ms)
	{
		const auto end = steady::now() + limit;

		while (!step())
		{
			if (steady::now() >= end) return false;
			std::this_thread::sleep_for(1ms);
		}

		return true;
	}

	double seconds_since(const steady::time_point start)
	{
		return std::chrono::duration<double>(steady::now() - start).count();
	}

	size_t frame_bytes(const platform::audio_output_format& format)
	{
		const size_t sample_bytes = format.sample_format == platform::audio_sample_format::int16 ? 2 : 4;
		return sample_bytes * format.channels;
	}

	std::vector<uint8_t> silence(const platform::audio_output_format& format, const size_t frames)
	{
		return std::vector<uint8_t>(frames * frame_bytes(format));
	}

	// Writes whole chunks until the ring takes no more.
	void fill(platform::audio_output& output, const std::vector<uint8_t>& chunk)
	{
		while (output.write({chunk.data(), chunk.size()}) == chunk.size())
		{
		}
	}

	std::vector<uint8_t> wav_of(const uint32_t sample_rate, const size_t frames)
	{
		std::vector<uint8_t> wav(44 + frames * 2);
		const auto put = [&wav](const size_t at, const uint32_t value, const size_t bytes)
		{
			for (size_t i = 0; i < bytes; ++i) wav[at + i] = static_cast<uint8_t>(value >> (8 * i));
		};
		std::memcpy(wav.data(), "RIFF", 4);
		put(4, static_cast<uint32_t>(wav.size() - 8), 4);
		std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
		put(16, 16, 4);
		put(20, 1, 2);
		put(22, 1, 2);
		put(24, sample_rate, 4);
		put(28, sample_rate * 2, 4);
		put(32, 2, 2);
		put(34, 16, 2);
		std::memcpy(wav.data() + 36, "data", 4);
		put(40, static_cast<uint32_t>(frames * 2), 4);
		return wav;
	}

	void should_open_an_endpoint_in_its_own_format()
	{
		const auto output = platform::create_audio_output({});
		assert_equal(true, output != nullptr, "the default endpoint opens", "dummy device");
		if (!output) return;

		const auto format = output->format();
		assert_equal(true, format.sample_rate >= 8000 && format.sample_rate <= 768000, "sample rate", "format");
		assert_equal(true, format.channels >= 1 && format.channels <= 8, "channel count", "format");
		assert_equal(true, format.sample_format != platform::audio_sample_format::none, "sample format", "format");
		assert_equal(true, std::popcount(format.channel_mask) == static_cast<int>(format.channels),
		             "a speaker for each channel", "format");
		assert_equal(false, output->id().empty(), "the device it plays on", "identity");
		assert_equal(true, output->is_stopped(), "an output starts stopped", "state");
		assert_equal(false, output->is_device_lost(), "and with its device", "state");
		assert_equal(0.0, output->time(), "no time before it plays", "clock");
	}

	void should_queue_whole_frames_up_to_its_ring()
	{
		const auto output = platform::create_audio_output({}, 0.25);
		assert_equal(true, output != nullptr, "an endpoint with a ring", "dummy device");
		if (!output) return;

		const auto format = output->format();
		const auto frame = frame_bytes(format);

		auto odd = silence(format, 3);
		const auto whole = odd.size();
		odd.push_back(0);
		assert_equal(static_cast<uint64_t>(whole), static_cast<uint64_t>(output->write({odd.data(), odd.size()})),
		             "a part of a frame is left with the caller", "write");
		assert_equal(static_cast<uint64_t>(0), static_cast<uint64_t>(output->write({})), "nothing to write", "write");

		const auto more = silence(format, static_cast<size_t>(format.sample_rate) * 10);
		const auto taken = output->write({more.data(), more.size()});
		assert_equal(true, taken > 0 && taken < more.size() && taken % frame == 0, "a full ring takes part of a write",
		             "write");
		assert_near(0.25 * format.sample_rate, static_cast<double>((whole + taken) / frame), 2.0,
		            "the ring is as long as was asked", "write");
		assert_equal(static_cast<uint64_t>(0), static_cast<uint64_t>(output->write({more.data(), more.size()})),
		             "and then takes no more", "write");
	}

	void should_queue_exactly_what_it_is_given()
	{
		const auto output = platform::create_audio_output({});
		auto* const stream = output ? platform::sdl_detail::test_audio_stream(*output) : nullptr;
		assert_equal(true, stream != nullptr, "the stream behind the output", "seam");
		if (!stream) return;

		const auto format = output->format();
		const auto frame = frame_bytes(format);
		std::vector<uint8_t> pattern(frame * 100);
		for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<uint8_t>(i * 7 + 3);

		assert_equal(static_cast<uint64_t>(pattern.size()),
		             static_cast<uint64_t>(output->write({pattern.data(), pattern.size()})), "all of it fits", "write");
		assert_equal(static_cast<int>(pattern.size()), SDL_GetAudioStreamQueued(stream), "queued as bytes", "write");

		// The device is stopped, so the stream holds it for the test to read back as the device would.
		SDL_AudioSpec source{};
		SDL_AudioSpec target{};
		SDL_GetAudioStreamFormat(stream, &source, &target);
		std::vector<uint8_t> back(pattern.size());
		const auto read = SDL_GetAudioStreamData(stream, back.data(), static_cast<int>(back.size()));
		assert_equal(static_cast<int>(back.size()), read, "read back", "write");
		assert_equal(true, source.format != target.format || back == pattern, "unaltered", "write");

		output->reset();
		assert_equal(0, SDL_GetAudioStreamQueued(stream), "a reset empties the stream", "reset");

		output->write_silence();
		const auto queued = SDL_GetAudioStreamQueued(stream);
		assert_equal(true, queued > 0 && queued % frame == 0, "silence fills the ring", "silence");
		assert_equal(static_cast<uint64_t>(0), static_cast<uint64_t>(output->write({pattern.data(), frame})),
		             "which then takes no more", "silence");
		std::vector<uint8_t> quiet(static_cast<size_t>(queued));
		SDL_GetAudioStreamData(stream, quiet.data(), queued);
		assert_equal(true, std::ranges::all_of(quiet, [](const uint8_t b) { return b == 0; }), "and is silence",
		             "silence");

		output->set_volume(0.5f);
		assert_near(0.5, SDL_GetAudioStreamGain(stream), 1e-6, "volume is the stream's gain", "volume");
		output->set_volume(7.0f);
		assert_near(1.0, SDL_GetAudioStreamGain(stream), 1e-6, "no louder than the source", "volume");
		output->set_volume(-2.0f);
		assert_near(0.0, SDL_GetAudioStreamGain(stream), 1e-6, "nor below silence", "volume");
		output->set_volume(0.25f);
		output->set_volume(std::nanf(""));
		assert_near(0.25, SDL_GetAudioStreamGain(stream), 1e-6, "a number that is not one changes nothing", "volume");
	}

	void should_keep_the_clock_of_what_was_played()
	{
		const auto output = platform::create_audio_output({});
		assert_equal(true, output != nullptr, "the default endpoint opens", "dummy device");
		if (!output) return;

		const auto chunk = silence(output->format(), 512);
		fill(*output, chunk);
		output->start();
		assert_equal(false, output->is_stopped(), "an output that was started", "state");

		const auto began = steady::now();
		auto previous = 0.0;
		auto monotonic = true;
		const auto ran = wait_until([&]
		{
			fill(*output, chunk);
			const auto now = output->time();
			monotonic = monotonic && now >= previous;
			previous = now;
			return now > 0.1;
		});
		assert_equal(true, ran, "the clock advances while the device plays", "clock");
		assert_equal(true, monotonic, "and never runs backwards", "clock");
		assert_equal(true, previous <= seconds_since(began) + 0.1, "nor ahead of the wall clock", "clock");

		output->stop();
		assert_equal(true, output->is_stopped(), "an output that was stopped", "state");
		const auto frozen = output->time();
		std::this_thread::sleep_for(150ms);
		assert_equal(frozen, output->time(), "a stopped clock does not move", "clock");

		output->start();
		const auto resumed = wait_until([&]
		{
			fill(*output, chunk);
			return output->time() > frozen + 0.05;
		});
		assert_equal(true, resumed, "and carries on from where it stopped", "clock");

		output->reset();
		assert_equal(true, output->is_stopped(), "a reset stops the output", "state");
		assert_equal(0.0, output->time(), "and takes the clock back to zero", "clock");

		fill(*output, chunk);
		output->start();
		const auto restarted = wait_until([&]
		{
			fill(*output, chunk);
			return output->time() > 0.05;
		});
		assert_equal(true, restarted, "which then counts again", "clock");
	}

	void should_wait_for_room_or_the_event()
	{
		const auto output = platform::create_audio_output({});
		assert_equal(true, output != nullptr, "the default endpoint opens", "dummy device");
		if (!output) return;

		const auto chunk = silence(output->format(), 512);
		core::thread_event wake(true, false);
		const auto waited = [&](const core::thread_event& event, const std::chrono::milliseconds timeout)
		{
			const auto start = steady::now();
			output->wait_for_buffer(event, timeout);
			return seconds_since(start);
		};

		assert_equal(true, waited(wake, 5000ms) < 1.0, "an output with room does not wait", "wait");

		// The device is stopped, so nothing drains and the ring stays full.
		fill(*output, chunk);
		assert_equal(true, waited(wake, 80ms) >= 0.07, "a full ring waits out the timeout", "wait");
		assert_equal(true, waited(wake, 80ms) < 1.0, "and no longer", "wait");

		wake.set();
		assert_equal(true, waited(wake, 5000ms) < 1.0, "a signalled event ends the wait", "wait");
		wake.reset();

		const core::thread_event once(false, false);
		once.set();
		assert_equal(true, waited(once, 5000ms) < 1.0, "an auto-reset event ends one wait", "wait");
		assert_equal(true, waited(once, 80ms) >= 0.07, "and is spent by it", "wait");

		std::thread raise([&]
		{
			std::this_thread::sleep_for(60ms);
			wake.set();
		});
		const auto late = waited(wake, 5000ms);
		raise.join();
		wake.reset();
		assert_equal(true, late >= 0.05 && late < 1.0, "an event raised during the wait ends it", "wait");

		output->start();
		assert_equal(true, waited(wake, 5000ms) < 2.0, "the device making room ends the wait", "wait");
		assert_equal(true, output->write({chunk.data(), chunk.size()}) > 0, "and there is room to write", "wait");
		output->stop();
	}

	// What the event loop hands the audio endpoint when SDL reports a device.
	void report_device(const SDL_EventType type, const SDL_AudioDeviceID device)
	{
		SDL_Event event{};
		event.type = type;
		event.adevice.which = device;
		platform::sdl_detail::audio_event(event);
	}

	void should_report_a_lost_device()
	{
		const auto other = platform::create_audio_output({});
		const auto output = platform::create_audio_output({});
		auto* const stream = output ? platform::sdl_detail::test_audio_stream(*output) : nullptr;
		assert_equal(true, other != nullptr && stream != nullptr, "two outputs on the default device", "dummy device");
		if (!other || !stream) return;

		// An id that SDL has not handed out, and will not for a very long time.
		report_device(SDL_EVENT_AUDIO_DEVICE_REMOVED, 0x40000000u);
		assert_equal(false, output->is_device_lost(), "another device going changes nothing", "device loss");

		const auto logical = SDL_GetAudioStreamDevice(stream);
		report_device(SDL_EVENT_AUDIO_DEVICE_ADDED, logical);
		report_device(SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED, logical);
		assert_equal(false, output->is_device_lost(), "a device that arrives or changes is not lost", "device loss");

		report_device(SDL_EVENT_AUDIO_DEVICE_REMOVED, logical);
		assert_equal(true, output->is_device_lost(), "an output's own device going is a loss", "device loss");
		assert_equal(false, other->is_device_lost(), "to that output alone", "device loss");

		auto count = 0;
		auto* const ids = SDL_GetAudioPlaybackDevices(&count);
		for (auto i = 0; i < count; ++i) report_device(SDL_EVENT_AUDIO_DEVICE_REMOVED, ids[i]);
		SDL_free(ids);
		assert_equal(true, other->is_device_lost(), "the hardware going is a loss to every output on it",
		             "device loss");

		const auto chunk = silence(output->format(), 16);
		output->write({chunk.data(), chunk.size()});
		output->time();
		const auto fresh = platform::create_audio_output({});
		assert_equal(true, fresh != nullptr && !fresh->is_device_lost(), "and the next output is not lost with it",
		             "device loss");
	}

	void should_list_the_playback_devices()
	{
		const auto devices = platform::list_audio_playback_devices();
		assert_equal(false, devices.empty(), "SDL's dummy driver has a device", "list");

		std::set<std::string> ids;
		for (const auto& device : devices)
		{
			assert_equal(false, device.id.empty() || device.name.empty(), "a device has an id and a name", "list");
			assert_equal(true, ids.insert(device.id).second, "an id names one device", "list");
		}

		const auto again = platform::list_audio_playback_devices();
		auto stable = devices.size() == again.size();
		for (size_t i = 0; stable && i < devices.size(); ++i) stable = devices[i].id == again[i].id;
		assert_equal(true, stable, "the list is stable", "list");
		if (devices.empty()) return;

		const auto named = platform::create_audio_output(devices.front().id);
		assert_equal(true, named != nullptr, "a listed device opens by its id", "list");
		if (named)
			assert_equal_strict(devices.front().id, named->id(), "and the output names the device it is on", "list");

		const auto fallback = platform::create_audio_output("no such playback device");
		const auto standard = platform::create_audio_output({});
		assert_equal(true, fallback != nullptr && standard != nullptr, "an unknown id plays on the default", "list");
		if (fallback && standard) assert_equal_strict(standard->id(), fallback->id(), "the default device", "list");
	}

	void should_play_the_mixer_through_the_endpoint()
	{
		platform::sound_shutdown();
		const auto started = platform::sound_init();
		assert_equal(true, started, "the mixer opens the endpoint", "mixer");
		if (!started) return;

		// At volume zero, so a real device hears nothing: the mixer runs the sound all the same.
		const auto sound = platform::create_sound_buffer(wav_of(8000, 4000));
		assert_equal(true, sound != nullptr, "a sound", "mixer");
		if (sound)
		{
			sound->set_volume(0.0f);
			sound->play(true);
			const auto first = sound->play_position().value_or(0);
			assert_equal(true, wait_until([&] { return sound->play_position().value_or(0) != first; }),
			             "a playing sound moves through the endpoint", "mixer");
			sound->stop();
		}

		const auto stream = platform::create_audio_stream(8000, 1, 4);
		assert_equal(true, stream != nullptr, "a stream", "mixer");
		if (stream)
		{
			stream->set_volume(0.0f);
			const std::vector<int16_t> block(800);
			auto written = 0;
			const auto write_all = [&]
			{
				if (written < 4 && stream->write(block)) ++written;
				return written == 4;
			};
			assert_equal(true, wait_until(write_all), "blocks are taken as the endpoint plays them", "mixer");
			assert_equal(true, wait_until([&] { return stream->queued_blocks() == 0; }), "and played out", "mixer");
		}

		platform::sound_shutdown();
	}

	// Workers use outputs while the audio ends under them, as an application's threads do at shutdown: every output is
	// closed, no call meets a freed stream, and audio starts again with the next event loop.
	void should_close_outputs_that_workers_are_using()
	{
		std::vector<platform::audio_output_ptr> outputs;
		outputs.reserve(3);
		for (auto i = 0; i < 3; ++i) outputs.push_back(platform::create_audio_output({}, 0.1));

		const auto missing = std::ranges::any_of(outputs, [](const auto& output) { return !output; });
		assert_equal(false, missing, "outputs to use", "shutdown");
		if (missing) return;

		std::atomic<bool> working = true;
		const core::thread_event wake(true, false);
		std::vector<std::thread> workers;
		workers.reserve(outputs.size());

		for (const auto& output : outputs)
		{
			workers.emplace_back([&working, &wake, output]
			{
				const auto chunk = silence(output->format(), 256);
				output->start();

				while (working)
				{
					output->write({chunk.data(), chunk.size()});
					output->wait_for_buffer(wake, 5ms);
					output->time();
					output->set_volume(0.5f);
					output->write_silence();
					output->stop();
					output->start();
				}

				output->reset();
			});
		}

		std::this_thread::sleep_for(150ms);
		platform::sdl_detail::end_audio();
		working = false;
		for (auto& worker : workers) worker.join();

		assert_equal(true, std::ranges::all_of(outputs, [](const auto& output) { return output->is_device_lost(); }),
		             "every output is lost with the audio", "shutdown");
		assert_equal(true, platform::create_audio_output({}) == nullptr, "no output starts once the audio has ended",
		             "shutdown");
		assert_equal(true, platform::list_audio_playback_devices().empty(), "nor is a device listed", "shutdown");

		platform::sdl_detail::begin_audio();
		const auto again = platform::create_audio_output({});
		assert_equal(true, again != nullptr && !again->is_device_lost(), "and audio starts again with the next loop",
		             "shutdown");
	}
}

void register_audio_tests(test_registry& tests)
{
	// The tests play to SDL's dummy driver. It is chosen here, as the tests register and before any of them can start
	// the audio subsystem; a driver named in the environment still wins, which runs them against a real device.
	SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");

	tests.add("Should open an audio endpoint in its own format", should_open_an_endpoint_in_its_own_format);
	tests.add("Should queue whole frames up to the audio ring", should_queue_whole_frames_up_to_its_ring);
	tests.add("Should queue exactly what the audio endpoint is given", should_queue_exactly_what_it_is_given);
	tests.add("Should keep the clock of what the audio endpoint played", should_keep_the_clock_of_what_was_played);
	tests.add("Should wait for audio room or the wake event", should_wait_for_room_or_the_event);
	tests.add("Should report a lost audio device", should_report_a_lost_device);
	tests.add("Should list the audio playback devices", should_list_the_playback_devices);
	tests.add("Should play the mixer through the audio endpoint", should_play_the_mixer_through_the_endpoint);
	tests.add("Should close audio outputs that workers are using", should_close_outputs_that_workers_are_using);
}
