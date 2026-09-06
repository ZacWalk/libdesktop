// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What both backends' file services share: canonical and contained paths, and publication - the atomic
// writer's stage, or a file a token pins, renamed into place held to what the destination must be, over the token
// renames each backend has. What each asks of the system is in files_internal.h.

#include "libdesktop/platform.h"
#include "files_internal.h"

namespace
{
	using platform::file_op_result;
	using platform::file_op_result_code;

	bool is_separator(const char c)
	{
		if constexpr (core::windows_path_semantics) return c == '\\' || c == '/';
		else return c == '/';
	}

	bool path_within_text(const std::string_view root_text, const std::string_view path_text)
	{
		if (root_text.empty() || path_text.empty()) return false;
		const auto root_canonical = platform::detail::canonical_text(root_text);
		const auto path_canonical = platform::detail::canonical_text(path_text);
		std::string_view root = root_canonical;
		const std::string_view path = path_canonical;
		while (root.size() > 1 && is_separator(root.back())) root.remove_suffix(1);
		if (root.empty() || path.size() < root.size()) return false;
		if constexpr (!core::windows_path_semantics)
		{
			// The one root is a lone separator, and every absolute path is within it.
			if (root == "/") return path.front() == '/';
		}
		if (core::compare_path_key(path.substr(0, root.size()), root) != 0) return false;
		if (path.size() == root.size()) return true;
		return is_separator(path[root.size()]);
	}

	std::atomic<platform::atomic_file_test_failure> atomic_failure{platform::atomic_file_test_failure::none};

	bool forced(const platform::atomic_file_test_failure failure)
	{
		return atomic_failure.load(std::memory_order_relaxed) == failure;
	}

	// A name nothing else will choose, in the folder the writer publishes in, so a rename never leaves the volume.
	core::file_path hidden_name(const core::file_path& destination, const std::string_view purpose)
	{
		uint32_t random = 0;
		core::generate_random_bytes(reinterpret_cast<uint8_t*>(&random), sizeof(random));
		return destination.folder().combine_file(
			std::format(".libdesktop-{}-{:08x}-{:08x}.tmp", purpose, platform::process_id(), random));
	}

	// A bare name is the working folder's, as the system reads it, and is staged beside it there. A file_path made from
	// one holds it as a folder with no name.
	core::file_path in_working_folder(const core::file_path& destination)
	{
		const auto folder = destination.folder().text().sv();
		if (destination.name().is_empty() && !folder.empty() && core::find_last_slash(folder) == std::string_view::npos)
			return platform::current_directory().combine_file(folder);
		return destination;
	}

	constexpr int original_names = 4096;

	// "<stem>-original<ext>", the stem and extension split as std::filesystem splits them: a name that starts with its
	// only dot - ".bashrc" - is all stem, so the copy kept beside a hidden file is hidden too, ".bashrc-original".
	core::file_path original_name(const core::file_path& destination, const int number)
	{
		const auto name = destination.name().sv();
		const auto dot = name.rfind('.');
		const auto split = dot == std::string_view::npos || dot == 0 ? name.size() : dot;
		const auto stem = name.substr(0, split);
		const auto kept = number == 1 ? std::format("{}-original", stem)
		                              : std::format("{}-original ({})", stem, number);
		return {destination.folder(), kept, name.substr(split)};
	}

	bool is_expected(const platform::file_attributes_t& held, const platform::file_attributes_t& expected)
	{
		if (expected.identity.valid && held.identity != expected.identity) return false;
		return held.size == expected.size && held.modified == expected.modified && held.created == expected.created &&
		       held.is_readonly == expected.is_readonly;
	}

	// A file published at a destination by a rename that the commit's options hold to: an atomic writer's stage, or a
	// file a caller's token pins.
	struct publication
	{
		const platform::file_ptr& file;
		const core::file_path& destination;
		const platform::atomic_file_writer_options& options;

		file_op_result validated() const
		{
			if (options.validate && !options.validate())
				return {file_op_result_code::cancelled, "The commit was refused before it published anything."};
			return {file_op_result_code::ok};
		}

		file_op_result changed() const
		{
			return {file_op_result_code::already_exists,
			        std::format("The destination is not the file the commit was held to: {}", destination.str())};
		}

		file_op_result move_in() const
		{
			if (forced(platform::atomic_file_test_failure::publish) ||
			    forced(platform::atomic_file_test_failure::publish_and_restore))
				return {file_op_result_code::failed, "The publication was forced to fail."};
			return platform::move_file(file, destination, true);
		}

		file_op_result publish_new() const
		{
			if (auto refused = validated(); refused.failed()) return refused;
			return move_in();
		}

		// A POSIX pin holds the file and not its name, so a file another rename put at the destination is told apart
		// from the file pinned here.
		file_op_result check(const platform::file_ptr& pinned) const
		{
			const auto held = platform::detail::describe_held(pinned);
			if (!held.attributes.exists())
				return platform::detail::last_file_error(std::format("Cannot read {}", destination.str()));
			if (!held.named ||
			    (options.expected_destination && !is_expected(held.attributes, *options.expected_destination)))
				return changed();
			if (!held.regular) return {file_op_result_code::failed, std::format("{} is not a file", destination.str())};
			if (options.commit == platform::atomic_commit::replace && held.attributes.is_readonly)
			{
				file_op_result result{file_op_result_code::failed, std::format("{} is read-only", destination.str())};
				result.error = std::make_error_code(std::errc::permission_denied);
				return result;
			}
			return {file_op_result_code::ok};
		}

		file_op_result move_aside(const platform::file_ptr& pinned, core::file_path& aside) const
		{
			const auto keep = options.commit == platform::atomic_commit::keep_original;
			for (int attempt = 1; attempt <= original_names; ++attempt)
			{
				const auto candidate = keep ? original_name(destination, attempt)
				                            : hidden_name(destination, "replaced");
				auto moved = platform::move_file(pinned, candidate, true);
				if (moved.success()) aside = candidate;
				if (moved.code == file_op_result_code::already_exists) continue;
				if (moved.failed() && !platform::detail::describe_held(pinned).named) return changed();
				return moved;
			}
			return {file_op_result_code::already_exists,
			        std::format("No name is free to move {} aside to", destination.str())};
		}

		// The file at the destination is pinned while it is checked, validated, checked again and moved aside, and the
		// file published takes its name only where nothing else has: a failure puts the file back.
		file_op_result publish_over() const
		{
			const auto& expected = options.expected_destination;
			const auto pinned = platform::open_file_lock(destination, platform::file_lock_mode::rename_delete);
			if (!pinned)
			{
				auto failure = platform::detail::last_file_error();
				if (failure.error == std::errc::no_such_file_or_directory) return expected ? changed() : publish_new();
				// POSIX pins no link, and a link is not the file expected.
				if (expected && failure.error == std::errc::too_many_symbolic_link_levels) return changed();
				return failure;
			}

			// Compared before validation and again after it, immediately before the file is moved aside.
			if (auto checked = check(pinned); checked.failed()) return checked;
			if (auto refused = validated(); refused.failed()) return refused;
			if (auto checked = check(pinned); checked.failed()) return checked;

			core::file_path aside;
			if (auto moved = move_aside(pinned, aside); moved.failed()) return moved;

			auto published = move_in();
			if (published.failed())
			{
				const auto restored = forced(platform::atomic_file_test_failure::publish_and_restore)
				                          ? file_op_result{file_op_result_code::failed,
				                                           "Putting the file back was forced to fail."}
				                          : platform::move_file(pinned, destination, true);
				if (restored.failed())
				{
					core::log(__FUNCTION__, std::format("{} is kept at {}: {}", destination.str(), aside.str(),
					                                    restored.error_message));
					published.original_path = aside;
				}
				return published;
			}

			file_op_result result{file_op_result_code::ok};
			if (options.commit == platform::atomic_commit::keep_original) result.original_path = aside;
			else if (const auto removed = platform::delete_file(pinned); removed.failed())
				core::log(__FUNCTION__,
				          std::format("The file replaced is left at {}: {}", aside.str(), removed.error_message));
			return result;
		}

		// replace answers for a replace held to nothing, which renames over whatever is there its own way.
		template <typename Replace> file_op_result publish(Replace&& replace) const
		{
			const auto& expected = options.expected_destination;
			if (options.commit == platform::atomic_commit::replace && !expected)
			{
				if (auto refused = validated(); refused.failed()) return refused;
				return replace();
			}
			if (options.commit == platform::atomic_commit::no_replace || (expected && expected->confirmed_missing()))
				return publish_new();
			return publish_over();
		}
	};

	// What an expected destination must be, before anything is made or moved.
	file_op_result unexpected(const platform::atomic_file_writer_options& options)
	{
		if (const auto& expected = options.expected_destination)
		{
			if (expected->presence == platform::file_presence::unknown)
				return {file_op_result_code::failed, "The expected destination was never read."};
			if (options.commit == platform::atomic_commit::no_replace && expected->exists())
				return {file_op_result_code::failed, "A commit that replaces nothing expects no file there."};
		}
		return {file_op_result_code::ok};
	}
}

struct platform::atomic_file_writer::impl
{
	platform::file_ptr _stage;
	core::file_path _stage_path;
	core::file_path _destination;
	platform::atomic_file_writer_options _options;
	bool _committed = false;
	bool _discarded = false;
	file_op_result _failure{file_op_result_code::ok};

	file_op_result remember(file_op_result result)
	{
		if (_failure.success()) _failure = std::move(result);
		return _failure;
	}

	// Removed through its token while the writer holds it, so nothing that took its name is removed in its place.
	// By its name, which only the writer uses, once the writer has closed it, or where the token cannot remove it
	// and the name still holds it: a read-only copy on Windows, a file system without the renames a POSIX token
	// delete takes.
	void discard_stage()
	{
		if (_discarded) return;
		_discarded = true;
		if (_stage)
		{
			const auto removed = platform::delete_file(_stage);
			const auto named = removed.failed() && platform::detail::describe_held(_stage).named;
			_stage.reset();
			if (removed.success()) return;
			if (!named)
			{
				core::log(__FUNCTION__,
				          std::format("Another file has the stage's name, and is left there: {}", _stage_path.str()));
				return;
			}
		}
		auto removed = platform::delete_file(_stage_path);
		// A copy of a read-only file is read-only, and Windows removes such a file only once it may be written.
		if (removed.failed() && platform::exists(_stage_path))
		{
			platform::set_file_attributes(_stage_path, {}, false);
			removed = platform::delete_file(_stage_path);
		}
		if (removed.failed()) core::log(__FUNCTION__, removed.error_message);
	}

	// A replace held to nothing renames the stage over whatever is there by name, once the stage is closed.
	file_op_result publish()
	{
		return publication{_stage, _destination, _options}.publish([this]
		{
			_stage.reset();
			return platform::move_file(_stage_path, _destination, false);
		});
	}

	impl(platform::file_ptr stage, const core::file_path& stage_path, const core::file_path& destination,
	     platform::atomic_file_writer_options options) :
		_stage(std::move(stage)), _stage_path(stage_path), _destination(destination), _options(std::move(options))
	{
	}

	~impl()
	{
		if (!_committed) discard_stage();
	}

	file_op_result write(const std::span<const uint8_t> bytes)
	{
		if (!_failure.success()) return _failure;
		if (forced(platform::atomic_file_test_failure::write))
			return remember({file_op_result_code::failed, "The atomic writer write was forced to fail."});
		if (!_stage) return remember({file_op_result_code::failed, "The atomic writer has no stage."});
		if (_stage->write(bytes.data(), bytes.size()) == bytes.size()) return {file_op_result_code::ok};
		return remember(platform::detail::last_file_error("The atomic writer wrote fewer bytes than requested."));
	}

	file_op_result write_at(const uint64_t offset, const std::span<const uint8_t> bytes)
	{
		if (!_failure.success()) return _failure;
		if (forced(platform::atomic_file_test_failure::write))
			return remember({file_op_result_code::failed, "The atomic writer write was forced to fail."});
		if (!_stage) return remember({file_op_result_code::failed, "The atomic writer has no stage."});
		if (_stage->write_at(offset, bytes.data(), bytes.size()) == bytes.size()) return {file_op_result_code::ok};
		return remember(platform::detail::last_file_error("The atomic writer wrote fewer bytes than requested."));
	}

	file_op_result read_at(const uint64_t offset, const std::span<uint8_t> bytes) const
	{
		if (!_failure.success()) return _failure;
		if (!_stage) return {file_op_result_code::failed, "The atomic writer has no stage."};
		if (_stage->read_at(offset, bytes.data(), bytes.size()) == bytes.size()) return {file_op_result_code::ok};
		return {file_op_result_code::failed, "The stage holds fewer bytes than were asked for."};
	}

	uint64_t size() const { return _stage ? _stage->size() : 0; }

	file_op_result flush()
	{
		if (!_failure.success()) return _failure;
		if (forced(platform::atomic_file_test_failure::flush))
			return remember({file_op_result_code::failed, "The atomic writer flush was forced to fail."});
		if (!_stage || !_stage->flush()) return remember(platform::detail::last_file_error());
		return {file_op_result_code::ok};
	}

	file_op_result commit()
	{
		if (!_failure.success()) return _failure;
		if (_committed) return remember({file_op_result_code::failed, "The atomic writer was already committed."});
		if (forced(platform::atomic_file_test_failure::commit))
			return remember({file_op_result_code::failed, "The atomic writer commit was forced to fail."});

		auto flushed = flush();
		if (!flushed.success()) return flushed;
		auto published = publish();
		if (published.failed())
		{
			auto result = remember(std::move(published));
			discard_stage();
			return result;
		}
		_committed = true;
		_stage.reset();
		return published;
	}

	core::file_path staged_path() const { return _stage_path; }
};

platform::atomic_file_writer::atomic_file_writer(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::atomic_file_writer::~atomic_file_writer() = default;

platform::file_op_result platform::atomic_file_writer::write(const std::span<const uint8_t> bytes)
{
	return _impl->write(bytes);
}

platform::file_op_result platform::atomic_file_writer::write_at(const uint64_t offset,
                                                                const std::span<const uint8_t> bytes)
{
	return _impl->write_at(offset, bytes);
}

platform::file_op_result platform::atomic_file_writer::read_at(const uint64_t offset,
                                                               const std::span<uint8_t> bytes) const
{
	return _impl->read_at(offset, bytes);
}

uint64_t platform::atomic_file_writer::size() const
{
	return _impl->size();
}

platform::file_op_result platform::atomic_file_writer::flush()
{
	return _impl->flush();
}

platform::file_op_result platform::atomic_file_writer::commit()
{
	return _impl->commit();
}

core::file_path platform::atomic_file_writer::staged_path() const
{
	return _impl->staged_path();
}

core::file_path platform::canonical_path(const core::file_path& path)
{
	return path.is_empty() ? core::file_path{} : core::file_path(detail::canonical_text(path.str()));
}

core::folder_path platform::canonical_path(const core::folder_path& path)
{
	return path.is_empty() ? core::folder_path{} : core::folder_path(detail::canonical_text(path.text().sv()));
}

bool platform::is_path_within(const core::file_path& root, const core::file_path& path)
{
	return path_within_text(root.str(), path.str());
}

bool platform::is_path_within(const core::folder_path& root, const core::file_path& path)
{
	return path_within_text(root.text().sv(), path.str());
}

bool platform::is_path_within(const core::folder_path& root, const core::folder_path& path)
{
	return path_within_text(root.text().sv(), path.text().sv());
}

platform::atomic_file_writer_open_result platform::create_atomic_file_writer_result(
	const core::file_path& given, const atomic_file_writer_options& options)
{
	if (given.is_empty()) return {nullptr, {file_op_result_code::failed, "The atomic writer destination is empty."}};
	if (forced(atomic_file_test_failure::open))
		return {nullptr, {file_op_result_code::failed, "The atomic writer open was forced to fail."}};
	if (auto refused = unexpected(options); refused.failed()) return {nullptr, std::move(refused)};
	const auto destination = in_working_folder(given);

	bool force_collision = forced(atomic_file_test_failure::stage_collision);
	for (unsigned attempt = 0; attempt != 64; ++attempt)
	{
		if (force_collision)
		{
			force_collision = false;
			continue;
		}

		const auto stage_path = hidden_name(destination, "stage");
		file_op_result made{file_op_result_code::ok};
		auto stage = detail::create_stage(stage_path, options.copy_of, made);
		if (stage)
			return {atomic_file_writer_ptr(
						new atomic_file_writer(std::make_unique<atomic_file_writer::impl>(std::move(stage), stage_path,
			                                                                              destination, options))),
			        {file_op_result_code::ok}};
		if (made.code != file_op_result_code::already_exists) return {nullptr, std::move(made)};
	}
	return {nullptr, {file_op_result_code::already_exists, "Unable to claim a unique atomic stage path."}};
}

platform::atomic_file_writer_ptr platform::create_atomic_file_writer(const core::file_path& destination)
{
	return create_atomic_file_writer_result(destination).writer;
}

platform::file_op_result platform::write_file_atomically(const core::file_path& destination,
                                                         const std::span<const uint8_t> bytes,
                                                         const atomic_commit commit)
{
	atomic_file_writer_options options;
	options.commit = commit;
	auto opened = create_atomic_file_writer_result(destination, options);
	if (!opened.success()) return std::move(opened.result);
	if (auto written = opened.writer->write(bytes); !written) return written;
	return opened.writer->commit();
}

// open_file_lock leaves the system's error as the last one where it pins nothing.
platform::file_lock_result platform::open_file_lock_result(const core::file_path path, const file_lock_mode mode)
{
	auto file = open_file_lock(path, mode);
	if (file) return {std::move(file), {file_op_result_code::ok}};
	auto failed = detail::last_file_error();
	failed.error_message = std::format("Cannot hold {}: {}", path.str(), failed.error_message);
	return {nullptr, std::move(failed)};
}

// A replace held to nothing renames the file over whatever is there through its token.
platform::file_op_result platform::move_file(const file_ptr& existing, const core::file_path& destination,
                                             const atomic_file_writer_options& options)
{
	if (!existing || destination.is_empty())
		return {file_op_result_code::failed, "There is nothing to move, or nowhere."};
	if (!options.copy_of.is_empty()) return {file_op_result_code::failed, "A move copies nothing."};
	if (auto refused = unexpected(options); refused.failed()) return refused;
	return publication{existing, destination, options}.publish([&] { return move_file(existing, destination, false); });
}

void platform::test_set_atomic_file_failure(const atomic_file_test_failure failure)
{
	atomic_failure.store(failure, std::memory_order_relaxed);
}
