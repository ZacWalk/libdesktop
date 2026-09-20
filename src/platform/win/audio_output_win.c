// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: an audio output on Windows - a WASAPI endpoint opened in shared mode in its own mix format, and the render
// thread of the service's own that drains a ring of bytes into it as the endpoint asks. The ring is the service's
// memory: an owner writes it (pf_audio_output_write, pf_audio_output_silence), or a source renders into it under the
// lock (the default output's mixer). The endpoint's objects are made on the render thread, which joins the
// multithreaded apartment, so the owner's calls from its own apartment reach them directly. It is fenced: it calls the
// system.

#define COBJMACROS
#include "win_internal.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <objbase.h>
#include <propidl.h>
#include <propsys.h>

#include "audio_win.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The audio interfaces' identifiers. The SDK declares them for C and leaves their definitions to the MIDL output, which
   no library here links, so they are defined once, here, from the SDK's own MIDL_INTERFACE identifiers. */
const CLSID CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
const IID IID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
const IID IID_IAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4c32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
const IID IID_IAudioRenderClient = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
const IID IID_IAudioClock = {0xCD63314F, 0x3FBA, 0x4a1b, {0x81, 0x2C, 0xEF, 0x96, 0x35, 0x87, 0x28, 0xE7}};
const IID IID_ISimpleAudioVolume = {0x87CE5498, 0x68D6, 0x44E5, {0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8}};

/* The KSDATAFORMAT sub-formats, which the mix format of an endpoint names; defined here so no library has to. */
static const GUID ks_subtype_pcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID ks_subtype_ieee_float = {0x00000003,
                                           0x0000,
                                           0x0010,
                                           {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

enum
{
	WIN_OUTPUT_ID_MAX = 256,       /* a device id's UTF-16 units, the terminator included */
	WIN_OUTPUT_CONNECT_MS = 20000, /* how long an open waits for its endpoint to answer */
	WIN_OUTPUT_TICK_MS = 50,       /* the longest the render thread waits for its endpoint */
	WIN_OUTPUT_RECONNECT_MS = 250, /* how long the default output waits before it opens its device again */
	WIN_OUTPUT_SOURCE_CHUNKS = 2   /* what a source's ring holds, in its chunks, at least */
};

struct win_output
{
	/* The endpoint, as the render thread made it; null while none is open. Under the lock. */
	IAudioClient* client;
	IAudioRenderClient* render;
	ISimpleAudioVolume* volume;
	IAudioClock* clock;
	WAVEFORMATEX* format;
	uint32_t buffer_frames;
	pf_audio_format info;
	pf_mix_format mix;
	uint32_t frame_bytes;
	float gain;         /* what the owner asked for */
	float gain_applied; /* what the endpoint has, -1 before any */
	bool playing;
	bool lost;

	/* What the output's memory comes from: the owner's allocator, which its render thread takes the ring from too. */
	dd_allocator alloc;
	/* The ring the render thread drains: frame-aligned bytes in storage of its own. */
	uint8_t* ring;
	size_t ring_cap;
	size_t ring_head;
	size_t ring_used;

	sys_mutex lock;
	sys_event device; /* automatic: the endpoint asks for data */
	sys_event room;   /* automatic: the ring has room again */
	sys_event wake;   /* automatic: pf_audio_output_wake */
	sys_event quit;   /* manual: the output is closing */
	sys_event ready;  /* automatic: the render thread has answered the open */
	sys_thread thread;
	dd_status open_status; /* written by the render thread before ready */

	wchar_t device_id[WIN_OUTPUT_ID_MAX]; /* empty: the default endpoint */
	double ring_seconds;
	bool reconnect;
	win_source_fn source;
	void* source_ctx;
};

/* ---- Helpers ----------------------------------------------------------------------------------------------------- */

static void note(const char* message)
{
	sys_log* log = pf_log();
	if (log != NULL)
	{
		sys_log_write(log, SYS_LOG_ONCE, dd_string_cstr("win_audio"), dd_string_cstr(message));
	}
}

static bool is_lost(HRESULT hr)
{
	return hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED ||
	       hr == AUDCLNT_E_SERVICE_NOT_RUNNING || hr == AUDCLNT_E_ENDPOINT_CREATE_FAILED;
}

/* A call that failed: an endpoint that went is lost to its owner; anything else is logged once, and the call is left to
   be tried again. */
static void fail_locked(win_output* o, HRESULT hr)
{
	if (is_lost(hr))
	{
		o->lost = true;
		return;
	}
	char text[96];
	(void)snprintf(text, sizeof text, "an audio call failed with %08" PRIx32, (uint32_t)hr);
	note(text);
}

static bool com_join(void)
{
	return SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
}

static HANDLE join_pro_audio(void)
{
	DWORD index = 0;
	return AvSetMmThreadCharacteristicsW(L"Pro Audio", &index);
}

static void leave_pro_audio(HANDLE task)
{
	if (task != NULL)
	{
		(void)AvRevertMmThreadCharacteristics(task);
	}
}

/* The ring: its bytes from the head, in order, with the wrap, as many as dst holds. */
static void ring_read(const win_output* o, const dd_slice_u8 dst)
{
	const size_t n = dst.len;
	const size_t first = n < o->ring_cap - o->ring_head ? n : o->ring_cap - o->ring_head;
	memcpy(dst.p, o->ring + o->ring_head, first);
	memcpy(dst.p + first, o->ring, n - first);
}

/* Bytes written after the tail, with the wrap. */
static void ring_write(win_output* o, const dd_view_u8 src)
{
	const size_t n = src.len;
	if (n == 0)
	{
		return;
	}
	const size_t tail = (o->ring_head + o->ring_used) % o->ring_cap;
	const size_t first = n < o->ring_cap - tail ? n : o->ring_cap - tail;
	memcpy(o->ring + tail, src.p, first);
	memcpy(o->ring, src.p + first, n - first);
	o->ring_used += n;
}

static size_t ring_free(const win_output* o)
{
	return o->ring_cap - o->ring_used;
}

/* ---- The endpoint ------------------------------------------------------------------------------------------------ */

typedef struct endpoint
{
	IAudioClient* client;
	IAudioRenderClient* render;
	ISimpleAudioVolume* volume;
	IAudioClock* clock;
	WAVEFORMATEX* format;
	uint32_t buffer_frames;
} endpoint;

static void endpoint_release(endpoint* ep)
{
	if (ep->clock != NULL)
	{
		IAudioClock_Release(ep->clock);
	}
	if (ep->volume != NULL)
	{
		ISimpleAudioVolume_Release(ep->volume);
	}
	if (ep->render != NULL)
	{
		IAudioRenderClient_Release(ep->render);
	}
	if (ep->client != NULL)
	{
		IAudioClient_Release(ep->client);
	}
	if (ep->format != NULL)
	{
		CoTaskMemFree(ep->format);
	}
	memset(ep, 0, sizeof *ep);
}

/* The mix format as the platform writes it, or DD_UNSUPPORTED: float of 32 bits, or PCM of 16 or 32. */
static dd_status format_mix(const WAVEFORMATEX* f, pf_mix_format* out, pf_audio_format* info)
{
	pf_mix_kind kind = PF_MIX_NONE;
	if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && f->wBitsPerSample == 32)
	{
		kind = PF_MIX_F32;
	}
	else if (f->wFormatTag == WAVE_FORMAT_PCM && f->wBitsPerSample == 16)
	{
		kind = PF_MIX_S16;
	}
	else if (f->wFormatTag == WAVE_FORMAT_PCM && f->wBitsPerSample == 32)
	{
		kind = PF_MIX_S32;
	}
	else if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
	         f->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
	{
		const WAVEFORMATEXTENSIBLE* ext = (const WAVEFORMATEXTENSIBLE*)f;
		if (memcmp(&ext->SubFormat, &ks_subtype_ieee_float, sizeof(GUID)) == 0 && f->wBitsPerSample == 32)
		{
			kind = PF_MIX_F32;
		}
		else if (memcmp(&ext->SubFormat, &ks_subtype_pcm, sizeof(GUID)) == 0 && f->wBitsPerSample == 16)
		{
			kind = PF_MIX_S16;
		}
		else if (memcmp(&ext->SubFormat, &ks_subtype_pcm, sizeof(GUID)) == 0 && f->wBitsPerSample == 32)
		{
			kind = PF_MIX_S32;
		}
	}

	if (kind == PF_MIX_NONE || f->nChannels == 0 || f->nSamplesPerSec == 0)
	{
		return DD_UNSUPPORTED;
	}

	out->sample_rate = f->nSamplesPerSec;
	out->channels = f->nChannels;
	out->kind = kind;

	info->sample_rate = f->nSamplesPerSec;
	info->channels = f->nChannels;
	info->sample_format = kind == PF_MIX_F32 ? PF_SAMPLE_F32 : (kind == PF_MIX_S16 ? PF_SAMPLE_S16 : PF_SAMPLE_S32);
	info->channel_mask = 0;
	if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
	{
		info->channel_mask = ((const WAVEFORMATEXTENSIBLE*)f)->dwChannelMask;
	}
	return DD_OK;
}

/* The services an initialised endpoint renders through, and the event that wakes the render thread: false where one
   is missing. */
static bool endpoint_services(endpoint* ep, HANDLE event)
{
	return SUCCEEDED(IAudioClient_SetEventHandle(ep->client, event)) &&
	       SUCCEEDED(IAudioClient_GetBufferSize(ep->client, &ep->buffer_frames)) &&
	       SUCCEEDED(IAudioClient_GetService(ep->client, &IID_IAudioRenderClient, (void**)&ep->render)) &&
	       SUCCEEDED(IAudioClient_GetService(ep->client, &IID_ISimpleAudioVolume, (void**)&ep->volume)) &&
	       SUCCEEDED(IAudioClient_GetService(ep->client, &IID_IAudioClock, (void**)&ep->clock));
}

/* Activates an endpoint and initialises it in shared mode, event-driven, in its mix format. */
static dd_status endpoint_make(IMMDevice* device, HANDLE event, endpoint* ep, pf_mix_format* mix, pf_audio_format* info)
{
	memset(ep, 0, sizeof *ep);
	dd_status status = DD_UNSUPPORTED;
	if (SUCCEEDED(IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&ep->client)) &&
	    SUCCEEDED(IAudioClient_GetMixFormat(ep->client, &ep->format)) && ep->format != NULL)
	{
		status = format_mix(ep->format, mix, info);
	}
	/* The device's own period: the endpoint asks for data each time it needs some, and the render thread is woken for
	   it. */
	if (status == DD_OK &&
	    (FAILED(IAudioClient_Initialize(ep->client, AUDCLNT_SHAREMODE_SHARED,
	                                    AUDCLNT_STREAMFLAGS_NOPERSIST | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0,
	                                    ep->format, NULL)) ||
	     !endpoint_services(ep, event)))
	{
		status = DD_UNSUPPORTED;
	}
	if (status != DD_OK)
	{
		endpoint_release(ep);
	}
	return status;
}

/* The endpoint named by the output's id, else the default console endpoint, else the default multimedia one. */
static dd_status endpoint_open(win_output* o, HANDLE event, endpoint* ep, pf_mix_format* mix, pf_audio_format* info)
{
	IMMDeviceEnumerator* enumerator = NULL;
	if (FAILED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator,
	                            (void**)&enumerator)))
	{
		return DD_UNSUPPORTED;
	}

	dd_status status = DD_UNSUPPORTED;
	IMMDevice* device = NULL;
	if (o->device_id[0] != 0 && SUCCEEDED(IMMDeviceEnumerator_GetDevice(enumerator, o->device_id, &device)))
	{
		status = endpoint_make(device, event, ep, mix, info);
		IMMDevice_Release(device);
		device = NULL;
	}
	if (status != DD_OK &&
	    SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device)))
	{
		status = endpoint_make(device, event, ep, mix, info);
		IMMDevice_Release(device);
		device = NULL;
	}
	if (status != DD_OK &&
	    SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eMultimedia, &device)))
	{
		status = endpoint_make(device, event, ep, mix, info);
		IMMDevice_Release(device);
	}
	IMMDeviceEnumerator_Release(enumerator);
	return status;
}

/* Puts the endpoint in place and sizes the ring for it. Under the lock, where the endpoint is taken and given back. */
static dd_status connect(win_output* o)
{
	endpoint ep;
	pf_mix_format mix;
	pf_audio_format info;
	const HANDLE event = (HANDLE)o->device.native;
	dd_status status = endpoint_open(o, event, &ep, &mix, &info);
	if (status != DD_OK)
	{
		return status;
	}
	if (o->source != NULL && mix.channels > WIN_SOURCE_MAX_CHANNELS)
	{
		endpoint_release(&ep);
		return DD_UNSUPPORTED;
	}

	/* The ring holds what the device's buffer holds, and what the owner asked for, and two chunks of a source. */
	const uint32_t frame_bytes = pf_mix_frame_bytes(mix);
	size_t want = (size_t)ep.buffer_frames * frame_bytes;
	if (o->ring_seconds > 0.0)
	{
		if (o->ring_seconds > PF_AUDIO_RING_MAX_SECONDS)
		{
			endpoint_release(&ep);
			return DD_LIMIT;
		}
		const double seconds_bytes = ceil(o->ring_seconds * (double)mix.sample_rate) * frame_bytes;
		if (seconds_bytes > (double)want)
		{
			want = (size_t)seconds_bytes;
		}
	}
	if (o->source != NULL)
	{
		const size_t chunks = (size_t)WIN_OUTPUT_SOURCE_CHUNKS * PF_MIX_CHUNK_FRAMES * frame_bytes;
		if (chunks > want)
		{
			want = chunks;
		}
	}

	uint8_t* ring = NULL;
	if (want > o->ring_cap)
	{
		ring = (uint8_t*)dd_alloc(&o->alloc, want);
		if (ring == NULL)
		{
			endpoint_release(&ep);
			return DD_NO_MEMORY;
		}
	}

	win_output_lock(o);
	if (ring != NULL)
	{
		dd_free(&o->alloc, o->ring, o->ring_cap);
		o->ring = ring;
		o->ring_cap = want;
	}
	o->ring_head = 0;
	o->ring_used = 0;
	o->client = ep.client;
	o->render = ep.render;
	o->volume = ep.volume;
	o->clock = ep.clock;
	o->format = ep.format;
	o->buffer_frames = ep.buffer_frames;
	o->info = info;
	o->mix = mix;
	o->frame_bytes = frame_bytes;
	o->playing = false;
	o->lost = false;
	if (o->volume != NULL && o->gain_applied != o->gain)
	{
		if (SUCCEEDED(ISimpleAudioVolume_SetMasterVolume(o->volume, o->gain, NULL)))
		{
			o->gain_applied = o->gain;
		}
	}
	win_output_unlock(o);
	return DD_OK;
}

/* Gives the endpoint back: stopped, released, with its format returned to the system. */
static void disconnect(win_output* o)
{
	win_output_lock(o);
	if (o->client != NULL)
	{
		(void)IAudioClient_Stop(o->client);
	}
	endpoint ep;
	ep.client = o->client;
	ep.render = o->render;
	ep.volume = o->volume;
	ep.clock = o->clock;
	ep.format = o->format;
	ep.buffer_frames = o->buffer_frames;
	o->client = NULL;
	o->render = NULL;
	o->volume = NULL;
	o->clock = NULL;
	o->format = NULL;
	o->buffer_frames = 0;
	o->frame_bytes = 0;
	o->playing = false;
	o->gain_applied = -1.0f;
	win_output_unlock(o);
	endpoint_release(&ep);
}

/* ---- The render thread ------------------------------------------------------------------------------------------- */

/* The source fills the ring while it has room for a chunk: its mixer's state is the output's, under this lock. */
static void fill_locked(win_output* o)
{
	const size_t chunk = (size_t)PF_MIX_CHUNK_FRAMES * o->frame_bytes;
	while (o->frame_bytes != 0 && ring_free(o) >= chunk)
	{
		const size_t before = o->ring_used;
		o->source(o->source_ctx, o, PF_MIX_CHUNK_FRAMES);
		if (o->ring_used == before)
		{
			break; /* a source that wrote nothing is not asked again until the next pass */
		}
	}
}

/* Copies what the ring holds into the endpoint's buffer, as far as the endpoint has room. */
static void drain_locked(win_output* o)
{
	if (o->client == NULL || o->frame_bytes == 0)
	{
		return;
	}
	UINT32 padding = 0;
	HRESULT hr = IAudioClient_GetCurrentPadding(o->client, &padding);
	if (FAILED(hr))
	{
		fail_locked(o, hr);
		return;
	}
	const uint32_t room = o->buffer_frames > padding ? o->buffer_frames - padding : 0;
	const uint32_t queued = (uint32_t)(o->ring_used / o->frame_bytes);
	const uint32_t frames = room < queued ? room : queued;
	if (frames == 0)
	{
		return;
	}

	BYTE* data = NULL;
	hr = IAudioRenderClient_GetBuffer(o->render, frames, &data);
	if (FAILED(hr) || data == NULL)
	{
		fail_locked(o, hr);
		return;
	}
	const size_t bytes = (size_t)frames * o->frame_bytes;
	ring_read(o, dd_slice_u8_make(data, bytes));
	hr = IAudioRenderClient_ReleaseBuffer(o->render, frames, 0);
	o->ring_head = (o->ring_head + bytes) % o->ring_cap;
	o->ring_used -= bytes;
	sys_event_set(&o->room);
	if (FAILED(hr))
	{
		fail_locked(o, hr);
	}
}

static void run(win_output* o)
{
	sys_event* events[2] = {&o->device, &o->quit};
	sys_event_list list;
	list.p = events;
	list.len = 2;

	for (;;)
	{
		if (sys_event_wait(&o->quit, 0) == DD_OK)
		{
			return;
		}

		win_output_lock(o);
		if (!o->lost)
		{
			if (o->source != NULL)
			{
				fill_locked(o);
			}
			drain_locked(o);
			/* The default output plays while it has a device: what a source renders is heard as it is rendered. */
			if (o->source != NULL && !o->playing && o->client != NULL)
			{
				const HRESULT hr = IAudioClient_Start(o->client);
				o->playing = SUCCEEDED(hr);
				if (FAILED(hr))
				{
					fail_locked(o, hr);
				}
			}
		}
		const bool lost = o->lost;
		win_output_unlock(o);

		if (!lost)
		{
			size_t index = 0;
			(void)sys_event_wait_any(list, WIN_OUTPUT_TICK_MS, &index);
			continue;
		}
		if (!o->reconnect)
		{
			/* An owner's device that went stays as it is until the owner closes the output. */
			(void)sys_event_wait(&o->quit, SYS_WAIT_INFINITE);
			return;
		}
		/* The default output opens its device again, a quarter of a second apart, until one answers. */
		if (sys_event_wait(&o->quit, WIN_OUTPUT_RECONNECT_MS) == DD_OK)
		{
			return;
		}
		disconnect(o);
		if (connect(o) != DD_OK)
		{
			note("the default audio output could not open its device, and will try again");
		}
	}
}

static void output_main(void* ctx)
{
	win_output* o = (win_output*)ctx;
	const bool joined = com_join();
	HANDLE task = join_pro_audio();

	const dd_status status = connect(o);
	win_output_lock(o);
	o->open_status = status;
	win_output_unlock(o);
	sys_event_set(&o->ready);

	if (status == DD_OK)
	{
		run(o);
	}
	disconnect(o);
	leave_pro_audio(task);
	if (joined)
	{
		CoUninitialize();
	}
}

/* ---- The output's life ------------------------------------------------------------------------------------------- */

void win_output_lock(win_output* output)
{
	sys_mutex_lock_exclusive(&output->lock);
}

void win_output_unlock(win_output* output)
{
	sys_mutex_unlock_exclusive(&output->lock);
}

pf_mix_format win_output_mix(const win_output* output)
{
	return output->mix;
}

bool win_output_room_locked(const win_output* output, uint32_t frames)
{
	return output->frame_bytes != 0 && ring_free(output) >= (size_t)frames * output->frame_bytes;
}

void win_output_put_locked(win_output* output, dd_view_u8 bytes)
{
	LD_CHECK(bytes.len <= ring_free(output));
	ring_write(output, bytes);
}

void win_output_close(win_output* o)
{
	if (o == NULL)
	{
		return;
	}
	sys_event_set(&o->quit);
	sys_thread_join(&o->thread);
	sys_event_destroy(&o->ready);
	sys_event_destroy(&o->quit);
	sys_event_destroy(&o->wake);
	sys_event_destroy(&o->room);
	sys_event_destroy(&o->device);
	const dd_allocator alloc = o->alloc;
	dd_free(&alloc, o->ring, o->ring_cap);
	dd_free(&alloc, o, sizeof *o);
}

dd_status win_output_open(const win_output_spec* spec, win_output** out)
{
	*out = NULL;
	size_t n = 0;
	if (spec->device != NULL)
	{
		while (n < WIN_OUTPUT_ID_MAX && spec->device[n] != 0)
		{
			++n;
		}
		if (n == WIN_OUTPUT_ID_MAX)
		{
			return DD_INVALID_ARGUMENT;
		}
	}

	if (spec->alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	win_output* o = (win_output*)dd_alloc(spec->alloc, sizeof *o);
	if (o == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(o, 0, sizeof *o);
	o->alloc = *spec->alloc;
	if (spec->device != NULL)
	{
		memcpy(o->device_id, spec->device, (n + 1) * sizeof o->device_id[0]);
	}
	o->gain = 1.0f;
	o->gain_applied = -1.0f;
	o->ring_seconds = spec->ring_seconds > 0.0 ? spec->ring_seconds : 0.0;
	o->reconnect = spec->reconnect;
	o->source = spec->source;
	o->source_ctx = spec->ctx;
	o->open_status = DD_UNSUPPORTED;

	/* Every event is made before the thread starts, so the close that a failed open runs finds them all. */
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_status es = sys_event_init(&o->device, false, false, &error);
	if (es == DD_OK)
	{
		es = sys_event_init(&o->room, false, false, &error);
	}
	if (es == DD_OK)
	{
		es = sys_event_init(&o->wake, false, false, &error);
	}
	if (es == DD_OK)
	{
		es = sys_event_init(&o->quit, true, false, &error);
	}
	if (es == DD_OK)
	{
		es = sys_event_init(&o->ready, false, false, &error);
	}
	if (es != DD_OK)
	{
		sys_event_destroy(&o->ready);
		sys_event_destroy(&o->quit);
		sys_event_destroy(&o->wake);
		sys_event_destroy(&o->room);
		sys_event_destroy(&o->device);
		dd_free(spec->alloc, o, sizeof *o);
		return es == DD_NO_MEMORY ? DD_NO_MEMORY : DD_IO;
	}

	if (sys_thread_start(&o->thread, output_main, o, &error) != DD_OK)
	{
		win_output_close(o);
		return DD_IO;
	}
	if (sys_event_wait(&o->ready, WIN_OUTPUT_CONNECT_MS) != DD_OK)
	{
		win_output_close(o);
		return DD_TIMEOUT;
	}
	win_output_lock(o);
	const dd_status status = o->open_status;
	win_output_unlock(o);
	if (status != DD_OK)
	{
		win_output_close(o);
		return status;
	}
	*out = o;
	return DD_OK;
}

/* ---- The public outputs ------------------------------------------------------------------------------------------ */

dd_status pf_audio_output_open(dd_string id, double ring_seconds, const dd_allocator* alloc, pf_audio_output* out)
{
	out->native = 0;
	if (alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!(ring_seconds >= 0.0))
	{
		ring_seconds = 0.0; /* NaN or negative: the least */
	}

	/* An id no device has, or one too long to be one, plays on the default endpoint, as an unknown id always has. */
	wchar_t* device = NULL;
	uint8_t storage[1024];
	dd_arena scratch;
	dd_arena_init(&scratch, ld_slice_u8_make(storage, sizeof storage));
	if (id.len != 0)
	{
		device = win_widen(&scratch, id);
	}

	win_output_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.device = device;
	spec.ring_seconds = ring_seconds;
	spec.reconnect = false;
	spec.alloc = alloc;

	win_output* o = NULL;
	const dd_status status = win_output_open(&spec, &o);
	if (status != DD_OK)
	{
		return status;
	}
	out->native = (uintptr_t)o;
	return DD_OK;
}

void pf_audio_output_close(pf_audio_output* output)
{
	win_output* o = (win_output*)output->native;
	output->native = 0;
	win_output_close(o);
}

pf_audio_format pf_audio_output_format(const pf_audio_output* output)
{
	pf_audio_format format;
	memset(&format, 0, sizeof format);
	if (output->native == 0)
	{
		return format;
	}
	win_output* o = (win_output*)output->native;
	win_output_lock(o);
	format = o->info;
	win_output_unlock(o);
	return format;
}

double pf_audio_output_time(const pf_audio_output* output)
{
	if (output->native == 0)
	{
		return 0.0;
	}
	win_output* o = (win_output*)output->native;
	double seconds = 0.0;
	win_output_lock(o);
	if (o->clock != NULL)
	{
		UINT64 frequency = 0;
		UINT64 position = 0;
		if (SUCCEEDED(IAudioClock_GetFrequency(o->clock, &frequency)) &&
		    SUCCEEDED(IAudioClock_GetPosition(o->clock, &position, NULL)) && frequency != 0)
		{
			seconds = (double)position / (double)frequency;
		}
	}
	win_output_unlock(o);
	return seconds;
}

bool pf_audio_output_stopped(const pf_audio_output* output)
{
	if (output->native == 0)
	{
		return true;
	}
	win_output* o = (win_output*)output->native;
	win_output_lock(o);
	const bool stopped = !o->playing;
	win_output_unlock(o);
	return stopped;
}

bool pf_audio_output_lost(const pf_audio_output* output)
{
	if (output->native == 0)
	{
		return false;
	}
	win_output* o = (win_output*)output->native;
	win_output_lock(o);
	const bool lost = o->lost;
	win_output_unlock(o);
	return lost;
}

void pf_audio_output_reset(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	win_output_lock(o);
	if (o->client != NULL)
	{
		(void)IAudioClient_Stop(o->client);
		const HRESULT hr = IAudioClient_Reset(o->client);
		if (FAILED(hr))
		{
			fail_locked(o, hr);
		}
	}
	o->playing = false;
	o->ring_head = 0;
	o->ring_used = 0;
	sys_event_set(&o->room);
	win_output_unlock(o);
}

void pf_audio_output_start(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	win_output_lock(o);
	if (o->client != NULL)
	{
		const HRESULT hr = IAudioClient_Start(o->client);
		o->playing = SUCCEEDED(hr);
		if (FAILED(hr))
		{
			fail_locked(o, hr);
		}
	}
	win_output_unlock(o);
}

void pf_audio_output_stop(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	win_output_lock(o);
	if (o->client != NULL)
	{
		const HRESULT hr = IAudioClient_Stop(o->client);
		o->playing = false;
		if (FAILED(hr))
		{
			fail_locked(o, hr);
		}
	}
	win_output_unlock(o);
}

size_t pf_audio_output_write(pf_audio_output* output, dd_view_u8 samples)
{
	if (output->native == 0 || samples.p == NULL)
	{
		return 0;
	}
	win_output* o = (win_output*)output->native;
	size_t taken = 0;
	win_output_lock(o);
	if (!o->lost && o->frame_bytes != 0)
	{
		taken = samples.len < ring_free(o) ? samples.len : ring_free(o);
		taken -= taken % o->frame_bytes;
		ring_write(o, ld_view_u8_sub(samples, 0, taken));
	}
	win_output_unlock(o);
	return taken;
}

void pf_audio_output_silence(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	win_output_lock(o);
	if (!o->lost && o->frame_bytes != 0)
	{
		/* A short run of silence: one device buffer, or as much as the ring has room for. */
		size_t frames = o->buffer_frames;
		const size_t room_frames = ring_free(o) / o->frame_bytes;
		if (frames > room_frames)
		{
			frames = room_frames;
		}
		const size_t bytes = frames * o->frame_bytes;
		const size_t tail = (o->ring_head + o->ring_used) % o->ring_cap;
		const size_t first = bytes < o->ring_cap - tail ? bytes : o->ring_cap - tail;
		memset(o->ring + tail, 0, first);
		memset(o->ring, 0, bytes - first);
		o->ring_used += bytes;
	}
	win_output_unlock(o);
}

dd_status pf_audio_output_wait(pf_audio_output* output, uint32_t timeout_ms)
{
	if (output->native == 0)
	{
		return DD_UNSUPPORTED;
	}
	win_output* o = (win_output*)output->native;
	const uint64_t started = (uint64_t)GetTickCount64();
	for (;;)
	{
		win_output_lock(o);
		const bool room = o->frame_bytes != 0 && ring_free(o) >= o->frame_bytes;
		win_output_unlock(o);
		if (room)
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
		sys_event* events[2] = {&o->room, &o->wake};
		sys_event_list list;
		list.p = events;
		list.len = 2;
		size_t index = 0;
		if (sys_event_wait_any(list, left, &index) != DD_OK)
		{
			/* The timeout ended the wait: room may have come with it. */
			win_output_lock(o);
			const bool now = o->frame_bytes != 0 && ring_free(o) >= o->frame_bytes;
			win_output_unlock(o);
			return now ? DD_OK : DD_TIMEOUT;
		}
		if (index == 1)
		{
			return DD_OK; /* woken */
		}
		/* A room event may be stale: the ring is looked at again before the wait is answered. */
	}
}

void pf_audio_output_wake(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	sys_event_set(&((win_output*)output->native)->wake);
}

void pf_audio_output_set_volume(pf_audio_output* output, float gain)
{
	if (output->native == 0 || !isfinite(gain))
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	gain = gain < 0.0f ? 0.0f : (gain > 1.0f ? 1.0f : gain);
	win_output_lock(o);
	o->gain = gain;
	if (o->volume != NULL && o->gain_applied != gain)
	{
		const HRESULT hr = ISimpleAudioVolume_SetMasterVolume(o->volume, gain, NULL);
		if (SUCCEEDED(hr))
		{
			o->gain_applied = gain;
		}
		else
		{
			fail_locked(o, hr);
		}
	}
	win_output_unlock(o);
}

/* ---- Test seams -------------------------------------------------------------------------------------------------- */

void win_audio_lose_output(pf_audio_output* output)
{
	if (output == NULL || output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	win_output_lock(o);
	o->lost = true;
	win_output_unlock(o);
}
