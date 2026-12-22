// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the web tests hold a download to on Windows - the file's Authenticode signature, against a program
// Windows ships that embeds its Microsoft signature - and the cases of Windows alone: a file with no signature, one
// signed by someone else, one altered after it was signed, a download with no signer to check, and a staged file no
// one else may write.

#include "web_tests.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

enum
{
	PATH_BYTES = 1024
};

// A Windows program that embeds its signature. The Microsoft-signed notepad.exe carries its signature in a catalog
// instead, which the file itself does not hold.
static const char signed_program[] = "\\System32\\microsoft.windows.softwarelogo.showdesktop.exe";

bool web_t_prepare_crash_locks(dd_test* t)
{
	(void)t;
	return true;
}

bool web_t_sample(dd_test* t, dd_slice_u8* bytes)
{
	uint8_t root_storage[512];
	const dd_string root = web_t_env("SystemRoot", dd_slice_u8_make(root_storage, sizeof root_storage));
	char path_text[PATH_BYTES];
	const int32_t n = root.len == 0 ? -1
	                                : snprintf(path_text, sizeof path_text, "%.*s%s", (int32_t)root.len,
	                                           (const char*)root.p, signed_program);
	if (n < 0 || (size_t)n >= sizeof path_text)
	{
		dd_test_skip(t, "the system has no folder to find its signed program in");
		return false;
	}
	const dd_string path = dd_string_cstr(path_text);

	size_t size = 0;
	dd_error error;
	const dd_status asked = sys_file_read_all(path, dd_slice_u8_make(NULL, 0), &size, &error);
	if ((asked != DD_TOO_SMALL && asked != DD_OK) || size == 0)
	{
		dd_test_skip(t, "the system has no signed program to serve");
		return false;
	}
	uint8_t* const p = (uint8_t*)dd_alloc(web_t_alloc(t), size);
	if (!DD_EXPECT(t, p != NULL))
	{
		return false;
	}
	size_t read = 0;
	if (!DD_EXPECT_OK(t, sys_file_read_all(path, dd_slice_u8_make(p, size), &read, &error)) ||
	    !DD_EXPECT_EQ_U64(t, size, read))
	{
		dd_free(web_t_alloc(t), p, size);
		return false;
	}
	*bytes = dd_slice_u8_make(p, size);
	return true;
}

// The name the signed sample is downloaded as: a Windows program, so the file has the type of the program it stands
// for.
const char* web_t_sample_name(void)
{
	return "app.exe";
}

const char* web_t_sample_signer(void)
{
	return "Microsoft Corporation";
}

bool web_t_serves_digest(void)
{
	return false;
}

bool web_t_times_each_operation(void)
{
	return true;
}

dd_string web_t_cache_root(const dd_string name, const dd_string stem, const dd_slice_u8 storage)
{
	(void)stem;
	uint8_t local_storage[PATH_BYTES];
	const dd_string local = web_t_env("LOCALAPPDATA", dd_slice_u8_make(local_storage, sizeof local_storage));
	const int32_t n = local.len == 0 || name.len == 0 || storage.len == 0
	                      ? -1
	                      : snprintf((char*)storage.p, storage.len, "%.*s\\%.*s", (int32_t)local.len,
	                                 (const char*)local.p, (int32_t)name.len, (const char*)name.p);
	if (n < 0 || (size_t)n >= storage.len)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(storage.p, (size_t)n);
}

// ---- The cases -----------------------------------------------------------------------------------------------------

// Serves bytes as the file name and downloads it, held to signer: what the download answered.
static web_t_downloaded serve_and_download(dd_test* t, const char* folder_name, const char* name,
                                           const dd_view_u8 bytes, const char* signer, size_t* entries)
{
	web_t_downloaded result;
	memset(&result, 0, sizeof result);
	result.status = DD_IO;
	*entries = SIZE_MAX;
	char route[128];
	(void)snprintf(route, sizeof route, "/%s", name);
	web_server_canned file;
	memset(&file, 0, sizeof file);
	file.status = 200;
	file.bytes = bytes;
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, folder_name, dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s != NULL)
	{
		web_server_route(s, route, web_server_canned_route, &file);
		const web_download download = web_t_download_from(web_server_port(s), name, folder, signer);
		result = web_t_run_download(t, &download);
		*entries = web_t_entries(t, folder);
		web_server_stop(s);
	}
	return result;
}

static void an_unsigned_file_is_refused(dd_test* t)
{
	size_t entries = 0;
	const web_t_downloaded result = serve_and_download(t, "unsigned", "app.bin", web_t_text("abc"),
	                                                   web_t_sample_signer(), &entries);
	DD_EXPECT_STATUS(t, DD_IO, result.status);
	DD_EXPECT_EQ_U64(t, 0, entries);
}

static void a_file_signed_by_someone_else_is_refused(dd_test* t)
{
	dd_slice_u8 sample;
	if (!web_t_sample(t, &sample))
	{
		return;
	}
	size_t entries = 0;
	const web_t_downloaded result = serve_and_download(t, "other-signer", web_t_sample_name(), dd_slice_u8_view(sample),
	                                                   "Someone Else", &entries);
	DD_EXPECT_STATUS(t, DD_IO, result.status);
	DD_EXPECT_EQ_U64(t, 0, entries);
	dd_free(web_t_alloc(t), sample.p, sample.len);
}

static void a_file_altered_after_signing_is_refused(dd_test* t)
{
	dd_slice_u8 sample;
	if (!web_t_sample(t, &sample))
	{
		return;
	}
	sample.p[sample.len / 2] = (uint8_t)(sample.p[sample.len / 2] ^ 0x40);
	size_t entries = 0;
	const web_t_downloaded result = serve_and_download(t, "altered", web_t_sample_name(), dd_slice_u8_view(sample),
	                                                   web_t_sample_signer(), &entries);
	DD_EXPECT_STATUS(t, DD_IO, result.status);
	DD_EXPECT(t, web_t_contains(web_t_text(result.error.text), "does not verify"));
	DD_EXPECT_EQ_U64(t, 0, entries);
	dd_free(web_t_alloc(t), sample.p, sample.len);
}

static void a_download_with_no_signer_is_refused_before_any_request(dd_test* t)
{
	web_server_canned file = {200, "abc", {NULL, 0}, NULL};
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "no-signer", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/app.bin", web_server_canned_route, &file);
	const web_download download = web_t_download_from(web_server_port(s), "app.bin", folder, "");
	const web_t_downloaded result = web_t_run_download(t, &download);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, result.status);
	DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));
	web_server_stop(s);
}

typedef struct staged_probe
{
	const char* folder;
	sys_cancel* cancel;
	bool found;
	dd_status write_status;
	dd_status read_status;
} staged_probe;

// Waits for the download to stage its file, tries to open it for writing and for reading, then cancels the download.
static void probe_staged(void* ctx)
{
	staged_probe* const probe = (staged_probe*)ctx;
	char pattern[PATH_BYTES];
	(void)snprintf(pattern, sizeof pattern, "%s\\*", probe->folder);
	for (int32_t tries = 0; tries < 100 && !probe->found; ++tries)
	{
		sys_sleep_ms(20);
		WIN32_FIND_DATAA entry;
		const HANDLE find = FindFirstFileA(pattern, &entry);
		if (find == INVALID_HANDLE_VALUE)
		{
			continue;
		}
		do
		{
			if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
			{
				continue;
			}
			char path[PATH_BYTES];
			(void)snprintf(path, sizeof path, "%s\\%s", probe->folder, entry.cFileName);
			dd_error ignored;
			sys_file file;
			const sys_open_mode write = {SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
			probe->write_status = sys_file_open(dd_string_cstr(path), write, &file, &ignored);
			if (probe->write_status == DD_OK)
			{
				sys_file_close(&file);
			}
			const sys_open_mode read = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
			probe->read_status = sys_file_open(dd_string_cstr(path), read, &file, &ignored);
			if (probe->read_status == DD_OK)
			{
				sys_file_close(&file);
			}
			probe->found = true;
		} while (!probe->found && FindNextFileA(find, &entry));
		FindClose(find);
	}
	sys_cancel_request(probe->cancel);
}

// The staged file may be read but not written by anyone else while the download holds it, so what is verified is what
// is put in place.
static void a_staged_file_cannot_be_written_by_another(dd_test* t)
{
	web_server_script stall = {{{"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\nabc", 0},
	                            {"defghi", 10000}},
	                           2};
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "staged", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/app.bin", web_server_scripted_route, &stall);
	web_download download = web_t_download_from(web_server_port(s), "app.bin", folder, web_t_sample_signer());
	sys_cancel cancel;
	memset(&cancel, 0, sizeof cancel);
	download.cancel = &cancel;
	char folder_text[PATH_BYTES];
	(void)snprintf(folder_text, sizeof folder_text, "%.*s", (int32_t)folder.len, (const char*)folder.p);
	staged_probe probe = {folder_text, &cancel, false, DD_OK, DD_IO};
	sys_thread prober;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, sys_thread_start(&prober, probe_staged, &probe, &error)))
	{
		const web_t_downloaded result = web_t_run_download(t, &download);
		sys_thread_join(&prober);
		DD_EXPECT_OK(t, result.status);
		DD_EXPECT(t, probe.found);
		DD_EXPECT(t, probe.write_status != DD_OK);
		DD_EXPECT_OK(t, probe.read_status);
		DD_EXPECT_EQ_U64(t, 0, web_t_entries(t, folder));
	}
	web_server_stop(s);
}

static const dd_test_case platform_cases[] = {
	{"a_staged_file_cannot_be_written_by_another", a_staged_file_cannot_be_written_by_another},
	{"an_unsigned_file_is_refused", an_unsigned_file_is_refused},
	{"a_file_signed_by_someone_else_is_refused", a_file_signed_by_someone_else_is_refused},
	{"a_file_altered_after_signing_is_refused", a_file_altered_after_signing_is_refused},
	{"a_download_with_no_signer_is_refused_before_any_request",
     a_download_with_no_signer_is_refused_before_any_request},
};

const dd_test_suite web_platform_suite = {"web.platform", platform_cases,
                                          sizeof platform_cases / sizeof platform_cases[0]};
