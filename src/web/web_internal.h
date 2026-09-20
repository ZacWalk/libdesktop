// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what web's C files share and the backends fill in: the host and session blocks, one transfer's draft, the
// growing buffers drafts are built in, and the functions each backend (web_winhttp.c or web_libcurl.c) provides.
// Nothing here is public. The portable files never call the network, and the backends never parse what the caller sent.

#ifndef LIBDESKTOP_WEB_INTERNAL_H
#define LIBDESKTOP_WEB_INTERNAL_H

#include "libdesktop/web.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The timeout an operation takes when its request names none; the most requests a session holds; the bytes of libcurl's
// error text; and the native handles a host, a slot and a session keep.
enum
{
	WEB_DEFAULT_TIMEOUT_MS = 30000,
	WEB_MAX_SESSION_REQUESTS = 1024,
	WEB_ERROR_BYTES = 256,
	WEB_HOST_NATIVE = 8,
	WEB_SLOT_NATIVE = 4,
	WEB_SESSION_NATIVE = 2
};

// The User-Agent a host or session sends when its config names none.
static const char WEB_DEFAULT_USER_AGENT[] = "libdesktop/1.0";

struct ifaddrs;

// A list of params, from an array the caller keeps.
static inline web_param_list web_params(const web_param* p, const size_t len)
{
	web_param_list list;
	list.p = p;
	list.len = len;
	return list;
}

// ---- Errors and time ----------------------------------------------------------------------------------------------

// Writes status and text into error where it is not null, and answers status.
dd_status web_fail(dd_error* error, dd_status status, const char* text);
// The monotonic clock, in nanoseconds.
uint64_t web_now_ns(void);

// ---- Text and growing buffers -------------------------------------------------------------------------------------

// ASCII case-insensitive comparisons: whether text begins with prefix, and whether two texts are the same.
bool web_ieq_prefix(dd_string text, const char* prefix);
bool web_ieq(dd_string a, dd_string b);

// Bytes built up in an arena. Growth takes the newest allocation in place where the arena can, and otherwise copies it;
// the old copy stays in the arena until it is restored. status is DD_NO_MEMORY once a growth was refused.
typedef struct web_buf
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
	dd_status status;
} web_buf;

void web_buf_init(web_buf* b, dd_arena* arena);
dd_status web_buf_put(web_buf* b, dd_view_u8 bytes);
dd_status web_buf_put_string(web_buf* b, dd_string text);
dd_status web_buf_put_byte(web_buf* b, uint8_t c);
// Finishes b by appending a NUL terminator not counted in out->len so the string may be handed to the system.
dd_status web_buf_finish(web_buf* b, dd_string* out);

// ---- Hosts --------------------------------------------------------------------------------------------------------

struct web_host
{
	dd_string name;
	dd_string user_agent;
	uint16_t port;
	bool plain_http;
	// The name is this machine's, which no proxy is asked for.
	bool loopback;
	// Guards idle. Threads sharing the host take an idle handle for a transfer and give it back.
	sys_mutex lock;
	uint32_t idle;
	// WinHTTP: the session and the connection. libcurl: idle {easy, multi} handle pairs, idle of them in use.
	void* native[WEB_HOST_NATIVE];
	// The bytes of the host's block, which web_host_destroy gives back.
	size_t self_size;
};

// ---- Requests -----------------------------------------------------------------------------------------------------

// A URL taken apart: the scheme's TLS choice, the host and port, and the path and query a request line carries.
typedef struct web_url
{
	bool secure;
	dd_string host;
	uint16_t port;
	dd_string target;
	// The whole URL as libcurl is given it: the scheme, the authority and the target.
	dd_string url;
} web_url;

// Reads an http or https URL with a host. Anything else is DD_INVALID_ARGUMENT.
dd_status web_url_parse(dd_string url, dd_arena* arena, web_url* out);
// Whether url begins data:, whatever the case of its letters.
bool web_is_data_url(dd_string url);
// A data: URL decoded into arena: its media type and its bytes, as web_data_url_parse reads them.
dd_status web_data_url_decode(dd_string url, dd_arena* arena, web_data_url* out);
// The URL a host's request goes to for target, for a backend that is not given the one it reached.
dd_status web_host_url(const web_host* host, dd_string target, dd_arena* arena, dd_string* out);
// The request's headers, the request's path and query, validated, as the transfers send them.
dd_status web_request_target(const web_request* request, dd_arena* arena, dd_string* target);
// The request's headers as CRLF lines, validated against the body. A Content-Length that is the body's is left out,
// because the transport sends its own.
dd_status web_request_headers(const web_request* request, dd_arena* arena, dd_string* lines);
// A nonempty decimal value that fits in 64 bits.
bool web_parse_decimal_u64(dd_string text, uint64_t* out);
// The host name and port a host can be connected to, validated.
dd_status web_host_check(dd_string name, uint16_t port);
// Whether a host name is this machine's, which no proxy is asked for.
bool web_is_loopback(dd_string name);
// The milliseconds an operation may take for request: its own, or the default.
uint32_t web_request_timeout(const web_request* request);
// The moment a request that started at started_ns gives up as a whole, from its total_timeout_ms; zero where it sets
// none.
uint64_t web_total_deadline(uint64_t started_ns, const web_request* request);
// The earlier of an operation's deadline and a request's total one, where the total one is zero for none.
uint64_t web_within_total(uint64_t deadline_ns, uint64_t total_ns);

// ---- One synchronous transfer -------------------------------------------------------------------------------------

// What a sync backend is given and fills in. The portable side validates the request, builds the target and the header
// lines, and packs the answer; the backend moves the bytes through web_xfer_header and web_xfer_body, and sets url to
// the URL the response came from, in memory that lasts the call.
typedef struct web_xfer
{
	const web_request* request;
	dd_arena* arena;
	dd_string target;
	// The request's header lines, each "name: value" and CRLF, for the backend to send as they are.
	dd_string headers;
	dd_view_u8 body;
	dd_string url;
	web_buf response_headers;
	web_buf response_body;
	int32_t status;
	uint64_t received;
	uint64_t started_ns;
	uint64_t headers_ns;
	// What a limit or the sink refused, which the backend reports as its failure.
	dd_status failure;
} web_xfer;

// Hands over a piece of the response's headers: a line, or the whole block. A line that starts a block resets the block
// first, so a redirect's headers are not the response's. DD_LIMIT when max_header_bytes is passed.
dd_status web_xfer_header(web_xfer* x, dd_view_u8 bytes);
// Hands over a piece of the body. DD_LIMIT past max_response_bytes; the sink's status when it refuses a piece.
dd_status web_xfer_body(web_xfer* x, dd_view_u8 bytes);

// ---- Async sessions -----------------------------------------------------------------------------------------------

typedef enum web_slot_state
{
	WEB_SLOT_FREE,
	WEB_SLOT_RESERVED,
	WEB_SLOT_QUEUED,
	WEB_SLOT_RUNNING,
} web_slot_state;

// One request in a session. Its copies, and its read buffer, live in arena and are freed when it is released.
typedef struct web_async_slot
{
	struct web_async_session* session;
	uint64_t id;
	// Guarded by the session's lock.
	uint32_t state;
	bool swept;
	// Atomic: set once the request is cancelled, or swept by a stop. No callback starts after it is seen.
	uint32_t cancelled;
	web_async_callbacks callbacks;
	dd_arena arena;
	web_url url;
	bool is_data;
	bool invalid;
	dd_string headers;
	uint32_t timeout_ms;
	// The moment the operation in flight gives up, from its timeout and the total: zero where no operation is in flight.
	uint64_t deadline_ns;
	// The moment the whole request gives up, from total_timeout_ms; zero where it sets none.
	uint64_t total_deadline_ns;
	// WinHTTP: callbacks using the request handle, and whether the worker skipped the slot while one ran, guarded by
	// the session's lock.
	uint32_t callback_depth;
	bool wake_needed;
	size_t max_response_bytes;
	size_t max_header_bytes;
	bool no_redirects;
	// The transport's own state for the request: the easy handle, and the header list it is given, freed with it.
	void* native[WEB_SLOT_NATIVE];
	// The response's headers, as they arrive: the status line's status, Content-Type and Content-Length, and whether a
	// Location was named, which marks a redirect that is not the response.
	int32_t status;
	dd_string content_type;
	dd_string content_range;
	uint64_t content_length;
	bool has_length;
	bool bad_length;
	bool transfer_encoded;
	bool content_encoded;
	bool has_range;
	bool names_location;
	bool headers_sent;
	// The bytes of the current block of headers, and of the body, against the limits the request set.
	size_t header_bytes;
	uint64_t received;
	// Set once an error has been delivered, so the transfer's own failure is not delivered again.
	bool reported;
	// libcurl's error buffer, which it writes into. Its address is the slot's, which does not move.
	char error[WEB_ERROR_BYTES];
} web_async_slot;

struct web_async_session
{
	// Guards the slots' states and ids, and the counts and flags below. Never held while a callback runs or a backend
	// call is made.
	sys_mutex lock;
	// Serialises stops: one sweep is waited for at a time.
	sys_mutex stop_lock;
	// The Windows backend's wake-up: set to wake the worker, which waits on it. libcurl wakes its own poll instead.
	sys_event wake;
	// Set by the worker when a sweep has been let go, and waited for by the stop that made it.
	sys_event settled;
	sys_thread thread;
	// The worker thread's id, stored once it runs; atomic, since a stop reads it from other threads.
	uintptr_t worker;
	uint32_t capacity;
	// Every slot at or past this index is free: slots are taken lowest first, so the worker's passes stop here, and
	// their cost follows the requests in flight rather than the capacity.
	uint32_t span;
	uint32_t active;
	uint32_t queued;
	uint32_t sweep_pending;
	uint32_t generation;
	// WinHTTP: the monotonic time the worker's wait ends at, guarded by lock.
	uint64_t wake_at_ns;
	bool quitting;
	bool closing;
	dd_string user_agent;
	web_async_slot* slots;
	uint64_t* sweep;
	// libcurl: the multi handle. WinHTTP: the session.
	void* native[WEB_SESSION_NATIVE];
	// What each request's copies grow through while it is in flight, and the bytes of the session's block.
	const dd_allocator* alloc;
	size_t self_size;
};

// Whether the request in slot has been cancelled, or swept by a stop.
bool web_async_is_cancelled(web_async_slot* slot);
// Delivers the response's URL, then its headers. Nothing is delivered once the request is cancelled.
void web_async_report_headers(web_async_slot* slot, int32_t status, dd_string content_type, uint64_t length,
                              dd_string content_range, dd_string url);
void web_async_report_data(web_async_slot* slot, dd_view_u8 bytes);
void web_async_report_complete(web_async_slot* slot);
void web_async_report_error(web_async_slot* slot, dd_string message);
// Lets go of a request whose transfer is over: no callback is made for it afterwards.
void web_async_release(web_async_slot* slot);

// ---- Backends -----------------------------------------------------------------------------------------------------

// The sync transfer's backend, in web_winhttp.c or web_libcurl.c. Returns DD_OK when the transfer ran to its end, with
// x->url set. Otherwise it returns x->failure where a callback refused, and DD_IO with error otherwise.
dd_status web_backend_transfer(web_host* host, web_xfer* x, dd_error* error);
// The host's native handles: made without the network, and released.
dd_status web_backend_host_open(web_host* host, dd_error* error);
void web_backend_host_close(web_host* host);

// The async session's backend. open and close run on the caller's thread, around the worker. start runs on the worker,
// with the slot already RUNNING, and begins its transfer: DD_OK means it is in flight, and the backend reports through
// web_async_report_* and releases the slot when it is over; otherwise the slot is failed and released by the caller.
// cancel may run on any thread, for a slot the id still names; wake may run on any thread; pump runs on the worker,
// moves transfers on and waits up to wait_ms for something to do.
dd_status web_backend_session_open(web_async_session* session, dd_error* error);
void web_backend_session_close(web_async_session* session);
dd_status web_backend_start(web_async_session* session, web_async_slot* slot);
void web_backend_cancel(web_async_session* session, web_async_slot* slot, uint64_t id);
void web_backend_wake(web_async_session* session);
void web_backend_pump(web_async_session* session, uint32_t wait_ms);

// Whether the system reports a way out, on the POSIX systems: the kernel's interface list, read at once.
bool web_backend_is_online(void);
// Whether any interface in a list of them is a way out, which the online check asks of the kernel's list.
bool web_has_online_interface(const struct ifaddrs* interfaces);

// ---- A download's platform part -----------------------------------------------------------------------------------

// Whether a download is held to a SHA-256 its publisher serves beside it (true), or to the file's Authenticode
// signature.
bool web_download_needs_digest(void);
// The separator between a folder and a name in it.
char web_path_separator(void);
// The folder a POSIX system keeps an application's caches in, written into arena: web_cache_root_linux.c and
// web_cache_root_macos.c.
dd_status web_cache_root(dd_arena* arena, dd_string* root, dd_error* error);
// The updates folder of the application, for this platform, written into arena. It is not made here.
dd_status web_platform_updates_folder(const sys_app* app, dd_arena* arena, dd_string* folder, dd_error* error);
// Whether the file at path, read through file, which is open on it for reading, is signed by expected_signer and the
// signature verifies; otherwise DD_IO, with error saying why.
dd_status web_download_check_signature(dd_string path, const sys_file* file, dd_string expected_signer, dd_arena* arena,
                                       dd_error* error);

#endif
