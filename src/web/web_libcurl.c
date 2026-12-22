// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: web's transfers over the system's libcurl, on Linux and macOS: the policy every transfer is made under, the
// synchronous client's handles - a host keeps a few idle ones, a request takes one for its transfer - and the
// asynchronous session's multi handle, which its worker drives and wakes. Calls to libcurl are made here and nowhere
// else.

#include "web_internal.h"

#include <curl/curl.h>

#include <limits.h>
#include <stdio.h>
#include <string.h>

_Static_assert(CURL_ERROR_SIZE <= WEB_ERROR_BYTES, "libcurl's error text fits a slot");

enum
{
	WEB_CURL_IDLE_HANDLES = 4,
};

_Static_assert(WEB_CURL_IDLE_HANDLES * 2 <= WEB_HOST_NATIVE, "host holds idle handle pairs");

// libcurl's global state is made once, before any handle exists, and is not set up while another thread uses it.
static sys_mutex curl_lock;
static bool curl_started;
static bool curl_ok;

static bool curl_ready(void)
{
	bool ready = false;
	sys_mutex_lock_exclusive(&curl_lock);
	if (!curl_started)
	{
		curl_ok = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
		curl_started = true;
	}
	ready = curl_ok;
	sys_mutex_unlock_exclusive(&curl_lock);
	return ready;
}

static CURLcode first_failure(const CURLcode so_far, const CURLcode next)
{
	return so_far != CURLE_OK ? so_far : next;
}

static long curl_timeout(const uint64_t timeout)
{
	return timeout > (uint64_t)LONG_MAX ? LONG_MAX : (long)timeout;
}

// The options every transfer is made under, synchronous or not: the user agent, redirects followed to ten but never
// from a secure host to an insecure address, TLS 1.2 or later checked against the system's authorities, the
// environment's proxy except for this machine, and an end to a transfer that does not connect or moves no data for the
// timeout. error is libcurl's error buffer for the handle. False where an option was refused: nothing is sent with part
// of its settings.
static bool apply_policy(CURL* easy, const bool secure, const bool loopback, const char* agent,
                         const uint32_t timeout_ms, const bool no_redirects, char* error)
{
	const long connect_ms = curl_timeout(timeout_ms);
	// A stall is measured in whole seconds, and a stall shorter than a second is still at least one.
	const long stall_s = curl_timeout(((uint64_t)timeout_ms + 999u) / 1000u);

	CURLcode code = curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, error);
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_NOSIGNAL, (long)1));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_USERAGENT, agent));

	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, (long)(no_redirects ? 0 : 1)));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_MAXREDIRS, (long)10));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https"));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, secure ? "https" : "http,https"));

	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, (long)1));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, (long)2));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2));

	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, connect_ms));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, (long)1));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, stall_s));

	if (loopback)
	{
		code = first_failure(code, curl_easy_setopt(easy, CURLOPT_PROXY, ""));
	}
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_SUPPRESS_CONNECT_HEADERS, (long)1));
	return code == CURLE_OK;
}

// The header lines of a request, as libcurl takes them: each one a C string of its own, in the arena. An empty-value
// header is sent as "Name;" so libcurl transmits it instead of suppressing it. A POST that names no type gets a blank
// one, which stops libcurl from calling its body a form, and a POST never waits for "100 Continue".
static struct curl_slist* header_list(const dd_string lines, const bool post, const bool names_type, dd_arena* arena,
                                      bool* ok)
{
	struct curl_slist* list = NULL;
	*ok = true;

	size_t at = 0;
	while (at < lines.len)
	{
		size_t end = at;
		while (end + 1 < lines.len && !(lines.p[end] == '\r' && lines.p[end + 1] == '\n'))
		{
			++end;
		}
		const dd_string line = ld_string_make(lines.p + at, end - at);
		at = end + 2;

		size_t colon = 0;
		while (colon < line.len && line.p[colon] != ':')
		{
			++colon;
		}
		bool empty_value = colon < line.len;
		for (size_t j = colon + 1; empty_value && j < line.len; ++j)
		{
			if (line.p[j] != ' ' && line.p[j] != '\t')
			{
				empty_value = false;
			}
		}

		const char* header_text = NULL;
		if (empty_value)
		{
			uint8_t* const text = (uint8_t*)dd_arena_alloc_uninit(arena, colon + 2, 1);
			if (text == NULL)
			{
				*ok = false;
				break;
			}
			memcpy(text, line.p, colon);
			text[colon] = ';';
			text[colon + 1] = 0;
			header_text = (const char*)text;
		}
		else
		{
			const dd_string copy = dd_arena_string(arena, line);
			if (copy.p == NULL && line.len != 0)
			{
				*ok = false;
				break;
			}
			header_text = copy.p != NULL ? (const char*)copy.p : "";
		}

		struct curl_slist* const next = curl_slist_append(list, header_text);
		if (next == NULL)
		{
			*ok = false;
			break;
		}
		list = next;
	}

	if (*ok && post)
	{
		if (!names_type)
		{
			struct curl_slist* const next = curl_slist_append(list, "Content-Type:");
			if (next == NULL)
			{
				*ok = false;
			}
			else
			{
				list = next;
			}
		}
		if (*ok)
		{
			struct curl_slist* const next = curl_slist_append(list, "Expect:");
			if (next == NULL)
			{
				*ok = false;
			}
			else
			{
				list = next;
			}
		}
	}
	if (!*ok)
	{
		curl_slist_free_all(list);
		return NULL;
	}
	return list;
}

static bool request_names_type(const web_request* request)
{
	for (size_t i = 0; i < request->headers.len; ++i)
	{
		if (web_ieq(request->headers.p[i].name, dd_string_cstr("Content-Type")))
		{
			return true;
		}
	}
	return false;
}

// ---- Synchronous transfers ----------------------------------------------------------------------------------------

// A synchronous transfer's callbacks write into its draft, and record when it last moved: the watch in perform_watched
// reads that to end a transfer that has stalled.
typedef struct curl_sync
{
	web_xfer* x;
	uint64_t moved_ns;
} curl_sync;

static size_t sync_header(char* data, const size_t size, const size_t count, void* user)
{
	curl_sync* const sync = (curl_sync*)user;
	const size_t length = size * count;
	sync->moved_ns = web_now_ns();
	return web_xfer_header(sync->x, ld_view_u8_make((const uint8_t*)data, length)) == DD_OK ? length : 0;
}

static size_t sync_body(char* data, const size_t size, const size_t count, void* user)
{
	curl_sync* const sync = (curl_sync*)user;
	const size_t length = size * count;
	sync->moved_ns = web_now_ns();
	return web_xfer_body(sync->x, ld_view_u8_make((const uint8_t*)data, length)) == DD_OK ? length : 0;
}

// Performs a synchronous transfer on its pooled {multi, easy} pair, and ends it once it has moved for nothing for
// timeout_ms, or at total_ns (zero for none) however it moves. libcurl's own speed check is not what ends it: this loop
// runs the transfer and is woken at the transfer's
// deadline, and at libcurl's next timer, so a stall is ended on time whatever libcurl does with its limits. *timed_out
// says that the deadline ended it, and *cancelled that a request for cancel did; when cancel is given, the loop wakes
// at least every 100 milliseconds to look for one.
static CURLcode perform_watched(CURLM* multi, CURL* easy, const uint32_t timeout_ms, const uint64_t total_ns,
                                curl_sync* sync, const sys_cancel* cancel, bool* timed_out, bool* cancelled)
{
	*timed_out = false;
	*cancelled = false;
	if (curl_multi_add_handle(multi, easy) != CURLM_OK)
	{
		return CURLE_FAILED_INIT;
	}

	CURLcode result = CURLE_OK;
	bool done = false;
	sync->moved_ns = web_now_ns();
	while (!done)
	{
		int running = 0;
		const CURLMcode mcode = curl_multi_perform(multi, &running);
		if (mcode != CURLM_OK && mcode != CURLM_CALL_MULTI_PERFORM)
		{
			result = CURLE_RECV_ERROR;
			break;
		}
		for (int left = 0;;)
		{
			const CURLMsg* const message = curl_multi_info_read(multi, &left);
			if (message == NULL)
			{
				break;
			}
			if (message->msg == CURLMSG_DONE && message->easy_handle == easy)
			{
				result = message->data.result;
				done = true;
			}
		}
		if (done)
		{
			break;
		}
		if (sys_cancel_requested(cancel))
		{
			*cancelled = true;
			result = CURLE_ABORTED_BY_CALLBACK;
			break;
		}

		const uint64_t now = web_now_ns();
		const uint64_t deadline = web_within_total(sync->moved_ns + (uint64_t)timeout_ms * 1000000u, total_ns);
		if (now >= deadline)
		{
			*timed_out = true;
			result = CURLE_OPERATION_TIMEDOUT;
			break;
		}

		uint64_t wait_ms = (deadline - now) / 1000000u + 1u;
		if (cancel != NULL && wait_ms > 100u)
		{
			wait_ms = 100u;
		}
		if (wait_ms > (uint64_t)INT32_MAX)
		{
			wait_ms = (uint64_t)INT32_MAX;
		}
		int32_t wait = (int32_t)wait_ms;
		long next_timer = -1;
		if (curl_multi_timeout(multi, &next_timer) == CURLM_OK && next_timer >= 0 && next_timer < (long)wait)
		{
			wait = (int32_t)next_timer;
		}
		if (curl_multi_poll(multi, NULL, 0, wait, NULL) != CURLM_OK)
		{
			sys_sleep_ms(10);
		}
	}

	curl_multi_remove_handle(multi, easy);
	return result;
}

typedef struct curl_pair
{
	CURL* easy;
	CURLM* multi;
} curl_pair;

// Keeping the multi handle paired with the easy handle keeps libcurl's connection cache alive across transfers.
static curl_pair take_pair(web_host* host)
{
	curl_pair pair = {NULL, NULL};
	sys_mutex_lock_exclusive(&host->lock);
	if (host->idle != 0)
	{
		--host->idle;
		pair.easy = (CURL*)host->native[host->idle * 2];
		pair.multi = (CURLM*)host->native[host->idle * 2 + 1];
		host->native[host->idle * 2] = NULL;
		host->native[host->idle * 2 + 1] = NULL;
	}
	sys_mutex_unlock_exclusive(&host->lock);
	if (pair.easy == NULL)
	{
		pair.easy = curl_easy_init();
		pair.multi = pair.easy != NULL ? curl_multi_init() : NULL;
		if (pair.multi == NULL && pair.easy != NULL)
		{
			curl_easy_cleanup(pair.easy);
			pair.easy = NULL;
		}
	}
	return pair;
}

static void close_pair(const curl_pair pair)
{
	if (pair.easy != NULL)
	{
		curl_easy_cleanup(pair.easy);
	}
	if (pair.multi != NULL)
	{
		curl_multi_cleanup(pair.multi);
	}
}

// Only a handle pair whose transfer succeeded comes back: the connection of a failed one is not worth keeping.
static void return_pair(web_host* host, const curl_pair pair)
{
	curl_easy_reset(pair.easy);
	bool kept = false;
	sys_mutex_lock_exclusive(&host->lock);
	if (host->idle < WEB_CURL_IDLE_HANDLES)
	{
		host->native[host->idle * 2] = pair.easy;
		host->native[host->idle * 2 + 1] = pair.multi;
		++host->idle;
		kept = true;
	}
	sys_mutex_unlock_exclusive(&host->lock);
	if (!kept)
	{
		close_pair(pair);
	}
}

dd_status web_backend_host_open(web_host* host, dd_error* error)
{
	(void)host;
	if (curl_ready())
	{
		return DD_OK;
	}
	return web_fail(error, DD_IO, "libcurl did not start");
}

void web_backend_host_close(web_host* host)
{
	sys_mutex_lock_exclusive(&host->lock);
	while (host->idle != 0)
	{
		--host->idle;
		curl_pair pair;
		pair.easy = (CURL*)host->native[host->idle * 2];
		pair.multi = (CURLM*)host->native[host->idle * 2 + 1];
		host->native[host->idle * 2] = NULL;
		host->native[host->idle * 2 + 1] = NULL;
		close_pair(pair);
	}
	sys_mutex_unlock_exclusive(&host->lock);
}

dd_status web_backend_transfer(web_host* host, web_xfer* x, dd_error* error)
{
	if (!curl_ready())
	{
		return web_fail(error, DD_IO, "libcurl did not start");
	}

	dd_string url = {NULL, 0};
	if (web_host_url(host, x->target, x->arena, &url) != DD_OK)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the URL");
	}
	const dd_string agent_copy = dd_arena_string(x->arena, host->user_agent);
	if (agent_copy.p == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the user agent");
	}

	const bool post = x->request->verb == WEB_POST;
	bool lines_ok = true;
	struct curl_slist* headers = header_list(x->headers, post, request_names_type(x->request), x->arena, &lines_ok);
	if (!lines_ok)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the headers");
	}

	const curl_pair pair = take_pair(host);
	if (pair.easy == NULL)
	{
		curl_slist_free_all(headers);
		return web_fail(error, DD_NO_MEMORY, "no handle for the transfer");
	}

	char errbuf[CURL_ERROR_SIZE];
	memset(errbuf, 0, sizeof errbuf);
	const uint32_t timeout = web_request_timeout(x->request);
	static const uint8_t no_body[1] = {0};
	const uint8_t* body = x->body.p != NULL ? x->body.p : no_body;
	curl_sync watch = {x, 0};

	CURLcode code = CURLE_OK;
	if (apply_policy(pair.easy, !host->plain_http, host->loopback, (const char*)agent_copy.p, timeout,
	                 x->request->no_redirects, errbuf))
	{
		code = curl_easy_setopt(pair.easy, CURLOPT_URL, (const char*)url.p);
		if (code == CURLE_OK && headers != NULL)
		{
			code = curl_easy_setopt(pair.easy, CURLOPT_HTTPHEADER, headers);
		}
		if (code == CURLE_OK && post)
		{
			code = first_failure(curl_easy_setopt(pair.easy, CURLOPT_POST, (long)1),
			                     curl_easy_setopt(pair.easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)x->body.len));
			code = first_failure(code, curl_easy_setopt(pair.easy, CURLOPT_POSTFIELDS, (const char*)body));
		}
		code = first_failure(code, curl_easy_setopt(pair.easy, CURLOPT_HEADERFUNCTION, sync_header));
		code = first_failure(code, curl_easy_setopt(pair.easy, CURLOPT_HEADERDATA, (void*)&watch));
		code = first_failure(code, curl_easy_setopt(pair.easy, CURLOPT_WRITEFUNCTION, sync_body));
		code = first_failure(code, curl_easy_setopt(pair.easy, CURLOPT_WRITEDATA, (void*)&watch));
	}
	else
	{
		code = CURLE_FAILED_INIT;
	}

	dd_status status = DD_OK;
	bool timed_out = false;
	bool cancelled = false;
	if (code == CURLE_OK)
	{
		code = perform_watched(pair.multi, pair.easy, timeout, web_total_deadline(x->started_ns, x->request), &watch,
		                       x->request->cancel, &timed_out, &cancelled);
	}
	if (timed_out)
	{
		snprintf(errbuf, sizeof errbuf, "%s", "the transfer timed out");
	}
	if (cancelled)
	{
		snprintf(errbuf, sizeof errbuf, "%s", "the transfer was cancelled");
	}

	if (code == CURLE_OK)
	{
		// Where the transfer ended, after any redirect; the request's own URL when libcurl names none.
		const char* effective = NULL;
		if (curl_easy_getinfo(pair.easy, CURLINFO_EFFECTIVE_URL, &effective) == CURLE_OK && effective != NULL)
		{
			x->url = dd_arena_string(x->arena, dd_string_cstr(effective));
			if (x->url.p == NULL)
			{
				close_pair(pair);
				curl_slist_free_all(headers);
				return web_fail(error, DD_NO_MEMORY, "no memory for the URL the transfer ended at");
			}
		}
		if (x->url.p == NULL)
		{
			x->url = url;
		}
		curl_slist_free_all(headers);
		return_pair(host, pair);
		return DD_OK;
	}

	// What a callback refused is the reason; otherwise libcurl's words, and the connection is not kept.
	status = x->failure != DD_OK ? x->failure : DD_IO;
	if (x->failure == DD_OK)
	{
		web_fail(error, DD_IO, errbuf[0] != 0 ? errbuf : curl_easy_strerror(code));
	}
	close_pair(pair);
	curl_slist_free_all(headers);
	return status;
}

// ---- The asynchronous session -------------------------------------------------------------------------------------

// The status of a status line, "HTTP/1.1 200 OK" or "HTTP/2 200": its three digits, or 0.
static int32_t status_of_line(const char* data, const size_t length)
{
	size_t space = 0;
	while (space < length && data[space] != ' ')
	{
		++space;
	}
	int32_t status = 0;
	size_t digits = 0;
	while (space + 1 + digits < length && digits < 3 && data[space + 1 + digits] >= '0' &&
	       data[space + 1 + digits] <= '9')
	{
		status = status * 10 + (data[space + 1 + digits] - '0');
		++digits;
	}
	return digits != 0 ? status : 0;
}

static bool blank_text(const char* data, const size_t length)
{
	for (size_t i = 0; i < length; ++i)
	{
		if (data[i] != ' ' && data[i] != '\t' && data[i] != '\r' && data[i] != '\n')
		{
			return false;
		}
	}
	return true;
}

// Trims ASCII blanks from both ends of a header's value or name.
static dd_string trim_line(dd_string text)
{
	while (text.len != 0 && (text.p[0] == ' ' || text.p[0] == '\t' || text.p[0] == '\r' || text.p[0] == '\n'))
	{
		text.p++;
		text.len--;
	}
	while (text.len != 0 && (text.p[text.len - 1] == ' ' || text.p[text.len - 1] == '\t' ||
	                         text.p[text.len - 1] == '\r' || text.p[text.len - 1] == '\n'))
	{
		text.len--;
	}
	return text;
}

// The URL a transfer is at, which libcurl follows its redirects to; the one asked for where it cannot say.
static dd_string effective_url(web_async_slot* slot)
{
	const char* where = NULL;
	if (slot->native[0] != NULL &&
	    curl_easy_getinfo((CURL*)slot->native[0], CURLINFO_EFFECTIVE_URL, &where) == CURLE_OK && where != NULL)
	{
		const dd_string copy = dd_arena_string(&slot->arena, dd_string_cstr(where));
		if (copy.p != NULL)
		{
			return copy;
		}
	}
	return slot->url.url;
}

// libcurl may not have published its getinfo values yet when it calls back at the end of the headers.
static bool send_headers_once(web_async_slot* slot)
{
	if (slot->headers_sent)
	{
		return !web_async_is_cancelled(slot);
	}

	const uint64_t length = slot->has_length && !slot->transfer_encoded && !slot->content_encoded ? slot->content_length
	                                                                                              : 0;
	web_async_report_headers(slot, slot->status, slot->content_type, length, slot->content_range, effective_url(slot));
	return !web_async_is_cancelled(slot);
}

// Gives a transfer its timeout again from now: it has moved, so the deadline that ends a stall is pushed on, but never
// past the request's total deadline.
static void moved(web_async_slot* slot)
{
	slot->deadline_ns = web_within_total(web_now_ns() + (uint64_t)slot->timeout_ms * 1000000u, slot->total_deadline_ns);
}

static size_t async_header(char* data, const size_t size, const size_t count, void* user)
{
	web_async_slot* const slot = (web_async_slot*)user;
	const size_t length = size * count;
	if (web_async_is_cancelled(slot))
	{
		return 0;
	}
	moved(slot);

	// The answer to a redirect, or to a proxy, is not the response: the last block of headers is.
	if (web_ieq_prefix(ld_string_make((const uint8_t*)data, length), "HTTP/"))
	{
		slot->status = status_of_line(data, length);
		slot->content_type = ld_string_make(NULL, 0);
		slot->content_range = ld_string_make(NULL, 0);
		slot->content_length = 0;
		slot->has_length = false;
		slot->bad_length = false;
		slot->transfer_encoded = false;
		slot->content_encoded = false;
		slot->has_range = false;
		slot->names_location = false;
		slot->header_bytes = 0;
	}
	if (slot->max_header_bytes != 0 &&
	    (slot->header_bytes > slot->max_header_bytes || length > slot->max_header_bytes - slot->header_bytes))
	{
		web_async_report_error(slot, dd_string_cstr("the response's headers passed a limit the request set"));
		slot->reported = true;
		return 0;
	}
	slot->header_bytes += length;

	if (blank_text(data, length))
	{
		// An interim answer, a redirect libcurl follows, and trailers after the response are not the response's
		// headers.
		if (slot->headers_sent || slot->status < 200 ||
		    (slot->names_location && slot->status >= 300 && slot->status < 400))
		{
			return length;
		}
		if (!slot->transfer_encoded && !slot->content_encoded && slot->has_length && slot->status != 204 &&
		    slot->status != 304 && slot->max_response_bytes != 0 && slot->content_length > slot->max_response_bytes)
		{
			web_async_report_error(slot, dd_string_cstr("the response passed a limit the request set"));
			slot->reported = true;
			return 0;
		}
		send_headers_once(slot);
		return length;
	}

	const dd_string line = trim_line(ld_string_make((const uint8_t*)data, length));
	size_t colon = 0;
	while (colon < line.len && line.p[colon] != ':')
	{
		++colon;
	}
	if (colon == line.len)
	{
		return length;
	}

	const dd_string name = trim_line(ld_string_make(line.p, colon));
	const dd_string value = trim_line(ld_string_make(line.p + colon + 1, line.len - colon - 1));
	if (web_ieq(name, dd_string_cstr("Content-Type")))
	{
		const dd_string copy = dd_arena_string(&slot->arena, value);
		if (copy.p == NULL && value.len != 0)
		{
			web_async_report_error(slot, dd_string_cstr("no memory for the response headers"));
			slot->reported = true;
			return 0;
		}
		slot->content_type = copy;
	}
	else if (web_ieq(name, dd_string_cstr("Content-Range")))
	{
		if (slot->has_range)
		{
			slot->content_range = ld_string_make(NULL, 0);
		}
		else
		{
			const dd_string copy = dd_arena_string(&slot->arena, value);
			if (copy.p == NULL && value.len != 0)
			{
				web_async_report_error(slot, dd_string_cstr("no memory for the response headers"));
				slot->reported = true;
				return 0;
			}
			slot->content_range = copy;
		}
		slot->has_range = true;
	}
	else if (web_ieq(name, dd_string_cstr("Content-Length")))
	{
		uint64_t parsed = 0;
		if (!web_parse_decimal_u64(value, &parsed) || (slot->has_length && slot->content_length != parsed))
		{
			slot->bad_length = true;
			web_async_report_error(slot, dd_string_cstr("the response's length is not one length"));
			slot->reported = true;
			return 0;
		}
		slot->has_length = true;
		slot->content_length = parsed;
	}
	else if (web_ieq(name, dd_string_cstr("Transfer-Encoding")))
	{
		slot->transfer_encoded |= value.len != 0 && !web_ieq(value, dd_string_cstr("identity"));
	}
	else if (web_ieq(name, dd_string_cstr("Content-Encoding")))
	{
		slot->content_encoded |= value.len != 0 && !web_ieq(value, dd_string_cstr("identity"));
	}
	else if (web_ieq(name, dd_string_cstr("Location")))
	{
		slot->names_location = value.len != 0;
	}
	return length;
}

static size_t async_body(char* data, const size_t size, const size_t count, void* user)
{
	web_async_slot* const slot = (web_async_slot*)user;
	const size_t length = size * count;
	if (web_async_is_cancelled(slot))
	{
		return 0;
	}
	moved(slot);
	if (!send_headers_once(slot))
	{
		return 0;
	}

	const uint64_t max = slot->max_response_bytes;
	if (max != 0 && (slot->received > max || (uint64_t)length > max - slot->received))
	{
		web_async_report_error(slot, dd_string_cstr("the response passed a limit the request set"));
		slot->reported = true;
		return 0;
	}
	slot->received += length;

	web_async_report_data(slot, ld_view_u8_make((const uint8_t*)data, length));
	return web_async_is_cancelled(slot) ? 0 : length;
}

// Ends a transfer: removes its handle, delivers what its outcome says, and lets the request go. The handle and the
// header list are freed here, after the last callback that might read them.
static void finish_transfer(web_async_session* s, web_async_slot* slot, const CURLcode code)
{
	CURLM* const multi = (CURLM*)s->native[0];
	CURL* const easy = (CURL*)slot->native[0];
	struct curl_slist* const headers = (struct curl_slist*)slot->native[1];

	if (code == CURLE_OK)
	{
		if (send_headers_once(slot))
		{
			web_async_report_complete(slot);
		}
	}
	else if (!slot->reported)
	{
		const char* text = slot->error[0] != 0 ? slot->error : curl_easy_strerror(code);
		web_async_report_error(slot, dd_string_cstr(text));
	}

	curl_multi_remove_handle(multi, easy);
	curl_easy_cleanup(easy);
	curl_slist_free_all(headers);
	web_async_release(slot);
}

dd_status web_backend_session_open(web_async_session* s, dd_error* error)
{
	if (!curl_ready())
	{
		return web_fail(error, DD_IO, "libcurl did not start");
	}
	CURLM* const multi = curl_multi_init();
	if (multi == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "libcurl made no multi handle");
	}
	s->native[0] = multi;
	return DD_OK;
}

void web_backend_session_close(web_async_session* s)
{
	curl_multi_cleanup((CURLM*)s->native[0]);
	s->native[0] = NULL;
}

dd_status web_backend_start(web_async_session* s, web_async_slot* slot)
{
	CURL* const easy = curl_easy_init();
	if (easy == NULL)
	{
		return DD_NO_MEMORY;
	}

	const dd_string agent = dd_arena_string(&slot->arena, s->user_agent);
	if (agent.p == NULL)
	{
		curl_easy_cleanup(easy);
		return DD_NO_MEMORY;
	}

	bool lines_ok = true;
	struct curl_slist* headers = header_list(slot->headers, false, false, &slot->arena, &lines_ok);
	if (!lines_ok)
	{
		curl_easy_cleanup(easy);
		return DD_NO_MEMORY;
	}

	slot->error[0] = 0;
	const bool configured = apply_policy(easy, slot->url.secure, web_is_loopback(slot->url.host), (const char*)agent.p,
	                                     slot->timeout_ms, slot->no_redirects, slot->error);
	CURLcode code = configured ? CURLE_OK : CURLE_FAILED_INIT;
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_URL, (const char*)slot->url.url.p);
	}
	if (code == CURLE_OK && headers != NULL)
	{
		code = curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
	}
	// A compressed answer is taken and inflated, as the Windows session has WinHTTP do.
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, ""));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_PRIVATE, (void*)slot));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, async_header));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_HEADERDATA, (void*)slot));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, async_body));
	code = first_failure(code, curl_easy_setopt(easy, CURLOPT_WRITEDATA, (void*)slot));

	if (code != CURLE_OK || curl_multi_add_handle((CURLM*)s->native[0], easy) != CURLM_OK)
	{
		curl_easy_cleanup(easy);
		curl_slist_free_all(headers);
		return DD_IO;
	}

	moved(slot);
	slot->native[0] = easy;
	slot->native[1] = headers;
	return DD_OK;
}

void web_backend_cancel(web_async_session* s, web_async_slot* slot, const uint64_t id)
{
	// The worker sees the cancelled request on its next pass, and drops its transfer then.
	(void)s;
	(void)slot;
	(void)id;
}

void web_backend_wake(web_async_session* s)
{
	if (s->native[0] != NULL)
	{
		curl_multi_wakeup((CURLM*)s->native[0]);
	}
}

void web_backend_pump(web_async_session* s, const uint32_t wait_ms)
{
	CURLM* const multi = (CURLM*)s->native[0];
	sys_mutex_lock_exclusive(&s->lock);
	const uint32_t span = s->span;
	sys_mutex_unlock_exclusive(&s->lock);

	// A cancelled transfer leaves at once, closing its connection, and what its callbacks hold goes with it.
	for (uint32_t i = 0; i < span; ++i)
	{
		web_async_slot* const slot = &s->slots[i];
		sys_mutex_lock_exclusive(&s->lock);
		const bool in_flight = slot->state == WEB_SLOT_RUNNING && slot->native[0] != NULL;
		sys_mutex_unlock_exclusive(&s->lock);
		if (!in_flight || !web_async_is_cancelled(slot))
		{
			continue;
		}

		CURL* const easy = (CURL*)slot->native[0];
		struct curl_slist* const headers = (struct curl_slist*)slot->native[1];
		curl_multi_remove_handle(multi, easy);
		curl_easy_cleanup(easy);
		curl_slist_free_all(headers);
		web_async_release(slot);
	}

	int running = 0;
	const CURLMcode mcode = curl_multi_perform(multi, &running);

	// Each transfer that finished is found directly through its handle's private slot pointer, until none is left.
	for (;;)
	{
		int left = 0;
		const CURLMsg* message = curl_multi_info_read(multi, &left);
		if (message == NULL)
		{
			break;
		}
		if (message->msg != CURLMSG_DONE)
		{
			continue;
		}

		CURL* const easy = message->easy_handle;
		const CURLcode code = message->data.result;
		char* priv = NULL;
		web_async_slot* found = NULL;
		if (curl_easy_getinfo(easy, CURLINFO_PRIVATE, &priv) == CURLE_OK && priv != NULL)
		{
			found = (web_async_slot*)priv;
		}
		if (found != NULL)
		{
			finish_transfer(s, found, code);
		}
	}

	// A transfer that has moved for nothing for its timeout is ended here, whatever libcurl's own limits say: its
	// deadline is pushed on by each callback, so this only ends one that has been silent since its last movement. The
	// wait is the nearest of those deadlines, libcurl's next timer and the worker's bound, so a stall is noticed on
	// time. A wake-up ends it at once.
	const uint64_t now = web_now_ns();
	uint64_t nearest = 0;
	for (uint32_t i = 0; i < span; ++i)
	{
		web_async_slot* const slot = &s->slots[i];
		sys_mutex_lock_exclusive(&s->lock);
		const bool in_flight = slot->state == WEB_SLOT_RUNNING && slot->native[0] != NULL;
		sys_mutex_unlock_exclusive(&s->lock);
		if (!in_flight || slot->deadline_ns == 0)
		{
			continue;
		}

		if (now >= slot->deadline_ns)
		{
			snprintf(slot->error, sizeof slot->error, "%s", "the transfer timed out");
			finish_transfer(s, slot, CURLE_OPERATION_TIMEDOUT);
		}
		else if (nearest == 0 || slot->deadline_ns < nearest)
		{
			nearest = slot->deadline_ns;
		}
	}

	uint64_t wait_u64 = wait_ms;
	if (nearest != 0)
	{
		const uint64_t left = (nearest - now) / 1000000u + 1u;
		if (left < wait_u64)
		{
			wait_u64 = left;
		}
	}
	if (wait_u64 > (uint64_t)INT32_MAX)
	{
		wait_u64 = (uint64_t)INT32_MAX;
	}
	int32_t wait = (int32_t)wait_u64;
	long next_timer = -1;
	if (curl_multi_timeout(multi, &next_timer) == CURLM_OK && next_timer >= 0 && next_timer < (long)wait)
	{
		wait = (int32_t)next_timer;
	}
	if ((mcode != CURLM_OK && mcode != CURLM_CALL_MULTI_PERFORM) ||
	    curl_multi_poll(multi, NULL, 0, wait, NULL) != CURLM_OK)
	{
		sys_sleep_ms(50);
	}
}
