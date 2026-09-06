// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the SDL and POSIX backends ask of the system beneath them that each Unix answers its own way. Each seam
// is declared here and implemented once per system - in src/platform/linux on Linux and src/platform/macos on macOS.
// A seam does one small thing; the policy around it stays in the shared code that calls it.

#pragma once

#include "libdesktop/platform.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <ctime>

namespace platform::sys
{
	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Descriptors
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// What poll reports readable once raise has been called, and from then on until it is destroyed: how one thread
	// wakes another out of poll. Linux's is one eventfd, made close-on-exec and non-blocking in the call that makes it;
	// a macOS implementation would use a pipe, polling its read end and raising its write end.
	class wake_event
	{
	public:
		wake_event();
		~wake_event();
		wake_event(wake_event&& other) noexcept :
			_read(std::exchange(other._read, -1)), _write(std::exchange(other._write, -1))
		{
		}
		wake_event(const wake_event&) = delete;
		wake_event& operator=(const wake_event&) = delete;
		wake_event& operator=(wake_event&&) = delete;

		// Whether the system made it; one it could not make is never raised.
		bool valid() const { return _read >= 0; }
		int descriptor() const { return _read; }
		void raise() const;

	private:
		int _read = -1;
		// The same descriptor as _read where one does both.
		int _write = -1;
	};

	// A pipe whose ends a program this one starts does not inherit; false, with errno, where none can be made. Linux
	// marks both ends in the call that makes them (pipe2 with O_CLOEXEC), so no fork on another thread can take them;
	// a macOS implementation would call pipe and set FD_CLOEXEC on each end.
	bool make_pipe(int (&ends)[2]);

	// A Unix-domain socket of a type - SOCK_STREAM or SOCK_DGRAM - that a program this one starts does not inherit,
	// non-blocking where asked; -1, with errno, where none can be made. Linux sets both in the call that makes it
	// (SOCK_CLOEXEC, SOCK_NONBLOCK); a macOS implementation would set them with fcntl, and SO_NOSIGPIPE with them.
	int unix_socket(int type, bool non_blocking);

	// The next connection waiting on a listening socket, non-blocking and not inherited by a program this one starts;
	// -1, with errno, where there is none. Linux's accept4; a macOS implementation would accept, then set both, and
	// SO_NOSIGPIPE, as unix_socket does.
	int accept_connection(int listener);

	// The user at the other end of a connected Unix-domain socket, or none where the system will not say. Linux asks
	// SO_PEERCRED; a macOS implementation would use getpeereid.
	std::optional<uid_t> peer_user(int connection);

	// The flags each send and sendto adds, so that writing to a peer that has gone fails the call rather than ending
	// this process with SIGPIPE: Linux's MSG_NOSIGNAL. macOS has no such flag; a macOS implementation would answer 0,
	// its sockets having SO_NOSIGPIPE set where they are made.
	int send_flags();

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Files
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// What the system says of a file, from the call that also tells when it was made where its file system keeps that.
	struct file_status
	{
		uint64_t size = 0;
		timespec modified{};
		std::optional<timespec> created;
		// The device and the inode, which name the file wherever it is linked or renamed; none where the call said
		// nothing of them.
		std::optional<std::pair<uint64_t, uint64_t>> identity;
	};

	// The status of what a path names, a link followed; false, with errno, where it cannot be read. Linux asks statx,
	// for the birth time, and stat where the kernel or the file system has no statx; a macOS implementation would read
	// st_birthtimespec from stat.
	bool status_of(const std::string& path, file_status& status);
	// The same of the file a descriptor holds, whatever has become of its name: Linux's statx with AT_EMPTY_PATH, else
	// fstat; a macOS implementation would read st_birthtimespec from fstat.
	bool status_of(int fd, file_status& status);

	// When a file was last written, and last read, from what stat said of it. Linux's st_mtim and st_atim; a macOS
	// implementation would read st_mtimespec and st_atimespec.
	timespec modified_time(const struct stat& status);
	timespec accessed_time(const struct stat& status);

	// Renames an entry, each name within a folder held by a descriptor or AT_FDCWD, without replacing one that is
	// there: 0, or -1 with errno - EEXIST where the name is taken, EINVAL or ENOSYS where the file system cannot refuse
	// and the caller is to find another way. Linux's renameat2 with RENAME_NOREPLACE; a macOS implementation would use
	// renameatx_np with RENAME_EXCL.
	int rename_no_replace(int from_folder, const char* from, int to_folder, const char* to);

	// A descriptor that holds a folder for the *at calls to resolve names in, whatever becomes of its path, not
	// inherited by a program this one starts; -1, with errno. Linux opens it O_PATH, which asks for no permission to
	// read the folder; a macOS implementation would open it O_RDONLY | O_DIRECTORY.
	int open_folder(const char* path);

	// Tells the system a file is about to be read from start to end, so it reads ahead. Linux's posix_fadvise; a macOS
	// implementation would set F_RDAHEAD with fcntl.
	void advise_sequential(int fd);

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Places and programs
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// The path of the program running, empty where the system will not say. Linux reads the /proc/self/exe link; a
	// macOS implementation would use _NSGetExecutablePath.
	std::string executable_path();

	// Where one of the user's folders is, for a user whose home is `home`, before known_path adds the application's
	// name to app_data's and app_cache_data's; empty for a folder the system does not have. Linux follows the XDG base
	// directory and user directory variables, with the specification's defaults; a macOS implementation would answer
	// ~/Library/Application Support, ~/Library/Caches, ~/Library/Preferences, ~/Downloads, ~/Pictures, ~/Movies,
	// ~/Music, ~/Documents and ~/Desktop.
	std::string user_folder(known_folder folder, const std::string& home);

	// The folder this user's login session keeps its sockets and locks in, which only the user can use, or none where
	// the session has none and the caller makes a private folder in /tmp. Linux's is $XDG_RUNTIME_DIR, or under Flatpak
	// the $XDG_RUNTIME_DIR/app/$FLATPAK_ID every instance of the application shares; a macOS implementation would
	// query confstr(_CS_DARWIN_USER_TEMP_DIR, ...) for the per-user private temp directory.
	std::optional<std::string> session_folder();

	// The program, found in PATH, that hands a file's URL or an address to the desktop's handler for it. Linux's
	// xdg-open; a macOS implementation would answer open.
	std::string_view desktop_opener();

#if defined(LIBDESKTOP_STATIC_JPEG) || !defined(__APPLE__)
#ifndef LIBDESKTOP_STATIC_JPEG
	// The library the JPEG decoder is loaded from at run time, for the ABI jpeglib.h describes. Linux names the
	// libjpeg.so soname of that ABI.
	const char* libjpeg_library();
#endif
#else
	// Native JPEG header probe and decode when the system does not ship libjpeg (macOS ImageIO: CGImageSource).
	struct jpeg_header_info
	{
		uint32_t width = 0;
		uint32_t height = 0;
		uint16_t orientation = 1;
	};

	bool native_jpeg_available();
	std::optional<jpeg_header_info> probe_native_jpeg(std::span<const uint8_t> bytes);
	core::surface_ptr decode_native_jpeg(std::span<const uint8_t> bytes, core::sizei target, std::string& error);
#endif

	// Watches folders and reports which changed. Linux's inotify watches one directory at a time, so a tree is watched
	// folder by folder, to 4096 of them; a macOS implementation would use FSEvents, which watches a tree whole and
	// names the folder that changed.
	class folder_watcher
	{
	public:
		folder_watcher();
		~folder_watcher();
		folder_watcher(const folder_watcher&) = delete;
		folder_watcher& operator=(const folder_watcher&) = delete;

		// Starts the thread that watches; notify is called on it for the first change after each take.
		void start(std::function<void()> notify);
		void stop();
		// Watches these folders in place of those watched before.
		void watch(const std::vector<watched_folder>& folders);
		// The folders that changed since the last take, each once.
		std::vector<core::folder_path> take();

	private:
		struct state;
		std::unique_ptr<state> _state;
	};

	// The way to the wastebasket for one delete_items, in the mode it was asked in: given an item's path, how the item
	// was settled - moved there, or refused where the mode forbids destroying it - and nothing where the caller is to
	// destroy it. Linux's is the freedesktop.org Trash, the mounts read once for the whole delete (trash.cpp); a macOS
	// implementation would move an item with NSFileManager's trashItemAtURL.
	std::function<std::optional<file_op_result>(std::string_view path)> wastebasket(delete_mode mode);

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// The desktop beneath SDL
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// Keeps the display server's refusal of the event loop's wake-up message to a window that has closed from ending
	// the process, called once SDL's video has started: under X11 Xlib's default handler would end it (x11_guard.cpp).
	// A macOS implementation would do nothing, as Cocoa sends no such message.
	void guard_display_wakeups();

	// What a clipboard of files names: the files, and whether they were cut.
	struct copied_files
	{
		bool cut = false;
		std::vector<std::string> paths;
	};

	// High-level native file clipboard seams for OSes whose file managers do not exchange files as single-blob
	// MIME data (macOS Finder uses multi-item NSPasteboard NSURL objects). Returning nullopt falls through to SDL's
	// MIME-based file_formats() path below, which Linux uses.
	std::optional<bool> set_native_clipboard_files(bool cut, std::span<const std::string> paths);
	std::optional<copied_files> get_native_clipboard_files();

	// The formats the desktop's file managers put files on a clipboard in and read them from, before the text SDL
	// offers them as. Linux's are the freedesktop file managers' (clipboard_formats.cpp); macOS answers via
	// set_native_clipboard_files / get_native_clipboard_files instead.
	std::span<const std::string_view> file_formats();
	// The bytes of one of those formats for paths copied or cut.
	std::string file_format_data(std::string_view format, bool cut, std::span<const std::string> paths);
	// The files a clipboard names, and whether they were cut, from what it holds in each of file_formats(), in their
	// order, empty for a format it does not offer.
	copied_files files_named(std::span<const std::string> held);

	// Configures a top-level SDL window with native transparent full-size-content titlebar (e.g. macOS traffic lights)
	// and reports the physical pixel insets those buttons occupy. Returns false on platforms that use borderless
	// drawn captions instead.
	bool configure_native_drawn_caption(void* sdl_window, titlebar_insets& insets);
	// Refreshes the insets after a scale or fullscreen change.
	void refresh_native_titlebar_insets(void* sdl_window, titlebar_insets& insets);
	// Applies a dark or light native window appearance where the desktop supports it (macOS NSWindow.appearance).
	void set_native_dark_caption(void* sdl_window, bool dark);
	// Installs an OS dock/taskbar reopen callback (macOS applicationShouldHandleReopen:) that activates or restores
	// the main window when the user clicks the Dock icon while windows are hidden or minimized. Pass empty to remove.
	void install_dock_reopen_handler(core::move_only_function<void()> on_reopen);

	// Optional OS-native file and folder pickers (e.g. macOS NSOpenPanel / NSSavePanel or SDL_ShowOpenFileDialog).
	// Returning nullopt falls through to the pickers installed by the layer above via set_file_pickers().
	std::optional<bool> native_browse_for_folder(window* owner, core::folder_path& path, std::string_view title);
	std::optional<bool> native_open_paths(window* owner, std::vector<core::file_path>& paths,
	                                      std::span<const file_dialog_filter> filters, bool allow_multiple,
	                                      std::string_view title);
	std::optional<bool> native_save_path(window* owner, core::file_path& path,
	                                     std::span<const file_dialog_filter> filters, std::string_view title);

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Crash reports. A seam a signal handler calls makes no call a signal handler may not.
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// The calling thread's id, from a signal handler. Linux's gettid system call; a macOS implementation would use
	// pthread_mach_thread_np(pthread_self()).
	uint32_t crash_thread_id();

	// The calling thread's name, ended by a NUL and empty where it has none, from a signal handler. Linux's
	// prctl(PR_GET_NAME); a macOS implementation would read a thread_local buffer set by core::sys::name_thread,
	// since pthread_getname_np is not async-signal-safe on Darwin.
	void crash_thread_name(char (&name)[32]);

	// Sends a signal to the calling thread alone, from a signal handler. Linux's tgkill system call; a macOS
	// implementation would use pthread_kill(pthread_self(), sig).
	void raise_in_thread(int sig);

	// Raises SIGALRM once this many seconds have passed, armed from a signal handler. Linux's setitimer system call; a
	// macOS implementation would use alarm.
	void raise_alarm_after(unsigned seconds);

	// The program counter and stack pointer a fatal signal's context holds, false where this processor's are not known.
	// Linux reads ucontext_t's general registers; a macOS implementation would read uc_mcontext->__ss.
	bool fault_registers(const void* context, uint64_t& pc, uint64_t& sp);

	// The files a report copies its status and maps sections from, null where the system keeps none. Linux's
	// /proc/self/status and /proc/self/maps; macOS has neither, and a macOS implementation would answer null.
	const char* process_status_file();
	const char* memory_map_file();

	// The program's build id and the address it is loaded at, for a report to match symbols by.
	struct program_identity
	{
		std::string build_id;
		uintptr_t base = 0;
	};

	// Linux reads the GNU build-id note through dl_iterate_phdr; a macOS implementation would read the LC_UUID load
	// command and _dyld_get_image_vmaddr_slide.
	program_identity program_image();
}
