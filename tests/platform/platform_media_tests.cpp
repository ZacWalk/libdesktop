// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for platform media services and core pixel blending.

#include "libdesktop/platform.h"
#include "test.h"

#include <array>
#include <cstring>
#include <future>
#include <random>
#include <thread>
#include <utility>

using namespace std::literals;

namespace
{
	std::vector<uint8_t> bmp_fixture()
	{
		// A two-pixel, one-row 24-bit BMP: blue then green, with the required four-byte row padding.
		std::vector<uint8_t> bytes(14 + 40 + 8, 0);
		auto word = [&](const size_t offset, const uint16_t value)
		{
			bytes[offset] = static_cast<uint8_t>(value);
			bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
		};
		auto dword = [&](const size_t offset, const uint32_t value)
		{
			word(offset, static_cast<uint16_t>(value));
			word(offset + 2, static_cast<uint16_t>(value >> 16));
		};
		word(0, 0x4d42);
		dword(2, static_cast<uint32_t>(bytes.size()));
		dword(10, 54);
		dword(14, 40);
		dword(18, 2);
		dword(22, 1);
		word(26, 1);
		word(28, 24);
		dword(34, 8);
		bytes[54] = 0xff;
		bytes[55] = 0;
		bytes[56] = 0;
		bytes[57] = 0;
		bytes[58] = 0xff;
		bytes[59] = 0;
		return bytes;
	}
	std::vector<uint8_t> wav_fixture()
	{
		// RIFF/WAVE, PCM 8-bit mono at 8 kHz, two frames.
		std::vector<uint8_t> bytes(46, 0);
		auto word = [&](const size_t offset, const uint16_t value)
		{
			bytes[offset] = static_cast<uint8_t>(value);
			bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
		};
		auto dword = [&](const size_t offset, const uint32_t value)
		{
			word(offset, static_cast<uint16_t>(value));
			word(offset + 2, static_cast<uint16_t>(value >> 16));
		};
		std::memcpy(bytes.data(), "RIFF", 4);
		dword(4, 38);
		std::memcpy(bytes.data() + 8, "WAVEfmt ", 8);
		dword(16, 16);
		word(20, 1);
		word(22, 1);
		dword(24, 8000);
		dword(28, 8000);
		word(32, 1);
		word(34, 8);
		std::memcpy(bytes.data() + 36, "data", 4);
		dword(40, 2);
		bytes[44] = 128;
		bytes[45] = 255;
		return bytes;
	}

	void should_match_bgra_blend_backends()
	{
		std::mt19937 generator(0x5eed1234u);
		std::array<uint32_t, 17> input{};
		for (auto& pixel : input) pixel = generator();
		const auto foreground = core::rgba(37, 149, 231, 173);

		auto scalar = input;
		core::blend_constant_bgra(scalar, foreground, core::pixel_backend::scalar);
		auto automatic = input;
		core::blend_constant_bgra(automatic, foreground);
		for (size_t i = 0; i < scalar.size(); ++i)
			assert_equal(scalar[i], automatic[i], "automatic BGRA blend", "backend result");

		if (core::has_sse2())
		{
			auto sse2 = input;
			core::blend_constant_bgra(sse2, foreground, core::pixel_backend::sse2);
			for (size_t i = 0; i < scalar.size(); ++i)
				assert_equal(scalar[i], sse2[i], "SSE2 BGRA blend", "backend result");
		}
		if (core::has_avx2())
		{
			auto avx2 = input;
			core::blend_constant_bgra(avx2, foreground, core::pixel_backend::avx2);
			for (size_t i = 0; i < scalar.size(); ++i)
				assert_equal(scalar[i], avx2[i], "AVX2 BGRA blend", "backend result");
		}

		std::array<uint32_t, 17> first{}, second{}, scalar_interpolation{}, automatic_interpolation{};
		for (auto& pixel : first) pixel = generator();
		for (auto& pixel : second) pixel = generator();
		core::interpolate_bgra(first, second, scalar_interpolation, 93, core::pixel_backend::scalar);
		core::interpolate_bgra(first, second, automatic_interpolation, 93);
		for (size_t i = 0; i < scalar_interpolation.size(); ++i)
			assert_equal(scalar_interpolation[i], automatic_interpolation[i], "automatic interpolation",
			             "backend result");
		if (core::has_sse2())
		{
			std::array<uint32_t, 17> sse2{};
			core::interpolate_bgra(first, second, sse2, 93, core::pixel_backend::sse2);
			for (size_t i = 0; i < scalar_interpolation.size(); ++i)
				assert_equal(scalar_interpolation[i], sse2[i], "SSE2 interpolation", "backend result");
		}
		if (core::has_avx2())
		{
			std::array<uint32_t, 17> avx2{};
			core::interpolate_bgra(first, second, avx2, 93, core::pixel_backend::avx2);
			for (size_t i = 0; i < scalar_interpolation.size(); ++i)
				assert_equal(scalar_interpolation[i], avx2[i], "AVX2 interpolation", "backend result");
		}
		std::array<uint32_t, 19> bounded;
		bounded.fill(0xdeadbeefu);
		core::interpolate_bgra(first, second, std::span<uint32_t>(bounded).first(17), 93, core::pixel_backend::scalar);
		assert_equal(0xdeadbeefu, bounded[17], "interpolation tail", "destination bounds");
		assert_equal(0xdeadbeefu, bounded[18], "interpolation tail", "destination bounds");

		bool refused = false;
		try
		{
			core::interpolate_bgra({}, {}, {}, 257);
		}
		catch (const std::invalid_argument&)
		{
			refused = true;
		}
		assert_equal(true, refused, "invalid interpolation fraction", "range check");
	}

	void should_keep_sound_creation_honest()
	{
		platform::sound_shutdown();
		assert_equal(true, platform::create_sound_buffer(std::span<const uint8_t>{}) == nullptr, "sound before init",
		             "lifecycle");
		assert_equal(true, platform::create_audio_stream(0, 1) == nullptr, "invalid stream rate", "validation");

		const auto wav = wav_fixture();
		const auto truncated = std::span<const uint8_t>(wav.data(), 20);
		assert_equal(true, platform::create_sound_buffer(truncated) == nullptr, "truncated WAV", "input validation");
		const bool initialized = platform::sound_init();
		if (!initialized)
		{
			assert_equal(true, platform::create_sound_buffer(wav) == nullptr, "missing endpoint", "honest failure");
			assert_equal(true, platform::create_audio_stream(8000, 1) == nullptr, "missing endpoint", "honest failure");
			return;
		}

		auto sound = platform::create_sound_buffer(wav);
		assert_equal(true, sound != nullptr, "valid WAV sound", "mixer creation");
		if (sound)
		{
			sound->set_frequency(8000);
			sound->set_volume(0.5f);
			sound->set_pan(0.0f);
			sound->play();
			sound->stop();
			assert_equal(true, sound->play_position().has_value(), "sound cursor", "mixer state");
		}

		assert_equal(true, platform::create_audio_stream(8000, 0) == nullptr, "zero-channel stream", "validation");
		assert_equal(true, platform::create_audio_stream(8000, 1, 0) == nullptr, "zero-queue stream", "validation");
		auto stream = platform::create_audio_stream(8000, 1, 2);
		assert_equal(true, stream != nullptr, "valid audio stream", "mixer creation");
		if (stream)
		{
			// 500 ms at 8 kHz so the background mixer thread cannot drain the block before queued_blocks() is read.
			const std::vector<int16_t> samples(4000, 0);
			assert_equal(true, stream->write(samples), "stream write", "queue state");
			assert_equal(1, stream->queued_blocks(), "queued stream block", "queue state");
			stream->stop();
			assert_equal(0, stream->queued_blocks(), "stopped stream", "queue state");
		}
		platform::sound_shutdown();
	}

	void should_preserve_public_audio_lifecycle()
	{
		platform::sound_shutdown();
		const auto initialized = platform::sound_init();
		if (!initialized)
		{
			assert_equal(true, platform::create_sound_buffer(wav_fixture()) == nullptr, "audio unavailable honestly");
			assert_equal(true, platform::create_audio_stream(8000, 1) == nullptr, "stream unavailable honestly");
			return;
		}

		auto sound = platform::create_sound_buffer(wav_fixture());
		assert_equal(true, sound != nullptr, "public sound created");
		if (sound)
		{
			sound->set_volume(0.0f);
			sound->set_frequency(8000);
			sound->set_pan(0.0f);
			sound->play(true);
			const auto before = sound->play_position();
			std::this_thread::sleep_for(40ms);
			assert_equal(true, sound->play_position().has_value(), "playing sound keeps a cursor");
			sound->set_play_position(1);
			assert_equal(true, sound->play_position().value_or(0) >= 1, "sound seek");
			sound->stop();
			assert_equal(true, sound->play_position().has_value(), "stopped sound keeps its cursor");
			(void)before;
		}

		auto stream = platform::create_audio_stream(8000, 1, 3);
		assert_equal(true, stream != nullptr, "public stream created");
		if (stream)
		{
			assert_equal(false, stream->write({}), "empty stream write refused");
			const std::array<int16_t, 2> samples{0, 32767};
			assert_equal(true, stream->write(samples), "stream block accepted");
			assert_equal(1, stream->queued_blocks(), "stream block queued");
			stream->stop();
			assert_equal(0, stream->queued_blocks(), "stream stop drains queue");
		}

		// Existing voices remain valid across shutdown; new creation does not.
		sound = platform::create_sound_buffer(wav_fixture());
		assert_equal(true, sound != nullptr, "held sound created");
		if (sound)
		{
			sound->set_volume(0.0f);
			sound->play(true);
			platform::sound_shutdown();
			assert_equal(true, platform::create_sound_buffer(wav_fixture()) == nullptr, "shutdown refuses new sound");
			assert_equal(true, sound->play_position().has_value(), "held sound survives shutdown");
			sound->stop();
		}
	}

	// A thread that feeds a stream waits for room as one that feeds an output does: the wake and the timeout end the
	// wait while the stream is full, and the mixer playing its block out ends it with room.
	void should_wait_for_room_in_a_stream()
	{
		platform::sound_shutdown();
		if (!platform::sound_init())
		{
			assert_equal(true, platform::create_audio_stream(8000, 1, 1) == nullptr, "no stream without a device",
			             "stream wait");
			return;
		}

		const auto stream = platform::create_audio_stream(8000, 1, 1);
		assert_equal(true, stream != nullptr, "a stream", "stream wait");

		if (stream)
		{
			stream->set_volume(0.0f);
			// A second of sound, which the mixer takes at the stream's rate.
			const std::vector<int16_t> block(8000);
			const core::thread_event wake(true, false);
			assert_equal(true, stream->write(block), "a block fills it", "stream wait");

			wake.set();
			stream->wait_for_buffer(wake, 5s);
			assert_equal(false, stream->can_write(), "a set wake ends the wait while it is full", "stream wait");

			wake.reset();
			const auto start = core::now();
			stream->wait_for_buffer(wake, 50ms);
			assert_equal(true, core::now() - start >= 0.03, "and so does the timeout", "stream wait");

			stream->wait_for_buffer(wake, 5s);
			assert_equal(true, stream->can_write(), "as the block plays out, with room", "stream wait");
		}

		platform::sound_shutdown();
	}

	void should_preserve_image_limits_and_probe()
	{
		const auto bytes = bmp_fixture();
		const std::span<const uint8_t> encoded(bytes.data(), bytes.size());
		const auto loaded = platform::load_image_memory(encoded, {});
		assert_equal(true, loaded.success(), "BMP decode", "image service");
		if (loaded.image)
		{
			const auto dimensions = loaded.image->dimensions();
			assert_equal(2, dimensions.cx, "decoded width", "surface dimensions");
			assert_equal(1, dimensions.cy, "decoded height", "surface dimensions");
			assert_equal(0xff0000ffu, loaded.image->get_pixel(0, 0), "an opaque blue", "BGRA pixels");
			assert_equal(0xff00ff00u, loaded.image->get_pixel(1, 0), "an opaque green", "BGRA pixels");
		}
		const auto extensions = platform::installed_image_extensions();
		assert_equal(true, std::ranges::find(extensions, ".bmp") != extensions.end(), "BMP extension", "image service");
		const auto probe = platform::probe_image_memory(encoded);
		assert_equal(true, probe.has_value(), "BMP probe", "image service");
		if (probe)
		{
			assert_equal(2u, probe->width, "probed width", "metadata");
			assert_equal(1u, probe->height, "probed height", "metadata");
			assert_equal(true, probe->container == "bmp", "probed container", "metadata");
		}

		platform::image_load_options limited;
		limited.max_decoded_bytes = 7;
		const auto refused = platform::load_image_memory(encoded, limited);
		assert_equal(true, refused.error == platform::image_load_error::too_large, "decoded-byte limit",
		             "bounded image service");

		platform::image_load_options thumbnail_options;
		thumbnail_options.thumbnail = true;
		thumbnail_options.target_width = thumbnail_options.target_height = 1;
		thumbnail_options.max_decoded_bytes = 4;
		std::vector<std::pair<uint64_t, uint64_t>> progress;
		thumbnail_options.progress = [&](const uint64_t done, const uint64_t total)
		{
			progress.emplace_back(done, total);
		};
		const auto thumbnail = platform::load_image_memory(encoded, thumbnail_options);
		assert_equal(true, thumbnail.success(), "image thumbnail", "bounded image service");
		assert_equal(2, static_cast<int>(progress.size()), "image progress callbacks", "bounded image service");

		platform::image_load_options cancelled;
		cancelled.cancelled = []
		{
			return true;
		};
		const auto stopped = platform::load_image_memory(encoded, cancelled);
		assert_equal(true, stopped.error == platform::image_load_error::cancelled, "image cancellation",
		             "bounded image service");
	}

	// A screenshot is saved and returned as PNG: the pixels come back as they went in, opaque or clear, and a window's
	// flat ground takes little room.
	void should_encode_a_surface_as_png()
	{
		constexpr std::array<core::color32, 6> colours{0xff0000ffu, 0xff00ff00u, 0xffff0000u,
		                                               0xff123456u, 0xffffffffu, 0x00000000u};
		core::surface pixels;
		pixels.alloc(3, 2, core::pixel_format::bgra8);
		for (auto i = 0; i < 6; ++i) pixels.set_pixel(i % 3, i / 3, colours[i]);

		const auto png = platform::encode_png(pixels.view());
		assert_equal(true, png.size() > 8 && std::memcmp(png.data(), "\x89PNG\r\n\x1a\n", 8) == 0, "a PNG's signature");
		const auto decoded = platform::load_image_memory(png);
		assert_equal(true, decoded && decoded->dimensions() == core::sizei(3, 2), "decodes at its size");
		for (auto i = 0; decoded && i < 6; ++i)
		{
			const auto got = decoded->get_pixel(i % 3, i / 3);
			if (colours[i] >> 24 == 0) assert_equal(0u, got >> 24, std::format("pixel {}", i), "a clear pixel's alpha");
			else assert_equal(colours[i], got, std::format("pixel {}", i), "the pixels it was given");
		}

		core::surface ground;
		ground.alloc(512, 512, core::pixel_format::bgrx8);
		for (auto y = 0; y < 512; ++y)
			for (auto x = 0; x < 512; ++x) ground.set_pixel(x, y, y < 32 ? 0xff202020u : 0xfff0f0f0u);
		const auto flat = platform::encode_png(ground.view());
		assert_equal(true, !flat.empty() && flat.size() < 16 * 1024, std::format("{} bytes", flat.size()),
		             "compressed");

		// A picture whose ground is clear - white with no alpha, as a capture cleared to it holds - is written opaque
		// through a view that reads its fourth bytes as padding, with no copy made.
		auto opaque_view = pixels.view();
		opaque_view.format = core::pixel_format::bgrx8;
		const auto opaque = platform::load_image_memory(platform::encode_png(opaque_view));
		assert_equal(true, opaque && opaque->get_pixel(2, 1) >> 24 == 0xffu, "a bgrx8 view is written opaque");

		core::surface planar;
		planar.alloc(4, 4, core::pixel_format::nv12);
		assert_equal(true, platform::encode_png(planar.view()).empty(), "a planar surface is refused");
	}
}

void register_platform_media_tests(test_registry& tests)
{
	tests.add("Should match BGRA blend backends"s, should_match_bgra_blend_backends);
	tests.add("Should keep sound creation honest"s, should_keep_sound_creation_honest);
	tests.add("Should preserve public audio lifecycle"s, should_preserve_public_audio_lifecycle);
	tests.add("Should wait for room in a stream"s, should_wait_for_room_in_a_stream);
	tests.add("Should preserve image limits and probe"s, should_preserve_image_limits_and_probe);
	tests.add("Should encode a surface as PNG"s, should_encode_a_surface_as_png);
}
