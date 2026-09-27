// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the audio mixer - WAV decoding, sounds, streams and the render that sums the voices. Each expression keeps
// its order and its types, so a float is the same float on every machine (tests/platform/platform_audio_golden.h).

#include "pf_audio_mix.h"

#include <math.h>
#include <string.h>

/* ---- Helpers ----------------------------------------------------------------------------------------------------- */

/* std::clamp's and std::min's order of comparisons, so a NaN is passed through as they pass it. */
static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static double clampd(double v, double lo, double hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static float minf(float a, float b)
{
	return b < a ? b : a;
}

static uint16_t read_u16(const uint8_t* p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t read_u32(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t four_cc(const char a, const char b, const char c, const char d)
{
	return (uint32_t)(uint8_t)a | ((uint32_t)(uint8_t)b << 8) | ((uint32_t)(uint8_t)c << 16) |
	       ((uint32_t)(uint8_t)d << 24);
}

enum
{
	PF_WAV_FORMAT_PCM = 1,
	PF_WAV_FORMAT_IEEE_FLOAT = 3,
	PF_WAV_FORMAT_EXTENSIBLE = 0xFFFE
};

/* KSDATAFORMAT_SUBTYPE_PCM and _IEEE_FLOAT begin with the format tag they stand for; these are the fourteen bytes that
   follow it in both. */
static const uint8_t ks_subtype_tail[14] = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80,
                                            0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};

/* The bounds XAudio2 puts on a voice's frequency ratio, which pitching is held to on every system. */
static const double min_ratio = 1.0 / 1024.0;
static const double max_ratio = 8.0;

/* ---- Formats ----------------------------------------------------------------------------------------------------- */

uint32_t pf_mix_frame_bytes(pf_mix_format format)
{
	if (format.sample_rate == 0 || format.channels == 0 || format.channels > 32 || format.kind == PF_MIX_NONE)
	{
		return 0;
	}
	return format.channels * (format.kind == PF_MIX_S16 ? 2u : 4u);
}

/* ---- The mixer --------------------------------------------------------------------------------------------------- */

static void sound_mix(pf_mix_sound* sound, float* bus, uint32_t frames, uint32_t bus_channels, uint32_t output_rate);
static void stream_mix(pf_mix_stream* stream, float* bus, uint32_t frames, uint32_t bus_channels, uint32_t output_rate);

bool pf_mix_add(pf_mixer* mixer, void* voice, pf_mix_voice_kind kind)
{
	if (mixer->count >= PF_MIX_VOICES)
	{
		return false;
	}
	mixer->voices[mixer->count].voice = voice;
	mixer->voices[mixer->count].kind = kind;
	++mixer->count;
	return true;
}

void pf_mix_remove(pf_mixer* mixer, const void* voice)
{
	for (uint32_t i = 0; i < mixer->count; ++i)
	{
		if (mixer->voices[i].voice != voice)
		{
			continue;
		}
		for (uint32_t j = i + 1; j < mixer->count; ++j)
		{
			mixer->voices[j - 1] = mixer->voices[j];
		}
		--mixer->count;
		return;
	}
}

void pf_mix_render(pf_mixer* mixer, pf_mix_format format, uint32_t frames, uint8_t* out)
{
	const uint32_t frame_bytes = pf_mix_frame_bytes(format);
	if (frame_bytes == 0)
	{
		return;
	}
	LD_CHECK(frames <= PF_MIX_BUS_FRAMES);
	const uint32_t bus_channels = format.channels < 2 ? format.channels : 2;

	memset(mixer->bus, 0, (size_t)frames * bus_channels * sizeof mixer->bus[0]);
	for (uint32_t v = 0; v < mixer->count; ++v)
	{
		const pf_mix_voice* entry = &mixer->voices[v];
		if (entry->kind == PF_MIX_SOUND)
		{
			sound_mix((pf_mix_sound*)entry->voice, mixer->bus, frames, bus_channels, format.sample_rate);
		}
		else
		{
			stream_mix((pf_mix_stream*)entry->voice, mixer->bus, frames, bus_channels, format.sample_rate);
		}
	}

	uint8_t* p = out;
	for (uint32_t i = 0; i < frames; ++i)
	{
		for (uint32_t c = 0; c < format.channels; ++c)
		{
			float x = c < bus_channels ? mixer->bus[(size_t)i * bus_channels + c] : 0.0f;
			x = isnan(x) ? 0.0f : clampf(x, -1.0f, 1.0f);
			switch (format.kind)
			{
			case PF_MIX_F32:
				memcpy(p, &x, sizeof x);
				p += sizeof x;
				break;
			case PF_MIX_S16:
			{
				const int16_t s = (int16_t)nearbyintf(x * 32767.0f);
				memcpy(p, &s, sizeof s);
				p += sizeof s;
				break;
			}
			case PF_MIX_S32:
			{
				const int32_t s = (int32_t)nearbyint((double)x * 2147483647.0);
				memcpy(p, &s, sizeof s);
				p += sizeof s;
				break;
			}
			case PF_MIX_NONE: break;
			}
		}
	}
}

/* ---- WAV --------------------------------------------------------------------------------------------------------- */

dd_status pf_wav_parse(dd_view_u8 wav, pf_wav* out)
{
	const uint8_t* const b = wav.p;
	if (wav.len < 12 || b == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	const uint32_t riff_length = read_u32(b + 4);
	if (read_u32(b) != four_cc('R', 'I', 'F', 'F') || read_u32(b + 8) != four_cc('W', 'A', 'V', 'E'))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (riff_length < 4 || riff_length > wav.len - 8)
	{
		return DD_INVALID_ARGUMENT;
	}

	/* Every length is checked against the declared RIFF size, so malformed input cannot read past the end. */
	const uint8_t* format = NULL;
	uint32_t format_length = 0;
	const uint8_t* data = NULL;
	uint32_t data_size = 0;
	const size_t end = (size_t)riff_length + 8;
	size_t offset = 12;

	while (offset + 8 <= end && !(format != NULL && data != NULL))
	{
		const uint32_t type = read_u32(b + offset);
		const uint32_t length = read_u32(b + offset + 4);
		offset += 8;
		if (length > end - offset)
		{
			return DD_INVALID_ARGUMENT;
		}

		if (type == four_cc('f', 'm', 't', ' ') && format == NULL)
		{
			if (length < 16)
			{
				return DD_INVALID_ARGUMENT;
			}
			format = b + offset;
			format_length = length;
		}
		else if (type == four_cc('d', 'a', 't', 'a') && data == NULL)
		{
			data = b + offset;
			data_size = length;
		}

		if (format != NULL && data != NULL)
		{
			break;
		}

		const size_t padded = (size_t)length + (length & 1u);
		if (padded > end - offset)
		{
			return DD_INVALID_ARGUMENT;
		}
		offset += padded;
	}

	if (format == NULL || data == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	const uint16_t tag = read_u16(format);
	const uint32_t channels = read_u16(format + 2);
	const uint32_t sample_rate = read_u32(format + 4);
	const uint32_t block_align = read_u16(format + 12);
	const uint32_t bits = read_u16(format + 14);

	uint32_t kind = tag;
	if (tag == PF_WAV_FORMAT_EXTENSIBLE)
	{
		/* cbSize, then the valid bits, the channel mask and the sub-format: 40 bytes in all. */
		if (format_length < 40 || read_u16(format + 16) < 22)
		{
			return DD_INVALID_ARGUMENT;
		}
		const uint8_t* const sub_format = format + 24;
		if (memcmp(sub_format + 2, ks_subtype_tail, sizeof ks_subtype_tail) != 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		kind = read_u16(sub_format);
	}

	const bool is_float = kind == PF_WAV_FORMAT_IEEE_FLOAT && bits == 32;
	const bool is_pcm = kind == PF_WAV_FORMAT_PCM && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
	if (!is_float && !is_pcm)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (channels < 1 || channels > 2 || sample_rate == 0)
	{
		return DD_INVALID_ARGUMENT;
	}

	const uint32_t sample_bytes = bits / 8u;
	if (block_align != channels * sample_bytes)
	{
		return DD_INVALID_ARGUMENT;
	}

	const uint32_t frames = data_size / block_align;
	if (frames == 0)
	{
		return DD_INVALID_ARGUMENT;
	}

	out->sample_rate = sample_rate;
	out->channels = channels;
	out->block_align = block_align;
	out->bits = bits;
	out->is_float = is_float;
	out->frames = frames;
	out->data = dd_view_u8_make(data, data_size);
	return DD_OK;
}

/* One sample of the file as a float. */
static float decode_sample(const uint8_t* p, uint32_t bits, bool is_float)
{
	switch (bits)
	{
	case 8: return (float)((int)p[0] - 128) / 128.0f;
	case 16: return (float)(int16_t)read_u16(p) / 32768.0f;
	case 24:
	{
		const uint32_t v = (uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24;
		return (float)(int32_t)v / 2147483648.0f;
	}
	default:
	{
		const uint32_t v = read_u32(p);
		if (is_float)
		{
			float f;
			memcpy(&f, &v, sizeof f);
			return f;
		}
		return (float)((double)(int32_t)v / 2147483648.0);
	}
	}
}

/* ---- Sounds ------------------------------------------------------------------------------------------------------ */

struct pf_mix_sound
{
	const dd_allocator* alloc; /* what the block came from */
	size_t size;               /* and its size */
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t block_align;
	uint32_t frames;
	float* samples; /* frames * channels, in this block after the header */

	/* The voice: its state is read and written under the lock the mixer's caller holds. */
	double position; /* source frames into the sample, while playing */
	uint32_t start_frame;
	double ratio;
	float gain;
	/* A mono sound goes to both sides at full scale until it is panned, as XAudio2 sent it. */
	float left;
	float right;
	bool looping;
	bool playing;
};

dd_status pf_mix_sound_create(const pf_wav* wav, const dd_allocator* alloc, pf_mix_sound** out)
{
	*out = NULL;
	size_t samples_bytes = 0;
	size_t total = 0;
	if (!dd_mul_size((size_t)wav->frames, (size_t)wav->channels, &samples_bytes) ||
	    !dd_mul_size(samples_bytes, sizeof(float), &samples_bytes) ||
	    !dd_add_size(sizeof(pf_mix_sound), samples_bytes, &total))
	{
		return DD_LIMIT;
	}

	pf_mix_sound* s = (pf_mix_sound*)dd_alloc(alloc, total);
	if (s == NULL)
	{
		return DD_NO_MEMORY;
	}

	s->alloc = alloc;
	s->size = total;
	s->sample_rate = wav->sample_rate;
	s->channels = wav->channels;
	s->block_align = wav->block_align;
	s->frames = wav->frames;
	s->samples = (float*)(s + 1);
	const size_t count = (size_t)wav->frames * wav->channels;
	const size_t sample_bytes = wav->bits / 8u;
	for (size_t i = 0; i < count; ++i)
	{
		s->samples[i] = decode_sample(wav->data.p + i * sample_bytes, wav->bits, wav->is_float);
	}

	s->position = 0.0;
	s->start_frame = 0;
	s->ratio = 1.0;
	s->gain = 1.0f;
	s->left = 1.0f;
	s->right = 1.0f;
	s->looping = false;
	s->playing = false;
	*out = s;
	return DD_OK;
}

void pf_mix_sound_destroy(pf_mix_sound* sound)
{
	if (sound == NULL)
	{
		return;
	}
	dd_free(sound->alloc, sound, sound->size);
}

void pf_mix_sound_play(pf_mix_sound* sound, bool loop)
{
	if (sound->playing)
	{
		return; /* re-triggering a running sound must not restart it */
	}
	sound->looping = loop;
	sound->position = sound->start_frame;
	sound->playing = true;
}

void pf_mix_sound_stop(pf_mix_sound* sound)
{
	sound->playing = false;
}

void pf_mix_sound_set_frequency(pf_mix_sound* sound, uint32_t hz)
{
	sound->ratio = clampd((double)hz / sound->sample_rate, min_ratio, max_ratio);
}

void pf_mix_sound_set_volume(pf_mix_sound* sound, float gain)
{
	if (!isfinite(gain))
	{
		return;
	}
	sound->gain = clampf(gain, 0.0f, 1.0f);
}

void pf_mix_sound_set_pan(pf_mix_sound* sound, float pan)
{
	/* A stereo sound keeps its own sides: XAudio2 refused a one-channel pan matrix for it. */
	if (sound->channels != 1)
	{
		return;
	}

	/* Matches DirectSound: panning attenuates one side rather than boosting the other. */
	const float clamped = clampf(pan, -1.0f, 1.0f);
	sound->left = minf(1.0f, 1.0f - clamped);
	sound->right = minf(1.0f, 1.0f + clamped);
}

uint32_t pf_mix_sound_position(const pf_mix_sound* sound)
{
	if (sound->frames == 0)
	{
		return 0u;
	}
	const uint32_t frame = sound->playing ? (uint32_t)sound->position : sound->start_frame;
	return frame % sound->frames * sound->block_align;
}

void pf_mix_sound_set_position(pf_mix_sound* sound, uint32_t bytes)
{
	sound->start_frame = sound->frames == 0 ? 0 : bytes / sound->block_align % sound->frames;

	/* A running sound carries on from there. */
	if (sound->playing)
	{
		sound->position = sound->start_frame;
	}
}

static void sound_mix(pf_mix_sound* sound, float* bus, uint32_t frames, uint32_t bus_channels, uint32_t output_rate)
{
	if (!sound->playing || sound->frames == 0 || output_rate == 0)
	{
		return;
	}

	const double step = sound->ratio * sound->sample_rate / output_rate;
	const float* const samples = sound->samples;
	const uint32_t channels = sound->channels;

	for (uint32_t i = 0; i < frames; ++i)
	{
		/* Linear interpolation toward the next frame: the first again when looping, silence at the end. */
		const uint32_t index = (uint32_t)sound->position;
		const float fraction = (float)(sound->position - index);
		const bool has_next = index + 1 < sound->frames || sound->looping;
		const uint32_t next = index + 1 < sound->frames ? index + 1 : 0u;

		float* const out = bus + (size_t)i * bus_channels;
		if (channels == 1)
		{
			const float a = samples[(size_t)index * channels];
			const float b = has_next ? samples[(size_t)next * channels] : 0.0f;
			const float v = (a + (b - a) * fraction) * sound->gain;
			if (bus_channels == 1)
			{
				out[0] += v;
			}
			else
			{
				out[0] += v * sound->left;
				out[1] += v * sound->right;
			}
		}
		else
		{
			const float al = samples[(size_t)index * channels];
			const float bl = has_next ? samples[(size_t)next * channels] : 0.0f;
			const float ar = samples[(size_t)index * channels + 1];
			const float br = has_next ? samples[(size_t)next * channels + 1] : 0.0f;
			const float l = (al + (bl - al) * fraction) * sound->gain;
			const float r = (ar + (br - ar) * fraction) * sound->gain;
			if (bus_channels == 1)
			{
				out[0] += (l + r) * 0.5f;
			}
			else
			{
				out[0] += l;
				out[1] += r;
			}
		}

		sound->position += step;
		if (sound->position >= sound->frames)
		{
			if (!sound->looping)
			{
				sound->playing = false;
				return;
			}
			sound->position = fmod(sound->position, (double)sound->frames);
		}
	}
}

/* ---- Streams ----------------------------------------------------------------------------------------------------- */

struct pf_mix_stream
{
	const dd_allocator* alloc; /* what the block and the ring came from */
	size_t size;               /* the block's size */
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t max_blocks;
	pf_mix_freed_fn freed;
	void* freed_ctx;

	/* The queue: the samples of the blocks in one ring, and each block's length in samples in a ring of its own. */
	int16_t* ring;
	size_t cap;      /* samples the ring holds */
	size_t head;     /* where the first queued sample is */
	size_t used;     /* samples queued */
	size_t* lengths; /* max_blocks of them, in this block after the header */
	uint32_t block_head;
	uint32_t blocks;
	size_t read; /* frames of the front block taken */

	/* The two frames the output lies between, and how far it is from the first toward the second. A frame is taken when
	   the output reaches it, so a block's frames are taken at the stream's rate and a block counts as queued until its
	   last frame has been. */
	float previous[2];
	float current[2];
	double phase;
	float gain;
};

dd_status pf_mix_stream_create(uint32_t sample_rate, uint32_t channels, uint32_t max_blocks, pf_mix_freed_fn freed,
                               void* ctx, const dd_allocator* alloc, pf_mix_stream** out)
{
	*out = NULL;
	if (sample_rate == 0 || channels < 1 || channels > 2 || max_blocks < 1)
	{
		return DD_INVALID_ARGUMENT;
	}

	size_t lengths_bytes = 0;
	size_t total = 0;
	if (!dd_mul_size((size_t)max_blocks, sizeof(size_t), &lengths_bytes) ||
	    !dd_add_size(sizeof(pf_mix_stream), lengths_bytes, &total))
	{
		return DD_LIMIT;
	}

	pf_mix_stream* s = (pf_mix_stream*)dd_alloc(alloc, total);
	if (s == NULL)
	{
		return DD_NO_MEMORY;
	}
	s->alloc = alloc;
	s->size = total;
	s->sample_rate = sample_rate;
	s->channels = channels;
	s->max_blocks = max_blocks;
	s->freed = freed;
	s->freed_ctx = ctx;
	s->ring = NULL;
	s->cap = 0;
	s->head = 0;
	s->used = 0;
	s->lengths = (size_t*)(s + 1);
	s->block_head = 0;
	s->blocks = 0;
	s->read = 0;
	s->previous[0] = s->previous[1] = 0.0f;
	s->current[0] = s->current[1] = 0.0f;
	s->phase = 1.0;
	s->gain = 1.0f;
	*out = s;
	return DD_OK;
}

void pf_mix_stream_destroy(pf_mix_stream* stream)
{
	if (stream == NULL)
	{
		return;
	}
	dd_free(stream->alloc, stream->ring, stream->cap * sizeof(int16_t));
	dd_free(stream->alloc, stream, stream->size);
}

uint32_t pf_mix_stream_queued(const pf_mix_stream* stream)
{
	return stream->blocks;
}

bool pf_mix_stream_can_write(const pf_mix_stream* stream)
{
	return stream->blocks < stream->max_blocks;
}

size_t pf_mix_stream_need(const pf_mix_stream* s, dd_view_u8 block)
{
	const size_t frame_bytes = 2u * s->channels;
	if (block.len == 0 || block.len % frame_bytes != 0 || block.p == NULL || s->blocks >= s->max_blocks)
	{
		return 0;
	}
	const size_t n = block.len / 2;
	size_t need = 0;
	if (!dd_add_size(s->used, n, &need))
	{
		return 0;
	}
	if (need <= s->cap)
	{
		return 0;
	}
	size_t want = 0;
	if (!dd_mul_size(s->cap, 2, &want) || want < need)
	{
		want = need;
	}
	return want;
}

bool pf_mix_stream_alloc_buf(const pf_mix_stream* s, size_t need, pf_mix_ring_buf* out)
{
	out->samples = NULL;
	out->cap = 0;
	if (need == 0)
	{
		return false;
	}
	size_t bytes = 0;
	if (!dd_mul_size(need, sizeof(int16_t), &bytes))
	{
		return false;
	}
	int16_t* grown = (int16_t*)dd_alloc(s->alloc, bytes);
	if (grown == NULL)
	{
		return false;
	}
	out->samples = grown;
	out->cap = need;
	return true;
}

void pf_mix_stream_free_buf(const pf_mix_stream* s, pf_mix_ring_buf* buf)
{
	if (buf->samples != NULL)
	{
		dd_free(s->alloc, buf->samples, buf->cap * sizeof(int16_t));
		buf->samples = NULL;
		buf->cap = 0;
	}
}

bool pf_mix_stream_write_locked(pf_mix_stream* s, dd_view_u8 block, pf_mix_ring_buf* buf)
{
	/* A block that ends part-way through a frame is refused whole, as XAudio2 refused it. */
	const size_t frame_bytes = 2u * s->channels;
	if (block.len == 0 || block.len % frame_bytes != 0 || block.p == NULL)
	{
		return false;
	}
	if (s->blocks >= s->max_blocks)
	{
		return false;
	}

	const size_t n = block.len / 2;
	size_t need = 0;
	if (!dd_add_size(s->used, n, &need))
	{
		return false;
	}
	if (need > s->cap)
	{
		if (buf == NULL || buf->samples == NULL || buf->cap < need)
		{
			return false;
		}
		for (size_t i = 0; i < s->used; ++i)
		{
			buf->samples[i] = s->ring[(s->head + i) % s->cap];
		}
		int16_t* old_ring = s->ring;
		const size_t old_cap = s->cap;
		s->ring = buf->samples;
		s->cap = buf->cap;
		s->head = 0;
		buf->samples = old_ring;
		buf->cap = old_cap;
	}
	for (size_t i = 0; i < n; ++i)
	{
		s->ring[(s->head + s->used + i) % s->cap] = (int16_t)read_u16(block.p + i * 2);
	}

	s->lengths[(s->block_head + s->blocks) % s->max_blocks] = n;
	++s->blocks;
	s->used += n;
	return true;
}

bool pf_mix_stream_write(pf_mix_stream* s, dd_view_u8 block)
{
	pf_mix_ring_buf buf = {NULL, 0};
	const size_t need = pf_mix_stream_need(s, block);
	if (need != 0 && !pf_mix_stream_alloc_buf(s, need, &buf))
	{
		return false;
	}
	const bool ok = pf_mix_stream_write_locked(s, block, &buf);
	pf_mix_stream_free_buf(s, &buf);
	return ok;
}

void pf_mix_stream_set_volume(pf_mix_stream* stream, float gain)
{
	if (!isfinite(gain))
	{
		return;
	}
	stream->gain = clampf(gain, 0.0f, 1.0f);
}

void pf_mix_stream_stop(pf_mix_stream* s)
{
	s->blocks = 0;
	s->block_head = 0;
	s->head = 0;
	s->used = 0;
	s->read = 0;
	s->previous[0] = s->previous[1] = 0.0f;
	s->current[0] = s->current[1] = 0.0f;
	s->phase = 1.0;
	if (s->freed != NULL)
	{
		s->freed(s->freed_ctx);
	}
}

/* Takes the next frame of the queue, or silence once it is empty, and drops the front block when its last frame is
   taken. */
static void stream_take_frame(pf_mix_stream* s)
{
	s->previous[0] = s->current[0];
	s->previous[1] = s->current[1];

	if (s->blocks == 0)
	{
		/* Starved: silence until the producer catches up, which then plays on from where it was. */
		s->current[0] = s->current[1] = 0.0f;
		return;
	}

	const size_t length = s->lengths[s->block_head];
	const size_t first = (s->head + s->read * s->channels) % s->cap;
	s->current[0] = (float)s->ring[first] / 32768.0f;
	s->current[1] = s->channels > 1 ? (float)s->ring[(first + 1) % s->cap] / 32768.0f : s->current[0];

	if (++s->read * s->channels >= length)
	{
		s->read = 0;
		s->head = (s->head + length) % s->cap;
		s->used -= length;
		s->block_head = (s->block_head + 1) % s->max_blocks;
		--s->blocks;
		if (s->freed != NULL)
		{
			s->freed(s->freed_ctx);
		}
	}
}

static bool stream_is_silent(const pf_mix_stream* s)
{
	return s->blocks == 0 && s->previous[0] == 0.0f && s->previous[1] == 0.0f && s->current[0] == 0.0f &&
	       s->current[1] == 0.0f;
}

static void stream_mix(pf_mix_stream* s, float* bus, uint32_t frames, uint32_t bus_channels, uint32_t output_rate)
{
	/* Nothing queued and nothing still sounding: nothing to add, and no time to keep. */
	if (output_rate == 0 || stream_is_silent(s))
	{
		return;
	}

	const double step = (double)s->sample_rate / output_rate;
	for (uint32_t i = 0; i < frames; ++i)
	{
		while (s->phase >= 1.0)
		{
			s->phase -= 1.0;
			stream_take_frame(s);
		}

		const float t = (float)s->phase;
		const float left = (s->previous[0] + (s->current[0] - s->previous[0]) * t) * s->gain;
		const float right = (s->previous[1] + (s->current[1] - s->previous[1]) * t) * s->gain;
		float* const out = bus + (size_t)i * bus_channels;
		if (bus_channels == 1)
		{
			out[0] += s->channels == 1 ? left : (left + right) * 0.5f;
		}
		else
		{
			out[0] += left;
			out[1] += right;
		}

		s->phase += step;
	}
}

bool pf_mix_idle(const pf_mixer* mixer)
{
	for (uint32_t v = 0; v < mixer->count; ++v)
	{
		const pf_mix_voice* entry = &mixer->voices[v];
		if (entry->kind == PF_MIX_SOUND)
		{
			const pf_mix_sound* sound = (const pf_mix_sound*)entry->voice;
			if (sound->playing && sound->frames != 0)
			{
				return false;
			}
		}
		else if (!stream_is_silent((const pf_mix_stream*)entry->voice))
		{
			return false;
		}
	}
	return true;
}
