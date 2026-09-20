// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: web's asynchronous session. GETs are made in the background and answered through callbacks the caller owns:
// the URL the response came from, its headers, each piece of its body, then complete or error. The callbacks run on the
// session's worker thread, and on WinHTTP's threads for a network transfer on Windows; they never run on the caller's
// thread from web_async_get, and never into a user interface, so a window application posts what they carry to its own
// mailbox. C17 that also compiles as C++.

#ifndef LIBDESKTOP_WEB_ASYNC_H
#define LIBDESKTOP_WEB_ASYNC_H

#include "libdesktop/base.h"
#include "libdesktop/web/client.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Each may be null. Callbacks of one request never overlap, and come in this order: url once, then headers once, then
// data for each piece of the body, then complete; or error, alone or after any of those; and released last, always. A
// request that cannot be made, or a transfer that fails, is error. The arguments are valid for the call only.
typedef struct web_async_callbacks
{
	void* ctx;
	// The URL the response came from, once, before headers: the one asked for, or where its redirects led.
	void (*url)(void* ctx, dd_string url);
	// content_range is the Content-Range value, empty when absent or ambiguous.
	void (*headers)(void* ctx, int32_t status, dd_string content_type, uint64_t content_length,
	                dd_string content_range);
	void (*data)(void* ctx, dd_view_u8 bytes);
	void (*complete)(void* ctx);
	void (*error)(void* ctx, dd_string message);
	// Once for every request web_async_get started, however it ended - completed, failed or cancelled - after its other
	// callbacks have returned and before web_async_stop or web_async_session_fini returns: nothing of the session uses
	// ctx after it, so a cancelled request's ctx is freed here. It runs on a session thread, as the others do, and must
	// not call web_async_stop or web_async_session_fini.
	void (*released)(void* ctx);
} web_async_callbacks;

// A session: one worker thread and the requests in flight, at most the number it was made for. An instance (dd's
// docs/memory.md): one block of web_async_session_size bytes, the caller's or from create, which holds every slot.
typedef struct web_async_session web_async_session;

// What a session is made with.
typedef struct web_async_config
{
	// Sent as the User-Agent unless a request's headers name another. Empty is "libdesktop/1.0".
	dd_string user_agent;
	// The most requests in flight at once, from 1 to 1024.
	uint32_t requests;
	// What each request's copies - its URL, its headers, a data: URL's bytes - grow through while it is in flight, in
	// chunks given back when it ends. It must outlive the session.
	const dd_allocator* alloc;
} web_async_config;

// The bytes of a session's block; zero where config cannot make one.
size_t web_async_session_size(const web_async_config* config);
// Makes a session in block, which must be aligned to 8, hold web_async_session_size bytes and outlive the session, and
// starts its worker: DD_TOO_SMALL when the block is shorter, DD_INVALID_ARGUMENT for a config that cannot make one. On
// failure nothing is held and *out is untouched.
dd_status web_async_session_init(dd_slice_u8 block, const web_async_config* config, web_async_session** out,
                                 dd_error* error);
// The same in a block from alloc, which goes back with web_async_session_destroy.
dd_status web_async_session_create(const web_async_config* config, const dd_allocator* alloc, web_async_session** out,
                                   dd_error* error);

// Stops every request, waits for the worker to finish with them, and releases what the session holds; the block stays
// the caller's. Not to be called from one of the session's callbacks, which the worker is in. Null is ignored.
void web_async_session_fini(web_async_session* session);
// web_async_session_fini, then gives the block back to alloc, the allocator create took it from. Null is ignored.
void web_async_session_destroy(web_async_session* session, const dd_allocator* alloc);

// Starts a GET of url with the options of request: its headers and its limits and timeouts, all as web_send reads them,
// but with the URL in url, and with no path, query, body or sink. *id names the request for web_async_cancel. A request
// whose options cannot be carried is DD_INVALID_ARGUMENT and nothing starts; a URL that is not an http or https one
// with a host, or a data: URL that cannot be read, is reported through error. Callbacks are copied, and url and the
// headers are copied before the call returns. DD_LIMIT answers when the session has no room for another request.
dd_status web_async_get(web_async_session* session, dd_string url, const web_request* options,
                        const web_async_callbacks* callbacks, uint64_t* id, dd_error* error);

// Cancels the request id names. No callback but released starts after this returns, except one the session was already
// entering as it was called, and the transfer is dropped; one running or being entered may still finish, so the
// request's ctx is freed in released. An id that no longer names a request does nothing.
void web_async_cancel(web_async_session* session, uint64_t id);

// Cancels every request in flight and returns once none of their callbacks is running or still to come. A callback must
// not call it: on Windows the callbacks run on WinHTTP's threads, which the wait needs free to finish the requests, and
// on the worker's thread it only cancels. The session makes requests again afterwards.
void web_async_stop(web_async_session* session);

#ifdef __cplusplus
}
#endif

#endif
