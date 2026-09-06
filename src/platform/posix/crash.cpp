// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Crash reports over POSIX signals: the handler a fatal signal runs, which writes a report into the
// application's data folder with only the calls a signal handler may make; the text and the work the application keeps
// where that handler can read them; the reports a later start finds, reads and removes; and the stacks that let the
// handler run after a stack overflow. include/libdesktop/platform/crash.h is the contract, docs/platform.md the format.

#include "libdesktop/platform.h"
#include "libdesktop/platform/posix.h"
#include "system.h"
#include "../crash_internal.h"

#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>

namespace
{
	constexpr std::string_view report_title = "libdesktop crash report 1";
	// SIGTRAP is how AArch64 delivers __builtin_trap, a BRK, and x86 an INT3.
	constexpr std::array fatal_signals{SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGSYS, SIGTRAP};

	// A report is written in a few milliseconds, so ten seconds only ever passes where the handler is stuck.
	constexpr unsigned default_watchdog_seconds = 10;
	// What a thread that faults while another writes its report waits for that report, before it ends the process itself.
	constexpr unsigned wait_for_reporter_ms = 15'000;
	// A run that crashes at every start must not fill the folder before an application gets to send what it left.
	constexpr size_t max_kept_reports = 16;
	// A writer that died leaves its report unfinished; it is whole to the next start once it has been left this long.
	constexpr time_t stale_part_seconds = 60;

	constexpr size_t max_frames = 128;
	constexpr size_t max_status_bytes = 8 * 1024;
	constexpr size_t max_maps_bytes = 1024 * 1024;
	constexpr size_t log_tail_bytes = 16 * 1024;
	constexpr size_t header_bytes = 6 * 1024;
	constexpr size_t path_bytes = 4096 + 128;
	constexpr size_t max_read_bytes = 2 * 1024 * 1024;
	constexpr size_t stack_bytes = 64 * 1024;

	constexpr size_t work_slots = platform::max_crash_work_items;

	// A work slot's state is its generation over two bits of phase, so an id kept past the work it named cannot end
	// the work that took the slot next, and a reader can tell that the slot changed under it.
	constexpr uint32_t phase_free = 0;
	constexpr uint32_t phase_writing = 1;
	constexpr uint32_t phase_live = 2;
	constexpr uint32_t id_index_bits = 7;
	constexpr uint32_t id_generation_mask = (1u << (32 - id_index_bits)) - 1;
	static_assert(work_slots < (1u << id_index_bits));

	struct work_slot
	{
		std::atomic<uint32_t> state;
		uint32_t thread;
		uint32_t length;
		char text[platform::max_crash_work_text];
	};

	struct text_slot
	{
		std::atomic<uint32_t> sequence;
		uint32_t length;
		char text[platform::max_crash_report_text];
	};

	// Everything the handler reads, in static storage so that it exists before the first fault and needs nothing made
	// by it. The installer fills the fixed parts before the first handler is installed and leaves them alone.
	struct handler_state
	{
		std::atomic<bool> installed;
		size_t prefix_length;
		size_t header_length;
		int64_t started_monotonic;
		struct sigaction previous[fatal_signals.size()];
		std::atomic<uint32_t> reporting_thread;
		std::atomic<int> reporting_signal;
		std::atomic<unsigned> watchdog_seconds;
		void (*in_handler)();
		text_slot application_text;
		work_slot work[work_slots];
		std::atomic<uint64_t> log_written;
		char prefix[path_bytes];
		char header[header_bytes];
		char part_path[path_bytes];
		char final_path[path_bytes];
		char log_ring[log_tail_bytes];
	};

	static_assert(std::is_trivially_destructible_v<handler_state>);
	static_assert(std::atomic<uint32_t>::is_always_lock_free);
	handler_state g;

	std::mutex install_mutex;
	std::mutex text_mutex;
	std::atomic<uint32_t> next_work_slot;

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

	class report_writer
	{
		int _fd;
		size_t _used = 0;
		char _last = '\n';
		char _buffer[4096];

	public:
		explicit report_writer(const int fd) : _fd(fd) {}

		int fd() const { return _fd; }

		void flush()
		{
			const char* at = _buffer;
			auto left = _used;

			while (left != 0)
			{
				const auto written = ::write(_fd, at, left);

				if (written < 0)
				{
					if (errno == EINTR) continue;
					break;
				}

				at += written;
				left -= static_cast<size_t>(written);
			}

			_used = 0;
		}

		void put(const char* data, size_t size)
		{
			if (size != 0) _last = data[size - 1];

			while (size != 0)
			{
				if (_used == sizeof(_buffer)) flush();
				const auto take = std::min(size, sizeof(_buffer) - _used);
				std::memcpy(_buffer + _used, data, take);
				_used += take;
				data += take;
				size -= take;
			}
		}

		void put(const std::string_view text) { put(text.data(), text.size()); }
		void put(const char* text) { put(text, text_length(text)); }

		void decimal(uint64_t value)
		{
			char digits[20];
			size_t count = 0;

			do
			{
				digits[count++] = static_cast<char>('0' + value % 10);
				value /= 10;
			} while (value != 0);

			while (count != 0) put(&digits[--count], 1);
		}

		void signed_decimal(const int64_t value)
		{
			if (value < 0) put("-", 1);
			decimal(value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value));
		}

		void hex(uint64_t value, const size_t min_digits = 1)
		{
			char digits[16];
			size_t count = 0;

			do
			{
				digits[count++] = "0123456789abcdef"[value & 15];
				value >>= 4;
			} while (value != 0 || count < min_digits);

			while (count != 0) put(&digits[--count], 1);
		}

		// Starts what follows on a line of its own.
		void line_end()
		{
			if (_last != '\n') put("\n", 1);
		}
	};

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

	// The application's text as it was set, or what was there when a writer was not in the middle of replacing it.
	size_t read_application_text(char* const out)
	{
		for (auto attempt = 0; attempt < 4; ++attempt)
		{
			const auto before = g.application_text.sequence.load(std::memory_order_acquire);
			if ((before & 1) != 0) continue;

			const auto length = std::min<size_t>(g.application_text.length, platform::max_crash_report_text);
			std::memcpy(out, g.application_text.text, length);
			std::atomic_thread_fence(std::memory_order_acquire);

			if (g.application_text.sequence.load(std::memory_order_relaxed) == before) return length;
		}

		return 0;
	}

	void write_work(report_writer& out)
	{
		char text[platform::max_crash_work_text];

		for (auto& slot : g.work)
		{
			const auto before = slot.state.load(std::memory_order_acquire);
			if ((before & 3) != phase_live) continue;

			const auto thread = slot.thread;
			const auto length = std::min<size_t>(slot.length, sizeof(text));
			std::memcpy(text, slot.text, length);
			std::atomic_thread_fence(std::memory_order_acquire);

			// Taken by other work while it was read: it is not what was in flight.
			if (slot.state.load(std::memory_order_relaxed) != before || length == 0) continue;

			out.line_end();
			out.put("-- work ");
			out.decimal(thread);
			out.put(" ");
			out.decimal(length);
			out.put("\n");
			out.put(text, length);
			out.put("\n");
		}
	}

	// The end of the log, from the first whole line of it.
	void write_log_tail(report_writer& out)
	{
		const auto end = g.log_written.load(std::memory_order_acquire);
		const auto begin = end > log_tail_bytes ? end - log_tail_bytes : 0;
		auto skipping = begin != 0;

		for (auto at = begin; at < end; ++at)
		{
			const auto c = g.log_ring[at % log_tail_bytes];

			if (skipping)
			{
				skipping = c != '\n';
				continue;
			}

			out.put(&c, 1);
		}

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

		report_writer out(fd);
		out.put(report_title);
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
		char text[platform::max_crash_report_text];

		if (const auto length = read_application_text(text); length != 0)
		{
			out.put("-- text ");
			out.decimal(length);
			out.put("\n");
			out.put(text, length);
			out.put("\n");
		}

		write_work(out);

		// Flush every strictly async-signal-safe section before calling glibc backtrace/backtrace_symbols_fd, which
		// are primed at install time and guarded by the SIGALRM watchdog but may still contend on loader locks if the
		// fault occurred inside the dynamic linker.
		out.line_end();
		out.put("-- log\n");
		write_log_tail(out);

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

	bool is_report_name(const std::string_view name, const std::string_view stem)
	{
		return name.starts_with(stem) && name.substr(stem.size()).starts_with("-crash-") && name.ends_with(".txt");
	}

	// Reports whose writers died, and reports beyond the newest few. Both are the next start's to find tidy.
	void tidy_reports(const core::folder_path folder, const std::string_view stem)
	{
		const auto where = platform::to_stream_path(folder);
		std::error_code error;
		std::vector<std::string> names;

		// Listed whole before anything is renamed or removed, which a directory iterator is not to see.
		for (std::filesystem::directory_iterator entry(where, error);
		     !error && entry != std::filesystem::directory_iterator(); entry.increment(error))
		{
			auto name = entry->path().filename().string();
			if (name.starts_with(stem) && name.substr(stem.size()).starts_with("-crash-"))
				names.push_back(std::move(name));
		}

		std::set<std::string> whole;
		const auto now = std::time(nullptr);

		for (const auto& name : names)
		{
			if (name.ends_with(".txt"))
			{
				whole.insert(name);
			}
			else if (name.ends_with(".txt.part"))
			{
				struct stat info{};
				const auto unfinished = (where / name).string();
				if (::stat(unfinished.c_str(), &info) != 0 || now - info.st_mtime < stale_part_seconds) continue;

				const auto adopted_name = name.substr(0, name.size() - std::string_view(".part").size());
				std::error_code renamed;
				std::filesystem::rename(where / name, where / adopted_name, renamed);
				core::log(__FUNCTION__,
				          renamed ? std::format("could not keep the unfinished report {}: {}", name, renamed.message())
				                  : std::format("kept the unfinished report {}", name));
				if (!renamed) whole.insert(adopted_name);
			}
		}

		while (whole.size() > max_kept_reports)
		{
			std::error_code removed;
			std::filesystem::remove(where / *whole.begin(), removed);
			core::log(__FUNCTION__, std::format("{} the oldest crash report {}",
			                                    removed ? "could not remove" : "removed", *whole.begin()));
			whole.erase(whole.begin());
		}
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

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Reading a report
	///////////////////////////////////////////////////////////////////////////////////////////////////

	std::optional<int64_t> parse_integer(const std::string_view text, const int base = 10)
	{
		int64_t value = 0;
		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
		if (error != std::errc{} || end != text.data() + text.size()) return {};
		return value;
	}

	core::date_t date_from_seconds(const int64_t seconds)
	{
		if (seconds <= 0) return {};
		return core::date_t(core::date_t::offset_1970 +
		                    static_cast<uint64_t>(seconds) * core::date_t::intervals_per_second);
	}

	// A line of a maps listing with the path of anything that is not a program or a library left out: the file a
	// decoder had mapped is the user's, and a report goes where the application sends it.
	std::string without_media_paths(const std::string_view line, const std::string_view executable)
	{
		// address perms offset dev inode path: the path starts after the fifth field's blanks.
		size_t at = 0;

		for (auto field = 0; field < 5; ++field)
		{
			at = line.find(' ', at);
			if (at == std::string_view::npos) return std::string(line);
			while (at < line.size() && line[at] == ' ') ++at;
		}

		const auto path = line.substr(at);
		if (path.empty() || path.front() != '/' || path == executable) return std::string(line);

		// A library's name has `.so` in it, followed by its version or nothing.
		const auto name = path.substr(path.rfind('/') + 1);
		const auto so = name.find(".so");
		if (so != std::string_view::npos && (so + 3 == name.size() || name[so + 3] == '.')) return std::string(line);

		return std::string(line.substr(0, at)) + "(file)";
	}

	// The report for a person to read or to send on: without the work the application had in flight, whose paths are
	// the user's, without the paths of mapped files that are not programs, and with the account name left out of every
	// path that is left.
	std::string shareable_text(const std::string_view text, const std::string_view executable)
	{
		std::string result;
		result.reserve(text.size());
		size_t at = 0;
		auto in_maps = false;

		while (at < text.size())
		{
			const auto end = text.find('\n', at);
			const auto line_end = end == std::string_view::npos ? text.size() : end;
			const auto next = end == std::string_view::npos ? text.size() : end + 1;
			const auto line = text.substr(at, line_end - at);

			// The text and the work are as long as their headers say, whatever they hold.
			if (line.starts_with("-- text ") || line.starts_with("-- work "))
			{
				const auto length = parse_integer(line.substr(line.rfind(' ') + 1)).value_or(0);
				const auto content_end = std::min(text.size(),
				                                  next + static_cast<size_t>(std::max<int64_t>(length, 0)) + 1);
				if (line.starts_with("-- text ")) result.append(text.substr(at, content_end - at));
				at = content_end;
				in_maps = false;
				continue;
			}

			if (line.starts_with("-- ")) in_maps = line == "-- maps";

			if (in_maps && !line.starts_with("-- ")) result += without_media_paths(line, executable);
			else result += line;

			if (end != std::string_view::npos) result += '\n';
			at = next;
		}

		return core::scrub_user_identity(result);
	}

	std::optional<platform::crash_report> parse_report(const std::string_view text)
	{
		size_t at = 0;
		const auto next_line = [&]() -> std::optional<std::string_view>
		{
			if (at >= text.size()) return {};
			const auto end = text.find('\n', at);
			const auto line = text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
			at = end == std::string_view::npos ? text.size() : end + 1;
			return line;
		};

		if (next_line() != report_title) return {};

		platform::crash_report report;
		int64_t time = 0;
		int64_t started = 0;

		while (at < text.size() && !text.substr(at).starts_with("-- "))
		{
			const auto line = *next_line();
			const auto colon = line.find(": ");
			if (colon == std::string_view::npos) continue;

			const auto key = line.substr(0, colon);
			const auto value = line.substr(colon + 2);
			const auto first_word = value.substr(0, value.find(' '));
			const auto rest = !value.contains(' ') ? std::string_view{} : value.substr(value.find(' ') + 1);

			if (key == "application") report.application = value;
			else if (key == "executable") report.executable = value;
			else if (key == "build-id") report.build_id = value == "none" ? std::string{} : std::string(value);
			else if (key == "process") report.process = static_cast<uint32_t>(parse_integer(value).value_or(0));
			else if (key == "started") started = parse_integer(value).value_or(0);
			else if (key == "time") time = parse_integer(value).value_or(0);
			else if (key == "thread") report.thread = static_cast<uint32_t>(parse_integer(value).value_or(0));
			else if (key == "thread-name") report.thread_name = value;
			else if (key == "code")
			{
				report.code = static_cast<int>(parse_integer(first_word).value_or(0));
				report.code_name = rest;
			}
			else if (key == "signal")
			{
				report.signal = static_cast<int>(parse_integer(first_word).value_or(0));
				report.signal_name = rest;
			}
			else if (key == "address" && value.starts_with("0x"))
				report.address = static_cast<uint64_t>(parse_integer(value.substr(2), 16).value_or(0));
		}

		report.started = date_from_seconds(started);
		report.time = date_from_seconds(time);

		// The text and the work, which come first of the sections, and are the only ones read. Each is as long as it says,
		// so what is in them cannot be mistaken for the next section.
		while (const auto header = next_line())
		{
			if (!header->starts_with("-- ")) break;

			const auto space = header->find(' ', 3);
			const auto name = header->substr(3, space == std::string_view::npos ? std::string_view::npos : space - 3);
			if (name != "text" && name != "work") break;

			size_t length = 0;
			uint32_t thread = 0;

			if (name == "work")
			{
				const auto second = space == std::string_view::npos ? space : header->find(' ', space + 1);
				if (second == std::string_view::npos) break;
				thread = static_cast<uint32_t>(
					parse_integer(header->substr(space + 1, second - space - 1)).value_or(0));
				length = static_cast<size_t>(
					std::max<int64_t>(parse_integer(header->substr(second + 1)).value_or(0), 0));
			}
			else if (space != std::string_view::npos)
			{
				length = static_cast<size_t>(
					std::max<int64_t>(parse_integer(header->substr(space + 1)).value_or(0), 0));
			}

			// A report that ends in the middle of a section is cut off, and what is left of it is not what was said.
			if (length > text.size() - at) break;

			const auto content = text.substr(at, length);
			at = std::min(text.size(), at + length + 1);

			if (name == "text") report.text = content;
			else report.work.push_back({thread, std::string(content)});
		}

		report.complete = text.ends_with("\n-- end\n");
		return report;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The contract
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::crash_reporter::crash_reporter()
{
	std::lock_guard lock(install_mutex);
	if (g.installed.load(std::memory_order_acquire)) return;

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

	tidy_reports(folder, stem);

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

	g.installed.store(true, std::memory_order_release);
	_installed = true;
	detail::use_crash_stack();
	core::log(__FUNCTION__, std::format("crash reports are written to {}", folder.text()));
}

platform::crash_reporter::~crash_reporter()
{
	if (!_installed) return;

	std::lock_guard lock(install_mutex);
	g.installed.store(false, std::memory_order_release);

	for (size_t i = 0; i != fatal_signals.size(); ++i) ::sigaction(fatal_signals[i], &g.previous[i], nullptr);
}

bool platform::crash_reporting()
{
	return g.installed.load(std::memory_order_acquire);
}

std::vector<core::file_path> platform::pending_crash_reports()
{
	const auto folder = known_path(known_folder::app_data);
	const auto stem = core::app_file_stem();
	std::vector<std::string> names;
	std::error_code error;

	for (std::filesystem::directory_iterator entry(platform::to_stream_path(folder), error);
	     !error && entry != std::filesystem::directory_iterator(); entry.increment(error))
	{
		auto name = entry->path().filename().string();
		if (is_report_name(name, stem)) names.push_back(std::move(name));
	}

	// A folder that is not there yet has no reports.
	if (error && error != std::errc::no_such_file_or_directory)
		core::log(__FUNCTION__, std::format("cannot list {}: {}", folder.text(), error.message()));

	std::ranges::sort(names);
	std::vector<core::file_path> result;
	result.reserve(names.size());
	for (const auto& name : names) result.push_back(folder.combine_file(name));
	return result;
}

std::optional<platform::crash_report> platform::read_crash_report(const core::file_path path)
{
	std::ifstream file(to_stream_path(path), std::ios::binary | std::ios::ate);

	if (!file)
	{
		core::log(__FUNCTION__, std::format("cannot open {}", path.str()));
		return {};
	}

	const auto size = static_cast<size_t>(std::max<std::streamoff>(file.tellg(), 0));

	if (size > max_read_bytes)
	{
		core::log(__FUNCTION__, std::format("{} is too large to be a report", path.str()));
		return {};
	}

	std::string text(size, '\0');
	file.seekg(0);
	file.read(text.data(), static_cast<std::streamsize>(size));
	text.resize(static_cast<size_t>(file.gcount()));

	auto report = parse_report(text);

	if (!report)
	{
		core::log(__FUNCTION__, std::format("{} is not a report", path.str()));
		return {};
	}

	report->path = path;
	report->shareable = shareable_text(text, report->executable);
	return report;
}

bool platform::remove_crash_report(const core::file_path path)
{
	// A report is known by its name, wherever it was kept: the application's own are in its data folder, and it can
	// have copied one elsewhere to read it.
	if (!is_report_name(path.name(), core::app_file_stem())) return false;

	if (::unlink(path.str().c_str()) == 0 || errno == ENOENT) return true;

	core::log(__FUNCTION__, std::format("cannot remove {}: {}", path.str(), std::strerror(errno)));
	return false;
}

void platform::set_crash_report_text(std::string_view text)
{
	if (text.size() > max_crash_report_text)
	{
		// Not in the middle of a character: back to the byte that starts the one that does not fit.
		auto keep = max_crash_report_text;
		while (keep != 0 && (static_cast<unsigned char>(text[keep]) & 0xC0) == 0x80) --keep;
		text = text.substr(0, keep);
	}

	std::lock_guard lock(text_mutex);
	auto& slot = g.application_text;
	const auto before = slot.sequence.load(std::memory_order_relaxed);
	slot.sequence.store(before + 1, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
	slot.length = static_cast<uint32_t>(text.size());
	std::memcpy(slot.text, text.data(), text.size());
	slot.sequence.store(before + 2, std::memory_order_release);
}

platform::crash_work_id platform::add_crash_work(const std::string_view text)
{
	if (text.empty() || text.size() > max_crash_work_text || !g.installed.load(std::memory_order_acquire)) return 0;

	const auto thread = current_thread();
	const auto first = next_work_slot.fetch_add(1, std::memory_order_relaxed);

	for (size_t n = 0; n != work_slots; ++n)
	{
		const auto index = (first + n) % work_slots;
		auto& slot = g.work[index];
		auto before = slot.state.load(std::memory_order_acquire);

		if ((before & 3) != phase_free) continue;
		if (!slot.state.compare_exchange_strong(before, (before & ~3u) | phase_writing, std::memory_order_acq_rel))
			continue;

		slot.thread = thread;
		slot.length = static_cast<uint32_t>(text.size());
		std::memcpy(slot.text, text.data(), text.size());
		slot.state.store((before & ~3u) | phase_live, std::memory_order_release);

		return (((before >> 2) & id_generation_mask) << id_index_bits) | static_cast<uint32_t>(index + 1);
	}

	return 0;
}

void platform::remove_crash_work(const crash_work_id id)
{
	const auto slot_number = id & ((1u << id_index_bits) - 1);
	if (slot_number == 0 || slot_number > work_slots) return;

	auto& slot = g.work[slot_number - 1];
	auto before = slot.state.load(std::memory_order_acquire);

	if ((before & 3) != phase_live || ((before >> 2) & id_generation_mask) != id >> id_index_bits) return;

	// The next work to take the slot has a generation of its own.
	slot.state.compare_exchange_strong(before, (((before >> 2) + 1) << 2) | phase_free, std::memory_order_acq_rel);
}

void platform::test_posix_crash_handler(const posix_crash_test_options options)
{
	g.in_handler = options.in_handler;
	g.watchdog_seconds.store(options.watchdog_seconds, std::memory_order_relaxed);
}

void platform::detail::use_crash_stack()
{
	if (!g.installed.load(std::memory_order_acquire) || own_stack.memory != nullptr) return;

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

void platform::detail::keep_log_tail(std::string_view text)
{
	// Only the end of a line that is longer than the ring is kept, and the count still goes by the whole of it.
	auto position = g.log_written.load(std::memory_order_relaxed);

	if (text.size() > log_tail_bytes)
	{
		position += text.size() - log_tail_bytes;
		text = text.substr(text.size() - log_tail_bytes);
	}

	for (size_t i = 0; i != text.size(); ++i) g.log_ring[(position + i) % log_tail_bytes] = text[i];

	g.log_written.store(position + text.size(), std::memory_order_release);
}
