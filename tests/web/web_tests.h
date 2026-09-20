// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the web suites share. The scripted HTTP server on 127.0.0.1 they talk to, so that nothing leaves the
// machine, and the sockets it is built on, a fenced file per system; the allocator the test shares with the server's
// and the session's threads; the helpers for hosts, sends, URLs and the files a test makes in the run's own folder
// (tests/sys/sys_test_temp.h); and what differs by system, a fenced file each.

#ifndef LIBDESKTOP_TESTS_WEB_TESTS_H
#define LIBDESKTOP_TESTS_WEB_TESTS_H

#include "dd_test.h"
#include "libdesktop/sys.h"
#include "libdesktop/web.h"
#include "sys/sys_test_temp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern const dd_test_suite web_client_suite;
extern const dd_test_suite web_async_suite;
extern const dd_test_suite web_crash_suite;
extern const dd_test_suite web_download_suite;
extern const dd_test_suite web_platform_suite;

// ---- The test's allocator, shared with other threads ---------------------------------------------------------------

// The test's tally behind a lock, so that a session's worker, WinHTTP's threads and the server's allocate through it
// beside the test itself, and what they leave live fails the test. Every web test allocates through it, except a call
// dd_test_refuse_each makes, which takes the tally itself and must run on the test's thread alone.
const dd_allocator* web_t_alloc(dd_test* t);

// ---- The scripted server -------------------------------------------------------------------------------------------

enum
{
	WEB_SERVER_MAX_PIECES = 4,
	WEB_SERVER_HEAD_BYTES = 1024
};

// A request as the server read it: views of the server's own copy, valid until the server stops. head is its header
// lines, each ending CRLF; target is the request line's, its query included.
typedef struct web_server_request
{
	dd_string method;
	dd_string target;
	dd_string head;
	dd_view_u8 body;
} web_server_request;

// A write of an answer, sent after delay_ms, which a stopping server cuts short.
typedef struct web_server_piece
{
	dd_view_u8 bytes;
	uint32_t delay_ms;
} web_server_piece;

// An answer: its pieces, in order. Their bytes must outlive the server - static text, the route's own, or the request's
// - except a status line and headers web_server_answer makes in head.
typedef struct web_server_reply
{
	web_server_piece pieces[WEB_SERVER_MAX_PIECES];
	size_t count;
	uint8_t head[WEB_SERVER_HEAD_BYTES];
} web_server_reply;

// A route answers a request by filling reply, on the connection's thread.
typedef void web_server_route_fn(void* ctx, const web_server_request* request, web_server_reply* reply);

typedef struct web_server web_server;

// Starts a server on 127.0.0.1 and an ephemeral port: null, with the test failed, when it cannot listen.
web_server* web_server_start(dd_test* t);
// Cuts every answer short, waits for every connection's thread, and frees the server. Null is ignored.
void web_server_stop(web_server* s);
uint16_t web_server_port(const web_server* s);
// A path is matched without its query, and one nothing answers is a 404. Routes are set before requests are made; ctx
// must outlive the server.
void web_server_route(web_server* s, const char* path, web_server_route_fn* fn, void* ctx);
// The requests read so far, in the order they arrived, and each of them.
size_t web_server_request_count(web_server* s);
web_server_request web_server_request_at(web_server* s, size_t index);
// The body of the index-th POST the server took, or empty where it took fewer.
dd_view_u8 web_server_post_at(web_server* s, size_t index);
// The value of the first header named name, without regard to ASCII case; empty where there is none.
dd_string web_server_header(const web_server_request* request, const char* name);

// A whole answer: the status line, extra_headers as complete lines (null for none), Content-Length and Connection:
// close, then body.
void web_server_answer(web_server_reply* reply, int32_t status, dd_view_u8 body, const char* extra_headers);
// A piece of bytes, sent after delay_ms.
void web_server_piece_add(web_server_reply* reply, dd_view_u8 bytes, uint32_t delay_ms);

// A route that answers a whole response: status, read atomically so that a test may change it between requests; the
// body as text, or bytes where text is null; and extra header lines, or null.
typedef struct web_server_canned
{
	uint32_t status;
	const char* text;
	dd_view_u8 bytes;
	const char* headers;
} web_server_canned;

void web_server_canned_route(void* ctx, const web_server_request* request, web_server_reply* reply);

// A route that writes text pieces as they are, each after its delay: a response cut short, stalled or announced wrong.
typedef struct web_server_step
{
	const char* text;
	uint32_t delay_ms;
} web_server_step;

typedef struct web_server_script
{
	web_server_step steps[WEB_SERVER_MAX_PIECES];
	size_t count;
} web_server_script;

void web_server_scripted_route(void* ctx, const web_server_request* request, web_server_reply* reply);
// Routes that answer 200 with the request's body, and with its target.
void web_server_echo_body_route(void* ctx, const web_server_request* request, web_server_reply* reply);
void web_server_echo_target_route(void* ctx, const web_server_request* request, web_server_reply* reply);

// A port nothing listens on: one a listener was made on and closed.
uint16_t web_server_closed_port(void);

// ---- The sockets, a fenced file per system -------------------------------------------------------------------------

typedef intptr_t web_socket;
static const web_socket WEB_NO_SOCKET = -1;

// Readies the system's sockets, once: false when they cannot be. Called on the test's thread.
bool web_socket_start(void);
// A listener on 127.0.0.1 and an ephemeral port, its number in *port.
web_socket web_socket_listen(uint16_t* port);
// A connection to 127.0.0.1 on port.
web_socket web_socket_connect(uint16_t port);
web_socket web_socket_accept(web_socket listener);
// Ends what the socket sends and receives, which wakes a thread blocked on it; close then releases it.
void web_socket_stop(web_socket s);
void web_socket_close(web_socket s);
// A receive waits no longer than ms.
void web_socket_timeout(web_socket s, uint32_t ms);
// The bytes received or sent; 0 or less at the end, on a timeout or on a failure.
int64_t web_socket_receive(web_socket s, dd_slice_u8 out);
int64_t web_socket_send(web_socket s, dd_view_u8 bytes);

// ---- Helpers -------------------------------------------------------------------------------------------------------

bool web_t_is(dd_string text, const char* expected);
bool web_t_contains(dd_view_u8 haystack, const char* needle);
bool web_t_ends_with(dd_string text, dd_string end);
dd_view_u8 web_t_text(const char* text);

enum
{
	WEB_T_URL_BYTES = 96
};

// "http://127.0.0.1:<port><path>", NUL-terminated in out, which it answers.
const char* web_t_url(char out[WEB_T_URL_BYTES], uint16_t port, const char* path);

// A host for 127.0.0.1 on port, plain http, from web_t_alloc: null, with the test failed, when it cannot be made. Gone
// with web_t_host_done.
web_host* web_t_host(dd_test* t, uint16_t port, const char* user_agent);
void web_t_host_done(dd_test* t, web_host* host);

// What a send or a fetch answered, through a scratch and a pack from web_t_alloc. The response goes back with
// web_t_done.
typedef struct web_t_sent
{
	dd_status status;
	dd_error error;
	const web_response* response;
	bool allocated;
} web_t_sent;

web_t_sent web_t_send(dd_test* t, web_host* host, const web_request* request);
web_t_sent web_t_fetch(dd_test* t, dd_string url, const web_request* request);
void web_t_done(dd_test* t, web_t_sent* sent);
// What the request answered, its response given back at once.
dd_status web_t_send_status(dd_test* t, web_host* host, const web_request* request);

// The milliseconds since an instant of sys_monotonic_ns.
uint64_t web_t_ms_since(uint64_t started_ns);

// A new, empty folder of the test's own in the run's folder, NUL-terminated in storage; empty, with the test failed,
// when it cannot be made.
dd_string web_t_folder(dd_test* t, const char* name, dd_slice_u8 storage);
// folder and name joined, NUL-terminated in storage; empty when it does not fit.
dd_string web_t_join(dd_string folder, const char* name, dd_slice_u8 storage);
// Writes bytes as the whole file at path; false, with the test failed, when it cannot.
bool web_t_write(dd_test* t, dd_string path, dd_view_u8 bytes);
bool web_t_exists(dd_string path);
// The file at path read into out: its length, or SIZE_MAX when it cannot be read or does not fit.
size_t web_t_read(dd_string path, dd_slice_u8 out);
// The entries of folder, or SIZE_MAX when it cannot be listed.
size_t web_t_entries(dd_test* t, dd_string folder);
// Whether the environment variable name is set to something.
bool web_t_env_set(const char* name);
// The value of the environment variable name, NUL-terminated in storage; empty where it is not set or does not fit.
dd_string web_t_env(const char* name, dd_slice_u8 storage);

// ---- Downloads -----------------------------------------------------------------------------------------------------

// A download of file from the local server on port into folder, held to signer: the strings must outlive it.
web_download web_t_download_from(uint16_t port, const char* file, dd_string folder, const char* signer);

// What a download answered: its status and error, and the path it put the file at, NUL-terminated.
typedef struct web_t_downloaded
{
	dd_status status;
	dd_error error;
	char path[1024];
	size_t path_len;
} web_t_downloaded;

web_t_downloaded web_t_run_download(dd_test* t, const web_download* download);
// The SHA-256 of bytes, as sha256sum writes it: 64 lower-case hex digits, NUL-terminated in out.
void web_t_sha256_hex(dd_view_u8 bytes, char out[65]);

// ---- What differs by system, a fenced file per system --------------------------------------------------------------

bool web_t_prepare_crash_locks(dd_test* t);

// What a verified download is held to here, and what the test serves: the bytes of a sample its publisher signs, or
// serves a digest for, in a block from web_t_alloc the caller gives back with dd_free (false, with the test skipped,
// where the system has no sample); the name it is downloaded as; the signer it must name; and whether a digest is
// served beside it.
bool web_t_sample(dd_test* t, dd_slice_u8* bytes);
const char* web_t_sample_name(void);
const char* web_t_sample_signer(void);
bool web_t_serves_digest(void);
// Whether each network operation carries its own deadline, as WinHTTP's does, so that a consumer slower than a
// request's timeout does not time it out.
bool web_t_times_each_operation(void);
// The folder the system keeps the caches of an application named name, with stem, in: the updates folder's parent,
// NUL-terminated in storage, from the environment as the system's documentation names it; empty where it cannot say.
dd_string web_t_cache_root(dd_string name, dd_string stem, dd_slice_u8 storage);

#endif
