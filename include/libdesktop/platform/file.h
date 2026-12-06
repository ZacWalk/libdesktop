// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Files and folders: the known and local folders; opening, reading, hashing and mapping files; replacing them
// atomically; moving, copying and deleting them - to the wastebasket where asked; and paths as the file system and
// streams take them.

#pragma once

#include "libdesktop/core.h"

#include <filesystem>

namespace platform
{
	// The folders a media library starts from: the user's own and those of the sync clients installed.
	struct local_folders_result
	{
		core::folder_path pictures;
		core::folder_path video;
		core::folder_path music;
		core::folder_path desktop;
		core::folder_path downloads;
		core::folder_path dropbox_photos;
		core::folder_path onedrive_pictures;
		core::folder_path onedrive_video;
		core::folder_path onedrive_music;
	};

	core::unique_folders known_folders();
	local_folders_result local_folders();
	bool is_valid_file_name(std::string_view name);

	// A failed query is not proof of absence. Access denied, an offline volume or a dropped network
	// share all fail the same call as a deleted file, so they stay `unknown` and a caller that would
	// delete or overwrite on "not there" cannot act on a guess.
	enum class file_presence
	{
		unknown,
		not_found,
		found,
	};

	struct file_attributes_t
	{
		file_presence presence = file_presence::unknown;
		bool is_readonly = false;
		bool is_offline = false;
		bool is_hidden = false;
		bool is_reparse = false;
		uint64_t modified = 0;
		uint64_t created = 0;
		uint64_t size = 0;
		struct identity_t
		{
			uint64_t volume = 0;
			uint64_t index = 0;
			bool valid = false;

			bool operator==(const identity_t&) const = default;
		} identity;

		bool exists() const { return presence == file_presence::found; }
		bool confirmed_missing() const { return presence == file_presence::not_found; }
	};

	struct file_info
	{
		core::folder_path folder = {};
		core::cached name = {};
		file_attributes_t attributes = {};
	};

	struct folder_info
	{
		core::cached name = {};
		file_attributes_t attributes = {};
		bool can_recurse = true;
	};

	struct folder_contents
	{
		std::vector<folder_info> folders;
		std::vector<file_info> files;
		bool success = false;

		folder_contents() noexcept = default;
		folder_contents(const folder_contents&) = delete;
		folder_contents& operator=(const folder_contents&) = delete;
		folder_contents(folder_contents&&) noexcept = default;
		folder_contents& operator=(folder_contents&&) noexcept = default;
	};

	// Identifies the concrete file backend so identity-pinned operations downcast via a 1-byte tag instead of RTTI.
	enum class file_backend : uint8_t
	{
		custom,
		win32,
		posix,
	};

	class file
	{
	protected:
		file_backend _backend = file_backend::custom;

		explicit file(const file_backend backend = file_backend::custom) noexcept : _backend(backend) {}

	public:
		virtual ~file() = default;

		[[nodiscard]] file_backend backend() const noexcept { return _backend; }

		enum class whence
		{
			begin,
			current,
			end
		};

		virtual uint64_t size() const = 0;
		// Reads and writes at the file's own position, which each moves on, as a stream is read through or written.
		virtual uint64_t read(uint8_t* buf, uint64_t buf_size) const = 0;
		virtual uint64_t write(const uint8_t* data, uint64_t size) = 0;
		// Reads and writes at offset, leaving the file's own position where it was, so readers sharing the handle -
		// a library's stream, a scan beside a playback - never move each other.
		virtual uint64_t read_at(uint64_t offset, uint8_t* buf, uint64_t buf_size) const = 0;
		virtual uint64_t write_at(uint64_t offset, const uint8_t* data, uint64_t size) = 0;
		// Makes earlier writes durable enough to report success. A false result means the caller
		// cannot claim the requested file was fully persisted.
		virtual bool flush() const = 0;
		virtual uint64_t seek(uint64_t pos, whence w) const = 0;
		virtual uint64_t pos() const = 0;
		virtual bool trunc(uint64_t pos) const = 0;
		virtual core::file_path path() const = 0;
	};

	using file_ptr = std::shared_ptr<file>;

	// A file the application opened, as the stream a library reads through - Base is that library's interface,
	// libfiles::stream say, whose virtual size() and read(offset, data, size) this answers - read at offsets, so it
	// shares no position with another reader of the handle. libdesktop names no such library: Base brings its shape.
	template <class Base> class file_stream : public Base
	{
	public:
		explicit file_stream(file_ptr file) : _file(std::move(file)) {}

		std::uint64_t size() override { return _file ? _file->size() : 0; }

		std::size_t read(const std::uint64_t offset, void* data, const std::size_t size) override
		{
			return _file ? static_cast<std::size_t>(_file->read_at(offset, static_cast<uint8_t*>(data), size)) : 0;
		}

		const file_ptr& file() const { return _file; }

	protected:
		file_ptr _file;
	};

	// The same for a stream a library writes too - Base is its writable interface, libfiles::writable_stream say,
	// whose write(offset, data, size), resize(size) and flush() this answers as well: a file patched in place, or a
	// replacement written whole.
	template <class Base> class writable_file_stream final : public file_stream<Base>
	{
	public:
		using file_stream<Base>::file_stream;

		bool write(const std::uint64_t offset, const void* data, const std::size_t size) override
		{
			return this->_file && this->_file->write_at(offset, static_cast<const uint8_t*>(data), size) == size;
		}

		bool resize(const std::uint64_t size) override { return this->_file && this->_file->trunc(size); }

		bool flush() override { return this->_file && this->_file->flush(); }
	};

	enum class map_mode
	{
		// One view over the whole file. data() is the file; touching all of it makes all of it
		// resident, so this suits random sampling rather than a full scan.
		whole_file,
		// No view until set_window is called. Lets a full scan keep only a bounded window
		// resident, which is both smaller and faster than scanning a whole-file view.
		windowed,
	};

	// A read-only view of a file's bytes backed by the file itself rather than by heap.
	//
	// The pages are clean and shared, so they cost no commit charge and do not appear in the
	// private working set that Task Manager reports as "Memory". They are also evictable without
	// a pagefile write, because the file on disk is already their backing store. That makes this
	// the cheapest way to read a large data file that is scanned once and then sampled at random.
	//
	// Only touched pages become resident, so mapping a whole file and reading a few records out of
	// it costs a few pages rather than the file size.
	class mapped_file final : public core::no_copy
	{
	public:
		~mapped_file();

		uint64_t file_size() const;

		// The current view. Empty for a windowed mapping until set_window succeeds.
		core::cspan data() const;

		// Re-points the view at [offset, offset + len), clamped to the file. The returned span
		// starts exactly at offset even though the underlying view is granularity-aligned. The
		// previous view is invalidated, so callers must not retain spans across a call.
		//
		// Concurrency: data() and file_size() are safe to call from any number of threads, so a
		// whole-file mapping can be shared by readers. set_window mutates the view and is not, so a
		// shared mapping must not be re-windowed while readers hold it.
		core::cspan set_window(uint64_t offset, uint64_t len);

		// Drops the mapped pages from the working set without unmapping. The data stays valid and
		// faults back in on next touch, trading a soft fault for a smaller reported figure.
		void release_working_set();

	private:
		struct impl;
		explicit mapped_file(std::unique_ptr<impl> state) noexcept;
		std::unique_ptr<impl> _impl;

		friend std::shared_ptr<mapped_file> map_file(core::file_path, map_mode);
	};

	using mapped_file_ptr = std::shared_ptr<mapped_file>;

	// Null when the file is missing, empty or cannot be mapped.
	mapped_file_ptr map_file(core::file_path path, map_mode mode = map_mode::whole_file);

	enum class file_open_mode
	{
		read,
		write,
		create,
		// Truncates on open but shares read access only, so a second live writer fails with a
		// sharing violation while a closed log can be replaced.
		create_exclusive,
		create_new,
		sequential_scan,
		read_write,
		// Read sources while allowing other readers, writers and renames.
		read_shared,
	};

	// The path form the OS and native third-party libraries take. Windows needs UTF-16, with the
	// \\?\ prefix once the path is long; elsewhere the file system takes the UTF-8 bytes as they
	// are. Portable callers pass it straight through and never inspect it.
	using native_path = std::filesystem::path::string_type;

	native_path to_file_system_path(core::file_path path);
	native_path to_file_system_path(core::folder_path path);

	// The same path a native API would be given, as UTF-8, for the third-party libraries that take a
	// byte path on every platform. On Windows this still carries the \\?\ prefix for a long path, so
	// it is not interchangeable with core::file_path::str().
	std::string to_utf8_file_system_path(core::file_path path);

	// std::fstream accepts a std::filesystem::path everywhere, but only MSVC accepts a std::wstring.
	// Going through this keeps stream call sites free of any assumption about the native encoding.
	std::filesystem::path to_stream_path(core::file_path path);
	std::filesystem::path to_stream_path(core::folder_path path);

	enum class known_folder
	{
		running_app_folder,
		test_files_folder,
		// This application's own folders for data and for what can be rebuilt; known_path makes them where they are
		// missing.
		app_data,
		// The user's roaming application-data root, shared by every application (app_data is this application's own folder).
		roaming_app_data,
		app_cache_data,
		downloads,
		pictures,
		video,
		music,
		documents,
		desktop,
		dropbox_photos,
		onedrive_pictures,
		onedrive_video,
		onedrive_music,
		onedrive_camera_roll,
		// The user's own folder, which holds the rest: the profile on Windows, $HOME on Linux.
		home,
	};

	core::folder_path known_path(known_folder f);
	file_ptr open_file(core::file_path path, file_open_mode mode);
	enum class file_lock_mode
	{
		read,
		rename_delete
	};
	// Pins the object without following reparse points. On Windows, both modes exclude writers;
	// read permits renames, while rename_delete also excludes other rename/delete handles.
	file_ptr open_file_lock(core::file_path path, file_lock_mode mode = file_lock_mode::rename_delete);
	uint32_t file_crc32(core::file_path path);
	uint32_t file_crc32(core::file_path path, const core::cancel_token& token);
	std::optional<core::sha256_digest> file_sha256(core::file_path path, const core::cancel_token& token = {});
	std::optional<core::sha256_digest> file_sha256(const file_ptr& file, const core::cancel_token& token = {});

	// The same checksum, with "could not read it" distinguished from "it checksummed to zero". A
	// caller that acts on the answer - deleting a file whose content still matches what was
	// reviewed - cannot treat two failed reads as proof the file is unchanged.
	std::optional<uint32_t> file_crc32_checked(core::file_path path, const core::cancel_token& token);

	// What checksumming whole files has cost this session, for the application's performance summary.
	struct file_hash_counters
	{
		std::atomic_uint64_t computed = 0;
		std::atomic_uint64_t failed = 0;
		std::atomic_uint64_t bytes = 0;
		std::atomic_uint64_t us = 0;
		std::atomic_uint32_t max_us = 0;
	};

	extern file_hash_counters file_hash_perf;

	enum class file_op_result_code
	{
		ok,
		cancelled,
		failed,
		// A fail-if-exists write refused because the destination is there. That is the answer to the
		// question the caller asked, not a fault, so a run can report it as a file that changed after
		// review rather than as a disk error.
		already_exists
	};

	// What a file operation did: its code, and where it failed, the system's error and words for it. An operation
	// that makes or keeps something says where in the field for it, which the others leave empty: created_files, for
	// a copy, a move, a drop or a published stage; coherent_handle and modified, for replace_file; original_path, for
	// a commit that keeps the file it replaced. As the sibling libraries' results do, it tests true where the
	// operation succeeded.
	struct file_op_result
	{
		file_op_result_code code = file_op_result_code::failed;
		std::string error_message{};
		// Copied, moved, dropped or published: the files and folders made, under the names they took.
		core::paths created_files{};

		// Set only by replace_file when it renames the replacement into place through a
		// retained handle. This is that same still-open, cache-coherent handle, positioned at
		// the start of the freshly-swapped file, so the file can be re-scanned immediately
		// without a stale by-name reopen. Null when replace_file fell back to a plain move.
		// When set, `modified` holds the file's modified time (in core::date_t ticks, i.e. the
		// value core::date_t wraps) read back from the handle.
		file_ptr coherent_handle{};
		uint64_t modified = 0;
		// Preserves the backend error for portable conditions such as cross_device_link.
		std::error_code error{};
		// Set where a commit kept the file it replaced (atomic_commit::keep_original): where it was kept. A failed commit
		// sets it only where it moved the destination's file aside and could not put it back.
		core::file_path original_path{};

		bool success() const { return code == file_op_result_code::ok; }
		bool failed() const { return code != file_op_result_code::ok; }
		explicit operator bool() const { return success(); }

		std::string format_error(std::string_view text = {}, std::string_view more_text = {}) const;
	};

	// Identity-pinned operations. A backend that cannot bind the operation to the open token returns
	// failed rather than falling back to a check-then-rename/delete sequence.
	file_op_result move_file(const file_ptr& existing, core::file_path destination, bool fail_if_exists);
	file_op_result delete_file(const file_ptr& existing);

	// open_file_lock's token, or why there is none: the system's error in result - a file another holds open, one
	// that is not there - so a caller can say which without the system's headers.
	struct file_lock_result
	{
		file_ptr file;
		file_op_result result;

		bool success() const { return file != nullptr && result.success(); }
	};

	file_lock_result open_file_lock_result(core::file_path path, file_lock_mode mode = file_lock_mode::rename_delete);

	// What a delete does with what it is given, once the user has agreed to it. On Linux the Recycle Bin is the
	// freedesktop.org Trash.
	enum class delete_mode
	{
		// To the Recycle Bin. Where the system cannot recycle something it asks before destroying it, so a delete
		// agreed to as one that can be undone never becomes permanent without asking. Linux has no one to ask: what it
		// cannot trash is left where it is, and the delete fails there.
		recycle,
		// To the Recycle Bin where the system can, and destroyed where it cannot, without asking again: for a delete
		// the user has already agreed to as permanent, because can_recycle said it could not be recycled.
		recycle_where_possible,
		// Destroyed, without the Recycle Bin and without asking.
		permanent,
		// To the Recycle Bin and nowhere else, the same on every system: what cannot be recycled is left where it is
		// and the delete fails, with nothing asked - for an application that asks can_recycle, and the user, itself.
		// Items recycled before one that cannot be stay in the Recycle Bin.
		recycle_only,
	};

	file_op_result delete_items(const std::vector<core::file_path>& files,
	                            const std::vector<core::folder_path>& folders, delete_mode mode);
	// allow_undo is delete_mode::recycle, and without it delete_mode::permanent.
	inline file_op_result delete_items(const std::vector<core::file_path>& files,
	                                   const std::vector<core::folder_path>& folders, const bool allow_undo)
	{
		return delete_items(files, folders, allow_undo ? delete_mode::recycle : delete_mode::permanent);
	}
	// Returns true if deleting the given paths would move them to the Recycle Bin.
	// Returns false when any path is on a location that bypasses the Recycle Bin
	// (for example a UNC network path), causing a permanent, unrecoverable delete.
	// On Linux it is false for a network file system, a Windows drive under WSL and a memory file system such as
	// tmpfs, and where no Trash can be made on the item's file system; it asks the mount table, never the location.
	bool can_recycle(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders);
	// What the system calls where a recycling delete moves items to, as a name in a sentence: "Recycle Bin" on
	// Windows, "Trash" on Linux.
	std::string_view wastebasket_name();
	// True when reaching the folder may wait on a network: a UNC path or a mapped network drive. Answered
	// from the path and the volume type alone, without touching the location, so a caller can tell
	// whether a presence check is affordable on a thread others are queued behind. On Linux, a folder on a
	// mount of a network file system - NFS, SMB, SSHFS and the like.
	bool is_network_location(core::folder_path folder);
	// Copies or moves through the shell. Collisions are auto-renamed unless replace_existing is set,
	// which the caller may only do having named the colliding files and had the overwrite confirmed.
	file_op_result move_or_copy(const std::vector<core::file_path>& files,
	                            const std::vector<core::folder_path>& folders, core::folder_path target, bool is_move,
	                            bool replace_existing = false);

	file_op_result delete_file(core::file_path path);
	file_op_result make_file_writable(core::file_path path);
	// Applies only the supplied attributes. A timestamp is in FILETIME ticks (the same units as
	// file_attributes_t); an unset field is left unchanged.
	file_op_result set_file_attributes(core::file_path path, std::optional<uint64_t> modified = {},
	                                   std::optional<bool> readonly = {});
	std::optional<double> file_age_seconds(core::file_path path);
	file_attributes_t file_attributes(core::file_path path);
	file_attributes_t file_attributes(core::folder_path path);
	file_op_result copy_file(core::file_path existing, core::file_path destination, bool fail_if_exists,
	                         bool can_create_folder);
	file_op_result move_file(core::file_path existing, core::file_path destination, bool fail_if_exists);
	// Disabling copying lets an application stage a cross-volume fallback behind its own review gate.
	file_op_result move_file(core::file_path existing, core::file_path destination, bool fail_if_exists,
	                         bool allow_copy);
	file_op_result move_file(core::folder_path existing, core::folder_path destination);
	file_op_result replacement_flush_result(bool flushed, std::string error_message = {});
	file_op_result replace_file(core::file_path destination, core::file_path existing, bool create_originals = false,
	                            std::optional<file_attributes_t> expected_destination = {});
	bool exists(core::file_path path);
	bool exists(core::folder_path path);
	file_op_result create_folder(core::folder_path path);
	// True when a new file can be created in the folder. Store package folders are read-only and
	// per-machine installs are read-only without elevation, so writable data must live elsewhere.
	bool is_writable(core::folder_path path);
	core::folder_path temp_folder();
	core::file_path resolve_link(core::file_path path);
	bool created_date(core::file_path path, core::date_t dt);

	core::count_and_size calc_folder_summary(core::folder_path folder, bool show_hidden,
	                                         const core::cancel_token& token);
	folder_contents iterate_file_items(core::folder_path folder, bool show_hidden);
	std::vector<folder_info> select_folders(const core::item_selector& selector, bool show_hidden);
	std::vector<file_info> select_files(const core::item_selector& selector, bool show_hidden);

	// Test seam: when set, this predicate overrides cloud-placeholder (offline) detection so
	// unit tests can simulate OneDrive Files On-Demand online-only files without real cloud
	// storage. Returning true marks the given path as offline during folder enumeration.
	extern std::function<bool(const core::file_path&)> test_offline_predicate;

	// Test seam: when set, replace_file asks this rather than the file system whether its destination
	// is there, so a test can give the answer a dropped share or a denied query gives: unknown.
	extern std::function<file_presence(const core::file_path&)> test_replace_destination_presence;

	// Returns a human-readable reason why the file cannot currently be opened for writing
	// (e.g. locked by another process, read-only, access denied), or an empty string if it
	// can be opened. Used to turn opaque metadata-write failures into an actionable message.
	std::string file_write_error(core::file_path path);
	// Bounded wait for a transient lock on an existing file to clear. True when it became writable.
	bool wait_for_unlocked_write(core::file_path path);
	core::file_path temp_file(std::string_view ext = ".tmp", core::folder_path folder = {});

	core::file_path running_app_path();

	// Filesystem queries retain both path forms; canonical_path also accepts a file-shaped path.
	bool is_directory(const core::file_path& path);
	bool is_directory(const core::folder_path& path);

	struct async_file_read_result
	{
		core::file_path path;
		core::blob data;
		file_op_result status;
	};

	// Reads multiple files asynchronously into memory, invoking on_complete(index, result) as each finishes (not
	// necessarily in index order). Stops launching new reads and cancels in-flight ones when token cancels. On Windows
	// uses FILE_FLAG_OVERLAPPED + an I/O completion port on a single loop (zero extra threads); on POSIX overlaps reads
	// on the shared worker pool up to max_in_flight.
	void read_files_async(std::span<const core::file_path> paths,
	                      core::function_ref<void(size_t index, async_file_read_result result)> on_complete,
	                      const core::cancel_token& token = {}, size_t max_in_flight = 8,
	                      uint64_t max_file_size = core::max_file_load_size);

	// Directory paths use the type-safe folder_path form; canonical_path also has a file_path
	// overload for callers that carry a file-shaped path to a directory.
	core::folder_path current_directory();
	core::file_path canonical_path(const core::file_path& path);
	core::folder_path canonical_path(const core::folder_path& path);
	bool is_path_within(const core::file_path& root, const core::file_path& path);
	bool is_path_within(const core::folder_path& root, const core::file_path& path);
	bool is_path_within(const core::folder_path& root, const core::folder_path& path);

	// Atomic replacement stages writes beside the destination and commits them as one operation. The stage is a new
	// file of a hidden name in the destination's folder, held open - on Windows shared with readers alone - and removed
	// unless a commit publishes it. Once a call fails, the writer answers every call after with that failure.
	class atomic_file_writer final
	{
	public:
		~atomic_file_writer();
		atomic_file_writer(const atomic_file_writer&) = delete;
		atomic_file_writer& operator=(const atomic_file_writer&) = delete;

		// Appends to what the stage holds.
		file_op_result write(std::span<const uint8_t> bytes);
		// Random access for a writer that goes back - a muxer filling in an index - and reads back what it wrote.
		// Neither moves where write appends; a read answers every byte asked for or fails.
		file_op_result write_at(uint64_t offset, std::span<const uint8_t> bytes);
		file_op_result read_at(uint64_t offset, std::span<uint8_t> bytes) const;
		uint64_t size() const;
		file_op_result flush();
		// Flushes, then publishes the stage at the destination as the writer's options ask.
		file_op_result commit();
		core::file_path staged_path() const;

	private:
		struct impl;
		explicit atomic_file_writer(std::unique_ptr<impl> state) noexcept;
		std::unique_ptr<impl> _impl;

		friend struct atomic_file_writer_open_result create_atomic_file_writer_result(
			const core::file_path&, const struct atomic_file_writer_options&);
	};

	using atomic_file_writer_ptr = std::shared_ptr<atomic_file_writer>;

	struct atomic_file_writer_open_result
	{
		atomic_file_writer_ptr writer;
		file_op_result result;

		bool success() const { return writer != nullptr && result.success(); }
	};

	// What a commit does where a file is already at the destination.
	enum class atomic_commit
	{
		// Renames the stage over it.
		replace,
		// Refuses it with already_exists, even one that arrives as the stage is renamed, and publishes nothing.
		no_replace,
		// Moves it aside to the first free name of "<stem>-original<ext>", "<stem>-original (2)<ext>" and on, keeps it
		// there and names it in the result's original_path; it is put back if the stage then cannot be published. A
		// name that starts with its only dot is all stem: ".bashrc-original". With nothing to keep, publishes as
		// no_replace does. A folder or a link at the destination is refused.
		keep_original,
	};

	struct atomic_file_writer_options
	{
		atomic_commit commit = atomic_commit::replace;
		// The file the commit expects at the destination, as file_attributes answered for it. A commit held to it pins
		// the destination, and refuses with already_exists one that is gone or not that file - its identity where it
		// has one, size, times and read-only flag - comparing again after validate, immediately before it moves it
		// aside: never by name and then a rename. replace then removes it once the stage is published, and refuses a
		// read-only one. Expected missing, the destination must still be free, as with no_replace, which expects
		// nothing else.
		std::optional<file_attributes_t> expected_destination;
		// Asked last, just before the commit publishes: false refuses it with cancelled and publishes nothing.
		std::function<bool()> validate;
		// The stage starts as a copy of this file, with the attributes and times a copy carries, and write appends to
		// it. A folder or a link is refused.
		core::file_path copy_of;
	};

	atomic_file_writer_open_result create_atomic_file_writer_result(const core::file_path& destination,
	                                                                const atomic_file_writer_options& options = {});
	atomic_file_writer_ptr create_atomic_file_writer(const core::file_path& destination);

	// Publishes a complete buffer, flushing only at commit. A failure returns the original file operation result.
	[[nodiscard]] file_op_result write_file_atomically(const core::file_path& destination,
	                                                   std::span<const uint8_t> bytes,
	                                                   atomic_commit commit = atomic_commit::replace);

	// Publishes the file or folder a token from open_file_lock pins at destination as a commit publishes its stage,
	// under the same options, by a rename alone: a move within one volume, which leaves it where it was where it fails.
	// copy_of is refused.
	file_op_result move_file(const file_ptr& existing, const core::file_path& destination,
	                         const atomic_file_writer_options& options);

	enum class atomic_file_test_failure
	{
		none,
		stage_collision,
		open,
		write,
		flush,
		commit,
		// The stage's rename into place fails, after the destination's file was moved aside; and so does putting it back.
		publish,
		publish_and_restore,
	};

	void test_set_atomic_file_failure(atomic_file_test_failure failure);

	inline bool is_int32(const int64_t n)
	{
		return n >= 0 && n <= INT32_MAX;
	}

	class buffered_file final : public core::no_copy
	{
		platform::file_ptr _h;
		mutable std::unique_ptr<uint8_t, core::free_delete> _buffer;
		mutable size_t _buffer_data_size = 0;

	public:
		buffered_file() = default;

		buffered_file(platform::file_ptr h) : _h(std::move(h)) { _h->seek(0, platform::file::whence::begin); }

		~buffered_file()
		{
			_h.reset();
			_buffer.reset();
		}

		bool open_read(const core::file_path path, const bool sequential_scan = false)
		{
			_h = platform::open_file(path, sequential_scan ? platform::file_open_mode::sequential_scan
			                                               : platform::file_open_mode::read);
			return _h != nullptr;
		}

		bool write(const void* data, const uint64_t write64) const
		{
			if (!is_int32(write64) || !_h)
			{
				core::assert_true(false);
				return false;
			}

			const size_t write = static_cast<uint32_t>(write64);
			return _h->write(static_cast<const uint8_t*>(data), write) == write;
		}

		bool read(void* result, const int64_t wanted64) const
		{
			if (!is_int32(wanted64) || !_h)
			{
				core::assert_true(false);
				return false;
			}

			const auto wanted = static_cast<uint32_t>(wanted64);
			return _h->read(static_cast<uint8_t*>(result), wanted) == wanted;
		}

		std::vector<uint8_t> read(const uint64_t wanted64) const
		{
			std::vector<uint8_t> result;

			if (is_int32(wanted64) && wanted64 < core::one_meg)
			{
				const auto wanted = static_cast<uint32_t>(wanted64);
				result.resize(wanted);
				const auto read = _h->read(result.data(), wanted);
				result.resize(static_cast<size_t>(read), 0);
			}

			return result;
		}

		bool read64k() const
		{
			if (!_buffer)
			{
				_buffer = core::unique_alloc<uint8_t>(core::sixty_four_k);
			}

			constexpr auto wanted = static_cast<uint32_t>(core::sixty_four_k);
			const auto read = _h->read(_buffer.get(), wanted);
			_buffer_data_size = static_cast<size_t>(read);
			return read > 0;
		}

		const uint8_t* buffer() const { return _buffer.get(); }

		size_t buffer_data_size() const { return _buffer_data_size; }

		core::blob read_blob(const size_t size) const
		{
			core::blob result(size);
			// Deliberately not a ternary: that copy-initializes result into a prvalue instead of moving it.
			if (_h->read(result.data(), size) != size) return {};
			return result;
		}

		bool insert(const uint8_t* data, const int64_t dataSize, const int64_t start = 0,
		            const int64_t replace = 0) const
		{
			const auto size = file_size();
			if (!_h || start < 0 || replace < 0 || dataSize < 0 || start > static_cast<int64_t>(size) ||
			    replace > static_cast<int64_t>(size) - start || (dataSize > 0 && data == nullptr))
			{
				return false;
			}

			const auto delta = dataSize - replace;

			constexpr uint64_t buffer_size = core::sixty_four_k;
			const auto buffer = core::unique_alloc<char>(buffer_size);

			if (delta < 0)
			{
				auto read_pos = start + replace;
				auto write_pos = start + dataSize;
				auto remaining = size - read_pos;

				while (remaining > 0)
				{
					const auto blockSize = std::min(remaining, buffer_size);

					if (!seek_from_begin(read_pos) || !read(buffer.get(), blockSize) || !seek_from_begin(write_pos) ||
					    !write(buffer.get(), blockSize))
					{
						core::assert_true(false);
						return false;
					}

					read_pos += blockSize;
					write_pos += blockSize;
					remaining -= blockSize;
				}

				if (!_h->trunc(static_cast<uint64_t>(static_cast<int64_t>(size) + delta))) return false;
			}
			else if (delta > 0)
			{
				// move down
				auto pos = size;
				auto remaining = size - (start + replace);

				while (remaining > 0)
				{
					const auto block_size = std::min(remaining, buffer_size);

					if (!seek_from_begin(pos - block_size) || !read(buffer.get(), block_size) ||
					    !seek_from_begin(pos + delta - block_size) || !write(buffer.get(), block_size))
					{
						core::assert_true(false);
						return false;
					}

					pos -= block_size;
					remaining -= block_size;
				}
			}

			return seek_from_begin(start) && write(data, dataSize);
		}

		bool seek_from_begin(const int64_t offset) const
		{
			return _h->seek(offset, platform::file::whence::begin) == static_cast<uint64_t>(offset);
		}

		uint64_t file_size() const { return _h->size(); }
	};
	// Whole-file and staged blob operations are platform file services.
	// Explicit value-or-error whole-file readers (prefer over silent-empty blob_from_file / json_from_file for new code).
	core::expected<core::blob, file_op_result> read_file(core::file_path path, size_t max_bytes = core::max_blob_size);
	core::expected<std::string, file_op_result> read_text_file(core::file_path path,
	                                                           size_t max_bytes = core::max_blob_size);
	core::expected<core::json::json_doc, std::string> read_json_file(core::file_path path,
	                                                                 size_t max_bytes = core::max_blob_size);

	core::blob blob_from_file(core::file_path path);
	core::blob blob_head_from_file(core::file_path path, size_t max_load);
	bool blob_save_to_file(core::cspan data, core::file_path path);
	core::file_path probe_data_file(std::string_view file_name);
	core::json::json_doc json_from_file(core::file_path path);
}
