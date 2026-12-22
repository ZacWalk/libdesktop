// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: web's synchronous client. A request is a descriptor by value, a host is the place it is sent to - an
// instance in a block of the caller's or from the caller's allocator - and a response is a packed result (dd.h's
// dd_pack) holding its status, headers, URL, body and timing. A body is kept whole in the response; or streamed, a
// piece at a time, through a sink the caller fills; or, where its length is known, written into the caller's buffer
// through web_sink_into. Also here: a whole URL fetched, data: URLs read without the network, multipart form bodies,
// and whether the machine is online. The network is WinHTTP's on Windows and libcurl's elsewhere; this header is the
// same on both. Nothing here allocates but through the caller's allocator or arena. C17 that also compiles as C++.

#ifndef LIBDESKTOP_WEB_CLIENT_H
#define LIBDESKTOP_WEB_CLIENT_H

#include "libdesktop/base.h"
#include "libdesktop/sys/transfer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum web_verb
{
	WEB_GET = 0,
	WEB_POST,
} web_verb;

// A name and a value: a query parameter, a header or a form field.
typedef struct web_param
{
	dd_string name;
	dd_string value;
} web_param;

typedef struct web_param_list
{
	const web_param* p;
	size_t len;
} web_param_list;

// Where a response's body goes instead of the response. write is called with each piece in order, and a status other
// than DD_OK fails the transfer with that status. finish is called once, after the transfer, with complete true where
// the body arrived whole and false where the transfer failed; a file sink removes what it wrote then, and makes the
// file when complete and nothing was written. A sink without write is no sink.
typedef struct web_sink
{
	void* ctx;
	dd_status (*write)(void* ctx, dd_view_u8 bytes);
	void (*finish)(void* ctx, bool complete);
} web_sink;

// A body written into the caller's buffer, for a body whose length is known: buffer is where it goes, from its start,
// and len the bytes written so far. A body longer than the buffer fails the transfer with DD_TOO_SMALL, the bytes that
// fitted written and len counting them.
typedef struct web_buffer_sink
{
	dd_slice_u8 buffer;
	size_t len;
} web_buffer_sink;

// The sink that writes a body into into->buffer, which must outlive the transfer. Writes into->len.
web_sink web_sink_into(web_buffer_sink* into);

// Where what is done is written, one line at a time. Zero writes nothing.
typedef struct web_log
{
	void* ctx;
	void (*write)(void* ctx, dd_string line);
} web_log;

// A request, by value. Zeroed, it is a GET with the host's timeouts, no limits and the body kept in the response.
typedef struct web_request
{
	web_verb verb;
	// The path, "/hello?x=1" or "/hello": one without its leading slash is sent with one.
	dd_string path;
	// Percent-encoded and added to the path, after any query it already has.
	web_param_list query;
	// Sent as given, except that a Content-Length is checked against the body and not sent: the transport counts it.
	// A Transfer-Encoding is refused, as is a name that is not a token or a value with a control character.
	web_param_list headers;
	// A POST's body, sent as it is. A GET has none.
	dd_view_u8 body;
	// Redirects are followed, up to ten, unless this is set.
	bool no_redirects;
	// A body, or the headers of a response, larger than these fails the transfer with DD_LIMIT. Zero is no limit.
	size_t max_response_bytes;
	size_t max_header_bytes;
	// Each network operation, connecting included, gives up after this many milliseconds. Zero keeps the host's 30
	// seconds.
	uint32_t timeout_ms;
	// The whole request - connecting, sending, redirects and the whole response - gives up after this many milliseconds
	// however steadily it moves, as a stalled operation does: so a server that trickles its answer cannot hold the
	// caller's thread. It is counted from web_send, or from web_async_get. Zero sets no bound but timeout_ms's.
	uint32_t total_timeout_ms;
	web_sink sink;
	// Null: the transfer cannot be cancelled. A cancel requested while the request is made ends its transfer between
	// pieces, wherever it waits: the request fails with DD_IO, and sys_cancel_requested says why. The asynchronous
	// session ignores this, cancelling by id instead.
	const sys_cancel* cancel;
} web_request;

// The place a host is connected to. name is a host name or an address, with no scheme, port, user or path.
typedef struct web_host_config
{
	dd_string name;
	// Sent as the User-Agent unless a request's headers name another. Empty is "libdesktop/1.0".
	dd_string user_agent;
	// Zero is the scheme's default port.
	uint16_t port;
	// Plain http rather than https, which is the default.
	bool plain_http;
} web_host_config;

// A host: the connections made to one place, shared by threads that send to it. One block per host.
typedef struct web_host web_host;

// The block a host made from config needs, in bytes; zero where config cannot be sent to.
size_t web_host_size(const web_host_config* config);
// Makes a host in block, which must be aligned to 8, hold web_host_size bytes and be kept for as long as the host
// lives: DD_TOO_SMALL when it is shorter. Nothing is sent: a host for an address that is down is made all the same, and
// a name that is not a host's is DD_INVALID_ARGUMENT. On failure nothing is held and *out is untouched.
dd_status web_host_init(dd_slice_u8 block, const web_host_config* config, web_host** out, dd_error* error);
// Makes a host in a block from alloc, which goes back with web_host_destroy.
dd_status web_host_create(const web_host_config* config, const dd_allocator* alloc, web_host** out, dd_error* error);
// Releases what a host holds. The block stays the caller's. Null is ignored.
void web_host_fini(web_host* host);
// web_host_fini, then gives the block back to alloc, the allocator web_host_create took it from. Null is ignored.
void web_host_destroy(web_host* host, const dd_allocator* alloc);

// A response's identity, in its block's header.
enum
{
	WEB_RESPONSE_MAGIC = 0x52425752, // "RWBR"
	WEB_RESPONSE_VERSION = 2
};

// A response, packed (dd.h): one block, which begins with this struct, with every ref inside it. It holds no pointer,
// so it may be copied and kept; it goes back with dd_block_free when the pack that made it says it was allocated.
typedef struct web_response
{
	dd_block block;
	// The HTTP status. Every answer has one: a transfer that gave none is an error instead.
	int32_t status;
	uint32_t reserved;
	// From the start of the request to the end of the response's headers, and to the end of its body, in nanoseconds.
	uint64_t headers_ns;
	uint64_t elapsed_ns;
	// The headers as the server sent them, each line ending CRLF, from the status line of the last response.
	dd_ref headers;
	// The Content-Type value, empty where the response had none.
	dd_ref content_type;
	// Where the response came from: the URL asked for, or where its redirects led.
	dd_ref url;
	// The body, or nothing where a sink took it.
	dd_ref body;
} web_response;

dd_string web_response_headers(const web_response* response);
dd_string web_response_content_type(const web_response* response);
dd_string web_response_url(const web_response* response);
dd_view_u8 web_response_body(const web_response* response);

// Sends the request to host and waits for its answer. DD_OK answers *out, a response with whatever HTTP status the
// server gave, even an error one, packed as pack says (dd.h): into its buffer, else from its allocator, else
// DD_TOO_SMALL with pack->needed the size; pack->allocated then says whether it goes back with dd_block_free. Otherwise
// nothing was answered and *out is left as it was: DD_INVALID_ARGUMENT for a request that cannot be carried safely (a
// path with a space or a fragment, a header that would end its line, a Content-Length that is not the body's), DD_IO
// for a transfer that failed, was cut short or ended without a status, DD_LIMIT for a limit the request set, a sink's
// own status, DD_NO_MEMORY. error, where not null, says why. The draft - the headers, and the body unless a sink takes
// it - is built in scratch, which the call restores before it returns.
dd_status web_send(web_host* host, const web_request* request, dd_arena* scratch, dd_pack* pack,
                   const web_response** out, dd_error* error);

// A whole URL, GET: an http or https one, through a host made in scratch for it with the request's headers and limits,
// or a data: URL read in place and answered as a server answers a GET. The request's path, query and body are empty,
// and it is a GET. The fragment is left off. A URL of another scheme, or one that cannot be sent, is
// DD_INVALID_ARGUMENT. The response is packed as for web_send.
dd_status web_fetch(dd_string url, const web_request* request, dd_arena* scratch, dd_pack* pack,
                    const web_response** out, dd_error* error);

// A data: URL read: its media type, normalised, and its bytes.
typedef struct web_data_url
{
	dd_string media_type;
	dd_string data;
} web_data_url;

// Reads url: its media type, then its bytes, written to the start of out with their length together in *len, and
// *parsed their views in out. A URL that is not a data: one, has no comma, or whose base64 does not decode is
// DD_INVALID_ARGUMENT. The media type is "text/plain;charset=US-ASCII" where the URL names none. The decoding is
// drafted in scratch, which the call restores before it returns. DD_TOO_SMALL, writing nothing to out, when out is
// shorter, and *len is then the length it needs.
dd_status web_data_url_parse(dd_string url, dd_arena* scratch, dd_slice_u8 out, web_data_url* parsed, size_t* len);

// A multipart/form-data body: its fields as text parts, in order, and at most one file part. Names may not hold a
// quote, a backslash or a control character.
typedef struct web_form
{
	web_param_list fields;
	// The file part's field name; empty for no file part.
	dd_string file_field;
	// The file's name in its part. Its extension picks the type: .zip is application/x-zip-compressed, anything else
	// application/octet-stream, whatever the case.
	dd_string file_name;
	dd_view_u8 file;
} web_form;

typedef struct web_form_body
{
	// The body, a view of the caller's storage; empty for a form with no part.
	dd_view_u8 body;
	// The Content-Type the request must carry: multipart/form-data with the boundary the body uses, static text; empty
	// for a form with no part.
	dd_string content_type;
} web_form_body;

// Encodes form as a multipart/form-data body, its layout fixed byte for byte for the servers that read it, written to
// the start of out with its length in *len and *body its view. DD_TOO_SMALL, writing nothing to out, when out is
// shorter, and *len is then the length it needs; DD_INVALID_ARGUMENT for a name a part cannot carry.
dd_status web_form_encode(const web_form* form, dd_slice_u8 out, web_form_body* body, size_t* len);

// Whether the system reports a way out to a network. It answers from the system's own state, without waiting on the
// network: callers ask it before network work, and a request can still fail when it answers true.
bool web_is_online(void);

#ifdef __cplusplus
}
#endif

#endif
