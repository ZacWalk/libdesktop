// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the verified download against the local server, as every system makes it: a good download, one cut short,
// one cancelled, a redirect followed, the refusals made before any request, and the application's updates folder. What
// a download is held to differs - a digest the publisher serves, or the file's Authenticode signature - and the
// system's own cases are in its platform suite. Also the SHA-256 the digests are made with, against the standard's own
// answers.

#include "web_tests.h"

#include "web_digest.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	PATH_BYTES = 1024,
	ROUTE_BYTES = 96,
	DIGEST_LINE_BYTES = 176
};

// ---- The helpers the platform suites share -------------------------------------------------------------------------

web_download web_t_download_from(const uint16_t port, const char* file, const dd_string folder, const char* signer)
{
	web_download download;
	memset(&download, 0, sizeof download);
	download.host.name = dd_string_cstr("127.0.0.1");
	download.host.port = port;
	download.host.plain_http = true;
	download.file_name = dd_string_cstr(file);
	download.folder = folder;
	download.expected_signer = dd_string_cstr(signer);
	return download;
}

web_t_downloaded web_t_run_download(dd_test* t, const web_download* download)
{
	web_t_downloaded result;
	memset(&result, 0, sizeof result);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, web_t_alloc(t), 0);
	dd_string path = dd_string_make(NULL, 0);
	result.status = web_download_and_verify(download, &scratch,
	                                        dd_slice_u8_make((uint8_t*)result.path, sizeof result.path - 1), &path,
	                                        &result.error);
	result.path_len = path.len;
	result.path[path.len] = '\0';
	dd_arena_free(&scratch);
	return result;
}

void web_t_sha256_hex(const dd_view_u8 bytes, char out[65])
{
	static const char digits[] = "0123456789abcdef";
	web_sha256 hash;
	web_sha256_init(&hash);
	web_sha256_update(&hash, bytes);
	uint8_t digest[WEB_SHA256_BYTES];
	web_sha256_finish(&hash, digest);
	for (size_t i = 0; i < WEB_SHA256_BYTES; ++i)
	{
		out[2 * i] = digits[digest[i] >> 4];
		out[2 * i + 1] = digits[digest[i] & 15];
	}
	out[64] = '\0';
}

// ---- This suite's helpers ------------------------------------------------------------------------------------------

// The digest of bytes in sha256sum's format, as a publisher serves it beside the file at /<name>.sha256, where the
// system holds a download to one. line must outlive the server.
static void serve_digest(web_server* s, const char* name, const dd_view_u8 bytes, char line[DIGEST_LINE_BYTES],
                         web_server_canned* canned)
{
	if (!web_t_serves_digest())
	{
		return;
	}
	char hex[65];
	web_t_sha256_hex(bytes, hex);
	(void)snprintf(line, DIGEST_LINE_BYTES, "%s  %s\n", hex, name);
	char route[ROUTE_BYTES];
	(void)snprintf(route, sizeof route, "/%s.sha256", name);
	memset(canned, 0, sizeof *canned);
	canned->status = 200;
	canned->text = line;
	web_server_route(s, route, web_server_canned_route, canned);
}

// The file at path is bytes.
static bool holds(dd_test* t, const char* path, const dd_view_u8 bytes)
{
	const dd_allocator* const alloc = web_t_alloc(t);
	uint8_t* const read = (uint8_t*)dd_alloc(alloc, bytes.len + 1);
	if (read == NULL)
	{
		return false;
	}
	const size_t len = web_t_read(dd_string_cstr(path), dd_slice_u8_make(read, bytes.len + 1));
	const bool same = len == bytes.len && memcmp(read, bytes.p, bytes.len) == 0;
	dd_free(alloc, read, bytes.len + 1);
	return same;
}

static void cancel_later(void* ctx)
{
	sys_sleep_ms(300);
	sys_cancel_request((sys_cancel*)ctx);
}

// ---- The cases -----------------------------------------------------------------------------------------------------

static void a_verified_download_is_put_in_place(dd_test* t)
{
	dd_slice_u8 sample;
	if (!web_t_sample(t, &sample))
	{
		return;
	}
	const dd_view_u8 bytes = dd_slice_u8_view(sample);
	web_server_canned file;
	memset(&file, 0, sizeof file);
	file.status = 200;
	file.bytes = bytes;
	web_server_canned digest;
	char line[DIGEST_LINE_BYTES];
	char route[ROUTE_BYTES];
	(void)snprintf(route, sizeof route, "/%s", web_t_sample_name());
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "good", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s != NULL)
	{
		web_server_route(s, route, web_server_canned_route, &file);
		serve_digest(s, web_t_sample_name(), bytes, line, &digest);
		const web_download download = web_t_download_from(web_server_port(s), web_t_sample_name(), folder,
		                                                  web_t_sample_signer());
		const web_t_downloaded result = web_t_run_download(t, &download);
		if (!DD_EXPECT_OK(t, result.status))
		{
			dd_test_note(t, result.error.text);
		}
		DD_EXPECT(t, result.path_len != 0 && web_t_exists(dd_string_cstr(result.path)));
		DD_EXPECT(t, holds(t, result.path, bytes));
		DD_EXPECT_EQ_U64(t, 1, web_t_entries(t, folder));
		web_server_stop(s);
	}
	dd_free(web_t_alloc(t), sample.p, sample.len);
}

static void a_download_cut_short_is_removed(dd_test* t)
{
	web_server_script cut = {{{"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\nabc", 0}}, 1};
	web_server_canned digest;
	char line[DIGEST_LINE_BYTES];
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "cut-short", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/app.bin", web_server_scripted_route, &cut);
	// The digest of the bytes the file would have had: it is cut short before they matter.
	serve_digest(s, "app.bin", web_t_text("abc"), line, &digest);
	const web_download download = web_t_download_from(web_server_port(s), "app.bin", folder, web_t_sample_signer());
	const web_t_downloaded result = web_t_run_download(t, &download);
	DD_EXPECT_STATUS(t, DD_IO, result.status);
	DD_EXPECT_EQ_U64(t, 0, result.path_len);
	DD_EXPECT_EQ_U64(t, 0, web_t_entries(t, folder));
	web_server_stop(s);
}

static void a_cancelled_download_leaves_nothing(dd_test* t)
{
	web_server_script stall = {{{"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\nabc", 0},
	                            {"defghi", 10000}},
	                           2};
	web_server_canned digest;
	char line[DIGEST_LINE_BYTES];
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "cancelled", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/app.bin", web_server_scripted_route, &stall);
	serve_digest(s, "app.bin", web_t_text("abc"), line, &digest);
	web_download download = web_t_download_from(web_server_port(s), "app.bin", folder, web_t_sample_signer());
	sys_cancel cancel;
	memset(&cancel, 0, sizeof cancel);
	download.cancel = &cancel;

	sys_thread canceller;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, sys_thread_start(&canceller, cancel_later, &cancel, &error)))
	{
		const uint64_t started = sys_monotonic_ns();
		const web_t_downloaded result = web_t_run_download(t, &download);
		const uint64_t waited = web_t_ms_since(started);
		sys_thread_join(&canceller);
		DD_EXPECT_OK(t, result.status);
		DD_EXPECT_EQ_U64(t, 0, result.path_len);
		DD_EXPECT(t, sys_cancel_requested(&cancel));
		DD_EXPECT(t, waited < 5000);
		DD_EXPECT_EQ_U64(t, 0, web_t_entries(t, folder));
	}
	web_server_stop(s);
}

static void a_redirect_is_followed_to_the_file(dd_test* t)
{
	dd_slice_u8 sample;
	if (!web_t_sample(t, &sample))
	{
		return;
	}
	const dd_view_u8 bytes = dd_slice_u8_view(sample);
	char route[ROUTE_BYTES];
	char target[ROUTE_BYTES];
	char location[ROUTE_BYTES + 16];
	(void)snprintf(route, sizeof route, "/%s", web_t_sample_name());
	(void)snprintf(target, sizeof target, "/files/%s", web_t_sample_name());
	(void)snprintf(location, sizeof location, "Location: %s\r\n", target);
	web_server_canned moved;
	memset(&moved, 0, sizeof moved);
	moved.status = 302;
	moved.text = "";
	moved.headers = location;
	web_server_canned file;
	memset(&file, 0, sizeof file);
	file.status = 200;
	file.bytes = bytes;
	web_server_canned digest;
	char line[DIGEST_LINE_BYTES];
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "redirect", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s != NULL)
	{
		web_server_route(s, route, web_server_canned_route, &moved);
		web_server_route(s, target, web_server_canned_route, &file);
		serve_digest(s, web_t_sample_name(), bytes, line, &digest);
		const web_download download = web_t_download_from(web_server_port(s), web_t_sample_name(), folder,
		                                                  web_t_sample_signer());
		const web_t_downloaded result = web_t_run_download(t, &download);
		if (!DD_EXPECT_OK(t, result.status))
		{
			dd_test_note(t, result.error.text);
		}
		DD_EXPECT(t, holds(t, result.path, bytes));
		web_server_stop(s);
	}
	dd_free(web_t_alloc(t), sample.p, sample.len);
}

static void a_name_that_is_no_file_name_is_refused_before_any_request(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "bad-name", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s == NULL)
	{
		return;
	}
	const web_download download = web_t_download_from(web_server_port(s), "../app.bin", folder, web_t_sample_signer());
	const web_t_downloaded result = web_t_run_download(t, &download);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, result.status);
	DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));
	web_server_stop(s);
}

static void a_download_without_folder_or_app_is_refused(dd_test* t)
{
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	const web_download download = web_t_download_from(web_server_port(s), "app.bin", dd_string_make(NULL, 0),
	                                                  web_t_sample_signer());
	const web_t_downloaded result = web_t_run_download(t, &download);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, result.status);
	DD_EXPECT_EQ_U64(t, 0, result.path_len);
	DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));
	web_server_stop(s);
}

static void a_path_longer_than_its_storage_is_refused_before_any_request(dd_test* t)
{
	web_server_canned file = {200, "abc", {NULL, 0}, NULL};
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "short-path", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/app.bin", web_server_canned_route, &file);
	const web_download download = web_t_download_from(web_server_port(s), "app.bin", folder, web_t_sample_signer());
	dd_arena scratch;
	dd_arena_init_growable(&scratch, web_t_alloc(t), 0);
	uint8_t out[8];
	memset(out, 0xAA, sizeof out);
	dd_string path = dd_string_cstr("unset");
	dd_error error;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 web_download_and_verify(&download, &scratch, dd_slice_u8_make(out, sizeof out), &path, &error));
	DD_EXPECT_EQ_U64(t, 0, path.len);
	DD_EXPECT_EQ_U64(t, 0xAA, out[0]);
	DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));
	DD_EXPECT_EQ_U64(t, 0, web_t_entries(t, folder));
	dd_arena_free(&scratch);
	web_server_stop(s);
}

typedef struct a_download_run
{
	uint16_t port;
	dd_string folder;
} a_download_run;

static dd_status download_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	const a_download_run* const run = (const a_download_run*)ctx;
	const web_download download = web_t_download_from(run->port, web_t_sample_name(), run->folder,
	                                                  web_t_sample_signer());
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 4096);
	uint8_t out[PATH_BYTES];
	dd_string path = dd_string_make(NULL, 0);
	dd_error error;
	dd_status status = web_download_and_verify(&download, &scratch, dd_slice_u8_make(out, sizeof out), &path, &error);
	if (status == DD_OK && path.len == 0)
	{
		// A download that answers no path put nothing in place.
		status = DD_IO;
	}
	dd_arena_free(&scratch);
	return status;
}

static void a_download_survives_the_refusal_of_each_allocation(dd_test* t)
{
	dd_slice_u8 sample;
	if (!web_t_sample(t, &sample))
	{
		return;
	}
	const dd_view_u8 bytes = dd_slice_u8_view(sample);
	web_server_canned file;
	memset(&file, 0, sizeof file);
	file.status = 200;
	file.bytes = bytes;
	web_server_canned digest;
	char line[DIGEST_LINE_BYTES];
	char route[ROUTE_BYTES];
	(void)snprintf(route, sizeof route, "/%s", web_t_sample_name());
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "refused", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s != NULL)
	{
		web_server_route(s, route, web_server_canned_route, &file);
		serve_digest(s, web_t_sample_name(), bytes, line, &digest);
		a_download_run run;
		run.port = web_server_port(s);
		run.folder = folder;
		dd_test_refuse_each(t, download_through, &run);
		// Whatever was refused, the folder holds the file put in place and no staged one.
		DD_EXPECT_EQ_U64(t, 1, web_t_entries(t, folder));
		web_server_stop(s);
	}
	dd_free(web_t_alloc(t), sample.p, sample.len);
}

static void the_updates_folder_is_the_applications_cache_folder(dd_test* t)
{
	// The folder is the user's own, so the case runs only when asked, as the other intrusive tests do.
	if (!web_t_env_set("LD_TEST_USER_FOLDERS"))
	{
		dd_test_skip(t, "makes a folder in the user's cache folder: set LD_TEST_USER_FOLDERS to run it");
		return;
	}
	char name[64];
	char stem[64];
	(void)snprintf(name, sizeof name, "LibdesktopWebTest%" PRIu64, sys_monotonic_ns());
	for (size_t i = 0; i <= strlen(name); ++i)
	{
		stem[i] = name[i] >= 'A' && name[i] <= 'Z' ? (char)(name[i] - 'A' + 'a') : name[i];
	}
	sys_app app;
	app.name = dd_string_cstr(name);
	app.stem = dd_string_cstr(stem);

	uint8_t root_storage[PATH_BYTES];
	const dd_string root = web_t_cache_root(app.name, app.stem, dd_slice_u8_make(root_storage, sizeof root_storage));
	if (!DD_EXPECT(t, root.len != 0))
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, web_t_alloc(t), 0);
	uint8_t out[PATH_BYTES];
	dd_string folder = dd_string_make(NULL, 0);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, web_updates_folder(&app, &scratch, dd_slice_u8_make(out, sizeof out), &folder, &error)))
	{
		// The folder made is the one under the cache folder: a file put in it is there.
		uint8_t probe_storage[PATH_BYTES];
		uint8_t updates_storage[PATH_BYTES];
		uint8_t expected_storage[PATH_BYTES];
		const dd_string probe = web_t_join(folder, "probe", dd_slice_u8_make(probe_storage, sizeof probe_storage));
		const dd_string updates = web_t_join(root, "updates",
		                                     dd_slice_u8_make(updates_storage, sizeof updates_storage));
		const dd_string expected = web_t_join(updates, "probe",
		                                      dd_slice_u8_make(expected_storage, sizeof expected_storage));
		DD_EXPECT(t, sys_test_temp_write(t, probe, web_t_text("probe")));
		DD_EXPECT(t, web_t_exists(expected));

		// One byte short: nothing written.
		dd_string again = dd_string_make(NULL, 0);
		memset(out, 0xAA, sizeof out);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 web_updates_folder(&app, &scratch, dd_slice_u8_make(out, folder.len - 1), &again, &error));
		DD_EXPECT_EQ_U64(t, 0xAA, out[0]);
	}
	else
	{
		dd_test_note(t, error.text);
	}
	DD_EXPECT_OK(t, sys_test_remove_tree(root, web_t_alloc(t), &error));
	dd_arena_free(&scratch);
}

static void sha256_answers_the_standard_vectors(dd_test* t)
{
	static const struct
	{
		const char* text;
		const char* digest;
	} vectors[] = {
		{"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
		{"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
		{"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
	     "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
	};
	char hex[65];
	for (size_t i = 0; i < sizeof vectors / sizeof vectors[0]; ++i)
	{
		web_t_sha256_hex(web_t_text(vectors[i].text), hex);
		DD_EXPECT_STR(t, vectors[i].digest, dd_string_cstr(hex));
	}

	enum
	{
		MILLION = 1000000
	};
	static const char expected[] = "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0";
	uint8_t* const million = (uint8_t*)dd_alloc(web_t_alloc(t), MILLION);
	if (!DD_EXPECT(t, million != NULL))
	{
		return;
	}
	memset(million, 'a', MILLION);
	web_t_sha256_hex(dd_view_u8_make(million, MILLION), hex);
	DD_EXPECT_STR(t, expected, dd_string_cstr(hex));

	// The same bytes streamed in pieces of every size from 1 to 1000, which cross the blocks every way.
	web_sha256 hash;
	web_sha256_init(&hash);
	size_t step = 1;
	for (size_t offset = 0; offset < MILLION; step = step * 3 % 1000 + 1)
	{
		const size_t count = step < MILLION - offset ? step : MILLION - offset;
		web_sha256_update(&hash, dd_view_u8_make(million + offset, count));
		offset += count;
	}
	uint8_t digest[WEB_SHA256_BYTES];
	web_sha256_finish(&hash, digest);
	static const char digits[] = "0123456789abcdef";
	for (size_t i = 0; i < WEB_SHA256_BYTES; ++i)
	{
		hex[2 * i] = digits[digest[i] >> 4];
		hex[2 * i + 1] = digits[digest[i] & 15];
	}
	hex[64] = '\0';
	DD_EXPECT_STR(t, expected, dd_string_cstr(hex));
	dd_free(web_t_alloc(t), million, MILLION);
}

static void the_sha256_of_a_file_is_that_of_its_bytes(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	uint8_t path_storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "digest", dd_slice_u8_make(storage, sizeof storage));
	const dd_string path = web_t_join(folder, "abc.txt", dd_slice_u8_make(path_storage, sizeof path_storage));
	if (folder.len == 0 || path.len == 0 || !web_t_write(t, path, web_t_text("abc")))
	{
		return;
	}
	uint8_t digest[WEB_SHA256_BYTES];
	if (DD_EXPECT_OK(t, web_file_sha256(path, digest)))
	{
		DD_EXPECT_EQ_U64(t, 0xba, digest[0]);
		DD_EXPECT_EQ_U64(t, 0x78, digest[1]);
		DD_EXPECT_EQ_U64(t, 0xad, digest[WEB_SHA256_BYTES - 1]);
	}
	uint8_t missing_storage[PATH_BYTES];
	const dd_string missing = web_t_join(folder, "missing.txt",
	                                     dd_slice_u8_make(missing_storage, sizeof missing_storage));
	DD_EXPECT_STATUS(t, DD_IO, web_file_sha256(missing, digest));
	const dd_string expected = DD_STR("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	const dd_string wrong = DD_STR("aa7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	DD_EXPECT_OK(t, web_file_verify_sha256(path, expected, NULL));
	DD_EXPECT_STATUS(t, DD_MALFORMED, web_file_verify_sha256(path, wrong, NULL));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_file_verify_sha256(path, dd_string_cstr("not a digest"), NULL));
	DD_EXPECT_STATUS(t, DD_IO, web_file_verify_sha256(missing, expected, NULL));
}

static const dd_test_case download_cases[] = {
	{"a_verified_download_is_put_in_place", a_verified_download_is_put_in_place},
	{"a_download_cut_short_is_removed", a_download_cut_short_is_removed},
	{"a_cancelled_download_leaves_nothing", a_cancelled_download_leaves_nothing},
	{"a_redirect_is_followed_to_the_file", a_redirect_is_followed_to_the_file},
	{"a_name_that_is_no_file_name_is_refused_before_any_request",
     a_name_that_is_no_file_name_is_refused_before_any_request},
	{"a_download_without_folder_or_app_is_refused", a_download_without_folder_or_app_is_refused},
	{"a_path_longer_than_its_storage_is_refused_before_any_request",
     a_path_longer_than_its_storage_is_refused_before_any_request},
	{"a_download_survives_the_refusal_of_each_allocation", a_download_survives_the_refusal_of_each_allocation},
	{"the_updates_folder_is_the_applications_cache_folder", the_updates_folder_is_the_applications_cache_folder},
	{"sha256_answers_the_standard_vectors", sha256_answers_the_standard_vectors},
	{"the_sha256_of_a_file_is_that_of_its_bytes", the_sha256_of_a_file_is_that_of_its_bytes},
};

const dd_test_suite web_download_suite = {"web.download", download_cases,
                                          sizeof download_cases / sizeof download_cases[0]};
