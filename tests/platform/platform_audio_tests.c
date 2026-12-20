// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the audio suite. The shared mixer, held to the golden bytes of platform_audio_golden.h - each case's voices
// made from fresh state in the order given and rendered into the case's format - and what its streams refuse; then the
// playback devices, outputs, sounds and streams on the system's default endpoint, each from the test's allocator, which
// a machine with no endpoint answers DD_UNSUPPORTED to.

#include "platform_tests.h"

#include "pf_audio_mix.h"
#include "platform_audio_golden.h"

#include <stdio.h>
#include <string.h>

/* ---- The mixer, against its golden bytes ------------------------------------------------------------------------ */

static uint8_t block_bytes[8192];
static uint8_t rendered[8192];

/* The samples as the little-endian bytes a stream takes, whatever the host's order. */
static dd_view_u8 le16_bytes(const dd_view_i16 samples, const dd_slice_u8 out)
{
	const size_t n = samples.len <= out.len / 2 ? samples.len : out.len / 2;
	for (size_t i = 0; i < n; ++i)
	{
		const uint16_t v = (uint16_t)samples.p[i];
		out.p[i * 2] = (uint8_t)v;
		out.p[i * 2 + 1] = (uint8_t)(v >> 8);
	}
	return dd_view_u8_make(out.p, n * 2);
}

enum
{
	MIX_VOICES = 8
};

static void render_case(dd_test* t, const pf_golden_case* c)
{
	pf_mixer* mixer = (pf_mixer*)dd_alloc(t->alloc, sizeof(pf_mixer));
	if (!DD_EXPECT(t, mixer != NULL))
	{
		return;
	}
	memset(mixer, 0, sizeof *mixer);
	pf_mix_sound* sounds[MIX_VOICES];
	pf_mix_stream* streams[MIX_VOICES];
	size_t sound_count = 0;
	size_t stream_count = 0;
	for (size_t i = 0; i < c->voice_count && i < MIX_VOICES; ++i)
	{
		const pf_golden_voice* v = &c->voices[i];
		if (v->kind == PF_MIX_SOUND)
		{
			pf_wav wav;
			memset(&wav, 0, sizeof wav);
			if (!DD_EXPECT_OK(t, pf_wav_parse(dd_view_u8_make(v->wav, v->wav_len), &wav)))
			{
				continue;
			}
			pf_mix_sound* sound = NULL;
			if (!DD_EXPECT_OK(t, pf_mix_sound_create(&wav, t->alloc, &sound)))
			{
				continue;
			}
			sounds[sound_count++] = sound;
			if (v->hz != 0)
			{
				pf_mix_sound_set_frequency(sound, v->hz);
			}
			pf_mix_sound_set_volume(sound, v->volume);
			pf_mix_sound_set_pan(sound, v->pan);
			if (v->has_position)
			{
				pf_mix_sound_set_position(sound, v->position);
			}
			pf_mix_sound_play(sound, v->loop);
			DD_EXPECT(t, pf_mix_add(mixer, sound, PF_MIX_SOUND));
		}
		else
		{
			pf_mix_stream* stream = NULL;
			if (!DD_EXPECT_OK(t, pf_mix_stream_create(v->sample_rate, v->channels, 4, NULL, NULL, t->alloc, &stream)))
			{
				continue;
			}
			streams[stream_count++] = stream;
			for (size_t b = 0; b < v->block_count; ++b)
			{
				const pf_golden_block* block = &v->blocks[b];
				const dd_view_u8 bytes = le16_bytes(dd_view_i16_make(block->samples, block->count),
				                                    dd_slice_u8_make(block_bytes, sizeof block_bytes));
				DD_EXPECT(t, pf_mix_stream_write(stream, bytes));
			}
			pf_mix_stream_set_volume(stream, v->volume);
			DD_EXPECT(t, pf_mix_add(mixer, stream, PF_MIX_STREAM));
		}
	}
	pf_mix_format format;
	format.sample_rate = c->output_rate;
	format.channels = c->output_channels;
	format.kind = c->output_kind;
	const size_t render = (size_t)c->frames * pf_mix_frame_bytes(format);
	const size_t total = render * c->renders;
	if (DD_EXPECT(t, total <= sizeof rendered))
	{
		memset(rendered, 0, total);
		for (uint32_t r = 0; r < c->renders; ++r)
		{
			pf_mix_render(mixer, format, c->frames, rendered + (size_t)r * render);
		}
		DD_EXPECT_EQ_U64(t, c->expected_len, total);
		size_t at = 0;
		const size_t n = total < c->expected_len ? total : c->expected_len;
		while (at < n && rendered[at] == c->expected[at])
		{
			++at;
		}
		if (at != n)
		{
			char what[128];
			(void)snprintf(what, sizeof what, "%s differs at byte %u of %u", c->name, (unsigned)at,
			               (unsigned)c->expected_len);
			dd_test_failed_at(t, __FILE__, __LINE__, what);
		}
		else
		{
			DD_EXPECT(t, true);
		}
	}
	for (size_t i = 0; i < sound_count; ++i)
	{
		pf_mix_remove(mixer, sounds[i]);
		pf_mix_sound_destroy(sounds[i]);
	}
	for (size_t i = 0; i < stream_count; ++i)
	{
		pf_mix_remove(mixer, streams[i]);
		pf_mix_stream_destroy(streams[i]);
	}
	dd_free(t->alloc, mixer, sizeof(pf_mixer));
}

static void test_mix_case(dd_test* t, const char* name)
{
	for (size_t i = 0; i < pf_golden_case_count; ++i)
	{
		if (strcmp(pf_golden_cases[i].name, name) == 0)
		{
			render_case(t, &pf_golden_cases[i]);
			return;
		}
	}
	dd_test_failed_at(t, __FILE__, __LINE__, "no golden case of that name");
}

static void test_mix_0(dd_test* t)
{
	test_mix_case(t, "sound_pcm16_mono_pass_through_stereo_s16");
}

static void test_mix_1(dd_test* t)
{
	test_mix_case(t, "sound_pcm8_mono_pitched_mono_f32_two_renders");
}

static void test_mix_2(dd_test* t)
{
	test_mix_case(t, "sound_pcm24_stereo_loop_stereo_s32");
}

static void test_mix_3(dd_test* t)
{
	test_mix_case(t, "sound_float32_mono_position_nan_stereo_f32");
}

static void test_mix_4(dd_test* t)
{
	test_mix_case(t, "sound_extensible16_stereo_half_pitch_stereo_s16");
}

static void test_mix_5(dd_test* t)
{
	test_mix_case(t, "stream_mono_blocks_run_out_stereo_s16");
}

static void test_mix_6(dd_test* t)
{
	test_mix_case(t, "stream_stereo_22050_to_mono_48000_s16");
}

static void test_mix_7(dd_test* t)
{
	test_mix_case(t, "sound_and_stream_clamped_stereo_f32_two_renders");
}

static void test_mix_8(dd_test* t)
{
	test_mix_case(t, "stream_mono_three_blocks_half_gain_mono_s32_two_renders");
}

static void test_a_stream_refuses_what_it_cannot_take(dd_test* t)
{
	pf_mix_stream* stream = NULL;
	if (!DD_EXPECT_OK(t, pf_mix_stream_create(8000, 2, 2, NULL, NULL, t->alloc, &stream)))
	{
		return;
	}
	static const uint8_t partial[6] = {0};
	static const uint8_t frame[4] = {0};
	DD_EXPECT(t, !pf_mix_stream_write(stream, dd_view_u8_make(NULL, 0)));
	DD_EXPECT(t, !pf_mix_stream_write(stream, dd_view_u8_make(partial, sizeof partial)));
	DD_EXPECT_EQ_U64(t, 0, pf_mix_stream_queued(stream));
	DD_EXPECT(t, pf_mix_stream_write(stream, dd_view_u8_make(frame, sizeof frame)));
	DD_EXPECT(t, pf_mix_stream_write(stream, dd_view_u8_make(frame, sizeof frame)));
	DD_EXPECT(t, !pf_mix_stream_can_write(stream));
	DD_EXPECT(t, !pf_mix_stream_write(stream, dd_view_u8_make(frame, sizeof frame)));
	DD_EXPECT_EQ_U64(t, 2, pf_mix_stream_queued(stream));
	pf_mix_stream_destroy(stream);
}

static dd_status make_a_mix_sound(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	const pf_golden_voice* v = &pf_golden_cases[0].voices[0];
	pf_wav wav;
	memset(&wav, 0, sizeof wav);
	dd_status status = pf_wav_parse(dd_view_u8_make(v->wav, v->wav_len), &wav);
	pf_mix_sound* sound = NULL;
	if (status == DD_OK)
	{
		status = pf_mix_sound_create(&wav, alloc, &sound);
	}
	if (status == DD_OK)
	{
		pf_mix_sound_destroy(sound);
	}
	return status;
}

static void test_a_mix_sound_refused_each_allocation(dd_test* t)
{
	dd_test_refuse_each(t, make_a_mix_sound, NULL);
}

static dd_status make_a_mix_stream(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	pf_mix_stream* stream = NULL;
	dd_status status = pf_mix_stream_create(22050, 2, 4, NULL, NULL, alloc, &stream);
	if (status == DD_OK)
	{
		static const uint8_t frames[64] = {0};
		/* A block larger than the ring was made for grows it, from the same allocator. */
		if (!pf_mix_stream_write(stream, dd_view_u8_make(frames, sizeof frames)))
		{
			status = DD_NO_MEMORY;
		}
		pf_mix_stream_destroy(stream);
	}
	return status;
}

static void test_a_mix_stream_refused_each_allocation(dd_test* t)
{
	dd_test_refuse_each(t, make_a_mix_stream, NULL);
}

/* ---- The system's endpoints ------------------------------------------------------------------------------------- */

static uint8_t wav_storage[44 + 16000 * 2];
static int16_t samples[16000];

/* A PCM WAV file of 16-bit samples, in wav_storage. */
static dd_view_u8 wav16(uint32_t rate, uint16_t channels, const dd_view_i16 data)
{
	const uint32_t bytes = (uint32_t)(data.len * 2);
	uint8_t* b = wav_storage;
	memset(b, 0, 44);
	memcpy(b, "RIFF", 4);
	const uint32_t riff = 36 + bytes;
	const uint32_t byte_rate = rate * channels * 2u;
	const uint16_t align = (uint16_t)(channels * 2u);
	const uint32_t values32[5] = {riff, 16, rate, byte_rate, bytes};
	const size_t at32[5] = {4, 16, 24, 28, 40};
	for (size_t i = 0; i < 5; ++i)
	{
		b[at32[i]] = (uint8_t)values32[i];
		b[at32[i] + 1] = (uint8_t)(values32[i] >> 8);
		b[at32[i] + 2] = (uint8_t)(values32[i] >> 16);
		b[at32[i] + 3] = (uint8_t)(values32[i] >> 24);
	}
	memcpy(b + 8, "WAVEfmt ", 8);
	b[20] = 1;
	b[22] = (uint8_t)channels;
	b[32] = (uint8_t)align;
	b[34] = 16;
	memcpy(b + 36, "data", 4);
	(void)le16_bytes(data, dd_slice_u8_make(b + 44, sizeof wav_storage - 44));
	return dd_view_u8_make(b, 44 + (size_t)bytes);
}

static size_t playback_count(void)
{
	pf_audio_device one;
	pf_audio_device_slice slice;
	slice.p = &one;
	slice.len = 1;
	size_t count = 0;
	(void)pf_audio_devices(slice, &count);
	return count;
}

static bool no_endpoint(dd_test* t)
{
	if (playback_count() == 0)
	{
		dd_test_note(t, "this machine has no playback endpoint, so the audio answers DD_UNSUPPORTED");
		return true;
	}
	return false;
}

static size_t frame_bytes_of(pf_audio_format format)
{
	return (format.sample_format == PF_SAMPLE_S16 ? 2u : 4u) * format.channels;
}

static double seconds_since(uint64_t start_ns)
{
	return (double)(sys_monotonic_ns() - start_ns) / 1e9;
}

static void test_the_playback_devices(dd_test* t)
{
	static pf_audio_device devices[32];
	pf_audio_device_slice slice;
	slice.p = devices;
	slice.len = 32;
	size_t count = 0;
	const dd_status status = pf_audio_devices(slice, &count);
	if (count == 0)
	{
		DD_EXPECT(t, (pf_capabilities() & PF_CAP_AUDIO) == 0 || status != DD_OK);
		return;
	}
	DD_EXPECT_OK(t, status);
	DD_EXPECT(t, count <= 32);
	DD_EXPECT(t, devices[0].current);
	uint32_t unnamed = 0;
	uint32_t twice = 0;
	for (size_t i = 0; i < count && i < 32; ++i)
	{
		if (devices[i].id[0] == 0 || devices[i].name[0] == 0)
		{
			++unnamed;
		}
		for (size_t j = 0; j < i; ++j)
		{
			if (strcmp(devices[i].id, devices[j].id) == 0)
			{
				++twice;
			}
		}
		if (i != 0)
		{
			DD_EXPECT(t, !devices[i].current);
		}
	}
	DD_EXPECT_EQ_U64(t, 0, unnamed);
	DD_EXPECT_EQ_U64(t, 0, twice);
	static pf_audio_device again[32];
	slice.p = again;
	size_t again_count = 0;
	DD_EXPECT_OK(t, pf_audio_devices(slice, &again_count));
	DD_EXPECT_EQ_U64(t, count, again_count);
	DD_EXPECT(t, strcmp(devices[0].id, again[0].id) == 0);
	pf_audio_device one;
	slice.p = &one;
	slice.len = 1;
	size_t total = 0;
	DD_EXPECT_STATUS(t, count == 1 ? DD_OK : DD_TOO_SMALL, pf_audio_devices(slice, &total));
	DD_EXPECT_EQ_U64(t, count, total);
}

static void test_an_output_opens_in_its_own_format(dd_test* t)
{
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	const dd_status status = pf_audio_output_open(dd_string_make(NULL, 0), 0.0, &locked.alloc, &out);
	if (no_endpoint(t))
	{
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, status);
		DD_EXPECT_EQ_U64(t, 0, out.native);
		return;
	}
	if (!DD_EXPECT_OK(t, status))
	{
		return;
	}
	const pf_audio_format format = pf_audio_output_format(&out);
	DD_EXPECT(t, format.sample_rate >= 8000 && format.sample_rate <= 768000);
	DD_EXPECT(t, format.channels >= 1 && format.channels <= 8);
	DD_EXPECT(t, format.sample_format != PF_SAMPLE_NONE);
	uint32_t speakers = 0;
	for (uint64_t mask = format.channel_mask; mask != 0; mask &= mask - 1)
	{
		++speakers;
	}
	DD_EXPECT(t, format.channel_mask == 0 || speakers == format.channels);
	DD_EXPECT(t, pf_audio_output_stopped(&out));
	DD_EXPECT(t, !pf_audio_output_lost(&out));
	DD_EXPECT_NEAR(t, 0.0, pf_audio_output_time(&out), 0.0);
	const size_t frame = frame_bytes_of(format);
	static uint8_t more[768000 * 8 * 4 / 8];
	const size_t want = (size_t)format.sample_rate * frame <= sizeof more ? (size_t)format.sample_rate * frame
	                                                                      : sizeof more;
	memset(more, 0, want);
	const size_t taken = pf_audio_output_write(&out, dd_view_u8_make(more, want));
	DD_EXPECT(t, taken > 0 && taken < want && taken % frame == 0);
	DD_EXPECT_EQ_U64(t, 0, pf_audio_output_write(&out, dd_view_u8_make(NULL, 0)));
	pf_audio_output_close(&out);
	DD_EXPECT_EQ_U64(t, 0, out.native);
	pf_audio_output_close(&out);
}

static void test_the_clock_is_of_what_was_played(dd_test* t)
{
	if (no_endpoint(t))
	{
		DD_EXPECT(t, true);
		return;
	}
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	if (!DD_EXPECT_OK(t, pf_audio_output_open(dd_string_make(NULL, 0), 0.0, &locked.alloc, &out)))
	{
		return;
	}
	const pf_audio_format format = pf_audio_output_format(&out);
	static uint8_t silence[76800 * 8 * 4 / 8];
	const size_t tenth = (size_t)(format.sample_rate / 10) * frame_bytes_of(format);
	const size_t len = tenth <= sizeof silence ? tenth : sizeof silence;
	memset(silence, 0, len);
	pf_audio_output_start(&out);
	DD_EXPECT(t, !pf_audio_output_stopped(&out));
	const uint64_t start = sys_monotonic_ns();
	while (pf_audio_output_time(&out) <= 0.05 && seconds_since(start) < 3.0)
	{
		(void)pf_audio_output_write(&out, dd_view_u8_make(silence, len));
		(void)pf_audio_output_wait(&out, 20);
	}
	DD_EXPECT(t, pf_audio_output_time(&out) > 0.05);
	const double before = pf_audio_output_time(&out);
	pf_audio_output_stop(&out);
	DD_EXPECT(t, pf_audio_output_stopped(&out));
	const double frozen = pf_audio_output_time(&out);
	DD_EXPECT(t, frozen >= before);
	sys_sleep_ms(60);
	DD_EXPECT_NEAR(t, frozen, pf_audio_output_time(&out), 0.0);
	pf_audio_output_reset(&out);
	DD_EXPECT(t, pf_audio_output_stopped(&out));
	DD_EXPECT_NEAR(t, 0.0, pf_audio_output_time(&out), 0.0);
	pf_audio_output_close(&out);
}

static void test_an_output_waits_for_room(dd_test* t)
{
	if (no_endpoint(t))
	{
		DD_EXPECT(t, true);
		return;
	}
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	if (!DD_EXPECT_OK(t, pf_audio_output_open(dd_string_make(NULL, 0), 0.0, &locked.alloc, &out)))
	{
		return;
	}
	const pf_audio_format format = pf_audio_output_format(&out);
	static uint8_t more[768000 * 8 * 4 / 8];
	const size_t second = (size_t)format.sample_rate * frame_bytes_of(format);
	const size_t len = second <= sizeof more ? second : sizeof more;
	memset(more, 0, len);
	size_t written = 0;
	uint64_t last_taken = sys_monotonic_ns();
	const uint64_t start = sys_monotonic_ns();
	while (seconds_since(last_taken) < 0.2 && seconds_since(start) < 5.0)
	{
		const size_t taken = pf_audio_output_write(&out, dd_view_u8_make(more, len));
		if (taken != 0)
		{
			written += taken;
			last_taken = sys_monotonic_ns();
		}
		sys_sleep_ms(5);
	}
	DD_EXPECT(t, written > 0);
	DD_EXPECT_EQ_U64(t, 0, pf_audio_output_write(&out, dd_view_u8_make(more, len)));
	uint64_t at = sys_monotonic_ns();
	DD_EXPECT_STATUS(t, DD_TIMEOUT, pf_audio_output_wait(&out, 80));
	DD_EXPECT(t, seconds_since(at) >= 0.07 && seconds_since(at) < 2.0);
	pf_audio_output_wake(&out);
	at = sys_monotonic_ns();
	DD_EXPECT_OK(t, pf_audio_output_wait(&out, 5000));
	DD_EXPECT(t, seconds_since(at) < 1.0);
	pf_audio_output_start(&out);
	at = sys_monotonic_ns();
	DD_EXPECT_OK(t, pf_audio_output_wait(&out, 5000));
	DD_EXPECT(t, seconds_since(at) < 3.0);
	DD_EXPECT(t, pf_audio_output_write(&out, dd_view_u8_make(more, len)) > 0);
	pf_audio_output_close(&out);
}

static bool both_play(const pf_sound* first, const pf_sound* second)
{
	uint32_t a = 0;
	uint32_t b = 0;
	return pf_sound_position(first, &a) && a != 0 && pf_sound_position(second, &b) && b != 0;
}

static void test_sounds_and_a_stream_play_on_the_default_output(dd_test* t)
{
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	if (no_endpoint(t))
	{
		for (size_t i = 0; i < 800; ++i)
		{
			samples[i] = 1000;
		}
		pf_sound sound;
		memset(&sound, 0, sizeof sound);
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
		                 pf_sound_create(wav16(8000, 1, dd_view_i16_make(samples, 800)), &locked.alloc, &sound));
		return;
	}
	for (size_t i = 0; i < 8000; ++i)
	{
		samples[i] = (i / 24) % 2 == 0 ? 6000 : -6000;
	}
	pf_sound first;
	pf_sound second;
	memset(&first, 0, sizeof first);
	memset(&second, 0, sizeof second);
	DD_EXPECT_OK(t, pf_sound_create(wav16(8000, 1, dd_view_i16_make(samples, 8000)), &locked.alloc, &first));
	for (size_t i = 0; i < 8000; ++i)
	{
		samples[i] = (i / 8) % 2 == 0 ? 6000 : -6000;
	}
	DD_EXPECT_OK(t, pf_sound_create(wav16(8000, 1, dd_view_i16_make(samples, 8000)), &locked.alloc, &second));
	pf_sound_set_volume(&first, 0.5f);
	pf_sound_set_pan(&first, -0.5f);
	pf_sound_set_frequency(&second, 16000);
	pf_sound_play(&first, true);
	pf_sound_play(&second, false);
	pf_audio_stream stream;
	memset(&stream, 0, sizeof stream);
	DD_EXPECT_OK(t, pf_audio_stream_open(48000, 2, 4, &locked.alloc, &stream));
	for (size_t i = 0; i < 2 * 2400; ++i)
	{
		samples[i] = 4000;
	}
	static uint8_t block[2 * 2400 * 2];
	const dd_view_u8 bytes = le16_bytes(dd_view_i16_make(samples, 2 * 2400), dd_slice_u8_make(block, sizeof block));
	DD_EXPECT(t, pf_audio_stream_write(&stream, bytes));
	DD_EXPECT(t, pf_audio_stream_write(&stream, bytes));
	DD_EXPECT_EQ_U64(t, 2, pf_audio_stream_queued(&stream));
	uint64_t start = sys_monotonic_ns();
	while (!both_play(&first, &second) && seconds_since(start) < 2.0)
	{
		sys_sleep_ms(5);
	}
	DD_EXPECT(t, both_play(&first, &second));
	start = sys_monotonic_ns();
	while (pf_audio_stream_queued(&stream) != 0 && seconds_since(start) < 3.0)
	{
		sys_sleep_ms(5);
	}
	DD_EXPECT_EQ_U64(t, 0, pf_audio_stream_queued(&stream));
	pf_sound_stop(&first);
	uint32_t stopped_at = 0;
	DD_EXPECT(t, pf_sound_position(&first, &stopped_at));
	sys_sleep_ms(60);
	uint32_t still_at = 0;
	DD_EXPECT(t, pf_sound_position(&first, &still_at) && still_at == stopped_at);
	pf_sound_destroy(&first);
	pf_sound_destroy(&second);
	pf_audio_stream_close(&stream);
	DD_EXPECT_EQ_U64(t, 0, first.native);
	DD_EXPECT_EQ_U64(t, 0, stream.native);
}

static void test_a_stream_waits_for_room(dd_test* t)
{
	if (no_endpoint(t))
	{
		DD_EXPECT(t, true);
		return;
	}
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	pf_audio_stream stream;
	memset(&stream, 0, sizeof stream);
	if (!DD_EXPECT_OK(t, pf_audio_stream_open(8000, 1, 1, &locked.alloc, &stream)))
	{
		return;
	}
	for (size_t i = 0; i < 8000 / 3; ++i)
	{
		samples[i] = 1000;
	}
	static uint8_t block[8000 / 3 * 2];
	const dd_view_u8 bytes = le16_bytes(dd_view_i16_make(samples, 8000 / 3), dd_slice_u8_make(block, sizeof block));
	DD_EXPECT(t, pf_audio_stream_write(&stream, bytes));
	DD_EXPECT(t, !pf_audio_stream_can_write(&stream));
	DD_EXPECT(t, !pf_audio_stream_write(&stream, bytes));
	DD_EXPECT_STATUS(t, DD_TIMEOUT, pf_audio_stream_wait(&stream, 50));
	pf_audio_stream_wake(&stream);
	DD_EXPECT_OK(t, pf_audio_stream_wait(&stream, 5000));
	const uint64_t start = sys_monotonic_ns();
	DD_EXPECT_OK(t, pf_audio_stream_wait(&stream, 5000));
	DD_EXPECT(t, seconds_since(start) < 3.0);
	DD_EXPECT(t, pf_audio_stream_write(&stream, bytes));
	pf_audio_stream_close(&stream);
}

static void test_what_audio_refuses(dd_test* t)
{
	pt_locked locked;
	pt_locked_init(&locked, t->alloc);
	static const uint8_t junk[8] = {'R', 'I', 'F', 'F', 0, 0, 0, 0};
	pf_sound sound;
	memset(&sound, 0, sizeof sound);
	DD_EXPECT(t, pf_sound_create(dd_view_u8_make(junk, sizeof junk), &locked.alloc, &sound) != DD_OK);
	DD_EXPECT_EQ_U64(t, 0, sound.native);
	pf_audio_stream stream;
	memset(&stream, 0, sizeof stream);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_audio_stream_open(0, 1, 2, &locked.alloc, &stream));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_audio_stream_open(8000, 3, 2, &locked.alloc, &stream));
	DD_EXPECT_EQ_U64(t, 0, stream.native);
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	const dd_status status = pf_audio_output_open(dd_string_make(NULL, 0), 1000.0, &locked.alloc, &out);
	DD_EXPECT_STATUS(t, playback_count() == 0 ? DD_UNSUPPORTED : DD_LIMIT, status);
	DD_EXPECT_EQ_U64(t, 0, out.native);
}

static const dd_test_case cases[] = {
	{"mix_sound_pcm16_mono_pass_through_stereo_s16", test_mix_0},
	{"mix_sound_pcm8_mono_pitched_mono_f32_two_renders", test_mix_1},
	{"mix_sound_pcm24_stereo_loop_stereo_s32", test_mix_2},
	{"mix_sound_float32_mono_position_nan_stereo_f32", test_mix_3},
	{"mix_sound_extensible16_stereo_half_pitch_stereo_s16", test_mix_4},
	{"mix_stream_mono_blocks_run_out_stereo_s16", test_mix_5},
	{"mix_stream_stereo_22050_to_mono_48000_s16", test_mix_6},
	{"mix_sound_and_stream_clamped_stereo_f32_two_renders", test_mix_7},
	{"mix_stream_mono_three_blocks_half_gain_mono_s32_two_renders", test_mix_8},
	{"stream_refuses_what_it_cannot_take", test_a_stream_refuses_what_it_cannot_take},
	{"mix_sound_refused", test_a_mix_sound_refused_each_allocation},
	{"mix_stream_refused", test_a_mix_stream_refused_each_allocation},
	{"devices", test_the_playback_devices},
	{"output_format", test_an_output_opens_in_its_own_format},
	{"clock", test_the_clock_is_of_what_was_played},
	{"wait_for_room", test_an_output_waits_for_room},
	{"mix_on_the_default_output", test_sounds_and_a_stream_play_on_the_default_output},
	{"stream_room", test_a_stream_waits_for_room},
	{"refuses_bad_input", test_what_audio_refuses},
};

const dd_test_suite pt_audio_suite = {"platform_audio", cases, sizeof cases / sizeof cases[0]};
