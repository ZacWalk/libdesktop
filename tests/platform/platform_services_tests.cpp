// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Platform text, path, atomic-file, file-handle and portable-device service tests.

#include "libdesktop/platform.h"
#include "test.h"
#include "platform/test_support.h"

#include <array>
#include <filesystem>
#include <iterator>

#ifndef _WIN32
#include "posix/environment_override.h"

#include <unistd.h>
#endif

using namespace std::literals;

namespace
{
	void should_preserve_core_text_contract()
	{
		constexpr std::string_view mixed = "a\xC3\xA9\xE2\x82\xAC\xF0\x90\x8D\x88";
		std::vector<uint32_t> codepoints;
		for (auto it = mixed.begin(); it != mixed.end();) codepoints.push_back(core::pop_utf8_char(it, mixed.end()));
		assert_equal(4u, static_cast<uint32_t>(codepoints.size()), "UTF-8 code point count");
		assert_equal(static_cast<uint32_t>('a'), codepoints[0], "ASCII code point");
		assert_equal(0x10348u, codepoints[3], "astral code point");

		const auto wide = core::utf8_to_utf16(mixed);
		assert_equal(5u, static_cast<uint32_t>(wide.size()), "UTF-16 surrogate pair size");
		assert_equal(true, core::is_lead_surrogate(static_cast<uint32_t>(wide[3])), "lead surrogate");
		assert_equal(true, core::is_trail_surrogate(static_cast<uint32_t>(wide[4])), "trail surrogate");
		assert_equal_strict(mixed, core::utf16_to_utf8(wide), "UTF-16 round trip");
		assert_equal_strict("mixed case", core::to_lower("MiXeD Case"), "lower case");
		assert_equal_strict("MIXED CASE", core::to_upper("MiXeD Case"), "upper case");
		assert_equal(0, core::icmp("abc", "ABC"), "case-insensitive comparison");
		assert_equal(true, core::icmp("abc", "abd") < 0, "comparison order");

		const std::u16string lone_lead{static_cast<char16_t>(0xD800), u'x'};
		const std::u16string lone_trail{static_cast<char16_t>(0xDC00)};
		assert_equal_strict("\xEF\xBF\xBDx", core::utf16_to_utf8(lone_lead), "lone lead replacement");
		assert_equal_strict("\xEF\xBF\xBD", core::utf16_to_utf8(lone_trail), "lone trail replacement");
		const auto invalid = core::utf8_to_utf16("\xED\xA0\x80");
		assert_equal(1u, static_cast<uint32_t>(invalid.size()), "invalid UTF-8 scalar size");
		assert_equal(0xFFFDu, static_cast<uint32_t>(invalid[0]), "invalid UTF-8 scalar replacement");
		// U+1F600 written by a Java tool as two encoded surrogates (CESU-8) keeps its meaning.
		const auto cesu = core::utf8_to_utf16("\xED\xA0\xBD\xED\xB8\x80");
		assert_equal(2u, static_cast<uint32_t>(cesu.size()), "CESU-8 pair size");
		assert_equal(0xD83Du, static_cast<uint32_t>(cesu[0]), "CESU-8 lead surrogate");
		assert_equal(0xDE00u, static_cast<uint32_t>(cesu[1]), "CESU-8 trail surrogate");
	}

	void should_preserve_core_geometry_and_paths()
	{
		const core::recti r{10, 20, 110, 220};
		assert_equal(100, r.width(), "rectangle width");
		assert_equal(200, r.height(), "rectangle height");
		assert_equal(15, r.offset({5, -5}).left, "rectangle offset");
		assert_equal(110, r.inflate(5).width(), "rectangle inflation");
		assert_equal(true, r.contains({10, 20}), "rectangle contains edge");
		assert_equal(false, r.contains({9, 20}), "rectangle rejects outside point");
		assert_equal(true, r.intersects({100, 210, 200, 300}), "rectangle intersection");
		assert_equal(false, r.intersects({110, 220, 200, 300}), "rectangle touching edge");
		assert_equal(0x030201u, core::rgb(1, 2, 3), "RGB packing");
		assert_equal(core::rgba(255, 0, 128, 255), core::saturate_rgba(300, -1, 128, 255),
		             "saturating colour channels");

#ifdef _WIN32
		const core::file_path normalized("c:/dir/sub/");
		assert_equal_strict("c:\\dir\\sub", normalized.str(), "path separators");
		const core::file_path path("c:\\dir\\file.txt");
		assert_equal_strict("file.txt", path.name().sv(), "file name");
		assert_equal_strict(".txt", path.extension(), "file extension");
		assert_equal_strict("c:\\dir", path.folder().text().sv(), "file folder");
		assert_equal_strict("c:\\dir\\file", path.extension("").str(), "path without its extension");
		assert_equal_strict("", core::file_path("c:\\dir.v2\\file").extension(), "a folder's dot is no extension");
		assert_equal_strict("c:\\dir\\app.ini", path.folder().combine_file_ext("app", "ini").str(),
		                    "file extension combination");
		assert_equal(true, core::file_path("c:\\A\\B.TXT") == core::file_path("c:\\a\\b.txt"),
		             "case-insensitive path comparison");
#endif
		assert_equal(true, core::file_path{}.is_empty(), "empty file path");
	}

	void should_encode_platform_text()
	{
		assert_equal_strict("a%20b%26c%3Dd", platform::url_encode("a b&c=d"), "URL encoding");
		assert_equal_strict("https://example.com/a/c.css",
		                    platform::resolve_url("https://example.com/a/b.html", "c.css"), "relative URL");
		assert_equal_strict("https://example.com/root.css",
		                    platform::resolve_url("https://example.com/a/b.html", "/root.css"), "root URL");
		assert_equal_strict("https://other.com/x.css",
		                    platform::resolve_url("https://example.com/a/b.html", "https://other.com/x.css"),
		                    "absolute URL");

		assert_equal(65001u, platform::charset_to_codepage("UTF-8"), "UTF-8 charset");
		const std::string latin1{"caf\xE9", 4};
		assert_equal_strict("caf\xC3\xA9", platform::transcode_to_utf8(latin1, 28591), "Latin-1 conversion");

		// UTF-16 in either byte order: a surrogate pair joined, a lone lead replaced and an odd last byte left out.
		assert_equal(1201u, platform::charset_to_codepage("UTF-16BE"), "UTF-16 big-endian charset");
		const std::string little{"h\0\x3D\xD8\x00\xDE\x00\xD8!\0x", 11};
		const std::string big{"\0h\xD8\x3D\xDE\x00\xD8\x00\0!x", 11};
		constexpr std::string_view decoded = "h\xF0\x9F\x98\x80\xEF\xBF\xBD!";
		assert_equal_strict(decoded, platform::transcode_to_utf8(little, 1200), "UTF-16 little-endian conversion");
		assert_equal_strict(decoded, platform::transcode_to_utf8(big, 1201), "UTF-16 big-endian conversion");
	}

	void should_canonicalize_and_contain_paths()
	{
		const auto root = platform::current_directory().combine("libdesktop-c3a-path-test");
		const auto child = root.combine("one").combine("two");
		const auto escaped = root.combine("..").combine("outside");
		const auto differently_cased = core::folder_path(root.text().sv());

		assert_equal(true, !platform::current_directory().is_empty(), "current directory");
		assert_equal(true, platform::is_directory(platform::current_directory()), "current directory is a directory");
		assert_equal(true, platform::is_path_within(root, root), "root contains itself");
		assert_equal(true, platform::is_path_within(root, child), "root contains a child");
		assert_equal(true, platform::is_path_within(root, root.combine("one").combine("..").combine("two")),
		             "canonical child stays contained");
		assert_equal(true, platform::is_path_within(root, differently_cased), "same root spelling is contained");
		assert_equal(false, platform::is_path_within(root, escaped), "parent traversal escapes root");
		assert_equal(false, platform::is_path_within(root, root.parent()), "parent root is not contained");
		assert_equal(false, platform::is_path_within(root, core::folder_path{}), "empty path is not contained");
		assert_equal(true, platform::canonical_path(root) == platform::canonical_path(root),
		             "canonical path is stable");
	}

	void should_expose_app_data_paths()
	{
		const auto app_data = platform::known_path(platform::known_folder::app_data);
		const auto roaming_app_data = platform::known_path(platform::known_folder::roaming_app_data);
		assert_equal(true, !app_data.is_empty(), "app-data path");
		assert_equal(true, !roaming_app_data.is_empty(), "roaming app-data path");
		assert_equal(true, platform::is_directory(app_data), "the app-data folder exists once asked for");
		assert_equal(true, platform::is_directory(platform::known_path(platform::known_folder::app_cache_data)),
		             "and the cache folder");

#ifdef __linux__
		// A first run, where neither XDG folder has been made: the log opens in app data before anything writes there.
		const auto fresh = temps.next_folder("first-run");
		core::folder_path made_data;
		core::folder_path made_cache;
		{
			const environment_override data("XDG_DATA_HOME", std::string(fresh.combine("data").text()).c_str());
			const environment_override cache("XDG_CACHE_HOME", std::string(fresh.combine("cache").text()).c_str());
			made_data = platform::known_path(platform::known_folder::app_data);
			made_cache = platform::known_path(platform::known_folder::app_cache_data);
		}

		assert_equal_strict(std::string(fresh.combine("data").combine(core::app_file_stem()).text()),
		                    std::string(made_data.text()), "app data is the application's folder in $XDG_DATA_HOME");
		assert_equal(true, platform::is_directory(made_data), "made, with its parents, on a first run");
		assert_equal(true, platform::is_directory(made_cache), "as is the cache folder");
#endif
	}

	// The interfaces a library reads and writes a file through, of libfiles' shape, which platform names not.
	struct byte_source
	{
		virtual ~byte_source() = default;
		virtual std::uint64_t size() = 0;
		virtual std::size_t read(std::uint64_t offset, void* data, std::size_t size) = 0;
	};

	struct byte_store : byte_source
	{
		virtual bool write(std::uint64_t offset, const void* data, std::size_t size) = 0;
		virtual bool resize(std::uint64_t size) = 0;
		virtual bool flush() = 0;
	};

	// A platform file serves as such a library's stream: read and written at offsets, grown by a write past its end,
	// cut short by a resize; and with no file, it is an empty one.
	void should_serve_a_file_as_a_library_s_stream()
	{
		const auto path = temps.next_path(".stream");
		const auto file = platform::open_file(path, platform::file_open_mode::create);
		assert_equal(true, file != nullptr, "a file is made");
		if (!file) return;

		platform::writable_file_stream<byte_store> store(file);
		assert_equal(true, store.write(0, "hello", 5), "written at the start");
		assert_equal(true, store.write(8, "!", 1), "and past its end");
		assert_equal(uint64_t{9}, store.size(), "which grows it");
		assert_equal(true, store.flush(), "made durable");

		platform::file_stream<byte_source> source(file);
		std::array<char, 4> read{};
		assert_equal(size_t{3}, source.read(1, read.data(), 3), "read at an offset");
		assert_equal_strict("ell", std::string(read.data(), 3), "the bytes there");
		assert_equal(size_t{1}, source.read(8, read.data(), 4), "fewer than asked at its end");

		assert_equal(true, store.resize(5), "cut short");
		assert_equal(uint64_t{5}, source.size(), "to the size asked");

		platform::file_stream<byte_source> none(nullptr);
		assert_equal(true, none.size() == 0 && none.read(0, read.data(), 4) == 0, "no file is an empty stream");
	}

	void should_write_and_read_atomically()
	{
		const auto destination = temps.next_path(".atomic");

		auto opened = platform::create_atomic_file_writer_result(destination);
		assert_equal(true, opened.success(), "atomic writer opens");
		if (opened.writer)
		{
			const std::array<uint8_t, 5> bytes = {'h', 'e', 'l', 'l', 'o'};
			assert_equal(true, opened.writer->write(bytes).success(), "atomic writer writes");
			assert_equal(true, opened.writer->flush().success(), "atomic writer flushes");
			assert_equal(true, opened.writer->commit().success(), "atomic writer commits");
		}

		const auto read = platform::open_file(destination, platform::file_open_mode::read);
		assert_equal(true, read != nullptr, "atomic file reopens");
		if (read)
		{
			std::array<uint8_t, 5> bytes = {};
			const auto count = read->read(bytes.data(), bytes.size());
			assert_equal(uint64_t{5}, count, "file byte count");
			assert_equal_strict("hello", std::string(bytes.begin(), bytes.end()), "file contents");
		}

		platform::test_set_atomic_file_failure(platform::atomic_file_test_failure::flush);
		auto failed = platform::create_atomic_file_writer_result(destination);
		assert_equal(true, failed.success(), "flush failure is deferred to flush");
		if (failed.writer) assert_equal(false, failed.writer->flush().success(), "forced flush failure");
		platform::test_set_atomic_file_failure(platform::atomic_file_test_failure::none);

		const auto missing = platform::file_attributes(core::file_path(destination.str() + ".missing"));
		assert_equal(true, missing.confirmed_missing(), "missing file query");
		assert_equal(true, platform::file_attributes(destination).modified != 0, "modified timestamp");
	}

	std::span<const uint8_t> bytes_of(const std::string_view text)
	{
		return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
	}

	// What a folder holds, hidden files included: a commit leaves its stage behind nowhere.
	std::vector<std::string> names_in(const core::folder_path folder)
	{
		std::vector<std::string> result;
		for (const auto& file : platform::iterate_file_items(folder, true).files) result.emplace_back(file.name.sv());
		std::ranges::sort(result);
		return result;
	}

	platform::atomic_file_writer_ptr stage(const core::file_path& destination, const std::string_view text,
	                                       const platform::atomic_file_writer_options& options = {})
	{
		const auto opened = platform::create_atomic_file_writer_result(destination, options);
		assert_equal(true, opened.success(), "a writer opens", opened.result.error_message);
		if (opened.writer) assert_equal(true, opened.writer->write(bytes_of(text)).success(), "and writes");
		return opened.writer;
	}

	bool refused_as(const platform::file_op_result& result, const platform::file_op_result_code code)
	{
		return result.code == code && result.original_path.is_empty();
	}

	// A bare name is the working folder's, as the system reads it: published there, its stage beside it, none left.
	void should_publish_a_bare_name_in_the_working_folder()
	{
		const auto root = temps.next_folder("atomic-bare");
		std::error_code error;
		const auto previous = std::filesystem::current_path(error);
		std::filesystem::current_path(platform::to_stream_path(root), error);
		assert_equal(false, static_cast<bool>(error), "the working folder is set", error.message());
		const auto written = platform::write_file_atomically(core::file_path("bare.dat"), bytes_of("bare"));
		std::filesystem::current_path(previous, error);
		assert_equal(true, written.success(), "a bare name, which a path read from text holds as a folder, is written",
		             written.error_message);
		assert_equal(true, names_in(root) == std::vector<std::string>{"bare.dat"}, "in the working folder, alone");
	}

	void should_publish_a_complete_buffer_atomically()
	{
		const auto root = temps.next_folder("atomic-buffer");
		const auto destination = root.combine_file("output.dat");
		using platform::atomic_commit;
		assert_equal(true,
		             platform::write_file_atomically(destination, bytes_of("first"), atomic_commit::no_replace)
		                 .success(),
		             "publishes the whole buffer");
		const auto collision = platform::write_file_atomically(destination, bytes_of("second"),
		                                                       atomic_commit::no_replace);
		assert_equal(true, refused_as(collision, platform::file_op_result_code::already_exists),
		             "no-replace returns the real collision");
		assert_equal_strict("first", read_test_file(destination), "collision leaves the destination alone");

		platform::test_set_atomic_file_failure(platform::atomic_file_test_failure::flush);
		const auto failed = platform::write_file_atomically(destination, bytes_of("second"));
		platform::test_set_atomic_file_failure(platform::atomic_file_test_failure::none);
		assert_equal(true, !failed && failed.error_message.contains("flush"), "commit reports its failure");
		assert_equal_strict("first", read_test_file(destination), "a failed flush publishes nothing");
		assert_equal(true, names_in(root) == std::vector<std::string>{"output.dat"}, "no stage survives");
		assert_equal(true, platform::write_file_atomically(destination, bytes_of("second")).success(),
		             "replace commits");
		assert_equal_strict("second", read_test_file(destination), "all replacement bytes are present");
	}

	void should_commit_without_replacing_a_file()
	{
		const auto root = temps.next_folder("no-replace");
		const auto destination = root.combine_file("photo.jpg");
		platform::atomic_file_writer_options options;
		options.commit = platform::atomic_commit::no_replace;

		auto writer = stage(destination, "first", options);
		if (!writer) return;
		assert_equal(true, writer->commit().success(), "a free name is published");
		assert_equal_strict("first", read_test_file(destination), "whole");

		writer = stage(destination, "second", options);
		if (!writer) return;
		const auto refused = writer->commit();
		assert_equal(true, refused_as(refused, platform::file_op_result_code::already_exists),
		             "a file there is refused", refused.error_message);
		assert_equal_strict("first", read_test_file(destination), "and left as it was");

		const auto arriving = root.combine_file("arriving.jpg");
		options.validate = [arriving]
		{
			write_test_file(arriving, "arrived");
			return true;
		};
		writer = stage(arriving, "staged", options);
		if (!writer) return;
		assert_equal(true, refused_as(writer->commit(), platform::file_op_result_code::already_exists),
		             "as is one that arrives as the commit publishes");
		writer.reset();
		assert_equal_strict("arrived", read_test_file(arriving), "which is not replaced");
		assert_equal(true, names_in(root) == std::vector<std::string>{"arriving.jpg", "photo.jpg"},
		             "and no stage is left behind");
	}

	void should_commit_over_only_the_file_expected()
	{
		const auto root = temps.next_folder("expected");
		const auto destination = root.combine_file("photo.jpg");
		write_test_file(destination, "reviewed");
		const auto reviewed = platform::file_attributes(destination);
		platform::atomic_file_writer_options options;
		options.expected_destination = reviewed;

		// What tells the file from another with its size and times is its identity.
		const auto other = root.combine_file("other.jpg");
		write_test_file(other, "reviewed");
		auto mistaken = options;
		mistaken.expected_destination->identity = platform::file_attributes(other).identity;
		auto writer = stage(destination, "edited", mistaken);
		if (!writer) return;
		auto refused = writer->commit();
		assert_equal(true, refused_as(refused, platform::file_op_result_code::already_exists),
		             "another file's identity is refused", refused.error_message);
		assert_equal_strict("reviewed", read_test_file(destination), "and the file is left as it was");

		// Another file with the same bytes and modified time takes the name.
		platform::set_file_attributes(other, reviewed.modified);
		platform::delete_file(destination);
		assert_equal(true, platform::move_file(other, destination, true).success(), "the name is taken");
		writer = stage(destination, "edited", options);
		if (!writer) return;
		assert_equal(true, refused_as(writer->commit(), platform::file_op_result_code::already_exists),
		             "a file put in the expected one's place is refused");
		assert_equal_strict("reviewed", read_test_file(destination), "and kept");

		// Expected missing, a file that has arrived is refused.
		const auto absent = root.combine_file("absent.jpg");
		auto missing = options;
		missing.expected_destination = platform::file_attributes(absent);
		write_test_file(absent, "arrived");
		writer = stage(absent, "staged", missing);
		if (!writer) return;
		assert_equal(true, refused_as(writer->commit(), platform::file_op_result_code::already_exists),
		             "an expected absence is held to");

		// The file expected is replaced, and kept nowhere.
		options.expected_destination = platform::file_attributes(destination);
		writer = stage(destination, "replaced", options);
		if (!writer) return;
		const auto replaced = writer->commit();
		assert_equal(true, replaced.success() && replaced.original_path.is_empty(), "the file expected is replaced",
		             replaced.error_message);
		assert_equal_strict("replaced", read_test_file(destination), "by the stage");
		assert_equal(true, names_in(root) == std::vector<std::string>{"absent.jpg", "photo.jpg"},
		             "with nothing of it left beside it");

		auto unread = options;
		unread.expected_destination = platform::file_attributes_t{};
		assert_equal(false, platform::create_atomic_file_writer_result(destination, unread).success(),
		             "a destination never read is not expected");
	}

	void should_refuse_a_commit_its_validation_refuses()
	{
		const auto root = temps.next_folder("validation");
		const auto destination = root.combine_file("photo.jpg");
		write_test_file(destination, "original");
		platform::atomic_file_writer_options options;
		options.commit = platform::atomic_commit::keep_original;
		options.expected_destination = platform::file_attributes(destination);
		auto asked = 0;
		options.validate = [&asked]
		{
			++asked;
			return false;
		};

		auto writer = stage(destination, "edited", options);
		if (!writer) return;
		const auto refused = writer->commit();
		assert_equal(true, refused_as(refused, platform::file_op_result_code::cancelled), "the commit is refused",
		             refused.error_message);
		assert_equal(1, asked, "having asked once");
		assert_equal_strict("original", read_test_file(destination), "and nothing is published");
		assert_equal(true, names_in(root) == std::vector<std::string>{"photo.jpg"}, "or kept, or left behind");

		// Nor is it asked about a file that is not the one expected.
		write_test_file(destination, "changed since");
		asked = 0;
		writer = stage(destination, "edited", options);
		if (!writer) return;
		assert_equal(true, refused_as(writer->commit(), platform::file_op_result_code::already_exists),
		             "a changed file is refused");
		assert_equal(0, asked, "before validation is asked");
	}

	void should_keep_the_original_under_a_free_name()
	{
		const auto root = temps.next_folder("keep-original");
		const auto destination = root.combine_file("photo.jpg");
		write_test_file(destination, "one");
		platform::atomic_file_writer_options options;
		options.commit = platform::atomic_commit::keep_original;

		const auto keep = [&](const std::string_view text, const std::string_view kept_as)
		{
			const auto writer = stage(destination, text, options);
			if (!writer) return;
			const auto kept = writer->commit();
			assert_equal(true, kept.success(), "the commit publishes", kept.error_message);
			assert_equal_strict(kept_as, kept.original_path.name().sv(), "and names where the original is kept");
		};
		keep("two", "photo-original.jpg");
		assert_equal_strict("two", read_test_file(destination), "the stage is published");
		assert_equal_strict("one", read_test_file(root.combine_file("photo-original.jpg")), "the original kept");
		keep("three", "photo-original (2).jpg");
		write_test_file(root.combine_file("photo-original (3).jpg"), "taken");
		keep("four", "photo-original (4).jpg");
		assert_equal_strict("two", read_test_file(root.combine_file("photo-original (2).jpg")), "each in turn");
		assert_equal_strict("taken", read_test_file(root.combine_file("photo-original (3).jpg")),
		                    "never over one there");
		assert_equal_strict("three", read_test_file(root.combine_file("photo-original (4).jpg")), "but the next free");

		// A hidden file's copy is hidden too: a name that starts with its only dot is all stem.
		const auto hidden = root.combine_file(".bashrc");
		write_test_file(hidden, "first");
		const auto keep_hidden = [&](const std::string_view text, const std::string_view kept_as)
		{
			const auto writer = stage(hidden, text, options);
			if (!writer) return;
			const auto kept = writer->commit();
			assert_equal(true, kept.success(), "a hidden file's commit publishes", kept.error_message);
			assert_equal_strict(kept_as, kept.original_path.name().sv(), "keeping it under a hidden name");
		};
		keep_hidden("second", ".bashrc-original");
		keep_hidden("third", ".bashrc-original (2)");
		assert_equal_strict("first", read_test_file(root.combine_file(".bashrc-original")), "the first kept");
		assert_equal_strict("third", read_test_file(hidden), "and the last published");

		const auto fresh = root.combine_file("fresh.jpg");
		auto writer = stage(fresh, "new", options);
		if (!writer) return;
		const auto published = writer->commit();
		assert_equal(true, published.success() && published.original_path.is_empty(),
		             "with nothing to keep, it publishes");

		const auto folder = root.combine("folder.jpg");
		platform::create_folder(folder);
		writer = stage(root.combine_file("folder.jpg"), "file", options);
		if (!writer) return;
		assert_equal(true, refused_as(writer->commit(), platform::file_op_result_code::failed), "a folder is not kept");
		assert_equal(true, platform::is_directory(folder), "and stays");
	}

	void should_put_the_original_back_where_publishing_fails()
	{
		const auto root = temps.next_folder("rollback");
		const auto destination = root.combine_file("photo.jpg");
		write_test_file(destination, "original");
		const auto expected = platform::file_attributes(destination);
		platform::atomic_file_writer_options options;
		options.commit = platform::atomic_commit::keep_original;
		options.expected_destination = expected;
		const core::scope_exit restore([]
		{ platform::test_set_atomic_file_failure(platform::atomic_file_test_failure::none); });

		platform::test_set_atomic_file_failure(platform::atomic_file_test_failure::publish);
		auto writer = stage(destination, "edited", options);
		if (!writer) return;
		const auto restored = writer->commit();
		assert_equal(true, refused_as(restored, platform::file_op_result_code::failed), "a failed publication fails",
		             restored.error_message);
		assert_equal(true,
		             platform::file_attributes(destination).identity == expected.identity &&
		                 read_test_file(destination) == "original",
		             "and the original is put back");
		assert_equal(true, names_in(root) == std::vector<std::string>{"photo.jpg"}, "with nothing left beside it");

		platform::test_set_atomic_file_failure(platform::atomic_file_test_failure::publish_and_restore);
		writer = stage(destination, "edited", options);
		if (!writer) return;
		const auto stranded = writer->commit();
		assert_equal(true, stranded.failed(), "where it cannot be put back the commit fails");
		assert_equal_strict("photo-original.jpg", stranded.original_path.name().sv(), "naming where the original is");
		assert_equal_strict("original", read_test_file(stranded.original_path), "whole");
		assert_equal(false, platform::exists(destination), "with nothing published in its place");
	}

	void should_stage_a_copy_of_a_file()
	{
		const auto root = temps.next_folder("copy");
		const auto source = root.combine_file("source.raw");
		write_test_file(source, "camera bytes");
		const auto modified = platform::file_attributes(source).modified - 36'000'000'000ull;
		assert_equal(true, platform::set_file_attributes(source, modified, true).success(), "the source is read-only");
		const core::scope_exit writable([&root]
		{
			for (const auto& name : names_in(root)) platform::set_file_attributes(root.combine_file(name), {}, false);
		});

		platform::atomic_file_writer_options options;
		options.commit = platform::atomic_commit::no_replace;
		options.copy_of = source;
		const auto destination = root.combine_file("copy.raw");
		auto opened = platform::create_atomic_file_writer_result(destination, options);
		assert_equal(true, opened.success(), "a copy is staged", opened.result.error_message);
		if (!opened.writer) return;
		assert_equal(uint64_t{12}, opened.writer->size(), "holding the source's bytes");
		assert_equal(true, opened.writer->commit().success(), "and published");
		assert_equal_strict("camera bytes", read_test_file(destination), "whole");
		assert_equal(modified, platform::file_attributes(destination).modified, "with the source's modified time");
		std::error_code error;
		const auto permissions = std::filesystem::status(platform::to_stream_path(destination), error).permissions();
		assert_equal(true,
		             !error && (permissions & std::filesystem::perms::owner_write) == std::filesystem::perms::none,
		             "and its read-only attribute");

		// Written to, a copy goes on from its end.
		opened = platform::create_atomic_file_writer_result(root.combine_file("edited.raw"), options);
		if (!opened.writer) return;
		assert_equal(true, opened.writer->write(bytes_of(" and more")).success(), "a copy is written to");
		assert_equal(true, opened.writer->write_at(0, bytes_of("C")).success(), "anywhere");
		assert_equal(true, opened.writer->commit().success(), "and published");
		assert_equal_strict("Camera bytes and more", read_test_file(root.combine_file("edited.raw")),
		                    "after the source's bytes");

		const auto empty = root.combine_file("empty.raw");
		write_test_file(empty, "");
		options.copy_of = empty;
		opened = platform::create_atomic_file_writer_result(root.combine_file("empty-copy.raw"), options);
		assert_equal(true, opened.success() && opened.writer->commit().success(), "an empty file is copied too",
		             opened.result.error_message);

		// A read-only copy given up is removed as any stage is.
		options.copy_of = source;
		opened = platform::create_atomic_file_writer_result(root.combine_file("abandoned.raw"), options);
		assert_equal(true, opened.success(), "a read-only copy is staged", opened.result.error_message);
		opened.writer.reset();

		options.copy_of = root.combine_file("missing.raw");
		assert_equal(false,
		             platform::create_atomic_file_writer_result(root.combine_file("none.raw"), options).success(),
		             "a file that is not there is not copied");
		options.copy_of = core::file_path(root.text());
		assert_equal(false,
		             platform::create_atomic_file_writer_result(root.combine_file("none.raw"), options).success(),
		             "nor is a folder");
		assert_equal(true,
		             names_in(root) == std::vector<std::string>{"copy.raw", "edited.raw", "empty-copy.raw", "empty.raw",
		                                                        "source.raw"},
		             "and no stage is left behind");
	}

	void should_write_a_stage_anywhere()
	{
		const auto destination = temps.next_folder("random-access").combine_file("movie.mp4");
		const auto writer = stage(destination, "hello world");
		if (!writer) return;
		assert_equal(uint64_t{11}, writer->size(), "the stage's size");
		assert_equal(true, writer->write_at(0, bytes_of("J")).success(), "an earlier byte is written again");
		std::array<uint8_t, 5> back{};
		assert_equal(true, writer->read_at(6, back).success(), "what was written is read back");
		assert_equal_strict("world", std::string(back.begin(), back.end()), "as it was written");
		assert_equal(true, writer->read_at(8, back).failed(), "a read past the end fails");
		assert_equal(true, writer->write(bytes_of("!")).success(), "and writing goes on at the end");
		assert_equal(uint64_t{12}, writer->size(), "growing it");
		assert_equal(true, writer->commit().success(), "a stage written anywhere is published");
		assert_equal_strict("Jello world!", read_test_file(destination), "as it was left");
	}

	// A file a token pins is published by its own rename, as a stage is: nothing is copied.
	void should_move_a_file_as_a_commit_publishes()
	{
		const auto root = temps.next_folder("move-commit");
		const auto source = root.combine_file("source.jpg");
		const auto destination = root.combine_file("photo.jpg");
		write_test_file(source, "moved");
		write_test_file(destination, "original");

		auto token = platform::open_file_lock(source);
		assert_equal(true, token != nullptr, "the source is pinned");
		if (!token) return;
		platform::atomic_file_writer_options options;
		options.commit = platform::atomic_commit::no_replace;
		assert_equal(true,
		             refused_as(platform::move_file(token, destination, options),
		                        platform::file_op_result_code::already_exists),
		             "a file at the destination is refused");
		options.commit = platform::atomic_commit::keep_original;
		options.expected_destination = platform::file_attributes(destination);
		options.validate = []
		{
			return false;
		};
		assert_equal(true,
		             refused_as(platform::move_file(token, destination, options),
		                        platform::file_op_result_code::cancelled),
		             "as is a move its validation refuses");
		assert_equal(true, platform::exists(source), "each leaving the source where it was");

		options.validate = {};
		const auto moved = platform::move_file(token, destination, options);
		token.reset();
		assert_equal(true, moved.success(), "an expected file is moved over", moved.error_message);
		assert_equal(false, platform::exists(source), "the source is gone");
		assert_equal_strict("moved", read_test_file(destination), "to the destination");
		assert_equal_strict("original", read_test_file(moved.original_path), "and the original kept");

		const auto folder = root.combine("folder");
		platform::create_folder(folder);
		write_test_file(folder.combine_file("child.txt"), "child");
		token = platform::open_file_lock(core::file_path(folder.text()));
		if (!token) return;
		options = {};
		options.commit = platform::atomic_commit::no_replace;
		assert_equal(true, platform::move_file(token, root.combine_file("renamed"), options).success(),
		             "a folder moves whole");
		token.reset();
		assert_equal_strict("child", read_test_file(root.combine("renamed").combine_file("child.txt")),
		                    "with what it holds");

		options.copy_of = destination;
		token = platform::open_file_lock(destination);
		assert_equal(true, platform::move_file(token, root.combine_file("copied.jpg"), options).failed(),
		             "and a move copies nothing");
	}

	// A token that cannot be had says why, as the system does, so a caller can tell a file that is not there from one
	// another holds.
	void should_say_why_a_file_cannot_be_pinned()
	{
		const auto root = temps.next_folder("pin");
		const auto missing = root.combine_file("missing.jpg");
		const auto refused = platform::open_file_lock_result(missing);
		assert_equal(false, refused.success(), "a file that is not there is not pinned");
		assert_equal(true, refused.result.error == std::errc::no_such_file_or_directory, "and says so",
		             refused.result.error.message());
		assert_equal(true, refused.result.error_message.contains("missing.jpg"), "naming it",
		             refused.result.error_message);

		const auto present = root.combine_file("present.jpg");
		write_test_file(present, "here");
		const auto held = platform::open_file_lock_result(present);
		assert_equal(true, held.success() && held.file != nullptr, "a file that is there is",
		             held.result.error_message);
	}

	// A log opened create_exclusive refuses a second live writer and can be replaced once closed, on both backends.
	void should_open_exclusive_create_for_live_logs()
	{
		const auto path = temps.next_path(".exclusive-log");
		auto first = platform::open_file(path, platform::file_open_mode::create_exclusive);
		assert_equal(true, first != nullptr, "an exclusive log opens");

		auto second = platform::open_file(path, platform::file_open_mode::create_exclusive);
		assert_equal(true, second == nullptr, "a live log rejects a second writer");

		first.reset();
		second = platform::open_file(path, platform::file_open_mode::create_exclusive);
		assert_equal(true, second != nullptr, "a closed log can be truncated and reopened");
	}

	// What a run made goes with it, and a file still held is reported and kept for a later attempt; over a folder that
	// was there already, only the paths it handed out go.
	void should_clean_temporary_fixtures()
	{
		platform::test::temp_files owned;
		const auto scratch = owned.next_folder("cleanup");
		const auto fixed = scratch.combine_file("fixed.txt");
		write_test_file(fixed, "fixed");

		const auto nested = scratch.combine("nested");
		platform::create_folder(nested);
		write_test_file(nested.combine_file("derived.xmp"), "derived");

		// A tree deeper than Windows' MAX_PATH, as a test of long paths leaves.
		auto deep = scratch;
		for (auto level = 0; level < 6; ++level)
		{
			deep = deep.combine(std::string(45, 'd'));
			platform::create_folder(deep);
		}
		write_test_file(deep.combine_file("deep.txt"), "deep");
		assert_equal(true, platform::exists(deep.combine_file("deep.txt")), "a file deeper than MAX_PATH is made");

		const auto tracked = owned.next_path(".jpg");
		write_test_file(tracked, "tracked");
		write_test_file(tracked.extension(".xmp"), "sidecar");

		const auto locked = owned.next_path(".bin");
		write_test_file(locked, "locked");
		auto locked_handle = platform::open_file(locked, platform::file_open_mode::read);
		assert_equal(true, locked_handle != nullptr, "locked temp file opened");

#ifdef _WIN32
		const auto blocked = owned.delete_temps();
		assert_equal(true, !blocked.empty(), "cleanup reports denied deletion");
		assert_equal(true, platform::exists(locked), "denied file remains owned for retry");

		locked_handle.reset();
		const auto cleaned = owned.delete_temps();
		assert_equal(0, static_cast<int>(cleaned.size()), "cleanup retry succeeds");
#else
		const auto cleaned = owned.delete_temps();
		assert_equal(0, static_cast<int>(cleaned.size()), "POSIX cleanup can unlink an open file");
		locked_handle.reset();
#endif
		assert_equal(false, platform::exists(scratch), "owned subfolder is removed, however deep");
		assert_equal(false, platform::exists(tracked), "tracked file is removed");
		assert_equal(false, platform::exists(tracked.extension(".xmp")), "derived sidecar is removed");

		const auto preexisting = temps.next_folder("cleanup-preexisting");
		const auto unrelated = preexisting.combine_file("unrelated.txt");
		write_test_file(unrelated, "unrelated");
		const auto unrelated_child = preexisting.combine("unrelated-child");
		platform::create_folder(unrelated_child);
		write_test_file(unrelated_child.combine_file("unrelated.txt"), "unrelated child");

		platform::test::temp_files unowned(preexisting);
		const auto registered = unowned.next_path(".tmp");
		write_test_file(registered, "registered");

		const auto unowned_cleanup = unowned.delete_temps();
		assert_equal(0, static_cast<int>(unowned_cleanup.size()), "unowned cleanup reports registered-file success");
		assert_equal(false, platform::exists(registered), "registered file in pre-existing folder is removed");
		assert_equal(true, platform::exists(unrelated), "pre-existing folder file is preserved");
		assert_equal(true, platform::exists(unrelated_child), "pre-existing child folder is preserved");
	}

	// A killed run cannot remove its folder, so the next run's removes those left a day ago - and only a folder whose
	// whole name is a run's, however another's begins.
	void should_remove_the_folders_killed_runs_left()
	{
		namespace fs = std::filesystem;

		const auto base = temps.next_folder("runs");
		const auto stem = std::string(core::app_file_stem());
		const auto abandoned = base.combine(std::format("{}-test-1-0", stem));
		const auto recent = base.combine(std::format("{}-test-2-0", stem));
		const auto lookalike = base.combine(std::format("{}-test-media", stem));
		const auto unrelated = base.combine("unrelated-test-1-0");
		for (const auto& folder : {abandoned, recent, lookalike, unrelated}) platform::create_folder(folder);
		write_test_file(abandoned.combine_file("left.txt"), "left");

		const auto two_days_ago = fs::file_time_type::clock::now() - std::chrono::hours(48);
		std::error_code error;
		for (const auto& folder : {abandoned, lookalike, unrelated})
		{
			fs::last_write_time(platform::to_stream_path(folder), two_days_ago, error);
			if (error) break;
		}
		assert_equal(false, static_cast<bool>(error), "the folders are aged", error.message());

		platform::test::temp_files::use_base(base);
		const core::scope_exit restore([] { platform::test::temp_files::use_base({}); });

		core::folder_path own;
		{
			platform::test::temp_files run;
			own = run.folder();
			assert_equal(true, fs::equivalent(platform::to_stream_path(own.parent()), platform::to_stream_path(base)),
			             "a run's folder is made in the base it is given");
			assert_equal(false, platform::exists(abandoned), "the folder a killed run left a day ago is removed");
			assert_equal(true, platform::exists(recent), "one a run may still be using is kept");
			assert_equal(true, platform::exists(lookalike), "as is one whose name only begins as a run's does");
			assert_equal(true, platform::exists(unrelated), "and a folder no run made is not touched");
		}
		assert_equal(false, platform::exists(own), "a run's folder goes with it");
	}

	void should_read_files_and_json_with_expected()
	{
		const auto root = temps.next_folder("expected-read");
		const auto missing = root.combine_file("missing.json");
		assert_equal(false, platform::read_file(missing).has_value(), "missing file returns error");
		assert_equal(false, platform::read_json_file(missing).has_value(), "missing JSON returns error");

		const auto valid = root.combine_file("valid.json");
		write_test_file(valid, R"({"title":"hello","count":3})");
		const auto text = platform::read_text_file(valid);
		assert_equal(true, text.has_value(), "read_text_file succeeds");
		if (text) assert_equal_strict(std::string(R"({"title":"hello","count":3})"), *text, "returns full text");

		const auto too_big = platform::read_file(valid, 4);
		assert_equal(false, too_big.has_value(), "read_file rejects files above max_bytes");

		const auto doc = platform::read_json_file(valid);
		assert_equal(true, doc.has_value(), "read_json_file parses valid JSON");
		if (doc) assert_equal_strict("hello"s, core::json::safe_string(*doc, "title"), "parsed field matches");

		const auto broken = root.combine_file("broken.json");
		write_test_file(broken, "{not json");
		const auto bad = platform::read_json_file(broken);
		assert_equal(false, bad.has_value() || bad.error().empty(), "invalid JSON returns diagnostic error");
	}
}

void register_platform_services_tests(test_registry& tests)
{
	tests.add("Should preserve core text contract"s, should_preserve_core_text_contract);
	tests.add("Should read files and JSON with expected"s, should_read_files_and_json_with_expected);
	tests.add("Should preserve core geometry and paths"s, should_preserve_core_geometry_and_paths);
	tests.add("Should encode platform text"s, should_encode_platform_text);
	tests.add("Should canonicalize contained paths"s, should_canonicalize_and_contain_paths);
	tests.add("Should expose application data paths"s, should_expose_app_data_paths);
	tests.add("Should write and read atomic files"s, should_write_and_read_atomically);
	tests.add("Should publish a complete buffer atomically"s, should_publish_a_complete_buffer_atomically);
	tests.add("Should publish a bare name in the working folder"s, should_publish_a_bare_name_in_the_working_folder);
	tests.add("Should serve a file as a library's stream"s, should_serve_a_file_as_a_library_s_stream);
	tests.add("Should commit without replacing a file"s, should_commit_without_replacing_a_file);
	tests.add("Should commit over only the file expected"s, should_commit_over_only_the_file_expected);
	tests.add("Should refuse a commit its validation refuses"s, should_refuse_a_commit_its_validation_refuses);
	tests.add("Should keep the original under a free name"s, should_keep_the_original_under_a_free_name);
	tests.add("Should put the original back where publishing fails"s,
	          should_put_the_original_back_where_publishing_fails);
	tests.add("Should stage a copy of a file"s, should_stage_a_copy_of_a_file);
	tests.add("Should write a stage anywhere"s, should_write_a_stage_anywhere);
	tests.add("Should move a file as a commit publishes"s, should_move_a_file_as_a_commit_publishes);
	tests.add("Should say why a file cannot be pinned"s, should_say_why_a_file_cannot_be_pinned);
	tests.add("Should open exclusive create for live logs"s, should_open_exclusive_create_for_live_logs);
	tests.add("Should clean temporary fixtures"s, should_clean_temporary_fixtures);
	tests.add("Should remove the folders killed runs left"s, should_remove_the_folders_killed_runs_left);
}
