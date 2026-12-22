// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: crash reports - a report read as an earlier implementation's reporter wrote it, the text a person may send
// on, a folder's reports listed, removed and tidied, the header each report begins with, the broken invariant a trap
// names, and the text and work a report carries; and the report's packed block, into the caller's buffer and with each
// allocation refused. The reporter's handlers are not installed here; the writer and the work table are driven
// directly, as the handlers drive them.

#include "app_tests.h"

#include "crash_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <time.h>

// The report a crash leaves, as an earlier implementation's reporter wrote it: the title, the header lines, and the
// sections.
static const char crash_golden[] = "libdesktop crash report 1\n"
								   "application: Sample App\n"
								   "executable: C:\\Apps\\sample.exe\n"
								   "build-id: 1.2.3\n"
								   "started: 1767225600\n"
								   "time: 1767225700\n"
								   "process: 4242\n"
								   "thread: 7\n"
								   "thread-name: UI\n"
								   "code: 0xc0000005 ACCESS_VIOLATION\n"
								   "address: 0x7ff612340000\n"
								   "-- text 11\nHello world\n"
								   "-- work 3 4\nopen\n"
								   "-- log\nline one\n"
								   "-- end\n";

// Reads the report at path with the test's memory: the block, to free with dd_block_free, or null with the status in
// *status.
static const dd_block* crash_read(dd_test* t, dd_string path, dd_status* status)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* block = NULL;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	*status = sys_crash_read(path, &scratch, &pack, &block, NULL);
	dd_arena_free(&scratch);
	return *status == DD_OK ? block : NULL;
}

static bool crash_text_is(const dd_block* block, dd_ref ref, const char* text)
{
	return dd_string_eq(dd_block_string(block, ref), dd_string_cstr(text));
}

// The text a report would carry for a person, from the reporter's writer, after the text and the work are set.
typedef struct crash_out
{
	uint8_t text[24 * 1024]; // more than the log's tail a report holds, which other cases' lines may have filled
	size_t len;
} crash_out;

static void crash_sink(void* ctx, const dd_view_u8 bytes)
{
	crash_out* out = (crash_out*)ctx;
	const size_t n = bytes.len < sizeof out->text - out->len ? bytes.len : sizeof out->text - out->len;
	if (n != 0)
	{
		memcpy(out->text + out->len, bytes.p, n);
	}
	out->len += n;
}

static void crash_written(crash_out* out)
{
	sys_crash_writer writer;
	memset(&writer, 0, sizeof writer);
	out->len = 0;
	sys_crash_writer_init(&writer, crash_sink, out);
	sys_crash_write_shared(&writer);
	sys_crash_writer_finish(&writer);
}

static bool crash_starts_with(const crash_out* out, const uint8_t* text, size_t len)
{
	return out->len >= len && memcmp(out->text, text, len) == 0;
}

static bool crash_bytes_hold(const uint8_t* bytes, size_t len, const char* text)
{
	const size_t n = strlen(text);
	for (size_t i = 0; i + n <= len; ++i)
	{
		if (memcmp(bytes + i, text, n) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool crash_holds(const crash_out* out, const char* text)
{
	return crash_bytes_hold(out->text, out->len, text);
}

static bool crash_write_pair(dd_test* t, dd_string folder, const char* stem)
{
	char name[96];
	st_path p;
	(void)snprintf(name, sizeof name, "%s.txt", stem);
	if (!sys_test_temp_write(t, st_join(t, &p, folder, name), st_bytes("libdesktop crash report 1\n-- end\n")))
	{
		return false;
	}
	(void)snprintf(name, sizeof name, "%s.dmp", stem);
	return sys_test_temp_write(t, st_join(t, &p, folder, name), st_bytes("MDMP"));
}

static void crash_reads_fields(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "app-crash-20260101-000000-4242.txt");
	const dd_block* block;
	const sys_crash_report* r;
	const sys_crash_work_rec* work;
	size_t count = 0;
	dd_status status;
	if (!sys_test_temp_write(t, path, st_bytes(crash_golden)))
	{
		return;
	}
	block = crash_read(t, path, &status);
	if (!DD_EXPECT_OK(t, status))
	{
		return;
	}
	r = sys_crash_report_of(block);
	if (DD_EXPECT(t, r != NULL))
	{
		DD_EXPECT(t, dd_string_eq(path, dd_block_string(block, r->path)));
		DD_EXPECT(t, crash_text_is(block, r->application, "Sample App"));
		DD_EXPECT(t, crash_text_is(block, r->executable, "C:\\Apps\\sample.exe"));
		DD_EXPECT(t, crash_text_is(block, r->build_id, "1.2.3"));
		DD_EXPECT(t, crash_text_is(block, r->thread_name, "UI"));
		DD_EXPECT(t, crash_text_is(block, r->code_name, "ACCESS_VIOLATION"));
		DD_EXPECT(t, crash_text_is(block, r->text, "Hello world"));
		// A report with no signal names none, and one with no minidump beside it has none.
		DD_EXPECT_EQ_U64(t, 0, dd_block_string(block, r->signal_name).len);
		DD_EXPECT_EQ_U64(t, 0, dd_block_string(block, r->dump).len);
		DD_EXPECT_EQ_I64(t, 1767225600, r->started);
		DD_EXPECT_EQ_I64(t, 1767225700, r->time);
		DD_EXPECT_EQ_U64(t, 4242, r->process);
		DD_EXPECT_EQ_U64(t, 7, r->thread);
		DD_EXPECT_EQ_I64(t, (int32_t)0xc0000005u, r->code);
		DD_EXPECT_EQ_U64(t, UINT64_C(0x7ff612340000), r->address);
		DD_EXPECT_EQ_U64(t, 1, r->complete);
		work = sys_crash_report_work(block, &count);
		DD_EXPECT_EQ_U64(t, 1, count);
		DD_EXPECT(t, work != NULL && work[0].thread == 3 && crash_text_is(block, work[0].text, "open"));
	}
	dd_block_free(block, t->alloc);
}

static void crash_reads_cut_report(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "app-crash-20260101-000001-7.txt");
	const dd_block* block;
	const sys_crash_report* r;
	size_t count = 9;
	dd_status status;
	if (!sys_test_temp_write(t, path,
	                         st_bytes("libdesktop crash report 1\nsignal: 11 SIGSEGV\nthread: 7\n-- text 9\n"
	                                  "Version 1\n-- work 7 12\nopen")))
	{
		return;
	}
	block = crash_read(t, path, &status);
	if (!DD_EXPECT_OK(t, status))
	{
		return;
	}
	r = sys_crash_report_of(block);
	if (DD_EXPECT(t, r != NULL))
	{
		// What was written is kept as far as it goes; the work that was cut is left out.
		DD_EXPECT_EQ_U64(t, 0, r->complete);
		DD_EXPECT_EQ_I64(t, 11, r->signal);
		DD_EXPECT(t, crash_text_is(block, r->signal_name, "SIGSEGV"));
		DD_EXPECT_EQ_U64(t, 7, r->thread);
		DD_EXPECT(t, crash_text_is(block, r->text, "Version 1"));
		(void)sys_crash_report_work(block, &count);
		DD_EXPECT_EQ_U64(t, 0, count);
	}
	dd_block_free(block, t->alloc);
}

static void crash_reads_hostile(dd_test* t)
{
	static const char* const hostile[] = {
		"libdesktop crash report 1\n-- text -5\nabc\n-- work 1 99999999999999999999\nx\n",
		"libdesktop crash report 1\n-- work\n-- text\n-- work 1\n-- work a b\n",
		"libdesktop crash report 1\nsignal: x\naddress: 0x\ncode: \nthread: -3\n:\n",
	};
	for (size_t i = 0; i < sizeof hostile / sizeof hostile[0]; ++i)
	{
		char name[64];
		st_path p;
		const dd_block* block;
		dd_status status;
		dd_string path;
		(void)snprintf(name, sizeof name, "app-crash-20260101-00010%u-1.txt", (unsigned int)i);
		path = st_path_in(t, &p, name);
		if (!sys_test_temp_write(t, path, st_bytes(hostile[i])))
		{
			return;
		}
		// A report with nonsense in it is read, and is not whole.
		block = crash_read(t, path, &status);
		DD_EXPECT_OK(t, status);
		DD_EXPECT(t, block != NULL && sys_crash_report_of(block)->complete == 0);
		dd_block_free(block, t->alloc);
	}
}

static void crash_refuses_non_reports(dd_test* t)
{
	st_path p;
	st_path ap;
	const dd_string path = st_path_in(t, &p, "app-crash-20260101-000009-1.txt");
	dd_status status;
	if (!sys_test_temp_write(t, path, st_bytes("not a report\n")))
	{
		return;
	}
	DD_EXPECT(t, crash_read(t, path, &status) == NULL);
	DD_EXPECT_STATUS(t, DD_MALFORMED, status);
	DD_EXPECT(t, crash_read(t, st_path_in(t, &ap, "absent-crash-1.txt"), &status) == NULL);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, status);
	// A block of another kind is no report.
	DD_EXPECT(t, sys_crash_report_of(NULL) == NULL);
}

static void crash_names_minidump(dd_test* t)
{
	st_path fp;
	st_path rp;
	st_path dp;
	st_path ap;
	const dd_string folder = st_dir(t, &fp, "dumps");
	const dd_string report = st_join(t, &rp, folder, "app-crash-20260101-000002-1.txt");
	const dd_string dump = st_join(t, &dp, folder, "app-crash-20260101-000002-1.dmp");
	const dd_string alone = st_join(t, &ap, folder, "app-crash-20260101-000003-1.txt");
	const dd_block* block;
	dd_status status;
	if (folder.len == 0 || !sys_test_temp_write(t, report, st_bytes(crash_golden)) ||
	    !sys_test_temp_write(t, dump, st_bytes("MDMP")) || !sys_test_temp_write(t, alone, st_bytes(crash_golden)))
	{
		return;
	}
	// A minidump beside the report is named, with .dmp for .txt; none is named where there is none.
	block = crash_read(t, report, &status);
	if (DD_EXPECT_OK(t, status))
	{
		DD_EXPECT(t, dd_string_eq(dump, dd_block_string(block, sys_crash_report_of(block)->dump)));
		dd_block_free(block, t->alloc);
	}
	block = crash_read(t, alone, &status);
	if (DD_EXPECT_OK(t, status))
	{
		DD_EXPECT_EQ_U64(t, 0, dd_block_string(block, sys_crash_report_of(block)->dump).len);
		dd_block_free(block, t->alloc);
	}
}

static void crash_shareable(dd_test* t)
{
	static const char text[] = "libdesktop crash report 1\n"
							   "application: Sample\n"
							   "executable: /home/zacwalker/apps/sample/sample\n"
							   "build-id: none\n"
							   "started: 1767225600\n"
							   "time: 1767225700\n"
							   "process: 4242\n"
							   "thread: 7\n"
							   "signal: 11 SIGSEGV\n"
							   "-- text 5\n"
							   "Hello\n"
							   "-- work 7 7\n"
							   "open /x\n"
							   "-- log\n"
							   "private file name\n"
							   "-- status\n"
							   "Name: sample\n"
							   "-- maps\n"
							   "55d0-55d1 r-xp 00000000 08:01 1 /home/zacwalker/apps/sample/sample\n"
							   "7f00-7f01 r--p 00000000 08:01 2 /home/zacwalker/Pictures/one.jpg\n"
							   "7f10-7f11 r-xp 00000000 08:01 3 /usr/lib/libc.so.6\n"
							   "-- log\n"
							   "line\n"
							   "-- end\n";
	static const char shareable[] = "libdesktop crash report 1\n"
									"application: Sample\n"
									"executable: /home/%user%/apps/sample/sample\n"
									"build-id: none\n"
									"started: 1767225600\n"
									"time: 1767225700\n"
									"process: 4242\n"
									"thread: 7\n"
									"signal: 11 SIGSEGV\n"
									"-- text 5\n"
									"Hello\n"
									"-- status\n"
									"Name: sample\n"
									"-- maps\n"
									"55d0-55d1 r-xp 00000000 08:01 1 /home/%user%/apps/sample/sample\n"
									"7f00-7f01 r--p 00000000 08:01 2 (file)\n"
									"7f10-7f11 r-xp 00000000 08:01 3 /usr/lib/libc.so.6\n"
									"-- end\n";
	st_path p;
	const dd_string path = st_path_in(t, &p, "app-crash-20260101-000004-1.txt");
	const dd_block* block;
	dd_status status;
	if (!sys_test_temp_write(t, path, st_bytes(text)))
	{
		return;
	}
	block = crash_read(t, path, &status);
	if (DD_EXPECT_OK(t, status))
	{
		// The work is left out, the mapped files are named (file), and the account is %user%.
		DD_EXPECT_STR(t, shareable, dd_block_string(block, sys_crash_report_of(block)->shareable));
		dd_block_free(block, t->alloc);
	}
}

static void crash_lists_pending(dd_test* t)
{
	static const char* const files[] = {
		"app-crash-20260102-000000-3.txt",      "app-crash-20260101-000001-2.txt",
		"app-crash-20260101-000000-1.txt",      "app-crash-20260101-000005-9.txt.part",
		"app-crash-20260101-000002-4.dmp",      "app-crash-20260101-000004-6.dmp",
		"other-crash-20260101-000000-1.txt",    "app.log",
		"app-crash-20260101-000006-8.txt.part",
	};
	st_path fp;
	st_path p;
	const dd_string folder = st_dir(t, &fp, "pending");
	dd_arena arena;
	dd_view_string names = {NULL, 0};
	if (folder.len == 0)
	{
		return;
	}
	for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i)
	{
		if (!sys_test_temp_write(t, st_join(t, &p, folder, files[i]), st_bytes("x")))
		{
			return;
		}
	}
	dd_arena_init_growable(&arena, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_crash_pending(folder, dd_string_cstr("app"), &arena, &names)))
	{
		// The names only, of the application's finished reports, oldest first.
		DD_EXPECT_EQ_U64(t, 3, names.len);
		DD_EXPECT(t, names.len == 3 && dd_string_eq(names.p[0], dd_string_cstr("app-crash-20260101-000000-1.txt")) &&
		                 dd_string_eq(names.p[1], dd_string_cstr("app-crash-20260101-000001-2.txt")) &&
		                 dd_string_eq(names.p[2], dd_string_cstr("app-crash-20260102-000000-3.txt")));
	}
	dd_arena_free(&arena);
}

static void crash_removes_report(dd_test* t)
{
	uint8_t names[256];
	st_path fp;
	st_path p;
	const dd_string folder = st_dir(t, &fp, "remove");
	if (folder.len == 0 || !crash_write_pair(t, folder, "app-crash-20260101-000000-1") ||
	    !sys_test_temp_write(t, st_join(t, &p, folder, "app.log"), st_bytes("log")) ||
	    !sys_test_temp_write(t, st_join(t, &p, folder, "other-crash-20260101-000000-1.txt"), st_bytes("other")))
	{
		return;
	}
	DD_EXPECT(t, sys_crash_remove(st_join(t, &p, folder, "app-crash-20260101-000000-1.txt"), dd_string_cstr("app")));
	// With its minidump, leaving the other files; a file that is not one of the application's reports is refused.
	DD_EXPECT_STR(t, "app.log,other-crash-20260101-000000-1.txt",
	              app_names(t, folder, dd_slice_u8_make(names, sizeof names)));
	DD_EXPECT(t, !sys_crash_remove(st_join(t, &p, folder, "app.log"), dd_string_cstr("app")));
	DD_EXPECT(t, !sys_crash_remove(st_join(t, &p, folder, "other-crash-20260101-000000-1.txt"), dd_string_cstr("app")));
	DD_EXPECT_STR(t, "app.log,other-crash-20260101-000000-1.txt",
	              app_names(t, folder, dd_slice_u8_make(names, sizeof names)));
}

static void crash_tidy_keeps_newest(dd_test* t)
{
	uint8_t names[2048];
	uint8_t expected[2048];
	size_t at = 0;
	st_path fp;
	const dd_string folder = st_dir(t, &fp, "tidy");
	dd_arena scratch;
	if (folder.len == 0)
	{
		return;
	}
	for (int i = 0; i < 18; ++i)
	{
		char stem[64];
		(void)snprintf(stem, sizeof stem, "app-crash-20260101-0000%02d-1", i);
		if (!crash_write_pair(t, folder, stem))
		{
			return;
		}
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	sys_crash_tidy(folder, dd_string_cstr("app"), &scratch);
	// The scratch is given back before the call returns.
	DD_EXPECT(t, scratch.chunks == NULL && scratch.used == 0);
	dd_arena_free(&scratch);
	// The newest sixteen reports remain, and the minidumps of the newest four, in the order their names sort: a
	// minidump's .dmp before its report's .txt.
	for (int i = 2; i < 18; ++i)
	{
		int n;
		if (i >= 14)
		{
			n = snprintf((char*)expected + at, sizeof expected - at, "%sapp-crash-20260101-0000%02d-1.dmp",
			             at != 0 ? "," : "", i);
			at += n > 0 ? (size_t)n : 0;
		}
		n = snprintf((char*)expected + at, sizeof expected - at, "%sapp-crash-20260101-0000%02d-1.txt",
		             at != 0 ? "," : "", i);
		at += n > 0 ? (size_t)n : 0;
	}
	DD_EXPECT(t,
	          dd_string_eq(dd_string_make(expected, at), app_names(t, folder, dd_slice_u8_make(names, sizeof names))));
}

static void crash_tidy_finishes_stale(dd_test* t)
{
	st_path fp;
	st_path sp;
	st_path np;
	st_path dp;
	st_path wp;
	const dd_string folder = st_dir(t, &fp, "unfinished");
	const dd_string stale_report = st_join(t, &sp, folder, "app-crash-20260102-000000-3.txt.part");
	const dd_string fresh_report = st_join(t, &np, folder, "app-crash-20260102-000001-4.txt.part");
	const dd_string stale_dump = st_join(t, &dp, folder, "app-crash-20260102-000002-5.dmp.part");
	const int64_t hour_ago = sys_utc_now() - INT64_C(36000000000);
	dd_arena scratch;
	sys_file_info info;
	if (folder.len == 0 ||
	    !sys_test_temp_write(t, stale_report, st_bytes("libdesktop crash report 1\nsignal: 11 SIGSEGV\n-- end\n")) ||
	    !sys_test_temp_write(t, fresh_report, st_bytes("libdesktop crash report 1\n")) ||
	    !sys_test_temp_write(t, stale_dump, st_bytes("MDMP")) || !app_set_modified(t, stale_report, hour_ago) ||
	    !app_set_modified(t, stale_dump, hour_ago))
	{
		return;
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	sys_crash_tidy(folder, dd_string_cstr("app"), &scratch);
	dd_arena_free(&scratch);
	// A report whose writer has gone is finished, which makes it whole; one still being written is left alone; an
	// unfinished minidump that is stale is removed.
	DD_EXPECT(t, sys_path_info(st_join(t, &wp, folder, "app-crash-20260102-000000-3.txt"), &info, NULL) == DD_OK);
	DD_EXPECT(t, sys_path_info(stale_report, &info, NULL) == DD_NOT_FOUND);
	DD_EXPECT(t, sys_path_info(fresh_report, &info, NULL) == DD_OK);
	DD_EXPECT(t, sys_path_info(stale_dump, &info, NULL) == DD_NOT_FOUND);
}

static void crash_header(dd_test* t)
{
	static const char prefix[] = "application: Sample App\nexecutable: C:\\Apps\\sample.exe\n";
	static const char started_line[] = "\nstarted: ";
	sys_crash_config config;
	uint8_t header[1024];
	size_t length = 0;
	int64_t before;
	int64_t after;
	int64_t started = 0;
	size_t at = 0;
	memset(&config, 0, sizeof config);
	config.app.name = dd_string_cstr("Sample App");
	config.app.stem = dd_string_cstr("sample");
	config.executable = dd_string_cstr("C:\\Apps\\sample.exe");
	before = (int64_t)time(NULL);
	DD_EXPECT_OK(t, sys_crash_build_header(&config, dd_slice_u8_make(header, sizeof header), &length));
	after = (int64_t)time(NULL);
	// The application and the program first, then the system's lines, then the start; each ended by a line break.
	DD_EXPECT(t, length > sizeof prefix - 1 && memcmp(header, prefix, sizeof prefix - 1) == 0 &&
	                 header[length - 1] == '\n');
#if defined(_WIN32)
	// Windows names the system, the build by the PDB's identity where the program has one, and where it is loaded.
	DD_EXPECT(t, crash_bytes_hold(header, length, "\nsystem: Windows"));
	DD_EXPECT(t, crash_bytes_hold(header, length, "\nbuild-id: "));
	DD_EXPECT(t, crash_bytes_hold(header, length, "\nload-base: 0x"));
#else
	DD_EXPECT(t, crash_bytes_hold(header, length, "\nbuild-id: none\n"));
#endif
	// The start is the last line, and it is now, in Unix seconds.
	while (at + sizeof started_line - 1 <= length && memcmp(header + at, started_line, sizeof started_line - 1) != 0)
	{
		++at;
	}
	DD_EXPECT(t, at + sizeof started_line - 1 < length);
	for (at += sizeof started_line - 1; at < length && header[at] >= '0' && header[at] <= '9'; ++at)
	{
		started = started * 10 + (header[at] - '0');
	}
	DD_EXPECT(t, at + 1 == length);
	DD_EXPECT(t, started >= before - 1 && started <= after + 1);
	config.build_id = dd_string_cstr("1.2.3");
	DD_EXPECT_OK(t, sys_crash_build_header(&config, dd_slice_u8_make(header, sizeof header), &length));
	// A configured build identity is written in place of the program's own; a header that does not fit is refused.
	DD_EXPECT(t, crash_bytes_hold(header, length, "\nbuild-id: 1.2.3\n"));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_crash_build_header(&config, dd_slice_u8_make(header, 10), &length));
}

// The broken invariant a trap names, written only into the report of the thread that trapped; the first is kept.
static void crash_check_line(dd_test* t)
{
	static crash_out out;
	sys_crash_writer writer;
	const uint64_t self = sys_thread_id();
	sys_crash_clear_check();
	sys_crash_note_check("count != 0", "src/a.c", 12);
	sys_crash_note_check("later", "src/b.c", 34);
	memset(&writer, 0, sizeof writer);
	out.len = 0;
	sys_crash_writer_init(&writer, crash_sink, &out);
	sys_crash_write_check(&writer, self);
	sys_crash_write_check(&writer, self + 1);
	sys_crash_writer_finish(&writer);
	DD_EXPECT(t, out.len == strlen("\ncheck: count != 0 at src/a.c:12") &&
	                 crash_holds(&out, "\ncheck: count != 0 at src/a.c:12"));

	// Control bytes would break the report's line, so they are written as spaces.
	sys_crash_clear_check();
	sys_crash_note_check("a\nb", "c\rd.c", 5);
	out.len = 0;
	sys_crash_writer_init(&writer, crash_sink, &out);
	sys_crash_write_check(&writer, self);
	sys_crash_writer_finish(&writer);
	DD_EXPECT(t, crash_holds(&out, "\ncheck: a b at c d.c:5"));

	// Once cleared, nothing is written.
	sys_crash_clear_check();
	out.len = 0;
	sys_crash_writer_init(&writer, crash_sink, &out);
	sys_crash_write_check(&writer, self);
	sys_crash_writer_finish(&writer);
	DD_EXPECT(t, out.len == 0);
}

// The stack, walked from here as a crash's is: a line for each frame, named by its module and the offset into it where the
// system says which module holds it.
static void crash_frames(dd_test* t)
{
	static crash_out out;
	uint64_t frames[SYS_CRASH_FRAMES];
	const size_t count = sys_crash_platform_frames(frames, SYS_CRASH_FRAMES);
	sys_crash_writer writer;
	memset(&writer, 0, sizeof writer);
	out.len = 0;
	sys_crash_writer_init(&writer, crash_sink, &out);
	sys_crash_platform_write_frames(&writer, frames, count);
	sys_crash_writer_finish(&writer);

	size_t lines = 0;
	for (size_t i = 0; i + 8 <= out.len; ++i)
	{
		lines += memcmp(out.text + i, "\nframe: ", 8) == 0 ? 1u : 0u;
	}
	DD_EXPECT(t, lines == count);
#if defined(_WIN32) || defined(__GLIBC__)
	DD_EXPECT(t, count >= 3);
	DD_EXPECT(t, crash_starts_with(&out, (const uint8_t*)"\nframe: ", 8));
	DD_EXPECT(t, !crash_starts_with(&out, (const uint8_t*)"\nframe: 0x", 10));
	DD_EXPECT(t, crash_holds(&out, "+0x"));
#endif
#if defined(_WIN32)
	DD_EXPECT(t, crash_holds(&out, ".exe+0x"));
#endif
}

static void crash_writer_text_and_work(dd_test* t)
{
	static crash_out out;
	char expected[96];
	st_path p;
	const dd_string log_path = st_path_in(t, &p, "writer.log");
	sys_log_config config;
	sys_log* log = NULL;
	uint32_t id;
	int n;
	memset(&config, 0, sizeof config);
	config.max_bytes = 1024 * 1024;
	config.line_bytes = 256;
	sys_crash_set_reporting(true);
	sys_crash_set_text(dd_string_cstr("Reports: 1"));
	id = sys_crash_add_work(dd_string_cstr("open /x.jpg"));
	// Work is kept while a reporter is installed.
	DD_EXPECT(t, id != 0);
	if (DD_EXPECT_OK(t, sys_log_create(&config, t->alloc, &log)) &&
	    DD_EXPECT_OK(t, sys_log_open(log, log_path, dd_string_make(NULL, 0), NULL)))
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("writer"), dd_string_cstr("crash writer marker"));
		crash_written(&out);
		// The text, then the work with its thread and length, then the log's tail, ending on a line of its own.
		n = snprintf(expected, sizeof expected, "-- text 10\nReports: 1\n-- work %" PRIu32 " 11\nopen /x.jpg\n-- log\n",
		             (uint32_t)sys_thread_id());
		DD_EXPECT(t, n > 0 && crash_starts_with(&out, (const uint8_t*)expected, (size_t)n));
		DD_EXPECT(t, crash_holds(&out, "crash writer marker"));
		DD_EXPECT(t, out.len != 0 && out.text[out.len - 1] == '\n');
	}
	sys_crash_remove_work(id);
	crash_written(&out);
	// Work that has ended is no longer written.
	DD_EXPECT(t, !crash_holds(&out, "-- work"));
	sys_crash_set_text(dd_string_make(NULL, 0));
	sys_crash_set_reporting(false);
	sys_log_destroy(log, t->alloc);
}

static void crash_work_limits(dd_test* t)
{
	static uint8_t oversized[SYS_CRASH_MAX_WORK_TEXT + 1];
	uint32_t ids[SYS_CRASH_MAX_WORK + 1];
	bool all_kept = true;
	uint32_t again;
	memset(oversized, 'w', sizeof oversized);
	sys_crash_set_reporting(true);
	// Empty work, and work longer than a piece, are not kept.
	DD_EXPECT_EQ_U64(t, 0, sys_crash_add_work(dd_string_make(NULL, 0)));
	DD_EXPECT_EQ_U64(t, 0, sys_crash_add_work(dd_string_make(oversized, sizeof oversized)));
	ids[0] = sys_crash_add_work(dd_string_make(oversized, SYS_CRASH_MAX_WORK_TEXT));
	DD_EXPECT(t, ids[0] != 0);
	for (size_t i = 1; i < SYS_CRASH_MAX_WORK; ++i)
	{
		ids[i] = sys_crash_add_work(dd_string_cstr("w"));
		all_kept = all_kept && ids[i] != 0;
	}
	// The table holds sixty-four pieces; a full table keeps nothing more; a removed piece's place is taken again.
	DD_EXPECT(t, all_kept);
	DD_EXPECT_EQ_U64(t, 0, sys_crash_add_work(dd_string_cstr("w")));
	sys_crash_remove_work(ids[0]);
	again = sys_crash_add_work(dd_string_cstr("w"));
	DD_EXPECT(t, again != 0);
	ids[SYS_CRASH_MAX_WORK] = again;
	sys_crash_remove_work(0);
	for (size_t i = 1; i <= SYS_CRASH_MAX_WORK; ++i)
	{
		sys_crash_remove_work(ids[i]);
	}
	sys_crash_remove_work(ids[0]);
	sys_crash_set_reporting(false);
}

static void crash_text_cut(dd_test* t)
{
	static uint8_t text[SYS_CRASH_MAX_TEXT + 1];
	static uint8_t expected[SYS_CRASH_MAX_TEXT + 32];
	static crash_out out;
	int n;
	memset(text, 'a', SYS_CRASH_MAX_TEXT - 1);
	text[SYS_CRASH_MAX_TEXT - 1] = 0xC3;
	text[SYS_CRASH_MAX_TEXT] = 0xA9;
	sys_crash_set_text(dd_string_make(text, sizeof text));
	// The text is cut before the character that would be split, and written whole.
	n = snprintf((char*)expected, sizeof expected, "-- text %d\n", SYS_CRASH_MAX_TEXT - 1);
	memset(expected + n, 'a', SYS_CRASH_MAX_TEXT - 1);
	expected[(size_t)n + SYS_CRASH_MAX_TEXT - 1] = '\n';
	crash_written(&out);
	DD_EXPECT(t, crash_starts_with(&out, expected, (size_t)n + SYS_CRASH_MAX_TEXT));
	sys_crash_set_text(dd_string_make(NULL, 0));
}

static void crash_read_into_buffer(dd_test* t)
{
	static uint64_t buffer[1024];
	st_path p;
	const dd_string path = st_path_in(t, &p, "app-crash-20260101-000010-1.txt");
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)buffer, 32));
	const dd_block* block = NULL;
	dd_arena scratch;
	if (!sys_test_temp_write(t, path, st_bytes(crash_golden)))
	{
		return;
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_crash_read(path, &scratch, &pack, &block, NULL));
	DD_EXPECT(t, block == NULL && pack.needed > 32 && pack.needed <= sizeof buffer);
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)buffer, sizeof buffer));
	if (DD_EXPECT_OK(t, sys_crash_read(path, &scratch, &pack, &block, NULL)))
	{
		DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)buffer, block->size), SYS_CRASH_MAGIC,
		                            SYS_CRASH_VERSION) == block);
		DD_EXPECT(t, crash_text_is(block, sys_crash_report_of(block)->application, "Sample App"));
	}
	dd_arena_free(&scratch);
}

typedef struct crash_call
{
	dd_string path;
} crash_call;

static dd_status crash_read_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const crash_call* call = (const crash_call*)ctx;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const dd_block* block = NULL;
	dd_status status;
	dd_arena_init_growable(&scratch, alloc, 256);
	status = sys_crash_read(call->path, &scratch, &pack, &block, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		DD_EXPECT(t, sys_crash_report_of(block) != NULL);
		dd_block_free(block, alloc);
	}
	return status;
}

static void crash_read_refused(dd_test* t)
{
	st_path p;
	crash_call call;
	call.path = st_path_in(t, &p, "app-crash-20260101-000011-1.txt");
	if (sys_test_temp_write(t, call.path, st_bytes(crash_golden)))
	{
		dd_test_refuse_each(t, crash_read_once, &call);
	}
}

static const dd_test_case crash_cases[] = {
	{"reads_fields", crash_reads_fields},
	{"reads_cut_report", crash_reads_cut_report},
	{"reads_hostile", crash_reads_hostile},
	{"refuses_non_reports", crash_refuses_non_reports},
	{"names_minidump", crash_names_minidump},
	{"shareable", crash_shareable},
	{"lists_pending", crash_lists_pending},
	{"removes_report", crash_removes_report},
	{"tidy_keeps_newest", crash_tidy_keeps_newest},
	{"tidy_finishes_stale", crash_tidy_finishes_stale},
	{"header", crash_header},
	{"check_line", crash_check_line},
	{"frames", crash_frames},
	{"writer_text_and_work", crash_writer_text_and_work},
	{"work_limits", crash_work_limits},
	{"text_cut", crash_text_cut},
	{"read_into_buffer", crash_read_into_buffer},
	{"read_refused", crash_read_refused},
};

const dd_test_suite app_crash_suite = {"crash", crash_cases, sizeof crash_cases / sizeof crash_cases[0]};
