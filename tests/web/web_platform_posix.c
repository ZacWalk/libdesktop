// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the web tests hold a download to on Linux and macOS - the SHA-256 its publisher serves beside it - and
// the cases of these systems alone: a wrong digest, a host that publishes none, and the interfaces the online check
// counts as a way out.

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "web_tests.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// web_online_posix.c's check of the kernel's interface list, which the client asks for web_is_online.
bool web_has_online_interface(const struct ifaddrs* interfaces);

bool web_t_prepare_crash_locks(dd_test* t)
{
#if defined(__linux__)
	static bool prepared = false;
	if (!prepared)
	{
		uint8_t storage[512];
		const dd_string folder = web_t_folder(t, "runtime", dd_slice_u8_make(storage, sizeof storage));
		if (folder.len != 0)
		{
			prepared = DD_EXPECT(t, chmod((const char*)folder.p, 0700) == 0 &&
			                            setenv("XDG_RUNTIME_DIR", (const char*)folder.p, 1) == 0);
		}
	}
	return prepared;
#else
	(void)t;
	return true;
#endif
}

bool web_t_sample(dd_test* t, dd_slice_u8* bytes)
{
	// "abc", whose SHA-256 is the standard's own.
	uint8_t* const p = (uint8_t*)dd_alloc(web_t_alloc(t), 3);
	if (!DD_EXPECT(t, p != NULL))
	{
		return false;
	}
	memcpy(p, "abc", 3);
	*bytes = dd_slice_u8_make(p, 3);
	return true;
}

const char* web_t_sample_name(void)
{
	return "app.bin";
}

const char* web_t_sample_signer(void)
{
	return "";
}

bool web_t_serves_digest(void)
{
	return true;
}

bool web_t_times_each_operation(void)
{
	return false;
}

// ---- The cases -----------------------------------------------------------------------------------------------------

enum
{
	PATH_BYTES = 1024
};

static void a_wrong_digest_is_refused_and_keeps_the_file_it_would_replace(dd_test* t)
{
	static char wrong[80];
	memset(wrong, '0', 64);
	memcpy(wrong + 64, "  app.bin\n", 11);
	web_server_canned file = {200, "abc", {NULL, 0}, NULL};
	web_server_canned digest = {200, wrong, {NULL, 0}, NULL};
	uint8_t storage[PATH_BYTES];
	uint8_t existing_storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "wrong-digest", dd_slice_u8_make(storage, sizeof storage));
	const dd_string existing = web_t_join(folder, "app.bin",
	                                      dd_slice_u8_make(existing_storage, sizeof existing_storage));
	if (folder.len == 0 || existing.len == 0 || !web_t_write(t, existing, web_t_text("old")))
	{
		return;
	}
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/app.bin", web_server_canned_route, &file);
	web_server_route(s, "/app.bin.sha256", web_server_canned_route, &digest);
	const web_download download = web_t_download_from(web_server_port(s), "app.bin", folder, "");
	const web_t_downloaded result = web_t_run_download(t, &download);
	DD_EXPECT_STATUS(t, DD_IO, result.status);
	DD_EXPECT_EQ_U64(t, 0, result.path_len);
	uint8_t kept[16];
	const size_t len = web_t_read(existing, dd_slice_u8_make(kept, sizeof kept));
	DD_EXPECT(t, len == 3 && memcmp(kept, "old", 3) == 0);
	DD_EXPECT_EQ_U64(t, 1, web_t_entries(t, folder));
	web_server_stop(s);
}

static void a_host_with_no_published_digest_is_not_asked_for_the_file(dd_test* t)
{
	web_server_canned file = {200, "abc", {NULL, 0}, NULL};
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "no-digest", dd_slice_u8_make(storage, sizeof storage));
	web_server* s = folder.len != 0 ? web_server_start(t) : NULL;
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/app.bin", web_server_canned_route, &file);
	const web_download download = web_t_download_from(web_server_port(s), "app.bin", folder, "");
	const web_t_downloaded result = web_t_run_download(t, &download);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, result.status);
	if (DD_EXPECT_EQ_U64(t, 1, web_server_request_count(s)))
	{
		DD_EXPECT_STR(t, "/app.bin.sha256", web_server_request_at(s, 0).target);
	}
	web_server_stop(s);
}

// An interface with these flags and address, as getifaddrs lists it.
static struct ifaddrs interface_of(const uint32_t flags, struct sockaddr_in* address)
{
	struct ifaddrs i;
	memset(&i, 0, sizeof i);
	i.ifa_flags = flags;
	i.ifa_addr = (struct sockaddr*)address;
	return i;
}

static struct sockaddr_in ipv4(const uint32_t host_order)
{
	struct sockaddr_in address;
	memset(&address, 0, sizeof address);
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(host_order);
	return address;
}

static void online_needs_a_routable_interface(dd_test* t)
{
	struct sockaddr_in loopback = ipv4(INADDR_LOOPBACK);
	struct sockaddr_in link_local = ipv4(UINT32_C(0xA9FE0101));
	struct sockaddr_in routable = ipv4(UINT32_C(0x0A000005));
	const uint32_t up = (uint32_t)IFF_UP | (uint32_t)IFF_RUNNING;

	const struct ifaddrs only_loopback = interface_of(up | (uint32_t)IFF_LOOPBACK, &loopback);
	DD_EXPECT(t, !web_has_online_interface(&only_loopback));

	const struct ifaddrs fallback = interface_of(up, &link_local);
	DD_EXPECT(t, !web_has_online_interface(&fallback));

	const struct ifaddrs down = interface_of((uint32_t)IFF_RUNNING, &routable);
	DD_EXPECT(t, !web_has_online_interface(&down));

	const struct ifaddrs way_out = interface_of(up, &routable);
	DD_EXPECT(t, web_has_online_interface(&way_out));

	DD_EXPECT(t, !web_has_online_interface(NULL));
}

static const dd_test_case platform_cases[] = {
	{"a_wrong_digest_is_refused_and_keeps_the_file_it_would_replace",
     a_wrong_digest_is_refused_and_keeps_the_file_it_would_replace},
	{"a_host_with_no_published_digest_is_not_asked_for_the_file",
     a_host_with_no_published_digest_is_not_asked_for_the_file},
	{"online_needs_a_routable_interface", online_needs_a_routable_interface},
};

const dd_test_suite web_platform_suite = {"web.platform", platform_cases,
                                          sizeof platform_cases / sizeof platform_cases[0]};
