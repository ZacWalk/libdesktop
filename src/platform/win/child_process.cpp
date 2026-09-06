// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows child processes and their independent standard streams, which the shared child_process.cpp reads a
// line at a time.

#include "libdesktop/platform.h"
#include "../process_internal.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <map>
#include <mutex>

namespace
{
	struct pipe_state
	{
		HANDLE handle = nullptr;
		std::mutex mutex;
		bool eof = false;

		~pipe_state()
		{
			if (handle) CloseHandle(handle);
		}
	};

	void close_handle(HANDLE& handle)
	{
		if (handle)
		{
			CloseHandle(handle);
			handle = nullptr;
		}
	}

	std::wstring environment_value(const wchar_t* name)
	{
		const auto required = GetEnvironmentVariableW(name, nullptr, 0);
		if (!required) return {};
		std::wstring result(required + 1, L'\0');
		const auto copied = GetEnvironmentVariableW(name, result.data(), required + 1);
		if (!copied || copied > required) return {};
		result.resize(copied);
		return result;
	}

	struct wide_iless
	{
		bool operator()(const std::wstring& a, const std::wstring& b) const noexcept
		{
			return _wcsicmp(a.c_str(), b.c_str()) < 0;
		}
	};

	bool make_environment(const std::vector<std::string>& overrides, std::vector<wchar_t>& block)
	{
		std::map<std::wstring, std::wstring, wide_iless> values;
		if (auto* raw = GetEnvironmentStringsW())
		{
			for (auto* item = raw; *item; item += wcslen(item) + 1)
			{
				const std::wstring entry(item);
				const auto equal = entry.find('=', 1);
				if (equal != std::wstring::npos) values[entry.substr(0, equal)] = entry.substr(equal + 1);
			}
			FreeEnvironmentStringsW(raw);
		}
		else return false;

		for (const auto& override_value : overrides)
		{
			const auto equal = override_value.find('=');
			if (equal == std::string::npos || equal == 0 || override_value.contains('\0')) return false;
			values[core::utf8_to_utf16(override_value.substr(0, equal))] = core::utf8_to_utf16(
				override_value.substr(equal + 1));
		}
		for (const auto& [key, value] : values)
		{
			block.insert(block.end(), key.begin(), key.end());
			block.push_back(L'=');
			block.insert(block.end(), value.begin(), value.end());
			block.push_back(L'\0');
		}
		block.push_back(L'\0');
		return true;
	}

	core::file_path find_executable_in_path(const std::string_view name, const std::wstring& search_path)
	{
		if (name.empty() || search_path.empty()) return {};
		const auto wide_name = core::utf8_to_utf16(name);
		const auto try_path = [&](const std::wstring& candidate) -> core::file_path
		{
			std::wstring result(MAX_PATH * 2, L'\0');
			const auto length = SearchPathW(search_path.c_str(), candidate.c_str(), nullptr,
			                                static_cast<DWORD>(result.size()), result.data(), nullptr);
			if (!length || length >= result.size()) return {};
			result.resize(length);
			return core::file_path(core::utf16_to_utf8(result));
		};

		const auto slash = name.find_last_of("\\/");
		const auto tail = slash == std::string_view::npos ? name : name.substr(slash + 1);
		if (tail.contains('.')) return try_path(wide_name);
		auto extensions = environment_value(L"PATHEXT");
		if (extensions.empty()) extensions = L".COM;.EXE;.BAT;.CMD";
		for (size_t pos = 0; pos < extensions.size();)
		{
			const auto end = extensions.find(L';', pos);
			const auto extension = extensions.substr(pos, end == std::wstring::npos ? end : end - pos);
			if (!extension.empty())
				if (auto result = try_path(wide_name + extension); !result.is_empty()) return result;
			if (end == std::wstring::npos) break;
			pos = end + 1;
		}
		return {};
	}

	bool create_pipe(HANDLE& parent, HANDLE& child, const bool parent_writes)
	{
		SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
		if (parent_writes)
		{
			HANDLE read = nullptr;
			HANDLE write = nullptr;
			if (!CreatePipe(&read, &write, &attributes, 0)) return false;
			parent = write;
			child = read;
			if (!SetHandleInformation(parent, HANDLE_FLAG_INHERIT, 0))
			{
				close_handle(parent);
				close_handle(child);
				return false;
			}
			return true;
		}

		// Parent-read pipes use FILE_FLAG_OVERLAPPED so stdout and stderr can be multiplexed on one event wait without
		// polling or spawning two dedicated reader threads per child process.
		static std::atomic_uint64_t pipe_serial{0};
		const auto pipe_name = std::format(L"\\\\.\\pipe\\libdesktop-proc-{}-{}", GetCurrentProcessId(), ++pipe_serial);
		HANDLE read = CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
		                               PIPE_TYPE_BYTE | PIPE_WAIT, 1, 0, 65536, 0, nullptr);
		if (read == INVALID_HANDLE_VALUE) return false;

		HANDLE write = CreateFileW(pipe_name.c_str(), GENERIC_WRITE, 0, &attributes, OPEN_EXISTING,
		                           FILE_ATTRIBUTE_NORMAL, nullptr);
		if (write == INVALID_HANDLE_VALUE)
		{
			CloseHandle(read);
			return false;
		}

		parent = read;
		child = write;
		return true;
	}

	std::string process_batch_quote(const std::string_view value)
	{
		auto result = platform::quote_command_arg(std::string(" ") + std::string(value));
		if (result.size() > 1) result.erase(1, 1);
		return result;
	}
}

namespace platform
{
	struct process
	{
		HANDLE child = nullptr;
		HANDLE job = nullptr;
		HANDLE input = nullptr;
		std::mutex input_mutex;
		pipe_state output;
		pipe_state error;
		bool kill_descendants = true;
		std::atomic_bool cancelled = false;

		~process()
		{
			if (child && WaitForSingleObject(child, 0) == WAIT_TIMEOUT)
			{
				cancelled = true;
				if (job) TerminateJobObject(job, 1);
				else TerminateProcess(child, 1);
				WaitForSingleObject(child, INFINITE);
			}
			close_handle(input);
			close_handle(output.handle);
			close_handle(error.handle);
			close_handle(child);
			close_handle(job);
		}
	};

	core::file_path find_executable(const std::string_view name)
	{
		if (name.empty()) return {};
		return find_executable_in_path(name, environment_value(L"PATH"));
	}

	std::string executable_file_name(const std::string_view name)
	{
		if (name.empty()) return {};
		const auto dot = name.find_last_of('.');
		const auto slash = name.find_last_of("\\/");
		if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash))
			return std::string(name) + ".exe";
		return core::icmp(name.substr(dot), ".exe") == 0 ? std::string(name) : std::string{};
	}

	process_ptr process_spawn(const process_options& options)
	{
		if (options.exe.empty() || options.exe.contains('\0') || options.cwd.contains('\0') ||
		    std::ranges::any_of(options.args, [](const auto& arg) { return arg.contains('\0'); }))
			return {};

		auto executable = options.exe;
		if (executable.find_first_of("\\/") == std::string::npos)
		{
			std::wstring override_path;
			for (const auto& entry : options.env)
			{
				const auto eq = entry.find('=');
				if (eq == 4 && core::icmp(std::string_view(entry).substr(0, 4), "PATH") == 0)
					override_path = core::utf8_to_utf16(entry.substr(5));
			}
			executable = !override_path.empty() ? find_executable_in_path(executable, override_path).str()
			                                    : find_executable(executable).str();
		}
		if (executable.empty()) return {};

		const auto extension = core::to_lower(core::file_path(executable).extension());
		const bool batch = extension == ".bat" || extension == ".cmd";
		std::string command;
		std::wstring application;
		if (batch)
		{
			if (has_shell_metacharacter(executable) ||
			    std::ranges::any_of(options.args, [](const auto& arg) { return has_shell_metacharacter(arg); }))
				return {};
			application = environment_value(L"ComSpec");
			if (application.empty())
			{
				wchar_t system[MAX_PATH]{};
				const auto length = GetSystemDirectoryW(system, MAX_PATH);
				if (!length || length >= MAX_PATH) return {};
				application = std::wstring(system, length) + L"\\cmd.exe";
			}
			command = quote_command_arg(core::utf16_to_utf8(application)) + " /d /s /v:off /c \"" +
			          process_batch_quote(executable);
			for (const auto& arg : options.args) command += " " + process_batch_quote(arg);
			command += '"';
		}
		else
		{
			application = core::utf8_to_utf16(executable);
			command = quote_command_arg(executable);
			for (const auto& arg : options.args) command += " " + quote_command_arg(arg);
		}

		std::vector<wchar_t> environment;
		if (!make_environment(options.env, environment)) return {};
		HANDLE child_input = nullptr;
		HANDLE child_output = nullptr;
		HANDLE child_error = nullptr;
		HANDLE parent_input = nullptr;
		HANDLE parent_output = nullptr;
		HANDLE parent_error = nullptr;
		if (!create_pipe(parent_input, child_input, true) || !create_pipe(parent_output, child_output, false) ||
		    !create_pipe(parent_error, child_error, false))
		{
			for (auto* handle :
			     {&child_input, &child_output, &child_error, &parent_input, &parent_output, &parent_error})
				close_handle(*handle);
			return {};
		}

		STARTUPINFOW startup{sizeof(startup)};
		startup.dwFlags = STARTF_USESTDHANDLES;
		startup.hStdInput = child_input;
		startup.hStdOutput = child_output;
		startup.hStdError = child_error;
		PROCESS_INFORMATION information{};
		auto wide_command = core::utf8_to_utf16(command);
		const auto wide_cwd = core::utf8_to_utf16(options.cwd);
		const auto created = CreateProcessW(application.c_str(), wide_command.data(), nullptr, nullptr, TRUE,
		                                    CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(),
		                                    wide_cwd.empty() ? nullptr : wide_cwd.c_str(), &startup, &information);
		close_handle(child_input);
		close_handle(child_output);
		close_handle(child_error);
		if (!created)
		{
			close_handle(parent_input);
			close_handle(parent_output);
			close_handle(parent_error);
			return {};
		}
		close_handle(information.hThread);

		auto result = std::make_shared<process>();
		result->child = information.hProcess;
		result->input = parent_input;
		result->output.handle = parent_output;
		result->error.handle = parent_error;
		result->kill_descendants = options.kill_descendants_on_close;
		if (result->kill_descendants)
		{
			result->job = CreateJobObjectW(nullptr, nullptr);
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
			limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			if (!result->job ||
			    !SetInformationJobObject(result->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
			    !AssignProcessToJobObject(result->job, result->child))
			{
				TerminateProcess(result->child, 1);
				WaitForSingleObject(result->child, INFINITE);
				return {};
			}
		}
		return result;
	}

	static size_t read_pipe(const process& owner, pipe_state& pipe, char* const buffer, const size_t bytes,
	                        const bool stop_at_exit)
	{
		std::scoped_lock lock(pipe.mutex);
		if (!buffer || !bytes || pipe.eof || !pipe.handle || owner.cancelled) return 0;
		auto wanted = static_cast<DWORD>(std::min<size_t>(bytes, UINT32_MAX));
		HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!ev)
		{
			pipe.eof = true;
			return 0;
		}
		const core::scope_exit close_ev([ev] { CloseHandle(ev); });

		OVERLAPPED ov{};
		ov.hEvent = ev;
		DWORD read = 0;
		if (ReadFile(pipe.handle, buffer, wanted, &read, &ov))
		{
			if (read == 0) pipe.eof = true;
			return read;
		}
		const auto err = GetLastError();
		if (err != ERROR_IO_PENDING)
		{
			pipe.eof = true;
			return 0;
		}

		if (stop_at_exit && owner.child)
		{
			HANDLE handles[2] = {ev, owner.child};
			const auto w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
			if (w == WAIT_OBJECT_0 + 1)
			{
				CancelIoEx(pipe.handle, &ov);
				if (GetOverlappedResult(pipe.handle, &ov, &read, TRUE) && read > 0) return read;
				pipe.eof = true;
				return 0;
			}
		}
		else
		{
			WaitForSingleObject(ev, INFINITE);
		}

		if (!GetOverlappedResult(pipe.handle, &ov, &read, FALSE) || read == 0)
		{
			pipe.eof = true;
			return 0;
		}
		return read;
	}

	size_t process_read(const process_ptr& owner, char* const buffer, const size_t bytes)
	{
		return owner ? read_pipe(*owner, owner->output, buffer, bytes, false) : 0;
	}

	size_t process_read_err(const process_ptr& owner, char* const buffer, const size_t bytes)
	{
		return owner ? read_pipe(*owner, owner->error, buffer, bytes, false) : 0;
	}

	bool process_write(const process_ptr& owner, const std::string_view text)
	{
		if (!owner) return false;
		std::scoped_lock lock(owner->input_mutex);
		if (!owner->input || owner->cancelled) return false;
		size_t offset = 0;
		while (offset < text.size())
		{
			DWORD written = 0;
			if (!WriteFile(owner->input, text.data() + offset,
			               static_cast<DWORD>(std::min<size_t>(text.size() - offset, UINT32_MAX)), &written, nullptr) ||
			    !written)
				return false;
			offset += written;
		}
		return true;
	}

	void process_close_input(const process_ptr& owner)
	{
		if (!owner) return;
		std::scoped_lock lock(owner->input_mutex);
		close_handle(owner->input);
	}

	bool process_alive(const process_ptr& owner)
	{
		if (!owner || !owner->child) return false;
		return WaitForSingleObject(owner->child, 0) == WAIT_TIMEOUT;
	}

	void process_terminate(const process_ptr& owner)
	{
		if (!owner || !owner->child) return;
		owner->cancelled = true;
		if (owner->job) TerminateJobObject(owner->job, 1);
		else if (process_alive(owner)) TerminateProcess(owner->child, 1);
		WaitForSingleObject(owner->child, INFINITE);
	}
}

void platform::detail::pump_child_output(
	const process_ptr& owner, const core::function_ref<void(bool error_stream, std::string_view chunk)> on_chunk,
	const std::atomic_bool& cancelled)
{
	if (!owner) return;

	struct stream_reader
	{
		HANDLE pipe = nullptr;
		HANDLE event = nullptr;
		OVERLAPPED ov{};
		std::array<char, 4096> buf{};
		bool pending = false;
		bool eof = false;
		bool is_err = false;
	};

	std::array<stream_reader, 2> readers;
	readers[0].pipe = owner->output.handle;
	readers[0].is_err = false;
	readers[1].pipe = owner->error.handle;
	readers[1].is_err = true;

	for (auto& r : readers)
	{
		if (!r.pipe)
		{
			r.eof = true;
			continue;
		}
		r.event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!r.event) r.eof = true;
	}

	const core::scope_exit cleanup([&]
	{
		for (auto& r : readers)
		{
			if (r.pending && r.pipe)
			{
				CancelIoEx(r.pipe, &r.ov);
				DWORD ignored = 0;
				GetOverlappedResult(r.pipe, &r.ov, &ignored, TRUE);
				r.pending = false;
			}
			if (r.event) CloseHandle(r.event);
		}
	});

	const auto start_read = [&](stream_reader& r)
	{
		while (!r.eof && !r.pending && !cancelled.load() && !owner->cancelled)
		{
			ResetEvent(r.event);
			r.ov = {};
			r.ov.hEvent = r.event;
			DWORD got = 0;
			if (ReadFile(r.pipe, r.buf.data(), static_cast<DWORD>(r.buf.size()), &got, &r.ov))
			{
				if (got == 0)
				{
					r.eof = true;
					return;
				}
				on_chunk(r.is_err, std::string_view(r.buf.data(), got));
				continue;
			}
			const auto err = GetLastError();
			if (err == ERROR_IO_PENDING)
			{
				r.pending = true;
				return;
			}
			r.eof = true;
			return;
		}
	};

	for (auto& r : readers) start_read(r);

	bool child_exited = false;
	while (!cancelled.load() && !owner->cancelled && (!readers[0].eof || !readers[1].eof))
	{
		HANDLE wait_handles[3]{};
		int map_index[3]{-1, -1, -1};
		DWORD count = 0;

		for (int i = 0; i < 2; ++i)
		{
			if (readers[i].pending)
			{
				wait_handles[count] = readers[i].event;
				map_index[count] = i;
				++count;
			}
		}

		if (count == 0) break;

		if (!child_exited && owner->child)
		{
			wait_handles[count] = owner->child;
			map_index[count] = 2;
			++count;
		}

		// Once the child has exited, give any already-buffered bytes a brief drain window then stop even if a
		// descendant kept an inherited write handle open.
		const DWORD timeout = child_exited ? 20u : INFINITE;
		const auto res = WaitForMultipleObjects(count, wait_handles, FALSE, timeout);

		if (res == WAIT_TIMEOUT)
		{
			for (auto& r : readers)
			{
				if (r.pending)
				{
					CancelIoEx(r.pipe, &r.ov);
					DWORD got = 0;
					if (GetOverlappedResult(r.pipe, &r.ov, &got, TRUE) && got > 0)
						on_chunk(r.is_err, std::string_view(r.buf.data(), got));
					r.pending = false;
				}
				r.eof = true;
			}
			break;
		}

		if (res < WAIT_OBJECT_0 || res >= WAIT_OBJECT_0 + count) break;
		const int which = map_index[res - WAIT_OBJECT_0];
		if (which == 2)
		{
			child_exited = true;
			continue;
		}

		auto& r = readers[which];
		r.pending = false;
		DWORD got = 0;
		if (GetOverlappedResult(r.pipe, &r.ov, &got, FALSE) && got > 0)
		{
			on_chunk(r.is_err, std::string_view(r.buf.data(), got));
			start_read(r);
		}
		else
		{
			r.eof = true;
		}
	}
}

int platform::detail::process_exit_code(const process_ptr& owner)
{
	DWORD code = 1;
	if (owner && owner->child) GetExitCodeProcess(owner->child, &code);
	return static_cast<int>(code);
}
