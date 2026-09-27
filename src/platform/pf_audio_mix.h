// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the audio mixer, which every backend shares. A sound and a stream are voices; the mixer adds them into a bus
// at the output's rate and converts the bus to the output's format, clamped, with NaN as silence. It makes no system
// call and takes no lock: whoever holds the voices holds the lock the mixer's caller takes. Its arithmetic is fixed
// operation for operation, in order and in type, so the same input gives the same samples on every machine, which the
// audio suite's golden data holds it to. Internal to the platform; C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_PF_AUDIO_MIX_H
#define LIBDESKTOP_PLATFORM_PF_AUDIO_MIX_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	PF_MIX_VOICES = 512,      /* the voices a mixer holds at once: sounds and streams together */
	PF_MIX_BUS_FRAMES = 2048, /* the most frames one render mixes */
	PF_MIX_CHUNK_FRAMES = 512 /* what the default output renders at a time */
};

/* An output's format as the mixer writes it. */
typedef enum pf_mix_kind
{
	PF_MIX_NONE = 0,
	PF_MIX_F32,
	PF_MIX_S16,
	PF_MIX_S32
} pf_mix_kind;

typedef struct pf_mix_format
{
	uint32_t sample_rate;
	uint32_t channels;
	pf_mix_kind kind;
} pf_mix_format;

/* Bytes in one frame of the format; 0 where it has no rate, channels or kind. */
uint32_t pf_mix_frame_bytes(pf_mix_format format);

/* ---- The mixer --------------------------------------------------------------------------------------------------- */

typedef enum pf_mix_voice_kind
{
	PF_MIX_SOUND = 1,
	PF_MIX_STREAM
} pf_mix_voice_kind;

typedef struct pf_mix_voice
{
	void* voice;
	pf_mix_voice_kind kind;
} pf_mix_voice;

typedef struct pf_mixer
{
	uint32_t count;
	pf_mix_voice voices[PF_MIX_VOICES]; /* in the order they were added, which is the order they are summed in */
	float bus[PF_MIX_BUS_FRAMES * 2];
} pf_mixer;

/* Adds a voice; false when the mixer holds PF_MIX_VOICES already. */
bool pf_mix_add(pf_mixer* mixer, void* voice, pf_mix_voice_kind kind);
/* Takes a voice out, keeping the order of the rest. */
void pf_mix_remove(pf_mixer* mixer, const void* voice);
/* Mixes frames of every voice into out, which holds frames * pf_mix_frame_bytes(format) bytes. frames is at most
   PF_MIX_BUS_FRAMES. */
void pf_mix_render(pf_mixer* mixer, pf_mix_format format, uint32_t frames, uint8_t* out);

/* Whether a render would add nothing but silence, and would until a sound is played or a block is queued. */
bool pf_mix_idle(const pf_mixer* mixer);

/* ---- WAV: PCM of 8, 16, 24 or 32 bits, or IEEE float of 32, in one or two channels ------------------------------- */

typedef struct pf_wav
{
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t block_align; /* bytes in one frame of the file */
	uint32_t bits;
	bool is_float;
	uint32_t frames;
	dd_view_u8 data; /* the frames, as the file holds them */
} pf_wav;

/* Reads the format and the data of a RIFF WAVE file. Malformed input answers DD_INVALID_ARGUMENT; nothing is written
   beyond out. */
dd_status pf_wav_parse(dd_view_u8 wav, pf_wav* out);

/* ---- Sounds: a decoded WAV, held in one block, with a voice of its own ------------------------------------------- */

typedef struct pf_mix_sound pf_mix_sound;

/* A sound of the file's frames, decoded to floats in one block from alloc, which must outlive it. DD_NO_MEMORY when the
   block cannot be had. */
dd_status pf_mix_sound_create(const pf_wav* wav, const dd_allocator* alloc, pf_mix_sound** out);
void pf_mix_sound_destroy(pf_mix_sound* sound);
void pf_mix_sound_play(pf_mix_sound* sound, bool loop);
void pf_mix_sound_stop(pf_mix_sound* sound);
void pf_mix_sound_set_frequency(pf_mix_sound* sound, uint32_t hz);
void pf_mix_sound_set_volume(pf_mix_sound* sound, float gain);
void pf_mix_sound_set_pan(pf_mix_sound* sound, float pan);
/* The cursor, in bytes of the file's own frames: where it is while playing, and where it begins when it is not. */
uint32_t pf_mix_sound_position(const pf_mix_sound* sound);
void pf_mix_sound_set_position(pf_mix_sound* sound, uint32_t bytes);

/* ---- Streams: blocks of 16-bit samples, queued up to a count, each as long as the producer writes it ------------- */

typedef struct pf_mix_stream pf_mix_stream;

/* Called on the render thread, under the mixer's lock, when a block has been played out or dropped: a producer waiting
   for room is woken. */
typedef void (*pf_mix_freed_fn)(void* ctx);

/* A stream of channels (1 or 2) at sample_rate holding up to max_blocks blocks, its record and its ring from alloc,
   which must outlive it: the ring grows as a block needs, on the thread that writes. DD_INVALID_ARGUMENT for a rate or
   channel count that cannot play; DD_NO_MEMORY when it cannot be had. */
dd_status pf_mix_stream_create(uint32_t sample_rate, uint32_t channels, uint32_t max_blocks, pf_mix_freed_fn freed,
                               void* ctx, const dd_allocator* alloc, pf_mix_stream** out);
void pf_mix_stream_destroy(pf_mix_stream* stream);
uint32_t pf_mix_stream_queued(const pf_mix_stream* stream);
bool pf_mix_stream_can_write(const pf_mix_stream* stream);
/* Prepared ring storage for a lock-free swap during pf_mix_stream_write_locked. */
typedef struct pf_mix_ring_buf
{
	int16_t* samples;
	size_t cap;
} pf_mix_ring_buf;

/* How many samples the stream's ring would need to accept block on top of what is queued, or 0 if it already fits or
   the block would be refused. Under the mixer's lock. */
size_t pf_mix_stream_need(const pf_mix_stream* stream, dd_view_u8 block);
/* Allocates a ring buffer of at least need samples using the stream's allocator, without touching mutable stream state.
   Outside the mixer's lock. */
bool pf_mix_stream_alloc_buf(const pf_mix_stream* stream, size_t need, pf_mix_ring_buf* out);
/* Frees a ring buffer returned in *buf by pf_mix_stream_write_locked or an unused buffer from pf_mix_stream_alloc_buf.
   Outside the mixer's lock. */
void pf_mix_stream_free_buf(const pf_mix_stream* stream, pf_mix_ring_buf* buf);
/* As pf_mix_stream_write, but never allocates or frees: if *buf has enough capacity, swaps it in and returns the old
   ring in *buf for the caller to free after dropping the lock. Under the mixer's lock. */
bool pf_mix_stream_write_locked(pf_mix_stream* stream, dd_view_u8 block, pf_mix_ring_buf* buf);
/* Queues one block of little-endian 16-bit samples, interleaved. A block that is empty, or ends part-way through a
   frame, or comes when the stream holds max_blocks, is refused whole: false. */
bool pf_mix_stream_write(pf_mix_stream* stream, dd_view_u8 block);
void pf_mix_stream_set_volume(pf_mix_stream* stream, float gain);
/* Drops every queued block and takes the stream back to silence. */
void pf_mix_stream_stop(pf_mix_stream* stream);

#ifdef __cplusplus
}
#endif

#endif
