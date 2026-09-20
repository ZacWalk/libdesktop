// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the web tests' scripted server. A connection is read to the end of its request, which is recorded, and
// answered by the route its path names, a piece at a time, each after its own delay. Each connection has a thread of
// its own, so a stalled answer does not hold the others up, and a server that stops cuts every delay short. What it
// reads is kept in blocks of its own tally, given back when it stops; the server itself is from the test's allocator.

#include "web_tests.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	WEB_SERVER_MAX_ROUTES = 16,
	WEB_SERVER_MAX_CONNECTIONS = 256,
	WEB_SERVER_PATH_BYTES = 128,
	// A request's first block, which doubles as the request grows.
	WEB_SERVER_FIRST_BYTES = 16384,
	// The most a request's head or the whole request is read to.
	WEB_SERVER_MAX_HEAD = 65536,
	WEB_SERVER_MAX_REQUEST = 8388608,
	WEB_SERVER_RECEIVE_MS = 5000,
	// A delay is slept in steps this long, so that a stopping server does not wait one out.
	WEB_SERVER_STEP_MS = 10
};

typedef struct web_server_path
{
	char path[WEB_SERVER_PATH_BYTES];
	web_server_route_fn* fn;
	void* ctx;
} web_server_path;

typedef struct web_server_connection
{
	web_server* server;
	sys_thread thread;
	web_socket socket;
	// Its thread was started, and is joined when the server stops.
	bool running;
	// Its socket is open, and a stopping server shuts it down: both under the server's lock.
	bool open;
	uint8_t* bytes;
	size_t cap;
	web_server_request request;
	web_server_reply reply;
} web_server_connection;

struct web_server
{
	dd_test* t;
	const dd_allocator* alloc;
	// The connections' blocks: the tally is not shared, so every use is under lock.
	dd_tally own;
	sys_mutex lock;
	uint32_t stopping;
	web_socket listener;
	uint16_t port;
	sys_thread acceptor;
	bool accepting;
	web_server_path routes[WEB_SERVER_MAX_ROUTES];
	size_t route_count;
	web_server_connection connections[WEB_SERVER_MAX_CONNECTIONS];
	size_t connection_count;
	// The connections whose requests were read, in the order they were.
	size_t recorded[WEB_SERVER_MAX_CONNECTIONS];
	size_t recorded_count;
};

// ---- Text ----------------------------------------------------------------------------------------------------------

static const char* web_server_reason(const int32_t status)
{
	switch (status)
	{
	case 200: return "OK";
	case 204: return "No Content";
	case 302: return "Found";
	case 400: return "Bad Request";
	case 404: return "Not Found";
	case 408: return "Request Timeout";
	case 429: return "Too Many Requests";
	case 500: return "Internal Server Error";
	case 503: return "Service Unavailable";
	default: return "Status";
	}
}

static uint8_t web_server_lower(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool web_server_same_name(const dd_string a, const dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (web_server_lower(a.p[i]) != web_server_lower(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

static dd_string web_server_trim(dd_string text)
{
	while (text.len != 0 && (text.p[0] == ' ' || text.p[0] == '\t'))
	{
		text = dd_string_make(text.p + 1, text.len - 1);
	}
	while (text.len != 0 && (text.p[text.len - 1] == ' ' || text.p[text.len - 1] == '\t'))
	{
		text = dd_string_make(text.p, text.len - 1);
	}
	return text;
}

// Where "\r\n\r\n" starts in bytes, or SIZE_MAX.
static size_t web_server_head_end(const dd_view_u8 bytes)
{
	for (size_t i = 0; i + 4 <= bytes.len; ++i)
	{
		const uint8_t* const at = bytes.p + i;
		if (at[0] == '\r' && at[1] == '\n' && at[2] == '\r' && at[3] == '\n')
		{
			return i;
		}
	}
	return SIZE_MAX;
}

dd_string web_server_header(const web_server_request* request, const char* name)
{
	const dd_string wanted = dd_string_cstr(name);
	dd_string rest = request->head;
	while (rest.len != 0)
	{
		size_t end = 0;
		while (end + 1 < rest.len && !(rest.p[end] == '\r' && rest.p[end + 1] == '\n'))
		{
			++end;
		}
		const size_t line_len = end + 1 < rest.len ? end : rest.len;
		const dd_string line = dd_string_make(rest.p, line_len);
		const size_t next = line_len + 2 <= rest.len ? line_len + 2 : rest.len;
		rest = dd_string_make(rest.p + next, rest.len - next);

		const uint8_t* colon = line.len != 0 ? (const uint8_t*)memchr(line.p, ':', line.len) : NULL;
		if (colon == NULL)
		{
			continue;
		}
		const size_t at = (size_t)(colon - line.p);
		if (web_server_same_name(web_server_trim(dd_string_make(line.p, at)), wanted))
		{
			return web_server_trim(dd_string_make(line.p + at + 1, line.len - at - 1));
		}
	}
	return dd_string_make(NULL, 0);
}

static size_t web_server_length_of(const web_server_request* request)
{
	const dd_string text = web_server_header(request, "Content-Length");
	size_t length = 0;
	for (size_t i = 0; i < text.len && text.p[i] >= '0' && text.p[i] <= '9'; ++i)
	{
		length = length * 10 + (size_t)(text.p[i] - '0');
		if (length > WEB_SERVER_MAX_REQUEST)
		{
			return WEB_SERVER_MAX_REQUEST;
		}
	}
	return length;
}

// The request line's method and target, and the header lines after it, from head: the request up to the line feed
// that ends its last header line.
static void web_server_parse_head(const dd_view_u8 head, web_server_request* request)
{
	if (head.len == 0)
	{
		return;
	}
	size_t line_end = 0;
	while (line_end + 1 < head.len && !(head.p[line_end] == '\r' && head.p[line_end + 1] == '\n'))
	{
		++line_end;
	}
	const uint8_t* first = (const uint8_t*)memchr(head.p, ' ', line_end);
	if (first != NULL)
	{
		const size_t method_len = (size_t)(first - head.p);
		const uint8_t* second = (const uint8_t*)memchr(first + 1, ' ', line_end - method_len - 1);
		if (second != NULL)
		{
			request->method = dd_string_make(head.p, method_len);
			request->target = dd_string_make(first + 1, (size_t)(second - first - 1));
		}
	}
	const size_t head_at = line_end + 2 <= head.len ? line_end + 2 : head.len;
	request->head = dd_string_make(head.p + head_at, head.len - head_at);
}

// ---- Replies -------------------------------------------------------------------------------------------------------

void web_server_piece_add(web_server_reply* reply, const dd_view_u8 bytes, const uint32_t delay_ms)
{
	if (reply->count < WEB_SERVER_MAX_PIECES)
	{
		reply->pieces[reply->count].bytes = bytes;
		reply->pieces[reply->count].delay_ms = delay_ms;
		++reply->count;
	}
}

void web_server_answer(web_server_reply* reply, const int32_t status, const dd_view_u8 body, const char* extra_headers)
{
	const int32_t n = snprintf((char*)reply->head, sizeof reply->head,
	                           "HTTP/1.1 %" PRId32 " %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n", status,
	                           web_server_reason(status), extra_headers != NULL ? extra_headers : "", body.len);
	const size_t head_len = n < 0 ? 0 : ((size_t)n < sizeof reply->head ? (size_t)n : sizeof reply->head - 1);
	web_server_piece_add(reply, dd_view_u8_make(reply->head, head_len), 0);
	if (body.len != 0)
	{
		web_server_piece_add(reply, body, 0);
	}
}

void web_server_canned_route(void* ctx, const web_server_request* request, web_server_reply* reply)
{
	const web_server_canned* const canned = (const web_server_canned*)ctx;
	(void)request;
	const dd_view_u8 body = canned->text != NULL ? web_t_text(canned->text) : canned->bytes;
	web_server_answer(reply, (int32_t)sys_atomic_load_u32(&canned->status), body, canned->headers);
}

void web_server_scripted_route(void* ctx, const web_server_request* request, web_server_reply* reply)
{
	const web_server_script* const script = (const web_server_script*)ctx;
	(void)request;
	for (size_t i = 0; i < script->count; ++i)
	{
		web_server_piece_add(reply, web_t_text(script->steps[i].text), script->steps[i].delay_ms);
	}
}

void web_server_echo_body_route(void* ctx, const web_server_request* request, web_server_reply* reply)
{
	(void)ctx;
	web_server_answer(reply, 200, request->body, NULL);
}

void web_server_echo_target_route(void* ctx, const web_server_request* request, web_server_reply* reply)
{
	(void)ctx;
	web_server_answer(reply, 200, dd_string_bytes(request->target), NULL);
}

// ---- Connections ---------------------------------------------------------------------------------------------------

static bool web_server_stopping(const web_server* s)
{
	return sys_atomic_load_u32(&s->stopping) != 0;
}

// Sleeps for ms in small steps: false when the server is stopping.
static bool web_server_wait(const web_server* s, uint32_t ms)
{
	while (ms > 0 && !web_server_stopping(s))
	{
		const uint32_t step = ms < WEB_SERVER_STEP_MS ? ms : WEB_SERVER_STEP_MS;
		sys_sleep_ms(step);
		ms -= step;
	}
	return !web_server_stopping(s);
}

static bool web_server_send_all(const web_socket to, dd_view_u8 bytes)
{
	while (bytes.len != 0)
	{
		const int64_t sent = web_socket_send(to, bytes);
		if (sent <= 0)
		{
			return false;
		}
		bytes = dd_view_u8_make(bytes.p + (size_t)sent, bytes.len - (size_t)sent);
	}
	return true;
}

// Makes the connection's block hold at least need bytes, keeping what it holds: false when it cannot.
static bool web_server_reserve(web_server_connection* c, const size_t need)
{
	if (need <= c->cap)
	{
		return true;
	}
	size_t cap = c->cap != 0 ? c->cap : WEB_SERVER_FIRST_BYTES;
	while (cap < need)
	{
		cap *= 2;
	}
	web_server* const s = c->server;
	sys_mutex_lock_exclusive(&s->lock);
	uint8_t* const bytes = (uint8_t*)dd_alloc(&s->own.alloc, cap);
	if (bytes != NULL)
	{
		if (c->cap != 0)
		{
			memcpy(bytes, c->bytes, c->cap);
		}
		dd_free(&s->own.alloc, c->bytes, c->cap);
		c->bytes = bytes;
		c->cap = cap;
	}
	sys_mutex_unlock_exclusive(&s->lock);
	return bytes != NULL;
}

// Receives into the connection's block after len, growing it to hold limit bytes at most: the bytes received, 0 or less
// at the end or on a failure.
static int64_t web_server_receive(web_server_connection* c, const size_t len, const size_t limit)
{
	if (len >= limit || !web_server_reserve(c, len + 1 < limit ? len + 1 : limit))
	{
		return 0;
	}
	const size_t room = (c->cap < limit ? c->cap : limit) - len;
	return web_socket_receive(c->socket, dd_slice_u8_make(c->bytes + len, room));
}

// Reads the request, records it and answers it.
static void web_server_serve_request(web_server_connection* c)
{
	web_server* const s = c->server;
	size_t len = 0;
	size_t head_end = SIZE_MAX;
	while (head_end == SIZE_MAX)
	{
		const int64_t n = web_server_receive(c, len, WEB_SERVER_MAX_HEAD);
		if (n <= 0)
		{
			return;
		}
		len += (size_t)n;
		head_end = web_server_head_end(dd_view_u8_make(c->bytes, len));
	}

	web_server_request request;
	memset(&request, 0, sizeof request);
	web_server_parse_head(dd_view_u8_make(c->bytes, head_end + 2), &request);
	const size_t body_at = head_end + 4;
	size_t total = body_at + web_server_length_of(&request);
	if (total > WEB_SERVER_MAX_REQUEST)
	{
		total = WEB_SERVER_MAX_REQUEST;
	}
	while (len < total)
	{
		const int64_t n = web_server_receive(c, len, total);
		if (n <= 0)
		{
			break;
		}
		len += (size_t)n;
	}

	// The views are made once the block is read whole, since it moves as it grows.
	web_server_parse_head(dd_view_u8_make(c->bytes, head_end + 2), &request);
	const size_t body_end = len < total ? len : total;
	request.body = dd_view_u8_make(c->bytes + body_at, body_end > body_at ? body_end - body_at : 0);

	const uint8_t* query = request.target.len != 0 ? (const uint8_t*)memchr(request.target.p, '?', request.target.len)
	                                               : NULL;
	const size_t path_len = query != NULL ? (size_t)(query - request.target.p) : request.target.len;
	web_server_route_fn* fn = NULL;
	void* ctx = NULL;
	sys_mutex_lock_exclusive(&s->lock);
	for (size_t i = 0; i < s->route_count; ++i)
	{
		if (path_len != 0 && strlen(s->routes[i].path) == path_len &&
		    memcmp(s->routes[i].path, request.target.p, path_len) == 0)
		{
			fn = s->routes[i].fn;
			ctx = s->routes[i].ctx;
			break;
		}
	}
	c->request = request;
	s->recorded[s->recorded_count++] = (size_t)(c - s->connections);
	sys_mutex_unlock_exclusive(&s->lock);

	if (fn != NULL)
	{
		fn(ctx, &c->request, &c->reply);
	}
	else
	{
		web_server_answer(&c->reply, 404, web_t_text("not found"), NULL);
	}
	for (size_t i = 0; i < c->reply.count; ++i)
	{
		const web_server_piece* const piece = &c->reply.pieces[i];
		if (!web_server_wait(s, piece->delay_ms) || !web_server_send_all(c->socket, piece->bytes))
		{
			break;
		}
	}
}

static void web_server_serve(void* ctx)
{
	web_server_connection* const c = (web_server_connection*)ctx;
	web_socket_timeout(c->socket, WEB_SERVER_RECEIVE_MS);
	web_server_serve_request(c);

	web_server* const s = c->server;
	sys_mutex_lock_exclusive(&s->lock);
	c->open = false;
	web_socket_close(c->socket);
	sys_mutex_unlock_exclusive(&s->lock);
}

static void web_server_accept(void* ctx)
{
	web_server* const s = (web_server*)ctx;
	for (;;)
	{
		const web_socket accepted = web_socket_accept(s->listener);
		if (web_server_stopping(s))
		{
			if (accepted != WEB_NO_SOCKET)
			{
				web_socket_close(accepted);
			}
			return;
		}
		if (accepted == WEB_NO_SOCKET)
		{
			sys_sleep_ms(1);
			continue;
		}

		sys_mutex_lock_exclusive(&s->lock);
		if (s->connection_count == WEB_SERVER_MAX_CONNECTIONS)
		{
			sys_mutex_unlock_exclusive(&s->lock);
			web_socket_close(accepted);
			continue;
		}
		web_server_connection* const c = &s->connections[s->connection_count++];
		c->server = s;
		c->socket = accepted;
		c->open = true;
		dd_error error;
		c->running = sys_thread_start(&c->thread, web_server_serve, c, &error) == DD_OK;
		if (!c->running)
		{
			c->open = false;
			web_socket_close(accepted);
		}
		sys_mutex_unlock_exclusive(&s->lock);
	}
}

// ---- The server ----------------------------------------------------------------------------------------------------

web_server* web_server_start(dd_test* t)
{
	if (!DD_EXPECT(t, web_socket_start()))
	{
		return NULL;
	}
	const dd_allocator* const alloc = web_t_alloc(t);
	web_server* const s = (web_server*)dd_alloc(alloc, sizeof(web_server));
	if (!DD_EXPECT(t, s != NULL))
	{
		return NULL;
	}
	memset(s, 0, sizeof *s);
	s->t = t;
	s->alloc = alloc;
	dd_tally_init(&s->own);
	s->listener = web_socket_listen(&s->port);
	if (!DD_EXPECT(t, s->listener != WEB_NO_SOCKET))
	{
		dd_free(alloc, s, sizeof *s);
		return NULL;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	s->accepting = sys_thread_start(&s->acceptor, web_server_accept, s, &error) == DD_OK;
	if (!DD_EXPECT(t, s->accepting))
	{
		dd_test_note(t, error.text);
		web_socket_close(s->listener);
		dd_free(alloc, s, sizeof *s);
		return NULL;
	}
	return s;
}

void web_server_stop(web_server* s)
{
	if (s == NULL)
	{
		return;
	}
	sys_atomic_store_u32(&s->stopping, 1);

	// The acceptor is woken by a connection of the server's own, which it closes, seeing the server stop.
	const web_socket wake = web_socket_connect(s->port);
	web_socket_stop(s->listener);
	sys_thread_join(&s->acceptor);
	if (wake != WEB_NO_SOCKET)
	{
		web_socket_close(wake);
	}

	sys_mutex_lock_exclusive(&s->lock);
	for (size_t i = 0; i < s->connection_count; ++i)
	{
		if (s->connections[i].open)
		{
			web_socket_stop(s->connections[i].socket);
		}
	}
	sys_mutex_unlock_exclusive(&s->lock);
	for (size_t i = 0; i < s->connection_count; ++i)
	{
		if (s->connections[i].running)
		{
			sys_thread_join(&s->connections[i].thread);
		}
	}
	web_socket_close(s->listener);

	for (size_t i = 0; i < s->connection_count; ++i)
	{
		dd_free(&s->own.alloc, s->connections[i].bytes, s->connections[i].cap);
	}
	DD_EXPECT_EQ_U64(s->t, 0, s->own.live_count);
	dd_free(s->alloc, s, sizeof *s);
}

uint16_t web_server_port(const web_server* s)
{
	return s->port;
}

void web_server_route(web_server* s, const char* path, web_server_route_fn* fn, void* ctx)
{
	sys_mutex_lock_exclusive(&s->lock);
	if (DD_EXPECT(s->t, s->route_count < WEB_SERVER_MAX_ROUTES && strlen(path) < WEB_SERVER_PATH_BYTES))
	{
		web_server_path* const route = &s->routes[s->route_count++];
		memcpy(route->path, path, strlen(path) + 1);
		route->fn = fn;
		route->ctx = ctx;
	}
	sys_mutex_unlock_exclusive(&s->lock);
}

size_t web_server_request_count(web_server* s)
{
	sys_mutex_lock_exclusive(&s->lock);
	const size_t count = s->recorded_count;
	sys_mutex_unlock_exclusive(&s->lock);
	return count;
}

web_server_request web_server_request_at(web_server* s, const size_t index)
{
	web_server_request request;
	memset(&request, 0, sizeof request);
	sys_mutex_lock_exclusive(&s->lock);
	if (index < s->recorded_count)
	{
		request = s->connections[s->recorded[index]].request;
	}
	sys_mutex_unlock_exclusive(&s->lock);
	return request;
}

dd_view_u8 web_server_post_at(web_server* s, const size_t index)
{
	size_t posts = 0;
	const size_t count = web_server_request_count(s);
	for (size_t i = 0; i < count; ++i)
	{
		const web_server_request request = web_server_request_at(s, i);
		if (web_t_is(request.method, "POST") && posts++ == index)
		{
			return request.body;
		}
	}
	return dd_view_u8_make(NULL, 0);
}

uint16_t web_server_closed_port(void)
{
	// A listener made on an ephemeral port and closed again: nothing listens on the number once it has gone.
	uint16_t port = 0;
	if (web_socket_start())
	{
		const web_socket probe = web_socket_listen(&port);
		if (probe != WEB_NO_SOCKET)
		{
			web_socket_close(probe);
		}
	}
	return port;
}
