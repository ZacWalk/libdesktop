// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the web suites' program, with the run's folder of sys_test_temp.h, and the helpers the suites share: the
// locked allocator, hosts, sends and fetches, URLs, and the files a test makes.

#include "web_tests.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// ---- The locked allocator ------------------------------------------------------------------------------------------

typedef struct web_t_locked
{
	dd_allocator alloc;
	const dd_allocator* inner;
	sys_mutex lock;
} web_t_locked;

// One test runs at a time, and a test's threads are joined before it ends, so one wrapper serves every test.
static web_t_locked web_t_shared;

static void* web_t_locked_alloc(void* ctx, const size_t size)
{
	web_t_locked* const l = (web_t_locked*)ctx;
	sys_mutex_lock_exclusive(&l->lock);
	void* const p = dd_alloc(l->inner, size);
	sys_mutex_unlock_exclusive(&l->lock);
	return p;
}

static void web_t_locked_free(void* ctx, void* p, const size_t size)
{
	web_t_locked* const l = (web_t_locked*)ctx;
	sys_mutex_lock_exclusive(&l->lock);
	dd_free(l->inner, p, size);
	sys_mutex_unlock_exclusive(&l->lock);
}

const dd_allocator* web_t_alloc(dd_test* t)
{
	web_t_shared.alloc.alloc = web_t_locked_alloc;
	web_t_shared.alloc.free = web_t_locked_free;
	web_t_shared.alloc.ctx = &web_t_shared;
	web_t_shared.inner = t->alloc;
	return &web_t_shared.alloc;
}

// ---- Text ----------------------------------------------------------------------------------------------------------

bool web_t_is(const dd_string text, const char* expected)
{
	return dd_string_eq(text, dd_string_cstr(expected));
}

dd_view_u8 web_t_text(const char* text)
{
	return dd_string_bytes(dd_string_cstr(text));
}

bool web_t_contains(const dd_view_u8 haystack, const char* needle)
{
	const size_t n = strlen(needle);
	if (n == 0)
	{
		return true;
	}
	if (haystack.len < n)
	{
		return false;
	}
	for (size_t i = 0; i + n <= haystack.len; ++i)
	{
		if (haystack.p[i] == (uint8_t)needle[0] && memcmp(haystack.p + i, needle, n) == 0)
		{
			return true;
		}
	}
	return false;
}

bool web_t_ends_with(const dd_string text, const dd_string end)
{
	return end.len <= text.len && (end.len == 0 || memcmp(text.p + text.len - end.len, end.p, end.len) == 0);
}

const char* web_t_url(char out[WEB_T_URL_BYTES], const uint16_t port, const char* path)
{
	const int32_t n = snprintf(out, WEB_T_URL_BYTES, "http://127.0.0.1:%" PRIu16 "%s", port, path);
	if (n < 0 || n >= WEB_T_URL_BYTES)
	{
		out[0] = '\0';
	}
	return out;
}

uint64_t web_t_ms_since(const uint64_t started_ns)
{
	return (sys_monotonic_ns() - started_ns) / 1000000u;
}

// ---- Hosts and sends -----------------------------------------------------------------------------------------------

web_host* web_t_host(dd_test* t, const uint16_t port, const char* user_agent)
{
	web_host_config config;
	memset(&config, 0, sizeof config);
	config.name = dd_string_cstr("127.0.0.1");
	config.user_agent = dd_string_cstr(user_agent);
	config.port = port;
	config.plain_http = true;

	web_host* host = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, web_host_create(&config, web_t_alloc(t), &host, &error)))
	{
		dd_test_note(t, error.text);
		return NULL;
	}
	return host;
}

void web_t_host_done(dd_test* t, web_host* host)
{
	web_host_destroy(host, web_t_alloc(t));
}

web_t_sent web_t_send(dd_test* t, web_host* host, const web_request* request)
{
	web_t_sent sent;
	memset(&sent, 0, sizeof sent);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, web_t_alloc(t), 0);
	dd_pack pack = dd_pack_alloc(web_t_alloc(t));
	sent.status = web_send(host, request, &scratch, &pack, &sent.response, &sent.error);
	sent.allocated = sent.status == DD_OK && pack.allocated;
	dd_arena_free(&scratch);
	return sent;
}

web_t_sent web_t_fetch(dd_test* t, const dd_string url, const web_request* request)
{
	web_t_sent sent;
	memset(&sent, 0, sizeof sent);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, web_t_alloc(t), 0);
	dd_pack pack = dd_pack_alloc(web_t_alloc(t));
	sent.status = web_fetch(url, request, &scratch, &pack, &sent.response, &sent.error);
	sent.allocated = sent.status == DD_OK && pack.allocated;
	dd_arena_free(&scratch);
	return sent;
}

void web_t_done(dd_test* t, web_t_sent* sent)
{
	if (sent->response != NULL && sent->allocated)
	{
		dd_block_free(&sent->response->block, web_t_alloc(t));
	}
	sent->response = NULL;
	sent->allocated = false;
}

dd_status web_t_send_status(dd_test* t, web_host* host, const web_request* request)
{
	web_t_sent sent = web_t_send(t, host, request);
	const dd_status status = sent.status;
	web_t_done(t, &sent);
	return status;
}

// ---- Files ---------------------------------------------------------------------------------------------------------

dd_string web_t_folder(dd_test* t, const char* name, const dd_slice_u8 storage)
{
	return sys_test_temp_dir(t, name, storage);
}

dd_string web_t_join(const dd_string folder, const char* name, const dd_slice_u8 storage)
{
	const size_t n = strlen(name);
	if (storage.len == 0 || folder.len > storage.len || n + 2 > storage.len - folder.len)
	{
		return dd_string_make(NULL, 0);
	}
	if (folder.len != 0)
	{
		memcpy(storage.p, folder.p, folder.len);
	}
	storage.p[folder.len] = '/';
	memcpy(storage.p + folder.len + 1, name, n);
	storage.p[folder.len + 1 + n] = '\0';
	return dd_string_make(storage.p, folder.len + 1 + n);
}

// Makes each folder of path's own after the run's folder, which is there: a test's names hold at most a folder or two.
static void web_t_make_folders(dd_test* t, const dd_string path)
{
	const dd_string run = sys_test_temp_folder(t);
	for (size_t i = run.len + 1; i < path.len; ++i)
	{
		if (path.p[i] == '/' || path.p[i] == '\\')
		{
			dd_error ignored;
			(void)sys_dir_create(dd_string_make(path.p, i), &ignored);
		}
	}
}

bool web_t_write(dd_test* t, const dd_string path, const dd_view_u8 bytes)
{
	if (!DD_EXPECT(t, path.len != 0))
	{
		return false;
	}
	web_t_make_folders(t, path);
	return sys_test_temp_write(t, path, bytes);
}

bool web_t_exists(const dd_string path)
{
	sys_file_info info;
	dd_error ignored;
	return sys_path_info(path, &info, &ignored) == DD_OK;
}

size_t web_t_read(const dd_string path, const dd_slice_u8 out)
{
	size_t size = 0;
	dd_error ignored;
	return sys_file_read_all(path, out, &size, &ignored) == DD_OK ? size : SIZE_MAX;
}

size_t web_t_entries(dd_test* t, const dd_string folder)
{
	const dd_allocator* const alloc = web_t_alloc(t);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 0);
	dd_pack pack = dd_pack_alloc(alloc);
	const dd_block* listing = NULL;
	dd_error ignored;
	size_t count = SIZE_MAX;
	if (sys_listing_list(folder, true, &scratch, &pack, &listing, &ignored) == DD_OK)
	{
		(void)sys_listing_entries(listing, &count);
		if (pack.allocated)
		{
			dd_block_free(listing, alloc);
		}
	}
	dd_arena_free(&scratch);
	return count;
}

dd_string web_t_env(const char* name, const dd_slice_u8 storage)
{
	dd_string value = dd_string_make(NULL, 0);
	size_t needed = 0;
	dd_error ignored;
	if (sys_env_get(dd_string_cstr(name), storage, &value, &needed, &ignored) != DD_OK)
	{
		return dd_string_make(NULL, 0);
	}
	return value;
}

bool web_t_env_set(const char* name)
{
	uint8_t storage[256];
	return web_t_env(name, dd_slice_u8_make(storage, sizeof storage)).len != 0;
}

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {
		&web_client_suite, &web_async_suite, &web_crash_suite, &web_download_suite, &web_platform_suite,
	};
	return sys_test_temp_main(argc, argv, suites, sizeof suites / sizeof suites[0], "libdesktop-web");
}
