// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The platform file interface over POSIX: opening, attributes, enumeration, copy/move/delete, temporary files
// and memory mapping. The Windows counterpart is win/files.cpp; the shell integration it also carries has no equivalent
// here, and the part of it that maps to a real operation lives in desktop.cpp and launch.cpp, and in the system's own
// folder: on Linux, linux/mounts.cpp and linux/trash.cpp.

#include "libdesktop/platform.h"
#include "libdesktop/platform/posix.h"
#include "system.h"
#include "move_internal.h"
#include "../files_internal.h"

using namespace std::literals;

#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace
{
	// core::date_t counts 100ns intervals since 1601; the file system counts seconds since 1970.
	constexpr uint64_t ft_ticks_per_second = 10'000'000ull;
	constexpr uint64_t ft_epoch_to_unix_seconds = 11'644'473'600ull;

	platform::posix_copy_file_test_failures copy_file_failures;
	int copy_write_call_count = 0;
	bool copy_interrupted = false;

	uint64_t to_ticks(const timespec& ts)
	{
		return (static_cast<uint64_t>(ts.tv_sec) + ft_epoch_to_unix_seconds) * ft_ticks_per_second +
		       static_cast<uint64_t>(ts.tv_nsec) / 100u;
	}

	// is_link, where the caller has already asked, saves asking again for each entry of a listing.
	platform::file_attributes_t attributes_from_stat(const std::string& path, const std::optional<bool> is_link = {})
	{
		platform::file_attributes_t result;
		platform::sys::file_status status;

		if (!platform::sys::status_of(path, status))
		{
			// Only an unambiguous "it is not there" counts as absence; anything else stays unknown,
			// so a caller that would overwrite on "not found" cannot act on a denied or offline path.
			result.presence = (errno == ENOENT || errno == ENOTDIR) ? platform::file_presence::not_found
			                                                        : platform::file_presence::unknown;
			return result;
		}

		result.size = status.size;
		result.modified = to_ticks(status.modified);
		if (status.created) result.created = to_ticks(*status.created);
		// The device and inode name one file wherever it is linked or renamed, as Windows' volume and index do.
		if (status.identity) result.identity = {status.identity->first, status.identity->second, true};

		result.presence = platform::file_presence::found;
		result.is_readonly = ::access(path.c_str(), W_OK) != 0;
		// What is described is what the link reaches; that the name is itself a link is Windows' reparse point.
		struct stat link = {};
		result.is_reparse = is_link ? *is_link : ::lstat(path.c_str(), &link) == 0 && S_ISLNK(link.st_mode);

		const auto slash = path.find_last_of('/');
		const auto name = slash == std::string::npos ? path : path.substr(slash + 1);
		result.is_hidden = name.size() > 1 && name.front() == '.';

		return result;
	}

	bool same_file_identity(const struct stat& left, const struct stat& right)
	{
		return left.st_dev == right.st_dev && left.st_ino == right.st_ino;
	}

	bool is_directory_symlink(const core::folder_path path)
	{
		struct stat st = {};
		const std::string text(path.text());
		return ::lstat(text.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
	}

	int close_copy_fd(const int fd, const bool destination)
	{
		if (destination && copy_file_failures.fail_destination_close)
		{
			::close(fd);
			errno = EIO;
			return -1;
		}

		return ::close(fd);
	}

	ssize_t write_copy_fd(const int fd, const uint8_t* data, const size_t size)
	{
		if (copy_file_failures.interrupt_first_write && !copy_interrupted)
		{
			copy_interrupted = true;
			errno = EINTR;
			return -1;
		}

		if (copy_file_failures.fail_write_after_calls >= 0 &&
		    copy_write_call_count >= copy_file_failures.fail_write_after_calls)
		{
			errno = EIO;
			return -1;
		}

		++copy_write_call_count;
		const auto limited = copy_file_failures.max_write_bytes == 0
		                         ? size
		                         : std::min(size, copy_file_failures.max_write_bytes);
		return ::write(fd, data, limited);
	}

	platform::file_op_result copy_file_bytes(const int src, const int dst)
	{
		uint8_t buffer[64 * 1024];

		for (;;)
		{
			const auto n = ::read(src, buffer, sizeof(buffer));

			if (n < 0)
			{
				if (errno == EINTR) continue;
				return {platform::file_op_result_code::failed, std::string(::strerror(errno))};
			}

			if (n == 0) break;

			size_t written = 0;
			while (written < static_cast<size_t>(n))
			{
				const auto out = write_copy_fd(dst, buffer + written, static_cast<size_t>(n) - written);

				if (out < 0)
				{
					if (errno == EINTR) continue;
					return {platform::file_op_result_code::failed, std::string(::strerror(errno))};
				}

				if (out == 0)
				{
					return {platform::file_op_result_code::failed, "write made no progress"};
				}

				written += static_cast<size_t>(out);
			}
		}

		if (::fsync(dst) != 0)
		{
			return {platform::file_op_result_code::failed, std::string(::strerror(errno))};
		}

		return {platform::file_op_result_code::ok};
	}

	std::optional<std::pair<core::file_path, int>> open_copy_stage(const core::folder_path folder)
	{
		for (auto attempt = 0; attempt < 64; ++attempt)
		{
			uint32_t r = 0;
			core::generate_random_bytes(std::bit_cast<uint8_t*>(&r), sizeof(r));

			const auto stage = folder.combine_file(std::format(".{}-copy-{:08x}.tmp", core::app_file_stem(), r));
			const auto fd = ::open(stage.str().c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
			if (fd >= 0) return std::pair{stage, fd};
			if (errno != EEXIST) return {};
		}

		return {};
	}

	class posix_file final : public platform::file
	{
	public:
		posix_file(const int fd, const core::file_path path) :
			platform::file(platform::file_backend::posix), _fd(fd), _path(path)
		{
		}

		~posix_file() override
		{
			if (_fd >= 0) ::close(_fd);
		}

		uint64_t size() const override
		{
			struct stat st = {};
			if (::fstat(_fd, &st) != 0) return 0;
			return static_cast<uint64_t>(st.st_size);
		}

		uint64_t read(uint8_t* buf, const uint64_t buf_size) const override
		{
			uint64_t total = 0;

			while (total < buf_size)
			{
				const auto n = ::read(_fd, buf + total, buf_size - total);
				if (n < 0)
				{
					if (errno == EINTR) continue;
					break;
				}
				if (n == 0) break;
				total += static_cast<uint64_t>(n);
			}

			return total;
		}

		uint64_t write(const uint8_t* data, const uint64_t size) override
		{
			uint64_t total = 0;

			while (total < size)
			{
				const auto n = ::write(_fd, data + total, size - total);
				if (n < 0)
				{
					if (errno == EINTR) continue;
					break;
				}
				total += static_cast<uint64_t>(n);
			}

			return total;
		}

		uint64_t read_at(const uint64_t offset, uint8_t* buf, const uint64_t buf_size) const override
		{
			uint64_t total = 0;
			while (total < buf_size)
			{
				const auto n = ::pread(_fd, buf + total, buf_size - total, static_cast<off_t>(offset + total));
				if (n < 0)
				{
					if (errno == EINTR) continue;
					break;
				}
				if (n == 0) break;
				total += static_cast<uint64_t>(n);
			}
			return total;
		}

		uint64_t write_at(const uint64_t offset, const uint8_t* data, const uint64_t size) override
		{
			uint64_t total = 0;
			while (total < size)
			{
				const auto n = ::pwrite(_fd, data + total, size - total, static_cast<off_t>(offset + total));
				if (n < 0)
				{
					if (errno == EINTR) continue;
					break;
				}
				if (n == 0) break;
				total += static_cast<uint64_t>(n);
			}
			return total;
		}

		bool flush() const override { return ::fsync(_fd) == 0; }

		uint64_t seek(const uint64_t pos, const whence w) const override
		{
			const int origin = w == whence::begin ? SEEK_SET : w == whence::current ? SEEK_CUR : SEEK_END;
			const auto result = ::lseek(_fd, static_cast<off_t>(pos), origin);
			return result < 0 ? static_cast<uint64_t>(-1) : static_cast<uint64_t>(result);
		}

		uint64_t pos() const override
		{
			const auto result = ::lseek(_fd, 0, SEEK_CUR);
			return result < 0 ? static_cast<uint64_t>(-1) : static_cast<uint64_t>(result);
		}

		bool trunc(const uint64_t pos) const override { return ::ftruncate(_fd, static_cast<off_t>(pos)) == 0; }

		core::file_path path() const override { return _path; }
		int descriptor() const { return _fd; }
		// A token renamed by move_file goes on naming its file where it now is, for the next operation on it.
		void renamed(const core::file_path& path) { _path = path; }

	private:
		int _fd = -1;
		core::file_path _path;
	};

	// Note: close anonymous namespace before defining platform::mapped_file::impl.
}

struct platform::mapped_file::impl
{
	impl(const int fd, const uint64_t size) : _fd(fd), _size(size) {}

	~impl()
	{
		unmap();
		if (_fd >= 0) ::close(_fd);
	}

	bool map_whole() { return !set_window(0, _size).empty(); }

	uint64_t file_size() const { return _size; }

	core::cspan data() const { return {_view, _view_len}; }

	core::cspan set_window(const uint64_t offset, const uint64_t len)
	{
		unmap();

		if (offset >= _size) return {};

		const auto want = std::min(len, _size - offset);
		if (want == 0) return {};

		// mmap requires a page-aligned offset, so the mapping starts below the requested one and
		// the returned span is shifted back up to it.
		static const auto page = static_cast<uint64_t>(::sysconf(_SC_PAGESIZE));
		const auto aligned = offset & ~(page - 1);
		const auto slack = offset - aligned;

		_map_len = static_cast<size_t>(want + slack);
		_map = ::mmap(nullptr, _map_len, PROT_READ, MAP_PRIVATE, _fd, static_cast<off_t>(aligned));

		if (_map == MAP_FAILED)
		{
			_map = nullptr;
			_map_len = 0;
			return {};
		}

		_view = static_cast<const uint8_t*>(_map) + slack;
		_view_len = static_cast<size_t>(want);
		return {_view, _view_len};
	}

	void release_working_set()
	{
		if (_map != nullptr) ::madvise(_map, _map_len, MADV_DONTNEED);
	}

private:
	void unmap()
	{
		if (_map != nullptr) ::munmap(_map, _map_len);
		_map = nullptr;
		_map_len = 0;
		_view = nullptr;
		_view_len = 0;
	}

	int _fd = -1;
	uint64_t _size = 0;
	void* _map = nullptr;
	size_t _map_len = 0;
	const uint8_t* _view = nullptr;
	size_t _view_len = 0;
};

platform::mapped_file::mapped_file(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::mapped_file::~mapped_file() = default;

uint64_t platform::mapped_file::file_size() const
{
	return _impl->file_size();
}

core::cspan platform::mapped_file::data() const
{
	return _impl->data();
}

core::cspan platform::mapped_file::set_window(const uint64_t offset, const uint64_t len)
{
	return _impl->set_window(offset, len);
}

void platform::mapped_file::release_working_set()
{
	_impl->release_working_set();
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Paths
///////////////////////////////////////////////////////////////////////////////////////////////////

// The file system takes the UTF-8 bytes as they are, so there is no extended form to add and
// nothing to convert: both of these answer the string the path already holds.
platform::native_path platform::to_file_system_path(const core::file_path path)
{
	return path.str();
}

std::string platform::to_utf8_file_system_path(const core::file_path path)
{
	return path.str();
}

platform::native_path platform::to_file_system_path(const core::folder_path path)
{
	return std::string(path.text());
}

// There is no system normaliser here, and ICU is a dependency this build has not taken on. Hangul is
// the one script whose composition is arithmetic rather than table-driven, and it is the script the
// problem seen is about: macOS, Finder and some cameras write the decomposed jamo that a
// Windows IME never produces. Every other script is returned unchanged, which is a partial answer -
// but a correct one for the case that has been seen, and it carries no dependency.
std::string platform::normalize_nfc(const std::string_view text)
{
	constexpr uint32_t l_base = 0x1100, v_base = 0x1161, t_base = 0x11A7, s_base = 0xAC00;
	constexpr uint32_t l_count = 19, v_count = 21, t_count = 28;
	constexpr uint32_t n_count = v_count * t_count;

	std::vector<uint32_t> composed;
	composed.reserve(text.size());

	auto i = text.begin();

	while (i < text.end())
	{
		const auto code_point = core::pop_utf8_char(i, text.end());

		if (!composed.empty())
		{
			const auto previous = composed.back();

			// A leading jamo followed by a vowel becomes the syllable that holds both.
			if (previous >= l_base && previous < l_base + l_count && code_point >= v_base &&
			    code_point < v_base + v_count)
			{
				composed.back() = s_base + ((previous - l_base) * v_count + (code_point - v_base)) * t_count;
				continue;
			}

			// A syllable with no trailing consonant absorbs one that follows it.
			if (previous >= s_base && previous < s_base + l_count * n_count && (previous - s_base) % t_count == 0 &&
			    code_point > t_base && code_point < t_base + t_count)
			{
				composed.back() = previous + (code_point - t_base);
				continue;
			}
		}

		composed.emplace_back(code_point);
	}

	std::string result;
	result.reserve(text.size());
	auto inserter = std::back_inserter(result);

	for (const auto code_point : composed) core::char32_to_utf8(inserter, code_point);

	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Files
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::file_ptr platform::open_file(const core::file_path path, const file_open_mode mode)
{
	int flags = 0;

	switch (mode)
	{
	case file_open_mode::read:
	case file_open_mode::read_shared:
	case file_open_mode::sequential_scan: flags = O_RDONLY; break;
	case file_open_mode::write: flags = O_WRONLY | O_CREAT; break;
	case file_open_mode::create: flags = O_RDWR | O_CREAT | O_TRUNC; break;
	// Truncated only once the lock is held, so a second live writer is refused before it can empty the first's file.
	case file_open_mode::create_exclusive: flags = O_RDWR | O_CREAT; break;
	case file_open_mode::create_new: flags = O_RDWR | O_CREAT | O_EXCL; break;
	case file_open_mode::read_write: flags = O_RDWR; break;
	}

	const auto fd = ::open(path.str().c_str(), flags, 0644);
	if (fd < 0) return {};

	if (mode == file_open_mode::create_exclusive)
	{
		// Windows shares such a file for reading alone; here every writer in this mode takes the same lock, which
		// the system drops with the descriptor, so a closed one can be replaced.
		if (::flock(fd, LOCK_EX | LOCK_NB) != 0 || ::ftruncate(fd, 0) != 0)
		{
			const auto error = errno == EWOULDBLOCK ? EBUSY : errno;
			::close(fd);
			errno = error;
			return {};
		}
	}

	if (mode == file_open_mode::sequential_scan)
	{
		sys::advise_sequential(fd);
	}

	return std::make_shared<posix_file>(fd, path);
}

platform::file_ptr platform::open_file_lock(const core::file_path path, const file_lock_mode mode)
{
	// The system renames and deletes by name alone, so a token pins what it names by its descriptor, and move_file and
	// delete_file below act on the name only while it holds the file the descriptor does.
	auto fd = ::open(path.str().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) return {};
	const core::scope_exit close_on_failure([&fd]
	{
		if (fd >= 0)
		{
			const auto error = errno;
			::close(fd);
			errno = error;
		}
	});
	struct stat state{};
	if (::fstat(fd, &state) != 0) return {};
	if (mode == file_lock_mode::read && !S_ISREG(state.st_mode))
	{
		errno = S_ISDIR(state.st_mode) ? EISDIR : EINVAL;
		return {};
	}
	auto result = std::make_shared<posix_file>(fd, path);
	fd = -1;
	return result;
}

namespace
{
	platform::file_op_result failure_of(
		const int error, const std::string_view what,
		const platform::file_op_result_code code = platform::file_op_result_code::failed)
	{
		platform::file_op_result result{code, std::format("{}: {}", what, ::strerror(error))};
		result.error = std::error_code(error, std::generic_category());
		return result;
	}

	// A name in its folder, the folder held by a descriptor so the name resolves in it whatever becomes of the
	// folder's path.
	class pinned_name
	{
		int _folder = -1;
		std::string _name;

	public:
		explicit pinned_name(const std::string_view path)
		{
			const auto slash = path.find_last_of('/');
			const auto folder = slash == std::string_view::npos ? std::string(".")
			                    : slash == 0                    ? std::string("/")
			                                                    : std::string(path.substr(0, slash));
			_name = std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
			if (!_name.empty() && _name != "." && _name != "..") _folder = platform::sys::open_folder(folder.c_str());
		}

		~pinned_name()
		{
			if (_folder >= 0) ::close(_folder);
		}

		pinned_name(const pinned_name&) = delete;
		pinned_name& operator=(const pinned_name&) = delete;

		bool valid() const { return _folder >= 0; }
		int folder() const { return _folder; }
		const char* name() const { return _name.c_str(); }

		// Whether the name holds the file held is.
		bool holds(const struct stat& held) const
		{
			struct stat named{};
			return ::fstatat(_folder, _name.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0 && named.st_dev == held.st_dev &&
			       named.st_ino == held.st_ino;
		}
	};

	int rename_pinned(const pinned_name& from, const pinned_name& to, const bool no_replace)
	{
		if (!no_replace) return ::renameat(from.folder(), from.name(), to.folder(), to.name());
		return platform::posix_detail::rename_no_replace(from.folder(), from.name(), to.folder(), to.name());
	}

	// The descriptor and what it holds, for a token this backend made.
	posix_file* token_of(const platform::file_ptr& existing, struct stat& held)
	{
		auto* const file = existing && existing->backend() == platform::file_backend::posix
		                       ? static_cast<posix_file*>(existing.get())
		                       : nullptr;
		return file && ::fstat(file->descriptor(), &held) == 0 ? file : nullptr;
	}
}

// The name is renamed only while it holds the token's file, and is checked again once renamed: should another file
// have taken the name in the moment between, it is put back and the move fails, so what moves is only ever the file
// the token pinned.
platform::file_op_result platform::move_file(const platform::file_ptr& existing, const core::file_path destination,
                                             const bool fail_if_exists)
{
	struct stat held{};
	auto* const file = token_of(existing, held);
	if (!file || destination.is_empty()) return {file_op_result_code::failed, "Not a file token this backend made"};

	const pinned_name from(file->path().str());
	const pinned_name to(destination.str());
	if (!from.valid()) return failure_of(errno, "Cannot hold the token's folder");
	if (!to.valid()) return failure_of(errno, "Cannot hold the destination's folder");
	if (!from.holds(held))
		return {file_op_result_code::failed, "The name no longer holds the file the token pinned; nothing was renamed"};

	auto renamed = rename_pinned(from, to, fail_if_exists);
	if (renamed != 0 && fail_if_exists && (errno == EINVAL || errno == ENOSYS) && !S_ISDIR(held.st_mode))
	{
		// A file system that cannot rename without replacing refuses an existing name to a hard link as well.
		renamed = posix_detail::link_no_replace(from.folder(), from.name(), to.folder(), to.name());
		if (renamed == 0 && ::unlinkat(from.folder(), from.name(), 0) != 0)
		{
			const auto error = errno;
			::unlinkat(to.folder(), to.name(), 0);
			return failure_of(error, "Cannot remove the name the file was linked from");
		}
	}
	if (renamed != 0)
	{
		const auto error = errno;
		return failure_of(error, "Cannot rename the file",
		                  error == EEXIST ? file_op_result_code::already_exists : file_op_result_code::failed);
	}

	if (!to.holds(held))
	{
		rename_pinned(to, from, true);
		return {file_op_result_code::failed, "Another file took the name as it was renamed; it was put back"};
	}
	file->renamed(destination);
	return {file_op_result_code::ok};
}

// The name is first moved to one of its own beside it, which nothing else knows, and deleted there only once it is
// seen to hold the token's file: whatever takes the name meanwhile is never deleted in its place. A folder must be
// empty, as Windows' token delete asks.
platform::file_op_result platform::delete_file(const platform::file_ptr& existing)
{
	struct stat held{};
	const auto* const file = token_of(existing, held);
	if (!file) return {file_op_result_code::failed, "Not a file token this backend made"};

	const auto named = file->path();
	uint64_t r = 0;
	core::generate_random_bytes(std::bit_cast<uint8_t*>(&r), sizeof(r));
	const auto aside_path = named.folder().combine_file(std::format(".libdesktop-delete-{:016x}", r));
	if (auto moved = move_file(existing, aside_path, true); moved.failed())
	{
		moved.error_message = std::format("Cannot move the file aside to delete it: {}", moved.error_message);
		return moved;
	}

	const pinned_name aside(aside_path.str());
	if (!aside.valid() || !aside.holds(held))
	{
		move_file(existing, named, true);
		return {file_op_result_code::failed, "Another file took the name as it was deleted; it was put back"};
	}
	if (::unlinkat(aside.folder(), aside.name(), S_ISDIR(held.st_mode) ? AT_REMOVEDIR : 0) != 0)
	{
		const auto error = errno;
		move_file(existing, named, true);
		return failure_of(error, "Cannot delete the file");
	}
	return {file_op_result_code::ok};
}

platform::file_op_result platform::detail::last_file_error(std::string message)
{
	const auto error = errno;
	if (message.empty()) message = ::strerror(error);
	file_op_result result{error == EEXIST ? file_op_result_code::already_exists : file_op_result_code::failed,
	                      std::move(message)};
	result.error = std::error_code(error, std::generic_category());
	return result;
}

// The stage is opened without following a link and only where nothing has its name. A copy has the source's bytes,
// permissions, and access and modified times, and is written while the source is held open, though POSIX lets another
// writer in.
platform::file_ptr platform::detail::create_stage(const core::file_path& path, const core::file_path& copy_of,
                                                  file_op_result& result)
{
	constexpr auto stage_flags = O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC;
	if (copy_of.is_empty())
	{
		const auto fd = ::open(path.str().c_str(), stage_flags, 0644);
		if (fd < 0)
		{
			result = last_file_error();
			return {};
		}
		result = {file_op_result_code::ok};
		return std::make_shared<posix_file>(fd, path);
	}

	const auto source = ::open(copy_of.str().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (source < 0)
	{
		result = last_file_error();
		return {};
	}
	const core::scope_exit close_source([source] { ::close(source); });
	struct stat state{};
	if (::fstat(source, &state) != 0)
	{
		result = last_file_error();
		return {};
	}
	if (!S_ISREG(state.st_mode))
	{
		result = {file_op_result_code::failed, std::format("{} is not a file to copy", copy_of.str())};
		return {};
	}

	const auto mode = state.st_mode & 0777;
	const auto fd = ::open(path.str().c_str(), stage_flags, mode);
	if (fd < 0)
	{
		result = last_file_error();
		return {};
	}
	auto stage = std::make_shared<posix_file>(fd, path);
	const timespec times[2] = {sys::accessed_time(state), sys::modified_time(state)};
	result = copy_file_bytes(source, fd);
	if (result.success() && (::fchmod(fd, mode) != 0 || ::futimens(fd, times) != 0)) result = last_file_error();
	if (result.failed())
	{
		stage.reset();
		::unlink(path.str().c_str());
		return {};
	}
	return stage;
}

platform::detail::held_file platform::detail::describe_held(const file_ptr& token)
{
	held_file result;
	struct stat held{};
	const auto* const file = token_of(token, held);
	sys::file_status status;
	if (!file || !sys::status_of(file->descriptor(), status)) return result;

	auto& attributes = result.attributes;
	attributes.presence = file_presence::found;
	attributes.size = status.size;
	attributes.modified = to_ticks(status.modified);
	if (status.created) attributes.created = to_ticks(*status.created);
	if (status.identity) attributes.identity = {status.identity->first, status.identity->second, true};
	const auto path = file->path().str();
	attributes.is_readonly = ::access(path.c_str(), W_OK) != 0;
	const auto name = file->path().name().sv();
	attributes.is_hidden = name.size() > 1 && name.front() == '.';
	result.regular = S_ISREG(held.st_mode);
	const pinned_name named(path);
	result.named = named.valid() && named.holds(held);
	return result;
}

platform::mapped_file_ptr platform::map_file(const core::file_path path, const map_mode mode)
{
	const auto fd = ::open(path.str().c_str(), O_RDONLY);
	if (fd < 0) return {};

	struct stat st = {};
	if (::fstat(fd, &st) != 0 || st.st_size == 0)
	{
		::close(fd);
		return {};
	}

	auto result = mapped_file_ptr(
		new mapped_file(std::make_unique<mapped_file::impl>(fd, static_cast<uint64_t>(st.st_size))));

	if (mode == map_mode::whole_file && result->set_window(0, static_cast<uint64_t>(st.st_size)).empty())
	{
		return {};
	}

	return result;
}

platform::file_attributes_t platform::file_attributes(const core::file_path path)
{
	return attributes_from_stat(path.str());
}

platform::file_attributes_t platform::file_attributes(const core::folder_path path)
{
	return attributes_from_stat(std::string(path.text()));
}

platform::file_op_result platform::delete_file(const core::file_path path)
{
	if (::unlink(path.str().c_str()) != 0)
	{
		return {file_op_result_code::failed, std::string(::strerror(errno))};
	}

	return {file_op_result_code::ok};
}

platform::file_op_result platform::make_file_writable(const core::file_path path)
{
	struct stat st = {};
	if (::stat(path.str().c_str(), &st) != 0)
	{
		return {file_op_result_code::failed, std::string(::strerror(errno))};
	}

	if ((st.st_mode & S_IWUSR) != 0)
	{
		return {file_op_result_code::ok};
	}

	if (::chmod(path.str().c_str(), st.st_mode | S_IWUSR) != 0)
	{
		return {file_op_result_code::failed, std::string(::strerror(errno))};
	}

	return {file_op_result_code::ok};
}

platform::file_op_result platform::set_file_attributes(const core::file_path path,
                                                       const std::optional<uint64_t> modified,
                                                       const std::optional<bool> readonly)
{
	struct stat st = {};
	if (::stat(path.str().c_str(), &st) != 0) return {file_op_result_code::failed, std::string(::strerror(errno))};

	if (modified)
	{
		constexpr uint64_t unix_epoch_in_filetime = 11'644'473'600ull * 10'000'000ull;
		if (*modified < unix_epoch_in_filetime)
			return {file_op_result_code::failed, "The timestamp is before the Unix epoch."};
		const auto unix_ticks = *modified - unix_epoch_in_filetime;
		const auto accessed = sys::accessed_time(st);
		const timespec times[2] = {
			{accessed.tv_sec, accessed.tv_nsec},
			{static_cast<time_t>(unix_ticks / 10'000'000ull), static_cast<long>((unix_ticks % 10'000'000ull) * 100)},
		};
		if (::utimensat(AT_FDCWD, path.str().c_str(), times, 0) != 0)
			return {file_op_result_code::failed, std::string(::strerror(errno))};
	}

	if (readonly)
	{
		auto mode = st.st_mode;
		if (*readonly) mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
		else mode |= S_IWUSR;
		if (::chmod(path.str().c_str(), mode) != 0)
			return {file_op_result_code::failed, std::string(::strerror(errno))};
	}

	return {file_op_result_code::ok};
}

std::optional<double> platform::file_age_seconds(const core::file_path path)
{
	const auto attributes = file_attributes(path);
	if (!attributes.exists()) return {};

	const auto now = std::chrono::system_clock::now().time_since_epoch();
	const auto current = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count()) /
	                     1000.0;
	constexpr double filetime_to_unix = 11'644'473'600.0;
	const auto modified = static_cast<double>(attributes.modified) / 10'000'000.0 - filetime_to_unix;
	return std::max(0.0, current - modified);
}

platform::file_op_result platform::create_folder(const core::folder_path path)
{
	const std::string text(path.text());
	std::string partial;

	// Every parent has to exist, and the Windows implementation creates the chain too.
	for (size_t i = 0; i <= text.size(); ++i)
	{
		if (i == text.size() || text[i] == '/')
		{
			if (i > 0)
			{
				partial.assign(text, 0, i);

				if (::mkdir(partial.c_str(), 0755) != 0)
				{
					if (errno != EEXIST) return {file_op_result_code::failed, std::string(::strerror(errno))};
					struct stat existing = {};
					if (::stat(partial.c_str(), &existing) != 0)
						return {file_op_result_code::failed, std::string(::strerror(errno))};
					if (!S_ISDIR(existing.st_mode))
						return {file_op_result_code::failed, std::string(::strerror(ENOTDIR))};
				}
			}
		}
	}

	return {file_op_result_code::ok};
}

platform::file_op_result platform::copy_file(const core::file_path existing, const core::file_path destination,
                                             const bool fail_if_exists, const bool can_create_folder)
{
	if (can_create_folder)
	{
		const auto folder = destination.folder();
		if (!exists(folder)) create_folder(folder);
	}

	const auto src = ::open(existing.str().c_str(), O_RDONLY);
	if (src < 0) return {file_op_result_code::failed, std::string(::strerror(errno))};

	struct stat src_st = {};
	if (::fstat(src, &src_st) != 0)
	{
		const auto stat_error = errno;
		::close(src);
		return {file_op_result_code::failed, std::string(::strerror(stat_error))};
	}

	struct stat dst_st = {};
	const auto destination_exists = ::stat(destination.str().c_str(), &dst_st) == 0;
	if (!fail_if_exists && destination_exists && same_file_identity(src_st, dst_st))
	{
		::close(src);
		return {file_op_result_code::failed, "source and destination are the same file"};
	}

	copy_write_call_count = 0;
	copy_interrupted = false;

	if (!fail_if_exists)
	{
		if (destination_exists && ::access(destination.str().c_str(), W_OK) != 0)
		{
			const auto access_error = errno;
			::close(src);
			return {file_op_result_code::failed, std::string(::strerror(access_error))};
		}

		const auto stage = open_copy_stage(destination.folder());
		if (!stage.has_value())
		{
			const auto stage_error = errno;
			::close(src);
			return {file_op_result_code::failed, std::string(::strerror(stage_error))};
		}

		const auto [stage_path, dst] = *stage;
		if (destination_exists && ::fchmod(dst, dst_st.st_mode & 07777) != 0)
		{
			const auto chmod_error = errno;
			::close(src);
			::close(dst);
			::unlink(stage_path.str().c_str());
			return {file_op_result_code::failed, std::string(::strerror(chmod_error))};
		}

		auto result = copy_file_bytes(src, dst);
		const auto close_src = ::close(src);
		const auto close_src_error = errno;
		const auto close_dst = close_copy_fd(dst, true);
		const auto close_dst_error = errno;

		if (result.success() && close_src != 0)
		{
			result = {file_op_result_code::failed, std::string(::strerror(close_src_error))};
		}

		if (result.success() && close_dst != 0)
		{
			result = {file_op_result_code::failed, std::string(::strerror(close_dst_error))};
		}

		if (result.success() && ::rename(stage_path.str().c_str(), destination.str().c_str()) != 0)
		{
			result = {file_op_result_code::failed, std::string(::strerror(errno))};
		}

		if (result.failed()) ::unlink(stage_path.str().c_str());
		return result;
	}

	// O_EXCL is the refusal, not a preceding exists() check: a destination created between the two
	// would be opened with O_TRUNC and overwritten, which is the file the caller asked to protect.
	const auto dst = ::open(destination.str().c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (dst < 0)
	{
		const auto open_error = errno;
		::close(src);

		if (open_error == EEXIST)
		{
			return {file_op_result_code::already_exists};
		}

		return {file_op_result_code::failed, std::string(::strerror(open_error))};
	}

	auto result = copy_file_bytes(src, dst);
	const auto close_src = ::close(src);
	const auto close_src_error = errno;
	const auto close_dst = close_copy_fd(dst, true);
	const auto close_dst_error = errno;

	if (result.success() && close_src != 0)
	{
		result = {file_op_result_code::failed, std::string(::strerror(close_src_error))};
	}

	if (result.success() && close_dst != 0)
	{
		result = {file_op_result_code::failed, std::string(::strerror(close_dst_error))};
	}

	if (result.failed()) ::unlink(destination.str().c_str());
	return result;
}

void platform::test_posix_copy_file_failures(posix_copy_file_test_failures failures)
{
	copy_file_failures = failures;
	copy_write_call_count = 0;
	copy_interrupted = false;
}

void platform::test_posix_clear_copy_file_failures()
{
	test_posix_copy_file_failures({});
}

platform::file_op_result platform::replace_file(const core::file_path destination, const core::file_path existing,
                                                const bool create_originals,
                                                const std::optional<file_attributes_t> expected_destination)
{
	// The replacement's bytes have to be on the volume before it is swapped in, or a crash between
	// the two leaves the destination naming an empty file.
	{
		const auto fd = ::open(existing.str().c_str(), O_RDONLY);
		if (fd < 0) return {file_op_result_code::failed, std::string(::strerror(errno))};

		const auto flushed = ::fsync(fd) == 0;
		const auto flush_errno = errno;
		::close(fd);

		if (!flushed) return {file_op_result_code::failed, std::string(::strerror(flush_errno))};
	}

	// A failed query is not proof of absence, so a backup that was asked for is never skipped on one.
	const auto destination_presence = test_replace_destination_presence ? test_replace_destination_presence(destination)
	                                                                    : file_attributes(destination).presence;

	if (create_originals && destination_presence == file_presence::unknown)
	{
		return {file_op_result_code::failed, std::format("Could not check {} before replacing it", destination.str())};
	}

	if (create_originals && destination_presence == file_presence::found)
	{
		const auto base_name = std::string(destination.file_name_without_extension()) + ".original"s;
		const auto extension = destination.extension();
		core::file_path backup;

		// A requested backup is part of the contract, so keep uniquifying rather than replacing the
		// destination with no new recovery point when an earlier .original is already there.
		for (auto attempt = 0; attempt < 1000 && backup.is_empty(); ++attempt)
		{
			const auto name = attempt == 0 ? base_name : std::format("{}.{}", base_name, attempt);
			const auto candidate = core::file_path(existing.folder(), name, extension);

			if (!exists(candidate)) backup = candidate;
		}

		if (backup.is_empty())
		{
			return {file_op_result_code::failed, std::format("Could not create a backup of {}", destination.str())};
		}

		if (const auto backup_result = copy_file(destination, backup, true, false); backup_result.failed())
		{
			return backup_result;
		}
	}

	if (expected_destination)
	{
		const auto current = file_attributes(destination);
		if (!current.exists() || current.modified != expected_destination->modified ||
		    current.size != expected_destination->size)
		{
			return {file_op_result_code::already_exists,
			        std::format("Destination changed since review: {}", destination.str())};
		}
	}

	// Opened before the rename on purpose: a descriptor follows the inode, so this keeps reading the
	// bytes just written whatever later happens to the name. That is what Windows needs a rename by
	// handle to achieve.
	const auto fd = ::open(existing.str().c_str(), O_RDONLY);

	// rename is atomic within a filesystem, which is the property the write pipeline depends on.
	if (::rename(existing.str().c_str(), destination.str().c_str()) != 0)
	{
		const auto rename_errno = errno;
		if (fd >= 0) ::close(fd);
		return {file_op_result_code::failed, std::string(::strerror(rename_errno))};
	}

	file_op_result result{file_op_result_code::ok};

	if (fd >= 0)
	{
		struct stat st = {};
		if (::fstat(fd, &st) == 0) result.modified = to_ticks(sys::modified_time(st));

		result.coherent_handle = std::make_shared<posix_file>(fd, destination);
	}

	return result;
}

bool platform::wait_for_unlocked_write(const core::file_path path)
{
	// POSIX has no mandatory locking, so a file is never held open against a writer the way it is
	// on Windows. Writability is the only question left.
	return ::access(path.str().c_str(), W_OK) == 0 || !exists(path);
}

std::string platform::file_write_error(const core::file_path path)
{
	// Probe write access the same way a metadata writer would, so the caller can report the
	// concrete reason instead of an opaque toolkit error. Without mandatory locking the answer is
	// about permissions, a read-only mount or a missing file rather than another process.
	const auto fd = ::open(path.str().c_str(), O_WRONLY);

	if (fd < 0)
	{
		return std::string(::strerror(errno));
	}

	::close(fd);
	return {};
}

core::file_path platform::temp_file(const std::string_view ext, const core::folder_path folder)
{
	const auto dir = folder.is_empty() ? known_path(known_folder::app_cache_data) : folder;

	// Only the default folder is this function's to create. A caller that names a folder is staging
	// beside its own files, and a folder that is not there is that caller's failure to report - as
	// on Windows, where this only ever picks a name. Creating it here let a save into a missing
	// folder succeed on this backend alone.
	if (folder.is_empty() && !exists(dir)) create_folder(dir);

	for (auto attempt = 0; attempt < 64; ++attempt)
	{
		uint32_t r = 0;
		core::generate_random_bytes(std::bit_cast<uint8_t*>(&r), sizeof(r));

		const auto name = std::format("{}_{:08x}{}", core::app_file_stem(), r, ext);
		const auto candidate = dir.combine_file(name);

		if (!exists(candidate)) return candidate;
	}

	return dir.combine_file(std::format("{}_fallback{}", core::app_file_stem(), ext));
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Enumeration
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::folder_contents platform::iterate_file_items(const core::folder_path folder, const bool show_hidden)
{
	folder_contents result;

	const std::string path(folder.text());
	auto* const dir = ::opendir(path.c_str());
	if (dir == nullptr)
	{
		const auto open_error = errno;
		if (open_error == ENOENT || open_error == ENOTDIR)
		{
			struct stat parent = {};
			const auto parent_path = std::string(folder.parent().text());
			if (::stat(parent_path.c_str(), &parent) == 0 && S_ISDIR(parent.st_mode))
			{
				result.success = true;
			}
		}

		return result;
	}

	for (;;)
	{
		// Cleared immediately before each call so the check after the loop sees only that call's
		// outcome: ::stat below sets errno on the entries it skips, and a directory whose last entry
		// was one of those has not failed.
		errno = 0;
		const auto* const entry = ::readdir(dir);
		if (entry == nullptr) break;

		const std::string_view name(entry->d_name);
		if (name == "." || name == "..") continue;
		if (!show_hidden && name.size() > 1 && name.front() == '.') continue;

		const auto full = std::format("{}/{}", path, name);

		struct stat link_st = {};
		if (::lstat(full.c_str(), &link_st) != 0) continue;
		auto attributes = attributes_from_stat(full, S_ISLNK(link_st.st_mode));

		struct stat st = {};
		if (::stat(full.c_str(), &st) != 0) continue;

		if (S_ISDIR(st.st_mode))
		{
			result.folders.emplace_back(folder_info{core::cache(name), attributes, !S_ISLNK(link_st.st_mode)});
		}
		else if (S_ISREG(st.st_mode))
		{
			// There is no cloud placeholder to detect here, but the online/offline model itself is
			// portable, so the seam that stands in for one is honoured as it is on Windows.
			if (test_offline_predicate && test_offline_predicate(folder.combine_file(name)))
			{
				attributes.is_offline = true;
			}

			result.files.emplace_back(file_info{folder, core::cache(name), attributes});
		}
	}

	// readdir answers null for both the end of the directory and a failure, and the caller expires
	// every entry a successful listing did not mention. A short listing reported as a complete one
	// would take the rest of the folder out of the index.
	const auto walk_error = errno;

	::closedir(dir);

	if (walk_error != 0)
	{
		core::log(__FUNCTION__, std::format("enumeration of {} failed: {}", path, ::strerror(walk_error)));
		return {};
	}

	result.success = true;
	return result;
}

std::string platform::file_op_result::format_error(const std::string_view text, const std::string_view more_text) const
{
	std::string result(text);

	if (!error_message.empty())
	{
		if (!result.empty()) result += ": ";
		result += error_message;
	}

	if (!more_text.empty())
	{
		if (!result.empty()) result += " ";
		result += more_text;
	}

	if (result.empty() && failed())
	{
		result = code == file_op_result_code::already_exists ? std::string(::strerror(EEXIST))
		                                                     : std::string(platform::text().error_unknown.sv());
	}

	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Not yet ported: desktop integration. docs/platform.md records which of these map to XDG portals and
// which have no counterpart here at all.
///////////////////////////////////////////////////////////////////////////////////////////////////

// A recursive browse shows files from every level and no folder rows at all, so the folders are
// answered only for a scope that is one level deep. The wildcard names files, not folders.
std::vector<platform::folder_info> platform::select_folders(const core::item_selector& selector, const bool show_hidden)
{
	if (selector.is_recursive()) return {};

	return iterate_file_items(selector.folder(), show_hidden).folders;
}

std::vector<platform::file_info> platform::select_files(const core::item_selector& selector, const bool show_hidden)
{
	std::vector<file_info> results;

	const auto recursive = selector.is_recursive();
	const auto has_wildcard = selector.has_wildcard();

	std::vector<core::folder_path> pending = {selector.folder()};

	while (!pending.empty())
	{
		const auto folder = pending.back();
		pending.pop_back();

		const auto contents = iterate_file_items(folder, show_hidden);

		for (const auto& file : contents.files)
		{
			if (has_wildcard && !core::wildcard_icmp(file.name, selector.wildcard())) continue;
			results.emplace_back(file);
		}

		if (recursive)
		{
			for (const auto& child : contents.folders)
			{
				const auto child_path = folder.combine(child.name);
				if (!is_directory_symlink(child_path)) pending.emplace_back(child_path);
			}
		}
	}

	return results;
}

core::count_and_size platform::calc_folder_summary(const core::folder_path folder, const bool show_hidden,
                                                   const core::cancel_token& token)
{
	core::count_and_size result;

	// Recursion is bounded by the token the caller already owns, as on Windows.
	const auto contents = iterate_file_items(folder, show_hidden);

	for (const auto& f : contents.files)
	{
		if (token.is_cancelled()) return result;
		result.add(core::file_size(f.attributes.size));
	}

	for (const auto& sub : contents.folders)
	{
		if (token.is_cancelled()) return result;
		const auto child_path = folder.combine(sub.name);
		if (!is_directory_symlink(child_path)) result += calc_folder_summary(child_path, show_hidden, token);
	}

	return result;
}

std::chrono::milliseconds platform::caret_blink_time()
{
	return std::chrono::milliseconds{530};
}

uint32_t platform::process_id()
{
	return static_cast<uint32_t>(::getpid());
}

std::string platform::format_time(const core::date_t date)
{
	return format_date_time(date);
}

core::date_t platform::dos_date_to_ts(const uint16_t dos_date, const uint16_t dos_time)
{
	// The MS-DOS packing an archive entry carries: two-second resolution, and a year counted from
	// 1980. It records local time, so mktime is the right conversion rather than timegm.
	struct tm parts = {};
	parts.tm_mday = dos_date & 0x1f;
	parts.tm_mon = ((dos_date >> 5) & 0x0f) - 1;
	parts.tm_year = ((dos_date >> 9) & 0x7f) + 80;
	parts.tm_sec = (dos_time & 0x1f) * 2;
	parts.tm_min = (dos_time >> 5) & 0x3f;
	parts.tm_hour = (dos_time >> 11) & 0x1f;
	parts.tm_isdst = -1;

	// An entry can carry an out-of-range date; report "no date" rather than the value mktime would
	// normalise it into.
	if (parts.tm_mday < 1 || parts.tm_mon < 0 || parts.tm_mon > 11) return {};
	if (parts.tm_hour > 23 || parts.tm_min > 59 || parts.tm_sec > 59) return {};

	const auto when = mktime(&parts);
	if (when == static_cast<time_t>(-1)) return {};

	return core::date_t((static_cast<uint64_t>(when) + ft_epoch_to_unix_seconds) * ft_ticks_per_second);
}

bool platform::created_date(const core::file_path path, const core::date_t dt)
{
	// POSIX cannot set a creation time, so report the failure rather than a silent no-op that
	// a caller would record as a written date.
	(void)path;
	(void)dt;
	return false;
}

bool platform::is_valid_file_name(const std::string_view name)
{
	if (name.empty()) return false;
	if (name == "." || name == "..") return false;

	// The only bytes a POSIX file system refuses. The Windows implementation additionally rejects the
	// reserved device names and trailing dots and spaces, none of which mean anything here.
	return !name.contains('/') && !name.contains('\0');
}

platform::local_folders_result platform::local_folders()
{
	local_folders_result result;
	result.pictures = known_path(known_folder::pictures);
	result.video = known_path(known_folder::video);
	result.music = known_path(known_folder::music);
	result.desktop = known_path(known_folder::desktop);
	result.downloads = known_path(known_folder::downloads);
	return result;
}

std::string platform::format_number(const std::string& num_text)
{
	// Thousands separators come from the C locale; the C.UTF-8 default groups nothing, which is
	// what the Windows implementation produces for an invalid locale too.
	return num_text;
}

platform::file_hash_counters platform::file_hash_perf;

uint32_t platform::file_crc32(const core::file_path path)
{
	return file_crc32(path, {});
}

uint32_t platform::file_crc32(const core::file_path path, const core::cancel_token& token)
{
	return file_crc32_checked(path, token).value_or(0);
}

std::optional<uint32_t> platform::file_crc32_checked(const core::file_path path, const core::cancel_token& token)
{
	const auto f = open_file(path, file_open_mode::sequential_scan);
	if (!f) return {};

	const auto size = f->size();
	uint64_t total_read = 0;

	// core::crc32c seeds with CRCINIT and inverts on the way out; the incremental form does
	// neither, so a chained call has to do both itself or it computes a different checksum.
	uint32_t crc = core::crc32c_init;
	std::vector<uint8_t> buffer(64 * 1024);

	for (;;)
	{
		if (token.is_cancelled()) return {};

		const auto n = f->read(buffer.data(), buffer.size());
		if (n == 0) break;

		crc = core::crc32c(crc, buffer.data(), static_cast<size_t>(n));
		total_read += n;
	}

	// A file truncated by another process reads short without failing, and a partial checksum would
	// be recorded as if it described the whole file.
	return total_read == size ? std::optional{~crc} : std::nullopt;
}

std::string platform::user_name()
{
	const auto* const name = std::getenv("USER");
	return name != nullptr ? std::string(name) : std::string("user");
}

// The system's words for the last call's failure, as Windows gives GetLastError()'s; empty when errno holds none.
std::string platform::last_os_error()
{
	const auto error = errno;
	return error != 0 ? std::system_category().message(error) : std::string();
}

void platform::read_files_async(const std::span<const core::file_path> paths,
                                const core::function_ref<void(size_t index, async_file_read_result result)> on_complete,
                                const core::cancel_token& token, const size_t max_in_flight,
                                const uint64_t max_file_size)
{
	if (paths.empty() || !on_complete) return;

	const auto concurrency = std::clamp<size_t>(max_in_flight, 1, 64);
	parallel_for(paths.size(), [&](const size_t idx)
	{
		if (token.is_cancelled()) return;
		const auto path = paths[idx];
		const auto f = open_file(path, file_open_mode::sequential_scan);
		if (!f)
		{
			file_op_result err{file_op_result_code::failed};
			err.error_message = last_os_error();
			on_complete(idx, {path, {}, std::move(err)});
			return;
		}
		const auto size = f->size();
		if (size > max_file_size)
		{
			file_op_result err{file_op_result_code::failed};
			err.error_message = "file exceeds maximum read size";
			on_complete(idx, {path, {}, std::move(err)});
			return;
		}
		core::blob blob(static_cast<size_t>(size));
		size_t offset = 0;
		while (offset < blob.size())
		{
			if (token.is_cancelled())
			{
				on_complete(idx, {path, {}, {file_op_result_code::cancelled}});
				return;
			}
			const auto n = f->read(blob.data() + offset, blob.size() - offset);
			if (n == 0) break;
			offset += static_cast<size_t>(n);
		}
		blob.resize(offset);
		on_complete(idx, {path, std::move(blob), {file_op_result_code::ok}});
	}, concurrency);
}
