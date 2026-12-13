// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Crash reports over POSIX signals: the handler a fatal signal runs, which writes a report into the
// application's data folder with only the calls a signal handler may make, and the stacks that let it run after a
// stack overflow. The text and the work the application keeps for the handler, and the reports a later start finds,
// reads and removes, are crash_reports.cpp's. include/libdesktop/platform/crash.h is the contract, docs/platform.md
// the format.

#include "libdesktop/platform.h"
#include "libdesktop/platform/posix.h"
#include "system.h"
#include "../crash_internal.h"

#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <mutex>

namespace
{
	// SIGTRAP is how AArch64 delivers __builtin_trap, a BRK, and x86 an INT3.
	constexpr std::array fatal_signals{SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGSYS, SIGTRAP};

	// A report is written in a few milliseconds, so ten seconds only ever passes where the handler is stuck.
	constexpr unsigned default_watchdog_seconds = 10;
	// What a thread that faults while another writes its report waits for that report, before it ends the process itself.
	constexpr unsigned wait_for_reporter_ms = 15'000;

	constexpr size_t max_frames = 128;
	constexpr size_t max_status_bytes = 8 * 1024;
	constexpr size_t max_maps_bytes = 1024 * 1024;
	constexpr size_t header_bytes = 6 * 1024;
	constexpr size_t path_bytes = 4096 + 128;
	constexpr size_t stack_bytes = 64 * 1024;

	// Everything the handler reads of its own, in static storage so that it exists before the first fault and needs
	// nothing made by it. The installer fills the fixed parts before the first handler is installed and leaves them
	// alone; what the application keeps for the handler is crash_internal.h's.
	struct handler_state
	{
		size_t prefix_length;
		size_t header_length;
		int64_t started_monotonic;
		struct sigaction previous[fatal_signals.size()];
		std::atomic<uint32_t> reporting_thread;
		std::atomic<int> reporting_signal;
		std::atomic<unsigned> watchdog_seconds;
		void (*in_handler)();
		char prefix[path_bytes];
		char header[header_bytes];
		char part_path[path_bytes];
		char final_path[path_bytes];
	};

	static_assert(std::is_trivially_destructible_v<handler_state>);
	handler_state g;

	std::mutex install_mutex;

	bool installed()
	{
		return platform::detail::crash_shared.reporting.load(std::memory_order_acquire);
	}

	void ignore(const ssize_t)
	{
	}

	uint32_t current_thread()
	{
		return platform::sys::crash_thread_id();
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Writing a report. Everything from here to the end of the handler calls nothing a signal handler may not:
	// no allocation, no locks, no stdio, nothing of C++'s library beyond string_view's reads.
	///////////////////////////////////////////////////////////////////////////////////////////////////

	size_t text_length(const char* text)
	{
		size_t count = 0;
		while (text[count] != 0) ++count;
		return count;
	}

	struct fd_sink
	{
		int fd;

		void operator()(const char* at, size_t left) const
		{
			while (left != 0)
			{
				const auto written = ::write(fd, at, left);

				if (written < 0)
				{
					if (errno == EINTR) continue;
					break;
				}

				at += written;
				left -= static_cast<size_t>(written);
			}
		}
	};

	using report_writer = platform::detail::crash_text_writer<fd_sink>;

	std::string_view signal_name(const int sig)
	{
		switch (sig)
		{
		case SIGSEGV: return "SIGSEGV";
		case SIGBUS: return "SIGBUS";
		case SIGILL: return "SIGILL";
		case SIGFPE: return "SIGFPE";
		case SIGABRT: return "SIGABRT";
		case SIGSYS: return "SIGSYS";
		case SIGTRAP: return "SIGTRAP";
		default: return "unknown";
		}
	}

	// Why the signal was raised, where the code is one of the few that say something a reader would not look up.
	std::string_view code_name(const int sig, const int code)
	{
		switch (code)
		{
		case SI_USER: return "SI_USER";
		case SI_QUEUE: return "SI_QUEUE";
#ifdef SI_TKILL
		case SI_TKILL: return "SI_TKILL";
#endif
#ifdef SI_KERNEL
		case SI_KERNEL: return "SI_KERNEL";
#endif
		default: break;
		}

		switch (sig)
		{
		case SIGSEGV:
			if (code == SEGV_MAPERR) return "SEGV_MAPERR";
			if (code == SEGV_ACCERR) return "SEGV_ACCERR";
			break;
		case SIGBUS:
			if (code == BUS_ADRALN) return "BUS_ADRALN";
			if (code == BUS_ADRERR) return "BUS_ADRERR";
			if (code == BUS_OBJERR) return "BUS_OBJERR";
			break;
		case SIGILL:
			if (code == ILL_ILLOPC) return "ILL_ILLOPC";
			if (code == ILL_ILLOPN) return "ILL_ILLOPN";
			if (code == ILL_ILLADR) return "ILL_ILLADR";
			if (code == ILL_ILLTRP) return "ILL_ILLTRP";
			if (code == ILL_PRVOPC) return "ILL_PRVOPC";
			break;
		case SIGFPE:
			if (code == FPE_INTDIV) return "FPE_INTDIV";
			if (code == FPE_INTOVF) return "FPE_INTOVF";
			if (code == FPE_FLTDIV) return "FPE_FLTDIV";
			if (code == FPE_FLTOVF) return "FPE_FLTOVF";
			if (code == FPE_FLTINV) return "FPE_FLTINV";
			break;
		case SIGSYS:
			// The kernel's SYS_SECCOMP, which not every libc names.
			if (code == 1) return "SYS_SECCOMP";
			break;
		case SIGTRAP:
			if (code == TRAP_BRKPT) return "TRAP_BRKPT";
			if (code == TRAP_TRACE) return "TRAP_TRACE";
			break;
		default: break;
		}

		return {};
	}

	// Whether the signal's address means something: a fault has one, a signal that was sent has not. A trap is left
	// out: x86 reports an INT3 past the instruction, so running it again would carry on, and it is sent again instead.
	bool is_fault(const int sig)
	{
		return sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE;
	}

	struct utc_time
	{
		int year;
		unsigned month, day, hour, minute, second;
	};

	// Civil date from days since 1970, after Howard Hinnant's algorithm: gmtime_r takes a lock.
	utc_time utc_from_seconds(const int64_t seconds)
	{
		auto days = seconds / 86400;
		auto rest = seconds % 86400;

		if (rest < 0)
		{
			rest += 86400;
			--days;
		}

		days += 719468;
		const auto era = (days >= 0 ? days : days - 146096) / 146097;
		const auto day_of_era = static_cast<unsigned>(days - era * 146097);
		const auto year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
		const auto day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
		const auto month_part = (5 * day_of_year + 2) / 153;
		const auto day = day_of_year - (153 * month_part + 2) / 5 + 1;
		const auto month = month_part < 10 ? month_part + 3 : month_part - 9;
		const auto year = static_cast<int64_t>(year_of_era) + era * 400 + (month <= 2 ? 1 : 0);

		return {static_cast<int>(year),
		        month,
		        day,
		        static_cast<unsigned>(rest / 3600),
		        static_cast<unsigned>(rest % 3600 / 60),
		        static_cast<unsigned>(rest % 60)};
	}

	class path_builder
	{
		char* _out;
		size_t _size = 0;

	public:
		explicit path_builder(char* const out) : _out(out) {}

		void put(const char* text, const size_t size)
		{
			std::memcpy(_out + _size, text, size);
			_size += size;
		}

		void put(const std::string_view text) { put(text.data(), text.size()); }

		void digits(unsigned value, const size_t width)
		{
			char text[10];
			for (size_t i = 0; i < width; ++i)
			{
				text[width - 1 - i] = static_cast<char>('0' + value % 10);
				value /= 10;
			}
			put(text, width);
		}

		void decimal(uint64_t value)
		{
			char text[20];
			size_t count = 0;
			do
			{
				text[count++] = static_cast<char>('0' + value % 10);
				value /= 10;
			} while (value != 0);
			while (count != 0) put(&text[--count], 1);
		}

		void end() { _out[_size] = 0; }
	};

	// Where a report is written: the folder and stem as installed, then when it happened and which process. The unfinished
	// file has `.part` after it, and the report appears under its own name once it is whole.
	void make_report_paths(const int64_t now, const uint32_t process)
	{
		const auto time = utc_from_seconds(now);

		for (const auto part : {true, false})
		{
			path_builder path(part ? g.part_path : g.final_path);
			path.put(g.prefix, g.prefix_length);
			path.digits(static_cast<unsigned>(time.year), 4);
			path.digits(time.month, 2);
			path.digits(time.day, 2);
			path.put("-", 1);
			path.digits(time.hour, 2);
			path.digits(time.minute, 2);
			path.digits(time.second, 2);
			path.put("-", 1);
			path.decimal(process);
			path.put(".txt");
			if (part) path.put(".part");
			path.end();
		}
	}

	// Copies a file as it reads, up to a limit, which is how the kernel's own files about the process are read: their
	// size is not known to stat. A file the system does not keep is no file.
	void copy_file(report_writer& out, const char* const path, const size_t limit)
	{
		if (path == nullptr) return;
		const auto fd = ::open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0) return;

		char buffer[2048];
		size_t total = 0;

		while (total < limit)
		{
			const auto count = ::read(fd, buffer, std::min(sizeof(buffer), limit - total));

			if (count < 0 && errno == EINTR) continue;
			if (count <= 0) break;

			out.put(buffer, static_cast<size_t>(count));
			total += static_cast<size_t>(count);
		}

		::close(fd);
		out.line_end();
	}

	void write_report(const int sig, const siginfo_t* const info, void* const context, const uint32_t thread)
	{
		timespec now{};
		timespec uptime{};
		::clock_gettime(CLOCK_REALTIME, &now);
		::clock_gettime(CLOCK_MONOTONIC, &uptime);
		const auto process = static_cast<uint32_t>(::getpid());

		make_report_paths(now.tv_sec, process);
		const auto fd = ::open(g.part_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
		if (fd < 0) return;

		report_writer out(fd_sink{fd});
		out.put(platform::detail::crash_report_title);
		out.put("\n");
		out.put(g.header, g.header_length);
		out.put("process: ");
		out.decimal(process);
		out.put("\ntime: ");
		out.signed_decimal(now.tv_sec);
		out.put("\nuptime: ");
		out.signed_decimal(uptime.tv_sec - g.started_monotonic);
		out.put("\nsignal: ");
		out.decimal(static_cast<uint64_t>(sig));
		out.put(" ");
		out.put(signal_name(sig));
		out.put("\ncode: ");
		out.signed_decimal(info ? info->si_code : 0);

		if (info)
		{
			if (const auto name = code_name(sig, info->si_code); !name.empty())
			{
				out.put(" ");
				out.put(name);
			}

			if (is_fault(sig) && info->si_code > 0)
			{
				out.put("\naddress: 0x");
				out.hex(reinterpret_cast<uintptr_t>(info->si_addr), 16);
			}
		}

		out.put("\nthread: ");
		out.decimal(thread);

		char name[32] = {};
		platform::sys::crash_thread_name(name);
		if (name[0] != 0)
		{
			out.put("\nthread-name: ");
			out.put(name, text_length(name));
		}

		uint64_t pc = 0;
		uint64_t sp = 0;
		if (platform::sys::fault_registers(context, pc, sp))
		{
			out.put("\npc: 0x");
			out.hex(pc, 16);
			out.put("\nsp: 0x");
			out.hex(sp, 16);
		}
		out.put("\n");

		// What the application has said of itself and what it had in flight come before the long parts, so a
		// report that is cut short still has what an application's next start needs of it.
		//
		// Flush every strictly async-signal-safe section before calling glibc backtrace/backtrace_symbols_fd, which
		// are primed at install time and guarded by the SIGALRM watchdog but may still contend on loader locks if the
		// fault occurred inside the dynamic linker.
		out.shared_sections();

		out.put("-- status\n");
		copy_file(out, platform::sys::process_status_file(), max_status_bytes);

		out.put("-- maps\n");
		copy_file(out, platform::sys::memory_map_file(), max_maps_bytes);

		out.line_end();
		out.put("-- backtrace\n");
		out.flush();
		void* frames[max_frames];
		const auto count = ::backtrace(frames, static_cast<int>(max_frames));
		for (int i = 0; i < count; ++i)
		{
			out.put("0x");
			out.hex(reinterpret_cast<uintptr_t>(frames[i]), 16);
			out.put("\n");
		}
		out.flush();
		::backtrace_symbols_fd(frames, count, fd);

		out.put("-- end\n");
		out.flush();
		::close(fd);
		::rename(g.part_path, g.final_path);
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// The handler
	///////////////////////////////////////////////////////////////////////////////////////////////////

	void on_fatal_signal(int sig, siginfo_t* info, void* context);

	void restore_disposition(const int sig)
	{
		struct sigaction action{};
		action.sa_handler = SIG_DFL;

		for (size_t i = 0; i != fatal_signals.size(); ++i)
			if (fatal_signals[i] == sig) action = g.previous[i];

		// Never this handler again: a reporter made over one that never took its handler off has it as its previous.
		if ((action.sa_flags & SA_SIGINFO) != 0 && action.sa_sigaction == on_fatal_signal)
		{
			action = {};
			action.sa_handler = SIG_DFL;
		}

		::sigaction(sig, &action, nullptr);
	}

	// What the process was doing about the signal, once the report is written or given up: the signal is taken as it
	// would have been. A fault comes back by returning, which runs the instruction again with the default disposition,
	// so a core dump has the faulting registers. Any other signal, sent or raised, is sent again, to this thread.
	void leave(const int sig, const siginfo_t* const info)
	{
		restore_disposition(sig);

		if (is_fault(sig) && info != nullptr && info->si_code > 0) return;

		sigset_t set;
		sigemptyset(&set);
		sigaddset(&set, sig);
		::pthread_sigmask(SIG_UNBLOCK, &set, nullptr);
		platform::sys::raise_in_thread(sig);
	}

	// The report's time is up: end the process with the signal it was given, from whichever thread the alarm reached.
	void on_watchdog(int)
	{
		const auto sig = g.reporting_signal.load(std::memory_order_relaxed);
		restore_disposition(sig);

		sigset_t set;
		sigemptyset(&set);
		sigaddset(&set, sig);
		::pthread_sigmask(SIG_UNBLOCK, &set, nullptr);
		platform::sys::raise_in_thread(sig);
		::_exit(128 + sig);
	}

	void arm_watchdog()
	{
		struct sigaction action{};
		action.sa_handler = on_watchdog;
		action.sa_flags = SA_ONSTACK;
		sigemptyset(&action.sa_mask);
		::sigaction(SIGALRM, &action, nullptr);

		const auto seconds = g.watchdog_seconds.load(std::memory_order_relaxed);
		platform::sys::raise_alarm_after(seconds != 0 ? seconds : default_watchdog_seconds);
	}

	void wait_for_reporter()
	{
		const timespec tick{0, 10 * 1000 * 1000};

		for (unsigned waited = 0; waited < wait_for_reporter_ms; waited += 10) ::nanosleep(&tick, nullptr);
	}

	void on_fatal_signal(const int sig, siginfo_t* const info, void* const context)
	{
		const auto saved_errno = errno;
		const auto thread = current_thread();
		uint32_t unclaimed = 0;

		if (!g.reporting_thread.compare_exchange_strong(unclaimed, thread))
		{
			// Another thread is writing its report, and ends the process when it is done; a thread that faulted again
			// in the handler has nothing to wait for.
			if (unclaimed != thread) wait_for_reporter();
			leave(sig, info);
			errno = saved_errno;
			return;
		}

		g.reporting_signal.store(sig, std::memory_order_relaxed);
		arm_watchdog();
		if (g.in_handler != nullptr) g.in_handler();
		write_report(sig, info, context, thread);
		leave(sig, info);
		errno = saved_errno;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Installing it
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// The lines of the report that are the same whatever the fault, as the handler will write them.
	std::string fixed_header()
	{
		const auto identity = platform::sys::program_image();

		utsname system{};
		::uname(&system);

		std::string text;
		text += std::format("application: {}\n", core::app_name());
		text += std::format("executable: {}\n", platform::sys::executable_path());
		text += std::format("kernel: {} {} {}\n", system.sysname, system.release, system.machine);
		text += std::format("build-id: {}\n", identity.build_id.empty() ? "none" : identity.build_id);
		text += std::format("load-base: 0x{:x}\n", identity.base);
		text += std::format("started: {}\n", static_cast<int64_t>(std::time(nullptr)));
		return text;
	}

	// Everything the handler calls, called once here, so that the first call in it binds nothing, loads nothing and
	// asks the loader for nothing.
	void prime_handler()
	{
		void* frames[2];
		const auto count = ::backtrace(frames, 2);
		char scratch[32];

		if (const auto null = ::open("/dev/null", O_WRONLY | O_CLOEXEC); null >= 0)
		{
			::backtrace_symbols_fd(frames, count, null);
			ignore(::write(null, "", 0));
			::close(null);
		}

		if (const auto* const status_file = platform::sys::process_status_file())
		{
			if (const auto status = ::open(status_file, O_RDONLY | O_CLOEXEC); status >= 0)
			{
				// NOLINTNEXTLINE(clang-analyzer-unix.BlockInCriticalSection): the kernel answers at once, lock held
				ignore(::read(status, scratch, sizeof(scratch)));
				::close(status);
			}
		}

		timespec time{};
		::clock_gettime(CLOCK_REALTIME, &time);
		::clock_gettime(CLOCK_MONOTONIC, &time);
		time = {};
		::nanosleep(&time, nullptr);
		platform::sys::crash_thread_name(scratch);
		::getpid();
		current_thread();
		::rename("/nonexistent/libdesktop-crash-prime", "/nonexistent/libdesktop-crash-prime-2");

		sigset_t set;
		sigemptyset(&set);
		::pthread_sigmask(SIG_BLOCK, &set, nullptr);
		struct sigaction query{};
		::sigaction(SIGALRM, nullptr, &query);
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// A thread's stack for the handler
	///////////////////////////////////////////////////////////////////////////////////////////////////

	struct thread_stack
	{
		void* memory = nullptr;
		size_t size = 0;

		~thread_stack()
		{
			if (memory == nullptr) return;

			stack_t disabled{};
			disabled.ss_flags = SS_DISABLE;
			::sigaltstack(&disabled, nullptr);
			::munmap(memory, size);
		}
	};

	thread_local thread_stack own_stack;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The contract
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::crash_reporter::crash_reporter()
{
	std::lock_guard lock(install_mutex);
	if (installed()) return;

	const auto folder = known_path(known_folder::app_data);
	const auto stem = core::app_file_stem();

	if (const auto made = create_folder(folder); made.failed() || !is_writable(folder))
	{
		core::log(__FUNCTION__, std::format("crash reports cannot be written to {}", folder.text()));
		return;
	}

	const auto prefix = std::format("{}/{}-crash-", folder.text(), stem);

	// The longest name the handler makes is the prefix, a date and time, a process and the extensions.
	if (prefix.size() + 64 > path_bytes)
	{
		core::log(__FUNCTION__, "the folder for crash reports has too long a name");
		return;
	}

	detail::tidy_crash_reports(folder, stem);

	auto header = fixed_header();
	if (header.size() > header_bytes) header.resize(header.rfind('\n', header_bytes - 1) + 1);

	std::memcpy(g.prefix, prefix.data(), prefix.size());
	g.prefix_length = prefix.size();
	std::memcpy(g.header, header.data(), header.size());
	g.header_length = header.size();
	timespec started{};
	::clock_gettime(CLOCK_MONOTONIC, &started);
	g.started_monotonic = started.tv_sec;
	g.reporting_thread.store(0);
	prime_handler();

	struct sigaction action{};
	action.sa_sigaction = on_fatal_signal;
	action.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&action.sa_mask);
	for (const auto sig : fatal_signals) sigaddset(&action.sa_mask, sig);

	size_t done = 0;

	for (; done != fatal_signals.size(); ++done)
	{
		if (::sigaction(fatal_signals[done], &action, &g.previous[done]) != 0)
		{
			core::log(__FUNCTION__,
			          std::format("cannot handle signal {}: {}", fatal_signals[done], std::strerror(errno)));
			break;
		}
	}

	if (done != fatal_signals.size())
	{
		for (size_t i = 0; i != done; ++i) ::sigaction(fatal_signals[i], &g.previous[i], nullptr);
		return;
	}

	detail::crash_shared.reporting.store(true, std::memory_order_release);
	_installed = true;
	detail::use_crash_stack();
	core::log(__FUNCTION__, std::format("crash reports are written to {}", folder.text()));
}

platform::crash_reporter::~crash_reporter()
{
	if (!_installed) return;

	std::lock_guard lock(install_mutex);
	detail::crash_shared.reporting.store(false, std::memory_order_release);

	for (size_t i = 0; i != fatal_signals.size(); ++i) ::sigaction(fatal_signals[i], &g.previous[i], nullptr);
}

uint32_t platform::detail::crash_thread_id()
{
	return current_thread();
}

void platform::test_posix_crash_handler(const posix_crash_test_options options)
{
	g.in_handler = options.in_handler;
	g.watchdog_seconds.store(options.watchdog_seconds, std::memory_order_relaxed);
}

void platform::detail::use_crash_stack()
{
	if (!installed() || own_stack.memory != nullptr) return;

	// Another library may have set one aside already, and it is theirs to use and to free.
	stack_t existing{};
	if (::sigaltstack(nullptr, &existing) != 0 || (existing.ss_flags & SS_DISABLE) == 0) return;

	const auto page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
	auto usable = stack_bytes;
#ifdef _SC_SIGSTKSZ
	// A signal frame holds the processor's extended state, which can be the larger part of a small stack.
	if (const auto wanted = ::sysconf(_SC_SIGSTKSZ); wanted > 0) usable += static_cast<size_t>(wanted);
#endif
	usable = (usable + page - 1) / page * page;

	// A page below the stack that nothing may touch, so an overflow in the handler is a fault, not a neighbour's memory.
	constexpr int stack_mmap_flags =
#ifdef MAP_NORESERVE
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
#else
		MAP_PRIVATE | MAP_ANONYMOUS;
#endif
	auto* const memory = ::mmap(nullptr, usable + page, PROT_READ | PROT_WRITE, stack_mmap_flags, -1, 0);

	if (memory == MAP_FAILED)
	{
		core::log_once(__FUNCTION__, std::format("no signal stack for a thread: {}", std::strerror(errno)));
		return;
	}

	::mprotect(memory, page, PROT_NONE);

	stack_t stack{};
	stack.ss_sp = static_cast<char*>(memory) + page;
	stack.ss_size = usable;

	if (::sigaltstack(&stack, nullptr) != 0)
	{
		core::log_once(__FUNCTION__, std::format("no signal stack for a thread: {}", std::strerror(errno)));
		::munmap(memory, usable + page);
		return;
	}

	own_stack.memory = memory;
	own_stack.size = usable + page;
}
