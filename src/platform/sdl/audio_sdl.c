// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: audio over SDL. An output is an SDL stream on a playback device, in the device's own format, with a clock of
// its own: SDL takes the stream's frames a device buffer at a time, so the clock is the frames taken less the buffer
// the device holds, carried between takes by the wall clock. The sounds and streams are voices of one mixer -
// pf_audio_mix, the same one the Windows endpoint plays - on the default device, rendered by a thread of its own while
// a sound or a stream is held, from the first sound or stream made on. A device that is lost is reopened every quarter
// second. The audio subsystem is started on first use and quit when the run ends, after its outputs and voices are
// closed. It is fenced: it calls the system.

#include "services_sdl.h"

#include "../pf_audio_mix.h"

#include <limits.h>
#include <math.h>
#include <string.h>

enum
{
	AUDIO_MIN_RING_BUFFERS = 2, /* the device's periods an output's ring holds at least */
	AUDIO_POLL_MS = 10,         /* how often a wait looks again at what was played */
	AUDIO_ENGINE_WAIT_MS = 50,  /* the longest the mixer's thread waits for room */
	AUDIO_RECOVER_MS = 250,     /* how long the mixer waits before it opens a lost device again */
	AUDIO_MAX_FRAME_BYTES = 64, /* the most bytes a frame of the mix may take */
	AUDIO_DEFAULT_BLOCKS = 4,   /* the blocks a stream queues where its opener names none */
	AUDIO_SILENCE_BYTES = 65536 /* the silence written at a time to fill a ring */
};

typedef struct audio_output
{
	struct audio_output* next;
	dd_allocator alloc; /* what the output came from, which it goes back to */
	sys_mutex lock;     /* the output's state and its SDL stream */
	sys_event signal;   /* auto-reset: the device took from the stream, lost it, or a wake */
	uint32_t wake;      /* atomic: a wait is to end */
#if UINTPTR_MAX >= UINT64_MAX
	uintptr_t pulled_ns; /* atomic: the last take the device made */
#else
	sys_mutex pull_lock;
	uint64_t pulled_ns; /* under pull_lock: the last take the device made */
#endif
	SDL_AudioStream* stream;
	SDL_AudioDeviceID logical;
	pf_audio_format format;
	uint32_t frame_bytes;
	uint64_t capacity;
	uint32_t latency;
	uint64_t submitted;
	float gain;
	uint64_t resumed_ns;
	double last_time;
	bool stopped;
	bool lost;
	char id[128];
} audio_output;

typedef struct audio_engine audio_engine;

/* A sound or a stream: a voice of the default engine's mixer, held by the application until it is destroyed. */
typedef struct audio_voice
{
	struct audio_voice* next;
	dd_allocator alloc;   /* the application's, which the voice and its mixer's record came from */
	audio_engine* engine; /* this voice holds one reference to it */
	pf_mix_sound* sound;
	pf_mix_stream* stream;
	sys_event room; /* auto-reset: the mixer freed a block of the stream */
	uint32_t wake;  /* atomic: a wait on the stream is to end */
} audio_voice;

struct audio_engine
{
	sys_mutex mixer_lock; /* the voices: the application's calls on them, and the render */
	pf_mixer* mixer;
	pf_mix_format format;
	audio_output* out; /* the engine thread's, while it runs */
	uint8_t* pending;
	uint32_t quit; /* atomic */
	sys_thread thread;
	uint32_t refs; /* the voices holding it: under audio.lock */
};

static struct
{
	sys_mutex lock; /* starting and ending audio, the lists of outputs and voices, the engine's references */
	bool started;
	audio_output* outputs;
	audio_voice* voices;
	audio_engine* engine;
} audio;

static uint8_t audio_silence[AUDIO_SILENCE_BYTES];
static int audio_probed;
static bool audio_works;

static void log_audio(const char* message)
{
	sdl_log("audio", message);
}

static uint64_t now_ns(void)
{
	return sys_monotonic_ns();
}

/* The formats the mixer writes, of the many SDL names: the native-endian float and integers. */
static pf_sample_format sample_format_of(const SDL_AudioFormat format)
{
	if (format == SDL_AUDIO_F32)
	{
		return PF_SAMPLE_F32;
	}
	if (format == SDL_AUDIO_S16)
	{
		return PF_SAMPLE_S16;
	}
	if (format == SDL_AUDIO_S32)
	{
		return PF_SAMPLE_S32;
	}
	return PF_SAMPLE_NONE;
}

/* WAVEFORMATEXTENSIBLE's speaker bits for the layouts SDL orders its channels in. */
static uint64_t speaker_mask(const int channels)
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

static bool mix_format_of(const pf_audio_format format, pf_mix_format* out)
{
	out->sample_rate = format.sample_rate;
	out->channels = format.channels;
	/* A number that names no format is no kind. */
	pf_mix_kind kind = PF_MIX_NONE;
	switch ((pf_sample_format)format.sample_format)
	{
	case PF_SAMPLE_F32: kind = PF_MIX_F32; break;
	case PF_SAMPLE_S16: kind = PF_MIX_S16; break;
	case PF_SAMPLE_S32: kind = PF_MIX_S32; break;
	case PF_SAMPLE_NONE: break;
	}
	out->kind = kind;
	return kind != PF_MIX_NONE && pf_mix_frame_bytes(*out) != 0 && pf_mix_frame_bytes(*out) <= AUDIO_MAX_FRAME_BYTES;
}

/* ---- The devices ------------------------------------------------------------------------------------------------- */

/* The playback devices SDL lists, in the order of their ids. The caller frees the array with SDL_free. */
static SDL_AudioDeviceID* sorted_devices(int* count)
{
	*count = 0;
	SDL_AudioDeviceID* const ids = SDL_GetAudioPlaybackDevices(count);
	if (ids == NULL)
	{
		return NULL;
	}
	for (int i = 1; i < *count; ++i)
	{
		const SDL_AudioDeviceID id = ids[i];
		int j = i;
		while (j > 0 && ids[j - 1] > id)
		{
			ids[j] = ids[j - 1];
			--j;
		}
		ids[j] = id;
	}
	return ids;
}

static SDL_AudioDeviceID device_named(const char* name)
{
	int count = 0;
	SDL_AudioDeviceID* const ids = sorted_devices(&count);
	SDL_AudioDeviceID found = 0;
	for (int i = 0; ids != NULL && i < count && found == 0; ++i)
	{
		const char* const device = SDL_GetAudioDeviceName(ids[i]);
		if (device != NULL && strcmp(device, name) == 0)
		{
			found = ids[i];
		}
	}
	SDL_free(ids);
	return found;
}

static bool audio_probe_locked(void)
{
	if (audio_probed)
	{
		return audio_works;
	}
	audio_probed = 1;

	const bool was_up = SDL_WasInit(SDL_INIT_AUDIO) != 0;
	if (!was_up && !SDL_InitSubSystem(SDL_INIT_AUDIO))
	{
		log_audio("Cannot start SDL audio");
		return false;
	}

	SDL_AudioStream* const probe = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, NULL, NULL, NULL);
	audio_works = probe != NULL;
	if (probe != NULL)
	{
		SDL_DestroyAudioStream(probe);
	}
	else
	{
		log_audio("No playback device opens, so there is no audio");
	}
	if (!was_up)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}
	return audio_works;
}

static bool audio_probe(void)
{
	sys_mutex_lock_exclusive(&audio.lock);
	const bool works = audio_probe_locked();
	sys_mutex_unlock_exclusive(&audio.lock);
	return works;
}

static bool audio_start_locked(void)
{
	if (audio.started)
	{
		return true;
	}
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
	{
		log_audio("Cannot start SDL audio");
		return false;
	}
	audio.started = true;
	return true;
}

/* ---- Outputs ----------------------------------------------------------------------------------------------------- */

static void SDLCALL on_pull(void* userdata, SDL_AudioStream* stream, int additional, int total)
{
	(void)stream;
	(void)additional;
	(void)total;
	audio_output* const o = (audio_output*)userdata;
#if UINTPTR_MAX >= UINT64_MAX
	sys_atomic_store_uptr(&o->pulled_ns, (uintptr_t)now_ns());
#else
	sys_mutex_lock_exclusive(&o->pull_lock);
	o->pulled_ns = now_ns();
	sys_mutex_unlock_exclusive(&o->pull_lock);
#endif
	sys_event_set(&o->signal);
}

static void output_free(audio_output* o)
{
	sys_event_destroy(&o->signal);
	const dd_allocator alloc = o->alloc;
	dd_free(&alloc, o, sizeof *o);
}

/* The output's frames the stream holds that the device has not taken, or the capacity where the stream fails. */
static uint64_t output_waiting_locked(const audio_output* o)
{
	const int bytes = SDL_GetAudioStreamQueued(o->stream);
	return bytes < 0 ? o->capacity : (uint64_t)bytes / o->frame_bytes;
}

static bool output_has_room_locked(const audio_output* o)
{
	return o->stream != NULL && output_waiting_locked(o) < o->capacity;
}

/* The clock: the frames taken, less those the device holds, carried between takes by the wall clock and never past the
   next one. */
static double output_played_locked(audio_output* o)
{
	if (o->stream == NULL)
	{
		return o->last_time;
	}
	const int bytes = SDL_GetAudioStreamQueued(o->stream);
	if (bytes < 0)
	{
		return o->last_time;
	}

	const uint64_t pending = (uint64_t)bytes / o->frame_bytes;
	const double taken = (double)(o->submitted > pending ? o->submitted - pending : 0);
	const double rate = (double)o->format.sample_rate;

#if UINTPTR_MAX >= UINT64_MAX
	const uint64_t pulled = (uint64_t)sys_atomic_load_uptr(&o->pulled_ns);
#else
	sys_mutex_lock_exclusive(&o->pull_lock);
	const uint64_t pulled = o->pulled_ns;
	sys_mutex_unlock_exclusive(&o->pull_lock);
#endif

	const uint64_t since_from = pulled > o->resumed_ns ? pulled : o->resumed_ns;
	const uint64_t current = now_ns();
	const double since = current > since_from ? (double)(current - since_from) : 0.0;
	double between = since * 1e-9 * rate;
	if (between > (double)o->latency)
	{
		between = (double)o->latency;
	}

	double heard = taken - (double)o->latency + between;
	if (heard < 0.0)
	{
		heard = 0.0;
	}
	const double seconds = heard / rate;
	return seconds > o->last_time ? seconds : o->last_time;
}

static void output_close_locked(audio_output* o)
{
	if (o->stream != NULL)
	{
		if (!o->stopped)
		{
			o->last_time = output_played_locked(o);
		}
		SDL_DestroyAudioStream(o->stream);
		o->stream = NULL;
	}
	o->stopped = true;
	o->lost = true;
	sys_event_set(&o->signal);
}

static bool output_lost_locked(const audio_output* o)
{
	return o->lost || o->stream == NULL;
}

/* SDL keeps a device that has gone answering, in silence, until it is closed: only this event tells. It names the
   output's own opening of the device; an output on the default device is moved to the next one and hears none. */
void sdl_audio_device_removed(SDL_AudioDeviceID device)
{
	sys_mutex_lock_exclusive(&audio.lock);
	for (audio_output* o = audio.outputs; o != NULL; o = o->next)
	{
		sys_mutex_lock_exclusive(&o->lock);
		if (o->stream != NULL && o->logical == device && !o->lost)
		{
			sdl_log("audio", "The playback device is gone");
			o->lost = true;
			sys_event_set(&o->signal);
		}
		sys_mutex_unlock_exclusive(&o->lock);
	}
	sys_mutex_unlock_exclusive(&audio.lock);
}

static size_t output_write_locked(audio_output* o, const dd_view_u8 data)
{
	if (o->stream == NULL || o->frame_bytes == 0)
	{
		return 0;
	}
	const int queued = SDL_GetAudioStreamQueued(o->stream);
	if (queued < 0)
	{
		return 0;
	}

	const uint64_t waiting = (uint64_t)queued / o->frame_bytes;
	if (waiting >= o->capacity)
	{
		return 0;
	}

	uint64_t frames = data.len / o->frame_bytes;
	const uint64_t room = o->capacity - waiting;
	if (frames > room)
	{
		frames = room;
	}
	const uint64_t max_frames = (uint64_t)INT_MAX / o->frame_bytes;
	if (frames > max_frames)
	{
		frames = max_frames;
	}
	if (frames == 0)
	{
		return 0;
	}

	const size_t taken = (size_t)frames * o->frame_bytes;
	if (!SDL_PutAudioStreamData(o->stream, data.p, (int)taken))
	{
		log_audio("Cannot queue samples");
		return 0;
	}
	o->submitted += frames;
	return taken;
}

/* SDL keeps things for each thread that calls it - the device names it hands out, an error's text - and cleans up after
   the threads it starts and the one that quits it, no other. A thread of the application's that has asked for audio
   gives them back here; the main thread keeps its own, which hold the text of events it has still to read. */
static void thread_cleanup(void)
{
	if (!SDL_IsMainThread())
	{
		SDL_CleanupTLS();
	}
}

static dd_status output_open_internal(const SDL_AudioDeviceID device, const double ring_seconds,
                                      const dd_allocator* alloc, audio_output** out)
{
	audio_output* const o = (audio_output*)dd_alloc(alloc, sizeof *o);
	if (o == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(o, 0, sizeof *o);
	o->alloc = *alloc;
	if (sys_event_init(&o->signal, false, false, NULL) != DD_OK)
	{
		dd_free(alloc, o, sizeof *o);
		return DD_IO;
	}
	o->gain = 1.0f;
	o->stopped = true;

	o->stream = SDL_OpenAudioDeviceStream(device, NULL, on_pull, o);
	if (o->stream == NULL)
	{
		log_audio("Cannot open a playback device");
		output_free(o);
		return DD_IO;
	}

	o->logical = SDL_GetAudioStreamDevice(o->stream);
	SDL_AudioSpec spec;
	memset(&spec, 0, sizeof spec);
	int device_frames = 0;
	if (!SDL_GetAudioDeviceFormat(o->logical, &spec, &device_frames) || spec.freq <= 0 || spec.channels <= 0)
	{
		log_audio("Cannot read the playback device's format");
		output_close_locked(o);
		output_free(o);
		return DD_IO;
	}

	if (sample_format_of(spec.format) == PF_SAMPLE_NONE)
	{
		spec.format = SDL_AUDIO_F32;
		if (!SDL_SetAudioStreamFormat(o->stream, &spec, NULL))
		{
			log_audio("Cannot set the stream's format");
			output_close_locked(o);
			output_free(o);
			return DD_IO;
		}
	}

	o->format.sample_rate = (uint32_t)spec.freq;
	o->format.channels = (uint32_t)spec.channels;
	o->format.sample_format = (uint32_t)sample_format_of(spec.format);
	o->format.channel_mask = speaker_mask(spec.channels);
	o->frame_bytes = SDL_AUDIO_FRAMESIZE(spec);
	o->latency = device_frames > 0 ? (uint32_t)device_frames : o->format.sample_rate / 50;

	const double asked = isfinite(ring_seconds) && ring_seconds > 0.0 ? ring_seconds : 0.0;
	const uint64_t wanted = (uint64_t)(asked * (double)o->format.sample_rate);
	const uint64_t least = (uint64_t)AUDIO_MIN_RING_BUFFERS * o->latency;
	o->capacity = wanted > least ? wanted : least;

	const char* const name = SDL_GetAudioDeviceName(o->logical);
	if (name != NULL)
	{
		sdl_cstr(sdl_chars_make(o->id, sizeof o->id), dd_string_cstr(name));
	}

	*out = o;
	return DD_OK;
}

dd_status pf_audio_devices(pf_audio_device_slice out, size_t* count)
{
	if (count == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*count = 0;
	if (!audio_probe())
	{
		return DD_UNSUPPORTED;
	}

	sys_mutex_lock_exclusive(&audio.lock);
	const bool up = audio_start_locked();
	size_t total = 0;
	char default_name[128] = "";

	if (up)
	{
		const char* const def = SDL_GetAudioDeviceName(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
		if (def != NULL && def[0] != '\0')
		{
			sdl_cstr(sdl_chars_make(default_name, sizeof default_name), dd_string_cstr(def));
			if (out.p != NULL && total < out.len)
			{
				sdl_cstr(sdl_chars_make(out.p[total].id, sizeof out.p[total].id), dd_string_cstr(def));
				sdl_cstr(sdl_chars_make(out.p[total].name, sizeof out.p[total].name), dd_string_cstr(def));
				out.p[total].current = true;
			}
			++total;
		}

		int devices = 0;
		SDL_AudioDeviceID* const ids = sorted_devices(&devices);
		for (int i = 0; ids != NULL && i < devices; ++i)
		{
			const char* const name = SDL_GetAudioDeviceName(ids[i]);
			if (name == NULL || name[0] == '\0' || strcmp(name, default_name) == 0)
			{
				continue;
			}

			bool seen = false;
			for (int j = 0; j < i && !seen; ++j)
			{
				const char* const earlier = SDL_GetAudioDeviceName(ids[j]);
				seen = earlier != NULL && strcmp(earlier, name) == 0;
			}
			if (seen)
			{
				continue;
			}

			if (out.p != NULL && total < out.len)
			{
				sdl_cstr(sdl_chars_make(out.p[total].id, sizeof out.p[total].id), dd_string_cstr(name));
				sdl_cstr(sdl_chars_make(out.p[total].name, sizeof out.p[total].name), dd_string_cstr(name));
				out.p[total].current = false;
			}
			++total;
		}
		SDL_free(ids);
	}
	sys_mutex_unlock_exclusive(&audio.lock);
	thread_cleanup();

	if (!up)
	{
		return DD_IO;
	}
	*count = total;
	return out.p != NULL && total > out.len ? DD_TOO_SMALL : DD_OK;
}

dd_status pf_audio_output_open(dd_string id, double ring_seconds, const dd_allocator* alloc, pf_audio_output* out)
{
	if (out == NULL || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	out->native = 0;
	if (!audio_probe())
	{
		return DD_UNSUPPORTED;
	}
	if (ring_seconds > PF_AUDIO_RING_MAX_SECONDS)
	{
		return DD_LIMIT;
	}

	char name[128];
	sdl_cstr(sdl_chars_make(name, sizeof name), id);

	sys_mutex_lock_exclusive(&audio.lock);
	if (!audio_start_locked())
	{
		sys_mutex_unlock_exclusive(&audio.lock);
		return DD_UNSUPPORTED;
	}

	SDL_AudioDeviceID device = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
	if (name[0] != '\0')
	{
		device = device_named(name);
		if (device == 0)
		{
			log_audio("The playback device asked for is not there; the default is used");
			device = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
		}
	}

	audio_output* o = NULL;
	dd_status status = output_open_internal(device, ring_seconds, alloc, &o);
	if (status != DD_OK && device != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK)
	{
		status = output_open_internal(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, ring_seconds, alloc, &o);
	}

	if (status == DD_OK)
	{
		o->next = audio.outputs;
		audio.outputs = o;
		out->native = (uintptr_t)o;
	}
	sys_mutex_unlock_exclusive(&audio.lock);
	thread_cleanup();
	return status;
}

static audio_output* output_of(const pf_audio_output* output)
{
	return output != NULL && output->native != 0 ? (audio_output*)output->native : NULL;
}

void pf_audio_output_close(pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return;
	}

	sys_mutex_lock_exclusive(&audio.lock);
	for (audio_output** link = &audio.outputs; *link != NULL; link = &(*link)->next)
	{
		if (*link == o)
		{
			*link = o->next;
			break;
		}
	}
	sys_mutex_unlock_exclusive(&audio.lock);

	sys_mutex_lock_exclusive(&o->lock);
	output_close_locked(o);
	sys_mutex_unlock_exclusive(&o->lock);
	output_free(o);
	output->native = 0;
	thread_cleanup();
}

pf_audio_format pf_audio_output_format(const pf_audio_output* output)
{
	const audio_output* const o = output_of(output);
	pf_audio_format format;
	memset(&format, 0, sizeof format);
	if (o != NULL)
	{
		format = o->format;
	}
	return format;
}

double pf_audio_output_time(const pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return 0.0;
	}
	sys_mutex_lock_exclusive(&o->lock);
	if (o->stream != NULL && !o->stopped)
	{
		o->last_time = output_played_locked(o);
	}
	const double time = o->last_time;
	sys_mutex_unlock_exclusive(&o->lock);
	return time;
}

bool pf_audio_output_stopped(const pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return true;
	}
	sys_mutex_lock_exclusive(&o->lock);
	const bool stopped = o->stopped;
	sys_mutex_unlock_exclusive(&o->lock);
	return stopped;
}

bool pf_audio_output_lost(const pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return true;
	}
	sys_mutex_lock_exclusive(&o->lock);
	const bool lost = output_lost_locked(o);
	sys_mutex_unlock_exclusive(&o->lock);
	return lost;
}

void pf_audio_output_reset(pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&o->lock);
	if (o->stream != NULL)
	{
		if (!SDL_PauseAudioStreamDevice(o->stream))
		{
			o->lost = true;
			sys_event_set(&o->signal);
		}
		SDL_ClearAudioStream(o->stream);
		o->submitted = 0;
		o->last_time = 0.0;
		o->stopped = true;
	}
	sys_mutex_unlock_exclusive(&o->lock);
}

void pf_audio_output_start(pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&o->lock);
	if (o->stream != NULL && o->stopped)
	{
		if (SDL_ResumeAudioStreamDevice(o->stream))
		{
			o->resumed_ns = now_ns();
			o->stopped = false;
		}
		else
		{
			o->lost = true;
			sys_event_set(&o->signal);
		}
	}
	sys_mutex_unlock_exclusive(&o->lock);
}

void pf_audio_output_stop(pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&o->lock);
	if (o->stream != NULL && !o->stopped)
	{
		o->last_time = output_played_locked(o);
		if (!SDL_PauseAudioStreamDevice(o->stream))
		{
			o->lost = true;
			sys_event_set(&o->signal);
		}
		o->stopped = true;
	}
	sys_mutex_unlock_exclusive(&o->lock);
}

size_t pf_audio_output_write(pf_audio_output* output, dd_view_u8 samples)
{
	audio_output* const o = output_of(output);
	if (o == NULL || samples.len == 0)
	{
		return 0;
	}
	sys_mutex_lock_exclusive(&o->lock);
	const size_t taken = output_write_locked(o, samples);
	sys_mutex_unlock_exclusive(&o->lock);
	return taken;
}

void pf_audio_output_silence(pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&o->lock);
	if (o->frame_bytes != 0 && o->stream != NULL)
	{
		for (;;)
		{
			const uint64_t waiting = output_waiting_locked(o);
			if (waiting >= o->capacity)
			{
				break;
			}
			uint64_t frames = o->capacity - waiting;
			const uint64_t most = AUDIO_SILENCE_BYTES / o->frame_bytes;
			if (frames > most)
			{
				frames = most;
			}
			if (output_write_locked(o, dd_view_u8_make(audio_silence, (size_t)frames * o->frame_bytes)) == 0)
			{
				break;
			}
		}
	}
	sys_mutex_unlock_exclusive(&o->lock);
}

static dd_status output_wait_internal(audio_output* o, uint32_t timeout_ms)
{
	const uint64_t start = now_ns();
	for (;;)
	{
		if (sys_atomic_exchange_u32(&o->wake, 0) != 0)
		{
			return DD_OK;
		}

		sys_mutex_lock_exclusive(&o->lock);
		const bool done = output_lost_locked(o) || output_has_room_locked(o);
		sys_mutex_unlock_exclusive(&o->lock);
		if (done)
		{
			return DD_OK;
		}

		uint32_t slice = AUDIO_POLL_MS;
		if (timeout_ms != PF_WAIT_FOREVER)
		{
			const uint64_t elapsed = (now_ns() - start) / 1000000u;
			if (elapsed >= timeout_ms)
			{
				return DD_TIMEOUT;
			}
			const uint64_t left = timeout_ms - elapsed;
			if (left < slice)
			{
				slice = (uint32_t)left;
			}
		}
		(void)sys_event_wait(&o->signal, slice);
	}
}

dd_status pf_audio_output_wait(pf_audio_output* output, uint32_t timeout_ms)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return DD_NOT_FOUND;
	}
	return output_wait_internal(o, timeout_ms);
}

void pf_audio_output_wake(pf_audio_output* output)
{
	audio_output* const o = output_of(output);
	if (o == NULL)
	{
		return;
	}
	sys_atomic_store_u32(&o->wake, 1);
	sys_event_set(&o->signal);
}

void pf_audio_output_set_volume(pf_audio_output* output, float gain)
{
	audio_output* const o = output_of(output);
	if (o == NULL || !isfinite(gain))
	{
		return;
	}
	const float clamped = fminf(fmaxf(gain, 0.0f), 1.0f);
	sys_mutex_lock_exclusive(&o->lock);
	if (o->stream != NULL && clamped != o->gain && SDL_SetAudioStreamGain(o->stream, clamped))
	{
		o->gain = clamped;
	}
	sys_mutex_unlock_exclusive(&o->lock);
}

SDL_AudioStream* sdl_test_audio_stream(const pf_audio_output* output)
{
	const audio_output* const o = output_of(output);
	return o != NULL ? o->stream : NULL;
}

/* ---- The default engine ------------------------------------------------------------------------------------------ */

static void engine_run(void* context)
{
	audio_engine* const e = (audio_engine*)context;
	size_t pending_len = 0;
	size_t pending_off = 0;

	while (sys_atomic_load_u32(&e->quit) == 0)
	{
		if (e->out == NULL)
		{
			for (uint32_t slept = 0; slept < AUDIO_RECOVER_MS && sys_atomic_load_u32(&e->quit) == 0;
			     slept += AUDIO_POLL_MS)
			{
				sys_sleep_ms(AUDIO_POLL_MS);
			}
			if (sys_atomic_load_u32(&e->quit) != 0)
			{
				break;
			}

			audio_output* reopened = NULL;
			if (output_open_internal(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, 0.0, sys_heap_allocator(), &reopened) == DD_OK)
			{
				pf_mix_format format;
				if (mix_format_of(reopened->format, &format))
				{
					e->format = format;
					e->out = reopened;
					pending_len = 0;
					pending_off = 0;
				}
				else
				{
					sys_mutex_lock_exclusive(&reopened->lock);
					output_close_locked(reopened);
					sys_mutex_unlock_exclusive(&reopened->lock);
					output_free(reopened);
				}
			}
			continue;
		}

		sys_mutex_lock_exclusive(&e->out->lock);
		const bool lost = output_lost_locked(e->out);
		sys_mutex_unlock_exclusive(&e->out->lock);
		if (lost)
		{
			sys_mutex_lock_exclusive(&e->out->lock);
			output_close_locked(e->out);
			sys_mutex_unlock_exclusive(&e->out->lock);
			output_free(e->out);
			e->out = NULL;
			continue;
		}

		const uint32_t frame_bytes = pf_mix_frame_bytes(e->format);
		if (pending_len == 0)
		{
			sys_mutex_lock_exclusive(&e->mixer_lock);
			pf_mix_render(e->mixer, e->format, PF_MIX_CHUNK_FRAMES, e->pending);
			sys_mutex_unlock_exclusive(&e->mixer_lock);
			pending_len = (size_t)PF_MIX_CHUNK_FRAMES * frame_bytes;
			pending_off = 0;
		}

		sys_mutex_lock_exclusive(&e->out->lock);
		const size_t written = output_write_locked(e->out, dd_view_u8_make(e->pending + pending_off,
		                                                                   pending_len - pending_off));
		if (e->out->stopped && e->out->stream != NULL && SDL_ResumeAudioStreamDevice(e->out->stream))
		{
			e->out->resumed_ns = now_ns();
			e->out->stopped = false;
		}
		sys_mutex_unlock_exclusive(&e->out->lock);

		pending_off += written;
		if (pending_off == pending_len)
		{
			pending_len = 0;
			pending_off = 0;
		}

		(void)output_wait_internal(e->out, AUDIO_ENGINE_WAIT_MS);
	}

	if (e->out != NULL)
	{
		sys_mutex_lock_exclusive(&e->out->lock);
		output_close_locked(e->out);
		sys_mutex_unlock_exclusive(&e->out->lock);
		output_free(e->out);
		e->out = NULL;
	}
	thread_cleanup();
}

static void engine_free(audio_engine* e)
{
	const dd_allocator* alloc = sys_heap_allocator();
	dd_free(alloc, e->pending, (size_t)PF_MIX_CHUNK_FRAMES * AUDIO_MAX_FRAME_BYTES);
	dd_free(alloc, e->mixer, sizeof *e->mixer);
	dd_free(alloc, e, sizeof *e);
}

static audio_engine* engine_start_locked(void)
{
	const dd_allocator* alloc = sys_heap_allocator();
	audio_engine* const e = (audio_engine*)dd_alloc(alloc, sizeof *e);
	if (e == NULL)
	{
		return NULL;
	}
	memset(e, 0, sizeof *e);
	e->mixer = (pf_mixer*)dd_alloc(alloc, sizeof *e->mixer);
	e->pending = (uint8_t*)dd_alloc(alloc, (size_t)PF_MIX_CHUNK_FRAMES * AUDIO_MAX_FRAME_BYTES);
	if (e->mixer == NULL || e->pending == NULL)
	{
		engine_free(e);
		return NULL;
	}
	memset(e->mixer, 0, sizeof *e->mixer);

	if (output_open_internal(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, 0.0, alloc, &e->out) != DD_OK ||
	    !mix_format_of(e->out->format, &e->format))
	{
		if (e->out != NULL)
		{
			sys_mutex_lock_exclusive(&e->out->lock);
			output_close_locked(e->out);
			sys_mutex_unlock_exclusive(&e->out->lock);
			output_free(e->out);
		}
		engine_free(e);
		return NULL;
	}

	if (sys_thread_start(&e->thread, engine_run, e, NULL) != DD_OK)
	{
		sys_mutex_lock_exclusive(&e->out->lock);
		output_close_locked(e->out);
		sys_mutex_unlock_exclusive(&e->out->lock);
		output_free(e->out);
		engine_free(e);
		return NULL;
	}
	return e;
}

/* Stops the engine thread and frees the engine. Called with audio.lock NOT held. */
static void engine_stop(audio_engine* e)
{
	sys_atomic_store_u32(&e->quit, 1);
	sys_thread_join(&e->thread);
	engine_free(e);
}

static audio_engine* engine_hold(void)
{
	sys_mutex_lock_exclusive(&audio.lock);
	audio_engine* held = NULL;
	if (audio_start_locked())
	{
		if (audio.engine == NULL)
		{
			audio.engine = engine_start_locked();
		}
		if (audio.engine != NULL)
		{
			held = audio.engine;
			++held->refs;
		}
	}
	sys_mutex_unlock_exclusive(&audio.lock);
	return held;
}

static void engine_drop(audio_engine* e)
{
	audio_engine* stop_me = NULL;
	sys_mutex_lock_exclusive(&audio.lock);
	if (--e->refs == 0 && audio.engine == e)
	{
		audio.engine = NULL;
		stop_me = e;
	}
	sys_mutex_unlock_exclusive(&audio.lock);
	if (stop_me != NULL)
	{
		engine_stop(stop_me);
	}
}

/* ---- Voices ------------------------------------------------------------------------------------------------------ */

static audio_voice* voice_new(audio_engine* e, const dd_allocator* alloc)
{
	audio_voice* const v = (audio_voice*)dd_alloc(alloc, sizeof *v);
	if (v == NULL)
	{
		return NULL;
	}
	memset(v, 0, sizeof *v);
	v->alloc = *alloc;
	if (sys_event_init(&v->room, false, false, NULL) != DD_OK)
	{
		dd_free(alloc, v, sizeof *v);
		return NULL;
	}
	v->engine = e;

	sys_mutex_lock_exclusive(&audio.lock);
	v->next = audio.voices;
	audio.voices = v;
	sys_mutex_unlock_exclusive(&audio.lock);
	return v;
}

/* Takes the voice off the mixer and the list, and frees it. Not with audio.lock held. */
static void voice_destroy(audio_voice* v)
{
	audio_engine* const e = v->engine;

	sys_mutex_lock_exclusive(&e->mixer_lock);
	if (v->sound != NULL)
	{
		pf_mix_remove(e->mixer, v->sound);
	}
	if (v->stream != NULL)
	{
		pf_mix_remove(e->mixer, v->stream);
	}
	sys_mutex_unlock_exclusive(&e->mixer_lock);
	if (v->sound != NULL)
	{
		pf_mix_sound_destroy(v->sound);
	}
	if (v->stream != NULL)
	{
		pf_mix_stream_destroy(v->stream);
	}

	sys_mutex_lock_exclusive(&audio.lock);
	for (audio_voice** link = &audio.voices; *link != NULL; link = &(*link)->next)
	{
		if (*link == v)
		{
			*link = v->next;
			break;
		}
	}
	sys_mutex_unlock_exclusive(&audio.lock);

	sys_event_destroy(&v->room);
	const dd_allocator alloc = v->alloc;
	dd_free(&alloc, v, sizeof *v);
	engine_drop(e);
}

static void stream_freed(void* context)
{
	sys_event_set(&((audio_voice*)context)->room);
}

static audio_voice* voice_of_sound(const pf_sound* sound)
{
	return sound != NULL && sound->native != 0 ? (audio_voice*)sound->native : NULL;
}

static audio_voice* voice_of_stream(const pf_audio_stream* stream)
{
	return stream != NULL && stream->native != 0 ? (audio_voice*)stream->native : NULL;
}

dd_status pf_sound_create(dd_view_u8 wav, const dd_allocator* alloc, pf_sound* out)
{
	if (out == NULL || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	out->native = 0;
	if (!audio_probe())
	{
		return DD_UNSUPPORTED;
	}

	pf_wav parsed;
	const dd_status parse = pf_wav_parse(wav, &parsed);
	if (parse != DD_OK)
	{
		return parse;
	}

	audio_engine* const e = engine_hold();
	if (e == NULL)
	{
		return DD_UNSUPPORTED;
	}
	audio_voice* const v = voice_new(e, alloc);
	if (v == NULL)
	{
		engine_drop(e);
		return DD_NO_MEMORY;
	}

	dd_status status = pf_mix_sound_create(&parsed, alloc, &v->sound);
	if (status == DD_OK)
	{
		sys_mutex_lock_exclusive(&e->mixer_lock);
		const bool added = pf_mix_add(e->mixer, v->sound, PF_MIX_SOUND);
		sys_mutex_unlock_exclusive(&e->mixer_lock);
		if (!added)
		{
			pf_mix_sound_destroy(v->sound);
			v->sound = NULL;
			status = DD_LIMIT;
		}
	}

	if (status != DD_OK)
	{
		voice_destroy(v);
		return status;
	}
	out->native = (uintptr_t)v;
	return DD_OK;
}

void pf_sound_destroy(pf_sound* sound)
{
	audio_voice* const v = voice_of_sound(sound);
	if (v == NULL)
	{
		return;
	}
	voice_destroy(v);
	sound->native = 0;
}

static void with_sound(const pf_sound* sound, void (*action)(pf_mix_sound*, void*), void* arg)
{
	audio_voice* const v = voice_of_sound(sound);
	if (v == NULL || v->sound == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&v->engine->mixer_lock);
	action(v->sound, arg);
	sys_mutex_unlock_exclusive(&v->engine->mixer_lock);
}

static void play_action(pf_mix_sound* s, void* arg)
{
	pf_mix_sound_play(s, *(bool*)arg);
}

static void stop_action(pf_mix_sound* s, void* arg)
{
	(void)arg;
	pf_mix_sound_stop(s);
}

static void frequency_action(pf_mix_sound* s, void* arg)
{
	pf_mix_sound_set_frequency(s, *(uint32_t*)arg);
}

static void volume_action(pf_mix_sound* s, void* arg)
{
	pf_mix_sound_set_volume(s, *(float*)arg);
}

static void pan_action(pf_mix_sound* s, void* arg)
{
	pf_mix_sound_set_pan(s, *(float*)arg);
}

static void position_action(pf_mix_sound* s, void* arg)
{
	pf_mix_sound_set_position(s, *(uint32_t*)arg);
}

void pf_sound_play(pf_sound* sound, bool loop)
{
	with_sound(sound, play_action, &loop);
}

void pf_sound_stop(pf_sound* sound)
{
	with_sound(sound, stop_action, NULL);
}

void pf_sound_set_frequency(pf_sound* sound, uint32_t hz)
{
	with_sound(sound, frequency_action, &hz);
}

void pf_sound_set_volume(pf_sound* sound, float gain)
{
	with_sound(sound, volume_action, &gain);
}

void pf_sound_set_pan(pf_sound* sound, float pan)
{
	with_sound(sound, pan_action, &pan);
}

void pf_sound_set_position(pf_sound* sound, uint32_t bytes)
{
	with_sound(sound, position_action, &bytes);
}

bool pf_sound_position(const pf_sound* sound, uint32_t* bytes)
{
	audio_voice* const v = voice_of_sound(sound);
	if (v == NULL || v->sound == NULL || bytes == NULL)
	{
		return false;
	}
	sys_mutex_lock_exclusive(&v->engine->mixer_lock);
	*bytes = pf_mix_sound_position(v->sound);
	sys_mutex_unlock_exclusive(&v->engine->mixer_lock);
	return true;
}

dd_status pf_audio_stream_open(uint32_t sample_rate, uint32_t channels, uint32_t max_blocks, const dd_allocator* alloc,
                               pf_audio_stream* out)
{
	if (out == NULL || alloc == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	out->native = 0;
	if (!audio_probe())
	{
		return DD_UNSUPPORTED;
	}

	audio_engine* const e = engine_hold();
	if (e == NULL)
	{
		return DD_UNSUPPORTED;
	}
	audio_voice* const v = voice_new(e, alloc);
	if (v == NULL)
	{
		engine_drop(e);
		return DD_NO_MEMORY;
	}

	const uint32_t blocks = max_blocks != 0 ? max_blocks : AUDIO_DEFAULT_BLOCKS;
	dd_status status = pf_mix_stream_create(sample_rate, channels, blocks, stream_freed, v, alloc, &v->stream);
	if (status == DD_OK)
	{
		sys_mutex_lock_exclusive(&e->mixer_lock);
		const bool added = pf_mix_add(e->mixer, v->stream, PF_MIX_STREAM);
		sys_mutex_unlock_exclusive(&e->mixer_lock);
		if (!added)
		{
			pf_mix_stream_destroy(v->stream);
			v->stream = NULL;
			status = DD_LIMIT;
		}
	}

	if (status != DD_OK)
	{
		voice_destroy(v);
		return status;
	}
	out->native = (uintptr_t)v;
	return DD_OK;
}

void pf_audio_stream_close(pf_audio_stream* stream)
{
	audio_voice* const v = voice_of_stream(stream);
	if (v == NULL)
	{
		return;
	}
	voice_destroy(v);
	stream->native = 0;
}

uint32_t pf_audio_stream_queued(const pf_audio_stream* stream)
{
	audio_voice* const v = voice_of_stream(stream);
	if (v == NULL || v->stream == NULL)
	{
		return 0;
	}
	sys_mutex_lock_exclusive(&v->engine->mixer_lock);
	const uint32_t queued = pf_mix_stream_queued(v->stream);
	sys_mutex_unlock_exclusive(&v->engine->mixer_lock);
	return queued;
}

bool pf_audio_stream_can_write(const pf_audio_stream* stream)
{
	audio_voice* const v = voice_of_stream(stream);
	if (v == NULL || v->stream == NULL)
	{
		return false;
	}
	sys_mutex_lock_exclusive(&v->engine->mixer_lock);
	const bool can = pf_mix_stream_can_write(v->stream);
	sys_mutex_unlock_exclusive(&v->engine->mixer_lock);
	return can;
}

dd_status pf_audio_stream_wait(pf_audio_stream* stream, uint32_t timeout_ms)
{
	audio_voice* const v = voice_of_stream(stream);
	if (v == NULL)
	{
		return DD_NOT_FOUND;
	}

	const uint64_t start = now_ns();
	for (;;)
	{
		if (sys_atomic_exchange_u32(&v->wake, 0) != 0)
		{
			return DD_OK;
		}
		if (pf_audio_stream_can_write(stream))
		{
			return DD_OK;
		}

		uint32_t slice = AUDIO_POLL_MS;
		if (timeout_ms != PF_WAIT_FOREVER)
		{
			const uint64_t elapsed = (now_ns() - start) / 1000000u;
			if (elapsed >= timeout_ms)
			{
				return DD_TIMEOUT;
			}
			const uint64_t left = timeout_ms - elapsed;
			if (left < slice)
			{
				slice = (uint32_t)left;
			}
		}
		(void)sys_event_wait(&v->room, slice);
	}
}

void pf_audio_stream_wake(pf_audio_stream* stream)
{
	audio_voice* const v = voice_of_stream(stream);
	if (v == NULL)
	{
		return;
	}
	sys_atomic_store_u32(&v->wake, 1);
	sys_event_set(&v->room);
}

bool pf_audio_stream_write(pf_audio_stream* stream, dd_view_u8 block)
{
	audio_voice* const v = voice_of_stream(stream);
	if (v == NULL || v->stream == NULL)
	{
		return false;
	}
	pf_mix_ring_buf buf = {NULL, 0};
	bool written = false;
	for (;;)
	{
		sys_mutex_lock_exclusive(&v->engine->mixer_lock);
		const size_t need = pf_mix_stream_need(v->stream, block);
		if (need == 0 || buf.cap >= need)
		{
			written = pf_mix_stream_write_locked(v->stream, block, &buf);
			sys_mutex_unlock_exclusive(&v->engine->mixer_lock);
			break;
		}
		sys_mutex_unlock_exclusive(&v->engine->mixer_lock);
		pf_mix_stream_free_buf(v->stream, &buf);
		if (!pf_mix_stream_alloc_buf(v->stream, need, &buf))
		{
			break;
		}
	}
	pf_mix_stream_free_buf(v->stream, &buf);
	return written;
}

void pf_audio_stream_set_volume(pf_audio_stream* stream, float gain)
{
	audio_voice* const v = voice_of_stream(stream);
	if (v == NULL || v->stream == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&v->engine->mixer_lock);
	pf_mix_stream_set_volume(v->stream, gain);
	sys_mutex_unlock_exclusive(&v->engine->mixer_lock);
}

void pf_audio_stream_stop(pf_audio_stream* stream)
{
	audio_voice* const v = voice_of_stream(stream);
	if (v == NULL || v->stream == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&v->engine->mixer_lock);
	pf_mix_stream_stop(v->stream);
	sys_mutex_unlock_exclusive(&v->engine->mixer_lock);
}

uint32_t sdl_audio_caps(void)
{
	return audio_probe() ? PF_CAP_AUDIO : 0;
}

/* The run has ended with its windows closed, SDL's subsystems still up: the voices and outputs the application still
   holds are closed and freed - their handles are void after this - the engine stops, and SDL's audio subsystem is quit,
   which frees the streams SDL holds for them. */
void sdl_audio_end(void)
{
	for (;;)
	{
		sys_mutex_lock_exclusive(&audio.lock);
		audio_voice* const v = audio.voices;
		sys_mutex_unlock_exclusive(&audio.lock);
		if (v == NULL)
		{
			break;
		}
		voice_destroy(v);
	}

	for (;;)
	{
		sys_mutex_lock_exclusive(&audio.lock);
		audio_output* const o = audio.outputs;
		if (o != NULL)
		{
			audio.outputs = o->next;
		}
		sys_mutex_unlock_exclusive(&audio.lock);
		if (o == NULL)
		{
			break;
		}

		sys_mutex_lock_exclusive(&o->lock);
		output_close_locked(o);
		sys_mutex_unlock_exclusive(&o->lock);
		output_free(o);
	}

	audio_engine* stop_me = NULL;
	sys_mutex_lock_exclusive(&audio.lock);
	if (audio.engine != NULL)
	{
		stop_me = audio.engine;
		audio.engine = NULL;
	}
	sys_mutex_unlock_exclusive(&audio.lock);
	if (stop_me != NULL)
	{
		engine_stop(stop_me);
	}
	sys_mutex_lock_exclusive(&audio.lock);
	if (audio.started)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		audio.started = false;
	}
	sys_mutex_unlock_exclusive(&audio.lock);
}
