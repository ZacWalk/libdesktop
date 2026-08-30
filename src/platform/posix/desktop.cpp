// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Stand-ins for the Windows desktop integration surface, and the file operations the shell does there.
// docs/platform.md lists which of these have a counterpart and which map to nothing. The Recycle Bin is not among them:
// a delete that recycles goes to the system's wastebasket through the seam system.h declares - on Linux the
// freedesktop.org Trash, in linux/trash.cpp.
//
// Every stand-in answers what the caller already treats as "not available", so nothing can mistake a
// stub for a result. A capability query answers false, which is what keeps the commands that
// depend on it out of the interface.

#include "libdesktop/platform.h"
#include "libdesktop/platform/linux.h"
#include "system.h"

#include <unistd.h>
#include <sys/stat.h>
#include <limits.h>

///////////////////////////////////////////////////////////////////////////////////////////////////
// Shell verbs, most with no counterpart here.
///////////////////////////////////////////////////////////////////////////////////////////////////

bool platform::has_burner()
{
	return false;
}

bool platform::burn_to_cd(const std::vector<core::file_path>&, const std::vector<core::folder_path>&)
{
	return false;
}

// Printing, the desktop background, the properties sheet and scanning have no implementation here, so each capability
// query answers false and keeps its command out of an application's interface.
bool platform::can_print()
{
	return false;
}

void platform::print(const std::vector<core::file_path>&, const std::vector<core::folder_path>&)
{
}

bool platform::can_set_desktop_wallpaper()
{
	return false;
}

void platform::set_desktop_wallpaper(core::file_path)
{
}

bool platform::can_show_file_properties()
{
	return false;
}

void platform::show_file_properties(const std::vector<core::file_path>&, const std::vector<core::folder_path>&)
{
}

// Selecting the item in the file manager is org.freedesktop.FileManager1's, which nothing here calls; opening its folder
// in the desktop's handler for folders shows the file manager there, which open logs when it cannot.
void platform::show_in_file_browser(const core::file_path path)
{
	(void)platform::open(path.folder().text());
}

void platform::show_in_file_browser(const core::folder_path path)
{
	(void)platform::open(path.text());
}

std::vector<platform::open_with_entry> platform::assoc_handlers(std::string_view)
{
	return {};
}

bool platform::can_scan()
{
	return false;
}

platform::scan_result platform::scan(core::folder_path)
{
	return {};
}

// The drives scan_drives lists include removable ones, but nothing here dismounts or powers one down, so an
// application that offers Eject must be told not to.
bool platform::can_eject()
{
	return false;
}

bool platform::eject(core::folder_path)
{
	return false;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Deletion and file operations.
//
// Deleting with a recycle mode moves to the system's wastebasket, and can_recycle - the system's, beside it - answers
// whether every item could be moved there.
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	// The shell appends " (2)", " (3)" and so on to a colliding name. Matching that keeps a
	// collection that has moved between the two platforms looking like one collection.
	constexpr int max_collision_attempts = 1000;

	core::file_path collision_file_candidate(const core::folder_path folder, const std::string_view name,
	                                         const int attempt)
	{
		if (attempt == 0) return folder.combine_file(name);

		const auto extension_at = core::find_ext(name);
		const auto stem = name.substr(0, extension_at);
		const auto extension = name.substr(extension_at);
		return folder.combine_file(std::format("{} ({}){}", stem, attempt + 1, extension));
	}

	core::folder_path collision_folder_candidate(const core::folder_path parent, const std::string_view name,
	                                             const int attempt)
	{
		return attempt == 0 ? parent.combine(name) : parent.combine(std::format("{} ({})", name, attempt + 1));
	}

	platform::file_op_result create_folder_exclusive(const core::folder_path path)
	{
		if (::mkdir(std::string(path.text()).c_str(), 0755) == 0) return {platform::file_op_result_code::ok};
		if (errno == EEXIST) return {platform::file_op_result_code::already_exists};
		return {platform::file_op_result_code::failed, std::string(::strerror(errno))};
	}

	struct directory_identity
	{
		dev_t dev = 0;
		ino_t ino = 0;
	};

	bool directory_identity_of(const core::folder_path path, directory_identity& result)
	{
		struct stat st = {};
		if (::stat(std::string(path.text()).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
		result = {st.st_dev, st.st_ino};
		return true;
	}

	bool directory_identity_of_text(const std::string& path, directory_identity& result)
	{
		struct stat st = {};
		if (::stat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
		result = {st.st_dev, st.st_ino};
		return true;
	}

	bool is_directory_symlink(const core::folder_path path)
	{
		struct stat st = {};
		const std::string text(path.text());
		return ::lstat(text.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
	}

	bool same_directory(const directory_identity& left, const directory_identity& right)
	{
		return left.dev == right.dev && left.ino == right.ino;
	}

	bool destination_is_same_or_descendant(const core::folder_path source, const core::folder_path destination)
	{
		directory_identity source_id;
		if (!directory_identity_of(source, source_id)) return false;

		auto current = std::string(destination.text());

		for (;;)
		{
			char resolved[PATH_MAX] = {};
			if (::realpath(current.c_str(), resolved) != nullptr)
			{
				current = resolved;
				break;
			}

			const auto parent = core::folder_path(current).parent();
			const auto parent_text = std::string(parent.text());
			if (parent_text == current) return false;
			current = parent_text;
		}

		for (auto folder = core::folder_path(current); !folder.is_empty(); folder = folder.parent())
		{
			directory_identity current_id;
			if (directory_identity_of_text(std::string(folder.text()), current_id) &&
			    same_directory(source_id, current_id))
			{
				return true;
			}

			const auto parent = folder.parent();
			if (parent == folder) break;
		}

		return false;
	}

	platform::file_op_result copy_directory_symlink(const core::folder_path source, const core::folder_path destination,
	                                                const bool replace_existing)
	{
		std::array<char, PATH_MAX> target{};
		const auto target_len = ::readlink(std::string(source.text()).c_str(), target.data(), target.size() - 1);
		if (target_len < 0) return {platform::file_op_result_code::failed, std::string(::strerror(errno))};

		const std::string destination_text(destination.text());
		if (!replace_existing && platform::exists(destination)) return {platform::file_op_result_code::already_exists};
		if (replace_existing && platform::exists(destination) && ::unlink(destination_text.c_str()) != 0)
		{
			return {platform::file_op_result_code::failed, std::string(::strerror(errno))};
		}

		// readlink fills at most all but the last byte of the zeroed buffer, so the target ends in a NUL.
		if (::symlink(target.data(), destination_text.c_str()) != 0)
		{
			return errno == EEXIST ? platform::file_op_result{platform::file_op_result_code::already_exists}
			                       : platform::file_op_result{platform::file_op_result_code::failed,
			                                                  std::string(::strerror(errno))};
		}

		return {platform::file_op_result_code::ok};
	}

	platform::file_op_result copy_folder_contents(const core::folder_path source, const core::folder_path destination,
	                                              const bool replace_existing)
	{
		if (!replace_existing && platform::exists(destination)) return {platform::file_op_result_code::already_exists};

		if (destination_is_same_or_descendant(source, destination))
		{
			return {platform::file_op_result_code::failed, std::format("Cannot copy {} into itself", source.text())};
		}

		if (const auto created = replace_existing ? platform::create_folder(destination)
		                                          : create_folder_exclusive(destination);
		    created.failed())
		{
			return created;
		}

		// Hidden entries are part of the folder whatever the browser shows, so a copy that dropped
		// them would be a quietly incomplete copy.
		const auto contents = platform::iterate_file_items(source, true);

		// An enumeration that failed lists only part of the folder - or none of it - and copying
		// that listing and answering OK reports a folder as copied whole when it is not.
		if (!contents.success)
		{
			return {platform::file_op_result_code::failed, std::format("Could not read {}", source.text())};
		}

		for (const auto& file : contents.files)
		{
			if (platform::test_linux_before_copy_folder_file_path)
			{
				platform::test_linux_before_copy_folder_file_path(destination.combine_file(file.name));
			}

			auto result = platform::copy_file(source.combine_file(file.name), destination.combine_file(file.name),
			                                  !replace_existing, false);
			if (result.code == platform::file_op_result_code::already_exists)
			{
				return {platform::file_op_result_code::failed, std::format("Destination exists: {}", file.name)};
			}
			if (result.failed()) return result;
		}

		for (const auto& folder : contents.folders)
		{
			const auto child_source = source.combine(folder.name);
			const auto child_destination = destination.combine(folder.name);
			auto result = is_directory_symlink(child_source)
			                  ? copy_directory_symlink(child_source, child_destination, replace_existing)
			                  : copy_folder_contents(child_source, child_destination, replace_existing);
			if (result.code == platform::file_op_result_code::already_exists)
			{
				return {platform::file_op_result_code::failed, std::format("Destination exists: {}", folder.name)};
			}
			if (result.failed()) return result;
		}

		return {platform::file_op_result_code::ok};
	}

	platform::file_op_result delete_folder_contents(const core::folder_path folder)
	{
		const std::string path(folder.text());

		// A symlink to a directory enumerates as a folder, so recursing into it would delete files
		// outside the tree that was selected - and rmdir on the link would then fail, leaving the
		// damage with nothing to show for it. The link itself is what a delete removes.
		struct stat link_st = {};

		if (::lstat(path.c_str(), &link_st) == 0 && S_ISLNK(link_st.st_mode))
		{
			if (::unlink(path.c_str()) != 0)
			{
				return {platform::file_op_result_code::failed, std::string(::strerror(errno))};
			}

			return {platform::file_op_result_code::ok};
		}

		const auto contents = platform::iterate_file_items(folder, true);

		// An enumeration that failed lists only part of the folder, and rmdir below would fail on
		// what it never reached. Deleting half a tree and reporting success is the worse answer.
		if (!contents.success)
		{
			return {platform::file_op_result_code::failed, std::format("Could not read {}", folder.text())};
		}

		for (const auto& file : contents.files)
		{
			const auto result = platform::delete_file(folder.combine_file(file.name));
			if (result.failed()) return result;
		}

		for (const auto& child : contents.folders)
		{
			const auto result = delete_folder_contents(folder.combine(child.name));
			if (result.failed()) return result;
		}

		// The interface has no delete_folder: on Windows a folder only ever leaves through the shell.
		if (::rmdir(path.c_str()) != 0)
		{
			return {platform::file_op_result_code::failed, std::string(::strerror(errno))};
		}

		return {platform::file_op_result_code::ok};
	}
}

std::function<void(core::file_path)> platform::test_linux_before_claim_file_path;
std::function<void(core::folder_path)> platform::test_linux_before_claim_folder_path;
std::function<void(core::file_path)> platform::test_linux_before_copy_folder_file_path;

platform::file_op_result platform::delete_items(const std::vector<core::file_path>& files,
                                                const std::vector<core::folder_path>& folders, const delete_mode mode)
{
	const auto wastebasket = sys::wastebasket(mode);

	for (const auto& file : files)
	{
		if (const auto trashed = wastebasket(file.str()))
		{
			if (trashed->failed()) return *trashed;
			continue;
		}

		if (const auto result = delete_file(file); result.failed()) return result;
	}

	for (const auto& folder : folders)
	{
		if (const auto trashed = wastebasket(folder.text()))
		{
			if (trashed->failed()) return *trashed;
			continue;
		}

		if (const auto result = delete_folder_contents(folder); result.failed()) return result;
	}

	return {file_op_result_code::ok};
}

platform::file_op_result platform::move_or_copy(const std::vector<core::file_path>& files,
                                                const std::vector<core::folder_path>& folders,
                                                const core::folder_path target, const bool is_move,
                                                const bool replace_existing)
{
	for (const auto& folder : folders)
	{
		if (destination_is_same_or_descendant(folder, target))
		{
			return {file_op_result_code::failed, std::format("Cannot copy {} into itself", folder.text())};
		}
	}

	if (const auto created = create_folder(target); created.failed()) return created;

	file_op_result result{file_op_result_code::ok};

	// Whatever the run has already created stays in the answer. The caller selects and indexes from
	// created_files, so returning a bare failure hid every mutation that had already been made - the
	// files were on disk and nothing in the application knew about them.
	const auto stopped_by = [&result](const file_op_result& failure)
	{
		result.code = failure.code;
		result.error_message = failure.error_message;
		return result;
	};

	for (const auto& file : files)
	{
		core::file_path destination;
		file_op_result copied{file_op_result_code::failed};
		const auto attempts = replace_existing ? 1 : max_collision_attempts;

		for (auto attempt = 0; attempt < attempts; ++attempt)
		{
			destination = replace_existing ? target.combine_file(file.name())
			                               : collision_file_candidate(target, file.name(), attempt);
			if (test_linux_before_claim_file_path) test_linux_before_claim_file_path(destination);

			copied = copy_file(file, destination, !replace_existing, false);
			if (!copied.failed() || copied.code != file_op_result_code::already_exists || replace_existing) break;
		}

		if (copied.failed())
		{
			if (!replace_existing && copied.code == file_op_result_code::already_exists)
			{
				return stopped_by(
					{file_op_result_code::failed, std::format("Could not find a free name for {}", file.str())});
			}

			return stopped_by(copied);
		}

		if (is_move)
		{
			if (const auto removed = delete_file(file); removed.failed())
			{
				// The copy landed before the source refused to go, so it is named too.
				result.created_files.files.emplace_back(destination);
				return stopped_by(removed);
			}
		}

		result.created_files.files.emplace_back(destination);
	}

	for (const auto& folder : folders)
	{
		core::folder_path destination;
		file_op_result copied{file_op_result_code::failed};
		const auto attempts = replace_existing ? 1 : max_collision_attempts;

		for (auto attempt = 0; attempt < attempts; ++attempt)
		{
			destination = replace_existing ? target.combine(folder.name())
			                               : collision_folder_candidate(target, folder.name(), attempt);
			if (test_linux_before_claim_folder_path) test_linux_before_claim_folder_path(destination);

			copied = copy_folder_contents(folder, destination, replace_existing);
			if (!copied.failed() || copied.code != file_op_result_code::already_exists || replace_existing) break;
		}

		if (copied.failed())
		{
			if (!replace_existing && copied.code == file_op_result_code::already_exists)
			{
				return stopped_by(
					{file_op_result_code::failed, std::format("Could not find a free name for {}", folder.text())});
			}

			// The folder was created and partly filled before the failure, so it is named too.
			if (platform::exists(destination)) result.created_files.folders.emplace_back(destination);
			return stopped_by(copied);
		}

		if (is_move)
		{
			if (const auto removed = delete_folder_contents(folder); removed.failed())
			{
				result.created_files.folders.emplace_back(destination);
				return stopped_by(removed);
			}
		}

		result.created_files.folders.emplace_back(destination);
	}

	return result;
}

platform::file_op_result platform::replacement_flush_result(const bool flushed, std::string error_message)
{
	return flushed ? file_op_result{file_op_result_code::ok}
	               : file_op_result{file_op_result_code::failed, std::move(error_message)};
}

core::folder_path platform::temp_folder()
{
	return known_path(known_folder::app_cache_data);
}

core::file_path platform::running_app_path()
{
	// The program running, as Windows answers: its file need not be named after the application.
	if (const auto exe = sys::executable_path(); !exe.empty()) return core::file_path(exe);
	return known_path(known_folder::running_app_folder).combine_file(core::app_file_stem());
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Shell metadata. There are no property handlers here, so the app's own pipeline covers these.
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::metadata_result platform::read_shell_metadata(core::file_path)
{
	return {};
}

platform::file_op_result platform::write_shell_tags(core::file_path, const std::vector<std::string>&)
{
	return {file_op_result_code::failed, "shell tags are not available in this build"};
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The text clipboard and drag. The event loop installs the text clipboard; the file and image clipboard, and the files
// dropped on a window, are SDL's (sdl/clipboard.cpp); the file pickers are in file_pickers.cpp, and a layer above
// supplies them. SDL cannot start a drag out of the application, so there is none.
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	struct text_clipboard
	{
		std::function<std::optional<std::string>()> read;
		std::function<bool(std::string_view)> write;
	};

	text_clipboard& installed_text_clipboard()
	{
		static text_clipboard clipboard;
		return clipboard;
	}
}

void platform::install_text_clipboard(std::function<std::optional<std::string>()> read,
                                      std::function<bool(std::string_view)> write)
{
	auto& clipboard = installed_text_clipboard();
	clipboard.read = std::move(read);
	clipboard.write = std::move(write);
}

std::optional<std::string> platform::clipboard_text()
{
	const auto& read = installed_text_clipboard().read;
	return read ? read() : std::nullopt;
}

bool platform::set_clipboard(const std::string_view text)
{
	const auto& write = installed_text_clipboard().write;
	return write && write(text);
}

platform::drop_effect platform::perform_drag(const std::any&, const std::vector<core::file_path>&,
                                             const std::vector<core::folder_path>&)
{
	return drop_effect::none;
}

void platform::show_startup_failure(const std::string_view message)
{
	// No message box: report on stderr so a headless run still says why it stopped.
	const auto stem = core::app_file_stem();
	std::fprintf(stderr, "%.*s: %.*s\n", static_cast<int>(stem.size()), stem.data(), static_cast<int>(message.size()),
	             message.data());
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Installers, mail and sharing. The web client is in web.cpp.
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::file_op_result platform::install(core::file_path, core::folder_path, bool, bool)
{
	return {file_op_result_code::failed, "install is not available in this build"};
}

platform::mail_result platform::send_mail(std::string_view, std::string_view, std::string_view, const attachments_t&)
{
	return mail_result::failed;
}

bool platform::can_send_mail()
{
	return false;
}

bool platform::can_share_files()
{
	return false;
}

bool platform::share_files(const std::vector<core::file_path>&, std::string_view)
{
	return false;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Process and thread services.
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::media_thread_priority::media_thread_priority() = default;
platform::media_thread_priority::~media_thread_priority() = default;

// The seam tests use to simulate a cloud placeholder. Empty means "ask the filesystem", which is
// all this build can do.
std::function<bool(const core::file_path&)> platform::test_offline_predicate;
// The seam tests use to give replace_file an unknown destination. Empty means asking the filesystem.
std::function<platform::file_presence(const core::file_path&)> platform::test_replace_destination_presence;

namespace
{
	std::mutex startup_scope_mutex;
	platform::instance_lock_ptr startup_scope;
}

// Held from a launch's start until it has reached the user, so that overlapping launches can be told from the repeat of
// one that failed. It is a lock named from the application as the Windows mutex is, which the kernel releases when the
// process ends, a crash included. False where another process holds it or the lock cannot be had, as on Windows.
bool platform::claim_startup_scope()
{
	std::lock_guard lock(startup_scope_mutex);
	if (startup_scope) return true;
	startup_scope = try_lock_named_instance(std::format("{}StartupScope", core::app_name())).lock;
	return startup_scope != nullptr;
}

void platform::release_startup_scope()
{
	std::lock_guard lock(startup_scope_mutex);
	startup_scope.reset();
}

std::string platform::utf16_to_utf8(const std::wstring_view text)
{
	return core::utf16_to_utf8(text);
}

std::wstring platform::utf8_to_utf16(const std::string_view text)
{
	return core::utf8_to_utf16(text);
}
