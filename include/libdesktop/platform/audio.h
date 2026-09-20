// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: audio. An output is a device opened in its own mix format, which takes interleaved samples in that format
// and keeps the clock of what it has played; a sound is a short sample held by a mixer, played in voices; a stream is
// an output in blocks of 16-bit samples at a rate the application chooses. Each is one block from the allocator its
// opener passes - its record, its ring and its samples - given back to that allocator when it is closed. Handles are
// held by value and are open when not zero. The platform plays on a thread of its own; the calls here are for the
// thread that opened the handle, or the thread that feeds an output, as each says. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_AUDIO_H
#define LIBDESKTOP_PLATFORM_AUDIO_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum pf_sample_format
{
	PF_SAMPLE_NONE = 0,
	PF_SAMPLE_F32,
	PF_SAMPLE_S16,
	PF_SAMPLE_S32
} pf_sample_format;

/* A device's mix format: each frame holds channels samples, which channel_mask - WAVEFORMATEXTENSIBLE's bits - names
   the speakers of, and is 0 where the device names none. */
typedef struct pf_audio_format
{
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t sample_format; /* pf_sample_format */
	uint64_t channel_mask;
} pf_audio_format;

/* A playback device. */
typedef struct pf_audio_device
{
	char id[128];   /* what pf_audio_output_open takes; UTF-8, NUL-terminated */
	char name[128]; /* for a person choosing among them */
	bool current;   /* the system's default */
} pf_audio_device;

typedef struct pf_audio_device_slice
{
	pf_audio_device* p;
	size_t len;
} pf_audio_device_slice;

/* The playback devices, the default first, into out; *count is how many there are, and DD_TOO_SMALL says it is more
   than out holds. DD_UNSUPPORTED where there is no audio (PF_CAP_AUDIO). */
dd_status pf_audio_devices(pf_audio_device_slice out, size_t* count);

/* ---- An output --------------------------------------------------------------------------------------------------- */

typedef struct pf_audio_output
{
	uintptr_t native;
} pf_audio_output;

enum
{
	PF_AUDIO_RING_MAX_SECONDS = 600 /* the longest ring an output may be asked for */
};

/* Opens the device named by id - empty: the default - in its mix format, with a ring of ring_seconds: 0 is the device's
   least, a period or two, which only a thread waiting in pf_audio_output_wait can keep full; a caller that refills on
   its own schedule asks for one long enough to cover the gap between refills. The record and the ring come from alloc,
   which must outlive the output. The output starts stopped. DD_LIMIT for a ring longer than PF_AUDIO_RING_MAX_SECONDS,
   DD_NO_MEMORY when alloc refuses, and nothing is held. */
dd_status pf_audio_output_open(dd_string id, double ring_seconds, const dd_allocator* alloc, pf_audio_output* out);
/* Stops, releases the device, gives its memory back to the allocator it was opened with and zeroes the handle. */
void pf_audio_output_close(pf_audio_output* output);
pf_audio_format pf_audio_output_format(const pf_audio_output* output);
/* Seconds of audio played since the last reset: it never runs backwards and stands still while the output is
   stopped. */
double pf_audio_output_time(const pf_audio_output* output);
bool pf_audio_output_stopped(const pf_audio_output* output);
/* The device is gone - unplugged, or its driver reset - and the application opens another. */
bool pf_audio_output_lost(const pf_audio_output* output);
/* Empties what is queued, stops, and takes the clock back to zero. */
void pf_audio_output_reset(pf_audio_output* output);
void pf_audio_output_start(pf_audio_output* output);
void pf_audio_output_stop(pf_audio_output* output);
/* Queues as many whole frames from the front of samples - interleaved in the output's format - as there is room for,
   and answers how many bytes it took. Any thread, one at a time. */
size_t pf_audio_output_write(pf_audio_output* output, dd_view_u8 samples);
/* Queues a short run of silence, so an underrun plays silence instead of the last buffer again. */
void pf_audio_output_silence(pf_audio_output* output);
/* Returns when there is room to write, when pf_audio_output_wake is called, or after timeout_ms; PF_WAIT_FOREVER
   (app.h) waits as long as it takes. DD_OK: room or a wake, DD_TIMEOUT otherwise. */
dd_status pf_audio_output_wait(pf_audio_output* output, uint32_t timeout_ms);
/* Ends a wait that has begun or is about to: any thread. */
void pf_audio_output_wake(pf_audio_output* output);
/* The gain, from 0 for silence to 1 for full; outside that, the nearer. */
void pf_audio_output_set_volume(pf_audio_output* output, float gain);

/* ---- Sounds ------------------------------------------------------------------------------------------------------ */

typedef struct pf_sound
{
	uintptr_t native;
} pf_sound;

/* A sound from the bytes of a PCM WAV file, decoded into one block from alloc and held by the mixer on the default
   device, which the first sound opens - its record and buffers from the same alloc - and the last one's going closes.
   It plays in a voice that stays attached until the sound is destroyed. alloc must outlive the sound. */
dd_status pf_sound_create(dd_view_u8 wav, const dd_allocator* alloc, pf_sound* out);
/* Releases the sound, after what it is playing is done, gives its block back and zeroes the handle. */
void pf_sound_destroy(pf_sound* sound);
void pf_sound_play(pf_sound* sound, bool loop);
void pf_sound_stop(pf_sound* sound);
void pf_sound_set_frequency(pf_sound* sound, uint32_t hz);
void pf_sound_set_volume(pf_sound* sound, float gain);
/* From -1, the left, to 1, the right. */
void pf_sound_set_pan(pf_sound* sound, float pan);
/* Where it is, in bytes of the sound's data - the frame playing times the WAV's block size - or, stopped, where it will
   start: a stopped sound keeps its cursor. False for a sound that is not valid. */
bool pf_sound_position(const pf_sound* sound, uint32_t* bytes);
/* Moves it, in the same bytes (a position inside a frame is taken to its frame, and one past the end wraps); a sound
   that is playing carries on from there. */
void pf_sound_set_position(pf_sound* sound, uint32_t bytes);

/* ---- A stream ---------------------------------------------------------------------------------------------------- */

typedef struct pf_audio_stream
{
	uintptr_t native;
} pf_audio_stream;

/* A stream of interleaved 16-bit samples at sample_rate and channels, which holds up to max_blocks blocks - 0: 4 - each
   as large as the application writes, its record and its ring from alloc, which must outlive it. */
dd_status pf_audio_stream_open(uint32_t sample_rate, uint32_t channels, uint32_t max_blocks, const dd_allocator* alloc,
                               pf_audio_stream* out);
void pf_audio_stream_close(pf_audio_stream* stream);
/* The blocks queued, and whether there is room for another. */
uint32_t pf_audio_stream_queued(const pf_audio_stream* stream);
bool pf_audio_stream_can_write(const pf_audio_stream* stream);
/* As pf_audio_output_wait, for room for a block. */
dd_status pf_audio_stream_wait(pf_audio_stream* stream, uint32_t timeout_ms);
void pf_audio_stream_wake(pf_audio_stream* stream);
/* Queues one block - little-endian 16-bit samples, interleaved - and answers whether there was room. A block larger
   than the ring was made for grows it, from the stream's allocator, on the thread that writes. */
bool pf_audio_stream_write(pf_audio_stream* stream, dd_view_u8 block);
void pf_audio_stream_set_volume(pf_audio_stream* stream, float gain);
void pf_audio_stream_stop(pf_audio_stream* stream);

#ifdef __cplusplus
}
#endif

#endif
