// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows audio's internals, shared by audio_output_win.c (an endpoint and the render thread that feeds
// it) and audio_win.c (the devices, the default output that plays the mixer, sounds and streams). The tests reach the
// seams at the end: a device going, and the default output being open. Internal to the backend; C17 that also compiles
// as C++.

#ifndef LIBDESKTOP_PLATFORM_WIN_AUDIO_H
#define LIBDESKTOP_PLATFORM_WIN_AUDIO_H

#include "libdesktop/platform/audio.h"
#include "../pf_audio_mix.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A source renders frames of the endpoint's format into the ring, with the output's lock held, when the ring has room
   for them, or nothing where it has nothing to play: the default output's mixer is one. An output whose source has had
   nothing for a while stops its endpoint and sleeps until win_output_kick. The output's lock is the writers': the source's own state is under it,
   and the render thread never holds it while it calls the endpoint. */
typedef struct win_output win_output;
typedef void (*win_source_fn)(void* ctx, win_output* output, uint32_t frames);

enum
{
	WIN_SOURCE_MAX_CHANNELS = 8 /* the most channels a source renders: its chunk is sized for them */
};

typedef struct win_output_spec
{
	const wchar_t* device; /* the endpoint's id; null: the default endpoint */
	double ring_seconds;   /* the ring's length, at least a device period; 0: the least */
	bool reconnect;        /* when the device is lost, the endpoint is opened again rather than left to its owner */
	win_source_fn source;  /* null: the owner writes the ring */
	void* ctx;
	/* Where the output's memory and its ring come from, which must outlive it: the render thread takes from it too. */
	const dd_allocator* alloc;
} win_output_spec;

/* Opens an endpoint and starts its render thread, which answers once the endpoint is up. DD_UNSUPPORTED when no
   endpoint plays in a format the platform writes. */
dd_status win_output_open(const win_output_spec* spec, win_output** out);
/* Stops the endpoint, joins its render thread and releases everything it holds. */
void win_output_close(win_output* output);
void win_output_lock(win_output* output);
void win_output_unlock(win_output* output);
/* What the output plays, in the mixer's words. Under the lock. */
pf_mix_format win_output_mix(const win_output* output);
/* Copies bytes - whole frames - to the end of the ring. A source's, which is asked only when there is room. Under the
   lock. */
void win_output_put_locked(win_output* output, dd_view_u8 bytes);
/* The source has something to play again. Outside the lock. */
void win_output_kick(win_output* output);

/* ---- The default output and the mixer, audio_win.c --------------------------------------------------------------- */

/* Test seams: the output's device fails - unplugged, or its driver reset - so the output reports a loss, its clock no
   longer answers, and the default output is opened again as it is when the device really goes. */
void win_audio_lose_output(pf_audio_output* output);
void win_audio_lose_engine(void);
/* The system names id as the default playback device, as its notification does: an output on the default device that
   is not id is lost. */
void win_audio_default_changed(pf_audio_output* output, const wchar_t* id);
/* The render thread waits delay_ms before it opens its endpoint, and an open waits timeout_ms for it; 0 each: no delay,
   and the real wait. */
void win_audio_test_connect(uint32_t delay_ms, uint32_t timeout_ms);
/* Whether the default output that plays sounds and streams is open. */
bool win_audio_engine_open(void);
/* Whether that output is open and its endpoint is running. */
bool win_audio_engine_playing(void);

#ifdef __cplusplus
}
#endif

#endif
