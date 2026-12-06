// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The POSIX file backend's own answers: a file's identity from its device and inode, a token's rename and
// delete held to the file the token pinned, a rename-only move that never falls back to copying, a commit that
// replaces nothing where renames always replace, and a commit held to a file its name may no longer hold.

#include "libdesktop/platform.h"
#include "libdesktop/platform/posix.h"
#include "platform/test_support.h"
#include "test.h"

using namespace std::literals;

namespace
{
	void should_know_a_file_by_its_identity()
	{
		const auto root = temps.next_folder("identity");
		const auto file = root.combine_file("photo.jpg");
		const auto renamed = root.combine_file("renamed.jpg");
		const auto other = root.combine_file("other.jpg");
		write_test_file(file, "photo");
		write_test_file(other, "other");

		const auto before = platform::file_attributes(file);
		assert_equal(true, before.identity.valid, "a file has an identity");
		assert_equal(true, platform::move_file(file, renamed, true, false).success(), "renamed");
		assert_equal(true, platform::file_attributes(renamed).identity == before.identity,
		             "and keeps it under its new name");
		assert_equal(false, platform::file_attributes(other).identity == before.identity, "which no other file has");
		assert_equal(true, platform::file_attributes(root).identity.valid, "a folder has one too");

		const auto listed = platform::iterate_file_items(root, true);
		const auto found = std::ranges::find_if(listed.files,
		                                        [](const auto& item) { return item.name.sv() == "renamed.jpg"; });
		assert_equal(true, found != listed.files.end() && found->attributes.identity == before.identity,
		             "and a folder's listing gives the same");

		// A link is known as one, as Windows knows a reparse point, while what it describes is what it reaches.
		const auto folder = root.combine("folder");
		platform::create_folder(folder);
		const auto link = root.combine("link");
		std::error_code error;
		std::filesystem::create_directory_symlink(platform::to_stream_path(folder), platform::to_stream_path(link),
		                                          error);
		assert_equal(false, static_cast<bool>(error), "a link to a folder is made");
		assert_equal(true, platform::file_attributes(link).is_reparse, "a link is a reparse point");
		assert_equal(true, platform::file_attributes(link).identity == platform::file_attributes(folder).identity,
		             "which describes the folder it reaches");
		assert_equal(false, platform::file_attributes(folder).is_reparse, "while the folder itself is not one");
		assert_equal(false, platform::file_attributes(renamed).is_reparse, "nor is a file");
	}

	void should_move_and_delete_only_the_file_a_token_pinned()
	{
		const auto root = temps.next_folder("pinned");
		const auto source = root.combine_file("source.txt");
		const auto destination = root.combine_file("destination.txt");
		write_test_file(source, "pinned");

		{
			const auto token = platform::open_file_lock(source);
			assert_equal(true, token != nullptr, "a token pins the file");
			if (!token) return;
			assert_equal(true, platform::move_file(token, destination, true).success(), "the token renames it");
			assert_equal(true, !platform::exists(source) && read_test_file(destination) == "pinned", "to its new name");
			assert_equal(true, token->path() == destination, "and names it where it now is");
			assert_equal(true, platform::move_file(token, source, true).success(), "so it renames it again");
			assert_equal(true, platform::move_file(token, destination, true).success(), "and again");
		}

		{
			// Another file now has the name the token was opened on: the token's file is not there to rename.
			write_test_file(source, "first");
			const auto token = platform::open_file_lock(source);
			if (!token) return;
			const auto aside = root.combine_file("aside.txt");
			assert_equal(true, platform::move_file(source, aside, true, false).success(), "the pinned file moves away");
			write_test_file(source, "impostor");
			const auto refused = platform::move_file(token, root.combine_file("taken.txt"), true);
			assert_equal(true, refused.failed(), "the name no longer holds the token's file, so nothing is renamed");
			assert_equal("impostor"s, read_test_file(source), "the file that took the name stays where it is");
			assert_equal(true, platform::delete_file(token).failed(), "nor is it deleted in the token's file's place");
			assert_equal("impostor"s, read_test_file(source), "and it is still there");
		}

		{
			const auto taken = root.combine_file("taken-name.txt");
			write_test_file(taken, "existing");
			const auto token = platform::open_file_lock(destination);
			if (!token) return;
			const auto collision = platform::move_file(token, taken, true);
			assert_equal(true, collision.failed(), "a name in use is refused where it must not be replaced");
			assert_equal("existing"s, read_test_file(taken), "and is left as it was");
			assert_equal(true, platform::delete_file(token).success(), "the token deletes its file");
			assert_equal(false, platform::exists(destination), "which is gone");
		}

		const auto folder = root.combine("empty-folder");
		platform::create_folder(folder);
		const auto child = folder.combine_file("child.txt");
		write_test_file(child, "child");
		const auto folder_token = platform::open_file_lock(core::file_path(folder.text()));
		if (!folder_token) return;
		assert_equal(true, platform::delete_file(folder_token).failed(),
		             "a folder's token refuses one that holds files");
		platform::delete_file(child);
		assert_equal(true, platform::delete_file(folder_token).success(), "and removes it once it is empty");
		assert_equal(false, platform::exists(folder), "so it is gone");
	}

	void should_allow_the_caller_to_own_copy_fallback()
	{
		const auto root = temps.next_folder("rename-only");
		const auto source = root.combine_file("source.txt");
		const auto destination = root.combine_file("destination.txt");
		write_test_file(source, "original");
		platform::test_posix_move_file_failures({true, true});
		const core::scope_exit restore([] { platform::test_posix_clear_move_file_failures(); });
		const auto refused = platform::move_file(source, destination, true, false);
		assert_equal(true, refused.failed() && static_cast<bool>(refused.error),
		             "the unavailable rename retains its error");
		assert_equal(true, platform::exists(source) && !platform::exists(destination),
		             "rename-only never falls back to copying");
		assert_equal(true, platform::move_file(source, destination, true).success(),
		             "the existing move policy still copies");
		assert_equal(true, !platform::exists(source) && platform::exists(destination),
		             "the default completes the move");
		assert_equal_strict("original", read_test_file(destination), "the copied contents are intact");
	}

	// Where the file system cannot rename without replacing, a commit that must replace nothing links its stage into
	// place, which refuses a name in use just as well, and moves a file aside the same way.
	void should_commit_without_replacing_where_renames_replace()
	{
		const auto root = temps.next_folder("linked-commit");
		const auto destination = root.combine_file("photo.jpg");
		platform::test_posix_move_file_failures({true, false});
		const core::scope_exit restore([] { platform::test_posix_clear_move_file_failures(); });

		platform::atomic_file_writer_options options;
		const auto commit = [&options](const core::file_path& path, const std::string_view text)
		{
			const auto opened = platform::create_atomic_file_writer_result(path, options);
			if (!opened.writer) return opened.result;
			const auto written = opened.writer->write({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
			return written.success() ? opened.writer->commit() : written;
		};

		options.commit = platform::atomic_commit::no_replace;
		assert_equal(true, commit(destination, "first").success(), "a free name is published");
		assert_equal(true, commit(destination, "second").code == platform::file_op_result_code::already_exists,
		             "a name in use is refused");
		assert_equal("first"s, read_test_file(destination), "and left as it was");

		options.commit = platform::atomic_commit::keep_original;
		const auto kept = commit(destination, "third");
		assert_equal(true, kept.success() && read_test_file(kept.original_path) == "first", "an original is kept");
		assert_equal("third"s, read_test_file(destination), "as the stage is published");

		options.commit = platform::atomic_commit::replace;
		options.expected_destination = platform::file_attributes(destination);
		assert_equal(true, commit(destination, "fourth").success(), "the file expected is replaced");
		assert_equal("fourth"s, read_test_file(destination), "by the stage");
		const auto listed = platform::iterate_file_items(root, true);
		assert_equal(2, static_cast<int>(listed.files.size()), "and removed, with nothing left beside it");
	}

	// A POSIX pin holds a file and not its name. A commit sees another file renamed over its destination while it
	// validates, or a link where the file expected was, and publishes nothing; and a writer whose stage's name another
	// file has taken leaves that file there.
	void should_publish_only_over_the_file_a_commit_holds()
	{
		const auto root = temps.next_folder("held-name");
		const auto destination = root.combine_file("photo.jpg");
		const auto other = root.combine_file("other.jpg");
		write_test_file(destination, "first");

		platform::atomic_file_writer_options options;
		core::file_path stage;
		const auto commit = [&options, &stage](const core::file_path& path)
		{
			const auto opened = platform::create_atomic_file_writer_result(path, options);
			if (!opened.writer) return opened.result;
			stage = opened.writer->staged_path();
			const auto written = opened.writer->write({reinterpret_cast<const uint8_t*>("staged"), 6});
			return written.success() ? opened.writer->commit() : written;
		};
		const auto rename_over = [&other](const core::file_path& path)
		{
			write_test_file(other, "other");
			return platform::move_file(other, path, false, false).success();
		};
		const auto names = [&root]
		{
			return static_cast<int>(platform::iterate_file_items(root, true).files.size());
		};
		const auto refused = [](const platform::file_op_result& result)
		{
			return result.code == platform::file_op_result_code::already_exists;
		};

		options.commit = platform::atomic_commit::keep_original;
		options.validate = [&]
		{
			return rename_over(destination);
		};
		options.expected_destination = platform::file_attributes(destination);
		assert_equal(true, refused(commit(destination)), "a file renamed over the file expected refuses the commit");
		assert_equal("other"s, read_test_file(destination), "and stays");
		assert_equal(1, names(), "with nothing moved aside or staged beside it");
		options.expected_destination.reset();
		assert_equal(true, refused(commit(destination)), "as it does a commit that keeps whatever it found there");
		assert_equal(1, names(), "which leaves nothing beside it either");

		options.validate = nullptr;
		options.expected_destination = platform::file_attributes(destination);
		platform::delete_file(destination);
		write_test_file(other, "target");
		std::error_code error;
		std::filesystem::create_symlink(platform::to_stream_path(other), platform::to_stream_path(destination), error);
		assert_equal(false, static_cast<bool>(error), "a link takes the place of the file expected");
		assert_equal(true, refused(commit(destination)), "which refuses the commit");
		assert_equal(true, std::filesystem::is_symlink(platform::to_stream_path(destination)), "and stays a link");
		assert_equal("target"s, read_test_file(other), "to what it reached");

		const auto fresh = root.combine_file("new.jpg");
		options = {};
		options.commit = platform::atomic_commit::no_replace;
		options.validate = [&]
		{
			rename_over(stage);
			return false;
		};
		const auto cancelled = commit(fresh);
		assert_equal(true, cancelled.code == platform::file_op_result_code::cancelled, "a commit refused");
		assert_equal("other"s, read_test_file(stage), "leaves the file that took its stage's name");
		assert_equal(false, platform::exists(fresh), "and publishes nothing");
	}
}

void register_posix_files_tests(test_registry& tests)
{
	tests.add("Should know a file by its identity"s, should_know_a_file_by_its_identity);
	tests.add("Should move and delete only the file a token pinned"s,
	          should_move_and_delete_only_the_file_a_token_pinned);
	tests.add("Should allow the caller to own copy fallback"s, should_allow_the_caller_to_own_copy_fallback);
	tests.add("Should commit without replacing where renames replace"s,
	          should_commit_without_replacing_where_renames_replace);
	tests.add("Should publish only over the file a commit holds"s, should_publish_only_over_the_file_a_commit_holds);
}
