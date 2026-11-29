// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What a crash report says of a Linux process that only Linux can tell, behind the crash seams posix/system.h
// declares: the thread's kernel id and name, the registers a fault left, the /proc files a report copies and the
// program's GNU build id. Those the signal handler calls make no call a signal handler may not.

#include "libdesktop/platform.h"
#include "../posix/system.h"

#include <elf.h>
#include <link.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

#include <cstring>

uint32_t platform::sys::crash_thread_id()
{
	return static_cast<uint32_t>(::syscall(SYS_gettid));
}

void platform::sys::crash_thread_name(char (&name)[32])
{
	::prctl(PR_GET_NAME, name);
}

void platform::sys::raise_in_thread(const int sig)
{
	::syscall(SYS_tgkill, ::getpid(), crash_thread_id(), sig);
}

void platform::sys::raise_alarm_after(const unsigned seconds)
{
	itimerval timer{};
	timer.it_value.tv_sec = static_cast<time_t>(seconds);
	::syscall(SYS_setitimer, ITIMER_REAL, &timer, nullptr);
}

bool platform::sys::fault_registers(const void* const context, uint64_t& pc, uint64_t& sp)
{
#if defined(__x86_64__)
	if (const auto* const registers = static_cast<const ucontext_t*>(context))
	{
		pc = static_cast<uint64_t>(registers->uc_mcontext.gregs[REG_RIP]);
		sp = static_cast<uint64_t>(registers->uc_mcontext.gregs[REG_RSP]);
		return true;
	}
#elif defined(__aarch64__)
	if (const auto* const registers = static_cast<const ucontext_t*>(context))
	{
		pc = static_cast<uint64_t>(registers->uc_mcontext.pc);
		sp = static_cast<uint64_t>(registers->uc_mcontext.sp);
		return true;
	}
#else
	static_cast<void>(context);
	static_cast<void>(pc);
	static_cast<void>(sp);
#endif
	return false;
}

const char* platform::sys::process_status_file()
{
	return "/proc/self/status";
}

const char* platform::sys::memory_map_file()
{
	return "/proc/self/maps";
}

namespace
{
	// The first object dl_iterate_phdr names is the program, and its build id is the note the linker put there.
	int find_program_identity(dl_phdr_info* const info, const size_t, void* const data)
	{
		auto& identity = *static_cast<platform::sys::program_identity*>(data);
		identity.base = info->dlpi_addr;

		for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i)
		{
			const auto& header = info->dlpi_phdr[i];
			if (header.p_type != PT_NOTE) continue;

			const auto* const begin = reinterpret_cast<const uint8_t*>(info->dlpi_addr + header.p_vaddr);
			const auto* const end = begin + header.p_memsz;
			const size_t align = header.p_align >= 8 ? 8 : 4;
			const auto up = [align](const size_t n)
			{
				return (n + align - 1) / align * align;
			};

			for (const auto* at = begin; static_cast<size_t>(end - at) >= sizeof(ElfW(Nhdr));)
			{
				ElfW(Nhdr) note;
				std::memcpy(&note, at, sizeof(note));
				const auto* const name = at + sizeof(note);
				const auto* const desc = name + up(note.n_namesz);
				const auto* const next = desc + up(note.n_descsz);
				if (next > end || next < at) break;

				if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 && std::memcmp(name, "GNU", 4) == 0)
				{
					for (ElfW(Word) b = 0; b < note.n_descsz; ++b)
						identity.build_id += std::format("{:02x}", static_cast<unsigned>(desc[b]));
					return 1;
				}

				at = next;
			}
		}

		return 1;
	}
}

platform::sys::program_identity platform::sys::program_image()
{
	program_identity identity;
	::dl_iterate_phdr(find_program_identity, &identity);
	return identity;
}
