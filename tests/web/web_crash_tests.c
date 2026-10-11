// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: crash sending against the local server: what a run says of itself, what becomes of each report, the reports
// read from the folder sys's crash reporter writes, and the sending - the zip with the report, its minidump and the
// previous log, the message, the post, the report's removal, the order, the limits, the lock another instance holds -
// and the memory both take, each allocation refused in turn.

#include "web_tests.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// The reports' times are UTC seconds since 1970, as sys's reporter writes them: 2026-01-01 00:00:00, and two minutes
// later.
static const int64_t started_at = 1767225600;
static const int64_t crashed_at = 1767225720;
// The 100 ns intervals from 1601 to 1970, which is how sys keeps a file's times.
static const int64_t unix_epoch_ticks = INT64_C(116444736000000000);

static const char run_text[] = "Release: 1.2.3\nBuild: b7\nReports: yes";

enum
{
	PATH_BYTES = 1024,
	REPORT_BYTES = 2048,
	NAME_BYTES = 96
};

// ---- Reports and their folder --------------------------------------------------------------------------------------

// A report as sys's crash reporter writes one: its title and header lines, the application's text, the work in flight,
// and the log's end.
static dd_view_u8 report_text(char out[REPORT_BYTES], const int64_t started, const int64_t crashed, const char* run)
{
	static const char work[] = "Viewer\tC:/pictures/holiday.jpg";
	const int32_t n = snprintf(out, REPORT_BYTES,
	                           "libdesktop crash report 1\napplication: WebTest\nexecutable: C:/apps/webtest.exe\n"
	                           "build-id: none\nprocess: 4242\nstarted: %" PRId64 "\ntime: %" PRId64
	                           "\nthread: 77\nthread-name: main\nsignal: 11 SIGSEGV\ncode: 1 SEGV_MAPERR\n"
	                           "address: 0x1234\n-- text %zu\n%s\n-- work 77 %zu\n%s\n-- log\nlast line of the run\n"
	                           "-- end\n",
	                           started, crashed, strlen(run), run, sizeof work - 1, work);
	return n < 0 || n >= REPORT_BYTES ? dd_view_u8_make(NULL, 0) : dd_view_u8_make((const uint8_t*)out, (size_t)n);
}

// The name the crash reporter gives a report: <stem>-crash-<date>-<time>-<process>.txt, with the minidump beside it.
static const char* report_name(char out[NAME_BYTES], const char* stem, const char* stamp)
{
	const int32_t n = snprintf(out, NAME_BYTES, "%s-crash-%s-4242.txt", stem, stamp);
	if (n < 0 || n >= NAME_BYTES)
	{
		out[0] = '\0';
	}
	return out;
}

static bool write_bytes(dd_test* t, const dd_string folder, const char* name, const dd_view_u8 bytes)
{
	uint8_t storage[PATH_BYTES];
	const dd_string path = web_t_join(folder, name, dd_slice_u8_make(storage, sizeof storage));
	return DD_EXPECT(t, path.len != 0) && web_t_write(t, path, bytes);
}

static bool write_report(dd_test* t, const dd_string folder, const char* name, const int64_t started,
                         const int64_t crashed)
{
	char text[REPORT_BYTES];
	const dd_view_u8 bytes = report_text(text, started, crashed, run_text);
	return DD_EXPECT(t, bytes.len != 0) && write_bytes(t, folder, name, bytes);
}

static bool exists_in(const dd_string folder, const char* name)
{
	uint8_t storage[PATH_BYTES];
	const dd_string path = web_t_join(folder, name, dd_slice_u8_make(storage, sizeof storage));
	return path.len != 0 && web_t_exists(path);
}

static void set_modified(dd_test* t, const dd_string path, const int64_t unix_seconds)
{
	const int64_t ticks = unix_seconds * 10000000 + unix_epoch_ticks;
	dd_error error;
	// POSIX cannot set a creation time, so only the access and modification times are given.
	DD_EXPECT_OK(t, sys_path_set_times(path, SYS_TIME_UNSET, ticks, ticks, &error));
}

// The reports of a folder, read as the start reads them; given back with web_crash_reports_free.
static bool read_reports(dd_test* t, const dd_string folder, const char* stem, web_crash_reports* reports)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, web_t_alloc(t), 0);
	dd_error error;
	memset(&error, 0, sizeof error);
	const bool read = DD_EXPECT_OK(t, web_crash_read_pending(folder, dd_string_cstr(stem), &scratch, web_t_alloc(t),
	                                                         reports, &error));
	if (!read)
	{
		dd_test_note(t, error.text);
	}
	dd_arena_free(&scratch);
	return read;
}

static web_crash_policy policy_to_send(void)
{
	web_crash_policy policy;
	policy.run_may_report = true;
	policy.user_allows = true;
	policy.online = true;
	return policy;
}

// A destination for the local server. The strings it names are literals or outlive the destination.
static web_crash_destination destination_at(dd_test* t, const uint16_t port, const dd_string previous_log)
{
	web_crash_destination to;
	memset(&to, 0, sizeof to);
	to.host = dd_string_cstr("127.0.0.1");
	to.product = dd_string_cstr("Test");
	to.app_stem = dd_string_cstr("webtest");
	to.previous_log = previous_log;
	to.os = dd_string_cstr("Windows 11");
	to.port = port;
	to.plain_http = true;
	to.alloc = web_t_alloc(t);
	return to;
}

// Reads the reports of stem in folder and sends them to to as policy says: the status, and how many were sent in *sent.
static dd_status read_and_send(dd_test* t, const dd_string folder, const char* stem, const web_crash_policy* policy,
                               const web_crash_destination* to, size_t* sent)
{
	web_crash_reports reports;
	*sent = SIZE_MAX;
	if (!web_t_prepare_crash_locks(t) || !read_reports(t, folder, stem, &reports))
	{
		return DD_IO;
	}
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = web_crash_send(&reports, policy, to, sent, &error);
	if (status != DD_OK)
	{
		dd_test_note(t, error.text);
	}
	web_crash_reports_free(&reports);
	return status;
}

static size_t post_count(web_server* s)
{
	size_t posts = 0;
	const size_t count = web_server_request_count(s);
	for (size_t i = 0; i < count; ++i)
	{
		const web_server_request request = web_server_request_at(s, i);
		posts += web_t_is(request.method, "POST") ? 1u : 0u;
	}
	return posts;
}

// ---- What a run says, and what becomes of its report ---------------------------------------------------------------

static void the_run_text_is_written_and_read_back(dd_test* t)
{
	uint8_t out[128];
	size_t len = 0;
	const dd_string release = dd_string_cstr("1.2.3");
	if (DD_EXPECT_OK(t,
	                 web_crash_run_text(release, dd_string_cstr("b7"), true, dd_slice_u8_make(out, sizeof out), &len)))
	{
		const dd_string text = dd_string_make(out, len);
		DD_EXPECT_STR(t, "Release: 1.2.3\nBuild: b7\nReports: yes", text);
		const web_crash_run run = web_crash_read_run(text);
		DD_EXPECT_STR(t, "1.2.3", run.release);
		DD_EXPECT_STR(t, "b7", run.build);
		DD_EXPECT(t, run.reports);

		// One byte short: nothing written, and the length it needs.
		size_t needed = 0;
		memset(out, 0xAA, sizeof out);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 web_crash_run_text(release, dd_string_cstr("b7"), true, dd_slice_u8_make(out, len - 1),
		                                    &needed));
		DD_EXPECT_EQ_U64(t, len, needed);
		DD_EXPECT_EQ_U64(t, 0xAA, out[0]);
	}

	if (DD_EXPECT_OK(t, web_crash_run_text(release, dd_string_make(NULL, 0), false, dd_slice_u8_make(out, sizeof out),
	                                       &len)))
	{
		const dd_string text = dd_string_make(out, len);
		DD_EXPECT_STR(t, "Release: 1.2.3\nReports: no", text);
		const web_crash_run quiet = web_crash_read_run(text);
		DD_EXPECT(t, quiet.build.len == 0 && !quiet.reports);
	}

	const web_crash_run none = web_crash_read_run(dd_string_make(NULL, 0));
	DD_EXPECT(t, none.reports && none.release.len == 0);

	// CRLF lines, sticky "Reports: no", and stopping at the end of the leading header block.
	const web_crash_run crlf = web_crash_read_run(dd_string_cstr("Release: 2.0\r\nBuild: b9\r\nReports: no\r\n"));
	DD_EXPECT_STR(t, "2.0", crlf.release);
	DD_EXPECT_STR(t, "b9", crlf.build);
	DD_EXPECT(t, !crlf.reports);

	const web_crash_run sticky = web_crash_read_run(dd_string_cstr("Release: 2.0\nReports: no\nReports: yes\n"));
	DD_EXPECT(t, !sticky.reports);

	const web_crash_run bounded = web_crash_read_run(
		dd_string_cstr("Release: 2.0\nReports: no\n\nRelease: 9.9\nReports: yes\n"));
	DD_EXPECT_STR(t, "2.0", bounded.release);
	DD_EXPECT(t, !bounded.reports);

	const web_crash_run section = web_crash_read_run(dd_string_cstr("Release: 2.0\n-- body\nReports: no\n"));
	DD_EXPECT_STR(t, "2.0", section.release);
	DD_EXPECT(t, section.reports);
}

static void each_report_has_its_fate(dd_test* t)
{
	static const struct
	{
		bool run_reports;
		bool may_report;
		bool user_allows;
		bool online;
		web_crash_fate fate;
	} cases[] = {
		{false, true, true, true, WEB_CRASH_REMOVE}, // a run that reported none
		{true, false, true, true, WEB_CRASH_KEEP},   // a run that may not report keeps it
		{true, true, false, true, WEB_CRASH_REMOVE}, // a user who turned reports off removes it
		{true, true, true, false, WEB_CRASH_KEEP},   // offline keeps it
		{true, true, true, true, WEB_CRASH_SEND},    // a report the user allows is sent
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		web_crash_run run;
		memset(&run, 0, sizeof run);
		run.reports = cases[i].run_reports;
		web_crash_policy policy;
		policy.run_may_report = cases[i].may_report;
		policy.user_allows = cases[i].user_allows;
		policy.online = cases[i].online;
		DD_EXPECT_EQ_U64(t, (uint64_t)cases[i].fate, (uint64_t)web_crash_decide(&run, &policy));
	}
}

// ---- Reading the reports -------------------------------------------------------------------------------------------

static void pending_reports_are_read_and_unreadable_ones_removed(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "pending", dd_slice_u8_make(storage, sizeof storage));
	static const char unfinished[] = "webtest-crash-20260101-000100-4242.txt.part";
	char name[NAME_BYTES];
	char other[NAME_BYTES];
	report_name(name, "webtest", "20260101-000000");
	report_name(other, "other", "20260101-000000");
	if (folder.len == 0 || !write_report(t, folder, name, started_at, crashed_at) ||
	    !write_bytes(t, folder, "webtest-crash-bad.txt", web_t_text("not a report at all")) ||
	    !write_bytes(t, folder, unfinished, web_t_text("unfinished")) ||
	    !write_report(t, folder, other, started_at, crashed_at))
	{
		return;
	}

	web_crash_reports reports;
	if (read_reports(t, folder, "webtest", &reports))
	{
		if (DD_EXPECT_EQ_U64(t, 1, reports.len))
		{
			const sys_crash_report* report = reports.p[0];
			DD_EXPECT(t, web_t_ends_with(dd_block_string(&report->block, report->path), dd_string_cstr(name)));
			DD_EXPECT_STR(t, run_text, dd_block_string(&report->block, report->text));
			DD_EXPECT_EQ_I64(t, crashed_at, report->time);
		}
		web_crash_reports_free(&reports);
		DD_EXPECT_EQ_U64(t, 0, reports.len);
	}
	DD_EXPECT(t, !exists_in(folder, "webtest-crash-bad.txt"));
	DD_EXPECT(t, exists_in(folder, name));
	DD_EXPECT(t, exists_in(folder, unfinished));
	DD_EXPECT(t, exists_in(folder, other));
	web_crash_reports_free(NULL);
}

typedef struct a_folder
{
	dd_string folder;
} a_folder;

static dd_status read_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	const a_folder* const f = (const a_folder*)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 512);
	web_crash_reports reports;
	dd_error error;
	const dd_status status = web_crash_read_pending(f->folder, dd_string_cstr("webtest"), &scratch, alloc, &reports,
	                                                &error);
	web_crash_reports_free(&reports);
	dd_arena_free(&scratch);
	return status;
}

static void reading_the_reports_survives_the_refusal_of_each_allocation(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "read-refused", dd_slice_u8_make(storage, sizeof storage));
	char first[NAME_BYTES];
	char second[NAME_BYTES];
	report_name(first, "webtest", "20260101-000200");
	report_name(second, "webtest", "20260101-000500");
	if (folder.len == 0 || !write_report(t, folder, first, started_at, crashed_at) ||
	    !write_report(t, folder, second, started_at, crashed_at + 180))
	{
		return;
	}
	a_folder f;
	f.folder = folder;
	dd_test_refuse_each(t, read_through, &f);
	// A report read while memory was refused is kept: only one that cannot be read is no report.
	DD_EXPECT(t, exists_in(folder, first) && exists_in(folder, second));
}

// ---- Sending -------------------------------------------------------------------------------------------------------

static void a_crash_is_posted_with_its_report_log_and_minidump(dd_test* t)
{
	static uint8_t dump[100];
	memset(dump, 'D', sizeof dump);
	uint8_t storage[PATH_BYTES];
	uint8_t log_storage[PATH_BYTES];
	uint8_t previous_storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "sent", dd_slice_u8_make(storage, sizeof storage));
	const dd_string log_folder = web_t_folder(t, "log", dd_slice_u8_make(log_storage, sizeof log_storage));
	const dd_string previous = web_t_join(log_folder, "webtest.previous.log",
	                                      dd_slice_u8_make(previous_storage, sizeof previous_storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	if (folder.len == 0 || previous.len == 0 || !write_report(t, folder, name, started_at, crashed_at) ||
	    !write_bytes(t, folder, "webtest-crash-20260101-000200-4242.dmp", dd_view_u8_make(dump, sizeof dump)) ||
	    !web_t_write(t, previous, web_t_text("previous run's log line\n")))
	{
		return;
	}
	set_modified(t, previous, crashed_at);

	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	const web_crash_policy policy = policy_to_send();
	const web_crash_destination to = destination_at(t, web_server_port(s), previous);
	size_t sent = 0;
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 1, sent);
	DD_EXPECT(t, !exists_in(folder, name));
	DD_EXPECT(t, !exists_in(folder, "webtest-crash-20260101-000200-4242.dmp"));
	DD_EXPECT(t, web_t_exists(previous));

	if (DD_EXPECT_EQ_U64(t, 1, post_count(s)))
	{
		const web_server_request request = web_server_request_at(s, 0);
		const dd_view_u8 body = request.body;
		DD_EXPECT_STR(t, "/crash", request.target);
		DD_EXPECT(t, web_t_contains(body, "name=\"subject\"") && web_t_contains(body, "\r\n\r\nTest CRASH report\r\n"));
		DD_EXPECT(t, web_t_contains(body, "\r\n\r\nWindows 11\r\n"));
		DD_EXPECT(t, web_t_contains(body, "name=\"release\"") && web_t_contains(body, "\r\n\r\n1.2.3\r\n"));
		DD_EXPECT(t, web_t_contains(body, "\r\n\r\nb7\r\n"));
		DD_EXPECT(t, web_t_contains(body, "name=\"ff\"; filename=\"crash.zip\""));
		DD_EXPECT(t,
		          web_t_contains(body, "Crash: SIGSEGV (SEGV_MAPERR) at 0x1234\nThread: main\nRunning: 120 seconds\n"));
		DD_EXPECT(t, web_t_contains(body, "Open file .jpg in Viewer (faulting thread)"));
		DD_EXPECT(t, !web_t_contains(body, "last line of the run"));
		DD_EXPECT(t, web_t_contains(body, "Test-1.2.3-b7-20260101-000200.crash.txt"));
		DD_EXPECT(t, web_t_contains(body, "Test-1.2.3-b7-20260101-000200.dmp"));
		DD_EXPECT(t, web_t_contains(body, "webtest.log") && web_t_contains(body, "previous run's log line"));
	}
	web_server_stop(s);
}

static void the_configured_release_field_is_used(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "release-field", dd_slice_u8_make(storage, sizeof storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	if (folder.len == 0 || !write_report(t, folder, name, started_at, crashed_at))
	{
		return;
	}

	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	const web_crash_policy policy = policy_to_send();
	web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	to.release_field = dd_string_cstr("product_version");
	size_t sent = 0;
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 1, sent);
	if (DD_EXPECT_EQ_U64(t, 1, post_count(s)))
	{
		const dd_view_u8 body = web_server_post_at(s, 0);
		DD_EXPECT(t, web_t_contains(body, "name=\"product_version\"\r\n"
		                                  "Content-Type: text/plain; charset=\"utf-8\"\r\n\r\n1.2.3\r\n"));
		DD_EXPECT(t, !web_t_contains(body, "name=\"release\""));
	}
	web_server_stop(s);
}

static void a_minidump_is_left_out_past_the_upload_limit(dd_test* t)
{
	static uint8_t dump[100000];
	memset(dump, 'Z', sizeof dump);
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "big", dd_slice_u8_make(storage, sizeof storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	if (folder.len == 0 || !write_report(t, folder, name, started_at, crashed_at) ||
	    !write_bytes(t, folder, "webtest-crash-20260101-000200-4242.dmp", dd_view_u8_make(dump, sizeof dump)))
	{
		return;
	}

	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	const web_crash_policy policy = policy_to_send();
	web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	to.max_upload_bytes = 4096;
	size_t sent = 0;
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 1, sent);
	if (DD_EXPECT_EQ_U64(t, 1, post_count(s)))
	{
		const dd_view_u8 body = web_server_post_at(s, 0);
		DD_EXPECT(t, !web_t_contains(body, "Test-1.2.3-b7-20260101-000200.dmp"));
		DD_EXPECT(t, web_t_contains(body, "Test-1.2.3-b7-20260101-000200.crash.txt"));
	}
	web_server_stop(s);
}

static void a_refusal_removes_and_an_unavailable_host_keeps_the_rest(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "refusal", dd_slice_u8_make(storage, sizeof storage));
	char newest[NAME_BYTES];
	char oldest[NAME_BYTES];
	report_name(newest, "webtest", "20260101-000500");
	report_name(oldest, "webtest", "20260101-000200");
	if (folder.len == 0 || !write_report(t, folder, oldest, started_at, crashed_at) ||
	    !write_report(t, folder, newest, started_at, crashed_at + 180))
	{
		return;
	}

	web_server_canned answer = {503, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	const web_crash_policy policy = policy_to_send();
	const web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	size_t sent = 0;

	// A host that is down is asked about the newest report alone: the rest wait for the next start.
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 0, sent);
	DD_EXPECT_EQ_U64(t, 1, web_server_request_count(s));
	DD_EXPECT(t, exists_in(folder, newest) && exists_in(folder, oldest));

	// One that asks for fewer (429) is the same: kept for later.
	sys_atomic_store_u32(&answer.status, 429);
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 0, sent);
	DD_EXPECT_EQ_U64(t, 2, web_server_request_count(s));
	DD_EXPECT(t, exists_in(folder, newest) && exists_in(folder, oldest));

	// A host that refuses each report removes it, and goes on to the next.
	sys_atomic_store_u32(&answer.status, 400);
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 0, sent);
	DD_EXPECT_EQ_U64(t, 4, web_server_request_count(s));
	DD_EXPECT(t, !exists_in(folder, newest) && !exists_in(folder, oldest));
	web_server_stop(s);
}

static void reports_are_sent_newest_first(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "order", dd_slice_u8_make(storage, sizeof storage));
	char older[NAME_BYTES];
	char newer[NAME_BYTES];
	report_name(older, "webtest", "20260101-000200");
	report_name(newer, "webtest", "20260101-000500");
	if (folder.len == 0 || !write_report(t, folder, older, started_at, crashed_at) ||
	    !write_report(t, folder, newer, started_at, crashed_at + 180))
	{
		return;
	}

	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	const web_crash_policy policy = policy_to_send();
	const web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	size_t sent = 0;
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 2, sent);
	if (DD_EXPECT_EQ_U64(t, 2, post_count(s)))
	{
		DD_EXPECT(t, web_t_contains(web_server_post_at(s, 0), "20260101-000500.crash.txt"));
		DD_EXPECT(t, web_t_contains(web_server_post_at(s, 1), "20260101-000200.crash.txt"));
	}
	web_server_stop(s);
}

static void a_user_who_turned_reports_off_sends_none(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "consent", dd_slice_u8_make(storage, sizeof storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	if (folder.len == 0 || !write_report(t, folder, name, started_at, crashed_at))
	{
		return;
	}

	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	web_crash_policy policy = policy_to_send();
	policy.user_allows = false;
	const web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	size_t sent = 1;
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 0, sent);
	DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));
	DD_EXPECT(t, !exists_in(folder, name));
	web_server_stop(s);
}

static void the_log_is_sent_only_as_the_previous_log_near_the_crash(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	uint8_t log_storage[PATH_BYTES];
	uint8_t previous_storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "window", dd_slice_u8_make(storage, sizeof storage));
	const dd_string log_folder = web_t_folder(t, "window-log", dd_slice_u8_make(log_storage, sizeof log_storage));
	const dd_string previous = web_t_join(log_folder, "webtest.previous.log",
	                                      dd_slice_u8_make(previous_storage, sizeof previous_storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	if (folder.len == 0 || previous.len == 0 || !write_report(t, folder, name, started_at, crashed_at) ||
	    !web_t_write(t, previous, web_t_text("an earlier log\n")))
	{
		return;
	}
	set_modified(t, previous, crashed_at + 7200);

	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	const web_crash_policy policy = policy_to_send();
	const web_crash_destination to = destination_at(t, web_server_port(s), previous);
	size_t sent = 0;
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 1, sent);
	if (DD_EXPECT_EQ_U64(t, 1, post_count(s)))
	{
		DD_EXPECT(t, !web_t_contains(web_server_post_at(s, 0), "an earlier log"));
	}
	web_server_stop(s);
}

static bool compress_to_one_byte(void* ctx, const dd_view_u8 data, dd_arena* arena, dd_view_u8* out)
{
	++*(uint32_t*)ctx;
	uint8_t* const packed = (uint8_t*)dd_arena_alloc(arena, 1, 1);
	if (packed == NULL || data.len < 2)
	{
		return false;
	}
	packed[0] = 0x03;
	*out = dd_view_u8_make(packed, 1);
	return true;
}

static void deflate_is_used_where_it_makes_the_zip_smaller(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "deflate", dd_slice_u8_make(storage, sizeof storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	if (folder.len == 0 || !write_report(t, folder, name, started_at, crashed_at))
	{
		return;
	}

	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	uint32_t calls = 0;
	const web_crash_policy policy = policy_to_send();
	web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	to.deflate.ctx = &calls;
	to.deflate.compress = compress_to_one_byte;
	size_t sent = 0;
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 1, sent);
	DD_EXPECT(t, calls > 0);
	web_server_stop(s);
}

// Another thread holds the lock of a stem, as another instance of the application would, until it is told to let go.
typedef struct held_lock
{
	const char* name;
	sys_event acquired;
	sys_event release;
	sys_thread thread;
	bool held;
} held_lock;

static void hold_lock(void* ctx)
{
	held_lock* const h = (held_lock*)ctx;
	sys_instance_lock lock;
	memset(&lock, 0, sizeof lock);
	bool already = false;
	dd_error error;
	const dd_status status = sys_instance_lock_acquire(dd_string_cstr(h->name), &lock, &already, &error);
	h->held = status == DD_OK && !already;
	sys_event_set(&h->acquired);
	(void)sys_event_wait(&h->release, SYS_WAIT_INFINITE);
	if (status == DD_OK)
	{
		sys_instance_unlock(&lock);
	}
}

static void an_instance_holding_the_lock_leaves_the_reports(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "locked", dd_slice_u8_make(storage, sizeof storage));
	char name[NAME_BYTES];
	report_name(name, "webtestlock", "20260101-000200");
	if (folder.len == 0 || !web_t_prepare_crash_locks(t) || !write_report(t, folder, name, started_at, crashed_at))
	{
		return;
	}

	held_lock other;
	memset(&other, 0, sizeof other);
	other.name = "webtestlock.crash-reports";
	dd_error error;
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, sys_event_init(&other.acquired, true, false, &error)) &&
	    DD_EXPECT_OK(t, sys_event_init(&other.release, true, false, &error)) &&
	    DD_EXPECT_OK(t, sys_thread_start(&other.thread, hold_lock, &other, &error)))
	{
		DD_EXPECT_OK(t, sys_event_wait(&other.acquired, 10000));
		if (DD_EXPECT(t, other.held))
		{
			web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
			web_server* s = web_server_start(t);
			if (s != NULL)
			{
				web_server_route(s, "/crash", web_server_canned_route, &answer);
				web_crash_reports reports;
				if (read_reports(t, folder, "webtestlock", &reports))
				{
					// The report is there to send, so what keeps it is the lock alone.
					DD_EXPECT_EQ_U64(t, 1, reports.len);
					const web_crash_policy policy = policy_to_send();
					web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
					to.app_stem = dd_string_cstr("webtestlock");
					size_t sent = 1;
					DD_EXPECT_OK(t, web_crash_send(&reports, &policy, &to, &sent, &error));
					DD_EXPECT_EQ_U64(t, 0, sent);
					web_crash_reports_free(&reports);
				}
				DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));
				DD_EXPECT(t, exists_in(folder, name));
				web_server_stop(s);
			}
		}
		sys_event_set(&other.release);
		sys_thread_join(&other.thread);
	}
	sys_event_destroy(&other.acquired);
	sys_event_destroy(&other.release);
}

static void a_stem_that_names_no_lock_sends_nothing(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "badstem", dd_slice_u8_make(storage, sizeof storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	if (folder.len == 0 || !write_report(t, folder, name, started_at, crashed_at))
	{
		return;
	}

	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &answer);
	const web_crash_policy policy = policy_to_send();
	web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	to.app_stem = dd_string_cstr("web/test");
	size_t sent = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 0, sent);
	DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));
	DD_EXPECT(t, exists_in(folder, name));

	to.app_stem = dd_string_cstr("webtest");
	to.alloc = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));

	// More than WEB_CRASH_MAX_REPORTS is refused without dereferencing past the array.
	to.alloc = web_t_alloc(t);
	web_crash_reports too_many;
	memset(&too_many, 0, sizeof too_many);
	too_many.len = WEB_CRASH_MAX_REPORTS + 1;
	dd_error error;
	memset(&error, 0, sizeof error);
	sent = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, web_crash_send(&too_many, &policy, &to, &sent, &error));
	DD_EXPECT_EQ_U64(t, 0, sent);
	DD_EXPECT_EQ_U64(t, 0, web_server_request_count(s));

	report_name(name, "web test 3.0", "20260101-000200");
	if (write_report(t, folder, name, started_at, crashed_at))
	{
		to.app_stem = dd_string_cstr("web test 3.0");
		DD_EXPECT_OK(t, read_and_send(t, folder, "web test 3.0", &policy, &to, &sent));
		DD_EXPECT_EQ_U64(t, 1, sent);
		DD_EXPECT_EQ_U64(t, 1, post_count(s));
		DD_EXPECT(t, !exists_in(folder, name));
	}
	web_server_stop(s);
}

typedef struct a_sending
{
	const web_crash_reports* reports;
	uint32_t posts;
} a_sending;

// A host that is down, standing in for the network: each report is kept, so every send goes the same way.
static int32_t post_to_a_host_that_is_down(void* ctx, const web_request* request)
{
	(void)request;
	++((a_sending*)ctx)->posts;
	return 503;
}

static dd_status send_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	a_sending* const sending = (a_sending*)ctx;
	web_crash_destination to = destination_at(t, 0, dd_string_make(NULL, 0));
	to.alloc = alloc;
	to.transport.ctx = sending;
	to.transport.post = post_to_a_host_that_is_down;
	const web_crash_policy policy = policy_to_send();
	size_t sent = 0;
	dd_error error;
	return web_crash_send(sending->reports, &policy, &to, &sent, &error);
}

static void sending_survives_the_refusal_of_each_allocation(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "send-refused", dd_slice_u8_make(storage, sizeof storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	web_crash_reports reports;
	if (folder.len == 0 || !web_t_prepare_crash_locks(t) || !write_report(t, folder, name, started_at, crashed_at) ||
	    !read_reports(t, folder, "webtest", &reports))
	{
		return;
	}
	a_sending sending;
	sending.reports = &reports;
	sending.posts = 0;
	dd_test_refuse_each(t, send_through, &sending);
	DD_EXPECT(t, sending.posts > 0);
	DD_EXPECT(t, exists_in(folder, name));
	web_crash_reports_free(&reports);
}

// A redirect says nothing of the report: it is not followed, and the report is kept for a later start.
static void a_redirect_is_not_followed_and_keeps_the_report(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "send-redirect", dd_slice_u8_make(storage, sizeof storage));
	char name[NAME_BYTES];
	report_name(name, "webtest", "20260101-000200");
	if (folder.len == 0 || !write_report(t, folder, name, started_at, crashed_at))
	{
		return;
	}
	web_server_canned moved = {302, "moved", {NULL, 0}, "Location: /elsewhere\r\n"};
	web_server_canned answer = {200, "answer", {NULL, 0}, NULL};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_canned_route, &moved);
	web_server_route(s, "/elsewhere", web_server_canned_route, &answer);
	const web_crash_policy policy = policy_to_send();
	const web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	size_t sent = 1;
	DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
	DD_EXPECT_EQ_U64(t, 0, sent);
	DD_EXPECT_EQ_U64(t, 1, web_server_request_count(s));
	DD_EXPECT(t, exists_in(folder, name));
	web_server_stop(s);
}

static void cancel_later(void* ctx)
{
	sys_sleep_ms(300);
	sys_cancel_request((sys_cancel*)ctx);
}

// An application that closes while a host is slow to answer does not wait for it: the post ends, and its report and the
// one still to go are kept.
static void a_cancelled_sending_ends_at_once_and_keeps_the_reports(dd_test* t)
{
	uint8_t storage[PATH_BYTES];
	const dd_string folder = web_t_folder(t, "send-cancelled", dd_slice_u8_make(storage, sizeof storage));
	char newer[NAME_BYTES];
	char older[NAME_BYTES];
	report_name(newer, "webtest", "20260101-000500");
	report_name(older, "webtest", "20260101-000200");
	if (folder.len == 0 || !write_report(t, folder, newer, started_at, crashed_at + 180) ||
	    !write_report(t, folder, older, started_at, crashed_at))
	{
		return;
	}
	web_server_script stall = {{{"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok", 10000}}, 1};
	web_server* s = web_server_start(t);
	if (s == NULL)
	{
		return;
	}
	web_server_route(s, "/crash", web_server_scripted_route, &stall);
	const web_crash_policy policy = policy_to_send();
	web_crash_destination to = destination_at(t, web_server_port(s), dd_string_make(NULL, 0));
	sys_cancel cancel;
	memset(&cancel, 0, sizeof cancel);
	to.cancel = &cancel;

	sys_thread canceller;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, sys_thread_start(&canceller, cancel_later, &cancel, &error)))
	{
		size_t sent = 1;
		const uint64_t started = sys_monotonic_ns();
		DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
		const uint64_t waited = web_t_ms_since(started);
		sys_thread_join(&canceller);
		DD_EXPECT(t, waited < 5000);
		DD_EXPECT_EQ_U64(t, 0, sent);
		DD_EXPECT_EQ_U64(t, 1, post_count(s));

		// Already cancelled: nothing is posted at all.
		DD_EXPECT_OK(t, read_and_send(t, folder, "webtest", &policy, &to, &sent));
		DD_EXPECT_EQ_U64(t, 0, sent);
		DD_EXPECT_EQ_U64(t, 1, post_count(s));
		DD_EXPECT(t, exists_in(folder, newer));
		DD_EXPECT(t, exists_in(folder, older));
	}
	web_server_stop(s);
}

static const dd_test_case crash_cases[] = {
	{"the_run_text_is_written_and_read_back", the_run_text_is_written_and_read_back},
	{"each_report_has_its_fate", each_report_has_its_fate},
	{"pending_reports_are_read_and_unreadable_ones_removed", pending_reports_are_read_and_unreadable_ones_removed},
	{"reading_the_reports_survives_the_refusal_of_each_allocation",
     reading_the_reports_survives_the_refusal_of_each_allocation},
	{"a_crash_is_posted_with_its_report_log_and_minidump", a_crash_is_posted_with_its_report_log_and_minidump},
	{"the_configured_release_field_is_used", the_configured_release_field_is_used},
	{"a_minidump_is_left_out_past_the_upload_limit", a_minidump_is_left_out_past_the_upload_limit},
	{"a_refusal_removes_and_an_unavailable_host_keeps_the_rest",
     a_refusal_removes_and_an_unavailable_host_keeps_the_rest},
	{"reports_are_sent_newest_first", reports_are_sent_newest_first},
	{"a_user_who_turned_reports_off_sends_none", a_user_who_turned_reports_off_sends_none},
	{"the_log_is_sent_only_as_the_previous_log_near_the_crash",
     the_log_is_sent_only_as_the_previous_log_near_the_crash},
	{"deflate_is_used_where_it_makes_the_zip_smaller", deflate_is_used_where_it_makes_the_zip_smaller},
	{"an_instance_holding_the_lock_leaves_the_reports", an_instance_holding_the_lock_leaves_the_reports},
	{"a_stem_that_names_no_lock_sends_nothing", a_stem_that_names_no_lock_sends_nothing},
	{"sending_survives_the_refusal_of_each_allocation", sending_survives_the_refusal_of_each_allocation},
	{"a_redirect_is_not_followed_and_keeps_the_report", a_redirect_is_not_followed_and_keeps_the_report},
	{"a_cancelled_sending_ends_at_once_and_keeps_the_reports", a_cancelled_sending_ends_at_once_and_keeps_the_reports},
};

const dd_test_suite web_crash_suite = {"web.crash", crash_cases, sizeof crash_cases / sizeof crash_cases[0]};
