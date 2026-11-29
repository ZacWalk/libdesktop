// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The desktop shell: the tray, single-instance locks, signals and requests, the spell checker and file drags;
// opening and running programs and showing files in the file browser; shell metadata, properties and thumbnails; and
// printing, scanning, mail, sharing and installing.

#pragma once

#include "libdesktop/platform/file.h"

namespace platform
{
	class window;

	enum class tray_balloon_kind
	{
		info,
		warning,
		error
	};

	struct tray_icon_image
	{
		std::span<const uint32_t> bgra_pixels;
		core::sizei extent;
	};

	struct tray_callbacks
	{
		std::function<void()> on_activate;
		std::function<void(core::pointi screen_position, bool keyboard_anchor)> on_context_menu;
		std::function<void()> on_balloon_click;
		std::function<void(bool session_ending)> on_end_session;
	};

	class tray_service
	{
	public:
		virtual ~tray_service() = default;
		virtual bool available() const = 0;
		virtual std::string diagnostics() const = 0;
		virtual bool set_icon(tray_icon_image image) = 0;
		virtual bool set_tooltip(std::string_view text) = 0;
		virtual bool show() = 0;
		virtual bool hide() = 0;
		virtual bool show_balloon(std::string_view title, std::string_view text,
		                          tray_balloon_kind kind = tray_balloon_kind::info) = 0;
	};

	using tray_service_ptr = std::shared_ptr<tray_service>;

	// A tray service is optional; callbacks own the application's restore, menu, and exit policy.
	tray_service_ptr create_tray_service(tray_icon_image image, std::string_view tooltip,
	                                     tray_callbacks callbacks = {});
	// Test seam for the publication step. It does not make an otherwise unavailable service available.
	void test_set_tray_publication_failure(bool fail);

	class instance_lock
	{
	public:
		virtual ~instance_lock() = default;
	};

	using instance_lock_ptr = std::unique_ptr<instance_lock>;

	struct instance_lock_result
	{
		instance_lock_ptr lock;
		bool already_running = false;
		std::string error;
	};

	// The lock is held by object lifetime, not by the thread that acquired it.
	instance_lock_result try_lock_instance(std::string_view name);
	// Coordinates with a legacy/native mutex name without exposing a native handle.
	instance_lock_result try_lock_named_instance(std::string_view name);
	// The callback is queued through platform::run_ui before it is invoked.
	bool register_instance_signal(std::string_view name, std::function<void()> callback);
	// Broadcasts the named second-launch signal; true means the OS accepted the post.
	bool signal_existing_instance(std::string_view name);

	enum class instance_request_status
	{
		accepted,
		declined,
		not_running,
		timed_out,
		unavailable,
		failed
	};

	struct instance_request_result
	{
		instance_request_status status = instance_request_status::failed;
		std::string error;
	};

	class instance_receiver
	{
	public:
		virtual ~instance_receiver() = default;
	};

	using instance_receiver_ptr = std::unique_ptr<instance_receiver>;

	struct instance_receiver_result
	{
		instance_receiver_ptr receiver;
		bool already_running = false;
		std::string error;
	};

	bool can_receive_instance_requests();
	// Owns a per-user, per-session name until destruction, on the creating UI thread.
	// The handler must only accept and queue work: it may be called inside a modal loop.
	// Files are absolute paths; an empty list requests activation alone.
	instance_receiver_result receive_instance_requests(std::string_view name,
	                                                   std::function<bool(std::vector<core::file_path>)> handler);
	// Waits at most timeout for a starting receiver and its acknowledgement.
	instance_request_result send_instance_request(std::string_view name, std::span<const core::file_path> files,
	                                              std::chrono::milliseconds timeout = std::chrono::seconds{3});

	class spell_checker
	{
	public:
		virtual ~spell_checker() = default;
		virtual bool available() const = 0;
		virtual std::string diagnostics() const = 0;
		virtual bool check_word(std::string_view word) = 0;
		virtual std::vector<std::string> suggest(std::string_view word) = 0;
		virtual void add_word(std::string_view word) = 0;
	};

	// Returns null when the operating system has no usable dictionary or checker.
	std::shared_ptr<spell_checker> create_spell_checker(std::string_view language = {});

	// Starts the native file drag loop. It is synchronous, like the shell's DoDragDrop operation.
	bool begin_file_drag(window* owner, std::span<const core::file_path> files);
}

namespace platform
{
	// Whether setting the desktop background, showing the properties sheet and printing do anything here: the shell does
	// them on Windows; on Linux they are stand-ins, so an application keeps their commands out of its interface.
	bool can_set_desktop_wallpaper();
	void set_desktop_wallpaper(core::file_path path);
	bool can_show_file_properties();
	void show_file_properties(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders);

	bool has_burner();
	bool burn_to_cd(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders);
	bool can_print();
	void print(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders);

	bool open(core::file_path path);
	bool open(std::string_view path);
	bool run(std::string_view cmd);
	// Preferred over run(cmd): naming the image removes any ambiguity about which prefix of the
	// command line is the executable (CWE-428).
	bool run(core::file_path exe, std::string_view cmd);
	// Starts exe, detached, with these arguments after its own name, each given to it as it is: no shell reads them
	// and nothing needs quoting - Windows' command line is made for its parser, and Linux passes the words. False
	// where it could not be started.
	bool launch(core::file_path exe, std::span<const std::string> arguments);
	// The item's folder in the system's file browser: Explorer selects the item; on Linux the folder opens in the
	// desktop's handler for folders, its file manager, with nothing selected.
	void show_in_file_browser(core::file_path path);
	void show_in_file_browser(core::folder_path path);

	struct metadata_result
	{
		std::optional<std::string> title;
		std::vector<std::string> tags;
		std::optional<int> rating;
	};

	// Fails for containers Windows has no property handler for, and transiently on a UNC path
	// under load, so the result names the step that failed rather than collapsing to a bool.
	file_op_result write_shell_tags(core::file_path path, const std::vector<std::string>& tags);
	metadata_result read_shell_metadata(core::file_path path);

	struct scan_result
	{
		bool success = false;
		core::file_path saved_file_path;
		std::string error_message;
	};

	// Whether a scanner can be asked for a picture here: Windows Image Acquisition on Windows, nothing on Linux.
	bool can_scan();
	scan_result scan(core::folder_path save_path);

	enum class get_cached_file_properties_response
	{
		ok,
		fail,
		pending
	};

	// What the Windows Shell's property store says about a file without opening it: all a cloud
	// placeholder can offer before it is downloaded. A value is present only when the store holds its
	// key with a value of the expected type; a text key holding anything else reads as empty text.
	struct shell_properties
	{
		std::optional<std::string> album_artist;
		std::optional<std::string> artist;
		std::optional<std::string> title;
		std::optional<std::string> genre;
		std::optional<std::string> album;
		std::optional<std::string> comment;
		std::optional<uint32_t> year;
		std::optional<uint32_t> track;
		std::optional<uint32_t> width;
		std::optional<uint32_t> height;
		// EXIF numbering, 1 to 8.
		std::optional<uint16_t> orientation;
		// The shell's reading of DateTimeOriginal: a core::date_t timestamp, in UTC.
		std::optional<uint64_t> date_taken;
		std::vector<std::string> keywords;
		// Signed by the hemisphere references; present together or not at all.
		std::optional<double> latitude;
		std::optional<double> longitude;
		// The cached thumbnail's encoded bytes, read whole, or nothing.
		core::blob thumbnail;
	};

	get_cached_file_properties_response read_shell_properties(core::file_path path, shell_properties& properties_out);

	// 32-bit pixels - blue, green, red, alpha - with the top row first and rows packed.
	struct bgra_pixels
	{
		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<uint8_t> pixels;
	};

	// Fetch a thumbnail via the Windows Shell (IShellItemImageFactory) -- the same path Explorer
	// uses. For a cloud-only placeholder this returns the provider's thumbnail WITHOUT hydrating.
	// allow_network=false restricts to the local thumbnail cache; true permits a cloud fetch.
	get_cached_file_properties_response get_shell_thumbnail(core::file_path path, core::sizei requested_extent,
	                                                        bool allow_network, bgra_pixels& thumbnail_out);

	struct open_with_entry
	{
		std::string name;
		std::function<bool(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)>
			invoke;
		int weight = 0;
	};

	std::vector<open_with_entry> assoc_handlers(std::string_view ext);

	using attachments_t = std::vector<std::pair<std::string, core::file_path>>;

	enum class mail_result
	{
		sent,
		canceled,
		failed
	};

	// Hands a draft to the system's mail program, which the user sends or abandons there.
	mail_result send_mail(std::string_view to, std::string_view subject, std::string_view text,
	                      const attachments_t& attachments);

	// Whether send_mail can hand a draft to a mail program. Where it cannot, an application offers no command
	// that ends in a mail draft.
	bool can_send_mail();

	// Whether the system share sheet can offer files to other apps. Where it cannot, the command
	// falls back to an email draft rather than offering a sheet that will not open.
	bool can_share_files();

	// Opens the system share sheet for the files, anchored to the application window. UI thread
	// only. The receiving app reads the files after this returns, so they must stay where they are.
	bool share_files(const std::vector<core::file_path>& files, std::string_view title);

#ifndef WINSTORE
	file_op_result install(core::file_path installer_path, core::folder_path destination_folder, bool silent,
	                       bool run_app_after_install);
#endif
}
