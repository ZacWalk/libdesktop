// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: web's asynchronous session without the system's network: the block a session is, its slots and the ids that
// name them, the worker thread that starts and moves their transfers on, the rule that no callback starts once its
// request is cancelled, the released callback each started request ends with, and the stop that waits for what it
// cancelled to be let go. A backend makes the transfers.

#include "web_internal.h"

#include "libdesktop/sys/sync.h"

#include <string.h>

enum
{
	WEB_IDLE_WAIT_MS = 60000,
	WEB_SLOT_ARENA_CHUNK = 4096,
};

// ---- Slots and ids ------------------------------------------------------------------------------------------------

// A request's id is its generation above its slot's number, which is one more than the index: a stale id names nothing.
static uint64_t make_id(const uint32_t generation, const uint32_t index)
{
	return ((uint64_t)generation << 32) | (uint64_t)(index + 1);
}

// The slot an id names, or null where the id is not one of this session's.
static web_async_slot* slot_of(web_async_session* s, const uint64_t id)
{
	const uint32_t number = (uint32_t)(id & 0xFFFFFFFFu);
	if (number == 0 || number > s->capacity)
	{
		return NULL;
	}
	return &s->slots[number - 1];
}

static size_t align8(const size_t n)
{
	return (n + 7) & ~(size_t)7;
}

bool web_async_is_cancelled(web_async_slot* slot)
{
	return sys_atomic_load_u32(&slot->cancelled) != 0;
}

// The worker's own id, read without the lock: it is stored once, by the worker, before it does anything else.
static bool on_worker(web_async_session* s)
{
	return (uintptr_t)sys_thread_id() == sys_atomic_load_uptr(&s->worker);
}

// ---- Delivering callbacks -----------------------------------------------------------------------------------------

void web_async_report_headers(web_async_slot* slot, const int32_t status, const dd_string content_type,
                              const uint64_t length, const dd_string content_range, const dd_string url)
{
	if (web_async_is_cancelled(slot))
	{
		return;
	}
	slot->headers_sent = true;

	if (slot->callbacks.url != NULL)
	{
		slot->callbacks.url(slot->callbacks.ctx, url);
		if (web_async_is_cancelled(slot))
		{
			return;
		}
	}
	if (slot->callbacks.headers != NULL)
	{
		slot->callbacks.headers(slot->callbacks.ctx, status, content_type, length, content_range);
	}
}

void web_async_report_data(web_async_slot* slot, const dd_view_u8 bytes)
{
	if (bytes.len == 0 || web_async_is_cancelled(slot) || slot->callbacks.data == NULL)
	{
		return;
	}
	slot->callbacks.data(slot->callbacks.ctx, bytes);
}

void web_async_report_complete(web_async_slot* slot)
{
	if (web_async_is_cancelled(slot) || slot->callbacks.complete == NULL)
	{
		return;
	}
	slot->callbacks.complete(slot->callbacks.ctx);
}

void web_async_report_error(web_async_slot* slot, const dd_string message)
{
	if (web_async_is_cancelled(slot) || slot->callbacks.error == NULL)
	{
		return;
	}
	slot->callbacks.error(slot->callbacks.ctx, message);
}

// ---- Releasing ----------------------------------------------------------------------------------------------------

void web_async_release(web_async_slot* slot)
{
	web_async_session* const s = slot->session;
	// A slot still RESERVED never started: web_async_get refused it, and its caller still owns ctx.
	if (slot->state != WEB_SLOT_RESERVED && slot->callbacks.released != NULL)
	{
		slot->callbacks.released(slot->callbacks.ctx);
	}
	// A stop may return as soon as this slot is freed, so finish using the caller's allocator first.
	dd_arena_free(&slot->arena);

	sys_mutex_lock_exclusive(&s->lock);
	const bool swept = slot->swept;
	// Nothing of the request survives into the slot's next one: its flags, counts, callbacks and copies all go, and the
	// session stays with the slot.
	memset(slot, 0, sizeof *slot);
	slot->session = s;
	--s->active;
	while (s->span != 0 && s->slots[s->span - 1].state == WEB_SLOT_FREE)
	{
		--s->span;
	}
	if (swept && --s->sweep_pending == 0)
	{
		sys_event_set(&s->settled);
	}
	sys_mutex_unlock_exclusive(&s->lock);
}

// ---- The worker ---------------------------------------------------------------------------------------------------

// Answers a data: URL on the worker, as a server would answer a GET: its media type, its bytes, then complete.
static void answer_data(web_async_slot* slot)
{
	web_data_url data;
	if (web_data_url_decode(slot->url.url, &slot->arena, &data) != DD_OK)
	{
		web_async_report_error(slot, dd_string_cstr("invalid data: url"));
		return;
	}
	if (slot->max_response_bytes != 0 && data.data.len > slot->max_response_bytes)
	{
		web_async_report_error(slot, dd_string_cstr("the response passed a limit the request set"));
		return;
	}
	web_async_report_headers(slot, 200, data.media_type, data.data.len, dd_string_cstr(""), slot->url.url);
	web_async_report_data(slot, dd_string_bytes(data.data));
	web_async_report_complete(slot);
}

// Starts each queued request, or lets it go where it was cancelled first. A request starts as RUNNING, so a stop that
// sweeps it while the backend starts it finds it to cancel.
static void start_queued(web_async_session* s)
{
	sys_mutex_lock_exclusive(&s->lock);
	const bool any = s->queued != 0;
	const uint32_t span = s->span;
	sys_mutex_unlock_exclusive(&s->lock);
	if (!any)
	{
		return;
	}

	for (uint32_t i = 0; i < span; ++i)
	{
		web_async_slot* slot = &s->slots[i];

		sys_mutex_lock_exclusive(&s->lock);
		const bool queued = slot->state == WEB_SLOT_QUEUED;
		if (queued)
		{
			slot->state = WEB_SLOT_RUNNING;
			--s->queued;
		}
		const bool more = s->queued != 0;
		sys_mutex_unlock_exclusive(&s->lock);
		if (!queued)
		{
			if (!more)
			{
				break;
			}
			continue;
		}

		if (web_async_is_cancelled(slot))
		{
			web_async_release(slot);
			continue;
		}
		if (slot->is_data)
		{
			answer_data(slot);
			web_async_release(slot);
			continue;
		}
		if (slot->invalid)
		{
			web_async_report_error(slot, dd_string_cstr("invalid url"));
			web_async_release(slot);
			continue;
		}
		if (web_backend_start(s, slot) != DD_OK)
		{
			web_async_report_error(slot, dd_string_cstr("the request could not be made"));
			web_async_release(slot);
		}
	}
}

static void worker_main(void* ctx)
{
	web_async_session* const s = (web_async_session*)ctx;
	static const uint8_t name[] = "http session";
	sys_thread_set_name(dd_string_make(name, sizeof name - 1));
	sys_atomic_store_uptr(&s->worker, (uintptr_t)sys_thread_id());

	for (;;)
	{
		start_queued(s);

		sys_mutex_lock_exclusive(&s->lock);
		const bool quitting = s->quitting;
		sys_mutex_unlock_exclusive(&s->lock);
		if (quitting)
		{
			return;
		}

		web_backend_pump(s, WEB_IDLE_WAIT_MS);
	}
}

// ---- Sessions -----------------------------------------------------------------------------------------------------

// Where a session's parts lie in its block: its slots, the ids a stop sweeps, and the agent's text; false for a config
// that cannot make a session.
typedef struct web_session_layout
{
	size_t slots_at;
	size_t sweep_at;
	size_t text_at;
	size_t size;
	dd_string agent;
} web_session_layout;

static bool session_layout(const web_async_config* config, web_session_layout* l)
{
	if (config == NULL || config->alloc == NULL || config->requests == 0 || config->requests > WEB_MAX_SESSION_REQUESTS)
	{
		return false;
	}
	l->agent = config->user_agent.len != 0 ? config->user_agent : dd_string_cstr(WEB_DEFAULT_USER_AGENT);
	for (size_t i = 0; i < l->agent.len; ++i)
	{
		const uint8_t c = l->agent.p[i];
		if ((c < 32 && c != '\t') || c == 127)
		{
			return false;
		}
	}
	l->slots_at = align8(sizeof(web_async_session));
	if (!dd_add_size(l->slots_at, (size_t)config->requests * align8(sizeof(web_async_slot)), &l->sweep_at) ||
	    !dd_add_size(l->sweep_at, (size_t)config->requests * sizeof(uint64_t), &l->text_at) ||
	    !dd_add_size(l->text_at, l->agent.len + 1, &l->size) || l->size > SIZE_MAX - 8)
	{
		return false;
	}
	l->size = align8(l->size);
	return true;
}

size_t web_async_session_size(const web_async_config* config)
{
	web_session_layout l;
	return session_layout(config, &l) ? l.size : 0;
}

dd_status web_async_session_init(const dd_slice_u8 block, const web_async_config* config, web_async_session** out,
                                 dd_error* error)
{
	web_session_layout l;
	if (out == NULL || !session_layout(config, &l))
	{
		return web_fail(error, DD_INVALID_ARGUMENT,
		                "a session takes an allocator, from one to 1024 requests, and a user "
		                "agent that can be sent");
	}
	if (block.p == NULL || ((uintptr_t)block.p & 7) != 0)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the session's block is not aligned");
	}
	if (block.len < l.size)
	{
		return web_fail(error, DD_TOO_SMALL, "the session's block is too small");
	}

	memset(block.p, 0, l.size);
	web_async_session* const s = (web_async_session*)block.p;
	s->capacity = config->requests;
	s->alloc = config->alloc;
	s->self_size = l.size;
	s->slots = (web_async_slot*)(block.p + l.slots_at);
	s->sweep = (uint64_t*)(block.p + l.sweep_at);
	memcpy(block.p + l.text_at, l.agent.p, l.agent.len);
	s->user_agent = ld_string_make(block.p + l.text_at, l.agent.len);
	for (uint32_t i = 0; i < config->requests; ++i)
	{
		s->slots[i].session = s;
	}

	dd_error serr;
	memset(&serr, 0, sizeof serr);
	if (sys_event_init(&s->wake, false, false, &serr) != DD_OK ||
	    sys_event_init(&s->settled, false, false, &serr) != DD_OK)
	{
		// A zeroed event is none, so destroying both is right whichever failed.
		sys_event_destroy(&s->wake);
		sys_event_destroy(&s->settled);
		return web_fail(error, DD_IO, "the session's events could not be made");
	}

	dd_status status = web_backend_session_open(s, error);
	if (status == DD_OK)
	{
		memset(&serr, 0, sizeof serr);
		status = sys_thread_start(&s->thread, worker_main, s, &serr);
		if (status != DD_OK)
		{
			web_backend_session_close(s);
			web_fail(error, status, serr.text);
		}
	}

	if (status != DD_OK)
	{
		sys_event_destroy(&s->wake);
		sys_event_destroy(&s->settled);
		return status;
	}

	*out = s;
	return DD_OK;
}

dd_status web_async_session_create(const web_async_config* config, const dd_allocator* alloc, web_async_session** out,
                                   dd_error* error)
{
	const size_t size = web_async_session_size(config);
	if (alloc == NULL || out == NULL || size == 0)
	{
		return web_fail(error, DD_INVALID_ARGUMENT,
		                "a session takes an allocator, from one to 1024 requests, and a user "
		                "agent that can be sent");
	}
	uint8_t* const block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the session");
	}
	const dd_status status = web_async_session_init(dd_slice_u8_make(block, size), config, out, error);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
	}
	return status;
}

void web_async_stop(web_async_session* s)
{
	if (s == NULL)
	{
		return;
	}
	const bool waits = !on_worker(s);
	if (!waits)
	{
		// Skip stop_lock when called from the worker thread: another thread holding stop_lock may be waiting for this
		// worker to settle a sweep, and this thread cannot wait on itself. Cancel every active slot directly.
		for (uint32_t i = 0; i < s->capacity; ++i)
		{
			web_async_slot* const slot = &s->slots[i];
			sys_mutex_lock_exclusive(&s->lock);
			const bool active = slot->state != WEB_SLOT_FREE;
			const uint64_t id = slot->id;
			if (active)
			{
				sys_atomic_store_u32(&slot->cancelled, 1);
			}
			sys_mutex_unlock_exclusive(&s->lock);
			if (active)
			{
				web_backend_cancel(s, slot, id);
			}
		}
		web_backend_wake(s);
		return;
	}

	sys_mutex_lock_exclusive(&s->stop_lock);

	// Every request in flight is marked cancelled and swept, and the stop waits for each to be let go. Requests started
	// after this sweep are not waited for.
	sys_mutex_lock_exclusive(&s->lock);
	uint32_t swept = 0;
	for (uint32_t i = 0; i < s->capacity; ++i)
	{
		web_async_slot* slot = &s->slots[i];
		if (slot->state == WEB_SLOT_FREE || slot->swept)
		{
			continue;
		}
		slot->swept = true;
		sys_atomic_store_u32(&slot->cancelled, 1);
		s->sweep[swept++] = slot->id;
	}
	s->sweep_pending += swept;
	sys_mutex_unlock_exclusive(&s->lock);

	// The backend is told outside the lock, since it may wait on its own threads, which call back into the session.
	for (uint32_t i = 0; i < swept; ++i)
	{
		web_async_slot* slot = slot_of(s, s->sweep[i]);
		if (slot != NULL)
		{
			web_backend_cancel(s, slot, s->sweep[i]);
		}
	}
	web_backend_wake(s);

	for (;;)
	{
		sys_mutex_lock_exclusive(&s->lock);
		const bool settled = s->sweep_pending == 0;
		sys_mutex_unlock_exclusive(&s->lock);
		if (settled)
		{
			break;
		}
		sys_event_wait(&s->settled, SYS_WAIT_INFINITE);
	}

	sys_mutex_unlock_exclusive(&s->stop_lock);
}

void web_async_session_fini(web_async_session* s)
{
	if (s == NULL)
	{
		return;
	}
	LD_CHECK(!on_worker(s));

	sys_mutex_lock_exclusive(&s->lock);
	s->closing = true;
	sys_mutex_unlock_exclusive(&s->lock);

	web_async_stop(s);

	sys_mutex_lock_exclusive(&s->lock);
	s->quitting = true;
	sys_mutex_unlock_exclusive(&s->lock);
	web_backend_wake(s);
	sys_thread_join(&s->thread);

	web_backend_session_close(s);
	sys_event_destroy(&s->wake);
	sys_event_destroy(&s->settled);
}

void web_async_session_destroy(web_async_session* s, const dd_allocator* alloc)
{
	if (s == NULL)
	{
		return;
	}
	LD_CHECK(alloc != NULL);
	const size_t size = s->self_size;
	web_async_session_fini(s);
	dd_free(alloc, s, size);
}

// ---- Requests -----------------------------------------------------------------------------------------------------

// Copies what a request needs into its slot's arena, and checks it: the URL, the headers, and the limits it sets.
static dd_status fill_request(web_async_slot* slot, const dd_string url, const web_request* options, dd_error* error)
{
	dd_arena* const arena = &slot->arena;
	const dd_string copy = dd_arena_string(arena, url);
	if (copy.p == NULL && url.len != 0)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the request URL");
	}

	slot->is_data = web_is_data_url(copy);
	slot->invalid = false;
	if (slot->is_data)
	{
		slot->url.url = copy;
	}
	else
	{
		const dd_status status = web_url_parse(copy, arena, &slot->url);
		if (status == DD_INVALID_ARGUMENT)
		{
			slot->url.url = copy;
			slot->invalid = true;
		}
		else if (status != DD_OK)
		{
			return web_fail(error, status, "the request URL could not be prepared");
		}
	}

	const dd_status status = web_request_headers(options, arena, &slot->headers);
	if (status != DD_OK)
	{
		return web_fail(error, status, "the request's headers could not be prepared");
	}
	if (slot->headers.p == NULL)
	{
		slot->headers = dd_string_cstr("");
	}

	slot->timeout_ms = web_request_timeout(options);
	slot->total_deadline_ns = web_total_deadline(web_now_ns(), options);
	slot->max_response_bytes = options->max_response_bytes;
	slot->max_header_bytes = options->max_header_bytes;
	slot->no_redirects = options->no_redirects;
	return DD_OK;
}

dd_status web_async_get(web_async_session* s, const dd_string url, const web_request* options,
                        const web_async_callbacks* callbacks, uint64_t* id, dd_error* error)
{
	if (s == NULL || options == NULL || id == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no session, request or id");
	}
	if (options->verb != WEB_GET || options->body.len != 0 || options->path.len != 0 || options->query.len != 0 ||
	    options->sink.write != NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "an asynchronous request is a GET of a whole URL");
	}

	// A free slot is reserved under the lock, and filled outside it while nothing else may touch it.
	sys_mutex_lock_exclusive(&s->lock);
	if (s->closing)
	{
		sys_mutex_unlock_exclusive(&s->lock);
		return web_fail(error, DD_CANCELLED, "the session is closing");
	}
	uint32_t index = s->capacity;
	for (uint32_t i = 0; i < s->capacity && index == s->capacity; ++i)
	{
		if (s->slots[i].state == WEB_SLOT_FREE)
		{
			index = i;
		}
	}
	if (index == s->capacity)
	{
		sys_mutex_unlock_exclusive(&s->lock);
		return web_fail(error, DD_LIMIT, "the session has no room for another request");
	}
	if (++s->generation == 0)
	{
		s->generation = 1;
	}
	web_async_slot* const slot = &s->slots[index];
	slot->state = WEB_SLOT_RESERVED;
	slot->id = make_id(s->generation, index);
	++s->active;
	if (index >= s->span)
	{
		s->span = index + 1;
	}
	const uint64_t new_id = slot->id;
	sys_mutex_unlock_exclusive(&s->lock);

	dd_arena_init_growable(&slot->arena, slot->session->alloc, WEB_SLOT_ARENA_CHUNK);
	slot->callbacks = callbacks != NULL ? *callbacks : (web_async_callbacks){0};
	const dd_status status = fill_request(slot, url, options, error);
	if (status != DD_OK)
	{
		web_async_release(slot);
		return status;
	}

	sys_mutex_lock_exclusive(&s->lock);
	*id = new_id;
	slot->state = WEB_SLOT_QUEUED;
	++s->queued;
	sys_mutex_unlock_exclusive(&s->lock);
	web_backend_wake(s);

	return DD_OK;
}

void web_async_cancel(web_async_session* s, const uint64_t id)
{
	if (s == NULL || id == 0)
	{
		return;
	}

	sys_mutex_lock_exclusive(&s->lock);
	web_async_slot* const slot = slot_of(s, id);
	const bool named = slot != NULL && slot->state != WEB_SLOT_FREE && slot->id == id;
	const bool running = named && slot->state == WEB_SLOT_RUNNING;
	if (named)
	{
		sys_atomic_store_u32(&slot->cancelled, 1);
	}
	sys_mutex_unlock_exclusive(&s->lock);

	if (!named)
	{
		return;
	}
	if (running)
	{
		web_backend_cancel(s, slot, id);
	}
	web_backend_wake(s);
}
