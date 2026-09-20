// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the asynchronous session against the local server: the callbacks of a request in their order, failures and
// their errors, cancellation and stop, the room a session has, timeouts and limits, data: URLs answered on the worker,
// the requests a session refuses, and the session's block, in the caller's memory or from its allocator. Every wait is
// bounded, so a failure ends the test instead of hanging it.

#include "web_tests.h"

#include <string.h>

// ---- What the callbacks reported -----------------------------------------------------------------------------------

typedef enum event_kind
{
	EVENT_URL = 1,
	EVENT_HEADERS,
	EVENT_DATA,
	EVENT_COMPLETE,
	EVENT_ERROR,
} event_kind;

enum
{
	EVENTS_KEPT = 32,
	TEXT_BYTES = 128,
	BODY_BYTES = 256,
	WAIT_STEP_MS = 5
};

// What a request's callbacks reported, in the order they were made, under the lock: the session's threads write it and
// the test reads it.
typedef struct collector
{
	sys_mutex lock;
	uint8_t kinds[EVENTS_KEPT];
	size_t count;
	char url[TEXT_BYTES];
	char message[TEXT_BYTES];
	char type[TEXT_BYTES];
	char range[TEXT_BYTES];
	uint8_t body[BODY_BYTES];
	size_t body_len;
	int32_t status;
	uint64_t length;
	bool finished;
	// Set before the request starts: the first piece is held this long, to play a consumer slower than the timeout.
	uint32_t first_data_delay_ms;
	// How often released was called, and the events before it.
	uint32_t released;
	size_t count_at_release;
} collector;

static void copy_text(char out[TEXT_BYTES], const dd_string text)
{
	const size_t n = text.len < TEXT_BYTES - 1 ? text.len : TEXT_BYTES - 1;
	if (n != 0)
	{
		memcpy(out, text.p, n);
	}
	out[n] = '\0';
}

static void record(collector* c, const event_kind kind)
{
	sys_mutex_lock_exclusive(&c->lock);
	if (c->count < EVENTS_KEPT)
	{
		c->kinds[c->count] = (uint8_t)kind;
	}
	++c->count;
	if (kind == EVENT_COMPLETE || kind == EVENT_ERROR)
	{
		c->finished = true;
	}
	sys_mutex_unlock_exclusive(&c->lock);
}

static void on_url(void* ctx, const dd_string url)
{
	collector* const c = (collector*)ctx;
	sys_mutex_lock_exclusive(&c->lock);
	copy_text(c->url, url);
	sys_mutex_unlock_exclusive(&c->lock);
	record(c, EVENT_URL);
}

static void on_headers(void* ctx, const int32_t status, const dd_string type, const uint64_t length,
                       const dd_string range)
{
	collector* const c = (collector*)ctx;
	sys_mutex_lock_exclusive(&c->lock);
	c->status = status;
	copy_text(c->type, type);
	copy_text(c->range, range);
	c->length = length;
	sys_mutex_unlock_exclusive(&c->lock);
	record(c, EVENT_HEADERS);
}

static void on_data(void* ctx, const dd_view_u8 bytes)
{
	collector* const c = (collector*)ctx;
	if (c->first_data_delay_ms != 0)
	{
		sys_sleep_ms(c->first_data_delay_ms);
		c->first_data_delay_ms = 0;
	}
	sys_mutex_lock_exclusive(&c->lock);
	const size_t room = BODY_BYTES - c->body_len;
	const size_t n = bytes.len < room ? bytes.len : room;
	if (n != 0)
	{
		memcpy(c->body + c->body_len, bytes.p, n);
	}
	c->body_len += n;
	sys_mutex_unlock_exclusive(&c->lock);
	record(c, EVENT_DATA);
}

static void on_complete(void* ctx)
{
	record((collector*)ctx, EVENT_COMPLETE);
}

static void on_error(void* ctx, const dd_string message)
{
	collector* const c = (collector*)ctx;
	sys_mutex_lock_exclusive(&c->lock);
	copy_text(c->message, message);
	sys_mutex_unlock_exclusive(&c->lock);
	record(c, EVENT_ERROR);
}

static void on_released(void* ctx)
{
	collector* const c = (collector*)ctx;
	sys_mutex_lock_exclusive(&c->lock);
	++c->released;
	c->count_at_release = c->count;
	sys_mutex_unlock_exclusive(&c->lock);
}

typedef bool collector_test(const collector* c);

static bool has_finished(const collector* c)
{
	return c->finished;
}

static bool has_data(const collector* c)
{
	return c->body_len != 0;
}

static bool was_released(const collector* c)
{
	return c->released != 0;
}

// Waits, for ms at most, until test holds. True when it did.
static bool wait_until(collector* c, const uint32_t ms, collector_test* test)
{
	const uint64_t started = sys_monotonic_ns();
	for (;;)
	{
		sys_mutex_lock_exclusive(&c->lock);
		const bool held = test(c);
		sys_mutex_unlock_exclusive(&c->lock);
		if (held)
		{
			return true;
		}
		if (web_t_ms_since(started) >= ms)
		{
			return false;
		}
		sys_sleep_ms(WAIT_STEP_MS);
	}
}

static bool has_event(collector* c, const event_kind kind)
{
	bool found = false;
	sys_mutex_lock_exclusive(&c->lock);
	for (size_t i = 0; i < c->count && i < EVENTS_KEPT; ++i)
	{
		found = found || c->kinds[i] == (uint8_t)kind;
	}
	sys_mutex_unlock_exclusive(&c->lock);
	return found;
}

static size_t event_count(collector* c)
{
	sys_mutex_lock_exclusive(&c->lock);
	const size_t count = c->count;
	sys_mutex_unlock_exclusive(&c->lock);
	return count;
}

// ---- Sessions and requests -----------------------------------------------------------------------------------------

static web_async_session* make_session(dd_test* t, const uint32_t requests)
{
	web_async_config config;
	memset(&config, 0, sizeof config);
	config.requests = requests;
	config.alloc = web_t_alloc(t);
	web_async_session* session = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, web_async_session_create(&config, web_t_alloc(t), &session, &error)))
	{
		dd_test_note(t, error.text);
		return NULL;
	}
	return session;
}

static void end_session(dd_test* t, web_async_session* session)
{
	web_async_session_destroy(session, web_t_alloc(t));
}

// Starts a GET of url with the callbacks into c: the status, and the request's id in *id.
static dd_status start(web_async_session* session, const char* url, const web_request* options, collector* c,
                       uint64_t* id)
{
	web_request none;
	memset(&none, 0, sizeof none);
	web_async_callbacks callbacks;
	memset(&callbacks, 0, sizeof callbacks);
	callbacks.ctx = c;
	callbacks.url = on_url;
	callbacks.headers = on_headers;
	callbacks.data = on_data;
	callbacks.complete = on_complete;
	callbacks.error = on_error;
	callbacks.released = on_released;
	dd_error error;
	return web_async_get(session, dd_string_cstr(url), options != NULL ? options : &none, &callbacks, id, &error);
}

// A route that sends its head and a first piece at once, then the rest after a stall of 3 seconds.
static web_server_script stalled_reply(void)
{
	web_server_script script;
	memset(&script, 0, sizeof script);
	script.steps[0].text = "HTTP/1.1 200 OK\r\nContent-Length: 8\r\nConnection: close\r\n\r\npart";
	script.steps[1].text = "more";
	script.steps[1].delay_ms = 3000;
	script.count = 2;
	return script;
}

// ---- The cases -----------------------------------------------------------------------------------------------------

static void a_get_delivers_url_headers_data_and_complete_in_order(dd_test* t)
{
	web_server_canned answer = {200, "async body", {NULL, 0}, "Content-Type: text/plain\r\n"};
	web_server* s = web_server_start(t);
	web_async_session* session = s != NULL ? make_session(t, 4) : NULL;
	if (session != NULL)
	{
		web_server_route(s, "/a", web_server_canned_route, &answer);
		collector c;
		memset(&c, 0, sizeof c);
		char url[WEB_T_URL_BYTES];
		uint64_t id = 0;
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), "/a"), NULL, &c, &id));
		DD_EXPECT(t, id != 0);
		if (DD_EXPECT(t, wait_until(&c, 5000, has_finished)))
		{
			sys_mutex_lock_exclusive(&c.lock);
			if (DD_EXPECT_EQ_U64(t, 4, c.count))
			{
				DD_EXPECT_EQ_U64(t, EVENT_URL, c.kinds[0]);
				DD_EXPECT_EQ_U64(t, EVENT_HEADERS, c.kinds[1]);
				DD_EXPECT_EQ_U64(t, EVENT_DATA, c.kinds[2]);
				DD_EXPECT_EQ_U64(t, EVENT_COMPLETE, c.kinds[3]);
			}
			DD_EXPECT_STR(t, url, dd_string_cstr(c.url));
			DD_EXPECT_EQ_I64(t, 200, c.status);
			DD_EXPECT_STR(t, "async body", dd_string_make(c.body, c.body_len));
			DD_EXPECT_STR(t, "text/plain", dd_string_cstr(c.type));
			DD_EXPECT_EQ_U64(t, 10, c.length);
			sys_mutex_unlock_exclusive(&c.lock);
		}
		end_session(t, session);
	}
	web_server_stop(s);
}

static void only_the_final_responses_single_content_range_is_delivered(dd_test* t)
{
	web_server_canned redirect = {302, "", {NULL, 0}, "Location: /partial\r\nContent-Range: bytes 0-3/8\r\n"};
	web_server_canned partial = {206, "rest", {NULL, 0}, "Content-Range: bytes 4-7/8\r\n"};
	web_server_canned duplicate = {206,
	                               "rest",
	                               {NULL, 0},
	                               "Content-Range: bytes 4-7/8\r\nContent-Range: bytes 4-7/8\r\n"};
	web_server_canned redirect_to_plain = {302, "", {NULL, 0}, "Location: /plain\r\nContent-Range: bytes 0-3/8\r\n"};
	web_server_canned plain = {200, "complete", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s != NULL)
	{
		web_server_route(s, "/redirect", web_server_canned_route, &redirect);
		web_server_route(s, "/partial", web_server_canned_route, &partial);
		web_server_route(s, "/duplicate", web_server_canned_route, &duplicate);
		web_server_route(s, "/stale", web_server_canned_route, &redirect_to_plain);
		web_server_route(s, "/plain", web_server_canned_route, &plain);
		const char* const paths[] = {"/redirect", "/duplicate", "/stale", "/redirect"};
		const char* const ranges[] = {"bytes 4-7/8", "", "", "bytes 0-3/8"};
		const int32_t statuses[] = {206, 206, 200, 302};
		const uint64_t lengths[] = {4, 4, 8, 0};
		for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i)
		{
			web_async_session* session = make_session(t, 1);
			if (session == NULL)
			{
				break;
			}
			collector c = {0};
			const web_request options = {.no_redirects = i == 3};
			char url[WEB_T_URL_BYTES];
			uint64_t id = 0;
			if (DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), paths[i]), &options, &c, &id)) &&
			    DD_EXPECT(t, wait_until(&c, 5000, has_finished)))
			{
				DD_EXPECT(t, has_event(&c, EVENT_COMPLETE));
				DD_EXPECT_EQ_I64(t, statuses[i], c.status);
				DD_EXPECT_EQ_U64(t, lengths[i], c.length);
				DD_EXPECT_STR(t, ranges[i], dd_string_cstr(c.range));
			}
			end_session(t, session);
		}
	}
	web_server_stop(s);
}

static void a_refused_connection_is_an_error(dd_test* t)
{
	web_async_session* session = make_session(t, 4);
	if (session != NULL)
	{
		collector c;
		memset(&c, 0, sizeof c);
		char url[WEB_T_URL_BYTES];
		uint64_t id = 0;
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_closed_port(), "/"), NULL, &c, &id));
		DD_EXPECT(t, wait_until(&c, 5000, has_finished));
		DD_EXPECT(t, has_event(&c, EVENT_ERROR));
		DD_EXPECT(t, !has_event(&c, EVENT_COMPLETE));
		end_session(t, session);
	}
}

static void a_cancel_stops_the_callbacks(dd_test* t)
{
	web_server_script slow = stalled_reply();
	web_server* s = web_server_start(t);
	web_async_session* session = s != NULL ? make_session(t, 4) : NULL;
	if (session != NULL)
	{
		web_server_route(s, "/slow", web_server_scripted_route, &slow);
		collector c;
		memset(&c, 0, sizeof c);
		char url[WEB_T_URL_BYTES];
		uint64_t id = 0;
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), "/slow"), NULL, &c, &id));
		if (DD_EXPECT(t, wait_until(&c, 5000, has_data)))
		{
			web_async_cancel(session, id);
			const size_t at_cancel = event_count(&c);
			sys_sleep_ms(500);
			DD_EXPECT_EQ_U64(t, at_cancel, event_count(&c));
			DD_EXPECT(t, !has_event(&c, EVENT_COMPLETE) && !has_event(&c, EVENT_ERROR));
		}
		end_session(t, session);
	}
	web_server_stop(s);
}

// Every request that started is released once, after its last callback, however it ended; one that was refused is not.
static void every_started_request_is_released_once(dd_test* t)
{
	web_server_canned answer = {200, "done", {NULL, 0}, NULL};
	web_server_script slow = stalled_reply();
	web_server* s = web_server_start(t);
	web_async_session* session = s != NULL ? make_session(t, 3) : NULL;
	if (session != NULL)
	{
		web_server_route(s, "/done", web_server_canned_route, &answer);
		web_server_route(s, "/slow", web_server_scripted_route, &slow);
		collector done = {0};
		collector failed = {0};
		collector cancelled = {0};
		collector refused = {0};
		char url[WEB_T_URL_BYTES];
		uint64_t a = 0;
		uint64_t b = 0;
		uint64_t c = 0;
		uint64_t d = 0;
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), "/done"), NULL, &done, &a));
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_closed_port(), "/"), NULL, &failed, &b));
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), "/slow"), NULL, &cancelled, &c));
		DD_EXPECT_STATUS(t, DD_LIMIT, start(session, web_t_url(url, web_server_port(s), "/done"), NULL, &refused, &d));
		if (DD_EXPECT(t, wait_until(&cancelled, 5000, has_data)))
		{
			web_async_cancel(session, c);
		}
		DD_EXPECT(t, wait_until(&done, 5000, was_released));
		DD_EXPECT(t, wait_until(&failed, 5000, was_released));
		DD_EXPECT(t, wait_until(&cancelled, 5000, was_released));
		end_session(t, session);
		DD_EXPECT_EQ_U64(t, 1, done.released);
		DD_EXPECT_EQ_U64(t, event_count(&done), done.count_at_release);
		DD_EXPECT(t, has_event(&done, EVENT_COMPLETE));
		DD_EXPECT_EQ_U64(t, 1, failed.released);
		DD_EXPECT_EQ_U64(t, event_count(&failed), failed.count_at_release);
		DD_EXPECT(t, has_event(&failed, EVENT_ERROR));
		DD_EXPECT_EQ_U64(t, 1, cancelled.released);
		DD_EXPECT_EQ_U64(t, event_count(&cancelled), cancelled.count_at_release);
		DD_EXPECT_EQ_U64(t, 0, refused.released);
	}
	web_server_stop(s);
}

static void a_cancel_frees_the_room_it_held(dd_test* t)
{
	web_server_script slow = stalled_reply();
	web_server_canned again = {200, "again", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	web_async_session* session = s != NULL ? make_session(t, 1) : NULL;
	if (session != NULL)
	{
		web_server_route(s, "/slow", web_server_scripted_route, &slow);
		web_server_route(s, "/again", web_server_canned_route, &again);
		collector first;
		collector refused;
		collector later;
		memset(&first, 0, sizeof first);
		memset(&refused, 0, sizeof refused);
		memset(&later, 0, sizeof later);
		char slow_url[WEB_T_URL_BYTES];
		char again_url[WEB_T_URL_BYTES];
		web_t_url(slow_url, web_server_port(s), "/slow");
		web_t_url(again_url, web_server_port(s), "/again");
		uint64_t a = 0;
		uint64_t b = 0;
		DD_EXPECT_OK(t, start(session, slow_url, NULL, &first, &a));
		if (DD_EXPECT(t, wait_until(&first, 5000, has_data)))
		{
			DD_EXPECT_STATUS(t, DD_LIMIT, start(session, again_url, NULL, &refused, &b));

			web_async_cancel(session, a);
			dd_status status = start(session, again_url, NULL, &later, &b);
			for (uint32_t i = 0; i < 300 && status == DD_LIMIT; ++i)
			{
				sys_sleep_ms(10);
				status = start(session, again_url, NULL, &later, &b);
			}
			DD_EXPECT_OK(t, status);
			DD_EXPECT(t, wait_until(&later, 5000, has_finished));
			DD_EXPECT(t, has_event(&later, EVENT_COMPLETE));
			DD_EXPECT_EQ_U64(t, 0, event_count(&refused));
		}
		end_session(t, session);
	}
	web_server_stop(s);
}

static void a_stop_cancels_every_request_and_waits(dd_test* t)
{
	web_server_script slow = stalled_reply();
	web_server_canned again = {200, "again", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	web_async_session* session = s != NULL ? make_session(t, 4) : NULL;
	if (session != NULL)
	{
		web_server_route(s, "/slow", web_server_scripted_route, &slow);
		web_server_route(s, "/again", web_server_canned_route, &again);
		collector first;
		collector second;
		collector later;
		memset(&first, 0, sizeof first);
		memset(&second, 0, sizeof second);
		memset(&later, 0, sizeof later);
		char slow_url[WEB_T_URL_BYTES];
		char again_url[WEB_T_URL_BYTES];
		web_t_url(slow_url, web_server_port(s), "/slow");
		web_t_url(again_url, web_server_port(s), "/again");
		uint64_t a = 0;
		uint64_t b = 0;
		DD_EXPECT_OK(t, start(session, slow_url, NULL, &first, &a));
		DD_EXPECT_OK(t, start(session, slow_url, NULL, &second, &b));
		if (DD_EXPECT(t, wait_until(&first, 5000, has_data)) && DD_EXPECT(t, wait_until(&second, 5000, has_data)))
		{
			web_async_stop(session);
			DD_EXPECT_EQ_U64(t, 1, first.released);
			DD_EXPECT_EQ_U64(t, 1, second.released);
			const size_t first_at = event_count(&first);
			const size_t second_at = event_count(&second);
			sys_sleep_ms(500);
			DD_EXPECT_EQ_U64(t, first_at, event_count(&first));
			DD_EXPECT_EQ_U64(t, second_at, event_count(&second));

			uint64_t c = 0;
			DD_EXPECT_OK(t, start(session, again_url, NULL, &later, &c));
			DD_EXPECT(t, wait_until(&later, 5000, has_finished));
			DD_EXPECT(t, has_event(&later, EVENT_COMPLETE));
		}
		end_session(t, session);
	}
	web_server_stop(s);
}

static void timeouts_and_limits_are_errors(dd_test* t)
{
	static char big[101];
	memset(big, 'x', 100);
	big[100] = '\0';
	web_server_script slow = stalled_reply();
	web_server_canned whole = {200, big, {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	web_async_session* session = s != NULL ? make_session(t, 4) : NULL;
	if (session != NULL)
	{
		web_server_route(s, "/slow", web_server_scripted_route, &slow);
		web_server_route(s, "/big", web_server_canned_route, &whole);
		char url[WEB_T_URL_BYTES];
		uint64_t id = 0;

		collector timed;
		memset(&timed, 0, sizeof timed);
		web_request timeout;
		memset(&timeout, 0, sizeof timeout);
		timeout.timeout_ms = 300;
		const uint64_t started = sys_monotonic_ns();
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), "/slow"), &timeout, &timed, &id));
		DD_EXPECT(t, wait_until(&timed, 2500, has_finished));
		DD_EXPECT(t, has_event(&timed, EVENT_ERROR));
		DD_EXPECT(t, web_t_ms_since(started) < 2500);

		// A server that trickles, moving within each operation's timeout, is given up on at the request's total.
		web_server_script trickle = {{{"HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nab", 0},
		                              {"cd", 700},
		                              {"ef", 700},
		                              {"gh", 700}},
		                             4};
		web_server_route(s, "/trickle", web_server_scripted_route, &trickle);
		collector totalled;
		memset(&totalled, 0, sizeof totalled);
		web_request total;
		memset(&total, 0, sizeof total);
		total.timeout_ms = 1000;
		total.total_timeout_ms = 600;
		const uint64_t trickle_started = sys_monotonic_ns();
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), "/trickle"), &total, &totalled, &id));
		DD_EXPECT(t, wait_until(&totalled, 5000, has_finished));
		DD_EXPECT(t, has_event(&totalled, EVENT_ERROR));
		DD_EXPECT(t, web_t_ms_since(trickle_started) < 1800);

		collector limited;
		memset(&limited, 0, sizeof limited);
		web_request capped;
		memset(&capped, 0, sizeof capped);
		capped.max_response_bytes = 10;
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), "/big"), &capped, &limited, &id));
		DD_EXPECT(t, wait_until(&limited, 5000, has_finished));
		DD_EXPECT(t, has_event(&limited, EVENT_ERROR));
		DD_EXPECT(t, !has_event(&limited, EVENT_COMPLETE));

		collector limited_data;
		memset(&limited_data, 0, sizeof limited_data);
		DD_EXPECT_OK(t, start(session, "data:,0123456789abcdef", &capped, &limited_data, &id));
		DD_EXPECT(t, wait_until(&limited_data, 5000, has_finished));
		DD_EXPECT(t, has_event(&limited_data, EVENT_ERROR));
		DD_EXPECT(t, !has_event(&limited_data, EVENT_COMPLETE));
		end_session(t, session);
	}
	web_server_stop(s);
}

// Where each operation carries its own deadline, as WinHTTP's does, the time a callback spends with what it was given
// is not the transfer's: a consumer slower than the timeout does not time the request out.
static void a_slow_consumer_does_not_time_the_transfer_out(dd_test* t)
{
	if (!web_t_times_each_operation())
	{
		dd_test_skip(t, "the transfer's deadline counts the consumer's time on this system");
		return;
	}
	web_server_script two;
	memset(&two, 0, sizeof two);
	two.steps[0].text = "HTTP/1.1 200 OK\r\nContent-Length: 8\r\nConnection: close\r\n\r\npart";
	two.steps[1].text = "more";
	two.count = 2;
	web_server* s = web_server_start(t);
	web_async_session* session = s != NULL ? make_session(t, 4) : NULL;
	if (session != NULL)
	{
		web_server_route(s, "/two", web_server_scripted_route, &two);
		collector c;
		memset(&c, 0, sizeof c);
		c.first_data_delay_ms = 1000;
		web_request options;
		memset(&options, 0, sizeof options);
		options.timeout_ms = 300;
		char url[WEB_T_URL_BYTES];
		uint64_t id = 0;
		DD_EXPECT_OK(t, start(session, web_t_url(url, web_server_port(s), "/two"), &options, &c, &id));
		DD_EXPECT(t, wait_until(&c, 5000, has_finished));
		DD_EXPECT(t, has_event(&c, EVENT_COMPLETE));
		DD_EXPECT(t, !has_event(&c, EVENT_ERROR));
		sys_mutex_lock_exclusive(&c.lock);
		DD_EXPECT_STR(t, "partmore", dd_string_make(c.body, c.body_len));
		sys_mutex_unlock_exclusive(&c.lock);
		end_session(t, session);
	}
	web_server_stop(s);
}

static void a_data_url_is_answered_on_the_worker(dd_test* t)
{
	web_async_session* session = make_session(t, 4);
	if (session != NULL)
	{
		collector c;
		memset(&c, 0, sizeof c);
		uint64_t id = 0;
		DD_EXPECT_OK(t, start(session, "data:,hello%20there", NULL, &c, &id));
		if (DD_EXPECT(t, wait_until(&c, 5000, has_finished)))
		{
			sys_mutex_lock_exclusive(&c.lock);
			DD_EXPECT_STR(t, "hello there", dd_string_make(c.body, c.body_len));
			DD_EXPECT_EQ_I64(t, 200, c.status);
			DD_EXPECT_STR(t, "text/plain;charset=US-ASCII", dd_string_cstr(c.type));
			DD_EXPECT(t, c.count >= 1 && c.count <= EVENTS_KEPT && c.kinds[c.count - 1] == EVENT_COMPLETE);
			sys_mutex_unlock_exclusive(&c.lock);
		}
		end_session(t, session);
	}
}

static void a_url_that_cannot_be_sent_is_reported_through_error(dd_test* t)
{
	web_async_session* session = make_session(t, 4);
	if (session != NULL)
	{
		collector c;
		memset(&c, 0, sizeof c);
		uint64_t id = 0;
		DD_EXPECT_OK(t, start(session, "ftp://example.test/x", NULL, &c, &id));
		DD_EXPECT(t, wait_until(&c, 5000, has_finished));
		DD_EXPECT(t, has_event(&c, EVENT_ERROR));
		end_session(t, session);
	}
}

static void a_url_that_cannot_be_prepared_does_not_start(dd_test* t)
{
	web_async_config config = {.requests = 1, .alloc = t->alloc};
	web_async_session* session = NULL;
	if (!DD_EXPECT_OK(t, web_async_session_create(&config, web_t_alloc(t), &session, NULL)))
	{
		return;
	}
	char url[4096] = "http://127.0.0.1:9/";
	const size_t prefix = strlen(url);
	memset(url + prefix, ' ', sizeof url - prefix - 1);
	collector c = {0};
	const web_request request = {.verb = WEB_GET};
	const web_async_callbacks callbacks = {.ctx = &c, .error = on_error};
	dd_error error = {0};
	uint64_t id = 0;
	dd_tally_refuse_nth(&t->tally, 2);
	const dd_status status = web_async_get(session, dd_string_cstr(url), &request, &callbacks, &id, &error);
	web_async_stop(session);
	t->tally.refuse_at = 0;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, status);
	DD_EXPECT(t, web_t_contains(web_t_text(error.text), "request URL could not be prepared"));
	DD_EXPECT_EQ_U64(t, 0, id);
	DD_EXPECT_EQ_U64(t, 0, event_count(&c));
	end_session(t, session);
}

static void what_it_cannot_carry_is_refused(dd_test* t)
{
	web_async_session* session = make_session(t, 4);
	if (session != NULL)
	{
		collector c;
		memset(&c, 0, sizeof c);
		uint64_t id = 0;
		const web_param line_end[] = {{DD_STR("X-Bad"), DD_STR("a\r\nInjected: 1")}};
		web_request injected;
		memset(&injected, 0, sizeof injected);
		injected.headers.p = line_end;
		injected.headers.len = 1;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, start(session, "http://127.0.0.1:9/", &injected, &c, &id));

		web_request posted;
		memset(&posted, 0, sizeof posted);
		posted.verb = WEB_POST;
		posted.body = web_t_text("x");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, start(session, "http://127.0.0.1:9/", &posted, &c, &id));

		sys_sleep_ms(100);
		DD_EXPECT_EQ_U64(t, 0, event_count(&c));
		end_session(t, session);
	}
}

static void a_session_checks_its_config_and_block(dd_test* t)
{
	web_async_config config;
	memset(&config, 0, sizeof config);
	config.alloc = web_t_alloc(t);
	web_async_session* session = NULL;
	dd_error error;

	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_async_session_create(&config, web_t_alloc(t), &session, &error));
	config.requests = 1025;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_async_session_create(&config, web_t_alloc(t), &session, &error));
	config.requests = 1;
	config.user_agent = dd_string_cstr("bad\x01"
	                                   "agent");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_async_session_create(&config, web_t_alloc(t), &session, &error));
	config.user_agent = dd_string_make(NULL, 0);
	config.alloc = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_async_session_create(&config, web_t_alloc(t), &session, &error));
	DD_EXPECT_EQ_U64(t, 0, web_async_session_size(&config));
	DD_EXPECT(t, session == NULL);

	// A session in the caller's block: one byte short is too small, and the block it needs makes one.
	config.alloc = web_t_alloc(t);
	const size_t size = web_async_session_size(&config);
	uint8_t* const block = size != 0 ? (uint8_t*)dd_alloc(web_t_alloc(t), size) : NULL;
	if (DD_EXPECT(t, block != NULL))
	{
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 web_async_session_init(dd_slice_u8_make(block, size - 1), &config, &session, &error));
		DD_EXPECT(t, session == NULL);
		if (DD_EXPECT_OK(t, web_async_session_init(dd_slice_u8_make(block, size), &config, &session, &error)))
		{
			DD_EXPECT(t, (void*)session == (void*)block);
			collector c;
			memset(&c, 0, sizeof c);
			uint64_t id = 0;
			DD_EXPECT_OK(t, start(session, "data:,in%20place", NULL, &c, &id));
			if (DD_EXPECT(t, wait_until(&c, 5000, has_finished)))
			{
				sys_mutex_lock_exclusive(&c.lock);
				DD_EXPECT_STR(t, "in place", dd_string_make(c.body, c.body_len));
				sys_mutex_unlock_exclusive(&c.lock);
			}
			web_async_session_fini(session);
		}
		dd_free(web_t_alloc(t), block, size);
	}
	web_async_session_fini(NULL);
	web_async_session_destroy(NULL, web_t_alloc(t));
}

static dd_status make_and_destroy_a_session(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	web_async_config config;
	memset(&config, 0, sizeof config);
	config.requests = 2;
	config.alloc = alloc;
	web_async_session* session = NULL;
	dd_error error;
	const dd_status status = web_async_session_create(&config, alloc, &session, &error);
	if (status == DD_OK)
	{
		web_async_session_destroy(session, alloc);
	}
	return status;
}

static void a_session_made_from_an_allocator_survives_its_refusal(dd_test* t)
{
	dd_test_refuse_each(t, make_and_destroy_a_session, NULL);
}

static const dd_test_case async_cases[] = {
	{"only_the_final_responses_single_content_range_is_delivered",
     only_the_final_responses_single_content_range_is_delivered},
	{"a_get_delivers_url_headers_data_and_complete_in_order", a_get_delivers_url_headers_data_and_complete_in_order},
	{"a_refused_connection_is_an_error", a_refused_connection_is_an_error},
	{"a_cancel_stops_the_callbacks", a_cancel_stops_the_callbacks},
	{"every_started_request_is_released_once", every_started_request_is_released_once},
	{"a_cancel_frees_the_room_it_held", a_cancel_frees_the_room_it_held},
	{"a_stop_cancels_every_request_and_waits", a_stop_cancels_every_request_and_waits},
	{"timeouts_and_limits_are_errors", timeouts_and_limits_are_errors},
	{"a_slow_consumer_does_not_time_the_transfer_out", a_slow_consumer_does_not_time_the_transfer_out},
	{"a_data_url_is_answered_on_the_worker", a_data_url_is_answered_on_the_worker},
	{"a_url_that_cannot_be_sent_is_reported_through_error", a_url_that_cannot_be_sent_is_reported_through_error},
	{"a_url_that_cannot_be_prepared_does_not_start", a_url_that_cannot_be_prepared_does_not_start},
	{"what_it_cannot_carry_is_refused", what_it_cannot_carry_is_refused},
	{"a_session_checks_its_config_and_block", a_session_checks_its_config_and_block},
	{"a_session_made_from_an_allocator_survives_its_refusal", a_session_made_from_an_allocator_survives_its_refusal},
};

const dd_test_suite web_async_suite = {"web.async", async_cases, sizeof async_cases / sizeof async_cases[0]};
