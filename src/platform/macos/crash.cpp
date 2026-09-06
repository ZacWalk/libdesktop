// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What a crash report says of a macOS process behind the crash seams posix/system.h declares: the thread's
// Mach port id and thread-local name, the registers a fault left in uc_mcontext, and the Mach-O LC_UUID build id.
// Functions called from signal handlers make only async-signal-safe calls.

#include "libdesktop/platform.h"
#include "../../core/posix/system.h"
#include "../posix/system.h"

#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include <cstring>
#include <format>

uint32_t platform::sys::crash_thread_id()
{
	return static_cast<uint32_t>(::pthread_mach_thread_np(::pthread_self()));
}

void platform::sys::crash_thread_name(char (&name)[32])
{
	core::sys::copy_thread_name(name);
}

void platform::sys::raise_in_thread(const int sig)
{
	(void)::pthread_kill(::pthread_self(), sig);
}

void platform::sys::raise_alarm_after(const unsigned seconds)
{
	(void)::alarm(seconds);
}

bool platform::sys::fault_registers(const void* const context, uint64_t& pc, uint64_t& sp)
{
	const auto* const uc = static_cast<const ucontext_t*>(context);
	if (!uc || !uc->uc_mcontext) return false;

#if defined(__aarch64__) || defined(__arm64__)
	pc = static_cast<uint64_t>(uc->uc_mcontext->__ss.__pc);
	sp = static_cast<uint64_t>(uc->uc_mcontext->__ss.__sp);
	return true;
#elif defined(__x86_64__)
	pc = static_cast<uint64_t>(uc->uc_mcontext->__ss.__rip);
	sp = static_cast<uint64_t>(uc->uc_mcontext->__ss.__rsp);
	return true;
#else
	static_cast<void>(pc);
	static_cast<void>(sp);
	return false;
#endif
}

const char* platform::sys::process_status_file()
{
	return nullptr;
}

const char* platform::sys::memory_map_file()
{
	return nullptr;
}

platform::sys::program_identity platform::sys::program_image()
{
	program_identity identity;
	const auto* const header = reinterpret_cast<const mach_header_64*>(::_dyld_get_image_header(0));
	if (!header) return identity;

	identity.base = static_cast<uintptr_t>(::_dyld_get_image_vmaddr_slide(0));
	if (header->magic != MH_MAGIC_64) return identity;

	const auto* cmd = reinterpret_cast<const uint8_t*>(header + 1);
	for (uint32_t i = 0; i < header->ncmds; ++i)
	{
		load_command lc{};
		std::memcpy(&lc, cmd, sizeof(lc));
		if (lc.cmdsize < sizeof(lc)) break;

		if (lc.cmd == LC_UUID && lc.cmdsize >= sizeof(uuid_command))
		{
			uuid_command uuid{};
			std::memcpy(&uuid, cmd, sizeof(uuid));
			identity.build_id.reserve(32);
			for (const uint8_t byte : uuid.uuid)
				identity.build_id += std::format("{:02x}", static_cast<unsigned>(byte));
			break;
		}

		cmd += lc.cmdsize;
	}

	return identity;
}
