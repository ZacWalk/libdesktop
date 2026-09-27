// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows crash handler (crash.h). An unhandled exception, abort, an invalid parameter and a pure virtual call
// are handed to the reporter thread started at install - and heap corruption, an overrun stack buffer and a raised
// fail-fast at their first sight, by a vectored handler, before a handler further down can end the process unreported. A
// __fastfail, and an abort or invalid parameter in a DLL's own static C runtime, reach none of these and are not reported.
// The reporter thread writes the report and then the minidump beside it, and then
// tells the application, while the thread that crashed waits for it, twenty seconds at most. Until both files are written it
// takes no lock and allocates nothing: the files are opened by name in the reports folder through the kernel's own calls,
// so a crash that holds the heap's lock is still reported. With no thread the report is written where the crash happened,
// and the application is not told. A notify-only reporter writes no files, and tells the application all the same. The
// report carries the crashed thread's stack, unwound from the exception's context by the modules' unwind data as the
// exception's own dispatch reads it, each frame named by the file its module was mapped from.

#include "app_win.h"
#include "../crash_internal.h"
#include "libdesktop/sys/crash.h"

#include <dbghelp.h>
#include <excpt.h>
#include <intrin.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <winternl.h>

enum
{
	SYS_CRASH_WIN_WAIT_MS = 20000,
	SYS_CRASH_WIN_NAME_CHARS = 512,
	SYS_CRASH_WIN_PATH_BYTES = 2048,
	SYS_CRASH_WIN_THREAD_BYTES = 128,
	SYS_CRASH_WIN_STAMP_BYTES = 64,
	SYS_CRASH_WIN_TAIL_MAX = SYS_CRASH_WIN_STAMP_BYTES + 16,
	SYS_CRASH_WIN_MODULE_CHARS = 512,
	SYS_CRASH_WIN_MODULE_BYTES = 256
};

// The codes the C runtime's fatal paths are reported under: abort as Windows names it, an invalid parameter as the C runtime
// does, and the pure virtual call, which Windows sees only as the abort after it.
static const DWORD SYS_CRASH_WIN_CODE_ABORT = 0x40000015u;
static const DWORD SYS_CRASH_WIN_CODE_INVALID_PARAMETER = 0xC0000417u;
static const DWORD SYS_CRASH_WIN_CODE_PURE_CALL = 0xE0505643u;
static const DWORD SYS_CRASH_WIN_CODE_CPP_EXCEPTION = 0xE06D7363u;
static const DWORD SYS_CRASH_WIN_CODE_HEAP_CORRUPTION = 0xC0000374u;
static const DWORD SYS_CRASH_WIN_CODE_STACK_BUFFER_OVERRUN = 0xC0000409u;
static const DWORD SYS_CRASH_WIN_CODE_FAIL_FAST = 0xC0000602u;

// FileRenameInformation and FileDispositionInformation, which NtSetInformationFile is asked for, and
// MemoryMappedFilenameInformation, which NtQueryVirtualMemory is asked for the file a module was mapped from.
enum
{
	SYS_CRASH_WIN_CLASS_RENAME = 10,
	SYS_CRASH_WIN_CLASS_DISPOSITION = 13,
	SYS_CRASH_WIN_CLASS_MAPPED_NAME = 2
};

typedef BOOL(WINAPI* write_dump_fn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                    PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
typedef NTSTATUS(NTAPI* nt_create_file_fn)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER,
                                           ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
typedef NTSTATUS(NTAPI* nt_set_information_fn)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
typedef NTSTATUS(NTAPI* nt_query_virtual_memory_fn)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
typedef LONG(WINAPI* rtl_get_version_fn)(OSVERSIONINFOW*);
typedef HRESULT(WINAPI* set_thread_description_fn)(HANDLE, PCWSTR);
typedef void(__cdecl* abort_fn)(int);

// What NtSetInformationFile takes for a rename: laid out as the kernel's FILE_RENAME_INFORMATION.
typedef struct win_rename_info
{
	BOOLEAN replace;
	HANDLE root;
	ULONG name_bytes;
	WCHAR name[SYS_CRASH_WIN_NAME_CHARS];
} win_rename_info;

// One report's names: the wide ones the kernel opens in the folder, and the UTF-8 paths the application is told of.
typedef struct win_names
{
	wchar_t text_part[SYS_CRASH_WIN_NAME_CHARS];
	wchar_t text[SYS_CRASH_WIN_NAME_CHARS];
	wchar_t dump_part[SYS_CRASH_WIN_NAME_CHARS];
	wchar_t dump[SYS_CRASH_WIN_NAME_CHARS];
	size_t text_part_len;
	size_t text_len;
	size_t dump_part_len;
	size_t dump_len;
	char text_path[SYS_CRASH_WIN_PATH_BYTES];
	char dump_path[SYS_CRASH_WIN_PATH_BYTES];
	size_t text_path_len;
	size_t dump_path_len;
} win_names;

// What NtQueryVirtualMemory writes for a module's file: the string's header, and its characters after it.
typedef union win_mapped_name
{
	UNICODE_STRING path;
	WCHAR room[SYS_CRASH_WIN_MODULE_CHARS];
} win_mapped_name;

// Everything the reporter reads, in static storage, filled at install. The crash fields are the one crash the thread that
// took it hands on, claimed by compare-and-swap.
static struct
{
	bool writes;
	bool owns_invalid_parameter;
	bool owns_pure_call;
	HANDLE folder;
	HANDLE thread;
	DWORD thread_id;
	HANDLE request;
	HANDLE done;
	HANDLE stop;
	ULONGLONG started_ticks;
	nt_create_file_fn nt_create_file;
	nt_set_information_fn nt_set_information;
	nt_query_virtual_memory_fn nt_query_virtual_memory;
	write_dump_fn write_dump;
	LPTOP_LEVEL_EXCEPTION_FILTER previous_filter;
	PVOID vectored;
	abort_fn previous_abort;
	unsigned int previous_abort_message; // _WRITE_ABORT_MSG, where it was set
	volatile LONG reporting_thread;
	EXCEPTION_POINTERS* pointers;
	DWORD crashed_thread;
	ULONG_PTR stack_low; // the crashed thread's stack, which bounds the walk of it
	ULONG_PTR stack_high;
	CONTEXT
	walk; // the crashed thread's context, copied: the walk unwinds the copy, and the minidump reads the original
	uint64_t frames[SYS_CRASH_FRAMES];
	char thread_name[SYS_CRASH_WIN_THREAD_BYTES];
	char folder_path[SYS_CRASH_WIN_PATH_BYTES];
	size_t folder_path_len;
	char name_prefix[SYS_CRASH_WIN_PATH_BYTES];
	size_t name_prefix_len;
	wchar_t wide_prefix[SYS_CRASH_WIN_NAME_CHARS];
	size_t wide_prefix_len;
	win_names names;
} win_crash;

static const char* exception_name(DWORD code)
{
	// The codes of sys's own and the C runtime's, which are not constant expressions here, come first.
	if (code == SYS_CRASH_WIN_CODE_HEAP_CORRUPTION)
	{
		return "STATUS_HEAP_CORRUPTION";
	}
	if (code == SYS_CRASH_WIN_CODE_STACK_BUFFER_OVERRUN)
	{
		return "STATUS_STACK_BUFFER_OVERRUN";
	}
	if (code == SYS_CRASH_WIN_CODE_FAIL_FAST)
	{
		return "STATUS_FAIL_FAST_EXCEPTION";
	}
	if (code == SYS_CRASH_WIN_CODE_ABORT)
	{
		return "SIGABRT";
	}
	if (code == SYS_CRASH_WIN_CODE_INVALID_PARAMETER)
	{
		return "STATUS_INVALID_CRUNTIME_PARAMETER";
	}
	if (code == SYS_CRASH_WIN_CODE_PURE_CALL)
	{
		return "PURE_VIRTUAL_CALL";
	}
	if (code == SYS_CRASH_WIN_CODE_CPP_EXCEPTION)
	{
		return "CPP_EXCEPTION";
	}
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
	default: return "unknown";
	}
}

// The access an access violation or a failed page-in was, numbered 1 a read, 2 a write, 3 an execute, as on Linux; 0 and
// no name where the system did not say.
static unsigned access_kind(ULONG_PTR kind, const char** name)
{
	switch (kind)
	{
	case EXCEPTION_READ_FAULT: *name = "read"; return 1;
	case EXCEPTION_WRITE_FAULT: *name = "write"; return 2;
	case EXCEPTION_EXECUTE_FAULT: *name = "execute"; return 3;
	default: *name = ""; return 0;
	}
}

static bool has_access_address(const EXCEPTION_RECORD* record)
{
	return (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
	       record->NumberParameters >= 2;
}

static void file_sink(void* ctx, const dd_view_u8 bytes)
{
	HANDLE file = (HANDLE)ctx;
	const uint8_t* data = bytes.p;
	size_t len = bytes.len;
	while (len != 0)
	{
		DWORD written = 0;
		const DWORD chunk = len > (1u << 20) ? (1u << 20) : (DWORD)len;
		if (!WriteFile(file, data, chunk, &written, NULL) || written == 0)
		{
			return;
		}
		data += written;
		len -= written;
	}
}

// The name of a file in the reports folder, opened by its name there through the kernel, so no path is turned into the
// kernel's form (that takes the heap's lock).
static HANDLE create_in_folder(const wchar_t* name, size_t length, ACCESS_MASK access)
{
	UNICODE_STRING object_name;
	object_name.Buffer = (PWSTR)name;
	object_name.Length = (USHORT)(length * sizeof(wchar_t));
	object_name.MaximumLength = object_name.Length;

	OBJECT_ATTRIBUTES attributes;
	InitializeObjectAttributes(&attributes, &object_name, OBJ_CASE_INSENSITIVE, win_crash.folder, NULL);

	IO_STATUS_BLOCK status;
	memset(&status, 0, sizeof status);
	HANDLE file = NULL;
	const NTSTATUS result = win_crash.nt_create_file(&file, access | DELETE | SYNCHRONIZE, &attributes, &status, NULL,
	                                                 FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_CREATE,
	                                                 FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
	return result >= 0 ? file : NULL;
}

static bool rename_open_file(HANDLE file, const wchar_t* name, size_t length)
{
	if (length > SYS_CRASH_WIN_NAME_CHARS)
	{
		return false;
	}
	win_rename_info info;
	memset(&info, 0, sizeof info);
	info.name_bytes = (ULONG)(length * sizeof(wchar_t));
	memcpy(info.name, name, length * sizeof(wchar_t));

	IO_STATUS_BLOCK status;
	memset(&status, 0, sizeof status);
	const ULONG size = (ULONG)(offsetof(win_rename_info, name) + info.name_bytes);
	return win_crash.nt_set_information(file, &status, &info, size, SYS_CRASH_WIN_CLASS_RENAME) >= 0;
}

static void delete_open_file(HANDLE file)
{
	BOOLEAN remove_it = TRUE;
	IO_STATUS_BLOCK status;
	memset(&status, 0, sizeof status);
	win_crash.nt_set_information(file, &status, &remove_it, sizeof remove_it, SYS_CRASH_WIN_CLASS_DISPOSITION);
}

// NOLINTBEGIN(bugprone-signal-handler): abort's handler writes the report, on the thread that called abort, as the C
// runtime calls it; what the report calls is chosen to work in a process that is ending.

// Text built in the reporter after a crash, without the C runtime's formatting, which may take locale state the crashed
// thread holds: appends to out, cap bytes with room kept for the terminator, and cuts what does not fit.
static void crash_put(char* out, const size_t cap, size_t* at, const char* text, const size_t len)
{
	for (size_t i = 0; i < len && *at + 1 < cap; ++i)
	{
		out[(*at)++] = text[i];
	}
	out[*at] = 0;
}

static void crash_put_cstr(char* out, const size_t cap, size_t* at, const char* text)
{
	crash_put(out, cap, at, text, strlen(text));
}

// value in decimal, at least min_digits, zeros before it.
static void crash_put_decimal(char* out, const size_t cap, size_t* at, uint64_t value, const size_t min_digits)
{
	char digits[24];
	size_t n = 0;
	do
	{
		digits[n++] = (char)('0' + value % 10);
		value /= 10;
	} while (value != 0 && n < sizeof digits);
	while (n < min_digits && n < sizeof digits)
	{
		digits[n++] = '0';
	}
	while (n > 0)
	{
		crash_put(out, cap, at, &digits[--n], 1);
	}
}

// The stamp of a report, YYYYMMDD-HHMMSS-<process>, and each name is that with its extension.
static size_t stamp_text(const SYSTEMTIME* time, DWORD process, char* out)
{
	size_t at = 0;
	out[0] = 0;
	crash_put_decimal(out, SYS_CRASH_WIN_STAMP_BYTES, &at, time->wYear, 4);
	crash_put_decimal(out, SYS_CRASH_WIN_STAMP_BYTES, &at, time->wMonth, 2);
	crash_put_decimal(out, SYS_CRASH_WIN_STAMP_BYTES, &at, time->wDay, 2);
	crash_put(out, SYS_CRASH_WIN_STAMP_BYTES, &at, "-", 1);
	crash_put_decimal(out, SYS_CRASH_WIN_STAMP_BYTES, &at, time->wHour, 2);
	crash_put_decimal(out, SYS_CRASH_WIN_STAMP_BYTES, &at, time->wMinute, 2);
	crash_put_decimal(out, SYS_CRASH_WIN_STAMP_BYTES, &at, time->wSecond, 2);
	crash_put(out, SYS_CRASH_WIN_STAMP_BYTES, &at, "-", 1);
	crash_put_decimal(out, SYS_CRASH_WIN_STAMP_BYTES, &at, process, 1);
	return at;
}

// The path the application is told of: the folder, then the name in it.
static size_t report_path(char* out, const size_t cap, const char* stamp, const size_t stamp_len, const char* extension)
{
	size_t at = 0;
	out[0] = 0;
	crash_put(out, cap, &at, win_crash.folder_path, win_crash.folder_path_len);
	crash_put(out, cap, &at, "\\", 1);
	crash_put(out, cap, &at, win_crash.name_prefix, win_crash.name_prefix_len);
	crash_put(out, cap, &at, stamp, stamp_len);
	crash_put_cstr(out, cap, &at, extension);
	return at;
}

static void make_names(const SYSTEMTIME* time, DWORD process)
{
	char stamp[SYS_CRASH_WIN_STAMP_BYTES];
	const size_t stamp_len = stamp_text(time, process, stamp);
	win_names* names = &win_crash.names;

	static const char* const extensions[4] = {".txt.part", ".txt", ".dmp.part", ".dmp"};
	wchar_t* const wide[4] = {names->text_part, names->text, names->dump_part, names->dump};
	size_t* const wide_len[4] = {&names->text_part_len, &names->text_len, &names->dump_part_len, &names->dump_len};
	const size_t prefix_len = win_crash.wide_prefix_len < SYS_CRASH_WIN_NAME_CHARS ? win_crash.wide_prefix_len
	                                                                               : SYS_CRASH_WIN_NAME_CHARS;
	const size_t tail_room = SYS_CRASH_WIN_NAME_CHARS - prefix_len;

	for (size_t i = 0; i < 4; ++i)
	{
		char tail[SYS_CRASH_WIN_TAIL_MAX];
		size_t tail_len = 0;
		crash_put(tail, sizeof tail, &tail_len, stamp, stamp_len);
		crash_put_cstr(tail, sizeof tail, &tail_len, extensions[i]);
		const size_t copy_len = tail_len < tail_room ? tail_len : tail_room;

		if (prefix_len != 0)
		{
			memcpy(wide[i], win_crash.wide_prefix, prefix_len * sizeof(wchar_t));
		}
		for (size_t k = 0; k < copy_len; ++k)
		{
			wide[i][prefix_len + k] = (wchar_t)(unsigned char)tail[k];
		}
		*wide_len[i] = prefix_len + copy_len;
	}

	names->text_path_len = report_path(names->text_path, sizeof names->text_path, stamp, stamp_len, extensions[1]);
	names->dump_path_len = report_path(names->dump_path, sizeof names->dump_path, stamp, stamp_len, extensions[3]);
}
static int64_t unix_seconds(const FILETIME* time)
{
	const uint64_t ticks = ((uint64_t)time->dwHighDateTime << 32) | time->dwLowDateTime;
	const uint64_t ticks_1970 = 116444736000000000ULL;
	return ticks > ticks_1970 ? (int64_t)((ticks - ticks_1970) / 10000000ULL) : 0;
}

// Where a context is: its program counter and its stack pointer.
static void context_registers(const CONTEXT* context, uint64_t* pc, uint64_t* sp)
{
#if defined(_M_X64)
	*pc = context->Rip;
	*sp = context->Rsp;
#elif defined(_M_ARM64)
	*pc = context->Pc;
	*sp = context->Sp;
#elif defined(_M_IX86)
	*pc = context->Eip;
	*sp = context->Esp;
#else
	(void)context;
	*pc = 0;
	*sp = 0;
#endif
}

static void write_registers(sys_crash_writer* w, const CONTEXT* context)
{
	uint64_t pc = 0;
	uint64_t sp = 0;
	context_registers(context, &pc, &sp);
	sys_crash_writer_text(w, "\npc: 0x");
	sys_crash_writer_hex(w, pc, 16);
	sys_crash_writer_text(w, "\nsp: 0x");
	sys_crash_writer_hex(w, sp, 16);
}

// The base of the module that holds pc - the executable or a library the system mapped - or 0 where none does.
static uint64_t module_base(uint64_t pc)
{
	MEMORY_BASIC_INFORMATION info;
	if (VirtualQuery((LPCVOID)(uintptr_t)pc, &info, sizeof info) != sizeof info || info.Type != MEM_IMAGE)
	{
		return 0;
	}
	return (uint64_t)(uintptr_t)info.AllocationBase;
}

// Unwinds context a frame at a time, as the exception's dispatch does, adding each pc to frames and counting it in *count as
// it goes, so that a fault part way keeps the frames found. It reads the stack only between low and high, and stops where
// the stack ends, where a frame does not move up it, and at a return address that no module holds.
static void unwind(CONTEXT* context, ULONG_PTR low, ULONG_PTR high, uint64_t* frames, size_t cap, size_t* count)
{
#if defined(_M_X64) || defined(_M_ARM64)
	while (*count < cap)
	{
		uint64_t pc = 0;
		uint64_t sp = 0;
		context_registers(context, &pc, &sp);
		if (pc == 0 || sp < low || sp >= high || (*count != 0 && module_base(pc) == 0))
		{
			return;
		}
		frames[(*count)++] = pc;

		DWORD64 image_base = 0;
		PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(pc, &image_base, NULL);
		if (entry != NULL)
		{
			PVOID handler_data = NULL;
			DWORD64 establisher = 0;
			(void)RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, pc, entry, context, &handler_data, &establisher,
			                       NULL);
		}
		else
		{
			// A leaf function keeps nothing on the stack: its return address is on top of it on x64, and in the link
			// register on ARM64.
#if defined(_M_X64)
			if (sp + sizeof(DWORD64) > high)
			{
				return;
			}
			context->Rip = *(const DWORD64*)(uintptr_t)sp;
			context->Rsp = sp + sizeof(DWORD64);
#else
			context->Pc = context->Lr;
#endif
		}

		uint64_t next_pc = 0;
		uint64_t next_sp = 0;
		context_registers(context, &next_pc, &next_sp);
		if (next_sp < sp || (next_sp == sp && next_pc == pc))
		{
			return;
		}
	}
#else
	// x86 unwinds by frame pointer, which an optimized build need not keep: the context's own pc is all that is sure.
	(void)low;
	(void)high;
	uint64_t pc = 0;
	uint64_t sp = 0;
	context_registers(context, &pc, &sp);
	if (*count < cap && pc != 0)
	{
		frames[(*count)++] = pc;
	}
#endif
}

// The stack from context outward into frames: its count. context is the caller's copy, which the walk changes. A fault while
// reading a broken stack ends the walk with the frames found before it.
static size_t walk_stack(CONTEXT* context, ULONG_PTR low, ULONG_PTR high, uint64_t* frames, size_t cap)
{
	size_t count = 0;
	__try
	{
		unwind(context, low, high, frames, cap, &count);
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
	}
	return count;
}

// The file name of the module at base, from the path the system mapped it from, written as UTF-8 into name: its length, 0
// where the system does not say or the name does not fit.
static size_t module_file_name(nt_query_virtual_memory_fn query, uint64_t base, char* name, size_t cap)
{
	win_mapped_name mapped;
	SIZE_T returned = 0;
	if (query == NULL || query(GetCurrentProcess(), (PVOID)(uintptr_t)base, SYS_CRASH_WIN_CLASS_MAPPED_NAME, &mapped,
	                           sizeof mapped, &returned) < 0)
	{
		return 0;
	}

	// The characters follow the header in the room given; a string the system placed anywhere else is not read.
	const uintptr_t room = (uintptr_t)mapped.room;
	const uintptr_t at = (uintptr_t)mapped.path.Buffer;
	const size_t length = mapped.path.Length / sizeof(WCHAR);
	if (at < room || at > room + sizeof mapped.room || length > (room + sizeof mapped.room - at) / sizeof(WCHAR))
	{
		return 0;
	}
	const WCHAR* path = mapped.path.Buffer;
	size_t start = length;
	while (start != 0 && path[start - 1] != L'\\')
	{
		--start;
	}
	const int written = WideCharToMultiByte(CP_UTF8, 0, path + start, (int)(length - start), name, (int)cap, NULL,
	                                        NULL);
	return written > 0 ? (size_t)written : 0;
}

// The frames' lines, as sys_crash_platform_write_frames writes them, with each module named by query.
static void write_frames(sys_crash_writer* w, const uint64_t* frames, size_t count, nt_query_virtual_memory_fn query)
{
	char name[SYS_CRASH_WIN_MODULE_BYTES];
	for (size_t i = 0; i < count; ++i)
	{
		const uint64_t base = module_base(frames[i]);
		const size_t length = base != 0 ? module_file_name(query, base, name, sizeof name) : 0;
		sys_crash_writer_text(w, "\nframe: ");
		if (length != 0)
		{
			sys_crash_writer_put(w, (dd_view_u8){(const uint8_t*)name, length});
			sys_crash_writer_text(w, "+0x");
			sys_crash_writer_hex(w, frames[i] - base, 1);
		}
		else
		{
			sys_crash_writer_text(w, "0x");
			sys_crash_writer_hex(w, frames[i], 16);
		}
	}
}

size_t sys_crash_platform_frames(uint64_t* frames, size_t cap)
{
	CONTEXT context;
	ULONG_PTR low = 0;
	ULONG_PTR high = 0;
	RtlCaptureContext(&context);
	GetCurrentThreadStackLimits(&low, &high);
	return walk_stack(&context, low, high, frames, cap);
}

void sys_crash_platform_write_frames(sys_crash_writer* w, const uint64_t* frames, size_t count)
{
	const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
	const nt_query_virtual_memory_fn query = ntdll != NULL
	                                             ? (nt_query_virtual_memory_fn)GetProcAddress(ntdll,
	                                                                                          "NtQueryVirtualMemory")
	                                             : NULL;
	write_frames(w, frames, count, query);
}

// The report's own lines, the shared sections and the end. The crashed thread's state is read from the pointers it handed on.
static bool write_text_report(const FILETIME* now, DWORD process)
{
	HANDLE file = create_in_folder(win_crash.names.text_part, win_crash.names.text_part_len, GENERIC_WRITE);
	if (file == NULL)
	{
		return false;
	}

	const EXCEPTION_RECORD* record = win_crash.pointers->ExceptionRecord;
	sys_crash_writer writer;
	sys_crash_writer_init(&writer, file_sink, file);
	sys_crash_writer_text(&writer, "libdesktop crash report 1\n");

	sys_crash_writer_put(&writer, dd_string_bytes(sys_crash_state_header()));

	sys_crash_writer_text(&writer, "process: ");
	sys_crash_writer_decimal(&writer, process);
	sys_crash_writer_text(&writer, "\ntime: ");
	sys_crash_writer_signed(&writer, unix_seconds(now));
	sys_crash_writer_text(&writer, "\nuptime: ");
	sys_crash_writer_decimal(&writer, (GetTickCount64() - win_crash.started_ticks) / 1000);
	sys_crash_writer_text(&writer, "\nsignal: 0x");
	sys_crash_writer_hex(&writer, record->ExceptionCode, 8);
	sys_crash_writer_text(&writer, " ");
	sys_crash_writer_text(&writer, exception_name(record->ExceptionCode));

	if (has_access_address(record))
	{
		const char* name = "";
		const unsigned kind = access_kind(record->ExceptionInformation[0], &name);
		sys_crash_writer_text(&writer, "\ncode: ");
		sys_crash_writer_decimal(&writer, kind);
		if (name[0] != 0)
		{
			sys_crash_writer_text(&writer, " ");
			sys_crash_writer_text(&writer, name);
		}
		sys_crash_writer_text(&writer, "\naddress: 0x");
		sys_crash_writer_hex(&writer, (uint64_t)record->ExceptionInformation[1], 16);

		// Why a page could not be read in: the file it maps was on a drive that went away, or could not be read.
		if (record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR && record->NumberParameters >= 3)
		{
			sys_crash_writer_text(&writer, "\nio-status: 0x");
			sys_crash_writer_hex(&writer, (uint64_t)record->ExceptionInformation[2], 8);
		}
	}

	sys_crash_writer_text(&writer, "\nthread: ");
	sys_crash_writer_decimal(&writer, win_crash.crashed_thread);
	if (win_crash.thread_name[0] != 0)
	{
		sys_crash_writer_text(&writer, "\nthread-name: ");
		sys_crash_writer_text(&writer, win_crash.thread_name);
	}
	write_registers(&writer, win_crash.pointers->ContextRecord);
	memcpy(&win_crash.walk, win_crash.pointers->ContextRecord, sizeof win_crash.walk);
	const size_t frames = walk_stack(&win_crash.walk, win_crash.stack_low, win_crash.stack_high, win_crash.frames,
	                                 SYS_CRASH_FRAMES);
	write_frames(&writer, win_crash.frames, frames, win_crash.nt_query_virtual_memory);
	sys_crash_write_check(&writer, win_crash.crashed_thread);
	sys_crash_writer_text(&writer, "\n");

	sys_crash_write_shared(&writer);
	sys_crash_writer_text(&writer, "-- end\n");
	sys_crash_writer_finish(&writer);
	const bool renamed = rename_open_file(file, win_crash.names.text, win_crash.names.text_len);
	CloseHandle(file);
	return renamed;
}

// The minidump beside the report, named once it is whole.
static bool write_dump(DWORD process)
{
	if (win_crash.write_dump == NULL)
	{
		return false;
	}
	HANDLE file = create_in_folder(win_crash.names.dump_part, win_crash.names.dump_part_len,
	                               GENERIC_READ | GENERIC_WRITE);
	if (file == NULL)
	{
		return false;
	}

	MINIDUMP_EXCEPTION_INFORMATION exception;
	memset(&exception, 0, sizeof exception);
	exception.ThreadId = win_crash.crashed_thread;
	exception.ExceptionPointers = win_crash.pointers;
	exception.ClientPointers = FALSE;

	// The data of every module, the handles, the memory the stacks point at, and the threads and modules there were: what
	// places a crash, without the whole of the process's memory.
	const MINIDUMP_TYPE type = (MINIDUMP_TYPE)(MiniDumpWithDataSegs | MiniDumpWithHandleData | MiniDumpScanMemory |
	                                           MiniDumpWithUnloadedModules | MiniDumpWithThreadInfo |
	                                           MiniDumpIgnoreInaccessibleMemory);
	bool written = win_crash.write_dump(GetCurrentProcess(), process, file, type, &exception, NULL, NULL) != FALSE;
	written = written && rename_open_file(file, win_crash.names.dump, win_crash.names.dump_len);
	if (!written)
	{
		delete_open_file(file);
	}
	CloseHandle(file);
	return written;
}

// What the reporter does with a crash: the report and the minidump where reports are written, and then the application,
// which may wait on locks the crashed thread holds - the files are written by then. The application is told only when
// notify is set, which the reporter's thread does; the crashed thread, reporting for itself, does not.
static void report(bool notify)
{
	const DWORD process = GetCurrentProcessId();
	FILETIME now_file;
	GetSystemTimeAsFileTime(&now_file);
	SYSTEMTIME now;
	FileTimeToSystemTime(&now_file, &now);

	sys_crash_info info;
	memset(&info, 0, sizeof info);
	info.thread = win_crash.crashed_thread;

	if (win_crash.writes)
	{
		make_names(&now, process);
		if (write_text_report(&now_file, process))
		{
			info.report = dd_string_make((const uint8_t*)win_crash.names.text_path, win_crash.names.text_path_len);
			if (write_dump(process))
			{
				info.dump = dd_string_make((const uint8_t*)win_crash.names.dump_path, win_crash.names.dump_path_len);
			}
		}
	}
	if (notify)
	{
		sys_crash_notify_application(&info);
	}
}

static DWORD WINAPI reporter_main(LPVOID unused)
{
	HANDLE waits[2];
	(void)unused;
	waits[0] = win_crash.request;
	waits[1] = win_crash.stop;
	if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0)
	{
		report(true);
	}
	SetEvent(win_crash.done);
	return 0;
}

// The crashed thread's name, read lock-free from the table updated by sys_thread_set_name, without taking the heap lock.
static void copy_thread_name(void)
{
	win_crash.thread_name[0] = 0;
	(void)sys_win_thread_name((uint32_t)win_crash.crashed_thread, win_crash.thread_name, sizeof win_crash.thread_name);
}

// The crashed thread's part: it claims the crash, hands it on and waits for the report, a bounded time. Only one crash is
// reported: a thread that crashes while another's is written waits for it, and one that crashes again while its own is
// handled has nothing to wait for.
static void hand_off(EXCEPTION_POINTERS* pointers)
{
	const DWORD thread = GetCurrentThreadId();

	// The reporter itself crashed: its report is not to be had, and the thread that waits for it gives up in time.
	if (thread == win_crash.thread_id)
	{
		return;
	}

	const LONG previous = InterlockedCompareExchange(&win_crash.reporting_thread, (LONG)thread, 0);
	if (previous != 0)
	{
		if ((DWORD)previous != thread)
		{
			WaitForSingleObject(win_crash.done, SYS_CRASH_WIN_WAIT_MS);
		}
		return;
	}

	win_crash.pointers = pointers;
	win_crash.crashed_thread = thread;
	GetCurrentThreadStackLimits(&win_crash.stack_low, &win_crash.stack_high);
	copy_thread_name();

	if (win_crash.thread != NULL && SetEvent(win_crash.request) != FALSE)
	{
		WaitForSingleObject(win_crash.done, SYS_CRASH_WIN_WAIT_MS);
		return;
	}

	// No reporter to hand it to: written here, where a stack that has overflowed would not have the room.
	if (pointers->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW)
	{
		report(false);
	}
	if (win_crash.done != NULL)
	{
		SetEvent(win_crash.done);
	}
}

static LONG WINAPI on_unhandled_exception(EXCEPTION_POINTERS* pointers)
{
	hand_off(pointers);
	// Windows takes it from here as it would have: Error Reporting records the crash and the process ends with its code.
	return EXCEPTION_CONTINUE_SEARCH;
}

// The first look at every exception, for the codes that end the process without reaching the unhandled filter once
// handlers are searched: heap corruption, an overrun stack buffer and a raised fail-fast, which a handler further down
// cannot recover from. The rest pass by untouched. A __fastfail itself raises nothing in the process, and a C runtime
// other than the program's own (a DLL's static copy) has its own abort: neither reaches a handler here.
static LONG WINAPI on_vectored_exception(EXCEPTION_POINTERS* pointers)
{
	const DWORD code = pointers->ExceptionRecord->ExceptionCode;
	if (code == SYS_CRASH_WIN_CODE_HEAP_CORRUPTION || code == SYS_CRASH_WIN_CODE_STACK_BUFFER_OVERRUN ||
	    code == SYS_CRASH_WIN_CODE_FAIL_FAST)
	{
		hand_off(pointers);
	}
	return EXCEPTION_CONTINUE_SEARCH;
}

static LONG take_fatal(EXCEPTION_POINTERS* pointers)
{
	hand_off(pointers);
	return EXCEPTION_EXECUTE_HANDLER;
}

// Reports what the C runtime is about to end the process for, raised where it was found, so the minidump has the stack of
// the thread that found it.
static void report_fatal(DWORD code)
{
	__try
	{
		RaiseException(code, EXCEPTION_NONCONTINUABLE, 0, NULL);
	}
	__except (take_fatal(GetExceptionInformation()))
	{
	}
}

static bool is_function_handler(abort_fn handler)
{
	return handler != SIG_DFL && handler != SIG_IGN && handler != SIG_ERR;
}

// abort, which the process ends with: reported, given to whatever handled it before, and then the process ends as abort
// would have ended it.
static void __cdecl on_abort(int signal_number)
{
	report_fatal(SYS_CRASH_WIN_CODE_ABORT);
	if (is_function_handler(win_crash.previous_abort) && win_crash.previous_abort != on_abort)
	{
		win_crash.previous_abort(signal_number);
	}
	if ((_set_abort_behavior(0, 0) & _CALL_REPORTFAULT) != 0)
	{
		__fastfail(FAST_FAIL_FATAL_APP_EXIT);
	}
	_exit(3);
}

// NOLINTEND(bugprone-signal-handler)

static void __cdecl on_invalid_parameter(const wchar_t* expression, const wchar_t* function, const wchar_t* file,
                                         unsigned line, uintptr_t reserved)
{
	(void)expression;
	(void)function;
	(void)file;
	(void)line;
	(void)reserved;
	report_fatal(SYS_CRASH_WIN_CODE_INVALID_PARAMETER);
	__fastfail(FAST_FAIL_INVALID_ARG);
}

// The C runtime aborts once this returns, which is not reported again.
static void __cdecl on_pure_call(void)
{
	report_fatal(SYS_CRASH_WIN_CODE_PURE_CALL);
}

#if defined(_M_ARM64)
static const char sys_crash_win_arch[] = "arm64";
#elif defined(_M_X64)
static const char sys_crash_win_arch[] = "x64";
#elif defined(_M_IX86)
static const char sys_crash_win_arch[] = "x86";
#else
static const char sys_crash_win_arch[] = "unknown";
#endif

// The program's identity, as a symbol server knows it: the PDB by its GUID and age, and the image by its time stamp and size.
typedef struct win_identity
{
	char build_id[64];
	char image_key[32];
	uintptr_t base;
} win_identity;

static void read_identity(win_identity* id)
{
	memset(id, 0, sizeof *id);
	const BYTE* base = (const BYTE*)GetModuleHandleW(NULL);
	id->base = (uintptr_t)base;
	if (base == NULL)
	{
		return;
	}

	const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
	if (dos->e_magic != IMAGE_DOS_SIGNATURE)
	{
		return;
	}
	const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
	if (nt->Signature != IMAGE_NT_SIGNATURE)
	{
		return;
	}
	snprintf(id->image_key, sizeof id->image_key, "%08lX%lx", (unsigned long)nt->FileHeader.TimeDateStamp,
	         (unsigned long)nt->OptionalHeader.SizeOfImage);

	const IMAGE_DATA_DIRECTORY directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
	if (directory.VirtualAddress == 0)
	{
		return;
	}
	const IMAGE_DEBUG_DIRECTORY* entries = (const IMAGE_DEBUG_DIRECTORY*)(base + directory.VirtualAddress);
	const size_t count = directory.Size / sizeof(IMAGE_DEBUG_DIRECTORY);
	for (size_t i = 0; i < count; ++i)
	{
		const IMAGE_DEBUG_DIRECTORY* entry = &entries[i];
		// "RSDS", then the GUID and the age, then the PDB's name.
		if (entry->Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry->AddressOfRawData == 0 || entry->SizeOfData < 24)
		{
			continue;
		}
		const BYTE* record = base + entry->AddressOfRawData;
		if (memcmp(record, "RSDS", 4) != 0)
		{
			continue;
		}

		GUID guid;
		DWORD age = 0;
		memcpy(&guid, record + 4, sizeof guid);
		memcpy(&age, record + 20, sizeof age);
		snprintf(id->build_id, sizeof id->build_id, "%08lX%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%lx",
		         (unsigned long)guid.Data1, (unsigned)guid.Data2, (unsigned)guid.Data3, (unsigned)guid.Data4[0],
		         (unsigned)guid.Data4[1], (unsigned)guid.Data4[2], (unsigned)guid.Data4[3], (unsigned)guid.Data4[4],
		         (unsigned)guid.Data4[5], (unsigned)guid.Data4[6], (unsigned)guid.Data4[7], (unsigned long)age);
		return;
	}
}

// The lines of the header only Windows knows: the system, the build (the configured one, else the PDB's), the image's key
// where it has one, and where the program is loaded.
void sys_crash_platform_header(dd_string configured_build_id, ld_string_buf* b)
{
	char line[512];
	char system[64];

	OSVERSIONINFOW version;
	memset(&version, 0, sizeof version);
	version.dwOSVersionInfoSize = sizeof version;
	const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
	const rtl_get_version_fn get_version = ntdll != NULL ? (rtl_get_version_fn)GetProcAddress(ntdll, "RtlGetVersion")
	                                                     : NULL;
	if (get_version == NULL || get_version(&version) != 0)
	{
		snprintf(system, sizeof system, "Windows");
	}
	else
	{
		snprintf(system, sizeof system, "Windows %lu.%lu.%lu", version.dwMajorVersion, version.dwMinorVersion,
		         version.dwBuildNumber);
	}
	snprintf(line, sizeof line, "system: %s %s\n", system, sys_crash_win_arch);
	ld_string_buf_add(b, dd_string_cstr(line));

	win_identity identity;
	read_identity(&identity);
	if (configured_build_id.len != 0)
	{
		ld_string_buf_add(b, dd_string_cstr("build-id: "));
		ld_string_buf_add(b, configured_build_id);
		ld_string_buf_add(b, dd_string_cstr("\n"));
	}
	else
	{
		snprintf(line, sizeof line, "build-id: %s\n", identity.build_id[0] != 0 ? identity.build_id : "none");
		ld_string_buf_add(b, dd_string_cstr(line));
	}
	if (identity.image_key[0] != 0)
	{
		snprintf(line, sizeof line, "image-key: %s\n", identity.image_key);
		ld_string_buf_add(b, dd_string_cstr(line));
	}
	snprintf(line, sizeof line, "load-base: 0x%llx\n", (unsigned long long)identity.base);
	ld_string_buf_add(b, dd_string_cstr(line));
}

// The reporter's folder handle, the kernel's file calls and the dbghelp minidump writer, ready for a crash. False where any
// but the minidump writer is missing; install then fails, and the caller decides whether to go on without it.
static bool prepare_reporter(void)
{
	const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
	if (ntdll == NULL)
	{
		return false;
	}
	win_crash.nt_create_file = (nt_create_file_fn)GetProcAddress(ntdll, "NtCreateFile");
	win_crash.nt_set_information = (nt_set_information_fn)GetProcAddress(ntdll, "NtSetInformationFile");
	// The report names the modules of the crashed stack by it where it is there, and writes bare addresses where not.
	win_crash.nt_query_virtual_memory = (nt_query_virtual_memory_fn)GetProcAddress(ntdll, "NtQueryVirtualMemory");
	if (win_crash.nt_create_file == NULL || win_crash.nt_set_information == NULL)
	{
		return false;
	}

	wchar_t folder[SYS_CRASH_WIN_PATH_BYTES];
	if (!app_win_wide(ld_string_make((const uint8_t*)win_crash.folder_path, win_crash.folder_path_len), folder,
	                  SYS_CRASH_WIN_PATH_BYTES))
	{
		return false;
	}
	win_crash.folder = CreateFileW(folder, FILE_LIST_DIRECTORY | FILE_ADD_FILE | FILE_TRAVERSE | SYNCHRONIZE,
	                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
	                               FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (win_crash.folder == INVALID_HANDLE_VALUE)
	{
		win_crash.folder = NULL;
		return false;
	}

	if (!app_win_wide(ld_string_make((const uint8_t*)win_crash.name_prefix, win_crash.name_prefix_len),
	                  win_crash.wide_prefix, SYS_CRASH_WIN_NAME_CHARS))
	{
		return false;
	}
	win_crash.wide_prefix_len = wcslen(win_crash.wide_prefix);
	if (win_crash.wide_prefix_len + SYS_CRASH_WIN_TAIL_MAX > SYS_CRASH_WIN_NAME_CHARS)
	{
		return false;
	}

	// The system's dbghelp, never one beside the program.
	HMODULE dbghelp = LoadLibraryExW(L"dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (dbghelp == NULL)
	{
		dbghelp = LoadLibraryW(L"dbghelp.dll");
	}
	win_crash.write_dump = dbghelp != NULL ? (write_dump_fn)GetProcAddress(dbghelp, "MiniDumpWriteDump") : NULL;
	return true;
}

dd_status sys_crash_platform_install(dd_error* error)
{
	// The reporter keeps its own copies of the folder and of the report names' prefix, which the portable state holds.
	static const char crash_infix[] = "-crash-";
	const dd_string folder = sys_crash_state_folder();
	const dd_string stem = sys_crash_state_stem();
	if (folder.len == 0 || folder.len >= sizeof win_crash.folder_path ||
	    stem.len + sizeof crash_infix >= sizeof win_crash.name_prefix)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the crash report folder cannot be named"));
		return DD_INVALID_ARGUMENT;
	}
	memset(&win_crash, 0, sizeof win_crash);
	memcpy(win_crash.folder_path, folder.p, folder.len);
	win_crash.folder_path_len = folder.len;
	if (stem.len != 0)
	{
		memcpy(win_crash.name_prefix, stem.p, stem.len);
	}
	memcpy(win_crash.name_prefix + stem.len, crash_infix, sizeof crash_infix - 1);
	win_crash.name_prefix_len = stem.len + sizeof crash_infix - 1;
	win_crash.started_ticks = GetTickCount64();
	// A notify-only reporter writes nothing, so it needs none of the calls a report is written with.
	if (sys_crash_state_writes() && !prepare_reporter())
	{
		if (win_crash.folder != NULL)
		{
			CloseHandle(win_crash.folder);
		}
		memset(&win_crash, 0, sizeof win_crash);
		(void)dd_fail(error, DD_UNSUPPORTED,
		              dd_string_cstr("the system does not provide the calls a crash report needs"));
		return DD_UNSUPPORTED;
	}
	win_crash.writes = sys_crash_state_writes();
	sys_win_keep_crash_stack();

	// The thread is started before the handlers are set, so a crash that comes at once finds it. Without one, a crash is
	// reported where it happens.
	win_crash.request = CreateEventW(NULL, FALSE, FALSE, NULL);
	win_crash.done = CreateEventW(NULL, TRUE, FALSE, NULL);
	win_crash.stop = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (win_crash.request != NULL && win_crash.done != NULL && win_crash.stop != NULL)
	{
		win_crash.thread = CreateThread(NULL, 0, reporter_main, NULL, 0, &win_crash.thread_id);
	}
	if (win_crash.thread == NULL)
	{
		win_crash.thread_id = 0;
	}

	const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
	if (kernel32 != NULL)
	{
		const set_thread_description_fn set_description = (set_thread_description_fn)
			GetProcAddress(kernel32, "SetThreadDescription");
		if (set_description != NULL && win_crash.thread != NULL)
		{
			set_description(win_crash.thread, L"crash reporter");
		}
	}

	win_crash.previous_filter = SetUnhandledExceptionFilter(on_unhandled_exception);
	win_crash.vectored = AddVectoredExceptionHandler(1, on_vectored_exception);
	win_crash.previous_abort = signal(SIGABRT, on_abort);
	// The Debug runtime shows its message box before it raises the signal: the crash would wait, unreported, for a press.
	win_crash.previous_abort_message = _set_abort_behavior(0, _WRITE_ABORT_MSG) & _WRITE_ABORT_MSG;

	// A handler of the application's own decides these; most leave them to the C runtime, which ends the process.
	win_crash.owns_invalid_parameter = _get_invalid_parameter_handler() == NULL;
	if (win_crash.owns_invalid_parameter)
	{
		_set_invalid_parameter_handler(on_invalid_parameter);
	}
	win_crash.owns_pure_call = _get_purecall_handler() == NULL;
	if (win_crash.owns_pure_call)
	{
		_set_purecall_handler(on_pure_call);
	}
	return DD_OK;
}

void sys_crash_platform_uninstall(void)
{
	// Whatever replaced the filter since is left in place.
	const LPTOP_LEVEL_EXCEPTION_FILTER current = SetUnhandledExceptionFilter(win_crash.previous_filter);
	if (current != on_unhandled_exception)
	{
		SetUnhandledExceptionFilter(current);
	}
	if (win_crash.vectored != NULL)
	{
		RemoveVectoredExceptionHandler(win_crash.vectored);
	}

	signal(SIGABRT, win_crash.previous_abort == SIG_ERR ? SIG_DFL : win_crash.previous_abort);
	(void)_set_abort_behavior(win_crash.previous_abort_message, _WRITE_ABORT_MSG);
	if (win_crash.owns_invalid_parameter && _get_invalid_parameter_handler() == on_invalid_parameter)
	{
		_set_invalid_parameter_handler(NULL);
	}
	if (win_crash.owns_pure_call && _get_purecall_handler() == on_pure_call)
	{
		_set_purecall_handler(NULL);
	}

	// A report another thread is writing is let finish; a reporter that does not end in time keeps what it is using.
	if (win_crash.thread != NULL)
	{
		SetEvent(win_crash.stop);
		if (WaitForSingleObject(win_crash.thread, SYS_CRASH_WIN_WAIT_MS) != WAIT_OBJECT_0)
		{
			return;
		}
		CloseHandle(win_crash.thread);
	}
	if (win_crash.request != NULL)
	{
		CloseHandle(win_crash.request);
	}
	if (win_crash.done != NULL)
	{
		CloseHandle(win_crash.done);
	}
	if (win_crash.stop != NULL)
	{
		CloseHandle(win_crash.stop);
	}
	if (win_crash.folder != NULL)
	{
		CloseHandle(win_crash.folder);
	}
	memset(&win_crash, 0, sizeof win_crash);
}
