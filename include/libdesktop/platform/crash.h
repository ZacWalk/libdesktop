// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What a run that crashed leaves for the next one. A crash reporter writes a report into the application's
// data folder - Linux from its signal handler, Windows from a thread it keeps for it, with a minidump beside the report
// - and the application's next start finds it, reads it, and sends or drops it.

#pragma once

#include "libdesktop/core.h"

namespace platform
{
	// The most text set_crash_report_text keeps, and the most one piece of work added with add_crash_work.
	inline constexpr size_t max_crash_report_text = 4096;
	inline constexpr size_t max_crash_work_text = 1024;
	// How many pieces of work are kept at once.
	inline constexpr size_t max_crash_work_items = 64;

	// A piece of work the application had in flight when the run died, and the thread that had it.
	struct crash_work
	{
		uint32_t thread = 0;
		std::string text;
	};

	// What a start can use of a report. The file keeps more, for a person: the last of the log, and on Linux the
	// faulting thread's backtrace, the process's status and its memory map, which is what turns an address into a
	// place in a binary; Windows has the minidump beside it for that.
	struct crash_report
	{
		core::file_path path;
		// The minidump Windows wrote beside the report, empty where there is none.
		core::file_path dump;
		// The name the run's application set, and the process, executable and build the report was written for. The
		// build id names the binary whose symbols resolve the report's addresses: on Linux the executable's GNU
		// build-id in hex, on Windows its PDB's GUID and age as a symbol server keeps it; empty where it had none.
		std::string application;
		uint32_t process = 0;
		std::string executable;
		std::string build_id;
		// UTC, when the run started and when it died.
		core::date_t started;
		core::date_t time;
		// The signal, its name, the code that says why it was raised (with its name, where it has one), and for a fault
		// the address it was at; and the thread that took it, which is the one whose work is the likely cause, with its
		// name where it had one. On Windows the signal is the exception's code, and the code is the access an access
		// violation was, 1 a read, 2 a write and 3 an execute, at the address it was to.
		int signal = 0;
		std::string signal_name;
		int code = 0;
		std::string code_name;
		uint64_t address = 0;
		uint32_t thread = 0;
		std::string thread_name;
		// The application's text, as set_crash_report_text last had it, and the work it had in flight.
		std::string text;
		std::vector<crash_work> work;
		// The whole report as a person reads it, for sending on: without the work, whose paths are the user's, with
		// only programs and libraries left in the memory map, and with the account name left out of every path. The
		// minidump is the application's to send or not: it holds what the process had in memory.
		std::string shareable;
		// False where the report ends early: the run died again, or was ended, while it was being written.
		bool complete = false;
	};

	// Writes a report when the process crashes, for as long as it lives, and then lets the crash end the process as it
	// would have, so the exit status, and any core dump or Windows Error Reporting record, are the system's. platform::run
	// holds one around the application; a host that does not call run holds its own. One thread's crash is reported: a
	// thread that crashes meanwhile waits for that report, and one that crashes again in the handler ends the process at
	// once. A report that cannot be finished is given up in time, so a crash never leaves a window frozen.
	//
	// On Linux, the signals SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGSYS and SIGTRAP: the handler uses only calls
	// a signal handler may make, runs on a stack of its own (a thread has one once it holds a thread_init, or is a
	// thread libdesktop started), and is given ten seconds. It installs nothing where the application's data folder
	// cannot be written, which crash_reporting then says.
	//
	// On Windows, an unhandled exception and what the C runtime ends the process for: abort, and so std::terminate; an
	// invalid parameter; and a pure virtual call, where the application has not handled those itself. The crash is
	// handed to a thread the reporter started for it, which writes the report and then the minidump with no lock and no
	// allocation until both are written, and then tells the application, through process_events::crash, while the
	// thread that crashed waits for twenty seconds at most; a thread holding a thread_init keeps the stack to hand on a
	// stack overflow. Where the data folder cannot be written, and in a Store package, whose crashes reach its publisher
	// through Windows Error Reporting, it writes nothing and only tells the application.
	//
	// One at a time: a reporter made while another lives does nothing.
	class crash_reporter
	{
		bool _installed = false;

	public:
		crash_reporter();
		~crash_reporter();
		crash_reporter(const crash_reporter&) = delete;
		crash_reporter& operator=(const crash_reporter&) = delete;
	};

	// Whether a reporter that writes reports is installed in this process, so a crash leaves one.
	bool crash_reporting();

	// The reports earlier runs left in the application's data folder, oldest first: the files named
	// `<stem>-crash-<date>-<time>-<process>.txt` there, each listed once it is whole. One whose writer died before it
	// finished is listed as it is a minute later, and reads as not complete. A reporter keeps the sixteen newest, and
	// the minidumps of the four newest, and drops the rest as it starts.
	std::vector<core::file_path> pending_crash_reports();

	// A report's header, text and work, and the minidump beside it, or nothing where the file is not a report this
	// library wrote or cannot be read, which is logged.
	std::optional<crash_report> read_crash_report(core::file_path path);

	// Deletes a report, and the minidump beside it, once the application has handled it, whether it sent it or chose
	// not to. True where the report is gone; false for a file that is not named as one of the application's reports,
	// or that cannot be deleted.
	bool remove_crash_report(core::file_path path);

	// What the report says of the application: its version and build, and whatever else the application wants beside
	// a crash - and reads back as crash_report::text. Kept where the handler can read it, so it is the whole text
	// that is replaced, from any thread; more than max_crash_report_text is cut. Set it as early as the application
	// can, and again when something it says changes.
	void set_crash_report_text(std::string_view text);

	// A piece of work the application has in flight - the file a decoder has open - kept where the handler can read it
	// with no lock, so the report says what the process was doing and which thread was doing it without asking the
	// application anything. The work is the calling thread's, and it is added when the work starts and removed when
	// it ends. By convention its text is what the work is, a tab, and the file it has open: what send_crash_reports
	// sends of it is the stage and the file's type, never its name. The table is bounded; answers 0, and keeps
	// nothing, when no reporter is installed, when max_crash_work_items are held already, and for text that is empty
	// or longer than max_crash_work_text.
	using crash_work_id = uint32_t;
	crash_work_id add_crash_work(std::string_view text);

	// Ends work added with add_crash_work. An id that is 0, or no longer names its work, does nothing.
	void remove_crash_work(crash_work_id id);
}
