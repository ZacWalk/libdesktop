// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: audio on Windows above the outputs: the playback devices, the default output that plays the mixer - opened
// when the first sound or stream is made, and kept while one is held - and sounds and streams as voices of that mixer.
// PF_CAP_AUDIO is set where the system names a default playback device; nothing is opened to ask.

#define COBJMACROS
#include "win_internal.h"

#include <mmdeviceapi.h>
#include <objbase.h>
#include <propidl.h>
#include <propsys.h>

#include "audio_win.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* PKEY_Device_FriendlyName, defined here so no library has to. */
static const PROPERTYKEY device_friendly_name =
	{{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

enum
{
	WIN_DEVICES_MAX = 1000, /* a sanity bound, so a broken driver cannot ask for an enormous list */
	WIN_NAME_CHARS = 120,   /* what a device's own name keeps before the number a repeated one is given */
	WIN_STREAM_BLOCKS = 4   /* the blocks a stream holds when its owner asks for none */
};

/* The default output and what it plays. Its voices are the mixer's, under the output's lock; the engine lives while a
   sound or a stream holds it, and its memory comes from the process heap so it never depends on a single voice's
   allocator. */
typedef struct win_engine
{
	pf_mixer mixer;
	uint8_t chunk[PF_MIX_CHUNK_FRAMES * WIN_SOURCE_MAX_CHANNELS * 4];
	win_output* output;
	uint32_t holders; /* under engine_lock */
} win_engine;

typedef struct win_sound
{
	dd_allocator alloc;
	win_engine* engine;
	pf_mix_sound* mix;
} win_sound;

typedef struct win_stream
{
	dd_allocator alloc;
	win_engine* engine;
	pf_mix_stream* mix;
	sys_event room; /* automatic: a block was played out or dropped */
	sys_event wake; /* automatic: pf_audio_stream_wake */
} win_stream;

/* The one engine of the process, and the lock that makes and ends it. The render thread never takes this lock, and
   engine_release drops it before joining the render thread. */
static win_engine* s_engine;
static sys_mutex engine_lock;

/* ---- Helpers ----------------------------------------------------------------------------------------------------- */

static bool com_join_here(void)
{
	return SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
}

/* The most of text that fits in limit bytes, cut back to a character's start: a name is never left half of one. */
static size_t cut_at_character(dd_string text, size_t limit)
{
	if (text.len <= limit)
	{
		return text.len;
	}
	size_t n = limit;
	while (n > 0 && (text.p[n] & 0xC0) == 0x80)
	{
		--n;
	}
	return n;
}

/* Copies text into a fixed field, NUL-terminated. */
static void copy_text(const win_chars field, dd_string text)
{
	const size_t n = cut_at_character(text, field.len - 1);
	if (n != 0)
	{
		memcpy(field.p, text.p, n);
	}
	field.p[n] = 0;
}

/* The bytes snprintf wrote, which are fewer than cap when it fit. */
static size_t written(int n, size_t cap)
{
	if (n < 0)
	{
		return 0;
	}
	return (size_t)n < cap ? (size_t)n : cap - 1;
}

/* ---- Devices ----------------------------------------------------------------------------------------------------- */

typedef struct device_entry
{
	bool valid;
	bool current;
	dd_string id;     /* UTF-8, in the scratch arena */
	dd_string name;   /* the friendly name, or "Audio device N" where the endpoint has none */
	dd_string listed; /* the name as the list shows it: numbered where an earlier endpoint has the same name */
} device_entry;

static dd_string friendly_name(IMMDevice* device, dd_arena* arena, uint32_t index)
{
	dd_string name = {NULL, 0};
	IPropertyStore* props = NULL;
	if (SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &props)) && props != NULL)
	{
		PROPVARIANT value;
		PropVariantInit(&value);
		if (SUCCEEDED(IPropertyStore_GetValue(props, &device_friendly_name, &value)) && value.vt == VT_LPWSTR &&
		    value.pwszVal != NULL && value.pwszVal[0] != 0)
		{
			name = win_narrow(arena, win_wide_cstr(value.pwszVal));
		}
		PropVariantClear(&value);
		IPropertyStore_Release(props);
	}
	if (name.len == 0)
	{
		char text[32];
		const int n = snprintf(text, sizeof text, "Audio device %" PRIu32, index);
		name = dd_arena_string(arena, dd_string_make((const uint8_t*)text, written(n, sizeof text)));
	}
	return name;
}

dd_status pf_audio_devices(pf_audio_device_slice out, size_t* count)
{
	if (count == NULL || (out.len != 0 && out.p == NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	*count = 0;

	const bool joined = com_join_here();
	dd_status status = DD_UNSUPPORTED;
	/* The run's memory where a run is going; outside one, the process heap, so the stack frame stays small. */
	const dd_allocator* arena_alloc = pf_core_alloc();
	if (arena_alloc == NULL)
	{
		arena_alloc = sys_heap_allocator();
	}
	dd_arena arena;
	dd_arena_init_growable(&arena, arena_alloc, 8192);
	IMMDeviceEnumerator* enumerator = NULL;
	IMMDeviceCollection* collection = NULL;
	UINT reported = 0;
	uint32_t total = 0;
	device_entry* entries = NULL;
	dd_string default_id = {NULL, 0};

	if (SUCCEEDED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator,
	                               (void**)&enumerator)) &&
	    SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(enumerator, eRender, DEVICE_STATE_ACTIVE, &collection)) &&
	    SUCCEEDED(IMMDeviceCollection_GetCount(collection, &reported)))
	{
		status = DD_OK;
		total = reported < WIN_DEVICES_MAX ? (uint32_t)reported : WIN_DEVICES_MAX;
		entries = (device_entry*)dd_arena_array(&arena, total != 0 ? total : 1, sizeof *entries, 8);
		if (entries == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}

	if (status == DD_OK)
	{
		IMMDevice* fallback = NULL;
		if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &fallback)) &&
		    fallback != NULL)
		{
			wchar_t* fallback_id = NULL;
			if (SUCCEEDED(IMMDevice_GetId(fallback, &fallback_id)) && fallback_id != NULL)
			{
				default_id = win_narrow(&arena, win_wide_cstr(fallback_id));
			}
			if (fallback_id != NULL)
			{
				CoTaskMemFree(fallback_id);
			}
			IMMDevice_Release(fallback);
		}

		for (uint32_t i = 0; i < total; ++i)
		{
			device_entry* e = &entries[i];
			IMMDevice* device = NULL;
			if (SUCCEEDED(IMMDeviceCollection_Item(collection, i, &device)) && device != NULL)
			{
				wchar_t* wide = NULL;
				if (SUCCEEDED(IMMDevice_GetId(device, &wide)) && wide != NULL)
				{
					e->id = win_narrow(&arena, win_wide_cstr(wide));
					e->valid = e->id.len != 0 && e->id.len < sizeof((pf_audio_device*)0)->id;
					e->name = friendly_name(device, &arena, i);
				}
				/* Freed on failure too: GetId may hand back a string it did not finish. */
				if (wide != NULL)
				{
					CoTaskMemFree(wide);
				}
				IMMDevice_Release(device);
			}
			e->current = e->valid && default_id.len != 0 && dd_string_eq(e->id, default_id);
		}

		/* Endpoints of one name - the speakers of two monitors of a model - are numbered after the first, in the order
		   the system enumerates them, so that a list of them tells them apart. */
		uint32_t listed = 0;
		for (uint32_t i = 0; i < total; ++i)
		{
			device_entry* e = &entries[i];
			if (!e->valid)
			{
				continue;
			}
			uint32_t same = 0;
			for (uint32_t j = 0; j < i; ++j)
			{
				if (entries[j].valid && dd_string_eq(entries[j].name, e->name))
				{
					++same;
				}
			}
			e->listed = e->name;
			if (same != 0)
			{
				char text[WIN_NAME_CHARS + 16];
				const size_t keep = cut_at_character(e->name, WIN_NAME_CHARS);
				const int n = snprintf(text, sizeof text, "%.*s (%" PRIu32 ")", (int)keep, (const char*)e->name.p,
				                       same + 1);
				e->listed = dd_arena_string(&arena, dd_string_make((const uint8_t*)text, written(n, sizeof text)));
			}
			++listed;
		}

		/* The default first, then the rest in the order the system gave them. */
		uint32_t slot = 0;
		for (int pass = 0; pass < 2; ++pass)
		{
			const bool wanted_current = pass == 0;
			for (uint32_t i = 0; i < total; ++i)
			{
				const device_entry* e = &entries[i];
				if (!e->valid || e->current != wanted_current)
				{
					continue;
				}
				if (slot < out.len)
				{
					pf_audio_device* d = &out.p[slot];
					memset(d, 0, sizeof *d);
					copy_text(win_chars_make(d->id, sizeof d->id), e->id);
					copy_text(win_chars_make(d->name, sizeof d->name), e->listed);
					d->current = e->current;
				}
				++slot;
			}
		}
		*count = listed;
		if (listed > out.len)
		{
			status = DD_TOO_SMALL;
		}
	}

	if (collection != NULL)
	{
		IMMDeviceCollection_Release(collection);
	}
	if (enumerator != NULL)
	{
		IMMDeviceEnumerator_Release(enumerator);
	}
	dd_arena_free(&arena);
	if (joined)
	{
		CoUninitialize();
	}
	return status;
}

/* ---- The default output and its mixer ---------------------------------------------------------------------------- */

/* The output's source: renders a chunk of the mixer into the ring, with the output's lock held. */
static void engine_source(void* ctx, win_output* output, uint32_t frames)
{
	win_engine* e = (win_engine*)ctx;
	if (pf_mix_idle(&e->mixer))
	{
		return;
	}
	const pf_mix_format mix = win_output_mix(output);
	const uint32_t bytes = pf_mix_frame_bytes(mix) * frames;
	pf_mix_render(&e->mixer, mix, frames, e->chunk);
	win_output_put_locked(output, dd_view_u8_make(e->chunk, bytes));
}

/* Under engine_lock. */
static dd_status engine_open_locked(void)
{
	const dd_allocator* heap = sys_heap_allocator();
	win_engine* e = (win_engine*)dd_alloc(heap, sizeof *e);
	if (e == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(e, 0, sizeof *e);

	win_output_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.device = NULL;
	spec.ring_seconds = 0.0;
	spec.reconnect = true;
	spec.source = engine_source;
	spec.ctx = e;
	spec.alloc = heap;
	const dd_status status = win_output_open(&spec, &e->output);
	if (status != DD_OK)
	{
		dd_free(heap, e, sizeof *e);
		return status;
	}
	s_engine = e;
	return DD_OK;
}

static dd_status engine_acquire(win_engine** out)
{
	sys_mutex_lock_exclusive(&engine_lock);
	dd_status status = DD_OK;
	if (s_engine == NULL)
	{
		status = engine_open_locked();
	}
	if (status == DD_OK)
	{
		++s_engine->holders;
		*out = s_engine;
	}
	sys_mutex_unlock_exclusive(&engine_lock);
	return status;
}

/* The last holder ends the output: engine_lock is dropped before joining its render thread. */
static void engine_release(win_engine* e)
{
	win_engine* close_me = NULL;
	sys_mutex_lock_exclusive(&engine_lock);
	if (e->holders > 0)
	{
		--e->holders;
	}
	if (e->holders == 0 && s_engine == e)
	{
		s_engine = NULL;
		close_me = e;
	}
	sys_mutex_unlock_exclusive(&engine_lock);
	if (close_me != NULL)
	{
		win_output_close(close_me->output);
		close_me->output = NULL;
		dd_free(sys_heap_allocator(), close_me, sizeof *close_me);
	}
}

uint32_t win_audio_caps(void)
{
	/* Whether there is a default playback device: no stream is made on it, which could wait on its driver. Asked once,
	   since a capability does not change for a run. */
	static LONG probed;
	LONG answer = InterlockedCompareExchange(&probed, 0, 0);
	if (answer == 0)
	{
		const bool joined = com_join_here();
		IMMDeviceEnumerator* enumerator = NULL;
		IMMDevice* device = NULL;
		if (SUCCEEDED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator,
		                               (void**)&enumerator)))
		{
			if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device)))
			{
				device = NULL;
				if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eMultimedia, &device)))
				{
					device = NULL;
				}
			}
			IMMDeviceEnumerator_Release(enumerator);
		}
		answer = device != NULL ? 1 : 2;
		if (device != NULL)
		{
			IMMDevice_Release(device);
		}
		if (joined)
		{
			CoUninitialize();
		}
		InterlockedExchange(&probed, answer);
	}
	return answer == 1 ? PF_CAP_AUDIO : 0;
}

void win_audio_lose_engine(void)
{
	sys_mutex_lock_exclusive(&engine_lock);
	if (s_engine != NULL)
	{
		pf_audio_output output;
		output.native = (uintptr_t)s_engine->output;
		win_audio_lose_output(&output);
	}
	sys_mutex_unlock_exclusive(&engine_lock);
}

bool win_audio_engine_open(void)
{
	sys_mutex_lock_exclusive(&engine_lock);
	const bool open = s_engine != NULL;
	sys_mutex_unlock_exclusive(&engine_lock);
	return open;
}

bool win_audio_engine_playing(void)
{
	bool playing = false;
	sys_mutex_lock_exclusive(&engine_lock);
	if (s_engine != NULL)
	{
		pf_audio_output output;
		output.native = (uintptr_t)s_engine->output;
		playing = !pf_audio_output_stopped(&output);
	}
	sys_mutex_unlock_exclusive(&engine_lock);
	return playing;
}

/* ---- Sounds ------------------------------------------------------------------------------------------------------ */

dd_status pf_sound_create(dd_view_u8 wav, const dd_allocator* alloc, pf_sound* out)
{
	out->native = 0;
	if (alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	win_engine* e = NULL;
	dd_status status = engine_acquire(&e);
	if (status != DD_OK)
	{
		return status;
	}

	pf_wav info;
	status = pf_wav_parse(wav, &info);
	if (status != DD_OK)
	{
		engine_release(e);
		return status;
	}
	win_sound* s = (win_sound*)dd_alloc(alloc, sizeof *s);
	if (s == NULL)
	{
		engine_release(e);
		return DD_NO_MEMORY;
	}
	memset(s, 0, sizeof *s);
	s->alloc = *alloc;
	status = pf_mix_sound_create(&info, alloc, &s->mix);
	if (status != DD_OK)
	{
		dd_free(alloc, s, sizeof *s);
		engine_release(e);
		return status;
	}

	s->engine = e;
	win_output_lock(e->output);
	const bool added = pf_mix_add(&e->mixer, s->mix, PF_MIX_SOUND);
	win_output_unlock(e->output);
	if (!added)
	{
		pf_mix_sound_destroy(s->mix);
		dd_free(alloc, s, sizeof *s);
		engine_release(e);
		return DD_LIMIT;
	}
	out->native = (uintptr_t)s;
	return DD_OK;
}

void pf_sound_destroy(pf_sound* sound)
{
	win_sound* s = (win_sound*)sound->native;
	sound->native = 0;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_remove(&s->engine->mixer, s->mix);
	win_output_unlock(s->engine->output);
	pf_mix_sound_destroy(s->mix);
	engine_release(s->engine);
	const dd_allocator alloc = s->alloc;
	dd_free(&alloc, s, sizeof *s);
}

void pf_sound_play(pf_sound* sound, bool loop)
{
	win_sound* s = (win_sound*)sound->native;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_sound_play(s->mix, loop);
	win_output_unlock(s->engine->output);
	win_output_kick(s->engine->output);
}

void pf_sound_stop(pf_sound* sound)
{
	win_sound* s = (win_sound*)sound->native;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_sound_stop(s->mix);
	win_output_unlock(s->engine->output);
}

void pf_sound_set_frequency(pf_sound* sound, uint32_t hz)
{
	win_sound* s = (win_sound*)sound->native;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_sound_set_frequency(s->mix, hz);
	win_output_unlock(s->engine->output);
}

void pf_sound_set_volume(pf_sound* sound, float gain)
{
	win_sound* s = (win_sound*)sound->native;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_sound_set_volume(s->mix, gain);
	win_output_unlock(s->engine->output);
}

void pf_sound_set_pan(pf_sound* sound, float pan)
{
	win_sound* s = (win_sound*)sound->native;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_sound_set_pan(s->mix, pan);
	win_output_unlock(s->engine->output);
}

bool pf_sound_position(const pf_sound* sound, uint32_t* bytes)
{
	win_sound* s = (win_sound*)sound->native;
	if (s == NULL)
	{
		*bytes = 0;
		return false;
	}
	win_output_lock(s->engine->output);
	*bytes = pf_mix_sound_position(s->mix);
	win_output_unlock(s->engine->output);
	return true;
}

void pf_sound_set_position(pf_sound* sound, uint32_t bytes)
{
	win_sound* s = (win_sound*)sound->native;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_sound_set_position(s->mix, bytes);
	win_output_unlock(s->engine->output);
}

/* ---- Streams ----------------------------------------------------------------------------------------------------- */

/* Called under the output's lock, by the render thread or by a stop: a producer waiting for room is woken. */
static void stream_freed(void* ctx)
{
	sys_event_set(&((win_stream*)ctx)->room);
}

dd_status pf_audio_stream_open(uint32_t sample_rate, uint32_t channels, uint32_t max_blocks, const dd_allocator* alloc,
                               pf_audio_stream* out)
{
	out->native = 0;
	if (sample_rate == 0 || channels < 1 || channels > 2 || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (max_blocks == 0)
	{
		max_blocks = WIN_STREAM_BLOCKS;
	}

	win_engine* e = NULL;
	dd_status status = engine_acquire(&e);
	if (status != DD_OK)
	{
		return status;
	}

	win_stream* s = (win_stream*)dd_alloc(alloc, sizeof *s);
	if (s == NULL)
	{
		engine_release(e);
		return DD_NO_MEMORY;
	}
	memset(s, 0, sizeof *s);
	s->alloc = *alloc;
	s->engine = e;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (sys_event_init(&s->room, false, false, &error) != DD_OK ||
	    sys_event_init(&s->wake, false, false, &error) != DD_OK)
	{
		sys_event_destroy(&s->wake);
		sys_event_destroy(&s->room);
		dd_free(alloc, s, sizeof *s);
		engine_release(e);
		return DD_NO_MEMORY;
	}
	status = pf_mix_stream_create(sample_rate, channels, max_blocks, stream_freed, s, alloc, &s->mix);
	if (status != DD_OK)
	{
		sys_event_destroy(&s->wake);
		sys_event_destroy(&s->room);
		dd_free(alloc, s, sizeof *s);
		engine_release(e);
		return status;
	}

	win_output_lock(e->output);
	const bool added = pf_mix_add(&e->mixer, s->mix, PF_MIX_STREAM);
	win_output_unlock(e->output);
	if (!added)
	{
		pf_mix_stream_destroy(s->mix);
		sys_event_destroy(&s->wake);
		sys_event_destroy(&s->room);
		dd_free(alloc, s, sizeof *s);
		engine_release(e);
		return DD_LIMIT;
	}
	out->native = (uintptr_t)s;
	return DD_OK;
}

void pf_audio_stream_close(pf_audio_stream* stream)
{
	win_stream* s = (win_stream*)stream->native;
	stream->native = 0;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_remove(&s->engine->mixer, s->mix);
	win_output_unlock(s->engine->output);
	pf_mix_stream_destroy(s->mix);
	sys_event_destroy(&s->wake);
	sys_event_destroy(&s->room);
	engine_release(s->engine);
	const dd_allocator alloc = s->alloc;
	dd_free(&alloc, s, sizeof *s);
}

uint32_t pf_audio_stream_queued(const pf_audio_stream* stream)
{
	win_stream* s = (win_stream*)stream->native;
	if (s == NULL)
	{
		return 0;
	}
	win_output_lock(s->engine->output);
	const uint32_t queued = pf_mix_stream_queued(s->mix);
	win_output_unlock(s->engine->output);
	return queued;
}

bool pf_audio_stream_can_write(const pf_audio_stream* stream)
{
	win_stream* s = (win_stream*)stream->native;
	if (s == NULL)
	{
		return false;
	}
	win_output_lock(s->engine->output);
	const bool room = pf_mix_stream_can_write(s->mix);
	win_output_unlock(s->engine->output);
	return room;
}

dd_status pf_audio_stream_wait(pf_audio_stream* stream, uint32_t timeout_ms)
{
	win_stream* s = (win_stream*)stream->native;
	if (s == NULL)
	{
		return DD_UNSUPPORTED;
	}
	const uint64_t started = (uint64_t)GetTickCount64();
	for (;;)
	{
		if (pf_audio_stream_can_write(stream))
		{
			return DD_OK;
		}

		uint32_t left = SYS_WAIT_INFINITE;
		if (timeout_ms != SYS_WAIT_INFINITE)
		{
			const uint64_t elapsed = (uint64_t)GetTickCount64() - started;
			if (elapsed >= timeout_ms)
			{
				return DD_TIMEOUT;
			}
			left = (uint32_t)(timeout_ms - elapsed);
		}
		sys_event* events[2] = {&s->room, &s->wake};
		sys_event_list list;
		list.p = events;
		list.len = 2;
		size_t index = 0;
		if (sys_event_wait_any(list, left, &index) != DD_OK)
		{
			return pf_audio_stream_can_write(stream) ? DD_OK : DD_TIMEOUT; /* the timeout ended the wait */
		}
		if (index == 1)
		{
			return DD_OK; /* woken */
		}
		/* Room was freed: look again. */
	}
}

void pf_audio_stream_wake(pf_audio_stream* stream)
{
	win_stream* s = (win_stream*)stream->native;
	if (s != NULL)
	{
		sys_event_set(&s->wake);
	}
}

bool pf_audio_stream_write(pf_audio_stream* stream, dd_view_u8 block)
{
	win_stream* s = (win_stream*)stream->native;
	if (s == NULL)
	{
		return false;
	}
	pf_mix_ring_buf buf = {NULL, 0};
	bool taken = false;
	for (;;)
	{
		win_output_lock(s->engine->output);
		const size_t need = pf_mix_stream_need(s->mix, block);
		if (need == 0 || buf.cap >= need)
		{
			taken = pf_mix_stream_write_locked(s->mix, block, &buf);
			win_output_unlock(s->engine->output);
			break;
		}
		win_output_unlock(s->engine->output);
		pf_mix_stream_free_buf(s->mix, &buf);
		if (!pf_mix_stream_alloc_buf(s->mix, need, &buf))
		{
			break;
		}
	}
	pf_mix_stream_free_buf(s->mix, &buf);
	if (taken)
	{
		win_output_kick(s->engine->output);
	}
	return taken;
}

void pf_audio_stream_set_volume(pf_audio_stream* stream, float gain)
{
	win_stream* s = (win_stream*)stream->native;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_stream_set_volume(s->mix, gain);
	win_output_unlock(s->engine->output);
}

void pf_audio_stream_stop(pf_audio_stream* stream)
{
	win_stream* s = (win_stream*)stream->native;
	if (s == NULL)
	{
		return;
	}
	win_output_lock(s->engine->output);
	pf_mix_stream_stop(s->mix);
	win_output_unlock(s->engine->output);
}
