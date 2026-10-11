// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sending the crash reports earlier runs left. What a run tells its report of itself, what becomes of each
// report - sent, removed or kept for a run that may send it - and the sending: the report as a person reads it, the
// minidump beside it and the crashed run's log, zipped and posted to a host that takes crash reports as diffractor.com
// does. The reports are sys's: the crash reporter (sys/crash.h) writes them into the application's data folder, and
// this lists and reads them there, then sends or removes them. C17 that also compiles as C++.

#ifndef LIBDESKTOP_WEB_CRASH_H
#define LIBDESKTOP_WEB_CRASH_H

#include "libdesktop/base.h"
#include "libdesktop/sys/crash.h"
#include "libdesktop/web/client.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// What a run tells its report of itself, which the next start reads back: the release and build that crashed, and
// whether the run sends reports at all. A report with none of those lines names no release, and reports as any run
// does.
typedef struct web_crash_run
{
	dd_string release;
	dd_string build;
	bool reports;
} web_crash_run;

// The lines an application starts its report text with: "Release: ...", "Build: ..." where there is one, and
// "Reports: yes" or "Reports: no". Written to the start of out with its length in *len: DD_TOO_SMALL, writing nothing,
// when out is shorter, and *len is then the length it needs.
dd_status web_crash_run_text(dd_string release, dd_string build, bool reports, dd_slice_u8 out, size_t* len);
// The run a report's text says it was. Its strings point into text.
web_crash_run web_crash_read_run(dd_string text);

// What a start does with a report.
typedef enum web_crash_fate
{
	WEB_CRASH_SEND,
	WEB_CRASH_REMOVE,
	WEB_CRASH_KEEP,
} web_crash_fate;

typedef struct web_crash_policy
{
	// Whether this run may report. One that is not to reach the network, or whose settings are not the user's, may not,
	// whatever its settings say.
	bool run_may_report;
	// The user's Send crash reports setting.
	bool user_allows;
	// Whether a network is up now.
	bool online;
} web_crash_policy;

// A report of a run that reported nothing is removed, and so is one the user does not want sent. A run that may not
// report keeps it for one that may, and so does one that is offline. What the run that crashed says of itself counts
// first: a report nobody may send is removed by any run.
web_crash_fate web_crash_decide(const web_crash_run* run, const web_crash_policy* policy);

// The most reports a start reads: the newest of them, as many as sys's reporter keeps (sys_crash_tidy). Older ones are
// left for sys to tidy.
enum
{
	WEB_CRASH_MAX_REPORTS = 16
};

// The crash reports an application's earlier runs left, read by sys (sys/crash.h): each is sys's packed report, from
// alloc, its strings and work resolved through its block, given back by web_crash_reports_free.
typedef struct web_crash_reports
{
	const sys_crash_report* p[WEB_CRASH_MAX_REPORTS];
	size_t len;
	const dd_allocator* alloc;
} web_crash_reports;

// Lists the reports of stem in folder, the reports an application's crash reporter writes there, and reads the newest
// WEB_CRASH_MAX_REPORTS. A report that cannot be read is no report, and is removed, or it would be listed and logged at
// every start. The listing and each read are drafted in scratch, which the call restores before it returns; each report
// is read into a block of its own from alloc, which must outlive the list. On failure *out holds no report.
dd_status web_crash_read_pending(dd_string folder, dd_string stem, dd_arena* scratch, const dd_allocator* alloc,
                                 web_crash_reports* out, dd_error* error);
// Gives back the blocks web_crash_read_pending read, and empties the list. Null is ignored.
void web_crash_reports_free(web_crash_reports* reports);

// Compresses data into arena as raw deflate (RFC 1951), answering true with *out set, or false to store the file. Zero
// stores every file.
typedef struct web_crash_deflate
{
	void* ctx;
	bool (*compress)(void* ctx, dd_view_u8 data, dd_arena* arena, dd_view_u8* out);
} web_crash_deflate;

// Stands in for the network: it is given each report's request and answers the status the host gave it, or 0 where
// nothing reached it. Zero sends over the network.
typedef struct web_crash_transport
{
	void* ctx;
	int32_t (*post)(void* ctx, const web_request* request);
} web_crash_transport;

// Where reports go: a host that takes them at /crash, a form with the message, the release, build and system and one
// zip, under the product's subject, `<product> CRASH report`. The zip's files are named for the product.
typedef struct web_crash_destination
{
	dd_string host;
	dd_string product;
	// The application's file stem: it names the reports (sys_crash_pending), the instance lock that deals with them
	// (`<stem>.crash-reports`) and the crashed run's log in the zip. Only in the lock name, spaces become underscores.
	// The resulting name must fit SYS_INSTANCE_NAME_MAX and contain only letters, digits, '.', '_' and '-'.
	dd_string app_stem;
	// The crashed run's log as it is kept once this run has started: the previous log. Sent only where its last write
	// falls within a little of the crash, so an earlier run's log is never sent in its place. Empty for none.
	dd_string previous_log;
	// What the system is, as the form's version field has it. Empty takes sys's own version, as sys_os_version gives
	// it.
	dd_string os;
	// The multipart field name that carries the crashed run's release string. Empty defaults to "release".
	dd_string release_field;
	// Zero is the scheme's default port.
	uint16_t port;
	// Plain http rather than https, which is the default.
	bool plain_http;
	// The most the host takes: a minidump that would take the zip past it is left out, and the rest still goes. Zero is
	// ten mebibytes.
	size_t max_upload_bytes;
	web_crash_deflate deflate;
	web_crash_transport transport;
	web_log log;
	// Null: the sending cannot be cancelled. Once it is requested no report is posted: the post under way ends within a
	// moment, and its report and those still to go are kept for the next start. It must outlive the call.
	const sys_cancel* cancel;
	// What the sending grows through: the arena each report's zip and message are built in, and the host's answers.
	// Required.
	const dd_allocator* alloc;
} web_crash_destination;

// Sends each report that is to be, the newest first, and removes each that is dropped or sent. A report the host did
// not take - the transfer failed or was cancelled, the host could not be reached, or it asked for fewer (408, 429) - is
// kept and tried again at the next start, and so are the reports still to go after it; one it refused is removed. A
// cancelled sending answers DD_OK. What is sent is the
// report's shareable text, the minidump beside the report, and the crashed run's log where it is the previous log. The
// message is the run's text, then what the report knows of the crash and the work in flight, by type and stage alone.
// One instance deals with the reports at a time: where another holds `<stem>.crash-reports`, these are left to it and
// nothing is sent, and DD_OK answers. *sent, where not null, is how many were sent. Makes network calls unless a
// transport stands in, so a worker runs it. DD_INVALID_ARGUMENT where the stem names no lock or the destination no
// allocator, DD_NO_MEMORY where the zip could not be built; in either case nothing is sent for the report it was
// building or any after it.
dd_status web_crash_send(const web_crash_reports* reports, const web_crash_policy* policy,
                         const web_crash_destination* to, size_t* sent, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
