// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Linux Trash: the .trashinfo it writes before an item moves, which items it can take by the mounts they
// are on, and what each delete mode does with one it cannot.

#include "trash.h"
#include <fstream>
#include "test.h"
#include <fstream>
#include "platform/test_support.h"
#include <fstream>

#include <sys/stat.h>
#include <unistd.h>

using namespace std::literals;
using namespace platform::linux_detail;

namespace
{
	namespace fs = std::filesystem;

	// A trash of the test's own: the home trash is in a folder of the test's, and what was set is put back at the end.
	class trash_fixture
	{
	public:
		trash_fixture() : _root(fs::canonical(std::string(temps.next_folder("trash").text())))
		{
			test_trash_environment = trash_environment{.xdg_data_home = (_root / "data").string(),
			                                           .home = _root.string()};
		}

		trash_fixture(const trash_fixture&) = delete;
		trash_fixture& operator=(const trash_fixture&) = delete;

		~trash_fixture()
		{
			test_trash_environment.reset();
			test_mountinfo.reset();
			test_trash_rename_error = 0;
		}

		const fs::path& root() const { return _root; }

		fs::path trash() const { return _root / "data" / "Trash"; }

		fs::path folder(const std::string_view name) const
		{
			auto result = _root / name;
			fs::create_directories(result);
			return result;
		}

	private:
		fs::path _root;
	};

	core::file_path file_at(const fs::path& path)
	{
		return core::file_path(path.string());
	}

	core::folder_path folder_at(const fs::path& path)
	{
		return core::folder_path(path.string());
	}

	std::string read_text(const fs::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return {std::istreambuf_iterator<char>(in), {}};
	}

	std::vector<std::string> split_lines(const std::string& text)
	{
		std::vector<std::string> lines;

		for (size_t start = 0;;)
		{
			const auto end = text.find('\n', start);
			lines.push_back(text.substr(start, end == std::string::npos ? end : end - start));
			if (end == std::string::npos) return lines;
			start = end + 1;
		}
	}

	// The names in a folder, in order and joined by "|".
	std::string names_in(const fs::path& directory)
	{
		std::vector<std::string> names;
		std::error_code error;
		for (const auto& entry : fs::directory_iterator(directory, error))
			names.push_back(entry.path().filename().string());
		std::ranges::sort(names);

		std::string result;
		for (const auto& name : names) result += (result.empty() ? "" : "|") + name;
		return result;
	}

	unsigned mode_of(const fs::path& path)
	{
		struct stat info = {};
		return ::stat(path.c_str(), &info) == 0 ? (info.st_mode & 07777) : 0;
	}

	// One line of mountinfo, its mount point escaped as the kernel does.
	std::string mount_line(const int id, const std::string_view mount_point, const std::string_view fs_type,
	                       const std::string_view source = "/dev/sda1", const std::string_view options = "rw")
	{
		std::string escaped;

		for (const auto c : mount_point)
		{
			if (c == ' ') escaped += "\\040";
			else if (c == '\\') escaped += "\\134";
			else escaped += c;
		}

		return std::format("{} 1 0:{} / {} rw,relatime - {} {} {}\n", id, id + 100, escaped, fs_type, source, options);
	}

	void should_percent_encode_the_path_a_trashinfo_records()
	{
		assert_equal_strict("/home/me/My%20Pictures/caf%C3%A9%20100%25.jpg",
		                    percent_encode_path("/home/me/My Pictures/caf\xC3\xA9 100%.jpg"),
		                    "a space, non-ASCII bytes and the percent sign are escaped");
		assert_equal_strict("/a-b_c.d~e!f*g'h(i)j", percent_encode_path("/a-b_c.d~e!f*g'h(i)j"),
		                    "the marks RFC 2396 leaves alone, and the separators, stay");
		assert_equal_strict("/a%0Ab%09c%5Cd", percent_encode_path("/a\nb\tc\\d"),
		                    "a line break cannot end the key early");
	}

	void should_find_the_home_trash()
	{
		assert_equal_strict("/data/xdg/Trash", home_trash_directory({.xdg_data_home = "/data/xdg", .home = "/home/me"}),
		                    "$XDG_DATA_HOME/Trash");
		assert_equal_strict("/home/me/.local/share/Trash", home_trash_directory({.home = "/home/me/"}),
		                    "$HOME/.local/share/Trash by default");
		assert_equal_strict("/home/me/.local/share/Trash",
		                    home_trash_directory({.xdg_data_home = "relative", .home = "/home/me"}),
		                    "a relative $XDG_DATA_HOME is ignored");
		assert_equal_strict("/home/me/.local/share/Trash",
		                    home_trash_directory({.xdg_data_home = "/home/me/.var/app/org.example.App/data",
		                                          .home = "/home/me",
		                                          .flatpak = true}),
		                    "a Flatpak sandbox uses the host's");
		assert_equal_strict("", home_trash_directory({}), "no home, no home trash");

		// The process's own environment, as the platform reads it.
		const auto* const saved = std::getenv("XDG_DATA_HOME");
		const std::optional<std::string> before = saved != nullptr ? std::optional<std::string>(saved) : std::nullopt;
		const core::scope_exit restore([&before]
		{
			if (before) ::setenv("XDG_DATA_HOME", before->c_str(), 1);
			else ::unsetenv("XDG_DATA_HOME");
		});

		::setenv("XDG_DATA_HOME", "/data/xdg", 1);
		const auto environment = current_trash_environment();
		assert_equal_strict("/data/xdg", environment.xdg_data_home, "$XDG_DATA_HOME is read");
		assert_equal(true, home_trash_directory(environment).ends_with("/Trash"), "and the home trash made from it");
	}

	void should_move_a_file_and_a_folder_to_the_trash()
	{
		const trash_fixture fixture;
		const auto source = fixture.folder("source");
		const auto file = source / "my pic \xC3\xA9.txt";
		const auto folder = source / "some folder";
		write_test_file(file_at(file), "picture");
		fs::create_directories(folder / "inner");
		write_test_file(file_at(folder / "inner" / "deep.txt"), "deep");

		const auto result = platform::delete_items({file_at(file)}, {folder_at(folder)},
		                                           platform::delete_mode::recycle);
		assert_equal(true, result.success(), "the delete succeeds", result.error_message);

		const auto files = fixture.trash() / "files";
		const auto info = fixture.trash() / "info";
		assert_equal(false, fs::exists(file), "the file left its folder");
		assert_equal(false, fs::exists(folder), "the folder left its folder");
		assert_equal_strict("picture", read_text(files / "my pic \xC3\xA9.txt"), "the file is in files/");
		assert_equal_strict("deep", read_text(files / "some folder" / "inner" / "deep.txt"), "the folder is whole");
		assert_equal_strict("my pic \xC3\xA9.txt|some folder", names_in(files), "and nothing else is");
		assert_equal_strict("my pic \xC3\xA9.txt.trashinfo|some folder.trashinfo", names_in(info),
		                    "each has an info file");
		assert_equal(0700, static_cast<int>(mode_of(files)), "files/ is private to the user");
		assert_equal(0700, static_cast<int>(mode_of(info)), "and so is info/");

		const auto lines = split_lines(read_text(info / "my pic \xC3\xA9.txt.trashinfo"));
		assert_equal(4, static_cast<int>(lines.size()), "a header, two keys and the end of the last line");
		assert_equal_strict("[Trash Info]", lines[0], "the header");
		assert_equal_strict("Path=" + percent_encode_path(source.string()) + "/my%20pic%20%C3%A9.txt", lines[1],
		                    "Path is absolute and escaped, for a space and a non-ASCII character");
		assert_equal_strict("Path=" + percent_encode_path(source.string()) + "/some%20folder",
		                    split_lines(read_text(info / "some folder.trashinfo"))[1], "and so for the folder");

		assert_equal(true, lines[2].starts_with("DeletionDate="), "the date follows");
		const auto date = lines[2].substr(13);
		int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
		assert_equal(19, static_cast<int>(date.size()), "the date is YYYY-MM-DDThh:mm:ss");
		assert_equal(6,
		             std::sscanf(date.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &day, &hour, &minute, &second),
		             "in its fields");
		std::tm local = {};
		local.tm_year = year - 1900;
		local.tm_mon = month - 1;
		local.tm_mday = day;
		local.tm_hour = hour;
		local.tm_min = minute;
		local.tm_sec = second;
		local.tm_isdst = -1;
		assert_equal(true, std::abs(std::difftime(std::time(nullptr), std::mktime(&local))) < 300.0,
		             "in local time, and now");
	}

	void should_give_a_second_item_of_one_name_its_own_name()
	{
		const trash_fixture fixture;
		const auto source = fixture.folder("source");
		const auto files = fixture.trash() / "files";
		const auto info = fixture.trash() / "info";

		// An entry in files/ that no info file names is not replaced either.
		fs::create_directories(files);
		write_test_file(file_at(files / "orphan.txt"), "not ours");

		const auto trash = [&](const std::string_view name, const std::string_view text)
		{
			write_test_file(file_at(source / name), text);
			const auto result = platform::delete_items({file_at(source / name)}, {}, platform::delete_mode::recycle);
			assert_equal(true, result.success(), "the delete succeeds", result.error_message);
		};
		trash("same.txt", "first");
		trash("same.txt", "second");
		trash("same.txt", "third");
		trash("orphan.txt", "mine");
		trash(".hidden", "one");
		trash(".hidden", "two");

		assert_equal_strict(".hidden|.hidden.2|orphan.2.txt|orphan.txt|same.2.txt|same.3.txt|same.txt", names_in(files),
		                    "a name that is taken gets a counter, before its extension");
		assert_equal_strict(".hidden.2.trashinfo|.hidden.trashinfo|orphan.2.txt.trashinfo|same.2.txt.trashinfo|"
		                    "same.3.txt.trashinfo|same.txt.trashinfo",
		                    names_in(info), "with an info file of its own");
		assert_equal_strict("first", read_text(files / "same.txt"), "the first is kept");
		assert_equal_strict("second", read_text(files / "same.2.txt"), "the second is its own");
		assert_equal_strict("third", read_text(files / "same.3.txt"), "and the third");
		assert_equal_strict("two", read_text(files / ".hidden.2"), "a leading dot is not an extension");
		assert_equal_strict("not ours", read_text(files / "orphan.txt"), "an orphan is not replaced");
		assert_equal_strict("mine", read_text(files / "orphan.2.txt"), "the item took the next name");
		assert_equal_strict("Path=" + percent_encode_path(source.string()) + "/same.txt",
		                    split_lines(read_text(info / "same.2.txt.trashinfo"))[1],
		                    "Path is where it was, not the name it has in files/");
	}

	void should_remove_the_trashinfo_when_the_move_fails()
	{
		const trash_fixture fixture;
		const auto file = fixture.folder("source") / "stays.txt";
		write_test_file(file_at(file), "kept");

		test_trash_rename_error = EACCES;
		const auto result = platform::delete_items({file_at(file)}, {}, platform::delete_mode::recycle);
		test_trash_rename_error = 0;

		assert_equal(true, result.failed(), "the move fails");
		assert_equal(EACCES, result.error.value(), "with the error of the rename");
		assert_equal(true, result.error_message.contains("stays.txt"), "naming the item");
		assert_equal_strict("kept", read_text(file), "the item is where it was");
		assert_equal_strict("", names_in(fixture.trash() / "info"), "the .trashinfo is removed");
		assert_equal_strict("", names_in(fixture.trash() / "files"), "and nothing is in files/");
	}

	void should_choose_the_trash_at_a_top_directory_by_the_specification()
	{
		const trash_fixture fixture;
		const auto uid = std::to_string(::getuid());

		const auto plain = fixture.folder("plain");
		const auto planned = top_directory_trash(plain.string(), false);
		assert_equal_strict((plain / (".Trash-" + uid)).string(), planned.path, "$topdir/.Trash-$uid without a .Trash");
		assert_equal(false, fs::exists(plain / (".Trash-" + uid)), "asking makes nothing");
		const auto made = top_directory_trash(plain.string(), true);
		assert_equal_strict(planned.path, made.path, "and what is made is what was asked about");
		assert_equal(0700, static_cast<int>(mode_of(made.path)), "private to the user");

		const auto shared = fixture.folder("shared");
		fs::create_directory(shared / ".Trash");
		fs::permissions(shared / ".Trash", fs::perms::all | fs::perms::sticky_bit);
		const auto sticky = top_directory_trash(shared.string(), true);
		assert_equal_strict((shared / ".Trash" / uid).string(), sticky.path,
		                    "$topdir/.Trash/$uid beneath a sticky .Trash");
		assert_equal(0700, static_cast<int>(mode_of(sticky.path)), "made private to the user");

		const auto loose = fixture.folder("loose");
		fs::create_directory(loose / ".Trash");
		assert_equal_strict((loose / (".Trash-" + uid)).string(), top_directory_trash(loose.string(), true).path,
		                    "a .Trash with no sticky bit is not used");

		const auto linked = fixture.folder("linked");
		fs::create_directory_symlink(shared / ".Trash", linked / ".Trash");
		assert_equal_strict((linked / (".Trash-" + uid)).string(), top_directory_trash(linked.string(), true).path,
		                    "nor is a symbolic link to one");

		const auto hijacked = fixture.folder("hijacked");
		fs::create_directory_symlink(plain, hijacked / (".Trash-" + uid));
		const auto refused = top_directory_trash(hijacked.string(), true);
		assert_equal(true, refused.error != 0 && refused.path.empty(), "a link in place of the trash is not used");
	}

	void should_trash_on_the_file_system_of_an_item_that_is_not_the_homes()
	{
		const trash_fixture fixture;
		const auto usb = fixture.folder("usb");
		test_mountinfo = mount_line(1, "/", "ext4") + mount_line(2, usb.string(), "vfat");
		const auto note = usb / "notes" / "my note \xC3\xA9.txt";
		fs::create_directories(note.parent_path());
		write_test_file(file_at(note), "note");

		assert_equal(true, platform::can_recycle({file_at(note)}, {}), "its top directory can hold a trash");
		const auto result = platform::delete_items({file_at(note)}, {}, platform::delete_mode::recycle);
		assert_equal(true, result.success(), "the delete succeeds", result.error_message);

		const auto trash = usb / (".Trash-" + std::to_string(::getuid()));
		assert_equal(false, fs::exists(note), "the note left its folder");
		assert_equal_strict("note", read_text(trash / "files" / "my note \xC3\xA9.txt"),
		                    "it is in that file system's trash");
		assert_equal_strict("Path=notes/my%20note%20%C3%A9.txt",
		                    split_lines(read_text(trash / "info" / "my note \xC3\xA9.txt.trashinfo"))[1],
		                    "Path is relative to the top directory");
		assert_equal_strict("", names_in(fixture.trash() / "files"), "and the home trash holds nothing of it");
	}

	void should_answer_can_recycle_and_network_location_from_the_mount_table()
	{
		const trash_fixture fixture;
		const auto source = fixture.folder("source");

		// Each is a folder a trash could be made in, so what refuses it is the kind of mount and not the folder.
		const auto nfs = fixture.folder("nfs");
		const auto drive = fixture.folder("drive");
		const auto ssh = fixture.folder("ssh");
		test_mountinfo = mount_line(1, "/", "ext4") + mount_line(2, nfs.string(), "nfs4", "server:/export") +
		                 mount_line(3, drive.string(), "9p", R"(C:\134)", R"(rw,aname=drvfs;path=C:\)") +
		                 mount_line(4, ssh.string(), "fuse.sshfs", "me@host:/");

		assert_equal(true, platform::can_recycle({file_at(source / "a.txt")}, {folder_at(source)}),
		             "items on the home trash's file system can");
		assert_equal(false, platform::can_recycle({file_at(nfs / "a.jpg")}, {}), "a network file system cannot");
		assert_equal(false, platform::can_recycle({}, {folder_at(ssh / "photos")}), "nor a network's folder");
		assert_equal(false, platform::can_recycle({}, {folder_at(drive / "Users")}), "nor a Windows drive");
		assert_equal(false, platform::can_recycle({file_at(source / "a.txt"), file_at(nfs / "a.jpg")}, {}),
		             "a set can only if every item can");

		assert_equal(true, platform::is_network_location(folder_at(nfs / "photos")), "nfs is a network");
		assert_equal(true, platform::is_network_location(folder_at(ssh)), "so is sshfs");
		assert_equal(false, platform::is_network_location(folder_at(drive / "Users")), "a Windows drive is local");
		assert_equal(false, platform::is_network_location(folder_at(source)), "as is the home file system");

		// A home on a network trashes within it, though it is still a network to wait on.
		test_mountinfo = mount_line(1, "/", "ext4") + mount_line(2, fixture.root().string(), "nfs4", "server:/home");
		assert_equal(true, platform::can_recycle({file_at(source / "a.txt")}, {}), "an item beside the home trash can");
		assert_equal(true, platform::is_network_location(folder_at(source)), "on a network home");

		// With no mount table nothing is known of where a path is, so a trash is not promised nor a network claimed;
		// a delete, which may touch the file system, still finds the boundary of its file system and trashes.
		test_mountinfo = ""s;
		assert_equal(false, platform::can_recycle({file_at(source / "a.txt")}, {}), "no trash is promised");
		assert_equal(false, platform::is_network_location(folder_at(source)), "and no network is claimed");
		write_test_file(file_at(source / "b.txt"), "b");
		assert_equal(true,
		             platform::delete_items({file_at(source / "b.txt")}, {}, platform::delete_mode::recycle).success(),
		             "a delete still trashes");
		assert_equal_strict("b.txt", names_in(fixture.trash() / "files"), "to the home trash");
	}

	void should_follow_the_delete_mode_for_an_item_with_no_trash()
	{
		const trash_fixture fixture;
		const auto drive = fixture.folder("drive");
		const auto source = fixture.folder("source");
		test_mountinfo = mount_line(1, "/", "ext4") +
		                 mount_line(2, drive.string(), "9p", R"(C:\134)", R"(rw,aname=drvfs;path=C:\)");
		write_test_file(file_at(source / "keep.txt"), "keep");
		write_test_file(file_at(drive / "photo.jpg"), "photo");
		write_test_file(file_at(drive / "other.jpg"), "other");

		// recycle destroys nothing: there is no one to ask, so what has no Trash is left.
		const auto refused = platform::delete_items({file_at(drive / "photo.jpg")}, {}, platform::delete_mode::recycle);
		assert_equal(true, refused.failed(), "recycle fails for an item on a Windows drive");
		assert_equal(true, refused.error_message.contains("Windows drive"), "and says why");
		assert_equal(true, fs::exists(drive / "photo.jpg"), "the item is left");
		const auto only = platform::delete_items({file_at(drive / "photo.jpg")}, {},
		                                         platform::delete_mode::recycle_only);
		assert_equal(true, only.failed() && fs::exists(drive / "photo.jpg"), "and recycle_only leaves it the same way");

		// recycle_where_possible destroys the rest, having been agreed to as permanent.
		const auto mixed = platform::delete_items({file_at(source / "keep.txt"), file_at(drive / "photo.jpg")}, {},
		                                          platform::delete_mode::recycle_where_possible);
		assert_equal(true, mixed.success(), "the delete succeeds", mixed.error_message);
		assert_equal(false, fs::exists(source / "keep.txt") || fs::exists(drive / "photo.jpg"), "both are gone");
		assert_equal_strict("keep.txt", names_in(fixture.trash() / "files"), "one is in the Trash and one is not");

		const auto permanent = platform::delete_items({file_at(drive / "other.jpg")}, {},
		                                              platform::delete_mode::permanent);
		assert_equal(true, permanent.success(), "a permanent delete succeeds", permanent.error_message);
		assert_equal(false, fs::exists(drive / "other.jpg"), "and destroys the item");
		assert_equal_strict("keep.txt", names_in(fixture.trash() / "files"), "without the Trash");
	}

	void should_not_trash_on_a_memory_file_system()
	{
		const trash_fixture fixture;
		const auto source = fixture.folder("source");
		const auto memory = fixture.folder("memory");
		const auto no_trash = memory / (".Trash-" + std::to_string(::getuid()));

		// A folder a trash could be made in, so what refuses it is the kind of file system and not the folder.
		test_mountinfo = mount_line(1, "/", "ext4") + mount_line(2, memory.string(), "tmpfs", "tmpfs");
		write_test_file(file_at(source / "keep.txt"), "keep");
		write_test_file(file_at(memory / "scratch.txt"), "scratch");

		assert_equal(false, platform::can_recycle({file_at(memory / "scratch.txt")}, {}),
		             "an item on tmpfs cannot be recycled");
		assert_equal(false, platform::can_recycle({file_at(source / "keep.txt"), file_at(memory / "scratch.txt")}, {}),
		             "nor a set that has one");
		assert_equal(false, platform::is_network_location(folder_at(memory)), "and it is no network");

		const auto refused = platform::delete_items({file_at(memory / "scratch.txt")}, {},
		                                            platform::delete_mode::recycle);
		assert_equal(true, refused.failed(), "recycle refuses it");
		assert_equal(true, refused.error_message.contains("tmpfs"), "and says why");
		assert_equal(true, fs::exists(memory / "scratch.txt"), "the item is left");
		assert_equal(false, fs::exists(no_trash), "and no trash is made there");

		const auto mixed = platform::delete_items({file_at(source / "keep.txt"), file_at(memory / "scratch.txt")}, {},
		                                          platform::delete_mode::recycle_where_possible);
		assert_equal(true, mixed.success(), "recycle_where_possible succeeds", mixed.error_message);
		assert_equal(false, fs::exists(memory / "scratch.txt"), "it destroys what is in memory");
		assert_equal_strict("keep.txt", names_in(fixture.trash() / "files"), "and trashes the rest");
		assert_equal(false, fs::exists(no_trash), "still with no trash there");

		// The home trash wins: a home on tmpfs trashes within itself, as a home on a network does.
		test_mountinfo = mount_line(1, "/", "ext4") + mount_line(2, fixture.root().string(), "tmpfs", "tmpfs");
		write_test_file(file_at(source / "home.txt"), "home");
		assert_equal(true, platform::can_recycle({file_at(source / "home.txt")}, {}), "an item beside it can");
		const auto home = platform::delete_items({file_at(source / "home.txt")}, {}, platform::delete_mode::recycle);
		assert_equal(true, home.success(), "and is trashed", home.error_message);
		assert_equal_strict("home.txt|keep.txt", names_in(fixture.trash() / "files"), "in the home trash");
	}

	void should_trash_a_folder_whose_name_leaves_no_room_for_its_info_file()
	{
		const trash_fixture fixture;
		const auto source = fixture.folder("source");

		// 238 bytes: the cut that leaves room for ".trashinfo" falls inside the last two characters, so it moves back.
		const auto name = std::string(234, 'a') + "\xC3\xA9\xC3\xA9";
		fs::create_directories(source / name);
		const auto result = platform::delete_items({}, {folder_at(source / name)}, platform::delete_mode::recycle);
		assert_equal(true, result.success(), "the delete succeeds", result.error_message);

		const auto stored = std::string(234, 'a');
		assert_equal_strict(stored, names_in(fixture.trash() / "files"), "the name is cut on a character boundary");
		assert_equal_strict(stored + ".trashinfo", names_in(fixture.trash() / "info"), "so its info file's name fits");
		assert_equal_strict("Path=" + percent_encode_path(source.string()) + "/" + stored + "%C3%A9%C3%A9",
		                    split_lines(read_text(fixture.trash() / "info" / (stored + ".trashinfo")))[1],
		                    "and Path has the whole name");
	}

	void should_trash_a_symbolic_link_and_not_what_it_points_to()
	{
		const trash_fixture fixture;
		const auto source = fixture.folder("source");
		const auto target = fixture.folder("target");
		write_test_file(file_at(target / "keep.txt"), "kept");
		fs::create_directory_symlink(target, source / "link");

		const auto result = platform::delete_items({}, {folder_at(source / "link")}, platform::delete_mode::recycle);
		assert_equal(true, result.success(), "the delete succeeds", result.error_message);
		assert_equal(false, fs::is_symlink(source / "link"), "the link left its folder");
		assert_equal(true, fs::is_symlink(fixture.trash() / "files" / "link"), "and is in the Trash as a link");
		assert_equal_strict("kept", read_text(target / "keep.txt"), "what it pointed to is untouched");
	}

	void should_not_trash_what_is_missing_or_already_trashed()
	{
		const trash_fixture fixture;
		const auto file = fixture.folder("source") / "once.txt";
		write_test_file(file_at(file), "once");
		assert_equal(true, platform::delete_items({file_at(file)}, {}, platform::delete_mode::recycle).success(),
		             "the first delete succeeds");

		const auto trashed = fixture.trash() / "files" / "once.txt";
		assert_equal(false, platform::can_recycle({file_at(trashed)}, {}), "an item in the Trash cannot be trashed");
		assert_equal(true, platform::delete_items({file_at(trashed)}, {}, platform::delete_mode::recycle).failed(),
		             "so recycle refuses it");
		assert_equal(true, fs::exists(trashed), "and leaves it");

		const auto missing = platform::delete_items({file_at(fixture.root() / "missing.txt")}, {},
		                                            platform::delete_mode::recycle);
		assert_equal(true, missing.failed(), "an item that is not there fails");

		assert_equal(true,
		             platform::delete_items({file_at(trashed)}, {}, platform::delete_mode::recycle_where_possible)
		                 .success(),
		             "a delete agreed to as permanent destroys it");
		assert_equal(false, fs::exists(trashed), "and it is gone");
	}
}

void register_trash_tests(test_registry& tests)
{
	tests.add("Should percent-encode the path a trashinfo records"s,
	          should_percent_encode_the_path_a_trashinfo_records);
	tests.add("Should find the home trash"s, should_find_the_home_trash);
	tests.add("Should move a file and a folder to the trash"s, should_move_a_file_and_a_folder_to_the_trash);
	tests.add("Should give a second item of one name its own name"s,
	          should_give_a_second_item_of_one_name_its_own_name);
	tests.add("Should remove the trashinfo when the move fails"s, should_remove_the_trashinfo_when_the_move_fails);
	tests.add("Should choose the trash at a top directory by the specification"s,
	          should_choose_the_trash_at_a_top_directory_by_the_specification);
	tests.add("Should trash on the file system of an item that is not the home's"s,
	          should_trash_on_the_file_system_of_an_item_that_is_not_the_homes);
	tests.add("Should answer can_recycle and is_network_location from the mount table"s,
	          should_answer_can_recycle_and_network_location_from_the_mount_table);
	tests.add("Should follow the delete mode for an item with no trash"s,
	          should_follow_the_delete_mode_for_an_item_with_no_trash);
	tests.add("Should not trash on a memory file system"s, should_not_trash_on_a_memory_file_system);
	tests.add("Should trash a folder whose name leaves no room for its info file"s,
	          should_trash_a_folder_whose_name_leaves_no_room_for_its_info_file);
	tests.add("Should trash a symbolic link and not what it points to"s,
	          should_trash_a_symbolic_link_and_not_what_it_points_to);
	tests.add("Should not trash what is missing or already trashed"s,
	          should_not_trash_what_is_missing_or_already_trashed);
}
