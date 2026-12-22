// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the POSIX crash handler (crash.h). A fatal signal - a fault, an abort or a trap - is handed to the reporter
// thread install started, which writes the report and then tells the application, while the thread that took the signal
// waits for the report, twenty seconds at most, and then gives the signal to the handler set before install (pass_on), or,
// with none, ends the process with the signal as it would have ended it. Where
// no reporter could be started, the handler writes the report itself and does not tell the application: a callback may take
// locks the faulting thread holds. A notify-only reporter writes no report, and tells the application all the same. The
// handler allocates nothing and writes with the calls a signal handler may make, but for the walk of the stack, which is
// glibc's or Apple's backtrace, its unwinder loaded at install and a fault in it caught (walk_guarded); the reporter names
// each frame's module from the memory map.

#include "app_posix.h"
#include "../crash_internal.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"

#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h> // sigsetjmp: a fault in the walk of the stack ends the walk, not the process (walk_guarded)
#include <signal.h>
#include <stdio.h> // rename, which takes no output: the report is moved into its name
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__GLIBC__) || defined(__APPLE__)
#include <execinfo.h>
#endif

enum
{
	SYS_CRASH_POSIX_WAIT_MS = 20000,
	SYS_CRASH_POSIX_TICK_MS = 10,
	SYS_CRASH_POSIX_TICK_NS = 10000000,
	SYS_CRASH_POSIX_SIGNALS = 6,
	SYS_CRASH_POSIX_PATH_BYTES = 8192,
	SYS_CRASH_POSIX_STACK_BYTES = 64 * 1024,
	SYS_CRASH_POSIX_STATUS_LIMIT = 8 * 1024,
	SYS_CRASH_POSIX_MAPS_LIMIT = 1024 * 1024,
	SYS_CRASH_POSIX_MODULE_BYTES = 64,
	SYS_CRASH_POSIX_WAKE = 'r',
	SYS_CRASH_POSIX_STOP = 's'
};

// 100 ns intervals from 1601 to 1970.
static const int64_t SYS_CRASH_POSIX_UNIX_EPOCH_TICKS = INT64_C(116444736000000000);

// The fault the handler records for the reporter: what the signal said, and where the thread was.
typedef struct crash_posix_fault
{
	int signal_number;
	int signal_code;
	bool has_address;
	uint64_t address;
	bool has_registers;
	uint64_t pc;
	uint64_t sp;
	uint64_t thread;
	uint64_t frames[SYS_CRASH_FRAMES]; // the thread's stack, from the fault outward
	size_t frame_count;
} crash_posix_fault;

// The walk of the stack the handler makes under a guard (walk_guarded). What the walk sets and reads after a jump out of it
// is here, not in locals, which the jump would leave indeterminate.
typedef struct crash_posix_walk
{
	sigjmp_buf escape;              // where a fault in the walk returns to
	uintptr_t thread;               // the thread walking, whose fault returns to escape; 0 while none is
	void* context;                  // the signal's context, whose registers the walk starts from
	bool from_caller;               // the walk starts at the fault's caller, the function that faulted taken for a leaf
	uint32_t rewound;               // 1 while the context holds the caller's registers in place of the fault's
	uint64_t caller_pc;             // where the walk from the caller starts
	void* frames[SYS_CRASH_FRAMES]; // what the walk reached, zeroed before it: a fault keeps those written before it
} crash_posix_walk;

// Everything the reporter and the handler share. It is static, so the handler needs nothing made before it.
typedef struct crash_posix_state
{
	bool installed;        // the handlers are set; install and uninstall alone change it
	bool reporter_started; // the reporter thread is running and reads the wake pipe
	int wake[2];           // the pipe a fault writes to wake the reporter (wake[0] reads, wake[1] writes)
	sys_thread reporter;
	uintptr_t reporter_thread; // the reporter's own thread id, so that a fault in the reporter is not waited for
	uintptr_t claim;           // the thread whose fault is being reported; 0 while none is
	uint32_t finished;         // 1 once the claimed report is written
	uint64_t started_ns;       // the monotonic instant install ran
	struct sigaction previous[SYS_CRASH_POSIX_SIGNALS];
	uint8_t prefix[SYS_CRASH_POSIX_PATH_BYTES]; // the folder, the stem and "-crash-", built at install
	size_t prefix_len;
	uint8_t part_path[SYS_CRASH_POSIX_PATH_BYTES];
	uint8_t final_path[SYS_CRASH_POSIX_PATH_BYTES];
	size_t final_len;
	crash_posix_fault fault;
	sigset_t fatal; // crash_signals, which the handler blocks and its walk of the stack unblocks
	crash_posix_walk walk;
	_Alignas(
		16) uint8_t stack[SYS_CRASH_POSIX_STACK_BYTES]; // the handler's stack, for a fault that overflowed the thread's
} crash_posix_state;

static crash_posix_state crash;

// Fatal signals the report covers, as Windows covers its unhandled exceptions, abort and the C runtime's fatal calls.
// SIGTRAP is how AArch64 delivers __builtin_trap and x86 an INT3.
static const int crash_signals[SYS_CRASH_POSIX_SIGNALS] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP};

// A report's file descriptor, as the writer's sink: a failed write is kept for the report to check.
typedef struct crash_fd_sink
{
	int fd;
	bool failed;
} crash_fd_sink;

// The civil date and time of a count of UTC seconds since 1970, after Howard Hinnant's algorithm: gmtime_r takes a lock.
typedef struct crash_civil
{
	int64_t year;
	uint32_t month;
	uint32_t day;
	uint32_t hour;
	uint32_t minute;
	uint32_t second;
} crash_civil;

static bool is_fault(int sig)
{
	return sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE;
}

static const char* signal_name(int sig)
{
	switch (sig)
	{
	case SIGSEGV: return "SIGSEGV";
	case SIGBUS: return "SIGBUS";
	case SIGILL: return "SIGILL";
	case SIGFPE: return "SIGFPE";
	case SIGABRT: return "SIGABRT";
	case SIGTRAP: return "SIGTRAP";
	default: return "unknown";
	}
}

// Why the signal was raised, where the code says something a reader would not look up; "" where it does not.
static const char* code_name(int sig, int code)
{
	if (code == SI_USER)
	{
		return "SI_USER";
	}
	if (code == SI_QUEUE)
	{
		return "SI_QUEUE";
	}
	switch (sig)
	{
	case SIGSEGV:
		if (code == SEGV_MAPERR)
		{
			return "SEGV_MAPERR";
		}
		if (code == SEGV_ACCERR)
		{
			return "SEGV_ACCERR";
		}
		break;
	case SIGBUS:
		if (code == BUS_ADRALN)
		{
			return "BUS_ADRALN";
		}
		if (code == BUS_ADRERR)
		{
			return "BUS_ADRERR";
		}
		if (code == BUS_OBJERR)
		{
			return "BUS_OBJERR";
		}
		break;
	case SIGILL:
		if (code == ILL_ILLOPC)
		{
			return "ILL_ILLOPC";
		}
		if (code == ILL_ILLOPN)
		{
			return "ILL_ILLOPN";
		}
		if (code == ILL_ILLADR)
		{
			return "ILL_ILLADR";
		}
		if (code == ILL_ILLTRP)
		{
			return "ILL_ILLTRP";
		}
		if (code == ILL_PRVOPC)
		{
			return "ILL_PRVOPC";
		}
		break;
	case SIGFPE:
		if (code == FPE_INTDIV)
		{
			return "FPE_INTDIV";
		}
		if (code == FPE_INTOVF)
		{
			return "FPE_INTOVF";
		}
		if (code == FPE_FLTDIV)
		{
			return "FPE_FLTDIV";
		}
		if (code == FPE_FLTOVF)
		{
			return "FPE_FLTOVF";
		}
		if (code == FPE_FLTINV)
		{
			return "FPE_FLTINV";
		}
		break;
	case SIGTRAP:
		if (code == TRAP_BRKPT)
		{
			return "TRAP_BRKPT";
		}
		break;
	default: break;
	}
	return "";
}

static void fd_sink(void* ctx, const dd_view_u8 bytes)
{
	crash_fd_sink* sink = (crash_fd_sink*)ctx;
	const uint8_t* data = bytes.p;
	size_t len = bytes.len;
	while (len != 0 && !sink->failed)
	{
		const ssize_t wrote = write(sink->fd, data, len);
		if (wrote < 0 && errno == EINTR)
		{
			continue;
		}
		if (wrote <= 0)
		{
			sink->failed = true;
			return;
		}
		data += wrote;
		len -= (size_t)wrote;
	}
}

static crash_civil civil_from_seconds(int64_t seconds)
{
	crash_civil c;
	int64_t days = seconds / 86400;
	int64_t rest = seconds % 86400;
	if (rest < 0)
	{
		rest += 86400;
		days -= 1;
	}
	days += 719468;
	const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
	const int64_t day_of_era = days - era * 146097;
	const int64_t year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
	const int64_t day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
	const int64_t month_part = (5 * day_of_year + 2) / 153;
	c.day = (uint32_t)(day_of_year - (153 * month_part + 2) / 5 + 1);
	c.month = (uint32_t)(month_part < 10 ? month_part + 3 : month_part - 9);
	c.year = year_of_era + era * 400 + (c.month <= 2 ? 1 : 0);
	c.hour = (uint32_t)(rest / 3600);
	c.minute = (uint32_t)(rest % 3600 / 60);
	c.second = (uint32_t)(rest % 60);
	return c;
}

// Adds value to b as exactly width decimal digits, its low digits when it has more.
static void add_digits(ld_string_buf* b, uint64_t value, size_t width)
{
	uint8_t digits[20];
	for (size_t i = width; i-- > 0;)
	{
		digits[i] = (uint8_t)('0' + value % 10);
		value /= 10;
	}
	ld_string_buf_add(b, ld_string_make(digits, width));
}

// Names the report <prefix><YYYYMMDD-HHMMSS>-<process>.txt, with .part after the .txt while it is written. The stamp is UTC,
// as Windows names its reports.
static bool name_report(int64_t unix_seconds, uint32_t process)
{
	const crash_civil c = civil_from_seconds(unix_seconds);
	uint8_t stamp_text[64];
	ld_string_buf stamp = ld_string_buf_make((dd_slice_u8){stamp_text, sizeof stamp_text});
	add_digits(&stamp, c.year < 0 ? 0 : (uint64_t)c.year, 4);
	add_digits(&stamp, c.month, 2);
	add_digits(&stamp, c.day, 2);
	ld_string_buf_add(&stamp, dd_string_cstr("-"));
	add_digits(&stamp, c.hour, 2);
	add_digits(&stamp, c.minute, 2);
	add_digits(&stamp, c.second, 2);
	ld_string_buf_add(&stamp, dd_string_cstr("-"));
	ld_string_buf_add_u64(&stamp, process);

	ld_string_buf part = ld_string_buf_make((dd_slice_u8){crash.part_path, sizeof crash.part_path});
	ld_string_buf whole = ld_string_buf_make((dd_slice_u8){crash.final_path, sizeof crash.final_path});
	ld_string_buf_add(&part, ld_string_make(crash.prefix, crash.prefix_len));
	ld_string_buf_add(&part, ld_string_buf_text(&stamp));
	ld_string_buf_add(&part, dd_string_cstr(".txt.part"));
	ld_string_buf_add(&whole, ld_string_make(crash.prefix, crash.prefix_len));
	ld_string_buf_add(&whole, ld_string_buf_text(&stamp));
	ld_string_buf_add(&whole, dd_string_cstr(".txt"));
	crash.final_len = whole.len;
	return !stamp.truncated && !part.truncated && !whole.truncated;
}

// Copies a file of the process's into the report, as far as limit bytes go, and ends the line the copy leaves open.
static void copy_file(sys_crash_writer* w, const char* path, size_t limit)
{
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
	{
		return;
	}

	uint8_t buffer[2048];
	size_t total = 0;
	while (total < limit)
	{
		const size_t want = limit - total < sizeof buffer ? limit - total : sizeof buffer;
		const ssize_t got = read(fd, buffer, want);
		if (got < 0 && errno == EINTR)
		{
			continue;
		}
		if (got <= 0)
		{
			break;
		}
		sys_crash_writer_put(w, (dd_view_u8){buffer, (size_t)got});
		total += (size_t)got;
	}
	(void)close(fd);
	sys_crash_writer_line_end(w);
}

// Where a frame is: the base of the module that holds it, and the last part of the module's file name.
typedef struct crash_posix_place
{
	bool placed;
	uint64_t base;
	size_t name_len;
	uint8_t name[SYS_CRASH_POSIX_MODULE_BYTES];
} crash_posix_place;

// A line of the memory map as it is read - "start-end perms offset dev inode path" - and the module the lines belong to:
// a file mapped from its start begins one, and the file's later mappings are in it.
typedef struct crash_posix_maps
{
	uint64_t value[6]; // start, end, the permissions (not kept), offset, device and inode
	size_t field;      // the field the line's next byte is part of; 6 is the path
	bool between;      // the last byte ended a field
	bool has_path;
	bool name_cut; // the name's last part was longer than the room for it
	size_t name_len;
	uint8_t name[SYS_CRASH_POSIX_MODULE_BYTES];
	bool has_module;
	uint64_t module_base;
	uint64_t module_device;
	uint64_t module_inode;
} crash_posix_maps;

static int hex_digit(uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

// The end of a line of the map: the frames in its range are placed in the module it belongs to.
static void maps_line_end(crash_posix_maps* m, const uint64_t* frames, crash_posix_place* places, size_t count)
{
	if (m->field < 6 || !m->has_path)
	{
		return;
	}
	const uint64_t start = m->value[0];
	const uint64_t end = m->value[1];
	const uint64_t offset = m->value[3];
	if (offset == 0)
	{
		m->has_module = true;
		m->module_base = start;
		m->module_device = m->value[4];
		m->module_inode = m->value[5];
	}
	const bool in_module = m->has_module && m->value[4] == m->module_device && m->value[5] == m->module_inode;
	const uint64_t base = in_module ? m->module_base : start - offset;

	// A name cut inside a character loses the part of it there is.
	size_t name_len = m->name_len;
	if (m->name_cut)
	{
		while (name_len != 0 && (m->name[name_len - 1] & 0xC0) == 0x80)
		{
			--name_len;
		}
		if (name_len != 0 && m->name[name_len - 1] >= 0xC0)
		{
			--name_len;
		}
	}

	for (size_t i = 0; i < count; ++i)
	{
		if (!places[i].placed && frames[i] >= start && frames[i] < end)
		{
			places[i].placed = true;
			places[i].base = base;
			places[i].name_len = name_len;
			memcpy(places[i].name, m->name, name_len);
		}
	}
}

static void maps_byte(crash_posix_maps* m, uint8_t c, const uint64_t* frames, crash_posix_place* places, size_t count)
{
	if (c == '\n')
	{
		maps_line_end(m, frames, places, count);
		memset(m->value, 0, sizeof m->value);
		m->field = 0;
		m->between = false;
		m->has_path = false;
		m->name_cut = false;
		m->name_len = 0;
		return;
	}
	if (m->field >= 6)
	{
		// The path, which may hold spaces: only its last part is kept.
		if (!m->has_path && c == ' ')
		{
			return;
		}
		m->has_path = true;
		if (c == '/')
		{
			m->name_len = 0;
			m->name_cut = false;
		}
		else if (m->name_len < sizeof m->name)
		{
			m->name[m->name_len++] = c;
		}
		else
		{
			m->name_cut = true;
		}
		return;
	}
	if (c == ' ' || (c == '-' && m->field == 0))
	{
		if (!m->between)
		{
			++m->field;
			m->between = true;
		}
		return;
	}
	m->between = false;
	if (m->field == 5)
	{
		if (c >= '0' && c <= '9')
		{
			m->value[5] = m->value[5] * 10 + (uint64_t)(c - '0');
		}
		return;
	}
	const int digit = hex_digit(c);
	if (digit >= 0) // the permissions have none; the device's ':' is passed over
	{
		m->value[m->field] = (m->value[m->field] << 4) | (uint64_t)digit;
	}
}

size_t sys_crash_platform_frames(uint64_t* frames, size_t cap)
{
#if defined(__GLIBC__) || defined(__APPLE__)
	void* raw[SYS_CRASH_FRAMES];
	const int got = backtrace(raw, (int)(cap < SYS_CRASH_FRAMES ? cap : SYS_CRASH_FRAMES));
	const size_t count = got > 0 ? (size_t)got : 0;
	for (size_t i = 0; i < count; ++i)
	{
		frames[i] = (uint64_t)(uintptr_t)raw[i];
	}
	return count;
#else
	(void)frames;
	(void)cap;
	return 0;
#endif
}

// Each frame is placed by reading the memory map as copy_file does, a piece at a time: what the C library would look up for
// it (dladdr) takes the loader's lock.
void sys_crash_platform_write_frames(sys_crash_writer* w, const uint64_t* frames, size_t count)
{
	crash_posix_place places[SYS_CRASH_FRAMES];
	if (count > SYS_CRASH_FRAMES)
	{
		count = SYS_CRASH_FRAMES;
	}
	for (size_t i = 0; i < count; ++i)
	{
		places[i].placed = false;
	}

	const char* path = app_posix_maps_file();
	const int fd = path != NULL && count != 0 ? open(path, O_RDONLY | O_CLOEXEC) : -1;
	if (fd >= 0)
	{
		crash_posix_maps maps;
		memset(&maps, 0, sizeof maps);
		uint8_t buffer[1024];
		size_t total = 0;
		while (total < SYS_CRASH_POSIX_MAPS_LIMIT)
		{
			const ssize_t got = read(fd, buffer, sizeof buffer);
			if (got < 0 && errno == EINTR)
			{
				continue;
			}
			if (got <= 0)
			{
				break;
			}
			for (ssize_t i = 0; i < got; ++i)
			{
				maps_byte(&maps, buffer[i], frames, places, count);
			}
			total += (size_t)got;
		}
		(void)close(fd);
	}

	for (size_t i = 0; i < count; ++i)
	{
		sys_crash_writer_text(w, "\nframe: ");
		if (places[i].placed && places[i].name_len != 0)
		{
			sys_crash_writer_put(w, (dd_view_u8){places[i].name, places[i].name_len});
			sys_crash_writer_text(w, "+0x");
			sys_crash_writer_hex(w, frames[i] - places[i].base, 1);
		}
		else
		{
			sys_crash_writer_text(w, "0x");
			sys_crash_writer_hex(w, frames[i], 16);
		}
	}
}

// Writes the report: its header and the fault, the application's sections, then the process's status and memory map. The
// file is written under .part and renamed once it is whole, so a report cut short is not taken for a finished one.
static bool write_report(uint32_t process, int64_t unix_now, uint64_t uptime)
{
	const int fd = open((const char*)crash.part_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
	{
		return false;
	}

	crash_fd_sink sink = {fd, false};
	sys_crash_writer w;
	sys_crash_writer_init(&w, fd_sink, &sink);
	const crash_posix_fault* fault = &crash.fault;

	sys_crash_writer_text(&w, "libdesktop crash report 1\n");
	sys_crash_writer_put(&w, dd_string_bytes(sys_crash_state_header()));
	sys_crash_writer_text(&w, "process: ");
	sys_crash_writer_decimal(&w, process);
	sys_crash_writer_text(&w, "\ntime: ");
	sys_crash_writer_signed(&w, unix_now);
	sys_crash_writer_text(&w, "\nuptime: ");
	sys_crash_writer_decimal(&w, uptime);
	sys_crash_writer_text(&w, "\nsignal: ");
	sys_crash_writer_decimal(&w, (uint64_t)fault->signal_number);
	sys_crash_writer_text(&w, " ");
	sys_crash_writer_text(&w, signal_name(fault->signal_number));
	sys_crash_writer_text(&w, "\ncode: ");
	sys_crash_writer_signed(&w, fault->signal_code);
	const char* code = code_name(fault->signal_number, fault->signal_code);
	if (code[0] != 0)
	{
		sys_crash_writer_text(&w, " ");
		sys_crash_writer_text(&w, code);
	}
	if (fault->has_address)
	{
		sys_crash_writer_text(&w, "\naddress: 0x");
		sys_crash_writer_hex(&w, fault->address, 16);
	}
	sys_crash_writer_text(&w, "\nthread: ");
	sys_crash_writer_decimal(&w, fault->thread);
	uint8_t name[64];
	size_t name_len = 0;
	if (app_posix_thread_name(fault->thread, (dd_slice_u8){name, sizeof name}, &name_len) && name_len != 0)
	{
		sys_crash_writer_text(&w, "\nthread-name: ");
		sys_crash_writer_put(&w, (dd_view_u8){name, name_len});
	}
	if (fault->has_registers)
	{
		sys_crash_writer_text(&w, "\npc: 0x");
		sys_crash_writer_hex(&w, fault->pc, 16);
		sys_crash_writer_text(&w, "\nsp: 0x");
		sys_crash_writer_hex(&w, fault->sp, 16);
	}
	sys_crash_platform_write_frames(&w, fault->frames, fault->frame_count);
	sys_crash_write_check(&w, fault->thread);
	sys_crash_writer_text(&w, "\n");

	// What the application has said and had in flight comes before the process's own files, so a report cut short still
	// has what the next start needs of it.
	sys_crash_write_shared(&w);
	const char* status = app_posix_status_file();
	if (status != NULL)
	{
		sys_crash_writer_text(&w, "-- status\n");
		copy_file(&w, status, SYS_CRASH_POSIX_STATUS_LIMIT);
	}
	const char* maps = app_posix_maps_file();
	if (maps != NULL)
	{
		sys_crash_writer_text(&w, "-- maps\n");
		copy_file(&w, maps, SYS_CRASH_POSIX_MAPS_LIMIT);
	}
	sys_crash_writer_text(&w, "-- end\n");
	sys_crash_writer_finish(&w);
	(void)close(fd);

	if (sink.failed || rename((const char*)crash.part_path, (const char*)crash.final_path) != 0)
	{
		(void)unlink((const char*)crash.part_path);
		return false;
	}
	return true;
}

// Reports the fault. The application is told of the report only when notify is set, which the reporter does; the handler
// does not call the application.
static void report_fault(bool notify)
{
	const uint32_t process = (uint32_t)getpid();
	const int64_t unix_now = (sys_utc_now() - SYS_CRASH_POSIX_UNIX_EPOCH_TICKS) / 10000000;
	const uint64_t uptime = (sys_monotonic_ns() - crash.started_ns) / UINT64_C(1000000000);

	sys_crash_info info;
	memset(&info, 0, sizeof info);
	info.thread = (uint32_t)crash.fault.thread;
	if (sys_crash_state_writes() && name_report(unix_now, process) && write_report(process, unix_now, uptime))
	{
		info.report = ld_string_make(crash.final_path, crash.final_len);
	}
	if (notify)
	{
		sys_crash_notify_application(&info);
	}
}

// The reporter: it waits for a fault to wake it, reports the fault, and marks the report finished for the thread that took
// the fault. A stop or a broken pipe ends it.
static void reporter_main(void* context)
{
	(void)context;
	sys_thread_set_name(dd_string_cstr("crash reporter"));
	sys_atomic_store_uptr(&crash.reporter_thread, (uintptr_t)sys_thread_id());
	for (;;)
	{
		uint8_t token = 0;
		const ssize_t got = read(crash.wake[0], &token, 1);
		if (got < 0 && errno == EINTR)
		{
			continue;
		}
		if (got != 1 || token != SYS_CRASH_POSIX_WAKE)
		{
			break;
		}
		report_fault(true);
		sys_atomic_store_u32(&crash.finished, 1);
	}
}

// Ends the reporter, which is idle or has been waiting to be woken: it is stopped, joined and its pipe closed. A reporter
// that cannot be woken is left as it is, since joining it would wait for nothing.
static void stop_reporter(void)
{
	if (!crash.reporter_started)
	{
		return;
	}
	const uint8_t token = SYS_CRASH_POSIX_STOP;
	if (write(crash.wake[1], &token, 1) != 1)
	{
		return;
	}
	sys_thread_join(&crash.reporter);
	(void)close(crash.wake[0]);
	(void)close(crash.wake[1]);
	crash.wake[0] = -1;
	crash.wake[1] = -1;
	crash.reporter_started = false;
	sys_atomic_store_uptr(&crash.reporter_thread, 0);
	sys_atomic_store_uptr(&crash.claim, 0);
	sys_atomic_store_u32(&crash.finished, 0);
}

// Wakes the reporter for the fault recorded. False when the pipe takes no byte: the handler then reports itself.
static bool wake_reporter(void)
{
	const uint8_t token = SYS_CRASH_POSIX_WAKE;
	for (;;)
	{
		const ssize_t wrote = write(crash.wake[1], &token, 1);
		if (wrote == 1)
		{
			return true;
		}
		if (wrote < 0 && errno == EINTR)
		{
			continue;
		}
		return false;
	}
}

// Waits, a bounded time, for the claimed report to be finished. nanosleep is async-signal-safe, so a handler can wait here.
static void wait_for_report(void)
{
	struct timespec tick;
	tick.tv_sec = 0;
	tick.tv_nsec = SYS_CRASH_POSIX_TICK_NS;
	for (uint32_t waited = 0; waited < SYS_CRASH_POSIX_WAIT_MS; waited += SYS_CRASH_POSIX_TICK_MS)
	{
		if (sys_atomic_load_u32(&crash.finished) != 0)
		{
			return;
		}
		(void)nanosleep(&tick, NULL);
	}
}

// Ends the process with the signal as it would have ended it: the default disposition, unblocked, and raised here.
static void leave(int sig)
{
	struct sigaction action;
	memset(&action, 0, sizeof action);
	action.sa_handler = SIG_DFL;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(sig, &action, NULL);

	sigset_t set;
	(void)sigemptyset(&set);
	(void)sigaddset(&set, sig);
	(void)pthread_sigmask(SIG_UNBLOCK, &set, NULL);
	(void)raise(sig);
}

static void on_fatal(int sig, siginfo_t* info, void* context);

// The report claimed is done with and the process may go on: the next fault claims anew. Finished is cleared first, so a
// fault that claims the moment the claim is let go does not find the old report finished.
static void release_claim(void)
{
	sys_atomic_store_u32(&crash.finished, 0);
	sys_atomic_store_uptr(&crash.claim, 0);
}

// Gives the signal, once reported, to the handler that was set before install, as that handler would have had it had
// this one not been set; with none - the default, or ignored - the process ends as leave ends it. A fault the kernel
// raised is passed on by putting that handler back and returning, so that the instruction runs again and faults into it
// with its own flags and mask, and a handler that recovers (a guard page, a mapping's SIGBUS) recovers; that signal
// stays with it from then on, and the claim is let go, so a later fault of another signal is reported as the first was.
// Any other signal is called through to it, and leave ends the process if it returns.
static void pass_on(int sig, siginfo_t* info, void* context)
{
	const struct sigaction* previous = NULL;
	for (size_t i = 0; i < SYS_CRASH_POSIX_SIGNALS; ++i)
	{
		if (crash_signals[i] == sig)
		{
			previous = &crash.previous[i];
		}
	}
	if (previous != NULL && (previous->sa_flags & SA_SIGINFO) != 0 && previous->sa_sigaction != NULL &&
	    previous->sa_sigaction != on_fatal)
	{
		if (is_fault(sig) && info != NULL && info->si_code > 0)
		{
			(void)sigaction(sig, previous, NULL);
			release_claim();
			return;
		}
		previous->sa_sigaction(sig, info, context);
	}
	else if (previous != NULL && (previous->sa_flags & SA_SIGINFO) == 0 && previous->sa_handler != SIG_DFL &&
	         previous->sa_handler != SIG_IGN && previous->sa_handler != NULL)
	{
		if (is_fault(sig) && info != NULL && info->si_code > 0)
		{
			(void)sigaction(sig, previous, NULL);
			release_claim();
			return;
		}
		previous->sa_handler(sig);
	}
	leave(sig);
}

// The index of the frame at pc among frames, or count where none is.
static size_t find_frame(const uint64_t* frames, size_t count, uint64_t pc)
{
	size_t at = 0;
	while (at < count && frames[at] != pc)
	{
		++at;
	}
	return at;
}

// Drops the frames before from, those the walk passed through before the one it is to start at; the count left.
static size_t keep_from(uint64_t* frames, size_t count, size_t from)
{
	for (size_t i = from; i < count; ++i)
	{
		frames[i - from] = frames[i];
	}
	return count - from;
}

// Puts pc ahead of the frames, the last dropped where they fill the list; the count now.
static size_t put_first(uint64_t* frames, size_t count, uint64_t pc)
{
	if (count == SYS_CRASH_FRAMES)
	{
		--count;
	}
	for (size_t i = count; i > 0; --i)
	{
		frames[i] = frames[i - 1];
	}
	frames[0] = pc;
	return count + 1;
}

// Copies the frames the last walk reached, cap at most, into frames: those before the first it left zero.
static size_t walked(uint64_t* frames, size_t cap)
{
	size_t count = 0;
	while (count < cap && count < SYS_CRASH_FRAMES && crash.walk.frames[count] != NULL)
	{
		frames[count] = (uint64_t)(uintptr_t)crash.walk.frames[count];
		++count;
	}
	return count;
}

// Walks the stack of the thread that faulted into crash.walk.frames, through the handler's frames and the signal's, from
// the fault, or from its caller where crash.walk.from_caller asks: then the signal's context holds the caller's registers
// for the walk, and the fault's again after it. The C library's unwinder reads the code at a program counter it has no
// unwind information for, and where a bad pointer was called that read faults too. With the crash signals blocked in the
// handler, a second fault would end the process with no report, so they are unblocked for the walk, and a fault in it
// returns here (on_fatal), keeping the frames the walk wrote before it. True when the walk started at the caller.
static bool walk_guarded(void)
{
	memset(crash.walk.frames, 0, sizeof crash.walk.frames);
	sys_atomic_store_u32(&crash.walk.rewound, 0);
	if (sigsetjmp(crash.walk.escape, 1) == 0)
	{
		sys_atomic_store_uptr(&crash.walk.thread, (uintptr_t)sys_thread_id());
		(void)pthread_sigmask(SIG_UNBLOCK, &crash.fatal, NULL);
		if (crash.walk.from_caller)
		{
			// Reading the caller's return address from the stack faults where the stack pointer is bad.
			uint64_t pc = 0;
			uint64_t sp = 0;
			if (app_posix_fault_caller(crash.walk.context, &pc, &sp) &&
			    app_posix_fault_set_registers(crash.walk.context, pc, sp))
			{
				crash.walk.caller_pc = pc;
				sys_atomic_store_u32(&crash.walk.rewound, 1);
			}
		}
#if defined(__GLIBC__) || defined(__APPLE__)
		if (!crash.walk.from_caller || sys_atomic_load_u32(&crash.walk.rewound) != 0)
		{
			(void)backtrace(crash.walk.frames, SYS_CRASH_FRAMES);
		}
#endif
		(void)pthread_sigmask(SIG_BLOCK, &crash.fatal, NULL);
	}
	// A jump here has put back the mask sigsetjmp saved, the crash signals blocked again.
	sys_atomic_store_uptr(&crash.walk.thread, 0);
	const bool rewound = sys_atomic_load_u32(&crash.walk.rewound) != 0;
	if (rewound)
	{
		// The fault's registers go back, for a core dump and a debugger to see.
		(void)app_posix_fault_set_registers(crash.walk.context, crash.fault.pc, crash.fault.sp);
	}
	return rewound;
}

static void capture(int sig, const siginfo_t* info, void* context, uint64_t thread)
{
	crash.fault.signal_number = sig;
	crash.fault.signal_code = info != NULL ? info->si_code : 0;
	crash.fault.has_address = info != NULL && is_fault(sig) && info->si_code > 0;
	crash.fault.address = crash.fault.has_address ? (uint64_t)(uintptr_t)info->si_addr : 0;
	crash.fault.has_registers = context != NULL && app_posix_fault_registers(context, &crash.fault.pc, &crash.fault.sp);
	crash.fault.thread = thread;

	// The stack is walked here, on the thread that faulted, through the handler's own frames and the signal's: those before
	// the one that faulted go.
	crash.walk.context = context;
	crash.walk.from_caller = false;
	(void)walk_guarded();
	uint64_t* frames = crash.fault.frames;
	size_t count = walked(frames, SYS_CRASH_FRAMES);
	const size_t at = crash.fault.has_registers ? find_frame(frames, count, crash.fault.pc) : count;
	if (at < count)
	{
		count = keep_from(frames, count, at);
	}
	else if (crash.fault.has_registers)
	{
		// The walk did not reach the frame that faulted. On Linux it stopped at the signal's frame: there is no unwind
		// information where the fault is, as where a bad pointer was called. The function that faulted is taken for a
		// leaf, which has not yet touched the stack, and the walk is made again from its caller. Where it cannot be (a bad
		// stack pointer, Apple's walk, which passes over the frame that faulted), the fault's address goes first.
		crash.walk.from_caller = true;
		if (count != 0 && walk_guarded())
		{
			frames[0] = crash.fault.pc;
			const size_t rest = walked(frames + 1, SYS_CRASH_FRAMES - 1);
			const size_t caller = find_frame(frames + 1, rest, crash.walk.caller_pc);
			if (caller < rest)
			{
				count = 1 + keep_from(frames + 1, rest, caller);
			}
			else
			{
				frames[1] = crash.walk.caller_pc;
				count = 2;
			}
		}
		else
		{
			count = put_first(frames, count, crash.fault.pc);
		}
	}
	crash.fault.frame_count = count;
}

static void on_fatal(int sig, siginfo_t* info, void* context)
{
	const int saved_errno = errno;
	const uint64_t thread = sys_thread_id();

	// A fault in the handler's own walk of the stack ends the walk, not the process.
	if (sys_atomic_load_uptr(&crash.walk.thread) == (uintptr_t)thread)
	{
		siglongjmp(crash.walk.escape, 1);
	}

	// The reporter itself faulted: its report is not to be had, so there is nothing to wait for.
	if (sys_atomic_load_uptr(&crash.reporter_thread) == (uintptr_t)thread)
	{
		leave(sig);
		errno = saved_errno;
		return;
	}

	uintptr_t unclaimed = 0;
	if (!sys_atomic_compare_exchange_uptr(&crash.claim, &unclaimed, (uintptr_t)thread))
	{
		// Another thread's fault is being reported: this one waits for that report, and then ends with its own signal.
		if (unclaimed != (uintptr_t)thread)
		{
			wait_for_report();
		}
		leave(sig);
		errno = saved_errno;
		return;
	}

	capture(sig, info, context, thread);
	if (!crash.reporter_started || !wake_reporter())
	{
		report_fault(false);
		sys_atomic_store_u32(&crash.finished, 1);
	}
	else
	{
		wait_for_report();
	}
	pass_on(sig, info, context);
	errno = saved_errno;
}

// The build is the configured one, else none: a POSIX report does not read the program's own.
void sys_crash_platform_header(dd_string configured_build_id, ld_string_buf* b)
{
	ld_string_buf_add(b, dd_string_cstr("build-id: "));
	ld_string_buf_add(b, configured_build_id.len != 0 ? configured_build_id : dd_string_cstr("none"));
	ld_string_buf_add(b, dd_string_cstr("\n"));
}

dd_status sys_crash_platform_install(dd_error* error)
{
	const dd_string folder = sys_crash_state_folder();
	const dd_string stem = sys_crash_state_stem();

	ld_string_buf prefix = ld_string_buf_make((dd_slice_u8){crash.prefix, sizeof crash.prefix});
	ld_string_buf_add(&prefix, folder);
	ld_string_buf_add(&prefix, dd_string_cstr("/"));
	ld_string_buf_add(&prefix, stem);
	ld_string_buf_add(&prefix, dd_string_cstr("-crash-"));
	if (folder.len == 0 || prefix.truncated)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the crash report folder cannot be named"));
		return DD_INVALID_ARGUMENT;
	}
	crash.prefix_len = prefix.len;
	crash.started_ns = sys_monotonic_ns();
	crash.claim = 0;
	crash.finished = 0;
	crash.reporter_thread = 0;
	crash.reporter_started = false;
	crash.walk.thread = 0;

	// The reporter starts before the handlers are set, so that a fault that comes at once finds it. Without one, a fault
	// is reported where it happens.
	if (app_posix_pipe(crash.wake) == 0)
	{
		dd_error se;
		if (sys_thread_start(&crash.reporter, reporter_main, NULL, &se) == DD_OK)
		{
			crash.reporter_started = true;
		}
		else
		{
			(void)close(crash.wake[0]);
			(void)close(crash.wake[1]);
		}
	}

	// The handler runs on its own stack for a fault that overflowed the thread's, where the thread has no alternate stack
	// of its own; a stack another library set aside is theirs, and is left.
	stack_t existing;
	if (sigaltstack(NULL, &existing) == 0 && (existing.ss_flags & SS_DISABLE) != 0)
	{
		stack_t altstack;
		altstack.ss_sp = crash.stack;
		altstack.ss_size = sizeof crash.stack;
		altstack.ss_flags = 0;
		(void)sigaltstack(&altstack, NULL);
	}

	struct sigaction action;
	memset(&action, 0, sizeof action);
	action.sa_sigaction = on_fatal;
	action.sa_flags = SA_SIGINFO | SA_ONSTACK;
	(void)sigemptyset(&crash.fatal);
	for (size_t i = 0; i < SYS_CRASH_POSIX_SIGNALS; ++i)
	{
		(void)sigaddset(&crash.fatal, crash_signals[i]);
	}
	action.sa_mask = crash.fatal;

	// glibc loads its unwinder the first time a stack is walked, which allocates: that is done now, not in the handler.
	uint64_t warm[4];
	(void)sys_crash_platform_frames(warm, 4);

	for (size_t i = 0; i < SYS_CRASH_POSIX_SIGNALS; ++i)
	{
		if (sigaction(crash_signals[i], &action, &crash.previous[i]) != 0)
		{
			const int code = errno;
			for (size_t k = 0; k < i; ++k)
			{
				(void)sigaction(crash_signals[k], &crash.previous[k], NULL);
			}
			stop_reporter();
			return app_posix_fail(code, error);
		}
	}
	crash.installed = true;
	return DD_OK;
}

void sys_crash_platform_uninstall(void)
{
	if (!crash.installed)
	{
		return;
	}
	crash.installed = false;

	// Whatever replaced a handler since is left in place.
	for (size_t i = 0; i < SYS_CRASH_POSIX_SIGNALS; ++i)
	{
		struct sigaction current;
		if (sigaction(crash_signals[i], NULL, &current) == 0 && (current.sa_flags & SA_SIGINFO) != 0 &&
		    current.sa_sigaction == on_fatal)
		{
			(void)sigaction(crash_signals[i], &crash.previous[i], NULL);
		}
	}

	// A report under way is let finish, twenty seconds at most; a reporter still busy then keeps what it uses.
	if (crash.reporter_started)
	{
		if (sys_atomic_load_uptr(&crash.claim) != 0)
		{
			wait_for_report();
		}
		if (sys_atomic_load_u32(&crash.finished) != 0 || sys_atomic_load_uptr(&crash.claim) == 0)
		{
			stop_reporter();
		}
	}

	stack_t current_stack;
	if (sigaltstack(NULL, &current_stack) == 0 && current_stack.ss_sp == crash.stack)
	{
		stack_t disabled;
		memset(&disabled, 0, sizeof disabled);
		disabled.ss_flags = SS_DISABLE;
		(void)sigaltstack(&disabled, NULL);
	}
}
