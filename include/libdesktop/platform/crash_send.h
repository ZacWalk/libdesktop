// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What a start does with the crash reports earlier runs left (crash.h): what a run tells its report of
// itself, whether each report is sent, dropped or kept for a run that may send it, and the sending - the report, the
// minidump beside it and the crashed run's log, zipped and posted to a host that takes crash reports as diffractor.com
// does.

#pragma once

#include "libdesktop/platform/crash.h"
#include "libdesktop/platform/web.h"

#include <span>

namespace platform
{
	// What a run tells its report of itself, which the next start reads back: the release and build that crashed, and
	// whether the run sends reports at all - a session that is not to reach the network sends none. crash_run_text
	// gives the lines an application starts set_crash_report_text's text with, and read_crashed_run reads them from
	// crash_report::text; a report with no such lines names no release, and reports as any run does.
	struct crashed_run
	{
		std::string release;
		std::string build;
		bool reports = true;
	};

	std::string crash_run_text(std::string_view release, std::string_view build, bool reports);
	crashed_run read_crashed_run(std::string_view text);

	// What a start does with a report: sends it, removes it unsent, or keeps it for a run that may send it.
	enum class crash_report_fate
	{
		send,
		remove,
		keep
	};

	struct crash_report_policy
	{
		// Whether this run may report: one that is not to reach the network, or whose settings are not the user's - a
		// profile of its own - may not, whatever its settings say.
		bool run_may_report = false;
		// The user's setting, Send crash reports.
		bool user_allows = false;
		bool online = false;
	};

	// A report of a run that reported nothing is dropped, and so is one the user does not want sent. A run that may
	// not report keeps it for one that may, and so does one that is offline.
	crash_report_fate decide_crash_report_fate(const crashed_run& run, const crash_report_policy& policy);

	// Where reports go: a host that takes them at /crash as diffractor.com does - a form with the message, the release,
	// build and system, and one zip - and the product they are for, which the subject, `<product> CRASH report`, and
	// the zip's files are named after.
	struct crash_report_destination
	{
		std::string host;
		std::string product;
		// The most the host takes: a minidump that would take the zip past it is left out, and the rest still goes.
		size_t max_upload_bytes = 10 * 1024 * 1024;
		// Compresses a file of the zip as raw deflate (RFC 1951), for an application that links a compressor, or
		// answers nothing to have it stored. Without one every file is stored.
		std::function<std::optional<std::vector<uint8_t>>(std::span<const uint8_t>)> deflate;
	};

	// The reports earlier runs left (pending_crash_reports), read. One that cannot be read is no report, and is removed,
	// or it would be listed and logged at every start.
	std::vector<crash_report> read_pending_crash_reports();

	// Sends each report that is to be, the newest first, and removes each that is dropped or sent. A report the host did
	// not take - the transfer failed, or the host could not, or asked for fewer (408, 429) - is kept and tried again at
	// the next start, with those still to go after it; one it refused is removed. One instance deals with them at a
	// time: another that finds them meanwhile leaves them to it, and skips one that is gone. What is sent is
	// crash_report::shareable, the minidump beside the report, and the crashed run's log where it is still the previous
	// log (previous_log_path); the message is the run's text, then what the report knows of the crash and the work in
	// flight, by its type and stage alone (crash.h, add_crash_work). Answers how many were sent. Makes network calls,
	// so a worker runs it.
	size_t send_crash_reports(const std::vector<crash_report>& reports, const crash_report_policy& policy,
	                          const crash_report_destination& to);

	// Test seam: takes a report's request in place of the network, and answers for the host. The zip it carries is
	// there to be read for as long as the call lasts.
	extern std::function<web_response(const web_request&)> test_crash_post;
}
