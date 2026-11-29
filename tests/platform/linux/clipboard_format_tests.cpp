// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The formats the freedesktop file managers exchange files in on a clipboard: the file: URIs, the lists of
// them and the text that says copy or cut, built and read; what Linux puts on SDL's clipboard in them; and the files
// read from what Nautilus, Nemo, Caja and Dolphin put there.

#include "clipboard_formats.h"
#include "platform/sdl/clipboard_support.h"
#include "platform/sdl/video_session.h"
#include "test.h"

using namespace std::literals;
using namespace platform::linux_detail;
using namespace clipboard_support;

namespace
{
	void should_write_file_uris_as_the_file_managers_do()
	{
		assert_equal_strict("file:///home/zac/a.txt", file_uri_from_path("/home/zac/a.txt"), "a plain path");
		assert_equal_strict("file:///", file_uri_from_path("/"), "the root");
		assert_equal_strict("file:///home/zac/My%20Files/a.txt", file_uri_from_path("/home/zac/My Files/a.txt"),
		                    "a space");
		assert_equal_strict("file:///tmp/100%25%20done%20%231%20%3F.txt", file_uri_from_path("/tmp/100% done #1 ?.txt"),
		                    "percent, hash and question mark");
		assert_equal_strict("file:///tmp/caf%C3%A9/%E6%97%A5%E6%9C%AC.png",
		                    file_uri_from_path("/tmp/caf\xC3\xA9/\xE6\x97\xA5\xE6\x9C\xAC.png"),
		                    "every byte of a name outside ASCII");
		assert_equal_strict("file:///tmp/a(b)&c=d,e;f+g'h!i$j@k:l~m-n_o.p",
		                    file_uri_from_path("/tmp/a(b)&c=d,e;f+g'h!i$j@k:l~m-n_o.p"),
		                    "the characters RFC 3986 allows in a path");
		assert_equal_strict("file:///tmp/a%5Cb%22c%3Cd%3Ee%7Cf%5Bg%5D", file_uri_from_path("/tmp/a\\b\"c<d>e|f[g]"),
		                    "and the ones it does not");
	}

	void should_read_file_uris_back_to_the_path()
	{
		for (const auto path : {"/home/zac/a.txt", "/", "/home/zac/My Files/a.txt", "/tmp/100% done #1 ?.txt",
		                        "/tmp/caf\xC3\xA9/\xE6\x97\xA5\xE6\x9C\xAC.png",
		                        "/tmp/a(b)&c=d,e;f+g'h!i$j@k:l~m-n_o.p", "/tmp/a\\b\"c<d>e|f[g]", "/tmp/with\nnewline"})
		{
			const auto uri = file_uri_from_path(path);
			assert_equal_strict(path, path_from_file_uri(uri).value_or("<none>"), "the path of its own URI", uri);
		}

		assert_equal_strict("/tmp/a b", path_from_file_uri("file://localhost/tmp/a%20b").value_or("<none>"),
		                    "localhost");
		assert_equal_strict("/tmp/a b", path_from_file_uri("FILE://LocalHost/tmp/a%20b").value_or("<none>"),
		                    "the scheme and the host in any case");
		assert_equal_strict("/tmp/a b", path_from_file_uri("file:/tmp/a%20b").value_or("<none>"), "no authority");
		assert_equal_strict("/tmp/a b", path_from_file_uri("file:///tmp/a%20b").value_or("<none>"), "an empty host");
		assert_equal_strict("/tmp/dir", path_from_file_uri("file:///tmp/dir/").value_or("<none>"),
		                    "a folder, without its trailing separator");
		assert_equal_strict("/", path_from_file_uri("file:///").value_or("<none>"), "the root");
		assert_equal_strict("/tmp/a%b", path_from_file_uri("file:///tmp/a%25b").value_or("<none>"),
		                    "an escaped percent");
		assert_equal_strict("/tmp/a#b?c", path_from_file_uri("file:///tmp/a#b?c").value_or("<none>"),
		                    "a hash and a question mark belong to the name");
		assert_equal_strict("/tmp/\xC3\xA9", path_from_file_uri("file:///tmp/%c3%a9").value_or("<none>"),
		                    "lower case hex digits");
	}

	void should_not_read_what_is_not_a_local_file()
	{
		for (const auto uri :
		     {"http://example.com/a.txt", "trash:///a.txt", "smb://server/share/a.txt", "file://server/share/a.txt",
		      "file://localhost", "file://", "file:", "file:relative.txt", "file:///tmp/a%zz", "file:///tmp/a%",
		      "file:///tmp/a%4", "file:///tmp/a%00b", "mailto:zac@example.com", "/tmp/a.txt", ""})
		{
			assert_equal(false, path_from_file_uri(uri).has_value(), "not a path", uri);
		}

		assert_equal(false, path_from_file_uri("file:///tmp/a\0b"sv).has_value(), "a NUL in the text");
	}

	void should_write_the_uri_list_ended_with_crlf()
	{
		assert_equal_strict("file:///a%20b\r\nfile:///c\r\n", build_uri_list(std::vector<std::string>{"/a b", "/c"}),
		                    "each URI ends its line");
		assert_equal_strict("", build_uri_list({}), "no paths");
	}

	void should_read_a_uri_list_as_the_file_managers_write_it()
	{
		const auto text = "# a comment\r\n"
						  "file:///tmp/a%20b\r\n"
						  "\r\n"
						  "http://example.com/x\n"
						  "  file:///tmp/c  \n"
						  "file://host/other\r"
						  "file:///tmp/d\r\n"
						  "#file:///tmp/commented\r\n"
						  "file:///tmp/e";
		assert_equal_strict("/tmp/a b|/tmp/c|/tmp/d|/tmp/e", joined(parse_uri_list(text)),
		                    "the local files, in order, whatever ends the lines");
		assert_equal_strict("", joined(parse_uri_list("")), "an empty list");
		assert_equal_strict("", joined(parse_uri_list("# nothing\r\nhttp://example.com\r\n")), "no local file");
	}

	void should_write_the_copied_files_text_that_says_copy_or_cut()
	{
		const std::vector<std::string> paths{"/a b", "/c"};
		assert_equal_strict("copy\nfile:///a%20b\nfile:///c", build_copied_files(false, paths), "copy");
		assert_equal_strict("cut\nfile:///a%20b\nfile:///c", build_copied_files(true, paths), "cut");
		assert_equal_strict("copy", build_copied_files(false, {}), "no paths");
	}

	void should_read_the_copied_files_text_for_cut_and_copy()
	{
		auto named = parse_copied_files("copy\nfile:///tmp/a%20b\nfile:///tmp/c");
		assert_equal(false, named.cut, "copy is not cut");
		assert_equal_strict("/tmp/a b|/tmp/c", joined(named.paths), "the files of a copy");

		named = parse_copied_files("cut\nfile:///tmp/a\nfile:///tmp/b\n");
		assert_equal(true, named.cut, "cut");
		assert_equal_strict("/tmp/a|/tmp/b", joined(named.paths), "the files of a cut, with the last line ended");

		named = parse_copied_files(
			"cut\r\nfile:///tmp/a\r\n\r\nhttp://example.com/x\r\nfile://server/y\r\nfile:///tmp/z\r\n");
		assert_equal(true, named.cut, "cut, with the lines ended CRLF");
		assert_equal_strict("/tmp/a|/tmp/z", joined(named.paths), "blank lines and what is not local passed over");

		named = parse_copied_files("file:///tmp/a\nfile:///tmp/b");
		assert_equal(false, named.cut, "without the word it is a copy");
		assert_equal_strict("/tmp/a|/tmp/b", joined(named.paths), "and the first line is a file");

		named = parse_copied_files("cut");
		assert_equal(true, named.cut, "a cut of nothing is still a cut");
		assert_equal_strict("", joined(named.paths), "with nothing in it");

		assert_equal_strict("", joined(parse_copied_files("").paths), "no text");
	}

	void should_choose_the_files_the_formats_of_a_clipboard_name()
	{
		file_formats formats;
		formats.gnome_copied = "cut\nfile:///tmp/g";
		formats.mate_copied = "copy\nfile:///tmp/m";
		formats.uri_list = "file:///tmp/u\r\n";
		formats.kde_cut = "1";
		auto named = files_in(formats);
		assert_equal_strict("/tmp/g", joined(named.paths), "GNOME's text first");
		assert_equal(true, named.cut, "and what it says of cut");

		formats.gnome_copied.clear();
		named = files_in(formats);
		assert_equal_strict("/tmp/m", joined(named.paths), "Caja's next");
		assert_equal(false, named.cut, "and what it says");

		formats.mate_copied = "copy\nhttp://example.com/x";
		named = files_in(formats);
		assert_equal_strict("/tmp/u", joined(named.paths), "the URI list where the text names no file");
		assert_equal(true, named.cut, "cut where Dolphin's marker says so");

		formats.kde_cut = "0";
		assert_equal(false, files_in(formats).cut, "copy where it says 0");

		formats.kde_cut.clear();
		assert_equal(false, files_in(formats).cut, "and where it says nothing");

		formats.uri_list.clear();
		formats.kde_cut = "1";
		named = files_in(formats);
		assert_equal_strict("", joined(named.paths), "no file named");
		assert_equal(false, named.cut, "and nothing to cut");
	}

	void should_offer_files_in_the_formats_the_file_managers_read()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto folder = temps.next_folder("copy");
		const auto first = folder.combine_file("a file.txt");
		const auto second = folder.combine_file("caf\xC3\xA9 #1 100%.txt");
		const auto sub = folder.combine("sub folder");
		write_test_file(first, "one");
		write_test_file(second, "two");
		platform::create_folder(sub);

		assert_equal(true, platform::set_clipboard({first, second}, {sub}, nullptr, false),
		             "files are put on the clipboard", video.describe());

		const std::vector<std::string> listed{std::string(sub.text()), first.str(), second.str()};

		assert_equal_strict("x-special/gnome-copied-files|x-special/mate-copied-files|text/uri-list|"
		                    "application/x-kde-cutselection|text/plain;charset=utf-8|text/plain|UTF8_STRING",
		                    joined(offered_types()), "what is offered", video.describe());
		assert_equal_strict(build_copied_files(false, listed), format_of("x-special/gnome-copied-files"),
		                    "the copied-files text GNOME's file managers, Thunar and PCManFM read");
		assert_equal_strict(build_copied_files(false, listed), format_of("x-special/mate-copied-files"),
		                    "Caja's twin of it");
		assert_equal_strict(build_uri_list(listed), format_of("text/uri-list"), "the URIs, for Dolphin and the rest");
		assert_equal_strict("0", format_of("application/x-kde-cutselection"), "Dolphin's marker for copy");
	}

	void should_mark_a_cut_as_every_file_manager_reads_it()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		const auto placed = make_file("cut-mark", "cut me.txt", "x");
		assert_equal(true, platform::set_clipboard({placed.file}, {}, nullptr, true), "a cut is put on the clipboard",
		             video.describe());

		const auto expected = build_copied_files(true, std::vector<std::string>{placed.file.str()});
		assert_equal_strict(expected, format_of("x-special/gnome-copied-files"), "GNOME's text says cut");
		assert_equal_strict(expected, format_of("x-special/mate-copied-files"), "and so does Caja's");
		assert_equal_strict("1", format_of("application/x-kde-cutselection"), "and Dolphin's marker");
	}

	void should_read_the_files_another_program_put_on_the_clipboard()
	{
		const video_session video;
		assert_equal(true, video.started(), "a video driver starts", video.describe());

		struct example
		{
			std::string what;
			std::map<std::string, std::string> formats;
			std::string paths;
			bool cut;
		};

		const std::vector<example> examples{
			{"Nautilus cut",
		     {{"x-special/gnome-copied-files", "cut\nfile:///tmp/a%20b\nfile:///tmp/c"},
		      {"text/plain", "/tmp/a b\n/tmp/c"}},
		     "/tmp/a b|/tmp/c",
		     true},
			{"Nemo copy",
		     {{"x-special/gnome-copied-files", "copy\nfile:///tmp/caf%C3%A9"},
		      {"text/uri-list", "file:///tmp/caf%C3%A9\r\n"}},
		     "/tmp/caf\xC3\xA9",
		     false},
			{"Caja cut",
		     {{"x-special/mate-copied-files", "cut\nfile:///tmp/a"}, {"text/uri-list", "file:///tmp/a\r\n"}},
		     "/tmp/a",
		     true},
			{"Dolphin cut",
		     {{"text/uri-list", "file:///tmp/a\r\nfile:///tmp/b\r\n"}, {"application/x-kde-cutselection", "1"}},
		     "/tmp/a|/tmp/b",
		     true},
			{"Dolphin copy",
		     {{"text/uri-list", "file:///tmp/a\r\n"}, {"application/x-kde-cutselection", "0"}},
		     "/tmp/a",
		     false},
			{"a list of URIs",
		     {{"text/uri-list", "# files\r\nfile:///tmp/a\r\nhttp://example.com/\r\n"}},
		     "/tmp/a",
		     false},
			{"links in a browser", {{"text/uri-list", "https://example.com/\r\n"}}, "", false},
			{"a remote folder", {{"x-special/gnome-copied-files", "copy\nsmb://server/share/a"}}, "", false},
			{"text", {{"text/plain;charset=utf-8", "/tmp/a"}}, "", false},
		};

		for (const auto& example : examples)
		{
			const foreign_owner owner(example.formats);
			assert_equal(true, owner.set(), "the formats are set", example.what);

			const auto data = platform::clipboard();
			assert_equal_strict(example.paths, paths_of(*data), "the files", example.what);
			assert_equal(!example.paths.empty(), data->has_drop_files(), "whether there are files", example.what);
			assert_equal(example.cut, is_cut(*data), "whether they are cut", example.what);
			assert_equal(false, data->has_bitmap(), "no picture", example.what);
		}

		assert_equal(false, platform::clipboard()->has_drop_files(), "an emptied clipboard has no files");
	}
}

void register_clipboard_format_tests(test_registry& tests)
{
	tests.add("Should write file URIs as the file managers do", should_write_file_uris_as_the_file_managers_do);
	tests.add("Should read file URIs back to the path", should_read_file_uris_back_to_the_path);
	tests.add("Should not read what is not a local file", should_not_read_what_is_not_a_local_file);
	tests.add("Should write the URI list ended with CRLF", should_write_the_uri_list_ended_with_crlf);
	tests.add("Should read a URI list as the file managers write it",
	          should_read_a_uri_list_as_the_file_managers_write_it);
	tests.add("Should write the copied files text that says copy or cut",
	          should_write_the_copied_files_text_that_says_copy_or_cut);
	tests.add("Should read the copied files text for cut and copy", should_read_the_copied_files_text_for_cut_and_copy);
	tests.add("Should choose the files the formats of a clipboard name",
	          should_choose_the_files_the_formats_of_a_clipboard_name);
	tests.add("Should offer files in the formats the file managers read",
	          should_offer_files_in_the_formats_the_file_managers_read);
	tests.add("Should mark a cut as every file manager reads it", should_mark_a_cut_as_every_file_manager_reads_it);
	tests.add("Should read the files another program put on the clipboard",
	          should_read_the_files_another_program_put_on_the_clipboard);
}
