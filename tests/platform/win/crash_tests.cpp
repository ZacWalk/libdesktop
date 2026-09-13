// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The crash reports a Windows run leaves in the application's data folder: what the reporter writes, and the
// minidump beside it, checked in child processes that are this program run again, so that the crash is real and the way
// the process ends is Windows'; what the application is told, and on which thread; and how a start tidies the
// minidumps with the reports. What a start reads of a report is the same on every platform, and Linux's tests have it.

#include "libdesktop/platform/win32.h"
#include "platform/test_support.h"
#include "test.h"

#include <crtdbg.h>
#include <werapi.h>

#include <atomic>
#include <cstdlib>
#include <thread>

namespace
{
	constexpr std::string_view child_flag = "--crash-test";
	constexpr std::string_view child_text = "Version: 1.2.3\nBuild: 456\nReports: 1";
	constexpr std::string_view first_work = "decode\tC:\\photos\\one.jpg";
	constexpr std::string_view second_work = "hash\tC:\\photos\\two.jpg";
	constexpr std::string_view worker_work = "scan\tC:\\photos\\three.jpg";
	constexpr std::string_view told_name = "crash-told.txt";

	constexpr uint32_t access_violation = 0xC0000005;
	constexpr uint32_t stack_overflow = 0xC00000FD;
	constexpr uint32_t fast_fail = 0xC0000409;

	// A fault the compiler cannot see through: a null that is only known at run time, written through a volatile.
	__declspec(noinline) void fault_at_null()
	{
		volatile int* const target = reinterpret_cast<volatile int*>(static_cast<intptr_t>(std::atoi("0")));
		*target = 1;
	}

	// Grows the stack until there is none, from a depth that never ends before it does.
	__declspec(noinline) int overflow_the_stack(const int depth)
	{
		volatile char frame[1024];
		frame[0] = static_cast<char>(depth);
		if (depth < 0) return 0;
		return overflow_the_stack(depth + 1) + frame[0];
	}

	// A base that calls its own pure function while it is made, before the class that defines it is.
	struct calls_its_pure_function
	{
		calls_its_pure_function() { call(); }
		virtual ~calls_its_pure_function() = default;
		calls_its_pure_function(const calls_its_pure_function&) = delete;
		calls_its_pure_function& operator=(const calls_its_pure_function&) = delete;

		// NOLINTNEXTLINE(clang-analyzer-cplusplus.PureVirtualCall): the call is the point
		__declspec(noinline) void call() { pure(); }
		virtual void pure() = 0;
	};

	struct defines_the_pure_function final : calls_its_pure_function
	{
		void pure() override {}
	};

	// What the child's application is told of its crash, where the test can read it: the thread that crashed, whether
	// the minidump was there by then, and whether it was told on a thread other than the one that crashed.
	struct told_events final : platform::process_events
	{
		core::folder_path folder;

		explicit told_events(const core::folder_path where) : folder(where) {}

		void crash(const platform::crash_info& info) override
		{
			const auto dump_there = !info.dump.is_empty() && platform::exists(info.dump);
			write_test_file(folder.combine_file(told_name), std::format("{}\n{}\n{}\n", info.thread, dump_there ? 1 : 0,
			                                                            GetCurrentThreadId() != info.thread ? 1 : 0));
		}

		void save_recovery_state() override {}
	};

	// What the child is for: the application's text and some work, and then the crash each mode names. Exits with a
	// code of its own where it did not get as far as the crash.
	int crash_child(const std::string_view mode, const std::string_view folder)
	{
		// No dialog from Windows or the C runtime for a crash that is the point, and abort ends the process without
		// Windows Error Reporting, which the reporter leaves to the C runtime's choice.
		SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
		WerSetFlags(WER_FAULT_REPORTING_NO_UI);
		_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
		static_cast<void>(_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG));
		static_cast<void>(_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_DEBUG));

		core::set_app_name("LibDesktop-Tests");
		core::set_thread_description("crash test main");
		platform::test_app_data_folder = core::folder_path(folder);

		told_events events(platform::test_app_data_folder);
		g_process_events = &events;

		const platform::crash_reporter reporter;
		if (!platform::crash_reporting()) return 90;

		platform::set_crash_report_text(child_text);
		static_cast<void>(platform::add_crash_work(first_work));
		static_cast<void>(platform::add_crash_work(second_work));

		if (mode == "null") fault_at_null();
		else if (mode == "abort") std::abort();
		else if (mode == "invalid-parameter")
		{
			char too_short[4] = {};
			const std::string longer = "longer than the buffer";
			strcpy_s(too_short, sizeof(too_short), longer.c_str());
		}
		else if (mode == "pure-call")
		{
			const defines_the_pure_function object;
			static_cast<void>(object);
		}
		else if (mode == "worker")
		{
			std::thread([]
			{
				core::set_thread_description("crash worker");
				static_cast<void>(platform::add_crash_work(worker_work));
				fault_at_null();
			}).join();
		}
		else if (mode == "stack") overflow_the_stack(0);
		else if (mode == "stack-held")
		{
			std::thread([]
			{
				const platform::thread_init held;
				overflow_the_stack(0);
			}).join();
		}
		else if (mode == "two")
		{
			std::atomic_bool go = false;
			std::vector<std::thread> threads;
			threads.reserve(4);
			for (auto i = 0; i < 4; ++i)
				threads.emplace_back([&go]
				{
					while (!go) std::this_thread::yield();
					fault_at_null();
				});
			go = true;
			for (auto& thread : threads) thread.join();
		}

		return 91;
	}

	// The data folder a test reads the child's reports from, as the child had it, for as long as the test looks.
	struct data_folder_override
	{
		explicit data_folder_override(const core::folder_path folder) { platform::test_app_data_folder = folder; }
		~data_folder_override() { platform::test_app_data_folder = {}; }
		data_folder_override(const data_folder_override&) = delete;
		data_folder_override& operator=(const data_folder_override&) = delete;
	};

	struct child_run
	{
		uint32_t exit_code = 0;
		core::folder_path folder;
		std::vector<core::file_path> reports;
		std::unique_ptr<data_folder_override> data;
	};

	// Runs this program as a child in a mode of its own, and reads what it left in a data folder of its own.
	child_run run_child(const std::string_view mode)
	{
		child_run result;
		result.folder = temps.next_folder("crash-data");

		// A backslash before the closing quote would escape it.
		auto folder = platform::to_file_system_path(result.folder);
		while (!folder.empty() && folder.back() == L'\\') folder.pop_back();

		const auto exe = platform::to_file_system_path(platform::running_app_path());
		auto command = std::format(L"\"{}\" {} {} \"{}\"", exe, core::utf8_to_utf16(child_flag),
		                           core::utf8_to_utf16(mode), folder);
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		const auto started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
		                                    nullptr, nullptr, &startup, &process);
		assert_equal(true, started != FALSE, "the child starts", mode);

		if (started)
		{
			const auto ended = WaitForSingleObject(process.hProcess, 60'000) == WAIT_OBJECT_0;
			assert_equal(true, ended, "the child ends", mode);
			if (!ended)
			{
				TerminateProcess(process.hProcess, 1);
				WaitForSingleObject(process.hProcess, 10'000);
			}

			DWORD exit_code = 0;
			GetExitCodeProcess(process.hProcess, &exit_code);
			result.exit_code = exit_code;
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
		}

		result.data = std::make_unique<data_folder_override>(result.folder);
		result.reports = platform::pending_crash_reports();
		return result;
	}

	std::string stem_name(const std::string_view tail)
	{
		return std::format("{}-crash-{}", core::app_file_stem(), tail);
	}

	// The program's own PDB identity and image key, read from the file as the linker wrote it rather than from memory as
	// the reporter does.
	std::pair<std::string, std::string> identity_of_this_program()
	{
		const auto bytes = read_test_file(platform::running_app_path());
		const auto read = [&bytes]<typename T>(const size_t at, T& value)
		{
			if (at + sizeof(T) > bytes.size()) return false;
			std::memcpy(&value, bytes.data() + at, sizeof(T));
			return true;
		};

		IMAGE_DOS_HEADER dos{};
		IMAGE_NT_HEADERS nt{};
		if (!read(0, dos) || !read(static_cast<size_t>(dos.e_lfanew), nt)) return {};

		const auto image_key = std::format("{:08X}{:x}", nt.FileHeader.TimeDateStamp, nt.OptionalHeader.SizeOfImage);
		const auto& directory = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];

		// The debug directory's place in the file, from the section that holds it.
		const auto sections = static_cast<size_t>(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS, OptionalHeader) +
		                      nt.FileHeader.SizeOfOptionalHeader;
		size_t directory_at = 0;

		for (size_t i = 0; i < nt.FileHeader.NumberOfSections; ++i)
		{
			IMAGE_SECTION_HEADER section{};
			if (!read(sections + i * sizeof(section), section)) return {};
			if (directory.VirtualAddress >= section.VirtualAddress &&
			    directory.VirtualAddress < section.VirtualAddress + section.Misc.VirtualSize)
				directory_at = directory.VirtualAddress - section.VirtualAddress + section.PointerToRawData;
		}

		for (size_t i = 0; directory_at != 0 && i < directory.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++i)
		{
			IMAGE_DEBUG_DIRECTORY entry{};
			if (!read(directory_at + i * sizeof(entry), entry)) break;
			if (entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW) continue;

			char signature[4] = {};
			GUID guid{};
			DWORD age = 0;
			if (!read(entry.PointerToRawData, signature) || std::string_view(signature, 4) != "RSDS" ||
			    !read(entry.PointerToRawData + 4, guid) || !read(entry.PointerToRawData + 20, age))
				break;

			return {std::format("{:08X}{:04X}{:04X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:x}", guid.Data1,
			                    guid.Data2, guid.Data3, guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
			                    guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7], age),
			        image_key};
		}

		return {{}, image_key};
	}

	// What every report the child writes has, whatever the crash: read, whole, with its minidump, and named and timed
	// as it happened.
	std::optional<platform::crash_report> read_the_one_report(const child_run& run, const std::string_view mode)
	{
		assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()), "one report is left", mode);
		if (run.reports.size() != 1) return {};

		auto report = platform::read_crash_report(run.reports[0]);
		assert_equal(true, report.has_value(), "and it is read", mode);
		if (!report) return {};

		assert_equal(true, report->complete, "it is whole", mode);
		assert_equal("LibDesktop-Tests", report->application, "the application's name", mode);
		assert_equal(platform::running_app_path().str(), report->executable, "the program", mode);
		assert_equal(child_text, report->text, "the application's text is kept as it was set", mode);

		const auto day = report->time.date();
		assert_equal(stem_name(std::format("{:04}{:02}{:02}-{:02}{:02}{:02}-{}.txt", day.year, day.month, day.day,
		                                   day.hour, day.minute, day.second, report->process)),
		             run.reports[0].name(), "it is named from the application, the time and the process", mode);

		assert_equal(false, report->dump.is_empty(), "a minidump is beside it", mode);
		const auto dump = report->dump.is_empty() ? std::string{} : read_test_file(report->dump);
		assert_equal(true, dump.starts_with("MDMP"), "and is one", mode);
		return report;
	}

	void should_report_an_access_violation_with_a_minidump_beside_it()
	{
		const auto run = run_child("null");
		assert_equal(access_violation, run.exit_code, "the process ends with the exception, as it would have");

		const auto report = read_the_one_report(run, "null");
		if (!report) return;

		assert_equal(access_violation, static_cast<uint32_t>(report->signal), "it names the exception");
		assert_equal("EXCEPTION_ACCESS_VIOLATION", report->signal_name, "and its name");
		assert_equal(2, report->code, "what the access was");
		assert_equal("write", report->code_name, "and its name");
		assert_equal(static_cast<uint64_t>(0), report->address, "and where it was to");
		assert_equal("crash test main", report->thread_name, "the thread's name");
		assert_equal(static_cast<uint64_t>(2), static_cast<uint64_t>(report->work.size()), "the work in flight");
		if (report->work.size() == 2)
		{
			assert_equal(first_work, report->work[0].text, "the first piece");
			assert_equal(second_work, report->work[1].text, "the second piece");
			assert_equal(report->thread, report->work[0].thread, "is the crashed thread's");
		}

		// A build linked without a PDB has none to name, and the report says so.
		const auto [build_id, image_key] = identity_of_this_program();
		assert_equal(build_id, report->build_id, "the report names the program's PDB, so symbols can be matched");

		const auto text = read_test_file(run.reports[0]);
		assert_equal(true, text.contains(std::format("\nimage-key: {}\n", image_key)), "and the program's image");
		assert_equal(true, text.contains("\nsystem: Windows "), "the system");
		assert_equal(true, text.contains("\nload-base: 0x") && text.contains("\npc: 0x") && text.contains("\nsp: 0x"),
		             "where the program was loaded, and where it crashed");
		assert_equal(true, text.contains("\n-- log\n") && text.ends_with("\n-- end\n"), "the end of the log");
		assert_equal(false, report->shareable.contains("one.jpg"), "the work is not in what is sent on");

		const auto now = core::utc_now();
		const auto seconds = static_cast<int64_t>(core::date_t::intervals_per_second);
		assert_equal(true, std::abs(static_cast<int64_t>(now - report->time)) < 120 * seconds, "it says when");
		assert_equal(true, report->started <= report->time && report->time - report->started < 120 * seconds,
		             "and when the run began");

		const auto told_text = read_test_file(run.folder.combine_file(told_name));
		const auto told = core::split(told_text, false, [](const char c) { return c == '\n'; });
		assert_equal(static_cast<uint64_t>(3), static_cast<uint64_t>(told.size()), "the application is told");
		if (told.size() == 3)
		{
			assert_equal(std::to_string(report->thread), told[0], "which thread crashed");
			assert_equal("1", told[1], "once the minidump is written");
			assert_equal("1", told[2], "on a thread other than the one that crashed");
		}

		const auto dump = report->dump;
		assert_equal(true, platform::remove_crash_report(run.reports[0]), "it is removed once handled");
		assert_equal(false, platform::exists(dump), "with its minidump");
		assert_equal(true, platform::pending_crash_reports().empty(), "and none is left to find");
	}

	void should_report_a_crash_on_a_worker_thread()
	{
		const auto run = run_child("worker");
		assert_equal(access_violation, run.exit_code, "the process ends with the exception");

		const auto report = read_the_one_report(run, "worker");
		if (!report) return;

		assert_equal("crash worker", report->thread_name, "it names the thread that crashed");
		assert_equal(static_cast<uint64_t>(3), static_cast<uint64_t>(report->work.size()), "the work of every thread");
		const auto own = std::ranges::find(report->work, worker_work, &platform::crash_work::text);
		assert_equal(true, own != report->work.end() && own->thread == report->thread,
		             "the crashed thread's work is its own");
		assert_equal(true, std::ranges::count(report->work, report->thread, &platform::crash_work::thread) == 1,
		             "and the rest is another's");
	}

	void should_report_what_the_c_runtime_ends_the_process_for()
	{
		struct fatal
		{
			std::string_view mode;
			uint32_t exception;
			std::string_view name;
			uint32_t exit_code;
		};

		// abort ends the process as the C runtime would have, and the child has it skip Windows Error Reporting; an
		// invalid parameter ends it as the C runtime's own handler does, with a fast fail.
		for (const auto& [mode, exception, name, exit_code] :
		     {fatal{"abort", 0x40000015, "SIGABRT", 3},
		      fatal{"invalid-parameter", 0xC0000417, "STATUS_INVALID_CRUNTIME_PARAMETER", fast_fail},
		      fatal{"pure-call", 0xE0505643, "PURE_VIRTUAL_CALL", 3}})
		{
			const auto run = run_child(mode);
			assert_equal(exit_code, run.exit_code, "the process ends as it would have", mode);

			// A pure virtual call aborts once it is reported, and is not reported again.
			const auto report = read_the_one_report(run, mode);
			if (!report) continue;

			assert_equal(exception, static_cast<uint32_t>(report->signal), "it is named for what ended it", mode);
			assert_equal(name, report->signal_name, "by name", mode);
			assert_equal("crash test main", report->thread_name, "on the thread that found it", mode);
		}
	}

	void should_report_a_stack_overflow_on_every_kind_of_thread()
	{
		for (const auto mode : {"stack", "stack-held"})
		{
			const auto run = run_child(mode);
			assert_equal(stack_overflow, run.exit_code, "the process ends with the overflow", mode);

			const auto report = read_the_one_report(run, mode);
			if (!report) continue;

			assert_equal(stack_overflow, static_cast<uint32_t>(report->signal), "it is named for it", mode);
			assert_equal("EXCEPTION_STACK_OVERFLOW", report->signal_name, "by name", mode);
		}
	}

	void should_write_one_report_when_several_threads_crash_at_once()
	{
		const auto run = run_child("two");
		assert_equal(access_violation, run.exit_code, "the process ends with the exception");
		static_cast<void>(read_the_one_report(run, "two"));
	}

	void should_tidy_the_minidumps_with_the_reports()
	{
		const auto folder = temps.next_folder("crash-tidy");
		const data_folder_override data(folder);
		const auto plant = [&folder](const std::string_view name)
		{
			const auto path = folder.combine_file(name);
			write_test_file(path, name.ends_with(".dmp") ? "MDMP" : "libdesktop crash report 1\n-- end\n");
			return path;
		};
		const auto age = [](const core::file_path path)
		{
			FILETIME now{};
			GetSystemTimeAsFileTime(&now);
			const auto ticks = (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
			platform::set_file_attributes(path, ticks - 3600 * static_cast<uint64_t>(10'000'000));
		};

		for (auto i = 0; i < 17; ++i)
		{
			plant(stem_name(std::format("20260101-0000{:02}-1.txt", i)));
			plant(stem_name(std::format("20260101-0000{:02}-1.dmp", i)));
		}

		const auto orphan = plant(stem_name("20260102-000000-2.dmp"));
		const auto being_written = plant(stem_name("20260102-000001-3.txt.part"));
		const auto beside_it = plant(stem_name("20260102-000001-3.dmp"));
		const auto unfinished = plant(stem_name("20260102-000002-4.dmp.part"));
		const auto unfinished_now = plant(stem_name("20260102-000003-5.dmp.part"));
		age(unfinished);

		{
			const platform::crash_reporter reporter;
			assert_equal(true, platform::crash_reporting(), "a reporter installs");
		}

		const auto pending = platform::pending_crash_reports();
		assert_equal(static_cast<uint64_t>(16), static_cast<uint64_t>(pending.size()), "the newest sixteen are kept");
		assert_equal(false, platform::exists(folder.combine_file(stem_name("20260101-000000-1.dmp"))),
		             "the oldest goes with its minidump");
		const auto newest = platform::read_crash_report(folder.combine_file(stem_name("20260101-000016-1.txt")));
		assert_equal(true, newest && newest->dump == folder.combine_file(stem_name("20260101-000016-1.dmp")),
		             "the newest keep their minidumps");
		assert_equal(true, platform::exists(folder.combine_file(stem_name("20260101-000013-1.dmp"))),
		             "the newest four of them");
		const auto older = platform::read_crash_report(folder.combine_file(stem_name("20260101-000012-1.txt")));
		assert_equal(true, older && older->dump.is_empty(), "and an older report is kept without its minidump");
		assert_equal(false, platform::exists(orphan), "a minidump with no report is removed");
		assert_equal(true, platform::exists(being_written) && platform::exists(beside_it),
		             "one beside a report being written is not");
		assert_equal(false, platform::exists(unfinished), "an unfinished minidump whose writer died is removed");
		assert_equal(true, platform::exists(unfinished_now), "one being written is not");
	}
}

// What a child process of this program does, when it is run with the flag this file's tests start it with.
std::optional<int> run_crash_test_child(const int argc, char* argv[])
{
	if (argc != 4 || std::string_view(argv[1]) != child_flag) return std::nullopt;
	return crash_child(argv[2], argv[3]);
}

void register_crash_tests(test_registry& tests)
{
	tests.add("Should report an access violation with a minidump beside it",
	          should_report_an_access_violation_with_a_minidump_beside_it);
	tests.add("Should report a crash on a worker thread", should_report_a_crash_on_a_worker_thread);
	tests.add("Should report what the C runtime ends the process for",
	          should_report_what_the_c_runtime_ends_the_process_for);
	tests.add("Should report a stack overflow on every kind of thread",
	          should_report_a_stack_overflow_on_every_kind_of_thread);
	tests.add("Should write one report when several threads crash at once",
	          should_write_one_report_when_several_threads_crash_at_once);
	tests.add("Should tidy the minidumps with the reports", should_tidy_the_minidumps_with_the_reports);
}
