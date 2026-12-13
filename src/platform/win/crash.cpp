// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Crash reports on Windows. The unhandled-exception filter and the C runtime's fatal paths - abort, and so
// std::terminate; an invalid parameter; a pure virtual call - hand the crash to a thread started for it at install,
// which writes the report and then a minidump beside it into the application's data folder, and only then tells the
// application, through process_events::crash. Until both files are written it takes no lock and allocates nothing, so
// a crash that holds the heap's lock is still reported. The thread that crashed waits for it, a bounded time, and the
// process then ends as Windows would have ended it, so Windows Error Reporting still records the crash. A Store
// package writes no files and only tells the application. include/libdesktop/platform/crash.h is the contract,
// docs/platform.md the format.

#include "libdesktop/platform.h"
#include "libdesktop/platform/win32.h"
#include "../crash_internal.h"
#include "primitives.h"

#include <DbgHelp.h>
#include <winternl.h>

#include <csignal>
#include <cstdlib>
#include <mutex>

namespace
{
	// What a thread that crashed waits for the report and minidump: seconds for the largest process, and bounded, so a
	// report that cannot finish - it needs a lock the crashed thread holds - still lets the process end.
	constexpr DWORD wait_for_report_ms = 20'000;
	// What a thread's stack keeps for the exception filter once it has overflowed: enough to hand the crash on, for the
	// minidump is written on the reporter's own stack.
	constexpr ULONG stack_guarantee_bytes = 32 * 1024;

	// What a report calls the C runtime's fatal paths: abort as Windows reports it, an invalid parameter as the C runtime
	// reports it itself, and libdesktop's own for a pure virtual call, which Windows sees only as the abort after it.
	constexpr DWORD code_abort = 0x40000015;
	constexpr DWORD code_invalid_parameter = 0xC0000417;
	constexpr DWORD code_pure_call = 0xE0505643;
	constexpr DWORD code_cpp_exception = 0xE06D7363;
	constexpr DWORD code_heap_corruption = 0xC0000374;

	constexpr size_t name_chars = 512;
	constexpr size_t header_bytes = 6 * 1024;
	constexpr auto file_rename_information = static_cast<FILE_INFORMATION_CLASS>(10);
	constexpr auto file_disposition_information = static_cast<FILE_INFORMATION_CLASS>(13);

	using nt_create_file_t = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
	                                          PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
	using nt_set_information_file_t = NTSTATUS(NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);
	using write_dump_t = decltype(&MiniDumpWriteDump);

	// Everything the reporter reads when it writes, in static storage, filled at install and left alone after, but for
	// the crash the crashed thread hands on.
	struct reporter_state
	{
		std::atomic<bool> installed;
		bool writes_reports;
		bool owns_invalid_parameter;
		bool owns_pure_call;
		HANDLE folder;
		HANDLE thread;
		DWORD thread_id;
		HANDLE request;
		HANDLE done;
		HANDLE stop;
		uint64_t started_ticks;
		nt_create_file_t nt_create_file;
		nt_set_information_file_t nt_set_information_file;
		write_dump_t write_dump;
		LPTOP_LEVEL_EXCEPTION_FILTER previous_filter;
		_crt_signal_t previous_abort;

		// The crash, as the thread that took it hands it on.
		std::atomic<DWORD> reporting_thread;
		EXCEPTION_POINTERS* pointers;
		DWORD crashed_thread;
		char thread_name[32];

		size_t wide_prefix_length;
		size_t narrow_prefix_length;
		size_t header_length;
		wchar_t wide_prefix[name_chars];
		char narrow_prefix[name_chars];
		char header[header_bytes];
	};

	reporter_state g;
	std::mutex install_mutex;
	// Where the reports are, for the path the application is told of the minidump: made when the files are written.
	core::folder_path report_folder;

	bool is_function(const _crt_signal_t handler)
	{
		return handler != SIG_DFL && handler != SIG_IGN && handler != SIG_ERR;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Writing a report. Everything from here to the minidump allocates nothing and takes no lock: a file is opened in
	// the reports folder by its name alone, as turning a path into the kernel's form takes the heap's lock.
	///////////////////////////////////////////////////////////////////////////////////////////////////

	std::string_view exception_name(const DWORD code)
	{
		switch (code)
		{
		case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION";
		case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
		case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
		case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
		case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
		case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
		case EXCEPTION_INT_OVERFLOW: return "EXCEPTION_INT_OVERFLOW";
		case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
		case EXCEPTION_FLT_INVALID_OPERATION: return "EXCEPTION_FLT_INVALID_OPERATION";
		case EXCEPTION_FLT_OVERFLOW: return "EXCEPTION_FLT_OVERFLOW";
		case EXCEPTION_FLT_UNDERFLOW: return "EXCEPTION_FLT_UNDERFLOW";
		case EXCEPTION_FLT_INEXACT_RESULT: return "EXCEPTION_FLT_INEXACT_RESULT";
		case EXCEPTION_FLT_DENORMAL_OPERAND: return "EXCEPTION_FLT_DENORMAL_OPERAND";
		case EXCEPTION_FLT_STACK_CHECK: return "EXCEPTION_FLT_STACK_CHECK";
		case EXCEPTION_DATATYPE_MISALIGNMENT: return "EXCEPTION_DATATYPE_MISALIGNMENT";
		case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
		case EXCEPTION_BREAKPOINT: return "EXCEPTION_BREAKPOINT";
		case EXCEPTION_SINGLE_STEP: return "EXCEPTION_SINGLE_STEP";
		case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "EXCEPTION_NONCONTINUABLE_EXCEPTION";
		case EXCEPTION_INVALID_DISPOSITION: return "EXCEPTION_INVALID_DISPOSITION";
		case EXCEPTION_INVALID_HANDLE: return "EXCEPTION_INVALID_HANDLE";
		case code_heap_corruption: return "STATUS_HEAP_CORRUPTION";
		case code_abort: return "SIGABRT";
		case code_invalid_parameter: return "STATUS_INVALID_CRUNTIME_PARAMETER";
		case code_pure_call: return "PURE_VIRTUAL_CALL";
		case code_cpp_exception: return "CPP_EXCEPTION";
		default: return "unknown";
		}
	}

	// The access an access violation or a failed page-in was, numbered so that a code above 0 has an address, as on
	// Linux: 1 a read, 2 a write, 3 an execute.
	std::pair<uint32_t, std::string_view> access_kind(const EXCEPTION_RECORD& record)
	{
		switch (record.ExceptionInformation[0])
		{
		case EXCEPTION_READ_FAULT: return {1, "read"};
		case EXCEPTION_WRITE_FAULT: return {2, "write"};
		case EXCEPTION_EXECUTE_FAULT: return {3, "execute"};
		default: return {0, {}};
		}
	}

	bool has_access_address(const EXCEPTION_RECORD& record)
	{
		return (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
		        record.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
		       record.NumberParameters >= 2;
	}

	struct file_sink
	{
		HANDLE file;

		void operator()(const char* data, size_t size) const
		{
			while (size != 0)
			{
				DWORD written = 0;
				const auto chunk = static_cast<DWORD>(std::min<size_t>(size, 1u << 20));
				if (!WriteFile(file, data, chunk, &written, nullptr) || written == 0) return;
				data += written;
				size -= written;
			}
		}
	};

	using report_writer = platform::detail::crash_text_writer<file_sink>;

	// A report's name and its minidump's, finished and unfinished, as the kernel opens them and as the application is
	// told of them: the prefix made at install, then when the crash was and which process.
	struct report_names
	{
		wchar_t text_part[name_chars];
		wchar_t text[name_chars];
		wchar_t dump_part[name_chars];
		wchar_t dump[name_chars];
		size_t text_part_length;
		size_t text_length;
		size_t dump_part_length;
		size_t dump_length;
		char narrow_dump[name_chars];
		size_t narrow_dump_length;
	};

	size_t ascii_digits(char* const out, uint64_t value, const size_t width)
	{
		char digits[20];
		size_t count = 0;

		do
		{
			digits[count++] = static_cast<char>('0' + value % 10);
			value /= 10;
		} while (value != 0 || count < width);

		for (size_t i = 0; i < count; ++i) out[i] = digits[count - 1 - i];
		return count;
	}

	size_t compose_wide(wchar_t* const out, const std::string_view tail)
	{
		std::memcpy(out, g.wide_prefix, g.wide_prefix_length * sizeof(wchar_t));
		for (size_t i = 0; i < tail.size(); ++i) out[g.wide_prefix_length + i] = static_cast<wchar_t>(tail[i]);
		return g.wide_prefix_length + tail.size();
	}

	void make_names(report_names& names, const SYSTEMTIME& time, const DWORD process)
	{
		// YYYYMMDD-HHMMSS-<process>, then each extension.
		char stamp[64];
		size_t length = 0;
		length += ascii_digits(stamp + length, time.wYear, 4);
		length += ascii_digits(stamp + length, time.wMonth, 2);
		length += ascii_digits(stamp + length, time.wDay, 2);
		stamp[length++] = '-';
		length += ascii_digits(stamp + length, time.wHour, 2);
		length += ascii_digits(stamp + length, time.wMinute, 2);
		length += ascii_digits(stamp + length, time.wSecond, 2);
		stamp[length++] = '-';
		length += ascii_digits(stamp + length, process, 1);

		const std::string_view base(stamp, length);
		char tail[96];
		const auto with = [&](const std::string_view extension)
		{
			std::memcpy(tail, base.data(), base.size());
			std::memcpy(tail + base.size(), extension.data(), extension.size());
			return std::string_view(tail, base.size() + extension.size());
		};

		names.text_part_length = compose_wide(names.text_part, with(".txt.part"));
		names.text_length = compose_wide(names.text, with(".txt"));
		names.dump_part_length = compose_wide(names.dump_part, with(".dmp.part"));
		names.dump_length = compose_wide(names.dump, with(".dmp"));

		const auto dump_tail = with(".dmp");
		std::memcpy(names.narrow_dump, g.narrow_prefix, g.narrow_prefix_length);
		std::memcpy(names.narrow_dump + g.narrow_prefix_length, dump_tail.data(), dump_tail.size());
		names.narrow_dump_length = g.narrow_prefix_length + dump_tail.size();
	}

	// A new file in the reports folder, opened by its name there.
	HANDLE create_in_folder(const wchar_t* const name, const size_t length, const ACCESS_MASK access)
	{
		UNICODE_STRING object_name;
		object_name.Buffer = const_cast<wchar_t*>(name);
		object_name.Length = static_cast<USHORT>(length * sizeof(wchar_t));
		object_name.MaximumLength = object_name.Length;

		OBJECT_ATTRIBUTES attributes;
		InitializeObjectAttributes(&attributes, &object_name, OBJ_CASE_INSENSITIVE, g.folder, nullptr);

		IO_STATUS_BLOCK status{};
		HANDLE file = nullptr;
		const auto result = g.nt_create_file(&file, access | DELETE | SYNCHRONIZE, &attributes, &status, nullptr,
		                                     FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_CREATE,
		                                     FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
		return result >= 0 ? file : nullptr;
	}

	// Gives a file the reporter has open the name it is to have, in the folder it is in.
	bool rename_open_file(const HANDLE file, const wchar_t* const name, const size_t length)
	{
		// FILE_RENAME_INFO is laid out as the kernel's FILE_RENAME_INFORMATION; a name with no folder in it renames the
		// file where it is.
		alignas(FILE_RENAME_INFO) unsigned char buffer[sizeof(FILE_RENAME_INFO) + name_chars * sizeof(wchar_t)] = {};
		auto* const info = reinterpret_cast<FILE_RENAME_INFO*>(buffer);
		info->FileNameLength = static_cast<DWORD>(length * sizeof(wchar_t));
		std::memcpy(info->FileName, name, length * sizeof(wchar_t));

		IO_STATUS_BLOCK status{};
		return g.nt_set_information_file(file, &status, info, static_cast<ULONG>(sizeof(buffer)),
		                                 file_rename_information) >= 0;
	}

	void delete_open_file(const HANDLE file)
	{
		BOOLEAN delete_it = TRUE;
		IO_STATUS_BLOCK status{};
		g.nt_set_information_file(file, &status, &delete_it, sizeof(delete_it), file_disposition_information);
	}

	uint64_t unix_seconds(const FILETIME& time)
	{
		const auto ticks = (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
		constexpr uint64_t ticks_1970 = 116'444'736'000'000'000;
		return ticks > ticks_1970 ? (ticks - ticks_1970) / 10'000'000 : 0;
	}

	void registers(const CONTEXT& context, uint64_t& pc, uint64_t& sp)
	{
#if defined(_M_X64)
		pc = context.Rip;
		sp = context.Rsp;
#elif defined(_M_ARM64)
		pc = context.Pc;
		sp = context.Sp;
#elif defined(_M_IX86)
		pc = context.Eip;
		sp = context.Esp;
#else
		pc = 0;
		sp = 0;
#endif
	}

	bool write_text_report(const report_names& names, const FILETIME& now)
	{
		const auto file = create_in_folder(names.text_part, names.text_part_length, GENERIC_WRITE);
		if (file == nullptr) return false;

		const auto& record = *g.pointers->ExceptionRecord;
		report_writer out(file_sink{file});
		out.put(platform::detail::crash_report_title);
		out.put("\n");
		out.put(g.header, g.header_length);
		out.put("process: ");
		out.decimal(GetCurrentProcessId());
		out.put("\ntime: ");
		out.decimal(unix_seconds(now));
		out.put("\nuptime: ");
		out.decimal((GetTickCount64() - g.started_ticks) / 1000);
		out.put("\nsignal: 0x");
		out.hex(record.ExceptionCode, 8);
		out.put(" ");
		out.put(exception_name(record.ExceptionCode));

		if (has_access_address(record))
		{
			const auto [code, name] = access_kind(record);
			out.put("\ncode: ");
			out.decimal(code);

			if (!name.empty())
			{
				out.put(" ");
				out.put(name);
			}

			out.put("\naddress: 0x");
			out.hex(record.ExceptionInformation[1], 16);

			// Why a page could not be read in: the file it maps was on a drive that went away, or could not be read.
			if (record.ExceptionCode == EXCEPTION_IN_PAGE_ERROR && record.NumberParameters >= 3)
			{
				out.put("\nio-status: 0x");
				out.hex(record.ExceptionInformation[2], 8);
			}
		}

		out.put("\nthread: ");
		out.decimal(g.crashed_thread);

		if (g.thread_name[0] != 0)
		{
			out.put("\nthread-name: ");
			out.put(g.thread_name, ::strnlen(g.thread_name, sizeof(g.thread_name)));
		}

		uint64_t pc = 0;
		uint64_t sp = 0;
		registers(*g.pointers->ContextRecord, pc, sp);
		out.put("\npc: 0x");
		out.hex(pc, 16);
		out.put("\nsp: 0x");
		out.hex(sp, 16);
		out.put("\n");

		out.shared_sections();
		out.put("-- end\n");
		out.flush();

		const auto renamed = rename_open_file(file, names.text, names.text_length);
		CloseHandle(file);
		return renamed;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// The minidump, which allocates as it writes: written once the report is safe, and named when it is whole.
	///////////////////////////////////////////////////////////////////////////////////////////////////

	bool write_dump(const report_names& names)
	{
		if (g.write_dump == nullptr) return false;

		const auto file = create_in_folder(names.dump_part, names.dump_part_length, GENERIC_READ | GENERIC_WRITE);
		if (file == nullptr) return false;

		MINIDUMP_EXCEPTION_INFORMATION exception{};
		exception.ThreadId = g.crashed_thread;
		exception.ExceptionPointers = g.pointers;
		exception.ClientPointers = FALSE;

		// The data of every module, the handles, the memory the stacks point at, and what threads and modules there
		// were: what places a crash, without the whole of the process's memory.
		const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithDataSegs | MiniDumpWithHandleData |
		                                             MiniDumpScanMemory | MiniDumpWithUnloadedModules |
		                                             MiniDumpWithThreadInfo | MiniDumpIgnoreInaccessibleMemory);

		const auto written = g.write_dump(GetCurrentProcess(), GetCurrentProcessId(), file, type, &exception, nullptr,
		                                  nullptr) != FALSE &&
		                     rename_open_file(file, names.dump, names.dump_length);

		if (!written) delete_open_file(file);
		CloseHandle(file);
		return written;
	}

	// What the reporter does with a crash: the report, the minidump, and then the application, which may wait on locks
	// the crashed thread holds - the files are written by then.
	void report()
	{
		auto dump_written = false;
		report_names names{};

		if (g.writes_reports && g.folder != nullptr)
		{
			FILETIME now{};
			GetSystemTimeAsFileTime(&now);
			SYSTEMTIME time{};
			FileTimeToSystemTime(&now, &time);
			make_names(names, time, GetCurrentProcessId());

			if (write_text_report(names, now)) dump_written = write_dump(names);
		}

		if (auto* const application = g_process_events.load())
		{
			platform::crash_info info;
			info.thread = g.crashed_thread;
			if (dump_written)
				info.dump = report_folder.combine_file(std::string_view(names.narrow_dump, names.narrow_dump_length));
			application->crash(info);
		}
	}

	DWORD WINAPI reporter_main(void*)
	{
		const HANDLE waits[] = {g.request, g.stop};
		if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) report();
		SetEvent(g.done);
		return 0;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// The crashed thread's part: hand the crash on and wait.
	///////////////////////////////////////////////////////////////////////////////////////////////////

	void hand_off(EXCEPTION_POINTERS* const pointers)
	{
		const auto thread = GetCurrentThreadId();

		// The reporter itself crashed: its report is not to be had, and the thread that waits for it gives up in time.
		if (thread == g.thread_id) return;

		DWORD unclaimed = 0;

		if (!g.reporting_thread.compare_exchange_strong(unclaimed, thread))
		{
			// Another thread's report is being written, and the process ends when it is done; a thread that crashes
			// again while its own is handled has nothing to wait for.
			if (unclaimed != thread) WaitForSingleObject(g.done, wait_for_report_ms);
			return;
		}

		g.pointers = pointers;
		g.crashed_thread = thread;
		core::sys::copy_thread_name(g.thread_name);

		if (g.thread != nullptr && SetEvent(g.request) != FALSE)
		{
			WaitForSingleObject(g.done, wait_for_report_ms);
		}
		else
		{
			// No reporter to hand it to: written here, where a stack that has overflowed would not have the room.
			if (pointers->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) report();
			if (g.done != nullptr) SetEvent(g.done);
		}
	}

	LONG WINAPI on_unhandled_exception(EXCEPTION_POINTERS* const pointers)
	{
		hand_off(pointers);
		// Windows takes it from here as it would have: Error Reporting records it, and the process ends with its code.
		return EXCEPTION_CONTINUE_SEARCH;
	}

	LONG take_fatal(EXCEPTION_POINTERS* const pointers)
	{
		hand_off(pointers);
		return EXCEPTION_EXECUTE_HANDLER;
	}

	// Reports what the C runtime is about to end the process for, as an exception raised where it was found, so the
	// minidump has the stack of the thread that found it. Holds no object, as __try requires.
	void report_fatal(const DWORD code)
	{
		__try
		{
			RaiseException(code, EXCEPTION_NONCONTINUABLE, 0, nullptr);
		}
		__except (take_fatal(GetExceptionInformation()))
		{
		}
	}

	// abort, which std::terminate calls: reported, given to whatever handled it before, and then the process ends as
	// abort would have ended it, so a raise of SIGABRT ends it too.
	void __cdecl on_abort(const int signal)
	{
		report_fatal(code_abort);
		if (is_function(g.previous_abort) && g.previous_abort != on_abort) g.previous_abort(signal);
		if ((_set_abort_behavior(0, 0) & _CALL_REPORTFAULT) != 0) __fastfail(FAST_FAIL_FATAL_APP_EXIT);
		_exit(3);
	}

	// What the C runtime's own handler ends the process with.
	void __cdecl on_invalid_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t)
	{
		report_fatal(code_invalid_parameter);
		__fastfail(FAST_FAIL_INVALID_ARG);
	}

	// The C runtime aborts once this returns, which is not reported again.
	void __cdecl on_pure_call()
	{
		report_fatal(code_pure_call);
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Installing it
	///////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef WINSTORE
	std::string windows_version()
	{
		using rtl_get_version_t = LONG(WINAPI*)(OSVERSIONINFOW*);
		auto* const ntdll = GetModuleHandleW(L"ntdll.dll");
		const auto get_version = ntdll ? reinterpret_cast<rtl_get_version_t>(GetProcAddress(ntdll, "RtlGetVersion"))
		                               : nullptr;
		OSVERSIONINFOW version{};
		version.dwOSVersionInfoSize = sizeof(version);
		if (get_version == nullptr || get_version(&version) != 0) return "Windows";
		return std::format("Windows {}.{}.{}", version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
	}

	constexpr std::string_view architecture =
#if defined(_M_ARM64)
		"arm64";
#elif defined(_M_X64)
		"x64";
#elif defined(_M_IX86)
		"x86";
#else
		"unknown";
#endif

	// The executable as a symbol server knows it: the PDB by its GUID and age, and the image by its time stamp and size.
	struct image_identity
	{
		std::string build_id;
		std::string image_key;
		uintptr_t base = 0;
	};

	image_identity program_image()
	{
		image_identity identity;
		const auto* const base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
		identity.base = reinterpret_cast<uintptr_t>(base);
		if (base == nullptr) return identity;

		const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
		if (dos->e_magic != IMAGE_DOS_SIGNATURE) return identity;
		const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
		if (nt->Signature != IMAGE_NT_SIGNATURE) return identity;

		identity.image_key = std::format("{:08X}{:x}", nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);

		const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
		if (directory.VirtualAddress == 0) return identity;

		const auto* const entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + directory.VirtualAddress);

		for (size_t i = 0; i < directory.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++i)
		{
			const auto& entry = entries[i];
			// "RSDS", the GUID and the age, then the PDB's name.
			if (entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry.AddressOfRawData == 0 || entry.SizeOfData < 24)
				continue;

			const auto* const record = base + entry.AddressOfRawData;
			if (std::memcmp(record, "RSDS", 4) != 0) continue;

			GUID guid{};
			DWORD age = 0;
			std::memcpy(&guid, record + 4, sizeof(guid));
			std::memcpy(&age, record + 20, sizeof(age));
			identity.build_id = std::format("{:08X}{:04X}{:04X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:x}",
			                                guid.Data1, guid.Data2, guid.Data3, guid.Data4[0], guid.Data4[1],
			                                guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5], guid.Data4[6],
			                                guid.Data4[7], age);
			break;
		}

		return identity;
	}

	// The lines of the report that are the same whatever the crash, as the reporter will write them.
	std::string fixed_header()
	{
		const auto identity = program_image();
		FILETIME now{};
		GetSystemTimeAsFileTime(&now);

		std::string text;
		text += std::format("application: {}\n", core::app_name());
		text += std::format("executable: {}\n", platform::running_app_path().str());
		text += std::format("system: {} {}\n", windows_version(), architecture);
		text += std::format("build-id: {}\n", identity.build_id.empty() ? "none" : identity.build_id);
		if (!identity.image_key.empty()) text += std::format("image-key: {}\n", identity.image_key);
		text += std::format("load-base: 0x{:x}\n", identity.base);
		text += std::format("started: {}\n", unix_seconds(now));
		return text;
	}

	// The folder, names, header and calls the reporter writes with, made while making them may allocate. False where
	// reports cannot be written, which is logged.
	bool prepare_reports()
	{
		const auto folder = platform::known_path(platform::known_folder::app_data);
		const auto stem = core::app_file_stem();

		if (const auto made = platform::create_folder(folder); made.failed() || !platform::is_writable(folder))
		{
			core::log(__FUNCTION__, std::format("crash reports cannot be written to {}", folder.text()));
			return false;
		}

		// Every process has ntdll loaded before its first instruction.
		auto* const ntdll = GetModuleHandleW(L"ntdll.dll");
		if (ntdll == nullptr) return false;
		g.nt_create_file = reinterpret_cast<nt_create_file_t>(GetProcAddress(ntdll, "NtCreateFile"));
		g.nt_set_information_file = reinterpret_cast<nt_set_information_file_t>(
			GetProcAddress(ntdll, "NtSetInformationFile"));
		if (g.nt_create_file == nullptr || g.nt_set_information_file == nullptr) return false;

		const auto wide_prefix = core::utf8_to_utf16(std::format("{}-crash-", stem));
		const auto narrow_prefix = std::format("{}-crash-", stem);

		// The longest name is the prefix, a date and time, a process and the longest extension.
		if (wide_prefix.size() + 64 > name_chars || narrow_prefix.size() + 64 > name_chars)
		{
			core::log(__FUNCTION__, "the application's name is too long to name a crash report with");
			return false;
		}

		const auto folder_path = platform::to_file_system_path(folder);
		g.folder = CreateFileW(folder_path.c_str(), FILE_LIST_DIRECTORY | FILE_ADD_FILE | FILE_TRAVERSE | SYNCHRONIZE,
		                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		                       FILE_FLAG_BACKUP_SEMANTICS, nullptr);

		if (g.folder == INVALID_HANDLE_VALUE)
		{
			g.folder = nullptr;
			core::log(__FUNCTION__,
			          std::format("cannot open {} for crash reports: {}", folder.text(), platform::last_os_error()));
			return false;
		}

		platform::detail::tidy_crash_reports(folder, stem);

		std::memcpy(g.wide_prefix, wide_prefix.data(), wide_prefix.size() * sizeof(wchar_t));
		g.wide_prefix_length = wide_prefix.size();
		std::memcpy(g.narrow_prefix, narrow_prefix.data(), narrow_prefix.size());
		g.narrow_prefix_length = narrow_prefix.size();

		auto header = fixed_header();
		if (header.size() > header_bytes) header.resize(header.rfind('\n', header_bytes - 1) + 1);
		std::memcpy(g.header, header.data(), header.size());
		g.header_length = header.size();

		// The system's own, never one beside the program.
		auto* dbghelp = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (dbghelp == nullptr) dbghelp = LoadLibraryW(L"dbghelp.dll");
		g.write_dump = dbghelp ? reinterpret_cast<write_dump_t>(GetProcAddress(dbghelp, "MiniDumpWriteDump")) : nullptr;
		if (g.write_dump == nullptr) core::log(__FUNCTION__, "crash reports are written without a minidump");

		report_folder = folder;
		return true;
	}
#endif

	bool start_reporter()
	{
		g.request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		g.done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		g.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (g.request == nullptr || g.done == nullptr || g.stop == nullptr) return false;

		g.thread = CreateThread(nullptr, 0, reporter_main, nullptr, 0, &g.thread_id);
		if (g.thread == nullptr) return false;

		if (const auto set_description = reinterpret_cast<HRESULT(WINAPI*)(HANDLE, PCWSTR)>(
				GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")))
			set_description(g.thread, L"crash reporter");

		return true;
	}

	void close_handle(HANDLE& handle)
	{
		if (handle != nullptr) CloseHandle(handle);
		handle = nullptr;
	}
}

platform::crash_reporter::crash_reporter()
{
	std::lock_guard lock(install_mutex);
	if (g.installed.load(std::memory_order_acquire)) return;

	g.started_ticks = GetTickCount64();
	g.reporting_thread.store(0);
	g.pointers = nullptr;
	g.crashed_thread = 0;

#ifdef WINSTORE
	// A Store package's crashes reach its publisher through Windows Error Reporting; what it keeps of one is the
	// application's to say, in process_events::crash.
	g.writes_reports = false;
#else
	g.writes_reports = prepare_reports();
#endif

	// A process that cannot start a thread is told of a crash on the thread that crashed.
	if (!start_reporter()) core::log(__FUNCTION__, "no thread for crash reports: they are written where they happen");

	g.previous_filter = SetUnhandledExceptionFilter(on_unhandled_exception);
	g.previous_abort = std::signal(SIGABRT, on_abort);

	// A handler of the application's own decides what these are; most leave them to the C runtime, which ends the
	// process.
	g.owns_invalid_parameter = _get_invalid_parameter_handler() == nullptr;
	if (g.owns_invalid_parameter) _set_invalid_parameter_handler(on_invalid_parameter);
	g.owns_pure_call = _get_purecall_handler() == nullptr;
	if (g.owns_pure_call) _set_purecall_handler(on_pure_call);

	g.installed.store(true, std::memory_order_release);
	detail::crash_shared.reporting.store(g.writes_reports, std::memory_order_release);
	_installed = true;
	detail::use_crash_stack();

	if (g.writes_reports) core::log(__FUNCTION__, std::format("crash reports are written to {}", report_folder.text()));
}

platform::crash_reporter::~crash_reporter()
{
	if (!_installed) return;

	std::lock_guard lock(install_mutex);
	detail::crash_shared.reporting.store(false, std::memory_order_release);

	// Whatever replaced the filter since is left in place.
	if (const auto current = SetUnhandledExceptionFilter(g.previous_filter); current != on_unhandled_exception)
		SetUnhandledExceptionFilter(current);

	std::signal(SIGABRT, g.previous_abort == SIG_ERR ? SIG_DFL : g.previous_abort);
	if (g.owns_invalid_parameter && _get_invalid_parameter_handler() == on_invalid_parameter)
		_set_invalid_parameter_handler(nullptr);
	if (g.owns_pure_call && _get_purecall_handler() == on_pure_call) _set_purecall_handler(nullptr);

	g.installed.store(false, std::memory_order_release);

	// A report another thread is writing is let finish; one that never does keeps what it is using.
	if (g.thread != nullptr)
	{
		SetEvent(g.stop);
		if (WaitForSingleObject(g.thread, wait_for_report_ms) != WAIT_OBJECT_0) return;
		close_handle(g.thread);
	}

	g.thread_id = 0;
	close_handle(g.request);
	close_handle(g.done);
	close_handle(g.stop);
	close_handle(g.folder);
	g.writes_reports = false;
}

uint32_t platform::detail::crash_thread_id()
{
	return GetCurrentThreadId();
}

void platform::detail::use_crash_stack()
{
	thread_local bool guaranteed = false;
	if (guaranteed || !g.installed.load(std::memory_order_acquire)) return;
	guaranteed = true;

	// A guarantee already larger, which another library may have asked for, is kept.
	auto size = stack_guarantee_bytes;
	if (!SetThreadStackGuarantee(&size))
		core::log_once(__FUNCTION__, std::format("no stack kept for a crash: {}", platform::last_os_error()));
}
