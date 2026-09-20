// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: web's synchronous client without the network. A request is checked and turned into the target and the
// header lines a request line carries; the transfer is the backend's; the answer is checked and packed as a result.
// Also here: host blocks, URLs taken apart, data: URLs, fetch, and multipart form bodies.

#include "web_internal.h"

#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// The boundary a form's parts are sent between, and the Content-Type that names it.
static const char web_boundary[] = "54B8723DE6044695A68C838E8BF0CB00";
static const char web_form_content_type[] = "multipart/form-data; boundary=54B8723DE6044695A68C838E8BF0CB00";

_Static_assert(sizeof(web_response) == 72, "web_response is laid out as its packed result expects");

// ---- Errors, status and time --------------------------------------------------------------------------------------

dd_status web_fail(dd_error* error, const dd_status status, const char* text)
{
	if (error != NULL)
	{
		error->status = status;
		snprintf(error->text, sizeof error->text, "%s", text != NULL ? text : "");
	}
	return status;
}

uint64_t web_now_ns(void)
{
	return sys_monotonic_ns();
}

// ---- Text ---------------------------------------------------------------------------------------------------------

static uint8_t ascii_lower(const uint8_t c)
{
	return (uint8_t)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
}

static bool is_alnum(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool is_space(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

// A character a header name or a media type's token is made of, in RFC 7230's terms.
static bool is_token_byte(const uint8_t c)
{
	if (is_alnum(c))
	{
		return true;
	}
	switch (c)
	{
	case '!':
	case '#':
	case '$':
	case '%':
	case '&':
	case '\'':
	case '*':
	case '+':
	case '-':
	case '.':
	case '^':
	case '_':
	case '`':
	case '|':
	case '~': return true;
	default: return false;
	}
}

static bool is_token(const dd_string text)
{
	if (text.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < text.len; ++i)
	{
		if (!is_token_byte(text.p[i]))
		{
			return false;
		}
	}
	return true;
}

// No control character, which would end the line and let the value begin another header. A tab is allowed.
static bool is_header_value(const dd_string text)
{
	if (text.len >= INT32_MAX)
	{
		return false;
	}
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if ((c < 32 && c != '\t') || c == 127)
		{
			return false;
		}
	}
	return true;
}

bool web_ieq_prefix(const dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	if (text.len < n)
	{
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		if (ascii_lower(text.p[i]) != ascii_lower((uint8_t)prefix[i]))
		{
			return false;
		}
	}
	return true;
}

bool web_ieq(const dd_string a, const dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (ascii_lower(a.p[i]) != ascii_lower(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

static dd_string trim_space(dd_string text)
{
	while (text.len != 0 && is_space(text.p[0]))
	{
		text.p++;
		text.len--;
	}
	while (text.len != 0 && is_space(text.p[text.len - 1]))
	{
		text.len--;
	}
	return text;
}

bool web_parse_decimal_u64(const dd_string text, uint64_t* out)
{
	uint64_t value = 0;
	if (text.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9')
		{
			return false;
		}
		const uint64_t digit = (uint64_t)(c - '0');
		if (value > (UINT64_MAX - digit) / 10)
		{
			return false;
		}
		value = value * 10 + digit;
	}
	*out = value;
	return true;
}

static size_t align8(const size_t n)
{
	return (n + 7) & ~(size_t)7;
}

// ---- Growing buffers ----------------------------------------------------------------------------------------------

void web_buf_init(web_buf* b, dd_arena* arena)
{
	b->arena = arena;
	b->p = NULL;
	b->len = 0;
	b->cap = 0;
	b->status = DD_OK;
}

static dd_status web_buf_reserve(web_buf* b, const size_t need)
{
	if (b->status != DD_OK)
	{
		return b->status;
	}
	if (need <= b->cap)
	{
		return DD_OK;
	}

	size_t cap = b->cap * 2;
	if (cap < need)
	{
		cap = need;
	}
	if (cap < 256)
	{
		cap = 256;
	}

	uint8_t* const grown = (uint8_t*)dd_arena_grow(b->arena, b->p, b->cap, cap, 1);
	if (grown == NULL)
	{
		b->status = DD_NO_MEMORY;
		return DD_NO_MEMORY;
	}
	b->p = grown;
	b->cap = cap;
	return DD_OK;
}

dd_status web_buf_put(web_buf* b, const dd_view_u8 bytes)
{
	size_t need = 0;
	if (!dd_add_size(b->len, bytes.len, &need))
	{
		b->status = DD_NO_MEMORY;
		return DD_NO_MEMORY;
	}
	const dd_status status = web_buf_reserve(b, need);
	if (status != DD_OK)
	{
		return status;
	}
	if (bytes.len != 0)
	{
		memcpy(b->p + b->len, bytes.p, bytes.len);
	}
	b->len = need;
	return DD_OK;
}

dd_status web_buf_put_string(web_buf* b, const dd_string text)
{
	return web_buf_put(b, dd_string_bytes(text));
}

dd_status web_buf_put_byte(web_buf* b, const uint8_t c)
{
	size_t need = 0;
	if (!dd_add_size(b->len, 1, &need))
	{
		b->status = DD_NO_MEMORY;
		return DD_NO_MEMORY;
	}
	const dd_status status = web_buf_reserve(b, need);
	if (status != DD_OK)
	{
		return status;
	}
	b->p[b->len++] = c;
	return DD_OK;
}

dd_status web_buf_finish(web_buf* b, dd_string* out)
{
	size_t need = 0;
	if (!dd_add_size(b->len, 1, &need))
	{
		b->status = DD_NO_MEMORY;
		return DD_NO_MEMORY;
	}
	const dd_status status = web_buf_reserve(b, need);
	if (status != DD_OK)
	{
		return status;
	}
	b->p[b->len] = 0;
	*out = ld_string_make(b->p, b->len);
	return DD_OK;
}

// ---- Hosts --------------------------------------------------------------------------------------------------------

// Whether a host name is this machine's: localhost, the IPv6 loopback, or an IPv4 address in 127/8.
bool web_is_loopback(const dd_string name)
{
	if (web_ieq(name, dd_string_cstr("localhost")))
	{
		return true;
	}
	if (web_ieq(name, dd_string_cstr("::1")) || web_ieq(name, dd_string_cstr("[::1]")))
	{
		return true;
	}

	// Four decimal fields of one to three digits, each at most 255.
	size_t fields = 0;
	size_t digits = 0;
	uint32_t value = 0;
	uint32_t first = 0;
	for (size_t i = 0; i <= name.len; ++i)
	{
		const uint8_t c = i < name.len ? name.p[i] : '.';
		if (c == '.')
		{
			if (digits == 0 || fields == 4)
			{
				return false;
			}
			if (fields == 0)
			{
				first = value;
			}
			++fields;
			digits = 0;
			value = 0;
		}
		else if (c >= '0' && c <= '9' && digits < 3)
		{
			value = value * 10 + (uint32_t)(c - '0');
			if (value > 255)
			{
				return false;
			}
			++digits;
		}
		else
		{
			return false;
		}
	}
	return fields == 4 && first == 127;
}

static bool is_hex_digit(const uint8_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

dd_status web_host_check(const dd_string name, const uint16_t port)
{
	(void)port;
	if (name.len == 0 || name.len >= INT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t colons = 0;
	for (size_t i = 0; i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		if (c <= 32 || c == 127 || c == '/' || c == '\\' || c == '?' || c == '#' || c == '@' || c == '[' || c == ']')
		{
			return DD_INVALID_ARGUMENT;
		}
		if (c == ':')
		{
			++colons;
		}
	}
	if (colons != 0)
	{
		// Only unbracketed IPv6 literals may carry ':'; reject single-colon host:port forms and non-IPv6 characters.
		if (colons < 2)
		{
			return DD_INVALID_ARGUMENT;
		}
		for (size_t i = 0; i < name.len; ++i)
		{
			const uint8_t c = name.p[i];
			if (!is_hex_digit(c) && c != ':' && c != '.')
			{
				return DD_INVALID_ARGUMENT;
			}
		}
	}
	return DD_OK;
}

static dd_string agent_of(const dd_string agent)
{
	if (agent.len != 0)
	{
		return agent;
	}
	return dd_string_cstr(WEB_DEFAULT_USER_AGENT);
}

size_t web_host_size(const web_host_config* config)
{
	if (config == NULL || config->name.len == 0)
	{
		return 0;
	}

	const dd_string agent = agent_of(config->user_agent);
	size_t size = align8(sizeof(web_host));
	size_t name_bytes = 0;
	size_t agent_bytes = 0;
	if (!dd_add_size(config->name.len, 1, &name_bytes) || !dd_add_size(agent.len, 1, &agent_bytes) ||
	    !dd_add_size(size, name_bytes, &size) || !dd_add_size(size, agent_bytes, &size) || size > SIZE_MAX - 7)
	{
		return 0;
	}
	return align8(size);
}

dd_status web_host_init(const dd_slice_u8 block, const web_host_config* config, web_host** out, dd_error* error)
{
	if (config == NULL || out == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no host to make");
	}
	if (web_host_check(config->name, config->port) != DD_OK)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the host name is not a host's");
	}

	const dd_string agent = agent_of(config->user_agent);
	if (!is_header_value(agent))
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the user agent cannot be sent");
	}

	const size_t size = web_host_size(config);
	if (size == 0 || block.len < size)
	{
		return web_fail(error, DD_TOO_SMALL, "the host's block is too small");
	}
	if (block.p == NULL || ((uintptr_t)block.p & 7) != 0)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the host's block is not aligned");
	}

	ld_slice_u8_fill(ld_slice_u8_sub(block, 0, size), 0);
	web_host* const host = (web_host*)block.p;
	uint8_t* text = block.p + align8(sizeof(web_host));

	memcpy(text, config->name.p, config->name.len);
	host->name = ld_string_make(text, config->name.len);
	text += config->name.len + 1;

	memcpy(text, agent.p, agent.len);
	host->user_agent = ld_string_make(text, agent.len);

	host->port = config->port;
	host->plain_http = config->plain_http;
	host->loopback = web_is_loopback(config->name);
	host->self_size = size;

	const dd_status status = web_backend_host_open(host, error);
	if (status != DD_OK)
	{
		return status;
	}
	*out = host;
	return DD_OK;
}

dd_status web_host_create(const web_host_config* config, const dd_allocator* alloc, web_host** out, dd_error* error)
{
	if (config == NULL || alloc == NULL || out == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no host to make");
	}
	const size_t size = web_host_size(config);
	if (size == 0)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the host name is not a host's");
	}

	uint8_t* const block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the host");
	}

	const dd_status status = web_host_init(ld_slice_u8_make(block, size), config, out, error);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
	}
	return status;
}

void web_host_fini(web_host* host)
{
	if (host != NULL)
	{
		web_backend_host_close(host);
	}
}

void web_host_destroy(web_host* host, const dd_allocator* alloc)
{
	if (host == NULL)
	{
		return;
	}
	LD_CHECK(alloc != NULL);
	const size_t size = host->self_size;
	web_host_fini(host);
	dd_free(alloc, host, size);
}

// ---- Requests -----------------------------------------------------------------------------------------------------

bool web_is_data_url(const dd_string url)
{
	return web_ieq_prefix(url, "data:");
}

static const char hex_digits[] = "0123456789ABCDEF";

// Percent-encodes every byte but the unreserved characters, as a query's name and value need.
static dd_status put_encoded(web_buf* b, const dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		const bool unreserved = is_alnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
		if (unreserved)
		{
			if (web_buf_put_byte(b, c) != DD_OK)
			{
				return b->status;
			}
		}
		else if (web_buf_put_byte(b, '%') != DD_OK || web_buf_put_byte(b, (uint8_t)hex_digits[c >> 4]) != DD_OK ||
		         web_buf_put_byte(b, (uint8_t)hex_digits[c & 15]) != DD_OK)
		{
			return b->status;
		}
	}
	return DD_OK;
}

dd_status web_request_target(const web_request* request, dd_arena* arena, dd_string* target)
{
	web_buf b;
	web_buf_init(&b, arena);

	const bool has_slash = request->path.len != 0 && request->path.p[0] == '/';
	if (!has_slash && web_buf_put_byte(&b, '/') != DD_OK)
	{
		return b.status;
	}
	if (web_buf_put_string(&b, request->path) != DD_OK)
	{
		return b.status;
	}

	// What a request line may not carry: a space or control, a fragment, a backslash, or a second slash to the front,
	// which names another host. Checked before the query is added, which is encoded and so carries none of them.
	dd_string path = {NULL, 0};
	if (web_buf_finish(&b, &path) != DD_OK)
	{
		return b.status;
	}
	if (path.len >= INT32_MAX || (path.len >= 2 && path.p[0] == '/' && path.p[1] == '/'))
	{
		return DD_INVALID_ARGUMENT;
	}
	bool has_query = false;
	for (size_t i = 0; i < path.len; ++i)
	{
		const uint8_t c = path.p[i];
		if (c <= 32 || c == 127 || c == '\\' || c == '#')
		{
			return DD_INVALID_ARGUMENT;
		}
		if (c == '?')
		{
			has_query = true;
		}
	}

	for (size_t i = 0; i < request->query.len; ++i)
	{
		const web_param* q = &request->query.p[i];
		const uint8_t separator = i == 0 && !has_query ? '?' : '&';
		if (web_buf_put_byte(&b, separator) != DD_OK)
		{
			return b.status;
		}
		if (put_encoded(&b, q->name) != DD_OK)
		{
			return b.status;
		}
		if (web_buf_put_byte(&b, '=') != DD_OK)
		{
			return b.status;
		}
		if (put_encoded(&b, q->value) != DD_OK)
		{
			return b.status;
		}
	}

	dd_string full = {NULL, 0};
	if (web_buf_finish(&b, &full) != DD_OK)
	{
		return b.status;
	}
	if (full.len >= INT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	*target = full;
	return DD_OK;
}

dd_status web_request_headers(const web_request* request, dd_arena* arena, dd_string* lines)
{
	web_buf b;
	web_buf_init(&b, arena);

	for (size_t i = 0; i < request->headers.len; ++i)
	{
		const web_param* h = &request->headers.p[i];
		if (!is_token(h->name) || !is_header_value(h->value))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (web_ieq(h->name, dd_string_cstr("Transfer-Encoding")))
		{
			return DD_INVALID_ARGUMENT;
		}

		// The transport counts the body and sends its length, so a caller's must be the one it counts.
		if (web_ieq(h->name, dd_string_cstr("Content-Length")))
		{
			uint64_t length = 0;
			if (!web_parse_decimal_u64(trim_space(h->value), &length) || length != request->body.len)
			{
				return DD_INVALID_ARGUMENT;
			}
			continue;
		}

		if (web_buf_put_string(&b, h->name) != DD_OK || web_buf_put_byte(&b, ':') != DD_OK ||
		    web_buf_put_byte(&b, ' ') != DD_OK || web_buf_put_string(&b, h->value) != DD_OK ||
		    web_buf_put_byte(&b, '\r') != DD_OK || web_buf_put_byte(&b, '\n') != DD_OK)
		{
			return b.status;
		}
	}

	return web_buf_finish(&b, lines);
}

uint32_t web_request_timeout(const web_request* request)
{
	return request != NULL && request->timeout_ms != 0 ? request->timeout_ms : WEB_DEFAULT_TIMEOUT_MS;
}

uint64_t web_total_deadline(const uint64_t started_ns, const web_request* request)
{
	if (request == NULL || request->total_timeout_ms == 0)
	{
		return 0;
	}
	return started_ns + (uint64_t)request->total_timeout_ms * 1000000u;
}

uint64_t web_within_total(const uint64_t deadline_ns, const uint64_t total_ns)
{
	return total_ns != 0 && total_ns < deadline_ns ? total_ns : deadline_ns;
}

// ---- URLs ---------------------------------------------------------------------------------------------------------

// Takes an http or https URL apart as fetch does: its host and port, a bracketed IPv6 host, and a path and query with
// what a request line cannot carry encoded. The fragment is no part of it.
dd_status web_url_parse(const dd_string url, dd_arena* arena, web_url* out)
{
	dd_string rest = {NULL, 0};
	bool secure = false;
	if (web_ieq_prefix(url, "https://"))
	{
		secure = true;
		rest = ld_string_make(url.p + 8, url.len - 8);
	}
	else if (web_ieq_prefix(url, "http://"))
	{
		rest = ld_string_make(url.p + 7, url.len - 7);
	}
	else
	{
		return DD_INVALID_ARGUMENT;
	}

	for (size_t i = 0; i < rest.len; ++i)
	{
		if (rest.p[i] == '#')
		{
			rest.len = i;
			break;
		}
	}

	size_t end = 0;
	while (end < rest.len && rest.p[end] != '/' && rest.p[end] != '?')
	{
		++end;
	}
	const dd_string authority = ld_string_make(rest.p, end);

	dd_string host = authority;
	dd_string port_text = {NULL, 0};
	if (authority.len != 0 && authority.p[0] == '[')
	{
		size_t close = 1;
		while (close < authority.len && authority.p[close] != ']')
		{
			++close;
		}
		if (close == authority.len)
		{
			return DD_INVALID_ARGUMENT;
		}
		const dd_string after = ld_string_make(authority.p + close + 1, authority.len - close - 1);
		if (after.len != 0 && after.p[0] != ':')
		{
			return DD_INVALID_ARGUMENT;
		}
		if (after.len != 0)
		{
			port_text = ld_string_make(after.p + 1, after.len - 1);
		}
		host = ld_string_make(authority.p + 1, close - 1);
	}
	else
	{
		for (size_t i = authority.len; i > 0; --i)
		{
			if (authority.p[i - 1] == ':')
			{
				port_text = ld_string_make(authority.p + i, authority.len - i);
				host = ld_string_make(authority.p, i - 1);
				break;
			}
		}
	}

	uint16_t port = 0;
	if (port_text.len != 0)
	{
		uint64_t value = 0;
		if (!web_parse_decimal_u64(port_text, &value) || value == 0 || value > 65535)
		{
			return DD_INVALID_ARGUMENT;
		}
		port = (uint16_t)value;
	}
	if (web_host_check(host, port) != DD_OK)
	{
		return DD_INVALID_ARGUMENT;
	}

	// The path is the root where a URL has none, and a query with no path is the root's.
	web_buf target;
	web_buf_init(&target, arena);
	if (end == rest.len || rest.p[end] == '?')
	{
		if (web_buf_put_byte(&target, '/') != DD_OK)
		{
			return target.status;
		}
	}
	for (size_t i = end; i < rest.len; ++i)
	{
		const uint8_t c = rest.p[i];
		if (c == '\\')
		{
			return DD_INVALID_ARGUMENT;
		}
		if (c <= 0x20 || c >= 0x7F)
		{
			if (web_buf_put_byte(&target, '%') != DD_OK ||
			    web_buf_put_byte(&target, (uint8_t)hex_digits[c >> 4]) != DD_OK ||
			    web_buf_put_byte(&target, (uint8_t)hex_digits[c & 15]) != DD_OK)
			{
				return target.status;
			}
		}
		else if (web_buf_put_byte(&target, c) != DD_OK)
		{
			return target.status;
		}
	}
	dd_string target_text = {NULL, 0};
	if (web_buf_finish(&target, &target_text) != DD_OK)
	{
		return target.status;
	}
	if (target_text.len >= INT32_MAX || (target_text.len >= 2 && target_text.p[0] == '/' && target_text.p[1] == '/'))
	{
		return DD_INVALID_ARGUMENT;
	}

	// The whole URL, as libcurl is given it: a bracketed IPv6 authority, and the port only where one was given.
	web_buf whole;
	web_buf_init(&whole, arena);
	if (web_buf_put_string(&whole, dd_string_cstr(secure ? "https://" : "http://")) != DD_OK)
	{
		return whole.status;
	}
	const bool bracket = memchr(host.p, ':', host.len) != NULL;
	if (bracket && web_buf_put_byte(&whole, '[') != DD_OK)
	{
		return whole.status;
	}
	if (web_buf_put_string(&whole, host) != DD_OK)
	{
		return whole.status;
	}
	if (bracket && web_buf_put_byte(&whole, ']') != DD_OK)
	{
		return whole.status;
	}
	if (port != 0)
	{
		char digits[8];
		snprintf(digits, sizeof digits, ":%" PRIu32, (uint32_t)port);
		if (web_buf_put_string(&whole, dd_string_cstr(digits)) != DD_OK)
		{
			return whole.status;
		}
	}
	if (web_buf_put_string(&whole, target_text) != DD_OK)
	{
		return whole.status;
	}

	dd_string whole_text = {NULL, 0};
	if (web_buf_finish(&whole, &whole_text) != DD_OK)
	{
		return whole.status;
	}
	out->secure = secure;
	out->host = host;
	out->port = port;
	out->target = target_text;
	out->url = whole_text;
	return DD_OK;
}

// ---- One transfer's draft -----------------------------------------------------------------------------------------

// What a block of response headers says: its status from the status line, and its Content-Length, Transfer-Encoding and
// Content-Type. The strings point into the block.
typedef struct web_block_info
{
	int32_t status;
	bool has_length;
	uint64_t length;
	bool bad_length;
	bool transfer_encoded;
	dd_string content_type;
} web_block_info;

static void web_scan_block(const dd_string block, web_block_info* info)
{
	info->status = 0;
	info->has_length = false;
	info->length = 0;
	info->bad_length = false;
	info->transfer_encoded = false;
	info->content_type = ld_string_make(NULL, 0);

	size_t at = 0;
	bool first = true;
	while (at < block.len)
	{
		size_t end = at;
		while (end < block.len && block.p[end] != '\n')
		{
			++end;
		}
		size_t line_end = end;
		if (line_end > at && block.p[line_end - 1] == '\r')
		{
			--line_end;
		}
		const dd_string line = ld_string_make(block.p + at, line_end - at);
		at = end < block.len ? end + 1 : block.len;

		if (first && web_ieq_prefix(line, "HTTP/"))
		{
			// The status is the digits after the first space: three of them.
			size_t space = 0;
			while (space < line.len && line.p[space] != ' ')
			{
				++space;
			}
			uint32_t status = 0;
			size_t digits = 0;
			while (space + 1 + digits < line.len && digits < 3 && line.p[space + 1 + digits] >= '0' &&
			       line.p[space + 1 + digits] <= '9')
			{
				status = status * 10 + (uint32_t)(line.p[space + 1 + digits] - '0');
				++digits;
			}
			info->status = digits != 0 ? (int32_t)status : 0;
		}
		first = false;

		size_t colon = 0;
		while (colon < line.len && line.p[colon] != ':')
		{
			++colon;
		}
		if (colon == line.len)
		{
			continue;
		}

		const dd_string name = ld_string_make(line.p, colon);
		const dd_string value = trim_space(ld_string_make(line.p + colon + 1, line.len - colon - 1));
		if (web_ieq(name, dd_string_cstr("Content-Length")))
		{
			uint64_t length = 0;
			if (!web_parse_decimal_u64(value, &length) || (info->has_length && info->length != length))
			{
				info->bad_length = true;
			}
			info->has_length = true;
			info->length = length;
		}
		else if (web_ieq(name, dd_string_cstr("Transfer-Encoding")))
		{
			info->transfer_encoded = true;
		}
		else if (web_ieq(name, dd_string_cstr("Content-Type")))
		{
			info->content_type = value;
		}
	}
}

static bool body_is_absent(const int32_t status)
{
	return status == 204 || status == 304 || (status >= 100 && status < 200);
}

dd_status web_xfer_header(web_xfer* x, const dd_view_u8 bytes)
{
	// A line that begins HTTP/ starts the response's block: a redirect's headers, and an interim answer, are not the
	// response's, so the block is begun again.
	if (web_ieq_prefix(ld_string_make(bytes.p, bytes.len), "HTTP/"))
	{
		x->response_headers.len = 0;
	}

	const size_t max = x->request->max_header_bytes;
	if (max != 0 && (x->response_headers.len > max || bytes.len > max - x->response_headers.len))
	{
		x->failure = DD_LIMIT;
		return DD_LIMIT;
	}

	const dd_status status = web_buf_put(&x->response_headers, bytes);
	if (status != DD_OK)
	{
		x->failure = status;
		return status;
	}

	// A blank line after a final status ends the block; the last such line is when the headers came.
	const bool blank = bytes.len == 2 ? bytes.p[0] == '\r' && bytes.p[1] == '\n' : bytes.len == 1 && bytes.p[0] == '\n';
	if (blank)
	{
		web_block_info info;
		web_scan_block(ld_string_make(x->response_headers.p, x->response_headers.len), &info);
		if (info.status >= 200)
		{
			x->headers_ns = web_now_ns() - x->started_ns;
		}
	}
	return DD_OK;
}

dd_status web_xfer_body(web_xfer* x, const dd_view_u8 bytes)
{
	if (bytes.len == 0)
	{
		return DD_OK;
	}

	const uint64_t max = x->request->max_response_bytes;
	if (max != 0 && x->received == 0)
	{
		// A length the response announces is refused before any of its body is kept.
		web_block_info info;
		web_scan_block(ld_string_make(x->response_headers.p, x->response_headers.len), &info);
		if (!body_is_absent(info.status) && info.has_length && info.length > max)
		{
			x->failure = DD_LIMIT;
			return DD_LIMIT;
		}
	}
	if (max != 0 && (x->received > max || (uint64_t)bytes.len > max - x->received))
	{
		x->failure = DD_LIMIT;
		return DD_LIMIT;
	}

	dd_status status = DD_OK;
	if (x->request->sink.write != NULL)
	{
		status = x->request->sink.write(x->request->sink.ctx, bytes);
	}
	else
	{
		status = web_buf_put(&x->response_body, bytes);
	}

	if (status != DD_OK)
	{
		x->failure = status;
		return status;
	}
	x->received += bytes.len;
	return DD_OK;
}

// What a finished transfer must show for its answer to stand: a status, a length it kept to, and no chunked framing
// beside a length.
static dd_status web_finish_transfer(web_xfer* x, dd_error* error)
{
	web_block_info info;
	web_scan_block(ld_string_make(x->response_headers.p, x->response_headers.len), &info);
	x->status = info.status;

	if (info.status < 100)
	{
		return web_fail(error, DD_IO, "the response gave no status");
	}
	if (info.bad_length)
	{
		return web_fail(error, DD_IO, "the response's length is not one length");
	}
	if (info.has_length && info.transfer_encoded)
	{
		return web_fail(error, DD_IO, "the response is sized and chunked");
	}
	if (!body_is_absent(info.status) && info.has_length && x->received != info.length)
	{
		return web_fail(error, DD_IO, "the body ended before the length the response announced");
	}

	if (x->headers_ns == 0)
	{
		x->headers_ns = web_now_ns() - x->started_ns;
	}
	return DD_OK;
}

// ---- Responses ----------------------------------------------------------------------------------------------------

typedef struct web_response_draft
{
	int32_t status;
	uint64_t headers_ns;
	uint64_t elapsed_ns;
	dd_string headers;
	dd_string content_type;
	dd_string url;
	dd_view_u8 body;
} web_response_draft;

static void web_response_layout(dd_packer* p, const void* draft_)
{
	const web_response_draft* d = (const web_response_draft*)draft_;
	const dd_ref root = dd_pack_space(p, sizeof(web_response), 8);
	const dd_ref headers = dd_pack_string(p, d->headers);
	const dd_ref content_type = dd_pack_string(p, d->content_type);
	const dd_ref url = dd_pack_string(p, d->url);
	const dd_ref body = dd_pack_bytes(p, d->body);

	web_response* r = (web_response*)dd_packer_at(p, root);
	if (r == NULL)
	{
		return;
	}
	r->status = d->status;
	r->reserved = 0;
	r->headers_ns = d->headers_ns;
	r->elapsed_ns = d->elapsed_ns;
	r->headers = headers;
	r->content_type = content_type;
	r->url = url;
	r->body = body;
}

// Packs the response as pack says, and names a failure in error.
static dd_status web_pack_response(const web_response_draft* draft, dd_pack* pack, const web_response** out,
                                   dd_error* error)
{
	const dd_block* block = NULL;
	const dd_status status = dd_pack_make(web_response_layout, draft, WEB_RESPONSE_MAGIC, WEB_RESPONSE_VERSION, pack,
	                                      &block);
	switch (status)
	{
	case DD_OK: *out = (const web_response*)block; return DD_OK;
	case DD_TOO_SMALL: return web_fail(error, status, "the buffer is too small for the response");
	case DD_TOO_LARGE: return web_fail(error, status, "the response is too large to pack");
	case DD_NO_MEMORY: return web_fail(error, status, "no memory for the response");
	case DD_INVALID_ARGUMENT:
	case DD_UNSUPPORTED:
	case DD_MALFORMED:
	case DD_TRUNCATED:
	case DD_LIMIT:
	case DD_NOT_FOUND:
	case DD_EXISTS:
	case DD_ACCESS_DENIED:
	case DD_IS_DIRECTORY:
	case DD_NOT_DIRECTORY:
	case DD_NOT_EMPTY:
	case DD_CHANGED:
	case DD_IO:
	case DD_REFUSED:
	case DD_CANCELLED:
	case DD_TIMEOUT: break;
	}
	return web_fail(error, status, "the response could not be packed");
}

dd_string web_response_headers(const web_response* response)
{
	return dd_block_string(&response->block, response->headers);
}

dd_string web_response_content_type(const web_response* response)
{
	return dd_block_string(&response->block, response->content_type);
}

dd_string web_response_url(const web_response* response)
{
	return dd_block_string(&response->block, response->url);
}

dd_view_u8 web_response_body(const web_response* response)
{
	return dd_block_bytes(&response->block, response->body);
}

// ---- A body into the caller's buffer -----------------------------------------------------------------------------

static dd_status web_sink_into_write(void* ctx, const dd_view_u8 bytes)
{
	web_buffer_sink* into = (web_buffer_sink*)ctx;
	const size_t room = into->buffer.len - into->len;
	const size_t n = bytes.len < room ? bytes.len : room;
	if (n != 0)
	{
		memcpy(into->buffer.p + into->len, bytes.p, n);
	}
	into->len += n;
	return n == bytes.len ? DD_OK : DD_TOO_SMALL;
}

web_sink web_sink_into(web_buffer_sink* into)
{
	LD_CHECK(into != NULL && into->len <= into->buffer.len);
	web_sink sink;
	sink.ctx = into;
	sink.write = web_sink_into_write;
	sink.finish = NULL;
	return sink;
}

// The URL a host's request goes to for target, for a backend that is not given the one it reached.
dd_status web_host_url(const web_host* host, const dd_string target, dd_arena* arena, dd_string* out)
{
	web_buf b;
	web_buf_init(&b, arena);
	dd_status status = web_buf_put_string(&b, dd_string_cstr(host->plain_http ? "http://" : "https://"));
	const bool bracket = memchr(host->name.p, ':', host->name.len) != NULL;
	if (status == DD_OK && bracket)
	{
		status = web_buf_put_byte(&b, '[');
	}
	if (status == DD_OK)
	{
		status = web_buf_put_string(&b, host->name);
	}
	if (status == DD_OK && bracket)
	{
		status = web_buf_put_byte(&b, ']');
	}
	if (status == DD_OK && host->port != 0)
	{
		char digits[8];
		snprintf(digits, sizeof digits, ":%" PRIu32, (uint32_t)host->port);
		status = web_buf_put_string(&b, dd_string_cstr(digits));
	}
	if (status == DD_OK)
	{
		status = web_buf_put_string(&b, target);
	}
	if (status != DD_OK)
	{
		return status;
	}
	return web_buf_finish(&b, out);
}

// ---- Sending ------------------------------------------------------------------------------------------------------

dd_status web_send(web_host* host, const web_request* request, dd_arena* scratch, dd_pack* pack,
                   const web_response** out, dd_error* error)
{
	if (host == NULL || request == NULL || scratch == NULL || pack == NULL || out == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no host, request, scratch, pack or answer");
	}
	if (request->verb != WEB_GET && request->verb != WEB_POST)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the request's method is not one web sends");
	}
	if (request->verb == WEB_GET && request->body.len != 0)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "a GET has no body");
	}

	dd_arena* const arena = scratch;
	const dd_arena_mark mark = dd_arena_save(arena);

	web_xfer x;
	memset(&x, 0, sizeof x);
	x.request = request;
	x.arena = arena;
	x.body = request->body;
	web_buf_init(&x.response_headers, arena);
	web_buf_init(&x.response_body, arena);

	dd_status status = web_request_target(request, arena, &x.target);
	if (status == DD_OK)
	{
		status = web_request_headers(request, arena, &x.headers);
	}
	if (status != DD_OK)
	{
		web_fail(error, status,
		         status == DD_NO_MEMORY ? "no memory for the request" : "the request cannot be sent safely");
	}
	else
	{
		x.started_ns = web_now_ns();
		status = web_backend_transfer(host, &x, error);
		if (x.failure != DD_OK)
		{
			// What a limit or the sink refused is the reason, whatever the backend said of it.
			status = x.failure;
			if (status == DD_LIMIT)
			{
				web_fail(error, DD_LIMIT, "the response passed a limit the request set");
			}
			else if (status == DD_NO_MEMORY)
			{
				web_fail(error, DD_NO_MEMORY, "no memory for the response");
			}
			else
			{
				web_fail(error, status, "the sink refused the body");
			}
		}
		else if (status == DD_OK)
		{
			status = web_finish_transfer(&x, error);
		}

		// A sink is told how the transfer ended, once; a file sink removes what it wrote when it did not end whole.
		if (request->sink.write != NULL && request->sink.finish != NULL)
		{
			request->sink.finish(request->sink.ctx, status == DD_OK);
		}
	}

	if (status == DD_OK)
	{
		dd_string headers = {NULL, 0};
		status = web_buf_finish(&x.response_headers, &headers);
		if (status != DD_OK)
		{
			web_fail(error, status, "no memory for the response headers");
		}
		else if (x.url.p == NULL)
		{
			status = web_host_url(host, x.target, arena, &x.url);
			if (status != DD_OK)
			{
				web_fail(error, status, "no memory for the response URL");
			}
		}
		if (status == DD_OK)
		{
			web_block_info info;
			web_scan_block(headers, &info);

			web_response_draft draft;
			draft.status = x.status;
			draft.headers_ns = x.headers_ns;
			draft.elapsed_ns = web_now_ns() - x.started_ns;
			draft.headers = headers;
			draft.content_type = info.content_type.p != NULL ? info.content_type : dd_string_cstr("");
			draft.url = x.url;
			draft.body = dd_string_bytes(ld_string_make(x.response_body.p, x.response_body.len));

			status = web_pack_response(&draft, pack, out, error);
		}
	}

	dd_arena_restore(arena, mark);
	return status;
}

// ---- fetch --------------------------------------------------------------------------------------------------------

dd_status web_fetch(const dd_string url, const web_request* request, dd_arena* scratch, dd_pack* pack,
                    const web_response** out, dd_error* error)
{
	if (request == NULL || scratch == NULL || pack == NULL || out == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no request, scratch, pack or answer");
	}
	if (request->verb != WEB_GET || request->path.len != 0 || request->query.len != 0 || request->body.len != 0 ||
	    request->sink.write != NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "a fetch is a GET of a whole URL, with no path, query or body");
	}

	dd_arena* const arena = scratch;
	const dd_arena_mark mark = dd_arena_save(arena);
	dd_status status = DD_OK;

	if (web_is_data_url(url))
	{
		web_data_url data;
		status = web_data_url_decode(url, arena, &data);
		if (status != DD_OK)
		{
			web_fail(error, status,
			         status == DD_NO_MEMORY ? "no memory for the data: URL" : "the data: URL cannot be read");
		}
		else if (request->max_response_bytes != 0 && data.data.len > request->max_response_bytes)
		{
			status = web_fail(error, DD_LIMIT, "the response passed a limit the request set");
		}
		else
		{
			web_response_draft draft;
			draft.status = 200;
			draft.headers_ns = 0;
			draft.elapsed_ns = 0;
			draft.headers = dd_string_cstr("");
			draft.content_type = data.media_type;
			draft.url = url;
			draft.body = dd_string_bytes(data.data);
			status = web_pack_response(&draft, pack, out, error);
		}
	}
	else
	{
		web_url parsed;
		status = web_url_parse(url, arena, &parsed);
		if (status != DD_OK)
		{
			web_fail(error, status,
			         status == DD_NO_MEMORY ? "no memory for the URL" : "not an http or https URL with a host");
		}
		else
		{
			web_host_config config;
			memset(&config, 0, sizeof config);
			config.name = parsed.host;
			config.port = parsed.port;
			config.plain_http = !parsed.secure;

			const size_t size = web_host_size(&config);
			uint8_t* const block = (uint8_t*)dd_arena_alloc(arena, size, 8);
			web_host* host = NULL;
			if (block == NULL)
			{
				status = web_fail(error, DD_NO_MEMORY, "no memory for the host");
			}
			else
			{
				status = web_host_init(ld_slice_u8_make(block, size), &config, &host, error);
			}

			if (status == DD_OK)
			{
				web_request sent = *request;
				sent.path = parsed.target;
				status = web_send(host, &sent, arena, pack, out, error);
				web_host_fini(host);
			}
		}
	}

	dd_arena_restore(arena, mark);
	return status;
}

// ---- Data URLs ----------------------------------------------------------------------------------------------------

static int32_t hex_value(const uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

// A % that two hex digits do not follow stays as it is.
static dd_status percent_decode(const dd_string text, web_buf* out)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		const int32_t high = text.p[i] == '%' && i + 2 < text.len ? hex_value(text.p[i + 1]) : -1;
		const int32_t low = high >= 0 ? hex_value(text.p[i + 2]) : -1;
		if (low >= 0)
		{
			if (web_buf_put_byte(out, (uint8_t)(high * 16 + low)) != DD_OK)
			{
				return out->status;
			}
			i += 2;
		}
		else if (web_buf_put_byte(out, text.p[i]) != DD_OK)
		{
			return out->status;
		}
	}
	return DD_OK;
}

static int32_t base64_value(const uint8_t c)
{
	if (c >= 'A' && c <= 'Z')
	{
		return c - 'A';
	}
	if (c >= 'a' && c <= 'z')
	{
		return c - 'a' + 26;
	}
	if (c >= '0' && c <= '9')
	{
		return c - '0' + 52;
	}
	if (c == '+')
	{
		return 62;
	}
	if (c == '/')
	{
		return 63;
	}
	return -1;
}

// The standard's forgiving base64: whitespace anywhere, the padding optional, nothing outside the alphabet, and never a
// single character left over. *ok is false for text that does not decode.
static dd_status forgiving_base64(const dd_string text, web_buf* out, bool* ok)
{
	web_buf clean;
	web_buf_init(&clean, out->arena);
	for (size_t i = 0; i < text.len; ++i)
	{
		if (!is_space(text.p[i]) && web_buf_put_byte(&clean, text.p[i]) != DD_OK)
		{
			return clean.status;
		}
	}

	size_t len = clean.len;
	if (len % 4 == 0 && len != 0 && clean.p[len - 1] == '=')
	{
		--len;
		if (len != 0 && clean.p[len - 1] == '=')
		{
			--len;
		}
	}

	*ok = len % 4 != 1;
	for (size_t i = 0; *ok && i < len; ++i)
	{
		*ok = base64_value(clean.p[i]) >= 0;
	}
	if (!*ok)
	{
		return DD_OK;
	}

	uint32_t acc = 0;
	int32_t bits = 0;
	for (size_t i = 0; i < len; ++i)
	{
		acc = (acc << 6) | (uint32_t)base64_value(clean.p[i]);
		bits += 6;
		if (bits >= 8)
		{
			bits -= 8;
			if (web_buf_put_byte(out, (uint8_t)(acc >> bits)) != DD_OK)
			{
				return out->status;
			}
		}
	}
	return DD_OK;
}

// Whether name is already in the list, which holds each name followed by a newline.
static bool name_listed(const dd_string list, const dd_string name)
{
	size_t at = 0;
	while (at < list.len)
	{
		size_t end = at;
		while (end < list.len && list.p[end] != '\n')
		{
			++end;
		}
		if (dd_string_eq(ld_string_make(list.p + at, end - at), name))
		{
			return true;
		}
		at = end + 1;
	}
	return false;
}

// A media type as the standard serialises one: its type and subtype in lower case, then each parameter with a name,
// once. *ok is false for one without a type and subtype.
static dd_status normalise_media_type(const dd_string text, web_buf* out, bool* ok)
{
	size_t semicolon = 0;
	while (semicolon < text.len && text.p[semicolon] != ';')
	{
		++semicolon;
	}
	const dd_string essence = trim_space(ld_string_make(text.p, semicolon));

	size_t slash = 0;
	while (slash < essence.len && essence.p[slash] != '/')
	{
		++slash;
	}
	*ok = slash < essence.len && is_token(ld_string_make(essence.p, slash)) &&
	      is_token(ld_string_make(essence.p + slash + 1, essence.len - slash - 1));
	if (!*ok)
	{
		return DD_OK;
	}

	for (size_t i = 0; i < essence.len; ++i)
	{
		if (web_buf_put_byte(out, ascii_lower(essence.p[i])) != DD_OK)
		{
			return out->status;
		}
	}

	web_buf names;
	web_buf_init(&names, out->arena);
	dd_string rest = semicolon < text.len ? ld_string_make(text.p + semicolon + 1, text.len - semicolon - 1)
	                                      : ld_string_make(NULL, 0);

	while (rest.len != 0)
	{
		size_t end = 0;
		while (end < rest.len && rest.p[end] != ';')
		{
			++end;
		}
		const dd_string parameter = trim_space(ld_string_make(rest.p, end));
		rest = end < rest.len ? ld_string_make(rest.p + end + 1, rest.len - end - 1) : ld_string_make(NULL, 0);

		size_t equals = 0;
		while (equals < parameter.len && parameter.p[equals] != '=')
		{
			++equals;
		}
		if (equals == parameter.len)
		{
			continue;
		}

		const dd_string name_text = ld_string_make(parameter.p, equals);
		const dd_string value = ld_string_make(parameter.p + equals + 1, parameter.len - equals - 1);
		if (!is_token(name_text) || value.len == 0)
		{
			continue;
		}

		web_buf lower;
		web_buf_init(&lower, out->arena);
		for (size_t i = 0; i < name_text.len; ++i)
		{
			if (web_buf_put_byte(&lower, ascii_lower(name_text.p[i])) != DD_OK)
			{
				return lower.status;
			}
		}
		dd_string name = {NULL, 0};
		if (web_buf_finish(&lower, &name) != DD_OK)
		{
			return lower.status;
		}
		if (name_listed(ld_string_make(names.p, names.len), name))
		{
			continue;
		}

		if (web_buf_put_byte(out, ';') != DD_OK || web_buf_put_string(out, name) != DD_OK ||
		    web_buf_put_byte(out, '=') != DD_OK || web_buf_put_string(out, value) != DD_OK)
		{
			return out->status;
		}
		if (web_buf_put_string(&names, name) != DD_OK || web_buf_put_byte(&names, '\n') != DD_OK)
		{
			return names.status;
		}
	}

	return DD_OK;
}

dd_status web_data_url_decode(const dd_string url, dd_arena* arena, web_data_url* out)
{
	if (!web_is_data_url(url))
	{
		return DD_INVALID_ARGUMENT;
	}

	dd_string input = ld_string_make(url.p + 5, url.len - 5);
	for (size_t i = 0; i < input.len; ++i)
	{
		if (input.p[i] == '#')
		{
			input.len = i;
			break;
		}
	}

	size_t comma = 0;
	while (comma < input.len && input.p[comma] != ',')
	{
		++comma;
	}
	if (comma == input.len)
	{
		return DD_INVALID_ARGUMENT;
	}

	dd_string media = trim_space(ld_string_make(input.p, comma));
	web_buf decoded;
	web_buf_init(&decoded, arena);
	if (percent_decode(ld_string_make(input.p + comma + 1, input.len - comma - 1), &decoded) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	dd_string data = ld_string_make(decoded.p, decoded.len);

	// ";base64" ends the media type, perhaps with spaces before it, and is no part of it.
	if (media.len >= 6 && web_ieq(ld_string_make(media.p + media.len - 6, 6), dd_string_cstr("base64")))
	{
		dd_string rest = ld_string_make(media.p, media.len - 6);
		while (rest.len != 0 && rest.p[rest.len - 1] == ' ')
		{
			rest.len--;
		}

		if (rest.len != 0 && rest.p[rest.len - 1] == ';')
		{
			web_buf bytes;
			web_buf_init(&bytes, arena);
			bool ok = false;
			if (forgiving_base64(data, &bytes, &ok) != DD_OK)
			{
				return DD_NO_MEMORY;
			}
			if (!ok)
			{
				return DD_INVALID_ARGUMENT;
			}
			data = ld_string_make(bytes.p, bytes.len);
			media = ld_string_make(rest.p, rest.len - 1);
		}
	}

	web_buf type;
	web_buf_init(&type, arena);
	if (media.len != 0 && media.p[0] == ';' && web_buf_put_string(&type, dd_string_cstr("text/plain")) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	if (web_buf_put_string(&type, media) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	web_buf normal;
	web_buf_init(&normal, arena);
	bool parsed = false;
	if (normalise_media_type(ld_string_make(type.p, type.len), &normal, &parsed) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	if (parsed)
	{
		if (web_buf_finish(&normal, &out->media_type) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
	}
	else
	{
		out->media_type = dd_string_cstr("text/plain;charset=US-ASCII");
	}
	out->data = data;
	return DD_OK;
}

dd_status web_data_url_parse(const dd_string url, dd_arena* scratch, const dd_slice_u8 out, web_data_url* parsed,
                             size_t* len)
{
	LD_CHECK(scratch != NULL && parsed != NULL && len != NULL);
	const dd_arena_mark mark = dd_arena_save(scratch);
	web_data_url decoded;
	dd_status status = web_data_url_decode(url, scratch, &decoded);
	size_t need = 0;
	if (status == DD_OK && !dd_add_size(decoded.media_type.len, decoded.data.len, &need))
	{
		status = DD_TOO_LARGE;
	}
	if (status == DD_OK)
	{
		*len = need;
		if (need > out.len)
		{
			status = DD_TOO_SMALL;
		}
		else
		{
			if (decoded.media_type.len != 0)
			{
				memcpy(out.p, decoded.media_type.p, decoded.media_type.len);
			}
			if (decoded.data.len != 0)
			{
				memcpy(out.p + decoded.media_type.len, decoded.data.p, decoded.data.len);
			}
			parsed->media_type = dd_string_make(out.p, decoded.media_type.len);
			parsed->data = dd_string_make(out.p + decoded.media_type.len, decoded.data.len);
		}
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// ---- Multipart form bodies ----------------------------------------------------------------------------------------

// Bytes written into the caller's storage: every byte counted, those that fit written, so an empty storage measures.
typedef struct web_out
{
	dd_slice_u8 storage;
	size_t len;
} web_out;

static void web_out_put(web_out* o, const dd_view_u8 bytes)
{
	if (o->len < o->storage.len && bytes.len != 0)
	{
		const size_t room = o->storage.len - o->len;
		memcpy(o->storage.p + o->len, bytes.p, bytes.len < room ? bytes.len : room);
	}
	if (!dd_add_size(o->len, bytes.len, &o->len))
	{
		o->len = SIZE_MAX;
	}
}

static void web_out_string(web_out* o, const dd_string text)
{
	web_out_put(o, dd_string_bytes(text));
}

static void web_out_text(web_out* o, const char* text)
{
	web_out_string(o, dd_string_cstr(text));
}

// A field or file name as a part names it: a header value, without quote or backslash, which would end the name.
static bool is_part_name(const dd_string text)
{
	if (!is_header_value(text))
	{
		return false;
	}
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '"' || text.p[i] == '\\')
		{
			return false;
		}
	}
	return true;
}

// One part: its boundary, its disposition - the field's name, and the file's where there is one - its type, its
// content, and the line that ends it.
static void put_part(web_out* o, const dd_string name, const dd_string file_name, const dd_string type,
                     const dd_view_u8 content)
{
	web_out_text(o, "--");
	web_out_text(o, web_boundary);
	web_out_text(o, "\r\nContent-Disposition: form-data; name=\"");
	web_out_string(o, name);
	web_out_text(o, "\"");
	if (file_name.p != NULL)
	{
		web_out_text(o, "; filename=\"");
		web_out_string(o, file_name);
		web_out_text(o, "\"");
	}
	web_out_text(o, "\r\nContent-Type: ");
	web_out_string(o, type);
	web_out_text(o, "\r\n\r\n");
	web_out_put(o, content);
	web_out_text(o, "\r\n");
}

// The parts of form, then the closing boundary; whether there was a part at all.
static bool form_build(const web_form* form, web_out* o)
{
	const dd_string text_type = dd_string_cstr("text/plain; charset=\"utf-8\"");
	for (size_t i = 0; i < form->fields.len; ++i)
	{
		const web_param* field = &form->fields.p[i];
		put_part(o, field->name, dd_string_make(NULL, 0), text_type, dd_string_bytes(field->value));
	}
	bool multipart = form->fields.len != 0;
	if (form->file_field.len != 0)
	{
		const bool zip = form->file_name.len >= 4 &&
		                 web_ieq(ld_string_make(form->file_name.p + form->file_name.len - 4, 4),
		                         dd_string_cstr(".zip"));
		const dd_string type = zip ? dd_string_cstr("application/x-zip-compressed")
		                           : dd_string_cstr("application/octet-stream");
		const dd_string file_name = form->file_name.p != NULL ? form->file_name : dd_string_cstr("");
		put_part(o, form->file_field, file_name, type, form->file);
		multipart = true;
	}
	if (multipart)
	{
		web_out_text(o, "--");
		web_out_text(o, web_boundary);
		web_out_text(o, "--");
	}
	return multipart;
}

dd_status web_form_encode(const web_form* form, const dd_slice_u8 out, web_form_body* body, size_t* len)
{
	LD_CHECK(form != NULL && body != NULL && len != NULL);
	for (size_t i = 0; i < form->fields.len; ++i)
	{
		if (!is_part_name(form->fields.p[i].name))
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	if (form->file_field.len != 0 && (!is_part_name(form->file_field) || !is_part_name(form->file_name)))
	{
		return DD_INVALID_ARGUMENT;
	}

	web_out measure = {dd_slice_u8_make(NULL, 0), 0};
	(void)form_build(form, &measure);
	if (measure.len > UINT32_MAX)
	{
		return DD_TOO_LARGE;
	}
	*len = measure.len;
	if (measure.len > out.len)
	{
		return DD_TOO_SMALL;
	}
	web_out write = {out, 0};
	const bool multipart = form_build(form, &write);
	LD_CHECK(write.len == measure.len);
	body->body = multipart ? dd_view_u8_make(out.p, write.len) : dd_view_u8_make(NULL, 0);
	body->content_type = multipart ? dd_string_cstr(web_form_content_type) : dd_string_cstr("");
	return DD_OK;
}

// ---- Connectivity -------------------------------------------------------------------------------------------------

bool web_is_online(void)
{
	return web_backend_is_online();
}
