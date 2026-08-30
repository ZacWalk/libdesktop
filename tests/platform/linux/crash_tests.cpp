// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The crash reports a run that dies of a fatal signal leaves in the application's data folder: what the handler
// writes, checked in child processes that are this program run again, so that the fault is real and the way the process
// ends is the system's; how a start finds, reads, tidies and removes them; what is left out of the copy that is sent on;
// and the table of work the handler reads without a lock.

#include "platform/posix/environment_override.h"
#include "libdesktop/platform/linux.h"
#include "platform/test_support.h"
#include "test.h"

#include <elf.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <thread>

extern char** environ;

namespace
{
	constexpr std::string_view child_flag = "--crash-test";
	constexpr std::string_view child_text = "Version: 1.2.3\nBuild: 456\nReports: 1";
	constexpr std::string_view first_work = "decode\t/photos/one.jpg";
	constexpr std::string_view second_work = "hash\t/photos/two.jpg";
	constexpr std::string_view worker_work = "scan\t/photos/three.jpg";
	constexpr std::string_view mapped_name = "private-photo.jpg";

	// A fault the compiler cannot see through: a null that is only known at run time, written through a volatile.
	[[gnu::noinline]] void fault_at_null()
	{
		volatile int* const target = reinterpret_cast<volatile int*>(static_cast<intptr_t>(std::atoi("0")));
		*target = 1;
	}

	// Grows the stack until there is none, from a depth that never ends before it does.
	[[gnu::noinline]] int overflow_the_stack(const int depth)
	{
		volatile char frame[1024];
		frame[0] = static_cast<char>(depth);
		if (depth < 0) return 0;
		return overflow_the_stack(depth + 1) + frame[0];
	}

	// What a handler does when it never finishes its report.
	void never_finish()
	{
		for (;;) ::pause();
	}

	void keep_a_photo_mapped(const std::string_view folder)
	{
		const std::string path = std::format("{}/{}", folder, mapped_name);
		const auto fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (fd < 0 || ::ftruncate(fd, 4096) != 0) return;
		// NOLINTNEXTLINE(bugprone-unused-return-value): the mapping is left for the report to list
		::mmap(nullptr, 4096, PROT_READ, MAP_SHARED, fd, 0);
		::close(fd);
	}

	// What the child is for: the application's text and some work, and then the fault each mode names. Exits with a
	// code of its own where it did not get as far as the fault.
	int crash_child(const std::string_view mode, const std::string_view data_home)
	{
		// A child that hangs is ended, and the test that waited for it fails; one that crashes leaves no core file, and
		// is not dumpable, which is what stops a system that collects crashes from collecting each of these.
		::alarm(60);
		const rlimit no_core{0, 0};
		::setrlimit(RLIMIT_CORE, &no_core);
		::prctl(PR_SET_DUMPABLE, 0);
		core::set_app_name("LibDesktop-Tests");

		if (mode == "handled")
		{
			struct sigaction theirs{};
			theirs.sa_handler = [](int)
			{
				::_exit(77);
			};
			sigemptyset(&theirs.sa_mask);
			::sigaction(SIGSEGV, &theirs, nullptr);
		}

		const platform::crash_reporter reporter;
		if (mode != "unwritable" && !platform::crash_reporting()) return 90;
		if (mode == "unwritable" && platform::crash_reporting()) return 92;

		platform::set_crash_report_text(child_text);
		static_cast<void>(platform::add_crash_work(first_work));
		static_cast<void>(platform::add_crash_work(second_work));
		keep_a_photo_mapped(data_home);

		if (mode == "null" || mode == "handled" || mode == "unwritable") fault_at_null();
		else if (mode == "abort") std::abort();
		else if (mode == "trap") __builtin_trap();
		else if (mode == "raise") ::raise(SIGSEGV);
		else if (mode == "divide")
		{
#if defined(__x86_64__)
			// Not 1, which the compiler turns into comparisons that never divide.
			volatile int numerator = 7;
			volatile int zero = 0;
			return numerator / zero;
#else
			return 93;
#endif
		}
		else if (mode == "long-text")
		{
			// Cut where a character would be split, so what is kept is the whole of it up to there.
			platform::set_crash_report_text(std::string(platform::max_crash_report_text - 1, 'a') +
			                                "\xc3\xa9 and more");
			fault_at_null();
		}
		else if (mode == "worker")
		{
			std::thread([]
			{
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
		else if (mode == "stack-executor")
		{
			const auto executor = platform::create_serial_executor("crash test");
			executor->post([] { overflow_the_stack(0); });
			::sleep(30);
		}
		else if (mode == "stack-pool")
		{
			platform::run_async([] { overflow_the_stack(0); });
			::sleep(30);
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
		else if (mode == "hang")
		{
			platform::test_linux_crash_handler({.in_handler = never_finish, .watchdog_seconds = 1});
			fault_at_null();
		}

		return 91;
	}

	struct child_run
	{
		int status = 0;
		std::vector<core::file_path> reports;
		core::folder_path home;
		// The child's data folder is this process's own for as long as the run is looked at, which is where its reports are.
		std::unique_ptr<environment_override> data;
	};

	// Runs this program as a child in a mode of its own, and reads what it left in a data folder of its own.
	child_run run_child(const std::string_view mode, const std::string& data_home_override = {})
	{
		child_run result;
		result.home = temps.next_folder("crash-home");
		const std::string home(result.home.text());
		result.data = std::make_unique<environment_override>(
			"XDG_DATA_HOME", (data_home_override.empty() ? home : data_home_override).c_str());

		std::string exe = platform::running_app_path().str();
		std::string flag(child_flag);
		std::string mode_text(mode);
		std::string home_text = home;
		char* const argv[] = {exe.data(), flag.data(), mode_text.data(), home_text.data(), nullptr};
		pid_t child = 0;
		assert_equal(0, ::posix_spawn(&child, exe.c_str(), nullptr, nullptr, argv, environ), "the child starts", mode);
		while (::waitpid(child, &result.status, 0) < 0 && errno == EINTR)
		{
		}

		result.reports = platform::pending_crash_reports();
		return result;
	}

	void assert_ended_by(const child_run& run, const int sig, const std::string_view mode)
	{
		assert_equal(true, WIFSIGNALED(run.status) != 0, "the child was ended by a signal", mode);
		assert_equal(sig, WIFSIGNALED(run.status) ? WTERMSIG(run.status) : 0, "and by the one it was given", mode);
	}

	// The part of a report between a section's heading and the next.
	std::string section_of(const std::string& text, const std::string_view name)
	{
		const auto heading = std::format("\n-- {}\n", name);
		const auto at = text.find(heading);
		if (at == std::string::npos) return {};
		const auto begin = at + heading.size();
		const auto end = text.find("\n-- ", begin == 0 ? 0 : begin - 1);
		return text.substr(begin, end == std::string::npos ? std::string::npos : end + 1 - begin);
	}

	// The program's own GNU build id, read from the file as the linker wrote it rather than from memory as the handler does.
	std::string build_id_of_this_program()
	{
#if defined(__LP64__)
		std::ifstream file("/proc/self/exe", std::ios::binary);
		Elf64_Ehdr header{};
		file.read(reinterpret_cast<char*>(&header), sizeof(header));

		for (unsigned i = 0; file && i < header.e_phnum; ++i)
		{
			Elf64_Phdr program{};
			file.seekg(static_cast<std::streamoff>(header.e_phoff + static_cast<uint64_t>(i) * header.e_phentsize));
			file.read(reinterpret_cast<char*>(&program), sizeof(program));
			if (program.p_type != PT_NOTE) continue;

			std::string notes(program.p_filesz, '\0');
			file.seekg(static_cast<std::streamoff>(program.p_offset));
			file.read(notes.data(), static_cast<std::streamsize>(notes.size()));
			const size_t align = program.p_align >= 8 ? 8 : 4;
			const auto up = [align](const size_t n)
			{
				return (n + align - 1) / align * align;
			};

			for (size_t at = 0; at + sizeof(Elf64_Nhdr) <= notes.size();)
			{
				Elf64_Nhdr note;
				std::memcpy(&note, notes.data() + at, sizeof(note));
				const auto name_at = at + sizeof(note);
				const auto desc_at = name_at + up(note.n_namesz);
				if (desc_at + note.n_descsz > notes.size()) break;

				if (note.n_type == NT_GNU_BUILD_ID)
				{
					std::string id;
					for (size_t b = 0; b < note.n_descsz; ++b)
						id += std::format("{:02x}", static_cast<unsigned char>(notes[desc_at + b]));
					return id;
				}

				at = desc_at + up(note.n_descsz);
			}
		}
#endif
		return {};
	}

	// A report of the application's, in the folder reports go to, with what a start reads of it.
	core::file_path plant_report(const std::string_view name, const std::string_view text)
	{
		const auto folder = platform::known_path(platform::known_folder::app_data);
		platform::create_folder(folder);
		const auto path = folder.combine_file(name);
		write_test_file(path, text);
		return path;
	}

	std::string stem_name(const std::string_view tail)
	{
		return std::format("{}-crash-{}", core::app_file_stem(), tail);
	}

	void should_report_a_fault_and_end_the_process_with_its_signal()
	{
		const auto run = run_child("null");
		assert_ended_by(run, SIGSEGV, "null");
		assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()), "one report is left");
		if (run.reports.empty()) return;

		const auto report = platform::read_crash_report(run.reports[0]);
		assert_equal(true, report.has_value(), "and it is read");
		if (!report) return;

		assert_equal(true, report->complete, "it is whole");
		assert_equal(SIGSEGV, report->signal, "it names the signal");
		assert_equal("SIGSEGV", report->signal_name, "and its name");
		assert_equal(SEGV_MAPERR, report->code, "why it was raised");
		assert_equal("SEGV_MAPERR", report->code_name, "and its name");
		assert_equal(static_cast<uint64_t>(0), report->address, "and where it faulted");
		assert_equal(report->process, report->thread, "the main thread is the process's own");
		assert_equal("LibDesktop-Tests", report->application, "the application's name");
		assert_equal(platform::running_app_path().str(), report->executable, "the program");
		assert_equal(child_text, report->text, "the application's text is kept as it was set");
		assert_equal(static_cast<uint64_t>(2), static_cast<uint64_t>(report->work.size()), "the work in flight");
		if (report->work.size() == 2)
		{
			assert_equal(first_work, report->work[0].text, "the first piece");
			assert_equal(second_work, report->work[1].text, "the second piece");
			assert_equal(report->thread, report->work[0].thread, "is the faulting thread's");
		}

		const auto expected_build_id = build_id_of_this_program();
		assert_equal(false, expected_build_id.empty(), "the test program has a build id to find");
		assert_equal(expected_build_id, report->build_id, "the report carries it, so symbols can be matched");

		const auto now = core::utc_now();
		const auto seconds = static_cast<int64_t>(core::date_t::intervals_per_second);
		assert_equal(true, std::abs(static_cast<int64_t>(now - report->time)) < 120 * seconds, "it says when");
		assert_equal(true, report->started <= report->time && report->time - report->started < 120 * seconds,
		             "and when the run began");

		const auto day = report->time.date();
		assert_equal(run.reports[0].name(),
		             stem_name(std::format("{:04}{:02}{:02}-{:02}{:02}{:02}-{}.txt", day.year, day.month, day.day,
		                                   day.hour, day.minute, day.second, report->process)),
		             "and is named from the application and the time");

		const auto text = read_test_file(run.reports[0]);
		const auto backtrace = section_of(text, "backtrace");
		assert_equal(true, backtrace.find(platform::running_app_path().name()) != std::string::npos,
		             "the backtrace names the program's frames");
		const auto maps = section_of(text, "maps");
		assert_equal(true, maps.find(platform::running_app_path().str()) != std::string::npos,
		             "the memory map names the program, which gives the load base");
		assert_equal(true, maps.find("r-xp") != std::string::npos, "and what is mapped where");
		assert_equal(true, section_of(text, "status").find("VmRSS") != std::string::npos, "the process's status");
		assert_equal(true, text.find("\nload-base: 0x") != std::string::npos, "the load base");
		assert_equal(true, text.find("\npc: 0x") != std::string::npos, "the address the fault was at");

		assert_equal(true, platform::remove_crash_report(run.reports[0]), "it is removed once handled");
		assert_equal(true, platform::pending_crash_reports().empty(), "and none is left to find");
		assert_equal(true, platform::remove_crash_report(run.reports[0]), "removing it again is not a failure");
	}

	void should_report_each_fatal_signal()
	{
		struct fatal
		{
			std::string_view mode;
			int signal;
			std::string_view name;
		};

		// __builtin_trap is a UD2 on x86, an illegal instruction, and a BRK on AArch64, a breakpoint.
#if defined(__aarch64__)
		constexpr fatal trap{"trap", SIGTRAP, "SIGTRAP"};
#else
		constexpr fatal trap{"trap", SIGILL, "SIGILL"};
#endif
		std::vector<fatal> cases = {{"abort", SIGABRT, "SIGABRT"}, trap};
#if defined(__x86_64__)
		cases.push_back({"divide", SIGFPE, "SIGFPE"});
#endif

		for (const auto& [mode, sig, name] : cases)
		{
			const auto run = run_child(mode);
			assert_ended_by(run, sig, mode);
			assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()), "one report is left",
			             mode);
			if (run.reports.empty()) continue;

			const auto report = platform::read_crash_report(run.reports[0]);
			assert_equal(true, report.has_value() && report->complete, "it is whole", mode);
			if (report) assert_equal(name, report->signal_name, "and names the signal", mode);
		}
	}

	void should_report_a_signal_that_was_sent()
	{
		const auto run = run_child("raise");
		assert_ended_by(run, SIGSEGV, "raise");
		assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()), "one report is left");
		if (run.reports.empty()) return;

		const auto report = platform::read_crash_report(run.reports[0]);
		assert_equal(true, report.has_value(), "and it is read");
		if (!report) return;

		assert_equal(SIGSEGV, report->signal, "it names the signal");
		assert_equal(SI_TKILL, report->code, "and that it was sent, not faulted");
		assert_equal(true, read_test_file(run.reports[0]).find("\naddress:") == std::string::npos,
		             "which has no address");
	}

	void should_report_a_fault_on_a_worker_thread()
	{
		const auto run = run_child("worker");
		assert_ended_by(run, SIGSEGV, "worker");
		assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()), "one report is left");
		if (run.reports.empty()) return;

		const auto report = platform::read_crash_report(run.reports[0]);
		assert_equal(true, report.has_value(), "and it is read");
		if (!report) return;

		assert_equal(true, report->thread != report->process, "the worker is not the process's main thread");

		const auto worker = std::ranges::find(report->work, worker_work, &platform::crash_work::text);
		assert_equal(true, worker != report->work.end(), "the work it had open is in the report");
		if (worker != report->work.end()) assert_equal(report->thread, worker->thread, "and is its own");

		const auto other = std::ranges::find(report->work, first_work, &platform::crash_work::text);
		assert_equal(true, other != report->work.end() && other->thread == report->process,
		             "and the main thread's work is the main thread's");
	}

	void should_report_a_stack_overflow_on_every_kind_of_thread()
	{
		for (const auto mode : {"stack", "stack-held", "stack-executor", "stack-pool"})
		{
			const auto run = run_child(mode);
			assert_ended_by(run, SIGSEGV, mode);
			assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()),
			             "a report is left, as the handler ran on a stack of its own", mode);
			if (run.reports.empty()) continue;

			const auto report = platform::read_crash_report(run.reports[0]);
			assert_equal(true, report.has_value() && report->complete, "it is whole", mode);
			if (!report) continue;

			assert_equal(SIGSEGV, report->signal, "and names the signal", mode);
			assert_equal(std::string_view(mode) == "stack", report->thread == report->process,
			             "on the thread that overflowed", mode);
			assert_equal(true, section_of(read_test_file(run.reports[0]), "backtrace").size() > 100,
			             "with the frames that led there", mode);
		}
	}

	void should_write_one_report_when_several_threads_fault_at_once()
	{
		const auto run = run_child("two");
		assert_ended_by(run, SIGSEGV, "two");
		assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()),
		             "the threads that fault while one writes wait for it");
		if (run.reports.empty()) return;

		const auto report = platform::read_crash_report(run.reports[0]);
		assert_equal(true, report.has_value() && report->complete, "and it is whole");
	}

	void should_give_the_previous_handler_the_signal_once_the_report_is_written()
	{
		const auto run = run_child("handled");
		assert_equal(true, WIFEXITED(run.status) != 0, "the child was not ended by the signal");
		assert_equal(77, WIFEXITED(run.status) ? WEXITSTATUS(run.status) : -1,
		             "but by the handler that was there before, which still ran");
		assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()), "after the report");
	}

	void should_end_the_process_with_its_signal_when_the_report_takes_too_long()
	{
		const auto started = std::chrono::steady_clock::now();
		const auto run = run_child("hang");
		assert_ended_by(run, SIGSEGV, "hang");
		assert_equal(true, std::chrono::steady_clock::now() - started < std::chrono::seconds(30),
		             "within the time the report is given, not the child's own alarm");
		assert_equal(true, run.reports.empty(), "with no report, as none was written");
	}

	void should_install_nothing_where_reports_cannot_be_written()
	{
		const auto run = run_child("unwritable", "/proc/libdesktop-crash-test");
		assert_ended_by(run, SIGSEGV, "unwritable");
		assert_equal(true, run.reports.empty(), "no report is left, and none is claimed");
	}

	void should_keep_the_whole_of_a_character_when_the_text_is_cut()
	{
		const auto run = run_child("long-text");
		assert_ended_by(run, SIGSEGV, "long-text");
		assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()), "one report is left");
		if (run.reports.empty()) return;

		const auto report = platform::read_crash_report(run.reports[0]);
		assert_equal(true, report.has_value(), "and it is read");
		if (report)
			assert_equal(std::string(platform::max_crash_report_text - 1, 'a'), report->text,
			             "the text is cut before the character that would be split");
	}

	void should_leave_what_is_the_users_out_of_what_is_sent_on()
	{
		const auto run = run_child("null");
		assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(run.reports.size()), "one report is left");
		if (run.reports.empty()) return;

		const auto raw = read_test_file(run.reports[0]);
		assert_equal(true,
		             raw.find("-- work ") != std::string::npos && raw.find("/photos/one.jpg") != std::string::npos,
		             "the report on the machine holds the work");
		assert_equal(true, raw.find(mapped_name) != std::string::npos, "and the files that were mapped");

		const auto report = platform::read_crash_report(run.reports[0]);
		assert_equal(true, report.has_value(), "it is read");
		if (!report) return;

		const auto& shared = report->shareable;
		assert_equal(true,
		             shared.find("-- text ") != std::string::npos && shared.find("Reports: 1") != std::string::npos,
		             "what is sent on keeps the application's text");
		assert_equal(true,
		             shared.find("-- backtrace") != std::string::npos && shared.find("-- maps") != std::string::npos,
		             "and the parts a person reads");
		assert_equal(true, shared.find("-- work") == std::string::npos && shared.find("/photos/") == std::string::npos,
		             "but not the work, whose paths are the user's");
		assert_equal(true, shared.find(mapped_name) == std::string::npos, "nor the files that were mapped");
		assert_equal(true, shared.find("(file)") != std::string::npos, "which are left as files");
		assert_equal(true, shared.find(platform::running_app_path().name()) != std::string::npos,
		             "the program is still named, as it is where its symbols are found");

		// Wherever the program lives, the account that owns its folder is not named in what is sent on.
		const auto home = std::string(platform::known_path(platform::known_folder::home).text());
		const auto account = home.substr(home.rfind('/') + 1);
		assert_equal(true, home.starts_with("/home/") ? shared.find(home) == std::string::npos : true,
		             "the account's folder is left out of every path", account);
	}

	void should_read_only_what_a_report_gives()
	{
		const auto home = temps.next_folder("crash-read");
		const environment_override data("XDG_DATA_HOME", std::string(home.text()).c_str());

		assert_equal(true,
		             !platform::read_crash_report(plant_report(stem_name("20260101-000000-1.txt"), "not a report\n")),
		             "a file that is not a report is not read");
		assert_equal(true,
		             !platform::read_crash_report(
						 platform::known_path(platform::known_folder::app_data).combine_file("absent.txt")),
		             "and neither is one that is not there");

		const auto cut_off =
			plant_report(stem_name("20260101-000001-1.txt"),
		                 "libdesktop crash report 1\nsignal: 11 SIGSEGV\nthread: 7\n-- text 9\nVersion 1\n"
		                 "-- work 7 12\nopen\t/a/b.jpg\n-- work 7 500\nhalf of it");
		const auto report = platform::read_crash_report(cut_off);
		assert_equal(true, report.has_value(), "a report that was cut off is read as far as it goes");
		if (report)
		{
			assert_equal(false, report->complete, "and is not whole");
			assert_equal(SIGSEGV, report->signal, "what was written is kept");
			assert_equal(static_cast<uint64_t>(7), static_cast<uint64_t>(report->thread), "the thread");
			assert_equal("Version 1", report->text, "the text");
			assert_equal(static_cast<uint64_t>(1), static_cast<uint64_t>(report->work.size()),
			             "and the work that was whole, but not the work that was cut");
			assert_equal(true, report->shareable.find("/a/b.jpg") == std::string::npos,
			             "whichever it was, it is not sent on");
		}

		for (const auto* const hostile :
		     {"libdesktop crash report 1\n-- text -5\nabc\n-- work 1 99999999999999999999\nx\n",
		      "libdesktop crash report 1\n-- work\n-- text\n-- work 1\n-- work a b\n",
		      "libdesktop crash report 1\nsignal: x\naddress: 0x\ncode: \nthread: -3\n:\n"})
		{
			const auto path = plant_report(stem_name("20260101-000002-1.txt"), hostile);
			assert_equal(true, platform::read_crash_report(path).has_value(), "a report with nonsense in it is read",
			             hostile);
		}
	}

	void should_tidy_the_reports_a_run_left()
	{
		const auto home = temps.next_folder("crash-tidy");
		const environment_override data("XDG_DATA_HOME", std::string(home.text()).c_str());
		const auto folder = platform::known_path(platform::known_folder::app_data);

		for (auto i = 0; i < 20; ++i)
			plant_report(stem_name(std::format("20260101-0000{:02}-1.txt", i)), "libdesktop crash report 1\n-- end\n");

		// One whose writer died a long time ago, and one that is being written now.
		const auto abandoned = folder.combine_file(stem_name("20260102-000000-2.txt.part"));
		const auto writing = folder.combine_file(stem_name("20260102-000001-3.txt.part"));
		write_test_file(abandoned, "libdesktop crash report 1\nsignal: 11 SIGSEGV\n");
		write_test_file(writing, "libdesktop crash report 1\nsignal: 11 SIGSEGV\n");
		const timespec old[2] = {{::time(nullptr) - 3600, 0}, {::time(nullptr) - 3600, 0}};
		assert_equal(0, ::utimensat(AT_FDCWD, abandoned.str().c_str(), old, 0), "the abandoned report is old");

		plant_report("unrelated.txt", "x");
		plant_report("other-crash-20260101-000000-1.txt", "libdesktop crash report 1\n");

		{
			const platform::crash_reporter reporter;
			assert_equal(true, platform::crash_reporting(), "a reporter installs");
		}

		const auto pending = platform::pending_crash_reports();
		assert_equal(static_cast<uint64_t>(16), static_cast<uint64_t>(pending.size()),
		             "only the newest sixteen are kept, whole ones and the adopted one alike");
		assert_equal(true,
		             pending.size() == 16 && pending.back() == folder.combine_file(stem_name("20260102-000000-2.txt")),
		             "the report of the writer that died is whole to the next start");
		assert_equal(true, pending.size() == 16 && pending.front().name() == stem_name("20260101-000005-1.txt"),
		             "the oldest are dropped");
		assert_equal(true, platform::exists(writing), "a report being written is left alone");
		assert_equal(true,
		             platform::exists(folder.combine_file("unrelated.txt")) &&
		                 platform::exists(folder.combine_file("other-crash-20260101-000000-1.txt")),
		             "as is whatever is not the application's report");

		assert_equal(true, std::ranges::is_sorted(pending, {}, [](const core::file_path& p) { return p.str(); }),
		             "they come oldest first");
	}

	void should_remove_only_the_reports_of_the_application()
	{
		const auto home = temps.next_folder("crash-remove");
		const environment_override data("XDG_DATA_HOME", std::string(home.text()).c_str());

		const auto report = plant_report(stem_name("20260101-000000-1.txt"), "libdesktop crash report 1\n");
		const auto other = plant_report("diffractor-files-that-crash.txt", "x");
		const auto foreign = plant_report("other-crash-20260101-000000-1.txt", "x");
		const auto copy = temps.folder().combine_file(stem_name("20260101-000000-2.txt"));
		write_test_file(copy, "x");

		assert_equal(false, platform::remove_crash_report(other),
		             "a file that is not named as a report is not removed");
		assert_equal(false, platform::remove_crash_report(foreign), "nor is another application's");
		assert_equal(true, platform::exists(other) && platform::exists(foreign), "they are both still there");

		assert_equal(true, platform::remove_crash_report(report), "a report is removed");
		assert_equal(false, platform::exists(report), "and gone");
		assert_equal(true, platform::remove_crash_report(copy), "and one that was copied elsewhere to be read is too");
		assert_equal(false, platform::exists(copy), "so that it is");
	}

	void should_keep_work_where_the_handler_can_read_it()
	{
		assert_equal(static_cast<uint32_t>(0), platform::add_crash_work("decode\t/a.jpg"),
		             "nothing is kept where no reporter is installed");
		platform::remove_crash_work(0);

		const auto home = temps.next_folder("crash-work");
		const environment_override data("XDG_DATA_HOME", std::string(home.text()).c_str());
		const platform::crash_reporter reporter;
		assert_equal(true, platform::crash_reporting(), "a reporter installs");

		{
			const platform::crash_reporter second;
			assert_equal(true, platform::crash_reporting(), "a second does nothing");
		}
		assert_equal(true, platform::crash_reporting(), "and takes nothing away when it goes");

		assert_equal(static_cast<uint32_t>(0), platform::add_crash_work(""), "empty work is not kept");
		assert_equal(static_cast<uint32_t>(0),
		             platform::add_crash_work(std::string(platform::max_crash_work_text + 1, 'x')),
		             "nor work that is too long");
		const auto longest = platform::add_crash_work(std::string(platform::max_crash_work_text, 'x'));
		assert_equal(true, longest != 0, "the longest there is room for is");
		platform::remove_crash_work(longest);

		std::vector<platform::crash_work_id> ids;
		for (size_t i = 0; i < platform::max_crash_work_items; ++i)
		{
			ids.push_back(platform::add_crash_work(std::format("work {}", i)));
			assert_equal(true, ids.back() != 0, "work is kept while there is room", std::to_string(i));
		}

		assert_equal(static_cast<uint32_t>(0), platform::add_crash_work("one too many"), "and not once there is not");
		assert_equal(true, std::ranges::all_of(ids, [&](const auto id) { return std::ranges::count(ids, id) == 1; }),
		             "every piece has an id of its own");

		platform::remove_crash_work(ids[10]);
		const auto reused = platform::add_crash_work("in the slot that was freed");
		assert_equal(true, reused != 0 && reused != ids[10], "a slot that is freed is used again, by an id of its own");

		// The id of work that has ended must not end the work that took its place.
		platform::remove_crash_work(ids[10]);
		assert_equal(static_cast<uint32_t>(0), platform::add_crash_work("still too many"),
		             "an id kept past its work ends nothing");

		platform::remove_crash_work(reused);
		platform::remove_crash_work(reused);
		const auto after = platform::add_crash_work("room for one");
		assert_equal(true, after != 0, "ending work frees its place");
		assert_equal(static_cast<uint32_t>(0), platform::add_crash_work("and only one"),
		             "and ending it twice frees one place, not two");

		for (const auto id : ids) platform::remove_crash_work(id);
		platform::remove_crash_work(after);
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
	tests.add("Should report a fault and end the process with its signal",
	          should_report_a_fault_and_end_the_process_with_its_signal);
	tests.add("Should report each fatal signal", should_report_each_fatal_signal);
	tests.add("Should report a signal that was sent", should_report_a_signal_that_was_sent);
	tests.add("Should report a fault on a worker thread", should_report_a_fault_on_a_worker_thread);
	tests.add("Should report a stack overflow on every kind of thread",
	          should_report_a_stack_overflow_on_every_kind_of_thread);
	tests.add("Should write one report when several threads fault at once",
	          should_write_one_report_when_several_threads_fault_at_once);
	tests.add("Should give the previous handler the signal once the report is written",
	          should_give_the_previous_handler_the_signal_once_the_report_is_written);
	tests.add("Should end the process with its signal when the report takes too long",
	          should_end_the_process_with_its_signal_when_the_report_takes_too_long);
	tests.add("Should install nothing where reports cannot be written",
	          should_install_nothing_where_reports_cannot_be_written);
	tests.add("Should keep the whole of a character when the text is cut",
	          should_keep_the_whole_of_a_character_when_the_text_is_cut);
	tests.add("Should leave what is the user's out of what is sent on",
	          should_leave_what_is_the_users_out_of_what_is_sent_on);
	tests.add("Should read only what a report gives", should_read_only_what_a_report_gives);
	tests.add("Should tidy the reports a run left", should_tidy_the_reports_a_run_left);
	tests.add("Should remove only the reports of the application", should_remove_only_the_reports_of_the_application);
	tests.add("Should keep work where the handler can read it", should_keep_work_where_the_handler_can_read_it);
}
