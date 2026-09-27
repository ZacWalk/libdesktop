// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: an audio output on Windows - a WASAPI endpoint opened in shared mode in its own mix format, and the render
// thread of the service's own that drains a ring of bytes into it as the endpoint asks. The ring is the service's
// memory: an owner writes it (pf_audio_output_write, pf_audio_output_silence), or a source renders into it under the
// writers' lock (the default output's mixer). The render thread's endpoint calls, the writers and the ring's count each
// have a lock of their own, so a writer never waits on the system and the render thread never waits on a writer's copy.
// The endpoint's objects are made on the render thread, which joins the multithreaded apartment, so the owner's calls
// from its own apartment reach them directly. An output on the default device follows it: the system's word that the
// default changed marks it lost. It is fenced: it calls the system, and an open that the system keeps waiting leaves its
// thread a job of the process heap's.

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
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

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

/* The notification client's interface and IUnknown's, defined here for the same reason. */
static const IID iid_notification_client = {0x7991EEC9,
                                            0x7E89,
                                            0x4D85,
                                            {0x83, 0x90, 0x6C, 0x70, 0x3C, 0xEC, 0x60, 0xC0}};
static const IID iid_unknown = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

enum
{
	WIN_OUTPUT_ID_MAX = 256,       /* a device id's UTF-16 units, the terminator included */
	WIN_OUTPUT_CONNECT_MS = 20000, /* how long an open waits for its endpoint to answer */
	WIN_OUTPUT_TICK_MS = 50,       /* the longest the render thread waits for its endpoint */
	WIN_OUTPUT_QUIET_MS = 1000,    /* how long the default output plays on with nothing to play */
	WIN_OUTPUT_RECONNECT_MS = 250, /* how long the default output waits before it opens its device again */
	WIN_OUTPUT_SOURCE_CHUNKS = 2   /* what a source's ring holds, in its chunks, at least */
};

/* An open's answer, as it passes from the opener to the render thread: atomic, since either may get there first. */
enum
{
	OPEN_CONNECTING = 0, /* the render thread opens the endpoint */
	OPEN_ANSWERED,       /* the render thread has the output: the opener frees the job once the output is ready */
	OPEN_ABANDONED       /* the opener stopped waiting and has gone: the render thread frees the job and leaves */
};

/* Three locks, taken in this order and never the other way: write_lock, endpoint_lock, lock. The render thread writes
   the endpoint's fields and the ring's storage with all three held, so any one of them reads those. */
struct win_output
{
	/* The endpoint, as the render thread made it; null while none is open. */
	IAudioClient* client;
	IAudioRenderClient* render;
	ISimpleAudioVolume* volume;
	IAudioClock* clock;
	WAVEFORMATEX* format;
	uint32_t buffer_frames;
	pf_audio_format info;
	pf_mix_format mix;
	uint32_t frame_bytes;
	wchar_t endpoint_id[WIN_OUTPUT_ID_MAX]; /* the endpoint's own id */
	bool on_default;                        /* the endpoint is the default one, so the output follows the default */

	/* Under endpoint_lock. */
	float gain;         /* what the owner asked for */
	float gain_applied; /* what the endpoint has, -1 before any */
	bool playing;
	uint64_t quiet_ms; /* when the endpoint had played all its source gave it; 0 while it has more */
	double last_time;  /* what the clock said last, which stands once the device is gone */

	/* Under lock. */
	bool lost;
	wchar_t default_id[WIN_OUTPUT_ID_MAX]; /* the default the system named last */

	/* What the output's memory comes from: the owner's allocator, which its render thread takes the ring from too. */
	dd_allocator alloc;
	/* The ring the render thread drains: frame-aligned bytes in storage of its own. The head and the count are under
	   lock; the bytes past the tail are the writer's, under write_lock, and the bytes from the head the render
	   thread's, under endpoint_lock, so neither copy holds lock. */
	uint8_t* ring;
	size_t ring_cap;
	size_t ring_head;
	size_t ring_used;

	sys_mutex write_lock;    /* the writers: the ring's tail, and a source's own state */
	sys_mutex endpoint_lock; /* the endpoint's calls */
	sys_mutex lock;          /* the ring's head and count, and the loss: a few loads and stores at a time */
	sys_event device;        /* automatic: the endpoint asks for data, the default changed, or a kick */
	sys_event room;          /* automatic: the ring has room again */
	sys_event wake;          /* automatic: pf_audio_output_wake */
	sys_event quit;          /* manual: the output is closing */
	sys_event ready;         /* automatic: the render thread has answered the open */
	HANDLE thread;
	dd_status open_status; /* written by the render thread before ready */

	/* The system's word that the default device changed, from a thread of its own. */
	IMMNotificationClient notify;
	uint32_t default_changed; /* atomic */

	wchar_t device_id[WIN_OUTPUT_ID_MAX]; /* empty: the default endpoint */
	double ring_seconds;
	bool reconnect;
	win_source_fn source;
	void* source_ctx;
};

/* An open, handed to the render thread. Its memory is the process heap's, since the opener may stop waiting and return
   while the thread is still inside the system's calls: whichever of the two gets the job last gives it back. */
typedef struct open_job
{
	uint32_t state; /* OPEN_CONNECTING, OPEN_ANSWERED or OPEN_ABANDONED */
	win_output* output;
	wchar_t device_id[WIN_OUTPUT_ID_MAX];
} open_job;

static void* job_alloc(void* ctx, size_t size)
{
	(void)ctx;
	return HeapAlloc(GetProcessHeap(), 0, size != 0 ? size : 1);
}

static void job_release(void* ctx, void* p, size_t size)
{
	(void)ctx;
	(void)size;
	if (p != NULL)
	{
		HeapFree(GetProcessHeap(), 0, p);
	}
}

static const dd_allocator job_heap = {job_alloc, job_release, NULL};

/* The test seams' connect: a delay before the endpoint opens, and an open's wait; 0 each: none, and the real one. */
static uint32_t s_connect_delay_ms;
static uint32_t s_connect_timeout_ms;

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

static void mark_lost(win_output* o)
{
	sys_mutex_lock_exclusive(&o->lock);
	o->lost = true;
	sys_mutex_unlock_exclusive(&o->lock);
	sys_event_set(&o->room);
	sys_event_set(&o->device);
}

/* Records a failed audio call without logging; never with lock held. An endpoint that went marks the output lost and
   wakes its waiters; any other error is returned for the caller to log once it holds no lock. */
static HRESULT fail(win_output* o, HRESULT hr)
{
	if (is_lost(hr))
	{
		mark_lost(o);
		return S_OK;
	}
	return hr;
}

static bool output_lost(win_output* o)
{
	sys_mutex_lock_exclusive(&o->lock);
	const bool lost = o->lost;
	sys_mutex_unlock_exclusive(&o->lock);
	return lost;
}

static void log_hr(HRESULT hr)
{
	if (FAILED(hr))
	{
		char text[96];
		(void)snprintf(text, sizeof text, "an audio call failed with %08" PRIx32, (uint32_t)hr);
		note(text);
	}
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

/* An id into storage of WIN_OUTPUT_ID_MAX units: cut short where it is longer, empty where there is none. */
static void copy_id(wchar_t* dst, const wchar_t* src)
{
	size_t n = 0;
	while (src != NULL && n + 1 < WIN_OUTPUT_ID_MAX && src[n] != 0)
	{
		dst[n] = src[n];
		++n;
	}
	dst[n] = 0;
}

/* ---- The ring ---------------------------------------------------------------------------------------------------- */

/* The room past the tail, and where the tail is. A writer's, under write_lock: what it copies there is its own until it
   commits it. */
static size_t ring_reserve(win_output* o, size_t* tail)
{
	sys_mutex_lock_exclusive(&o->lock);
	const size_t room = o->ring_cap - o->ring_used;
	*tail = o->ring_cap != 0 ? (o->ring_head + o->ring_used) % o->ring_cap : 0;
	sys_mutex_unlock_exclusive(&o->lock);
	return room;
}

static void ring_commit(win_output* o, size_t n)
{
	sys_mutex_lock_exclusive(&o->lock);
	o->ring_used += n;
	sys_mutex_unlock_exclusive(&o->lock);
}

/* Bytes, or zeros where src is null, from the tail on, with the wrap. */
static void ring_put(win_output* o, size_t tail, const uint8_t* src, size_t n)
{
	const size_t first = n < o->ring_cap - tail ? n : o->ring_cap - tail;
	if (src != NULL)
	{
		memcpy(o->ring + tail, src, first);
		memcpy(o->ring, src + first, n - first);
	}
	else
	{
		memset(o->ring + tail, 0, first);
		memset(o->ring, 0, n - first);
	}
}

/* The ring's bytes from head, in order, with the wrap, as many as dst holds. */
static void ring_get(const win_output* o, size_t head, const dd_slice_u8 dst)
{
	const size_t n = dst.len;
	const size_t first = n < o->ring_cap - head ? n : o->ring_cap - head;
	memcpy(dst.p, o->ring + head, first);
	memcpy(dst.p + first, o->ring, n - first);
}

/* Whether a writer may write: the output is lost, or the ring has room for a frame. */
static bool ring_ready(win_output* o)
{
	sys_mutex_lock_exclusive(&o->lock);
	const bool ready = o->lost || (o->frame_bytes != 0 && o->ring_cap - o->ring_used >= o->frame_bytes);
	sys_mutex_unlock_exclusive(&o->lock);
	return ready;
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
	wchar_t id[WIN_OUTPUT_ID_MAX];
	bool on_default;
	bool on_console; /* the console default, which the system says when it changes, not the multimedia one */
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

/* The services an initialised endpoint renders through: false where one is missing. */
static bool endpoint_services(endpoint* ep)
{
	return SUCCEEDED(IAudioClient_GetBufferSize(ep->client, &ep->buffer_frames)) &&
	       SUCCEEDED(IAudioClient_GetService(ep->client, &IID_IAudioRenderClient, (void**)&ep->render)) &&
	       SUCCEEDED(IAudioClient_GetService(ep->client, &IID_ISimpleAudioVolume, (void**)&ep->volume)) &&
	       SUCCEEDED(IAudioClient_GetService(ep->client, &IID_IAudioClock, (void**)&ep->clock));
}

/* Activates an endpoint and initialises it in shared mode, event-driven, in its mix format. The event that wakes the
   render thread is the output's, given to the endpoint when the output takes it (install). */
static dd_status endpoint_make(IMMDevice* device, endpoint* ep, pf_mix_format* mix, pf_audio_format* info)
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
	     !endpoint_services(ep)))
	{
		status = DD_UNSUPPORTED;
	}
	if (status != DD_OK)
	{
		endpoint_release(ep);
		return status;
	}
	LPWSTR id = NULL;
	if (SUCCEEDED(IMMDevice_GetId(device, &id)))
	{
		copy_id(ep->id, id);
		CoTaskMemFree(id);
	}
	return DD_OK;
}

/* The endpoint named by device_id, else the default console endpoint, else the default multimedia one. */
static dd_status endpoint_open(const wchar_t* device_id, endpoint* ep, pf_mix_format* mix, pf_audio_format* info)
{
	IMMDeviceEnumerator* enumerator = NULL;
	if (FAILED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator,
	                            (void**)&enumerator)))
	{
		return DD_UNSUPPORTED;
	}

	dd_status status = DD_UNSUPPORTED;
	IMMDevice* device = NULL;
	if (device_id[0] != 0 && SUCCEEDED(IMMDeviceEnumerator_GetDevice(enumerator, device_id, &device)))
	{
		status = endpoint_make(device, ep, mix, info);
		IMMDevice_Release(device);
		device = NULL;
	}
	const bool named = status == DD_OK;
	if (status != DD_OK &&
	    SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device)))
	{
		status = endpoint_make(device, ep, mix, info);
		IMMDevice_Release(device);
		device = NULL;
		ep->on_console = status == DD_OK;
	}
	if (status != DD_OK &&
	    SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eMultimedia, &device)))
	{
		status = endpoint_make(device, ep, mix, info);
		IMMDevice_Release(device);
	}
	IMMDeviceEnumerator_Release(enumerator);
	if (status == DD_OK)
	{
		ep->on_default = !named;
	}
	return status;
}

/* Puts an opened endpoint in place and sizes the ring for it; the endpoint is the output's after, or released. On the
   render thread, which takes all three locks to change what the others read. */
static dd_status install(win_output* o, endpoint* ep, pf_mix_format mix, pf_audio_format info)
{
	if (o->source != NULL && mix.channels > WIN_SOURCE_MAX_CHANNELS)
	{
		endpoint_release(ep);
		return DD_UNSUPPORTED;
	}
	if (FAILED(IAudioClient_SetEventHandle(ep->client, (HANDLE)o->device.native)))
	{
		endpoint_release(ep);
		return DD_UNSUPPORTED;
	}

	/* The ring holds what the device's buffer holds, and what the owner asked for, and two chunks of a source. */
	const uint32_t frame_bytes = pf_mix_frame_bytes(mix);
	size_t want = (size_t)ep->buffer_frames * frame_bytes;
	if (o->ring_seconds > 0.0)
	{
		if (o->ring_seconds > PF_AUDIO_RING_MAX_SECONDS)
		{
			endpoint_release(ep);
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
			endpoint_release(ep);
			return DD_NO_MEMORY;
		}
	}

	sys_mutex_lock_exclusive(&o->write_lock);
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	sys_mutex_lock_exclusive(&o->lock);
	if (ring != NULL)
	{
		dd_free(&o->alloc, o->ring, o->ring_cap);
		o->ring = ring;
		o->ring_cap = want;
	}
	o->ring_head = 0;
	o->ring_used = 0;
	o->client = ep->client;
	o->render = ep->render;
	o->volume = ep->volume;
	o->clock = ep->clock;
	o->format = ep->format;
	o->buffer_frames = ep->buffer_frames;
	o->info = info;
	o->mix = mix;
	o->frame_bytes = frame_bytes;
	copy_id(o->endpoint_id, ep->id);
	o->on_default = ep->on_default;
	o->playing = false;
	o->quiet_ms = 0;
	o->last_time = 0.0;
	o->lost = false;
	sys_mutex_unlock_exclusive(&o->lock);
	if (o->volume != NULL && o->gain_applied != o->gain)
	{
		if (SUCCEEDED(ISimpleAudioVolume_SetMasterVolume(o->volume, o->gain, NULL)))
		{
			o->gain_applied = o->gain;
		}
	}
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	sys_mutex_unlock_exclusive(&o->write_lock);
	memset(ep, 0, sizeof *ep);
	return DD_OK;
}

static dd_status connect(win_output* o)
{
	endpoint ep;
	pf_mix_format mix;
	pf_audio_format info;
	const dd_status status = endpoint_open(o->device_id, &ep, &mix, &info);
	return status == DD_OK ? install(o, &ep, mix, info) : status;
}

/* Gives the endpoint back: stopped, released, with its format returned to the system. */
static void disconnect(win_output* o)
{
	sys_mutex_lock_exclusive(&o->write_lock);
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	sys_mutex_lock_exclusive(&o->lock);
	if (o->client != NULL)
	{
		(void)IAudioClient_Stop(o->client);
	}
	endpoint ep;
	memset(&ep, 0, sizeof ep);
	ep.client = o->client;
	ep.render = o->render;
	ep.volume = o->volume;
	ep.clock = o->clock;
	ep.format = o->format;
	o->client = NULL;
	o->render = NULL;
	o->volume = NULL;
	o->clock = NULL;
	o->format = NULL;
	o->buffer_frames = 0;
	o->frame_bytes = 0;
	o->endpoint_id[0] = 0;
	o->playing = false;
	o->gain_applied = -1.0f;
	sys_mutex_unlock_exclusive(&o->lock);
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	sys_mutex_unlock_exclusive(&o->write_lock);
	endpoint_release(&ep);
}

/* ---- The default device ------------------------------------------------------------------------------------------ */

static win_output* notify_output(IMMNotificationClient* self)
{
	return (win_output*)(void*)((char*)self - offsetof(win_output, notify));
}

/* The system's word, on a thread of its own, that the default console device is now id: kept, and the render thread
   woken to compare it with its own. It neither blocks nor calls the system back. */
static void default_named(win_output* o, const wchar_t* id)
{
	sys_mutex_lock_exclusive(&o->lock);
	copy_id(o->default_id, id);
	sys_mutex_unlock_exclusive(&o->lock);
	sys_atomic_store_u32(&o->default_changed, 1);
	sys_event_set(&o->device);
}

static HRESULT STDMETHODCALLTYPE notify_query(IMMNotificationClient* self, REFIID riid, void** out)
{
	if (out == NULL)
	{
		return E_POINTER;
	}
	if (memcmp(riid, &iid_unknown, sizeof(IID)) == 0 || memcmp(riid, &iid_notification_client, sizeof(IID)) == 0)
	{
		*out = self;
		return S_OK;
	}
	*out = NULL;
	return E_NOINTERFACE;
}

/* The client lives in its output, which outlives its registration, so it counts nothing. */
static ULONG STDMETHODCALLTYPE notify_add_ref(IMMNotificationClient* self)
{
	(void)self;
	return 1;
}

static ULONG STDMETHODCALLTYPE notify_release(IMMNotificationClient* self)
{
	(void)self;
	return 1;
}

static HRESULT STDMETHODCALLTYPE notify_state(IMMNotificationClient* self, LPCWSTR id, DWORD state)
{
	(void)self;
	(void)id;
	(void)state;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_device(IMMNotificationClient* self, LPCWSTR id)
{
	(void)self;
	(void)id;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_default(IMMNotificationClient* self, EDataFlow flow, ERole role, LPCWSTR id)
{
	if (flow == eRender && role == eConsole)
	{
		default_named(notify_output(self), id);
	}
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_property(IMMNotificationClient* self, LPCWSTR id, const PROPERTYKEY key)
{
	(void)self;
	(void)id;
	(void)key;
	return S_OK;
}

static IMMNotificationClientVtbl notify_vtbl = {notify_query,  notify_add_ref, notify_release, notify_state,
                                                notify_device, notify_device,  notify_default, notify_property};

/* Asks the system to say when the default device changes; the enumerator it is registered with, or null. A change that
   came while an endpoint on the console default was being opened was said to nobody, so the default is asked for then.
   On the render thread. */
static IMMDeviceEnumerator* listen_default(win_output* o, const bool on_console)
{
	IMMDeviceEnumerator* enumerator = NULL;
	if (FAILED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator,
	                            (void**)&enumerator)))
	{
		return NULL;
	}
	if (FAILED(IMMDeviceEnumerator_RegisterEndpointNotificationCallback(enumerator, &o->notify)))
	{
		IMMDeviceEnumerator_Release(enumerator);
		return NULL;
	}
	IMMDevice* device = NULL;
	if (on_console && SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device)))
	{
		LPWSTR id = NULL;
		if (SUCCEEDED(IMMDevice_GetId(device, &id)))
		{
			if (wcscmp(id, o->endpoint_id) != 0)
			{
				default_named(o, id);
			}
			CoTaskMemFree(id);
		}
		IMMDevice_Release(device);
	}
	return enumerator;
}

/* The system answers once no call of the client's is running, so the output may go after it. */
static void unlisten_default(win_output* o, IMMDeviceEnumerator* enumerator)
{
	if (enumerator != NULL)
	{
		(void)IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(enumerator, &o->notify);
		IMMDeviceEnumerator_Release(enumerator);
	}
}

/* An output on the default device that the system no longer names is lost: the default output opens the new one, and
   an owner's reopens on its own. */
static void follow_default(win_output* o)
{
	if (sys_atomic_exchange_u32(&o->default_changed, 0) == 0)
	{
		return;
	}
	sys_mutex_lock_exclusive(&o->lock);
	const bool moved = o->on_default && !o->lost && o->client != NULL && wcscmp(o->default_id, o->endpoint_id) != 0;
	if (moved)
	{
		o->lost = true;
	}
	sys_mutex_unlock_exclusive(&o->lock);
	if (moved)
	{
		sys_event_set(&o->room);
	}
}

/* ---- The render thread ------------------------------------------------------------------------------------------- */

/* The source fills the ring while it has room for a chunk, a chunk at a time under write_lock, where its own state is
   kept. Only the render thread drains the ring, so its room only grows between the look and the render. */
static void fill(win_output* o)
{
	for (;;)
	{
		sys_mutex_lock_exclusive(&o->write_lock);
		const size_t chunk = (size_t)PF_MIX_CHUNK_FRAMES * o->frame_bytes;
		size_t tail = 0;
		const size_t before = ring_reserve(o, &tail);
		bool wrote = false;
		if (o->frame_bytes != 0 && before >= chunk)
		{
			o->source(o->source_ctx, o, PF_MIX_CHUNK_FRAMES);
			wrote = ring_reserve(o, &tail) < before;
		}
		sys_mutex_unlock_exclusive(&o->write_lock);
		if (!wrote)
		{
			return; /* no room, or a source that wrote nothing, which is not asked again until the next pass */
		}
	}
}

/* Copies what the ring holds into the endpoint's buffer, as far as the endpoint has room. Under endpoint_lock, with the
   ring's lock taken only to read and move its head. */
static HRESULT drain(win_output* o)
{
	HRESULT hr = S_OK;
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	UINT32 padding = 0;
	if (o->client != NULL && o->frame_bytes != 0 && SUCCEEDED(hr = IAudioClient_GetCurrentPadding(o->client, &padding)))
	{
		sys_mutex_lock_exclusive(&o->lock);
		const size_t head = o->ring_head;
		const size_t used = o->ring_used;
		sys_mutex_unlock_exclusive(&o->lock);
		const uint32_t room = o->buffer_frames > padding ? o->buffer_frames - padding : 0;
		const uint32_t queued = (uint32_t)(used / o->frame_bytes);
		const uint32_t frames = room < queued ? room : queued;
		BYTE* data = NULL;
		if (frames != 0 && SUCCEEDED(hr = IAudioRenderClient_GetBuffer(o->render, frames, &data)))
		{
			if (data == NULL)
			{
				hr = E_FAIL;
			}
			else
			{
				const size_t bytes = (size_t)frames * o->frame_bytes;
				ring_get(o, head, dd_slice_u8_make(data, bytes));
				hr = IAudioRenderClient_ReleaseBuffer(o->render, frames, 0);
				sys_mutex_lock_exclusive(&o->lock);
				o->ring_head = (o->ring_head + bytes) % o->ring_cap;
				o->ring_used -= bytes;
				sys_mutex_unlock_exclusive(&o->lock);
				sys_event_set(&o->room);
			}
		}
	}
	const HRESULT result = SUCCEEDED(hr) ? S_OK : fail(o, hr);
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	return result;
}

/* The default output's endpoint runs while there is something to play, and for WIN_OUTPUT_QUIET_MS after, so that a
   stream whose producer falls behind does not stop and start it. *asleep: it is stopped with nothing to play. */
static HRESULT play_source(win_output* o, bool* asleep)
{
	HRESULT hr = S_OK;
	*asleep = false;
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	if (o->client != NULL && !output_lost(o))
	{
		sys_mutex_lock_exclusive(&o->lock);
		bool quiet = o->ring_used == 0;
		sys_mutex_unlock_exclusive(&o->lock);
		UINT32 padding = 0;
		if (quiet)
		{
			hr = IAudioClient_GetCurrentPadding(o->client, &padding);
			quiet = SUCCEEDED(hr) && padding == 0;
		}
		if (!quiet)
		{
			o->quiet_ms = 0;
			if (SUCCEEDED(hr) && !o->playing)
			{
				hr = IAudioClient_Start(o->client);
				o->playing = SUCCEEDED(hr);
			}
		}
		else if (o->playing)
		{
			const uint64_t now = (uint64_t)GetTickCount64();
			if (o->quiet_ms == 0)
			{
				o->quiet_ms = now;
			}
			else if (now - o->quiet_ms >= WIN_OUTPUT_QUIET_MS)
			{
				hr = IAudioClient_Stop(o->client);
				o->playing = false;
			}
		}
		*asleep = quiet && !o->playing;
	}
	const HRESULT result = SUCCEEDED(hr) ? S_OK : fail(o, hr);
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	return result;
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

		follow_default(o);
		HRESULT log_fail = S_OK;
		bool asleep = false;
		if (!output_lost(o))
		{
			if (o->source != NULL)
			{
				fill(o);
			}
			log_fail = drain(o);
			if (o->source != NULL)
			{
				const HRESULT start_fail = play_source(o, &asleep);
				if (SUCCEEDED(log_fail))
				{
					log_fail = start_fail;
				}
			}
		}
		log_hr(log_fail);

		if (!output_lost(o))
		{
			size_t index = 0;
			(void)sys_event_wait_any(list, asleep ? SYS_WAIT_INFINITE : WIN_OUTPUT_TICK_MS, &index);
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

/* The render thread. It opens the endpoint before it touches the output, which the opener may have given up on by the
   time the system answers: then it gives the endpoint back, and the job, and leaves. */
static DWORD WINAPI output_main(void* ctx)
{
	open_job* job = (open_job*)ctx;
	const bool joined = com_join();
	HANDLE task = join_pro_audio();

	const uint32_t delay = sys_atomic_load_u32(&s_connect_delay_ms);
	if (delay != 0)
	{
		Sleep(delay);
	}
	endpoint ep;
	pf_mix_format mix;
	pf_audio_format info;
	memset(&ep, 0, sizeof ep);
	dd_status status = endpoint_open(job->device_id, &ep, &mix, &info);

	win_output* o = job->output;
	uint32_t connecting = OPEN_CONNECTING;
	if (!sys_atomic_compare_exchange_u32(&job->state, &connecting, OPEN_ANSWERED))
	{
		endpoint_release(&ep);
		dd_free(&job_heap, job, sizeof *job);
		leave_pro_audio(task);
		if (joined)
		{
			CoUninitialize();
		}
		return 0;
	}

	const bool on_console = ep.on_console;
	if (status == DD_OK)
	{
		status = install(o, &ep, mix, info);
	}
	IMMDeviceEnumerator* enumerator = status == DD_OK ? listen_default(o, on_console) : NULL;
	sys_mutex_lock_exclusive(&o->lock);
	o->open_status = status;
	sys_mutex_unlock_exclusive(&o->lock);
	sys_event_set(&o->ready);

	if (status == DD_OK)
	{
		run(o);
	}
	unlisten_default(o, enumerator);
	disconnect(o);
	leave_pro_audio(task);
	if (joined)
	{
		CoUninitialize();
	}
	return 0;
}

/* ---- The output's life ------------------------------------------------------------------------------------------- */

void win_output_lock(win_output* output)
{
	sys_mutex_lock_exclusive(&output->write_lock);
}

void win_output_unlock(win_output* output)
{
	sys_mutex_unlock_exclusive(&output->write_lock);
}

pf_mix_format win_output_mix(const win_output* output)
{
	return output->mix;
}

void win_output_put_locked(win_output* output, dd_view_u8 bytes)
{
	size_t tail = 0;
	LD_CHECK(bytes.len <= ring_reserve(output, &tail));
	if (bytes.len != 0)
	{
		ring_put(output, tail, bytes.p, bytes.len);
		ring_commit(output, bytes.len);
	}
}

void win_output_kick(win_output* output)
{
	sys_event_set(&output->device);
}

static void output_free(win_output* o)
{
	sys_event_destroy(&o->ready);
	sys_event_destroy(&o->quit);
	sys_event_destroy(&o->wake);
	sys_event_destroy(&o->room);
	sys_event_destroy(&o->device);
	const dd_allocator alloc = o->alloc;
	dd_free(&alloc, o->ring, o->ring_cap);
	dd_free(&alloc, o, sizeof *o);
}

void win_output_close(win_output* o)
{
	if (o == NULL)
	{
		return;
	}
	sys_event_set(&o->quit);
	if (o->thread != NULL)
	{
		(void)WaitForSingleObject(o->thread, INFINITE);
		CloseHandle(o->thread);
		o->thread = NULL;
	}
	output_free(o);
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
	o->notify.lpVtbl = &notify_vtbl;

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
		output_free(o);
		return es == DD_NO_MEMORY ? DD_NO_MEMORY : DD_IO;
	}

	open_job* job = (open_job*)dd_alloc(&job_heap, sizeof *job);
	if (job == NULL)
	{
		output_free(o);
		return DD_NO_MEMORY;
	}
	memset(job, 0, sizeof *job);
	job->state = OPEN_CONNECTING;
	job->output = o;
	copy_id(job->device_id, o->device_id);

	o->thread = CreateThread(NULL, 0, output_main, job, 0, NULL);
	if (o->thread == NULL)
	{
		win_log_failure("win_output_open", "CreateThread", GetLastError());
		dd_free(&job_heap, job, sizeof *job);
		output_free(o);
		return DD_IO;
	}
	const uint32_t timeout = sys_atomic_load_u32(&s_connect_timeout_ms);
	if (sys_event_wait(&o->ready, timeout != 0 ? timeout : WIN_OUTPUT_CONNECT_MS) != DD_OK)
	{
		uint32_t connecting = OPEN_CONNECTING;
		if (sys_atomic_compare_exchange_u32(&job->state, &connecting, OPEN_ABANDONED))
		{
			/* The system has not answered: the thread is left to finish its call, and gives back what it opens. */
			note("an audio endpoint did not answer in time, and its thread was left to finish on its own");
			CloseHandle(o->thread);
			o->thread = NULL;
			output_free(o);
			return DD_TIMEOUT;
		}
		/* It answered as the wait ended: what is left of the open is quick. */
		(void)sys_event_wait(&o->ready, SYS_WAIT_INFINITE);
	}
	dd_free(&job_heap, job, sizeof *job);
	sys_mutex_lock_exclusive(&o->lock);
	const dd_status status = o->open_status;
	sys_mutex_unlock_exclusive(&o->lock);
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
	sys_mutex_lock_exclusive(&o->lock);
	format = o->info;
	sys_mutex_unlock_exclusive(&o->lock);
	return format;
}

double pf_audio_output_time(const pf_audio_output* output)
{
	if (output->native == 0)
	{
		return 0.0;
	}
	win_output* o = (win_output*)output->native;
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	if (o->clock != NULL)
	{
		UINT64 frequency = 0;
		UINT64 position = 0;
		if (SUCCEEDED(IAudioClock_GetFrequency(o->clock, &frequency)) &&
		    SUCCEEDED(IAudioClock_GetPosition(o->clock, &position, NULL)) && frequency != 0)
		{
			o->last_time = (double)position / (double)frequency;
		}
	}
	const double seconds = o->last_time;
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	return seconds;
}

bool pf_audio_output_stopped(const pf_audio_output* output)
{
	if (output->native == 0)
	{
		return true;
	}
	win_output* o = (win_output*)output->native;
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	const bool stopped = !o->playing;
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	return stopped;
}

bool pf_audio_output_lost(const pf_audio_output* output)
{
	if (output->native == 0)
	{
		return false;
	}
	return output_lost((win_output*)output->native);
}

void pf_audio_output_reset(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	HRESULT log_fail = S_OK;
	sys_mutex_lock_exclusive(&o->write_lock);
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	if (o->client != NULL)
	{
		(void)IAudioClient_Stop(o->client);
		const HRESULT hr = IAudioClient_Reset(o->client);
		if (FAILED(hr))
		{
			log_fail = fail(o, hr);
		}
	}
	o->playing = false;
	o->last_time = 0.0;
	sys_mutex_lock_exclusive(&o->lock);
	o->ring_head = 0;
	o->ring_used = 0;
	sys_mutex_unlock_exclusive(&o->lock);
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	sys_mutex_unlock_exclusive(&o->write_lock);
	sys_event_set(&o->room);
	log_hr(log_fail);
}

void pf_audio_output_start(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	HRESULT log_fail = S_OK;
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	if (o->client != NULL)
	{
		const HRESULT hr = IAudioClient_Start(o->client);
		o->playing = SUCCEEDED(hr);
		if (FAILED(hr))
		{
			log_fail = fail(o, hr);
		}
	}
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	log_hr(log_fail);
}

void pf_audio_output_stop(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	HRESULT log_fail = S_OK;
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	if (o->client != NULL)
	{
		const HRESULT hr = IAudioClient_Stop(o->client);
		o->playing = false;
		if (FAILED(hr))
		{
			log_fail = fail(o, hr);
		}
	}
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	log_hr(log_fail);
}

size_t pf_audio_output_write(pf_audio_output* output, dd_view_u8 samples)
{
	if (output->native == 0 || samples.p == NULL)
	{
		return 0;
	}
	win_output* o = (win_output*)output->native;
	size_t taken = 0;
	sys_mutex_lock_exclusive(&o->write_lock);
	if (o->frame_bytes != 0 && !output_lost(o))
	{
		size_t tail = 0;
		const size_t room = ring_reserve(o, &tail);
		taken = samples.len < room ? samples.len : room;
		taken -= taken % o->frame_bytes;
		if (taken != 0)
		{
			ring_put(o, tail, samples.p, taken);
			ring_commit(o, taken);
		}
	}
	sys_mutex_unlock_exclusive(&o->write_lock);
	return taken;
}

void pf_audio_output_silence(pf_audio_output* output)
{
	if (output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	sys_mutex_lock_exclusive(&o->write_lock);
	if (o->frame_bytes != 0 && !output_lost(o))
	{
		/* A short run of silence: one device buffer, or as much as the ring has room for. */
		size_t tail = 0;
		const size_t room_frames = ring_reserve(o, &tail) / o->frame_bytes;
		const size_t frames = o->buffer_frames < room_frames ? o->buffer_frames : room_frames;
		const size_t bytes = frames * o->frame_bytes;
		if (bytes != 0)
		{
			ring_put(o, tail, NULL, bytes);
			ring_commit(o, bytes);
		}
	}
	sys_mutex_unlock_exclusive(&o->write_lock);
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
		if (ring_ready(o))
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
			/* The timeout ended the wait: room or loss may have come with it. */
			return ring_ready(o) ? DD_OK : DD_TIMEOUT;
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
	HRESULT log_fail = S_OK;
	sys_mutex_lock_exclusive(&o->endpoint_lock);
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
			log_fail = fail(o, hr);
		}
	}
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	log_hr(log_fail);
}

/* ---- Test seams -------------------------------------------------------------------------------------------------- */

void win_audio_lose_output(pf_audio_output* output)
{
	if (output == NULL || output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	sys_mutex_lock_exclusive(&o->write_lock);
	sys_mutex_lock_exclusive(&o->endpoint_lock);
	sys_mutex_lock_exclusive(&o->lock);
	IAudioClock* clock = o->clock;
	o->clock = NULL;
	sys_mutex_unlock_exclusive(&o->lock);
	sys_mutex_unlock_exclusive(&o->endpoint_lock);
	sys_mutex_unlock_exclusive(&o->write_lock);
	if (clock != NULL)
	{
		IAudioClock_Release(clock);
	}
	mark_lost(o);
}

void win_audio_default_changed(pf_audio_output* output, const wchar_t* id)
{
	if (output == NULL || output->native == 0)
	{
		return;
	}
	win_output* o = (win_output*)output->native;
	(void)notify_default(&o->notify, eRender, eConsole, id);
}

void win_audio_test_connect(uint32_t delay_ms, uint32_t timeout_ms)
{
	sys_atomic_store_u32(&s_connect_delay_ms, delay_ms);
	sys_atomic_store_u32(&s_connect_timeout_ms, timeout_ms);
}
