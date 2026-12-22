// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: web's transfers over WinHTTP's C API, on Windows. A synchronous request is made on its host's session and
// connection in WinHTTP's asynchronous mode, the calling thread waiting for each operation to complete until the
// request's deadline, which closes the request. An asynchronous one is a request on the session's asynchronous session:
// its status callbacks arrive on WinHTTP's threads and report through web_async_*. The worker closes a sent request
// after callbacks using its handle finish; the last callback releases the connection and slot.

#include "web_internal.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

// The bytes an asynchronous request reads at a time. Its slot keeps the buffer for the whole transfer.
enum
{
	WEB_WIN_READ_BYTES = 16384,
	WEB_WIN_SLOT_READ = 2,
	// The stack a host's or a session's name and user agent are made wide in: longer ones are refused.
	WEB_WIN_TEXT_BYTES = 8192,
};

// ---- Text ---------------------------------------------------------------------------------------------------------

// UTF-8 as a NUL-terminated wide string in arena, and the number of its characters in *chars. Null where memory was
// refused or the text is too long for the system.
static wchar_t* to_wide(const dd_string text, dd_arena* arena, DWORD* chars)
{
	if (text.len >= INT_MAX)
	{
		return NULL;
	}
	const int32_t count = text.len == 0 ? 0
	                                    : MultiByteToWideChar(CP_UTF8, 0, (LPCSTR)text.p, (int32_t)text.len, NULL, 0);
	if (count < 0 || (count == 0 && text.len != 0))
	{
		return NULL;
	}

	wchar_t* const wide = (wchar_t*)dd_arena_alloc_uninit(arena, ((size_t)count + 1) * sizeof(wchar_t),
	                                                      sizeof(wchar_t));
	if (wide == NULL)
	{
		return NULL;
	}
	if (count != 0)
	{
		MultiByteToWideChar(CP_UTF8, 0, (LPCSTR)text.p, (int32_t)text.len, wide, count);
	}
	wide[count] = 0;
	*chars = (DWORD)count;
	return wide;
}

// A wide string, of up to length characters and ending at a NUL if one comes first, as UTF-8 in arena. Returns
// DD_NO_MEMORY on arena refusal, DD_IO if conversion fails, or DD_OK with *out set (empty for empty input).
static dd_status to_utf8_status(const wchar_t* wide, const size_t length, dd_arena* arena, dd_string* out)
{
	size_t chars = 0;
	while (chars < length && wide[chars] != 0)
	{
		++chars;
	}
	*out = dd_string_cstr("");
	if (chars == 0)
	{
		return DD_OK;
	}
	if (chars >= INT_MAX)
	{
		return DD_IO;
	}

	const int32_t bytes = WideCharToMultiByte(CP_UTF8, 0, wide, (int32_t)chars, NULL, 0, NULL, NULL);
	if (bytes <= 0)
	{
		return DD_IO;
	}
	uint8_t* const text = (uint8_t*)dd_arena_alloc_uninit(arena, (size_t)bytes + 1, 1);
	if (text == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (WideCharToMultiByte(CP_UTF8, 0, wide, (int32_t)chars, (LPSTR)text, bytes, NULL, NULL) <= 0)
	{
		return DD_IO;
	}
	text[bytes] = 0;
	*out = ld_string_make(text, (size_t)bytes);
	return DD_OK;
}

static dd_status winhttp_failure(dd_error* error, const char* what)
{
	char text[160];
	snprintf(text, sizeof text, "%s (winhttp error %" PRIu32 ")", what, (uint32_t)GetLastError());
	return web_fail(error, DD_IO, text);
}

// A timeout in milliseconds as WinHTTP takes it, which is an int.
static int32_t clamp_timeout(const uint32_t timeout_ms)
{
	return timeout_ms > (uint32_t)INT_MAX ? INT_MAX : (int32_t)timeout_ms;
}

// The options a session's transfers are made under: TLS 1.2 or later, and HTTP/2 where WinHTTP offers it.
static void set_session_options(HINTERNET session)
{
	DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
	protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
	if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols))
	{
		protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
		WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
	}
#else
	WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
#endif
#if defined(WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL) && defined(WINHTTP_PROTOCOL_FLAG_HTTP2)
	DWORD http = WINHTTP_PROTOCOL_FLAG_HTTP2;
	WinHttpSetOption(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http, sizeof http);
#endif
}

// ---- Hosts --------------------------------------------------------------------------------------------------------

dd_status web_backend_host_open(web_host* host, dd_error* error)
{
	uint64_t storage[WEB_WIN_TEXT_BYTES / sizeof(uint64_t)];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make((uint8_t*)storage, sizeof storage));
	DWORD agent_chars = 0;
	DWORD name_chars = 0;
	wchar_t* const agent = to_wide(host->user_agent, &scratch, &agent_chars);
	wchar_t* const name = to_wide(host->name, &scratch, &name_chars);
	if (agent == NULL || name == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the host's name or user agent is too long");
	}

	const DWORD access = host->loopback ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
	HINTERNET const session = WinHttpOpen(agent, access, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
	                                      WINHTTP_FLAG_ASYNC);
	if (session == NULL)
	{
		dd_arena_free(&scratch);
		return winhttp_failure(error, "the session could not be opened");
	}
	set_session_options(session);

	const INTERNET_PORT port = host->port != 0
	                               ? (INTERNET_PORT)host->port
	                               : (host->plain_http ? INTERNET_DEFAULT_HTTP_PORT : INTERNET_DEFAULT_HTTPS_PORT);
	HINTERNET const connect = WinHttpConnect(session, name, port, 0);
	dd_arena_free(&scratch);
	if (connect == NULL)
	{
		WinHttpCloseHandle(session);
		return winhttp_failure(error, "the connection could not be made");
	}

	host->native[0] = (void*)session;
	host->native[1] = (void*)connect;
	return DD_OK;
}

void web_backend_host_close(web_host* host)
{
	if (host->native[1] != NULL)
	{
		WinHttpCloseHandle((HINTERNET)host->native[1]);
	}
	if (host->native[0] != NULL)
	{
		WinHttpCloseHandle((HINTERNET)host->native[0]);
	}
	host->native[0] = NULL;
	host->native[1] = NULL;
}

// ---- Synchronous transfers ----------------------------------------------------------------------------------------

// The response's raw headers, as WinHTTP gives them in wide characters: each character is taken as one octet.
static dd_status deliver_raw_headers(web_xfer* x, HINTERNET request)
{
	DWORD size = 0;
	if (WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, NULL, &size,
	                        WINHTTP_NO_HEADER_INDEX) ||
	    GetLastError() != ERROR_INSUFFICIENT_BUFFER || size < sizeof(wchar_t))
	{
		return DD_IO;
	}

	const size_t chars = (size_t)size / sizeof(wchar_t);
	wchar_t* const wide = (wchar_t*)dd_arena_alloc_uninit(x->arena, chars * sizeof(wchar_t), sizeof(wchar_t));
	if (wide == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, wide, &size,
	                         WINHTTP_NO_HEADER_INDEX))
	{
		return DD_IO;
	}

	size_t length = (size_t)size / sizeof(wchar_t);
	while (length != 0 && wide[length - 1] == 0)
	{
		--length;
	}
	uint8_t* const octets = (uint8_t*)dd_arena_alloc_uninit(x->arena, length + 1, 1);
	if (octets == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < length; ++i)
	{
		octets[i] = (uint8_t)wide[i];
	}

	return web_xfer_header(x, ld_view_u8_make(octets, length));
}

// The URL the response came from, after the redirects WinHTTP followed. Returns DD_NO_MEMORY on arena refusal.
static dd_status request_url_status(HINTERNET request, dd_arena* arena, dd_string* out)
{
	*out = ld_string_make(NULL, 0);
	DWORD size = 0;
	if (!WinHttpQueryOption(request, WINHTTP_OPTION_URL, NULL, &size) && GetLastError() == ERROR_INSUFFICIENT_BUFFER &&
	    size >= sizeof(wchar_t))
	{
		wchar_t* const where = (wchar_t*)dd_arena_alloc_uninit(arena, size, sizeof(wchar_t));
		if (where == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (WinHttpQueryOption(request, WINHTTP_OPTION_URL, where, &size))
		{
			dd_string text = {NULL, 0};
			const dd_status conv = to_utf8_status(where, size / sizeof(wchar_t), arena, &text);
			if (conv == DD_NO_MEMORY)
			{
				return DD_NO_MEMORY;
			}
			if (conv == DD_OK && text.len != 0)
			{
				*out = text;
			}
		}
	}
	return DD_OK;
}

// ---- One synchronous request --------------------------------------------------------------------------------------

// WinHTTP's own timeouts are not precise enough to give up on a stalled transfer when it should, so a synchronous
// request is asynchronous, as the Windows client's bounded requests are: each operation waits for its completion for
// the deadline, and a deadline that passes closes the request, which cancels the operation. The callback only signals
// the transfer.
typedef struct win_transfer
{
	HINTERNET request;
	HANDLE done;
	HANDLE closed;
	DWORD error;
	DWORD count;
	DWORD timeout;
	// The moment the whole request gives up; zero for none.
	uint64_t total_deadline_ns;
	bool callback_installed;
} win_transfer;

static void CALLBACK transfer_callback(HINTERNET handle, DWORD_PTR context, DWORD status, LPVOID info, DWORD length)
{
	(void)handle;
	win_transfer* const t = (win_transfer*)(uintptr_t)context;
	switch (status)
	{
	case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
	case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
		t->error = ERROR_SUCCESS;
		SetEvent(t->done);
		break;
	case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
		t->count = info != NULL ? *(const DWORD*)info : 0;
		t->error = ERROR_SUCCESS;
		SetEvent(t->done);
		break;
	case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
		t->count = length;
		t->error = ERROR_SUCCESS;
		SetEvent(t->done);
		break;
	case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
		t->error = info != NULL ? ((const WINHTTP_ASYNC_RESULT*)info)->dwError : ERROR_WINHTTP_OPERATION_CANCELLED;
		SetEvent(t->done);
		break;
	case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: SetEvent(t->closed); break;
	default: break;
	}
}

// Closes the request, if it is open, and waits until WinHTTP has let go of it, so that no callback follows.
static void close_transfer(win_transfer* t)
{
	if (t->request == NULL)
	{
		return;
	}
	HINTERNET const request = t->request;
	t->request = NULL;
	WinHttpCloseHandle(request);
	if (t->callback_installed)
	{
		WaitForSingleObject(t->closed, INFINITE);
	}
}

// Waits for the operation begun on the request, for its deadline, or the request's total one when that comes first.
// One that passes is cancelled and answers
// ERROR_WINHTTP_TIMEOUT; one that a cancel request reaches answers ERROR_CANCELLED. When cancel is given, the wait
// wakes at least every 100 milliseconds to look for it, so a transfer that stalls is cancelled promptly.
static DWORD await_operation(win_transfer* t, const sys_cancel* cancel)
{
	const uint64_t deadline = web_within_total(web_now_ns() + (uint64_t)t->timeout * 1000000u, t->total_deadline_ns);
	for (;;)
	{
		const uint64_t now = web_now_ns();
		uint64_t wait_ms = now < deadline ? (deadline - now) / 1000000u + 1u : 0u;
		if (cancel != NULL && wait_ms > 100u)
		{
			wait_ms = 100u;
		}
		const DWORD wait = wait_ms > (uint64_t)INT_MAX ? (DWORD)INT_MAX : (DWORD)wait_ms;
		if (WaitForSingleObject(t->done, wait) == WAIT_OBJECT_0)
		{
			return t->error;
		}
		if (sys_cancel_requested(cancel))
		{
			close_transfer(t);
			return ERROR_CANCELLED;
		}
		if (web_now_ns() >= deadline)
		{
			close_transfer(t);
			return ERROR_WINHTTP_TIMEOUT;
		}
	}
}

// A failed operation, with its WinHTTP error. A header block past the limit the request set is the limit's failure.
static dd_status failed_with(web_xfer* x, dd_error* error, const char* what, const DWORD code)
{
	if (code == ERROR_WINHTTP_HEADER_SIZE_OVERFLOW)
	{
		x->failure = DD_LIMIT;
	}
	if (code == ERROR_CANCELLED)
	{
		return web_fail(error, DD_IO, "the transfer was cancelled");
	}
	char text[160];
	snprintf(text, sizeof text, "%s (winhttp error %" PRIu32 ")", what, (uint32_t)code);
	return web_fail(error, DD_IO, text);
}

// Waits for the operation's completion, and says how it went.
static dd_status settle(web_xfer* x, dd_error* error, win_transfer* t, const char* what)
{
	const DWORD code = await_operation(t, x->request->cancel);
	return code == ERROR_SUCCESS ? DD_OK : failed_with(x, error, what, code);
}

dd_status web_backend_transfer(web_host* host, web_xfer* x, dd_error* error)
{
	HINTERNET const connect = (HINTERNET)host->native[1];
	if (connect == NULL)
	{
		return web_fail(error, DD_IO, "the host is not open");
	}
	if (x->body.len > (size_t)UINT32_MAX)
	{
		return web_fail(error, DD_TOO_LARGE, "the request body is larger than WinHTTP can send");
	}

	const wchar_t* const verb = x->request->verb == WEB_POST ? L"POST" : L"GET";
	DWORD target_chars = 0;
	DWORD header_chars = 0;
	wchar_t* const target = to_wide(x->target, x->arena, &target_chars);
	wchar_t* const headers = to_wide(x->headers, x->arena, &header_chars);
	if (target == NULL || headers == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the request");
	}

	HINTERNET const request = WinHttpOpenRequest(connect, verb, target, NULL, WINHTTP_NO_REFERER,
	                                             WINHTTP_DEFAULT_ACCEPT_TYPES,
	                                             host->plain_http ? 0 : WINHTTP_FLAG_SECURE);
	if (request == NULL)
	{
		return winhttp_failure(error, "the request could not be opened");
	}

	dd_status status = DD_OK;
	const int32_t timeout = clamp_timeout(web_request_timeout(x->request));
	if (!WinHttpSetTimeouts(request, timeout, timeout, timeout, timeout))
	{
		status = winhttp_failure(error, "the timeouts could not be set");
	}
	if (status == DD_OK && x->request->no_redirects)
	{
		DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
		if (!WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled))
		{
			status = winhttp_failure(error, "the redirects could not be set");
		}
	}
	if (status == DD_OK && x->request->max_header_bytes != 0)
	{
		const DWORD maximum = x->request->max_header_bytes > (size_t)UINT32_MAX ? UINT32_MAX
		                                                                        : (DWORD)x->request->max_header_bytes;
		if (!WinHttpSetOption(request, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, (LPVOID)&maximum, sizeof maximum))
		{
			status = winhttp_failure(error, "the header limit could not be set");
		}
	}

	win_transfer t;
	memset(&t, 0, sizeof t);
	t.request = request;
	t.timeout = (DWORD)timeout;
	t.total_deadline_ns = web_total_deadline(x->started_ns, x->request);
	t.done = CreateEventW(NULL, FALSE, FALSE, NULL);
	t.closed = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (t.done == NULL || t.closed == NULL)
	{
		if (t.done != NULL)
		{
			CloseHandle(t.done);
		}
		if (t.closed != NULL)
		{
			CloseHandle(t.closed);
		}
		WinHttpCloseHandle(request);
		return web_fail(error, DD_NO_MEMORY, "no event for the request");
	}
	const DWORD_PTR context = (DWORD_PTR)(uintptr_t)&t;
	if (status == DD_OK)
	{
		if (!WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, (LPVOID)&context, sizeof context) ||
		    WinHttpSetStatusCallback(request, transfer_callback,
		                             WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR |
		                                 WINHTTP_CALLBACK_FLAG_HANDLES,
		                             0) == WINHTTP_INVALID_STATUS_CALLBACK)
		{
			status = winhttp_failure(error, "the callback could not be set");
		}
		else
		{
			t.callback_installed = true;
		}
	}

	const DWORD body_length = (DWORD)x->body.len;
	if (status == DD_OK)
	{
		const BOOL sent = WinHttpSendRequest(request, headers, header_chars, (LPVOID)x->body.p, body_length,
		                                     body_length, context);
		status = sent || GetLastError() == ERROR_IO_PENDING ? settle(x, error, &t, "the request could not be sent")
		                                                    : winhttp_failure(error, "the request could not be sent");
	}
	if (status == DD_OK)
	{
		const BOOL received = WinHttpReceiveResponse(request, NULL);
		status = received || GetLastError() == ERROR_IO_PENDING ? settle(x, error, &t, "no response")
		                                                        : failed_with(x, error, "no response", GetLastError());
	}

	if (status == DD_OK)
	{
		const dd_status delivered = deliver_raw_headers(x, request);
		if (delivered != DD_OK)
		{
			status = x->failure != DD_OK ? x->failure : delivered;
			if (x->failure == DD_OK)
			{
				web_fail(error, DD_IO, "the response's headers could not be read");
			}
		}
		else
		{
			// The block arrives whole, so its end is the moment the headers came.
			x->headers_ns = web_now_ns() - x->started_ns;
		}
	}

	if (status == DD_OK)
	{
		const dd_status url_status = request_url_status(request, x->arena, &x->url);
		if (url_status == DD_NO_MEMORY)
		{
			status = web_fail(error, DD_NO_MEMORY, "no memory for the URL");
		}
	}

	if (status == DD_OK)
	{
		uint8_t buffer[8192];
		for (;;)
		{
			const BOOL asked = WinHttpQueryDataAvailable(request, NULL);
			status = asked || GetLastError() == ERROR_IO_PENDING ? settle(x, error, &t, "the body could not be read")
			                                                     : winhttp_failure(error, "the body could not be read");
			if (status != DD_OK)
			{
				break;
			}
			const DWORD available = t.count;
			if (available == 0)
			{
				break;
			}

			const DWORD want = available < (DWORD)sizeof buffer ? available : (DWORD)sizeof buffer;
			const BOOL read = WinHttpReadData(request, buffer, want, NULL);
			status = read || GetLastError() == ERROR_IO_PENDING ? settle(x, error, &t, "the body could not be read")
			                                                    : winhttp_failure(error, "the body could not be read");
			if (status != DD_OK)
			{
				break;
			}
			const size_t got = (size_t)t.count;
			if (got == 0)
			{
				break;
			}
			if (web_xfer_body(x, ld_view_u8_make(buffer, got)) != DD_OK)
			{
				status = x->failure != DD_OK ? x->failure : DD_IO;
				break;
			}
		}
	}

	close_transfer(&t);
	CloseHandle(t.done);
	CloseHandle(t.closed);
	if (status == DD_OK && x->url.p == NULL)
	{
		status = web_host_url(host, x->target, x->arena, &x->url);
		if (status != DD_OK)
		{
			web_fail(error, status, "no memory for the URL");
		}
	}
	return status;
}

// ---- The asynchronous session -------------------------------------------------------------------------------------

dd_status web_backend_session_open(web_async_session* s, dd_error* error)
{
	uint64_t storage[WEB_WIN_TEXT_BYTES / sizeof(uint64_t)];
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make((uint8_t*)storage, sizeof storage));
	DWORD agent_chars = 0;
	wchar_t* const agent = to_wide(s->user_agent, &scratch, &agent_chars);
	if (agent == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the session's user agent is too long");
	}

	HINTERNET const session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
	                                      WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
	dd_arena_free(&scratch);
	if (session == NULL)
	{
		return winhttp_failure(error, "the session could not be opened");
	}

	const int32_t timeout = clamp_timeout(WEB_DEFAULT_TIMEOUT_MS);
	WinHttpSetTimeouts(session, timeout, timeout, timeout, timeout);
	set_session_options(session);
	DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
	WinHttpSetOption(session, WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof decompression);
	DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
	WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof redirects);

	s->native[0] = (void*)session;
	return DD_OK;
}

void web_backend_session_close(web_async_session* s)
{
	if (s->native[0] != NULL)
	{
		WinHttpCloseHandle((HINTERNET)s->native[0]);
	}
	s->native[0] = NULL;
}

// Arms the deadline of the operation a callback has just begun: it gives up after the request's timeout, or at the
// request's total deadline when that comes first.
static void set_deadline(web_async_slot* slot)
{
	web_async_session* const s = slot->session;
	sys_mutex_lock_exclusive(&s->lock);
	slot->deadline_ns = web_within_total(web_now_ns() + (uint64_t)slot->timeout_ms * 1000000u, slot->total_deadline_ns);
	sys_mutex_unlock_exclusive(&s->lock);
}

// Only the worker closes a sent request. It takes the handle under the lock after any callback using it returns.
// Returns the operation's next deadline, or zero when there is nothing for the worker to wait for.
static uint64_t service_request(web_async_session* s, web_async_slot* slot, const uint64_t now)
{
	sys_mutex_lock_exclusive(&s->lock);
	if (slot->state != WEB_SLOT_RUNNING || slot->native[1] == NULL)
	{
		sys_mutex_unlock_exclusive(&s->lock);
		return 0;
	}
	if (slot->callback_depth != 0)
	{
		// A callback owns the handle right now, so it must wake the worker once it finishes.
		slot->wake_needed = true;
		sys_mutex_unlock_exclusive(&s->lock);
		return 0;
	}
	slot->wake_needed = false;
	const bool cancelled = web_async_is_cancelled(slot);
	if (!cancelled && (slot->deadline_ns == 0 || slot->deadline_ns > now))
	{
		const uint64_t due = slot->deadline_ns;
		sys_mutex_unlock_exclusive(&s->lock);
		return due;
	}

	slot->deadline_ns = 0;
	sys_atomic_store_u32(&slot->cancelled, 1);
	const web_async_callbacks callbacks = slot->callbacks;
	HINTERNET const request = (HINTERNET)slot->native[1];
	slot->native[1] = NULL;
	sys_mutex_unlock_exclusive(&s->lock);

	if (!cancelled && callbacks.error != NULL)
	{
		callbacks.error(callbacks.ctx, dd_string_cstr("the transfer timed out"));
	}
	WinHttpCloseHandle(request);
	return 0;
}

// Ends a request with an error, delivered once and only if it was not cancelled, and stops any further callbacks.
static void fail_request(web_async_slot* slot, const char* message)
{
	if (web_async_is_cancelled(slot))
	{
		return;
	}
	web_async_report_error(slot, dd_string_cstr(message));
	sys_atomic_store_u32(&slot->cancelled, 1);
}

// Ends a request that completed, which no callback follows.
static void finish_request(web_async_slot* slot)
{
	if (web_async_is_cancelled(slot))
	{
		return;
	}
	web_async_report_complete(slot);
	sys_atomic_store_u32(&slot->cancelled, 1);
}

// Whether a response status carries no message body.
static bool async_body_is_absent(const int32_t status)
{
	return status == 204 || status == 304 || (status >= 100 && status < 200);
}

// Finishes a transfer at EOF, or reports truncation when an uncompressed body ended before its announced length.
static void complete_or_truncated(web_async_slot* slot)
{
	const bool expect_length = slot->has_length && !slot->transfer_encoded && !slot->content_encoded &&
	                           !async_body_is_absent(slot->status);
	if (expect_length && slot->received < slot->content_length)
	{
		fail_request(slot, "the body ended before the length the response announced");
		return;
	}
	finish_request(slot);
}

// Whether any instance of header has a non-empty value other than ASCII "identity".
static bool has_non_identity_header(HINTERNET request, const DWORD header)
{
	for (DWORD index = 0;;)
	{
		wchar_t value[64];
		DWORD size = sizeof value;
		if (WinHttpQueryHeaders(request, header, NULL, value, &size, &index))
		{
			size_t end = size / sizeof(wchar_t);
			while (end != 0 && value[end - 1] == 0)
			{
				--end;
			}
			size_t start = 0;
			while (start < end && (value[start] == L' ' || value[start] == L'\t'))
			{
				++start;
			}
			while (end > start && (value[end - 1] == L' ' || value[end - 1] == L'\t'))
			{
				--end;
			}
			const size_t len = end - start;
			if (len == 0)
			{
				continue;
			}
			static const wchar_t identity[] = L"identity";
			bool is_identity = len == 8;
			for (size_t i = 0; is_identity && i < 8; ++i)
			{
				wchar_t c = value[start + i];
				if (c >= L'A' && c <= L'Z')
				{
					c = (wchar_t)(c - L'A' + L'a');
				}
				is_identity = c == identity[i];
			}
			if (!is_identity)
			{
				return true;
			}
		}
		else
		{
			return GetLastError() == ERROR_INSUFFICIENT_BUFFER;
		}
	}
}

// One header value, empty where missing or repeated; DD_NO_MEMORY if arena allocation fails.
static dd_status single_header(web_async_slot* slot, HINTERNET request, DWORD header, dd_string* out)
{
	*out = dd_string_cstr("");
	DWORD size = 0;
	if (!WinHttpQueryHeaders(request, header, NULL, NULL, &size, NULL) && GetLastError() == ERROR_INSUFFICIENT_BUFFER &&
	    size >= sizeof(wchar_t))
	{
		DWORD index = 0;
		wchar_t* const value = (wchar_t*)dd_arena_alloc_uninit(&slot->arena, size, sizeof(wchar_t));
		if (value == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (WinHttpQueryHeaders(request, header, NULL, value, &size, &index))
		{
			DWORD next_size = 0;
			if (!WinHttpQueryHeaders(request, header, NULL, NULL, &next_size, &index) &&
			    GetLastError() == ERROR_WINHTTP_HEADER_NOT_FOUND)
			{
				dd_string text = dd_string_cstr("");
				const dd_status conv = to_utf8_status(value, size / sizeof(wchar_t), &slot->arena, &text);
				if (conv == DD_NO_MEMORY)
				{
					return DD_NO_MEMORY;
				}
				if (conv == DD_OK)
				{
					*out = text;
				}
			}
		}
	}
	return DD_OK;
}

// The response's status, headers and URL, handed to the session. False where an error ended the request.
static bool deliver_headers(web_async_slot* slot, HINTERNET request)
{
	dd_string where = {NULL, 0};
	if (request_url_status(request, &slot->arena, &where) == DD_NO_MEMORY)
	{
		fail_request(slot, "no memory for the response headers");
		return false;
	}
	const dd_string url = where.p != NULL ? where : slot->url.url;

	DWORD status = 0;
	DWORD status_size = sizeof status;
	WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &status_size,
	                    NULL);

	dd_string content_type = dd_string_cstr("");
	DWORD type_size = 0;
	if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE, NULL, NULL, &type_size, NULL) &&
	    GetLastError() == ERROR_INSUFFICIENT_BUFFER && type_size >= sizeof(wchar_t))
	{
		wchar_t* const value = (wchar_t*)dd_arena_alloc_uninit(&slot->arena, type_size, sizeof(wchar_t));
		if (value == NULL)
		{
			fail_request(slot, "no memory for the response headers");
			return false;
		}
		if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE, NULL, value, &type_size, NULL))
		{
			dd_string text = dd_string_cstr("");
			const dd_status conv = to_utf8_status(value, type_size / sizeof(wchar_t), &slot->arena, &text);
			if (conv == DD_NO_MEMORY)
			{
				fail_request(slot, "no memory for the response headers");
				return false;
			}
			if (conv == DD_OK)
			{
				content_type = text;
			}
		}
	}

	bool has_length = false;
	bool bad_length = false;
	uint64_t length = 0;
	for (DWORD index = 0;;)
	{
		DWORD length_size = 0;
		DWORD probe_index = index;
		if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, NULL, NULL, &length_size, &probe_index) ||
		    GetLastError() != ERROR_INSUFFICIENT_BUFFER)
		{
			break;
		}
		if (length_size < sizeof(wchar_t))
		{
			bad_length = true;
			break;
		}
		wchar_t* const value = (wchar_t*)dd_arena_alloc_uninit(&slot->arena, length_size, sizeof(wchar_t));
		if (value == NULL)
		{
			fail_request(slot, "no memory for the response headers");
			return false;
		}
		if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, NULL, value, &length_size, &index))
		{
			break;
		}
		dd_string text = dd_string_cstr("");
		const dd_status conv = to_utf8_status(value, length_size / sizeof(wchar_t), &slot->arena, &text);
		if (conv == DD_NO_MEMORY)
		{
			fail_request(slot, "no memory for the response headers");
			return false;
		}
		while (text.len != 0 && (text.p[0] == ' ' || text.p[0] == '\t'))
		{
			text.p++;
			text.len--;
		}
		while (text.len != 0 && (text.p[text.len - 1] == ' ' || text.p[text.len - 1] == '\t'))
		{
			text.len--;
		}
		uint64_t parsed = 0;
		if (!web_parse_decimal_u64(text, &parsed) || (has_length && length != parsed))
		{
			bad_length = true;
			break;
		}
		has_length = true;
		length = parsed;
	}
	if (bad_length)
	{
		fail_request(slot, "the response's length is not one length");
		return false;
	}

	const bool transfer_encoded = has_non_identity_header(request, WINHTTP_QUERY_TRANSFER_ENCODING);
	const bool content_encoded = has_non_identity_header(request, WINHTTP_QUERY_CONTENT_ENCODING);
	slot->status = (int32_t)status;
	slot->has_length = has_length;
	slot->content_length = length;
	slot->transfer_encoded = transfer_encoded;
	slot->content_encoded = content_encoded;

	const bool check_length = has_length && !transfer_encoded && !content_encoded &&
	                          !async_body_is_absent(slot->status);
	if (check_length && slot->max_response_bytes != 0 && length > slot->max_response_bytes)
	{
		fail_request(slot, "the response passed a limit the request set");
		return false;
	}

	dd_string content_range = dd_string_cstr("");
	if (single_header(slot, request, WINHTTP_QUERY_CONTENT_RANGE, &content_range) == DD_NO_MEMORY)
	{
		fail_request(slot, "no memory for the response headers");
		return false;
	}
	const uint64_t reported_length = has_length && !transfer_encoded && !content_encoded ? length : 0;
	web_async_report_headers(slot, (int32_t)status, content_type, reported_length, content_range, url);
	return !web_async_is_cancelled(slot);
}

// Begins a completion of the request's operation. Its deadline is cleared first, so the time a callback spends
// delivering what it has is never the transfer's, and service_request can only give up on an operation no callback is
// in. Answers false, with nothing to deliver, where the request is cancelled or has been given up on.
static bool begin_completion(web_async_session* s, web_async_slot* slot)
{
	bool proceed = false;
	sys_mutex_lock_exclusive(&s->lock);
	if (!web_async_is_cancelled(slot))
	{
		++slot->callback_depth;
		slot->deadline_ns = 0;
		proceed = true;
	}
	sys_mutex_unlock_exclusive(&s->lock);
	return proceed;
}

static void end_completion(web_async_session* s, web_async_slot* slot)
{
	sys_mutex_lock_exclusive(&s->lock);
	--slot->callback_depth;
	bool need_wake = false;
	if (slot->callback_depth == 0)
	{
		need_wake = web_async_is_cancelled(slot) || slot->wake_needed ||
		            (slot->deadline_ns != 0 && (s->wake_at_ns == 0 || slot->deadline_ns < s->wake_at_ns));
		slot->wake_needed = false;
	}
	sys_mutex_unlock_exclusive(&s->lock);
	if (need_wake)
	{
		sys_event_set(&s->wake);
	}
}

// The status callbacks of one asynchronous request. They run on WinHTTP's threads, one at a time for a request, and the
// context is the request's slot. The closing callback is the last: nothing calls back after it, so the slot is let go.
static void CALLBACK win_callback(HINTERNET handle, DWORD_PTR context, DWORD status, LPVOID info, DWORD info_length)
{
	web_async_slot* const slot = (web_async_slot*)(uintptr_t)context;
	if (slot == NULL)
	{
		return;
	}
	web_async_session* const s = slot->session;

	switch (status)
	{
	case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
		if (!begin_completion(s, slot))
		{
			return;
		}
		set_deadline(slot);
		if (!WinHttpReceiveResponse(handle, NULL) && GetLastError() != ERROR_IO_PENDING)
		{
			fail_request(slot, "receive response failed");
		}
		break;

	case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
		if (!begin_completion(s, slot))
		{
			return;
		}
		if (!deliver_headers(slot, handle))
		{
			break;
		}
		set_deadline(slot);
		if (!WinHttpQueryDataAvailable(handle, NULL) && GetLastError() != ERROR_IO_PENDING)
		{
			fail_request(slot, "query data available failed");
		}
		break;

	case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
	{
		if (!begin_completion(s, slot))
		{
			return;
		}
		const DWORD available = info != NULL ? *(DWORD*)info : 0;
		if (available == 0)
		{
			complete_or_truncated(slot);
			break;
		}
		if (slot->native[WEB_WIN_SLOT_READ] == NULL)
		{
			slot->native[WEB_WIN_SLOT_READ] = dd_arena_alloc_uninit(&slot->arena, WEB_WIN_READ_BYTES, 1);
		}
		if (slot->native[WEB_WIN_SLOT_READ] == NULL)
		{
			fail_request(slot, "no memory for the body");
			break;
		}
		const DWORD want = available < WEB_WIN_READ_BYTES ? available : (DWORD)WEB_WIN_READ_BYTES;
		set_deadline(slot);
		if (!WinHttpReadData(handle, slot->native[WEB_WIN_SLOT_READ], want, NULL) && GetLastError() != ERROR_IO_PENDING)
		{
			fail_request(slot, "read data failed");
		}
		break;
	}

	case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
	{
		if (!begin_completion(s, slot))
		{
			return;
		}
		const size_t got = (size_t)info_length;
		if (got == 0)
		{
			complete_or_truncated(slot);
			break;
		}
		const uint64_t max = slot->max_response_bytes;
		if (max != 0 && (slot->received > max || (uint64_t)got > max - slot->received))
		{
			fail_request(slot, "the response passed a limit the request set");
			break;
		}
		slot->received += got;
		web_async_report_data(slot, ld_view_u8_make((const uint8_t*)slot->native[WEB_WIN_SLOT_READ], got));
		if (web_async_is_cancelled(slot))
		{
			break;
		}
		set_deadline(slot);
		if (!WinHttpQueryDataAvailable(handle, NULL) && GetLastError() != ERROR_IO_PENDING)
		{
			fail_request(slot, "query data available failed");
		}
		break;
	}

	case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
	{
		if (!begin_completion(s, slot))
		{
			return;
		}
		const WINHTTP_ASYNC_RESULT* const result = (const WINHTTP_ASYNC_RESULT*)info;
		if (result != NULL && result->dwError == ERROR_WINHTTP_HEADER_SIZE_OVERFLOW)
		{
			fail_request(slot, "the response's headers passed a limit the request set");
		}
		else
		{
			fail_request(slot, "winhttp request error");
		}
		break;
	}

	case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
	{
		// The request is closed, so WinHTTP makes no further callback for the slot, and the connection goes with it.
		sys_mutex_lock_exclusive(&s->lock);
		HINTERNET const connect = (HINTERNET)slot->native[0];
		slot->native[0] = NULL;
		sys_mutex_unlock_exclusive(&s->lock);
		if (connect != NULL)
		{
			WinHttpCloseHandle(connect);
		}
		web_async_release(slot);
		return;
	}

	default: return;
	}
	end_completion(s, slot);
}

dd_status web_backend_start(web_async_session* s, web_async_slot* slot)
{
	// The wide strings live in the slot's arena: WinHTTP reads the header lines when the request is sent, which is
	// after this call has returned, and the arena is freed only once the request is released.
	DWORD name_chars = 0;
	DWORD object_chars = 0;
	DWORD header_chars = 0;
	wchar_t* const name = to_wide(slot->url.host, &slot->arena, &name_chars);
	wchar_t* const object = to_wide(slot->url.target, &slot->arena, &object_chars);
	wchar_t* const lines = to_wide(slot->headers, &slot->arena, &header_chars);
	if (name == NULL || object == NULL || lines == NULL)
	{
		return DD_NO_MEMORY;
	}

	const INTERNET_PORT port = slot->url.port != 0
	                               ? (INTERNET_PORT)slot->url.port
	                               : (slot->url.secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT);
	HINTERNET const connect = WinHttpConnect((HINTERNET)s->native[0], name, port, 0);
	HINTERNET const request = connect != NULL ? WinHttpOpenRequest(connect, L"GET", object, NULL, WINHTTP_NO_REFERER,
	                                                               WINHTTP_DEFAULT_ACCEPT_TYPES,
	                                                               slot->url.secure ? WINHTTP_FLAG_SECURE : 0)
	                                          : NULL;
	if (request == NULL)
	{
		if (connect != NULL)
		{
			WinHttpCloseHandle(connect);
		}
		return DD_IO;
	}

	const int32_t timeout = clamp_timeout(slot->timeout_ms);
	bool configured = WinHttpSetTimeouts(request, timeout, timeout, timeout, timeout) != 0;
	if (configured && slot->no_redirects)
	{
		DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
		configured = WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled) != 0;
	}
	if (configured && slot->max_header_bytes != 0)
	{
		DWORD maximum = slot->max_header_bytes > (size_t)UINT32_MAX ? UINT32_MAX : (DWORD)slot->max_header_bytes;
		configured = WinHttpSetOption(request, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, &maximum, sizeof maximum) != 0;
	}
	if (!configured)
	{
		WinHttpCloseHandle(request);
		WinHttpCloseHandle(connect);
		return DD_IO;
	}

	// Publish the handles before callbacks begin. Only the worker may close a sent request.
	sys_mutex_lock_exclusive(&s->lock);
	const bool cancelled = web_async_is_cancelled(slot);
	if (!cancelled)
	{
		slot->native[0] = (void*)connect;
		slot->native[1] = (void*)request;
	}
	sys_mutex_unlock_exclusive(&s->lock);
	if (cancelled)
	{
		WinHttpCloseHandle(request);
		WinHttpCloseHandle(connect);
		return DD_IO;
	}

	const bool called_back = WinHttpSetStatusCallback(request, win_callback,
	                                                  WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS |
	                                                      WINHTTP_CALLBACK_FLAG_REQUEST_ERROR |
	                                                      WINHTTP_CALLBACK_FLAG_HANDLES,
	                                                  0) != WINHTTP_INVALID_STATUS_CALLBACK;
	set_deadline(slot);
	if (called_back)
	{
		const BOOL sent = WinHttpSendRequest(request, lines, header_chars, NULL, 0, 0, (DWORD_PTR)(uintptr_t)slot);
		if (sent || GetLastError() == ERROR_IO_PENDING)
		{
			return DD_OK;
		}
	}

	// The request did not go out, so no callback is made for it. It is taken back here, and the caller lets the slot
	// go.
	if (called_back)
	{
		WinHttpSetStatusCallback(request, NULL, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0);
	}
	sys_mutex_lock_exclusive(&s->lock);
	slot->native[0] = NULL;
	slot->native[1] = NULL;
	slot->deadline_ns = 0;
	sys_mutex_unlock_exclusive(&s->lock);
	WinHttpCloseHandle(request);
	WinHttpCloseHandle(connect);
	return DD_IO;
}

void web_backend_cancel(web_async_session* s, web_async_slot* slot, const uint64_t id)
{
	// The worker closes cancelled requests after submission and any callbacks using the handle have returned.
	(void)s;
	(void)slot;
	(void)id;
}

void web_backend_wake(web_async_session* s)
{
	sys_event_set(&s->wake);
}

void web_backend_pump(web_async_session* s, const uint32_t wait_ms)
{
	// The callbacks do the work on WinHTTP's threads. The worker gives up on the requests whose operation is past its
	// deadline, and otherwise waits for a request, a wake-up or the nearest deadline, whichever comes first.
	const uint64_t now = web_now_ns();
	uint64_t nearest = 0;
	sys_mutex_lock_exclusive(&s->lock);
	const uint32_t span = s->span;
	sys_mutex_unlock_exclusive(&s->lock);
	for (uint32_t i = 0; i < span; ++i)
	{
		const uint64_t due = service_request(s, &s->slots[i], now);
		if (due != 0 && (nearest == 0 || due < nearest))
		{
			nearest = due;
		}
	}

	uint32_t wait = wait_ms;
	if (nearest != 0)
	{
		const uint64_t left = (nearest - now) / 1000000u + 1;
		if (left < wait)
		{
			wait = (uint32_t)left;
		}
	}
	sys_mutex_lock_exclusive(&s->lock);
	s->wake_at_ns = now + (uint64_t)wait * 1000000u;
	sys_mutex_unlock_exclusive(&s->lock);
	sys_event_wait(&s->wake, wait);
}
