// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The audio endpoint - platform::audio_output over an SDL3 audio stream, the playback devices SDL
// lists, and the lifetime of SDL's audio subsystem, which the event loop ends before SDL itself quits. libdesktop's
// mixer and an application's players write to it as they do to the Windows endpoint.

#include "libdesktop/platform.h"
#include "audio_internal.h"
#include "../../core/posix/primitives.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <format>
#include <memory>
#include <mutex>
#include <utility>

namespace
{
	using steady = std::chrono::steady_clock;
	using namespace std::chrono_literals;

	// SDL takes a device buffer from the stream at a time and pads one it cannot fill with silence, so a ring is never
	// shorter than two of them: the thread that refills it then has a whole buffer in hand.
	constexpr uint32_t min_ring_buffers = 2;
	constexpr double max_ring_seconds = 10.0;
	// A wake event cannot interrupt a wait on the stream, so it is looked at this often between the device's takes.
	constexpr auto wake_poll = 10ms;

	int64_t now_ns()
	{
		return std::chrono::duration_cast<std::chrono::nanoseconds>(steady::now().time_since_epoch()).count();
	}

	// Told by SDL's device thread each time it takes from the stream. SDL holds the stream's lock around the call, so
	// this takes no lock but its own, which no thread holds across a call into SDL.
	struct pull_signal
	{
		std::atomic<int64_t> last_ns = 0;
		std::atomic<uint64_t> count = 0;
		std::mutex mutex;
		std::condition_variable woken;

		void pulled() noexcept
		{
			last_ns = now_ns();
			++count;
			// Locking before notifying orders the count ahead of a waiter's sleep, so no wake is lost.
			{
				const std::lock_guard lock(mutex);
			}
			woken.notify_all();
		}
	};

	void SDLCALL on_pull(void* const userdata, SDL_AudioStream*, int, int) noexcept
	{
		static_cast<pull_signal*>(userdata)->pulled();
	}

	struct sdl_free
	{
		void operator()(void* const memory) const { SDL_free(memory); }
	};

	struct playback_device
	{
		SDL_AudioDeviceID device = 0;
		std::string name;
	};

	// The devices SDL lists now, in the order it found them. A name is the id, so a second device of one name is not
	// offered: it could not be told from the first. SDL's audio subsystem must be running.
	std::vector<playback_device> playback_devices()
	{
		std::vector<playback_device> result;
		auto count = 0;
		const std::unique_ptr<SDL_AudioDeviceID[], sdl_free> ids(SDL_GetAudioPlaybackDevices(&count));
		if (!ids) return result;

		std::sort(ids.get(), ids.get() + count);

		for (auto i = 0; i < count; ++i)
		{
			const auto* const name = SDL_GetAudioDeviceName(ids[i]);
			if (!name || !*name) continue;
			if (std::ranges::any_of(result, [name](const playback_device& d) { return d.name == name; })) continue;
			result.push_back({ids[i], name});
		}

		return result;
	}

	SDL_AudioDeviceID device_named(const std::string_view name)
	{
		for (const auto& device : playback_devices())
			if (device.name == name) return device.device;

		return 0;
	}

	platform::audio_sample_format sample_format_of(const SDL_AudioFormat format)
	{
		switch (format)
		{
		case SDL_AUDIO_F32: return platform::audio_sample_format::float32;
		case SDL_AUDIO_S16: return platform::audio_sample_format::int16;
		case SDL_AUDIO_S32: return platform::audio_sample_format::int32;
		default: return platform::audio_sample_format::none;
		}
	}

	// WAVEFORMATEXTENSIBLE's speaker bits for the layouts SDL orders its channels in, which is the order of the bits.
	uint64_t speaker_mask(const int channels)
	{
		switch (channels)
		{
		case 1: return 0x4;
		case 2: return 0x3;
		case 3: return 0xB;
		case 4: return 0x33;
		case 5: return 0x3B;
		case 6: return 0x3F;
		case 7: return 0x70F;
		case 8: return 0x63F;
		default: return 0;
		}
	}

	// Whether a wake event is signalled, consuming an auto-reset one as waiting on it does.
	bool take_signal(const core::thread_event& event)
	{
		auto* const state = static_cast<core::detail::event_state*>(event._h);
		if (!state) return false;

		const std::lock_guard lock(state->mutex);
		if (!state->signalled) return false;
		if (!state->manual_reset) state->signalled = false;
		return true;
	}

	class sdl_audio_output;

	// SDL's audio subsystem, started on first use. One lock covers starting it, opening and closing devices and the
	// list of live outputs, so SDL is never in two of them at once nor quit under one; an output's own lock is taken
	// inside it and never the other way round.
	struct audio_system
	{
		std::mutex mutex;
		bool started = false;
		bool closed = false;
		std::vector<sdl_audio_output*> outputs;

		static audio_system& get()
		{
			// Never destroyed: an output a static elsewhere still holds may outlive this one's static destruction.
			static auto* const instance = new audio_system;
			return *instance;
		}

		// With the lock held. SDL documents its init as main-thread work, and a worker may run it here: the event loop
		// has started SDL before any output exists, and this lock keeps the audio subsystem to one caller at a time.
		bool start()
		{
			if (closed) return false;
			if (started) return true;

			if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
			{
				core::log_once("audio", std::format("Cannot start SDL audio: {}", SDL_GetError()));
				return false;
			}

			started = true;
			core::log("audio", std::format("SDL audio driver: {}", SDL_GetCurrentAudioDriver()));
			return true;
		}
	};

	// A stream bound to a playback device, which SDL feeds to the hardware a buffer at a time. The device opens paused
	// and in its own format, which is the one reported where the media code knows it, so the caller's samples are not
	// converted. SDL's stream calls are thread-safe, and the lock here serialises the output's own state and its use of
	// the stream against its close.
	class sdl_audio_output final : public platform::audio_output
	{
		// First, so it outlives the stream whose device thread calls it: the destructor closes the stream before any
		// member goes.
		pull_signal _pull;

		mutable std::mutex _mutex;
		SDL_AudioStream* _stream = nullptr;
		SDL_AudioDeviceID _logical = 0;
		SDL_AudioDeviceID _physical = 0;
		platform::audio_output_format _format;
		std::string _id;
		uint32_t _frame_bytes = 0;
		uint32_t _capacity = 0; // frames the stream may hold: the ring of a hardware endpoint
		uint32_t _latency = 0;  // frames the device holds beyond the stream: one buffer
		uint64_t _submitted = 0;
		float _gain = 1.0f;
		int64_t _resumed_ns = 0;
		mutable double _last_time = 0.0;
		bool _registered = false;

		std::atomic<bool> _stopped = true;
		std::atomic<bool> _lost = false;

		void lose(const char* const what)
		{
			core::log_once("audio", std::format("Lost the playback device ({}): {}", what, SDL_GetError()));
			_lost = true;
		}

		void destroy_stream()
		{
			// Destroying a stream that opened its device closes the device too.
			if (const auto stream = std::exchange(_stream, nullptr)) SDL_DestroyAudioStream(stream);
		}

		// The frames the stream still holds that the device has not taken, or -1.
		int64_t waiting_frames() const
		{
			const auto bytes = SDL_GetAudioStreamQueued(_stream);
			return bytes < 0 ? -1 : bytes / static_cast<int64_t>(_frame_bytes);
		}

		uint32_t room_frames() const
		{
			const auto waiting = waiting_frames();
			return waiting < 0 || waiting >= _capacity ? 0 : _capacity - static_cast<uint32_t>(waiting);
		}

		bool has_room() const
		{
			const std::lock_guard lock(_mutex);
			return _stream && room_frames() > 0;
		}

		size_t queue(const uint8_t* const data, const size_t frames)
		{
			const auto bytes = frames * _frame_bytes;

			if (!SDL_PutAudioStreamData(_stream, data, static_cast<int>(bytes)))
			{
				core::log_once("audio", std::format("Cannot queue samples: {}", SDL_GetError()));
				return 0;
			}

			_submitted += frames;
			return bytes;
		}

		// The clock. SDL takes the stream's frames a device buffer at a time and says nothing of what the hardware has
		// played, so the frames taken less the buffer the device holds are taken as heard. The wall clock then carries
		// that between takes, never past the next one, so the clock runs smoothly, stops where the data does, and never
		// runs ahead of what the device has been given. It starts from zero at each reset and does not run backwards.
		double played_seconds() const
		{
			const auto waiting = waiting_frames();
			if (waiting < 0) return _last_time;

			const auto pending = static_cast<uint64_t>(waiting);
			const auto taken = static_cast<double>(_submitted > pending ? _submitted - pending : 0);
			const auto since = std::max<int64_t>(0, now_ns() - std::max(_pull.last_ns.load(), _resumed_ns));
			const auto between = std::min(static_cast<double>(since) * 1e-9 * _format.sample_rate,
			                              static_cast<double>(_latency));
			const auto heard = std::max(0.0, taken - _latency + between);
			return std::max(_last_time, heard / _format.sample_rate);
		}

	public:
		sdl_audio_output() noexcept : platform::audio_output(platform::audio_backend::sdl) {}

		~sdl_audio_output() override
		{
			if (_registered)
			{
				auto& audio = audio_system::get();
				const std::lock_guard lock(audio.mutex);
				std::erase(audio.outputs, this);
				close();
			}
			else
			{
				close();
			}
		}

		// With the audio lock held, before the output is shared.
		bool open(const SDL_AudioDeviceID device, const double ring_seconds)
		{
			const std::lock_guard lock(_mutex);
			_stream = SDL_OpenAudioDeviceStream(device, nullptr, &on_pull, &_pull);

			if (!_stream)
			{
				core::log_once("audio", std::format("Cannot open a playback device: {}", SDL_GetError()));
				return false;
			}

			_logical = SDL_GetAudioStreamDevice(_stream);
			SDL_AudioSpec spec{};
			auto device_frames = 0;

			if (!SDL_GetAudioDeviceFormat(_logical, &spec, &device_frames) || spec.freq <= 0 || spec.channels <= 0)
			{
				core::log_once("audio", std::format("Cannot read the playback device's format: {}", SDL_GetError()));
				destroy_stream();
				return false;
			}

			// Left as the device has it where the media code knows the format; otherwise written as float, which SDL
			// converts.
			if (sample_format_of(spec.format) == platform::audio_sample_format::none)
			{
				spec.format = SDL_AUDIO_F32;

				if (!SDL_SetAudioStreamFormat(_stream, &spec, nullptr))
				{
					core::log_once("audio", std::format("Cannot set the stream's format: {}", SDL_GetError()));
					destroy_stream();
					return false;
				}
			}

			_format.sample_rate = static_cast<uint32_t>(spec.freq);
			_format.sample_format = sample_format_of(spec.format);
			_format.channels = static_cast<uint32_t>(spec.channels);
			_format.channel_mask = speaker_mask(spec.channels);
			_frame_bytes = SDL_AUDIO_FRAMESIZE(spec);
			_latency = device_frames > 0 ? static_cast<uint32_t>(device_frames) : _format.sample_rate / 50;

			const auto asked = std::isfinite(ring_seconds) ? std::clamp(ring_seconds, 0.0, max_ring_seconds) : 0.0;
			_capacity = std::max(min_ring_buffers * _latency, static_cast<uint32_t>(asked * _format.sample_rate));

			if (const auto* const name = SDL_GetAudioDeviceName(_logical)) _id = name;
			_physical = device != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ? device : device_named(_id);
			return true;
		}

		// With the audio lock held, once open has succeeded.
		void register_output()
		{
			audio_system::get().outputs.push_back(this);
			_registered = true;
		}

		// Closes the device, and leaves the output answering as a lost one. Safe to repeat, and to meet any other call.
		void close()
		{
			const std::lock_guard lock(_mutex);
			if (_stream && !_stopped) _last_time = played_seconds();
			destroy_stream();
			_stopped = true;
			_lost = true;
		}

		void device_removed(const SDL_AudioDeviceID device)
		{
			if (device != 0 && (device == _logical || device == _physical)) _lost = true;
		}

		SDL_AudioStream* test_stream() const
		{
			const std::lock_guard lock(_mutex);
			return _stream;
		}

		std::string id() override
		{
			const std::lock_guard lock(_mutex);

			// Of the device the stream is on now, which a default one may have moved from the one it opened.
			if (_stream)
				if (const auto* const name = SDL_GetAudioDeviceName(_logical)) _id = name;

			return _id;
		}

		platform::audio_output_format format() override { return _format; }

		double time() const override
		{
			const std::lock_guard lock(_mutex);
			if (_stream && !_stopped) _last_time = played_seconds();
			return _last_time;
		}

		bool is_stopped() const override { return _stopped; }
		bool is_device_lost() const override { return _lost; }

		// The device takes no more, and what it already holds still plays out: SDL has no way to recall it.
		void reset() override
		{
			const std::lock_guard lock(_mutex);
			if (!_stream) return;

			if (!SDL_PauseAudioStreamDevice(_stream)) lose("pause");
			SDL_ClearAudioStream(_stream);
			_submitted = 0;
			_last_time = 0.0;
			_stopped = true;
		}

		void start() override
		{
			const std::lock_guard lock(_mutex);
			if (!_stream || !_stopped) return;

			if (!SDL_ResumeAudioStreamDevice(_stream))
			{
				lose("resume");
				return;
			}

			_resumed_ns = now_ns();
			_stopped = false;
		}

		void stop() override
		{
			const std::lock_guard lock(_mutex);
			if (!_stream || _stopped) return;

			_last_time = played_seconds();
			if (!SDL_PauseAudioStreamDevice(_stream)) lose("pause");
			_stopped = true;
		}

		void wait_for_buffer(const core::thread_event& wake_event, const std::chrono::milliseconds timeout) override
		{
			const auto start = steady::now();

			for (;;)
			{
				// Read before looking, so a take between the look and the sleep is not slept through.
				const auto seen = _pull.count.load();
				if (has_room() || take_signal(wake_event)) return;

				auto slice = wake_poll;

				if (timeout != std::chrono::milliseconds::max())
				{
					const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(steady::now() - start);
					const auto left = timeout - elapsed;
					if (left <= 0ms) return;
					slice = std::min(slice, left);
				}

				std::unique_lock lock(_pull.mutex);
				_pull.woken.wait_for(lock, slice, [&] { return _pull.count.load() != seen; });
			}
		}

		size_t write(const core::cspan samples) override
		{
			if (samples.empty()) return 0;

			const std::lock_guard lock(_mutex);
			if (!_stream) return 0;

			const auto frames = std::min<size_t>(samples.size / _frame_bytes, room_frames());
			return frames == 0 ? 0 : queue(samples.data, frames);
		}

		// Fills what room the stream has with silence, as the Windows endpoint fills its ring, so a caller with no
		// audio left keeps the clock running.
		void write_silence() override
		{
			const std::lock_guard lock(_mutex);
			if (!_stream) return;

			static const std::array<uint8_t, 65536> silence{};
			size_t room = room_frames();

			while (room > 0)
			{
				const auto frames = std::min<size_t>(room, silence.size() / _frame_bytes);
				if (queue(silence.data(), frames) == 0) return;
				room -= frames;
			}
		}

		void set_volume(const float x) override
		{
			if (!std::isfinite(x)) return;

			const auto gain = std::clamp(x, 0.0f, 1.0f);
			const std::lock_guard lock(_mutex);
			if (!_stream || gain == _gain) return;

			if (SDL_SetAudioStreamGain(_stream, gain)) _gain = gain;
			else core::log_once("audio", std::format("Cannot set the volume: {}", SDL_GetError()));
		}
	};
}

namespace platform::sdl_detail
{
	void begin_audio()
	{
		auto& audio = audio_system::get();
		const std::lock_guard lock(audio.mutex);
		audio.closed = false;
#ifdef __APPLE__
		// macOS expects SDL subsystem initialization on the main thread rather than lazily from a worker.
		audio.start();
#endif
	}

	void end_audio()
	{
		auto& audio = audio_system::get();
		const std::lock_guard lock(audio.mutex);
		audio.closed = true;

		for (auto* const output : audio.outputs) output->close();

		if (std::exchange(audio.started, false)) SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}

	// SDL reports a device it has lost by its own id, or by an output's, and an output on either is lost.
	void audio_event(const SDL_Event& event)
	{
		if (event.type != SDL_EVENT_AUDIO_DEVICE_REMOVED) return;

		auto& audio = audio_system::get();
		const std::lock_guard lock(audio.mutex);

		for (auto* const output : audio.outputs) output->device_removed(event.adevice.which);
	}

	SDL_AudioStream* test_audio_stream(const platform::audio_output& output)
	{
		const auto* const sdl = output.backend() == platform::audio_backend::sdl
		                            ? static_cast<const sdl_audio_output*>(&output)
		                            : nullptr;
		return sdl ? sdl->test_stream() : nullptr;
	}
}

platform::audio_output_ptr platform::create_audio_output(const std::string_view device_id, const double ring_seconds)
{
	auto& audio = audio_system::get();
	const std::lock_guard lock(audio.mutex);
	if (!audio.start()) return nullptr;

	auto device = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;

	if (!device_id.empty())
	{
		device = device_named(device_id);

		if (device == 0)
		{
			core::log_once("audio", std::format("Playback device '{}' is not there; using the default", device_id));
			device = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
		}
	}

	// A device that will not open gives way to the default one, as the Windows endpoint does.
	auto output = std::make_shared<sdl_audio_output>();
	const auto opened = output->open(device, ring_seconds) ||
	                    (device != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK &&
	                     output->open(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, ring_seconds));
	if (!opened) return nullptr;

	output->register_output();
	return output;
}

std::vector<platform::sound_device> platform::list_audio_playback_devices()
{
	std::vector<sound_device> result;

	{
		auto& audio = audio_system::get();
		const std::lock_guard lock(audio.mutex);

		if (audio.start())
			for (auto& device : playback_devices()) result.push_back({device.name, device.name});
	}

	if (result.empty()) core::log_once("list_audio_playback_devices", "No sound endpoints found.");

	return result;
}
