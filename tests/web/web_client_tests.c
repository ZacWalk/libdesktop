// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the synchronous client against the local server: hosts and the blocks they are made in, requests and what
// they are refused for, the response a send packs - into the caller's buffer, from the caller's allocator, or neither -
// redirects, failures, timeouts, limits, the bodies a sink takes or the caller's buffer holds, fetch, data: URLs,
// multipart bodies and whether the machine is online.

#include "web_tests.h"

#include <string.h>

// ---- Hosts ---------------------------------------------------------------------------------------------------------

static void a_host_checks_its_name_agent_and_block(dd_test* t)
{
	web_host_config config;
	memset(&config, 0, sizeof config);
	web_host* host = NULL;
	dd_error error;

	DD_EXPECT_EQ_U64(t, 0, web_host_size(&config));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_host_create(&config, web_t_alloc(t), &host, &error));

	config.name = dd_string_cstr("bad/host");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_host_create(&config, web_t_alloc(t), &host, &error));

	config.name = dd_string_cstr("[::1]");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_host_create(&config, web_t_alloc(t), &host, &error));

	config.name = dd_string_cstr("127.0.0.1:80");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_host_create(&config, web_t_alloc(t), &host, &error));

	config.name = dd_string_cstr("127.0.0.1");
	config.user_agent = dd_string_cstr("bad\nagent");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_host_create(&config, web_t_alloc(t), &host, &error));
	DD_EXPECT(t, host == NULL);

	config.user_agent = dd_string_make(NULL, 0);
	uint64_t block[128];
	const size_t size = web_host_size(&config);
	if (DD_EXPECT(t, size > 0 && size <= sizeof block))
	{
		const dd_slice_u8 short_block = dd_slice_u8_make((uint8_t*)block, size - 1);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, web_host_init(short_block, &config, &host, &error));
		DD_EXPECT(t, host == NULL);
		if (DD_EXPECT_OK(t, web_host_init(dd_slice_u8_make((uint8_t*)block, size), &config, &host, &error)))
		{
			DD_EXPECT(t, (void*)host == (void*)block);
			web_host_fini(host);
		}
	}
	web_host_destroy(NULL, web_t_alloc(t));
}

static dd_status make_and_destroy_a_host(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	web_host_config config;
	memset(&config, 0, sizeof config);
	config.name = dd_string_cstr("127.0.0.1");
	config.port = 9;
	config.plain_http = true;
	web_host* host = NULL;
	dd_error error;
	const dd_status status = web_host_create(&config, alloc, &host, &error);
	if (status == DD_OK)
	{
		web_host_destroy(host, alloc);
	}
	return status;
}

static void a_host_made_from_an_allocator_survives_its_refusal(dd_test* t)
{
	dd_test_refuse_each(t, make_and_destroy_a_host, NULL);
}

// ---- Requests ------------------------------------------------------------------------------------------------------

static void a_get_answers_its_status_headers_body_and_timing(dd_test* t)
{
	web_server_canned hello = {200,
	                           "hello world",
	                           {NULL, 0},
	                           "Content-Type: text/plain; charset=utf-8\r\nX-Test: yes\r\n"};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/hello", web_server_canned_route, &hello);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/hello");
		web_t_sent sent = web_t_send(t, host, &req);
		if (DD_EXPECT_OK(t, sent.status) && DD_EXPECT(t, sent.response != NULL))
		{
			const web_response* r = sent.response;
			char url[WEB_T_URL_BYTES];
			DD_EXPECT_EQ_I64(t, 200, r->status);
			DD_EXPECT_STR(t, "hello world", dd_string_of_bytes(web_response_body(r)));
			DD_EXPECT_STR(t, "text/plain; charset=utf-8", web_response_content_type(r));
			DD_EXPECT(t, web_t_contains(dd_string_bytes(web_response_headers(r)), "X-Test: yes\r\n"));
			DD_EXPECT_STR(t, web_t_url(url, web_server_port(s), "/hello"), web_response_url(r));
			DD_EXPECT(t, r->headers_ns > 0 && r->headers_ns <= r->elapsed_ns);
			DD_EXPECT_EQ_U64(t, WEB_RESPONSE_MAGIC, r->block.magic);
			DD_EXPECT(t, sent.allocated);
		}
		web_t_done(t, &sent);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

static void a_post_sends_its_body_and_headers(dd_test* t)
{
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/echo", web_server_echo_body_route, NULL);
	web_host* host = web_t_host(t, web_server_port(s), "libdesktop-test/1");
	if (host != NULL)
	{
		static const char body[] = "a=1&b=two";
		const web_param headers[] = {
			{DD_STR("X-Token"), DD_STR("abc")},
			{DD_STR("Content-Type"), DD_STR("application/x-www-form-urlencoded")},
		};
		web_request req;
		memset(&req, 0, sizeof req);
		req.verb = WEB_POST;
		req.path = dd_string_cstr("/echo");
		req.headers.p = headers;
		req.headers.len = 2;
		req.body = web_t_text(body);
		web_t_sent sent = web_t_send(t, host, &req);
		if (DD_EXPECT_OK(t, sent.status) && DD_EXPECT(t, sent.response != NULL))
		{
			DD_EXPECT_STR(t, body, dd_string_of_bytes(web_response_body(sent.response)));
		}
		web_t_done(t, &sent);

		DD_EXPECT_EQ_U64(t, 1, web_server_request_count(s));
		const web_server_request seen = web_server_request_at(s, 0);
		DD_EXPECT_STR(t, "POST", seen.method);
		DD_EXPECT_STR(t, body, dd_string_of_bytes(seen.body));
		DD_EXPECT_STR(t, "abc", web_server_header(&seen, "X-Token"));
		DD_EXPECT_STR(t, "application/x-www-form-urlencoded", web_server_header(&seen, "Content-Type"));
		DD_EXPECT_STR(t, "9", web_server_header(&seen, "Content-Length"));
		DD_EXPECT_STR(t, "libdesktop-test/1", web_server_header(&seen, "User-Agent"));
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

static void a_query_is_percent_encoded_and_appended(dd_test* t)
{
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/q", web_server_echo_target_route, NULL);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		// "\xC3\xA9" is U+00E9, which percent-encodes as its two UTF-8 bytes.
		const web_param query[] = {{DD_STR("name"), DD_STR("a b&c")}, {DD_STR("x"), DD_STR("\xC3\xA9")}};
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("q");
		req.query.p = query;
		req.query.len = 2;
		web_t_sent sent = web_t_send(t, host, &req);
		if (DD_EXPECT_OK(t, sent.status) && DD_EXPECT(t, sent.response != NULL))
		{
			DD_EXPECT_STR(t, "/q?name=a%20b%26c&x=%C3%A9", dd_string_of_bytes(web_response_body(sent.response)));
		}
		web_t_done(t, &sent);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

static void an_error_status_is_a_response(dd_test* t)
{
	web_server_canned missing = {404, "nope", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/missing", web_server_canned_route, &missing);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/missing");
		web_t_sent sent = web_t_send(t, host, &req);
		if (DD_EXPECT_OK(t, sent.status) && DD_EXPECT(t, sent.response != NULL))
		{
			DD_EXPECT_EQ_I64(t, 404, sent.response->status);
			DD_EXPECT_STR(t, "nope", dd_string_of_bytes(web_response_body(sent.response)));
		}
		web_t_done(t, &sent);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

static void what_cannot_be_sent_safely_is_refused(dd_test* t)
{
	web_server_canned x = {200, "x", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/x", web_server_canned_route, &x);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		static const char body[] = "abc";
		const web_param line_end[] = {{DD_STR("X-Bad"), DD_STR("a\r\nInjected: 1")}};
		const web_param chunked[] = {{DD_STR("Transfer-Encoding"), DD_STR("chunked")}};
		const web_param wrong_length[] = {{DD_STR("Content-Length"), DD_STR("99")}};
		const web_param spaced[] = {{DD_STR("bad name"), DD_STR("v")}};
		web_request req;

		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/a b");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_t_send_status(t, host, &req));

		req.path = dd_string_cstr("/x#frag");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_t_send_status(t, host, &req));

		req.path = dd_string_cstr("/x");
		req.headers.p = line_end;
		req.headers.len = 1;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_t_send_status(t, host, &req));

		req.headers.p = chunked;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_t_send_status(t, host, &req));

		req.headers.p = spaced;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_t_send_status(t, host, &req));

		req.verb = WEB_POST;
		req.headers.p = wrong_length;
		req.body = web_t_text(body);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_t_send_status(t, host, &req));

		req.verb = WEB_GET;
		req.headers.len = 0;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_t_send_status(t, host, &req));

		DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

static void redirects_are_followed_and_say_where_they_led(dd_test* t)
{
	web_server_canned start = {302, "", {NULL, 0}, "Location: /land\r\n"};
	web_server_canned land = {200, "landed", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/start", web_server_canned_route, &start);
	web_server_route(s, "/land", web_server_canned_route, &land);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		char url[WEB_T_URL_BYTES];
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/start");
		web_t_sent followed = web_t_send(t, host, &req);
		if (DD_EXPECT_OK(t, followed.status) && DD_EXPECT(t, followed.response != NULL))
		{
			DD_EXPECT_EQ_I64(t, 200, followed.response->status);
			DD_EXPECT_STR(t, "landed", dd_string_of_bytes(web_response_body(followed.response)));
			DD_EXPECT_STR(t, web_t_url(url, web_server_port(s), "/land"), web_response_url(followed.response));
		}
		web_t_done(t, &followed);

		req.no_redirects = true;
		web_t_sent held = web_t_send(t, host, &req);
		if (DD_EXPECT_OK(t, held.status) && DD_EXPECT(t, held.response != NULL))
		{
			DD_EXPECT_EQ_I64(t, 302, held.response->status);
			DD_EXPECT_STR(t, web_t_url(url, web_server_port(s), "/start"), web_response_url(held.response));
		}
		web_t_done(t, &held);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

static void transfer_failures_are_io(dd_test* t)
{
	web_host* refused = web_t_host(t, web_server_closed_port(), NULL);
	if (refused != NULL)
	{
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/");
		web_t_sent unreached = web_t_send(t, refused, &req);
		DD_EXPECT_STATUS(t, DD_IO, unreached.status);
		DD_EXPECT(t, unreached.response == NULL);
		web_t_done(t, &unreached);
		web_t_host_done(t, refused);
	}

	web_server_script cut = {{{"HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nabcde", 0}}, 1};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/short", web_server_scripted_route, &cut);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/short");
		web_t_sent short_body = web_t_send(t, host, &req);
		DD_EXPECT_STATUS(t, DD_IO, short_body.status);
		DD_EXPECT(t, short_body.response == NULL);
		web_t_done(t, &short_body);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

static void a_stalled_transfer_is_given_up_on(dd_test* t)
{
	web_server_script stall = {{{"HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nabcde", 0},
	                            {"fghij", 5000}},
	                           2};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/stall", web_server_scripted_route, &stall);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/stall");
		req.timeout_ms = 500;
		const uint64_t started = sys_monotonic_ns();
		DD_EXPECT_STATUS(t, DD_IO, web_t_send_status(t, host, &req));
		DD_EXPECT(t, web_t_ms_since(started) < 4000);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

// A server that trickles its answer, moving within each operation's timeout, is given up on at the request's total.
static void a_trickling_transfer_is_given_up_on_at_its_total(dd_test* t)
{
	web_server_script trickle = {{{"HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nab", 0},
	                              {"cd", 700},
	                              {"ef", 700},
	                              {"gh", 700}},
	                             4};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/trickle", web_server_scripted_route, &trickle);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/trickle");
		req.timeout_ms = 1000;
		req.total_timeout_ms = 600;
		const uint64_t started = sys_monotonic_ns();
		DD_EXPECT_STATUS(t, DD_IO, web_t_send_status(t, host, &req));
		DD_EXPECT(t, web_t_ms_since(started) < 1800);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

static void limits_refuse_large_bodies_and_headers(dd_test* t)
{
	static char big[1001];
	memset(big, 'x', 1000);
	big[1000] = '\0';
	web_server_canned whole = {200, big, {NULL, 0}, NULL};
	web_server_script announced = {{{"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\n", 0},
	                                {big, 0}},
	                               2};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/big", web_server_canned_route, &whole);
	web_server_route(s, "/announced", web_server_scripted_route, &announced);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/big");
		req.max_response_bytes = 100;
		DD_EXPECT_STATUS(t, DD_LIMIT, web_t_send_status(t, host, &req));

		req.path = dd_string_cstr("/announced");
		DD_EXPECT_STATUS(t, DD_LIMIT, web_t_send_status(t, host, &req));

		req.path = dd_string_cstr("/big");
		req.max_response_bytes = 0;
		req.max_header_bytes = 40;
		DD_EXPECT_STATUS(t, DD_LIMIT, web_t_send_status(t, host, &req));

		req.max_header_bytes = 0;
		web_t_sent unlimited = web_t_send(t, host, &req);
		if (DD_EXPECT_OK(t, unlimited.status) && DD_EXPECT(t, unlimited.response != NULL))
		{
			DD_EXPECT_EQ_U64(t, 1000, web_response_body(unlimited.response).len);
		}
		web_t_done(t, &unlimited);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

// ---- Where a response goes -----------------------------------------------------------------------------------------

static void a_response_packs_into_the_callers_buffer_or_says_what_it_needs(dd_test* t)
{
	web_server_canned hello = {200, "hello world", {NULL, 0}, "Content-Type: text/plain\r\n"};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/hello", web_server_canned_route, &hello);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		static uint64_t room[512];
		static uint64_t copy[512];
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/hello");
		dd_arena scratch;
		dd_arena_init_growable(&scratch, web_t_alloc(t), 0);
		const web_response* response = NULL;
		dd_error error;

		// Too small, with nothing to allocate from: the size it needs, and nothing answered.
		dd_pack small = dd_pack_into(dd_slice_u8_make((uint8_t*)room, 16));
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, web_send(host, &req, &scratch, &small, &response, &error));
		DD_EXPECT(t, response == NULL);
		DD_EXPECT(t, small.needed > sizeof(web_response) && small.needed <= sizeof room);
		DD_EXPECT(t, !small.allocated);

		// Into the caller's buffer, which it fits.
		dd_pack into = dd_pack_into(dd_slice_u8_make((uint8_t*)room, sizeof room));
		if (DD_EXPECT_OK(t, web_send(host, &req, &scratch, &into, &response, &error)) && DD_EXPECT(t, response != NULL))
		{
			DD_EXPECT(t, (const void*)response == (const void*)room);
			DD_EXPECT(t, !into.allocated);
			DD_EXPECT_EQ_U64(t, into.needed, response->block.size);
			DD_EXPECT_STR(t, "hello world", dd_string_of_bytes(web_response_body(response)));

			// The block holds no pointer: a copy is a response as good as the first.
			memcpy(copy, room, response->block.size);
			const dd_block* checked = dd_block_check(dd_view_u8_make((const uint8_t*)copy, response->block.size),
			                                         WEB_RESPONSE_MAGIC, WEB_RESPONSE_VERSION);
			if (DD_EXPECT(t, checked != NULL))
			{
				const web_response* moved = (const web_response*)checked;
				DD_EXPECT_EQ_I64(t, 200, moved->status);
				DD_EXPECT_STR(t, "hello world", dd_string_of_bytes(web_response_body(moved)));
				DD_EXPECT_STR(t, "text/plain", web_response_content_type(moved));
			}
			DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy, response->block.size), WEB_RESPONSE_MAGIC,
			                            WEB_RESPONSE_VERSION + 1) == NULL);
		}
		dd_arena_free(&scratch);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

typedef struct a_send
{
	web_host* host;
} a_send;

static dd_status send_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	const a_send* const sender = (const a_send*)ctx;
	web_request req;
	memset(&req, 0, sizeof req);
	req.path = dd_string_cstr("/hello");
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 256);
	dd_pack pack = dd_pack_alloc(alloc);
	const web_response* response = NULL;
	dd_error error;
	const dd_status status = web_send(sender->host, &req, &scratch, &pack, &response, &error);
	dd_arena_free(&scratch);
	if (status == DD_OK && pack.allocated)
	{
		dd_block_free(&response->block, alloc);
	}
	return status;
}

static void a_send_survives_the_refusal_of_each_allocation(dd_test* t)
{
	web_server_canned hello = {200, "hello world", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/hello", web_server_canned_route, &hello);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		a_send sender;
		sender.host = host;
		dd_test_refuse_each(t, send_through, &sender);
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

typedef struct a_download
{
	uint8_t* received;
	size_t cap;
	size_t len;
	uint32_t finishes;
	bool complete;
	dd_status refuse;
} a_download;

static dd_status collect(void* ctx, const dd_view_u8 bytes)
{
	a_download* const d = (a_download*)ctx;
	if (d->refuse != DD_OK)
	{
		return d->refuse;
	}
	if (bytes.len > d->cap - d->len)
	{
		return DD_LIMIT;
	}
	memcpy(d->received + d->len, bytes.p, bytes.len);
	d->len += bytes.len;
	return DD_OK;
}

static void finish_download(void* ctx, const bool complete)
{
	a_download* const d = (a_download*)ctx;
	++d->finishes;
	d->complete = complete;
}

enum
{
	PATTERN_BYTES = 300000
};

// The bytes a streamed body carries, so that a missing or reordered piece shows.
static void fill_pattern(const dd_slice_u8 bytes)
{
	for (size_t i = 0; i < bytes.len; ++i)
	{
		bytes.p[i] = (uint8_t)((i * 31) ^ (i >> 8));
	}
}

static void a_body_streams_through_its_sink(dd_test* t)
{
	const dd_allocator* alloc = web_t_alloc(t);
	uint8_t* const bytes = (uint8_t*)dd_alloc(alloc, PATTERN_BYTES);
	uint8_t* const received = (uint8_t*)dd_alloc(alloc, PATTERN_BYTES);
	web_server_canned file;
	memset(&file, 0, sizeof file);
	file.status = 200;
	file.bytes = dd_view_u8_make(bytes, PATTERN_BYTES);
	web_server* s = bytes != NULL && received != NULL ? web_server_start(t) : NULL;
	if (DD_EXPECT(t, s != NULL))
	{
		fill_pattern(dd_slice_u8_make(bytes, PATTERN_BYTES));
		web_server_route(s, "/file", web_server_canned_route, &file);
		web_host* host = web_t_host(t, web_server_port(s), NULL);
		if (host != NULL)
		{
			a_download d;
			memset(&d, 0, sizeof d);
			d.received = received;
			d.cap = PATTERN_BYTES;
			d.refuse = DD_OK;
			web_request req;
			memset(&req, 0, sizeof req);
			req.path = dd_string_cstr("/file");
			req.sink.ctx = &d;
			req.sink.write = collect;
			req.sink.finish = finish_download;
			web_t_sent sent = web_t_send(t, host, &req);
			if (DD_EXPECT_OK(t, sent.status) && DD_EXPECT(t, sent.response != NULL))
			{
				DD_EXPECT_EQ_U64(t, 0, web_response_body(sent.response).len);
			}
			web_t_done(t, &sent);
			DD_EXPECT_BYTES(t, dd_view_u8_make(bytes, PATTERN_BYTES), dd_view_u8_make(received, d.len));
			DD_EXPECT_EQ_U64(t, 1, d.finishes);
			DD_EXPECT(t, d.complete);

			a_download refused;
			memset(&refused, 0, sizeof refused);
			refused.received = received;
			refused.cap = PATTERN_BYTES;
			refused.complete = true;
			refused.refuse = DD_IO;
			req.sink.ctx = &refused;
			DD_EXPECT_STATUS(t, DD_IO, web_t_send_status(t, host, &req));
			DD_EXPECT_EQ_U64(t, 1, refused.finishes);
			DD_EXPECT(t, !refused.complete);
			web_t_host_done(t, host);
		}
	}
	web_server_stop(s);
	dd_free(alloc, received, PATTERN_BYTES);
	dd_free(alloc, bytes, PATTERN_BYTES);
}

static void a_body_of_known_length_is_written_into_the_callers_buffer(dd_test* t)
{
	web_server_canned hello = {200, "hello world", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/hello", web_server_canned_route, &hello);
	web_host* host = web_t_host(t, web_server_port(s), NULL);
	if (host != NULL)
	{
		uint8_t buffer[32];
		web_buffer_sink into;
		into.buffer = dd_slice_u8_make(buffer, sizeof buffer);
		into.len = 0;
		web_request req;
		memset(&req, 0, sizeof req);
		req.path = dd_string_cstr("/hello");
		req.sink = web_sink_into(&into);
		web_t_sent sent = web_t_send(t, host, &req);
		if (DD_EXPECT_OK(t, sent.status) && DD_EXPECT(t, sent.response != NULL))
		{
			DD_EXPECT_EQ_U64(t, 0, web_response_body(sent.response).len);
			DD_EXPECT_EQ_I64(t, 200, sent.response->status);
		}
		web_t_done(t, &sent);
		DD_EXPECT_STR(t, "hello world", dd_string_make(buffer, into.len));

		// A buffer shorter than the body fails the transfer, with what fitted written and counted.
		web_buffer_sink small;
		small.buffer = dd_slice_u8_make(buffer, 5);
		small.len = 0;
		req.sink = web_sink_into(&small);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, web_t_send_status(t, host, &req));
		DD_EXPECT_STR(t, "hello", dd_string_make(buffer, small.len));
		web_t_host_done(t, host);
	}
	web_server_stop(s);
}

// ---- Fetch, data: URLs and forms -----------------------------------------------------------------------------------

static void fetch_reads_http_and_data_urls(dd_test* t)
{
	web_server_canned hi = {200, "hi", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/hello", web_server_canned_route, &hi);

	const web_param headers[] = {{DD_STR("X-Caller"), DD_STR("1")}};
	web_request options;
	memset(&options, 0, sizeof options);
	options.headers.p = headers;
	options.headers.len = 1;

	char url[WEB_T_URL_BYTES];
	web_t_url(url, web_server_port(s), "/hello#fragment");
	web_t_sent fetched = web_t_fetch(t, dd_string_cstr(url), &options);
	if (DD_EXPECT_OK(t, fetched.status) && DD_EXPECT(t, fetched.response != NULL))
	{
		DD_EXPECT_STR(t, "hi", dd_string_of_bytes(web_response_body(fetched.response)));
	}
	web_t_done(t, &fetched);
	if (DD_EXPECT_EQ_U64(t, 1, web_server_request_count(s)))
	{
		const web_server_request seen = web_server_request_at(s, 0);
		DD_EXPECT_STR(t, "1", web_server_header(&seen, "X-Caller"));
		DD_EXPECT_STR(t, "/hello", seen.target);
	}

	web_t_sent data = web_t_fetch(t, dd_string_cstr("data:,Hello%20World"), &options);
	if (DD_EXPECT_OK(t, data.status) && DD_EXPECT(t, data.response != NULL))
	{
		DD_EXPECT_EQ_I64(t, 200, data.response->status);
		DD_EXPECT_STR(t, "text/plain;charset=US-ASCII", web_response_content_type(data.response));
		DD_EXPECT_STR(t, "Hello World", dd_string_of_bytes(web_response_body(data.response)));
	}
	web_t_done(t, &data);

	web_request capped = options;
	capped.max_response_bytes = 5;
	web_t_sent capped_data = web_t_fetch(t, dd_string_cstr("data:,Hello%20World"), &capped);
	DD_EXPECT_STATUS(t, DD_LIMIT, capped_data.status);
	DD_EXPECT(t, capped_data.response == NULL);
	web_t_done(t, &capped_data);

	web_t_sent other = web_t_fetch(t, dd_string_cstr("ftp://example.test/file"), &options);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, other.status);
	DD_EXPECT(t, other.response == NULL);
	web_t_done(t, &other);

	web_request with_path;
	memset(&with_path, 0, sizeof with_path);
	with_path.path = dd_string_cstr("/x");
	web_t_sent refused = web_t_fetch(t, dd_string_cstr(url), &with_path);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, refused.status);
	web_t_done(t, &refused);
	web_server_stop(s);
}

typedef struct a_fetch
{
	const char* url;
} a_fetch;

// A data: URL parsed and fetched, and an http one fetched, each drafting in a scratch from alloc and packed from it.
static dd_status fetch_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	const a_fetch* const fetch = (const a_fetch*)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 256);
	uint8_t out[64];
	web_data_url parsed;
	size_t len = 0;
	dd_status status = web_data_url_parse(dd_string_cstr("data:text/plain;base64,SGVsbG8="), &scratch,
	                                      dd_slice_u8_make(out, sizeof out), &parsed, &len);
	web_request options;
	memset(&options, 0, sizeof options);
	const char* urls[2];
	urls[0] = "data:,Hello%20World";
	urls[1] = fetch->url;
	for (size_t i = 0; i < sizeof urls / sizeof urls[0] && status == DD_OK; ++i)
	{
		dd_pack pack = dd_pack_alloc(alloc);
		const web_response* response = NULL;
		dd_error error;
		status = web_fetch(dd_string_cstr(urls[i]), &options, &scratch, &pack, &response, &error);
		if (status == DD_OK && pack.allocated)
		{
			dd_block_free(&response->block, alloc);
		}
	}
	dd_arena_free(&scratch);
	return status;
}

static void a_fetch_and_a_data_url_survive_the_refusal_of_each_allocation(dd_test* t)
{
	web_server_canned hi = {200, "hi", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/hello", web_server_canned_route, &hi);
	char url[WEB_T_URL_BYTES];
	a_fetch fetch;
	fetch.url = web_t_url(url, web_server_port(s), "/hello");
	dd_test_refuse_each(t, fetch_through, &fetch);
	web_server_stop(s);
}

static void a_data_url_is_parsed_as_the_standard_reads_it(dd_test* t)
{
	static const struct
	{
		const char* url;
		const char* media_type;
		const char* data;
	} cases[] = {
		{"data:,Hello%20World", "text/plain;charset=US-ASCII", "Hello World"},
		{"data:text/plain;base64,SGVsbG8=", "text/plain", "Hello"},
		{"DATA:Text/HTML; Charset=UTF-8; x=1,ok", "text/html;charset=UTF-8;x=1", "ok"},
		{"data:;base64,SGk=", "text/plain;charset=US-ASCII", "Hi"},
		{"data:text/plain;charset=utf-8;charset=koi8,%zz", "text/plain;charset=utf-8", "%zz"},
		{"data:text/plain;base64,SGVs\r\nbG8", "text/plain", "Hello"},
	};
	static const char* const refused[] = {"data:text/plain;base64,@@@", "data:nocomma", "http://example.test/"};

	dd_arena scratch;
	dd_arena_init_growable(&scratch, web_t_alloc(t), 0);
	uint8_t out[128];
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		web_data_url parsed;
		memset(&parsed, 0, sizeof parsed);
		size_t len = 0;
		const dd_string url = dd_string_cstr(cases[i].url);
		if (DD_EXPECT_OK(t, web_data_url_parse(url, &scratch, dd_slice_u8_make(out, sizeof out), &parsed, &len)))
		{
			DD_EXPECT_STR(t, cases[i].media_type, parsed.media_type);
			DD_EXPECT_STR(t, cases[i].data, parsed.data);
			DD_EXPECT_EQ_U64(t, strlen(cases[i].media_type) + strlen(cases[i].data), len);
			DD_EXPECT(t, parsed.media_type.p == out);

			// One byte short: nothing written, and the length it needs.
			size_t needed = 0;
			memset(out, 0xAA, sizeof out);
			const dd_slice_u8 short_out = dd_slice_u8_make(out, len - 1);
			DD_EXPECT_STATUS(t, DD_TOO_SMALL, web_data_url_parse(url, &scratch, short_out, &parsed, &needed));
			DD_EXPECT_EQ_U64(t, len, needed);
			DD_EXPECT_EQ_U64(t, 0xAA, out[0]);
		}
	}
	for (size_t i = 0; i < sizeof refused / sizeof refused[0]; ++i)
	{
		web_data_url parsed;
		size_t len = 0;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 web_data_url_parse(dd_string_cstr(refused[i]), &scratch, dd_slice_u8_make(out, sizeof out),
		                                    &parsed, &len));
	}
	dd_arena_free(&scratch);
}

static void a_form_encodes_fields_and_a_zip_part(dd_test* t)
{
	static const uint8_t zip[] = {'P', 'K', 3, 4, 'z', 'i', 'p'};
	static const char prefix[] = "multipart/form-data; boundary=";
	const web_param fields[] = {{DD_STR("message"), DD_STR("hi there")}, {DD_STR("version"), DD_STR("Windows 11")}};
	web_form form;
	memset(&form, 0, sizeof form);
	form.fields.p = fields;
	form.fields.len = 2;
	form.file_field = dd_string_cstr("ff");
	form.file_name = dd_string_cstr("crash.zip");
	form.file = dd_view_u8_make(zip, sizeof zip);

	uint8_t out[2048];
	web_form_body body;
	memset(&body, 0, sizeof body);
	size_t len = 0;
	if (DD_EXPECT_OK(t, web_form_encode(&form, dd_slice_u8_make(out, sizeof out), &body, &len)))
	{
		DD_EXPECT_EQ_U64(t, len, body.body.len);
		DD_EXPECT(t, body.body.p == out);
		const dd_string type = body.content_type;
		const size_t prefix_len = sizeof prefix - 1;
		if (DD_EXPECT(t, type.len > prefix_len && memcmp(type.p, prefix, prefix_len) == 0))
		{
			uint8_t closing[128];
			const dd_string boundary = dd_string_make(type.p + prefix_len, type.len - prefix_len);
			DD_EXPECT(t, boundary.len + 4 <= sizeof closing);
			if (boundary.len + 4 <= sizeof closing)
			{
				closing[0] = '-';
				closing[1] = '-';
				memcpy(closing + 2, boundary.p, boundary.len);
				closing[boundary.len + 2] = '-';
				closing[boundary.len + 3] = '-';
				DD_EXPECT(t, web_t_ends_with(dd_string_of_bytes(body.body), dd_string_make(closing, boundary.len + 4)));
			}
		}
		DD_EXPECT(t, web_t_contains(body.body, "Content-Disposition: form-data; name=\"message\"\r\n"
		                                       "Content-Type: text/plain; charset=\"utf-8\"\r\n\r\nhi there\r\n"));
		DD_EXPECT(t, web_t_contains(body.body, "name=\"ff\"; filename=\"crash.zip\"\r\n"
		                                       "Content-Type: application/x-zip-compressed\r\n\r\nPK\x03\x04zip"));
	}

	// One byte short: nothing written, and the length it needs.
	if (len > 0)
	{
		size_t needed = 0;
		memset(out, 0xAA, sizeof out);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, web_form_encode(&form, dd_slice_u8_make(out, len - 1), &body, &needed));
		DD_EXPECT_EQ_U64(t, len, needed);
		DD_EXPECT_EQ_U64(t, 0xAA, out[0]);
	}

	web_form text_file = form;
	text_file.file_name = dd_string_cstr("notes.txt");
	if (DD_EXPECT_OK(t, web_form_encode(&text_file, dd_slice_u8_make(out, sizeof out), &body, &len)))
	{
		DD_EXPECT(t, web_t_contains(body.body, "filename=\"notes.txt\"\r\nContent-Type: application/octet-stream"));
	}

	const web_param quoted[] = {{DD_STR("bad\"name"), DD_STR("v")}};
	web_form refused;
	memset(&refused, 0, sizeof refused);
	refused.fields.p = quoted;
	refused.fields.len = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_form_encode(&refused, dd_slice_u8_make(out, sizeof out), &body, &len));

	web_form empty;
	memset(&empty, 0, sizeof empty);
	if (DD_EXPECT_OK(t, web_form_encode(&empty, dd_slice_u8_make(NULL, 0), &body, &len)))
	{
		DD_EXPECT_EQ_U64(t, 0, len);
		DD_EXPECT_EQ_U64(t, 0, body.body.len);
		DD_EXPECT_EQ_U64(t, 0, body.content_type.len);
	}
}

static void online_answers_at_once(dd_test* t)
{
	const uint64_t started = sys_monotonic_ns();
	(void)web_is_online();
	DD_EXPECT(t, web_t_ms_since(started) < 2000);
}

static const dd_test_case client_cases[] = {
	{"a_host_checks_its_name_agent_and_block", a_host_checks_its_name_agent_and_block},
	{"a_host_made_from_an_allocator_survives_its_refusal", a_host_made_from_an_allocator_survives_its_refusal},
	{"a_get_answers_its_status_headers_body_and_timing", a_get_answers_its_status_headers_body_and_timing},
	{"a_post_sends_its_body_and_headers", a_post_sends_its_body_and_headers},
	{"a_query_is_percent_encoded_and_appended", a_query_is_percent_encoded_and_appended},
	{"an_error_status_is_a_response", an_error_status_is_a_response},
	{"what_cannot_be_sent_safely_is_refused", what_cannot_be_sent_safely_is_refused},
	{"redirects_are_followed_and_say_where_they_led", redirects_are_followed_and_say_where_they_led},
	{"transfer_failures_are_io", transfer_failures_are_io},
	{"a_stalled_transfer_is_given_up_on", a_stalled_transfer_is_given_up_on},
	{"a_trickling_transfer_is_given_up_on_at_its_total", a_trickling_transfer_is_given_up_on_at_its_total},
	{"limits_refuse_large_bodies_and_headers", limits_refuse_large_bodies_and_headers},
	{"a_response_packs_into_the_callers_buffer_or_says_what_it_needs",
     a_response_packs_into_the_callers_buffer_or_says_what_it_needs},
	{"a_send_survives_the_refusal_of_each_allocation", a_send_survives_the_refusal_of_each_allocation},
	{"a_body_streams_through_its_sink", a_body_streams_through_its_sink},
	{"a_body_of_known_length_is_written_into_the_callers_buffer",
     a_body_of_known_length_is_written_into_the_callers_buffer},
	{"fetch_reads_http_and_data_urls", fetch_reads_http_and_data_urls},
	{"a_fetch_and_a_data_url_survive_the_refusal_of_each_allocation",
     a_fetch_and_a_data_url_survive_the_refusal_of_each_allocation},
	{"a_data_url_is_parsed_as_the_standard_reads_it", a_data_url_is_parsed_as_the_standard_reads_it},
	{"a_form_encodes_fields_and_a_zip_part", a_form_encodes_fields_and_a_zip_part},
	{"online_answers_at_once", online_answers_at_once},
};

const dd_test_suite web_client_suite = {"web.client", client_cases, sizeof client_cases / sizeof client_cases[0]};
