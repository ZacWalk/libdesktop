// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows' answers to what the shared file code asks (files_internal.h) - canonical paths, the error a file
// call left and an atomic writer's stage - and the file system's own path queries.

#include "libdesktop/platform.h"
#include "libdesktop/platform/win32.h"
#include "../files_internal.h"
#include "os.h"

#include <windows.h>

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	platform::file_op_result failure(const DWORD error, std::string message = {})
	{
		if (message.empty()) message = platform::last_os_error();
		platform::file_op_result result{platform::file_op_result_code::failed};
		result.code = error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS
		                  ? platform::file_op_result_code::already_exists
		                  : platform::file_op_result_code::failed;
		result.error_message = std::move(message);
		result.error = {static_cast<int>(error), std::system_category()};
		return result;
	}

	std::wstring full_path_of(const std::wstring& path)
	{
		std::wstring result(256, L'\0');
		for (;;)
		{
			const auto length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(result.size()), result.data(),
			                                     nullptr);
			if (length == 0) return path;
			if (length < result.size())
			{
				result.resize(length);
				return result;
			}
			result.resize(static_cast<size_t>(length) + 1);
		}
	}

	bool final_path_of(const std::wstring& path, std::wstring& result)
	{
		const auto handle = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
		if (handle == INVALID_HANDLE_VALUE) return false;

		std::wstring buffer(256, L'\0');
		for (;;)
		{
			const auto length = GetFinalPathNameByHandleW(handle, buffer.data(), static_cast<DWORD>(buffer.size()),
			                                              FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
			if (length == 0)
			{
				CloseHandle(handle);
				return false;
			}
			if (length < buffer.size())
			{
				buffer.resize(length);
				break;
			}
			buffer.resize(static_cast<size_t>(length) + 1);
		}
		CloseHandle(handle);

		if (std::wstring_view(buffer).starts_with(L"\\\\?\\")) buffer.erase(0, 4);
		result = std::move(buffer);
		return true;
	}

	std::string append_tail(std::string result, const std::vector<std::string>& tail)
	{
		for (auto i = tail.rbegin(); i != tail.rend(); ++i)
		{
			if (!result.empty() && result.back() != '\\' && result.back() != '/') result += '\\';
			result += *i;
		}
		return result;
	}

	class handle_owner
	{
		HANDLE _handle;

	public:
		explicit handle_owner(const HANDLE handle = INVALID_HANDLE_VALUE) : _handle(handle) {}
		~handle_owner() { reset(); }
		handle_owner(const handle_owner&) = delete;
		handle_owner& operator=(const handle_owner&) = delete;

		void reset(const HANDLE handle = INVALID_HANDLE_VALUE)
		{
			if (_handle != INVALID_HANDLE_VALUE) CloseHandle(_handle);
			_handle = handle;
		}

		HANDLE get() const { return _handle; }
		HANDLE release() { return std::exchange(_handle, INVALID_HANDLE_VALUE); }
		explicit operator bool() const { return _handle != INVALID_HANDLE_VALUE; }
	};

	bool same_file(const BY_HANDLE_FILE_INFORMATION& made, const BY_HANDLE_FILE_INFORMATION& observed)
	{
		return (made.nFileIndexHigh || made.nFileIndexLow) &&
		       made.dwVolumeSerialNumber == observed.dwVolumeSerialNumber &&
		       made.nFileIndexHigh == observed.nFileIndexHigh && made.nFileIndexLow == observed.nFileIndexLow;
	}

	// Notes which file CopyFileEx made, as it first reports progress.
	DWORD CALLBACK note_copy(LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE,
	                         const HANDLE destination, const LPVOID context)
	{
		auto& made = *static_cast<BY_HANDLE_FILE_INFORMATION*>(context);
		if (made.nFileIndexHigh || made.nFileIndexLow) return PROGRESS_QUIET;
		return GetFileInformationByHandle(destination, &made) ? PROGRESS_QUIET : PROGRESS_CANCEL;
	}

	// The copy CopyFileEx made, opened for access; none where another file has taken its name since.
	HANDLE claim(const std::wstring& stage, const BY_HANDLE_FILE_INFORMATION& made, const DWORD access,
	             const DWORD share)
	{
		const auto handle = CreateFileW(stage.c_str(), access, share, nullptr, OPEN_EXISTING,
		                                FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (handle == INVALID_HANDLE_VALUE) return handle;
		BY_HANDLE_FILE_INFORMATION observed{};
		if (GetFileInformationByHandle(handle, &observed) && same_file(made, observed)) return handle;
		CloseHandle(handle);
		SetLastError(ERROR_FILE_INVALID);
		return INVALID_HANDLE_VALUE;
	}

	bool set_read_only(const HANDLE handle, const bool read_only)
	{
		FILE_BASIC_INFO basic{};
		if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic))) return false;
		basic.CreationTime.QuadPart = 0;
		basic.LastAccessTime.QuadPart = 0;
		basic.LastWriteTime.QuadPart = 0;
		basic.ChangeTime.QuadPart = 0;
		basic.FileAttributes = read_only ? basic.FileAttributes | FILE_ATTRIBUTE_READONLY
		                                 : basic.FileAttributes & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY);
		if (basic.FileAttributes == 0) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
		return SetFileInformationByHandle(handle, FileBasicInfo, &basic, sizeof(basic)) != 0;
	}

	// A copy that could not be claimed is removed, read-only or not, while its name still holds it.
	void discard_copy(const std::wstring& stage, const BY_HANDLE_FILE_INFORMATION& made)
	{
		const handle_owner unclaimed(claim(stage, made, DELETE | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
		                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE));
		if (!unclaimed) return;
		set_read_only(unclaimed.get(), false);
		FILE_DISPOSITION_INFO disposition{TRUE};
		SetFileInformationByHandle(unclaimed.get(), FileDispositionInfo, &disposition, sizeof(disposition));
	}

	// CopyFileEx makes the copy, with the streams, attributes and times it carries, while the source is held against
	// writers, renames and deletes, so the one file checked is copied whole.
	platform::file_ptr copy_stage(const std::wstring& stage, const core::file_path& copy_of,
	                              platform::file_op_result& result)
	{
		const auto source_path = platform::to_file_system_path(copy_of);
		const handle_owner source(CreateFileW(source_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
		                                      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
		if (!source)
		{
			result = failure(GetLastError());
			return {};
		}
		const auto held = os::query_open_file(reinterpret_cast<uintptr_t>(source.get()));
		if (!held.exists() || held.directory || held.link)
		{
			result = {platform::file_op_result_code::failed, std::format("{} is not a file to copy", copy_of.str())};
			return {};
		}

		BY_HANDLE_FILE_INFORMATION made{};
		if (!CopyFileExW(source_path.c_str(), stage.c_str(), note_copy, &made, nullptr, COPY_FILE_FAIL_IF_EXISTS))
		{
			result = failure(GetLastError());
			return {};
		}

		handle_owner copy(claim(stage, made, GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ));
		auto read_only = false;
		if (!copy && GetLastError() == ERROR_ACCESS_DENIED)
		{
			// A copy of a read-only file is read-only: it is made writable to be opened, and marked again through the
			// handle, which goes on writing.
			const handle_owner probe(claim(stage, made, FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
			                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE));
			read_only = probe && set_read_only(probe.get(), false);
			if (read_only) copy.reset(claim(stage, made, GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ));
		}
		if (!copy)
		{
			result = failure(GetLastError());
			result.error_message = std::format("Cannot claim the copy of {}: {}", copy_of.str(), result.error_message);
			discard_copy(stage, made);
			return {};
		}

		constexpr LARGE_INTEGER start{};
		if (!SetFilePointerEx(copy.get(), start, nullptr, FILE_END) || (read_only && !set_read_only(copy.get(), true)))
		{
			result = failure(GetLastError());
			platform::delete_file(platform::make_file_from_handle(copy.release()));
			return {};
		}
		result = {platform::file_op_result_code::ok};
		return platform::make_file_from_handle(copy.release());
	}
}

std::string platform::detail::canonical_text(const std::string_view input)
{
	if (input.empty()) return {};
	const auto full_wide = full_path_of(core::utf8_to_utf16(input));
	auto full = core::utf16_to_utf8(full_wide);
	std::vector<std::string> tail;
	std::string current_text = full;

	for (int depth = 0; depth != 64; ++depth)
	{
		std::wstring resolved;
		if (final_path_of(core::utf8_to_utf16(current_text), resolved))
			return append_tail(core::utf16_to_utf8(resolved), tail);

		const core::file_path current(current_text);
		const auto name = std::string(current.name().sv());
		const auto parent = current.folder();
		const auto parent_text = std::string(parent.text().sv());
		if (name.empty() || parent.is_empty() || parent_text == current_text) break;
		tail.push_back(name);
		current_text = parent_text;
	}
	return full;
}

platform::file_op_result platform::detail::last_file_error(std::string message)
{
	return failure(GetLastError(), std::move(message));
}

platform::file_ptr platform::detail::create_stage(const core::file_path& path, const core::file_path& copy_of,
                                                  file_op_result& result)
{
	const auto stage = to_file_system_path(path);
	if (!copy_of.is_empty()) return copy_stage(stage, copy_of, result);

	// Held with DELETE, so the stage is renamed and removed through this handle and never by its name.
	const auto handle = CreateFileW(stage.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr,
	                                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle == INVALID_HANDLE_VALUE)
	{
		result = failure(GetLastError());
		return {};
	}
	result = {file_op_result_code::ok};
	return make_file_from_handle(handle);
}

bool platform::is_directory(const core::file_path& path)
{
	if (path.is_empty()) return false;
	const auto attributes = GetFileAttributesW(to_file_system_path(path).c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool platform::is_directory(const core::folder_path& path)
{
	if (path.is_empty()) return false;
	const auto attributes = GetFileAttributesW(to_file_system_path(path).c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

core::folder_path platform::current_directory()
{
	std::wstring result(256, L'\0');
	for (;;)
	{
		const auto length = GetCurrentDirectoryW(static_cast<DWORD>(result.size()), result.data());
		if (length == 0) return {};
		if (length < result.size())
		{
			result.resize(length);
			return core::folder_path(core::utf16_to_utf8(result));
		}
		result.resize(static_cast<size_t>(length) + 1);
	}
}

void platform::read_files_async(const std::span<const core::file_path> paths,
                                const core::function_ref<void(size_t index, async_file_read_result result)> on_complete,
                                const core::cancel_token& token, const size_t max_in_flight,
                                const uint64_t max_file_size)
{
	if (paths.empty() || !on_complete) return;

	const HANDLE iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
	if (!iocp)
	{
		for (size_t i = 0; i < paths.size(); ++i)
		{
			if (token.is_cancelled()) break;
			on_complete(i, {paths[i], {}, failure(GetLastError())});
		}
		return;
	}
	const core::scope_exit close_iocp([iocp] { CloseHandle(iocp); });

	struct read_slot
	{
		OVERLAPPED ov{};
		HANDLE file = INVALID_HANDLE_VALUE;
		size_t index = 0;
		core::file_path path;
		core::blob data;
		uint64_t total_size = 0;
		uint64_t offset = 0;
		bool active = false;

		void close()
		{
			if (file != INVALID_HANDLE_VALUE)
			{
				CloseHandle(file);
				file = INVALID_HANDLE_VALUE;
			}
			active = false;
		}

		~read_slot() { close(); }
	};

	const auto slot_count = std::clamp<size_t>(max_in_flight, 1, 64);
	std::vector<std::unique_ptr<read_slot>> slots;
	slots.reserve(slot_count);
	for (size_t i = 0; i < slot_count; ++i) slots.push_back(std::make_unique<read_slot>());

	size_t next_index = 0;
	size_t in_flight = 0;

	const auto issue_chunk = [](read_slot& slot) -> DWORD
	{
		slot.ov = {};
		slot.ov.Offset = static_cast<DWORD>(slot.offset & 0xFFFFFFFFull);
		slot.ov.OffsetHigh = static_cast<DWORD>(slot.offset >> 32);
		const auto remaining = slot.total_size - slot.offset;
		const auto chunk = static_cast<DWORD>(std::min<uint64_t>(remaining, 16ull * 1024ull * 1024ull));
		DWORD immediate = 0;
		if (ReadFile(slot.file, slot.data.data() + slot.offset, chunk, &immediate, &slot.ov)) return ERROR_SUCCESS;
		const auto err = GetLastError();
		return err == ERROR_IO_PENDING ? ERROR_SUCCESS : err;
	};

	const auto fill_slots = [&]()
	{
		for (auto& slot_ptr : slots)
		{
			auto& slot = *slot_ptr;
			while (!slot.active && next_index < paths.size() && !token.is_cancelled())
			{
				const auto idx = next_index++;
				const auto path = paths[idx];
				const auto native = to_file_system_path(path);
				const HANDLE h = CreateFileW(native.c_str(), GENERIC_READ,
				                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
				                             OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
				if (h == INVALID_HANDLE_VALUE)
				{
					on_complete(idx, {path, {}, failure(GetLastError())});
					continue;
				}

				LARGE_INTEGER size_li{};
				if (!GetFileSizeEx(h, &size_li) || size_li.QuadPart < 0)
				{
					const auto err = GetLastError();
					CloseHandle(h);
					on_complete(idx, {path, {}, failure(err)});
					continue;
				}

				const auto file_bytes = static_cast<uint64_t>(size_li.QuadPart);
				if (file_bytes == 0)
				{
					CloseHandle(h);
					on_complete(idx, {path, {}, {file_op_result_code::ok}});
					continue;
				}
				if (file_bytes > max_file_size)
				{
					CloseHandle(h);
					file_op_result err{file_op_result_code::failed};
					err.error_message = "file exceeds maximum read size";
					on_complete(idx, {path, {}, std::move(err)});
					continue;
				}

				if (!CreateIoCompletionPort(h, iocp, reinterpret_cast<ULONG_PTR>(&slot), 0))
				{
					const auto err = GetLastError();
					CloseHandle(h);
					on_complete(idx, {path, {}, failure(err)});
					continue;
				}

				slot.file = h;
				slot.index = idx;
				slot.path = path;
				slot.total_size = file_bytes;
				slot.offset = 0;
				slot.data = core::blob(static_cast<size_t>(file_bytes));
				slot.active = true;

				const auto start_err = issue_chunk(slot);
				if (start_err != ERROR_SUCCESS)
				{
					slot.close();
					slot.data.clear();
					on_complete(idx, {path, {}, failure(start_err)});
					continue;
				}
				++in_flight;
			}
		}
	};

	fill_slots();
	bool cancel_issued = false;

	while (in_flight > 0)
	{
		if (token.is_cancelled() && !cancel_issued)
		{
			cancel_issued = true;
			for (auto& slot_ptr : slots)
			{
				if (slot_ptr->active && slot_ptr->file != INVALID_HANDLE_VALUE)
					CancelIoEx(slot_ptr->file, &slot_ptr->ov);
			}
		}

		DWORD transferred = 0;
		ULONG_PTR key = 0;
		OVERLAPPED* ov = nullptr;
		const BOOL ok = GetQueuedCompletionStatus(iocp, &transferred, &key, &ov, 50);

		if (!ov)
		{
			if (!ok && GetLastError() == WAIT_TIMEOUT) continue;
			break;
		}

		auto* const slot = reinterpret_cast<read_slot*>(key);
		if (!slot) continue;

		if (ok && transferred > 0 && !token.is_cancelled())
		{
			slot->offset += transferred;
			if (slot->offset < slot->total_size)
			{
				const auto next_err = issue_chunk(*slot);
				if (next_err == ERROR_SUCCESS) continue;
				const auto idx = slot->index;
				const auto path = slot->path;
				slot->close();
				slot->data.clear();
				--in_flight;
				on_complete(idx, {path, {}, failure(next_err)});
				fill_slots();
				continue;
			}

			const auto idx = slot->index;
			const auto path = slot->path;
			auto blob = std::move(slot->data);
			slot->close();
			--in_flight;
			on_complete(idx, {path, std::move(blob), {file_op_result_code::ok}});
		}
		else
		{
			const auto err = ok ? ERROR_HANDLE_EOF : GetLastError();
			const auto idx = slot->index;
			const auto path = slot->path;
			slot->close();
			slot->data.clear();
			--in_flight;

			if (token.is_cancelled() || err == ERROR_OPERATION_ABORTED)
			{
				on_complete(idx, {path, {}, {file_op_result_code::cancelled}});
			}
			else if (err == ERROR_HANDLE_EOF)
			{
				on_complete(idx, {path, {}, {file_op_result_code::ok}});
			}
			else
			{
				on_complete(idx, {path, {}, failure(err)});
			}
		}

		fill_slots();
	}
}
