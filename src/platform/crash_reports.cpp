// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Crash reports apart from writing them, which each backend's handler does: the application's text, the work
// in flight and the end of the log, kept where a handler reads them with no lock; and the reports a later start finds,
// reads, tidies and removes, with the minidump Windows writes beside each, and the copy of a report that may be sent
// on. include/libdesktop/platform/crash.h is the contract, docs/platform.md the format.

#include "libdesktop/platform.h"
#include "crash_internal.h"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>

// Constant-initialised, so a handler reads it with nothing made first.
constinit platform::detail::crash_shared_state platform::detail::crash_shared{};

namespace
{
	// A run that crashes at every start must not fill the folder before an application gets to send what it left; and
	// a minidump, which can be tens of megabytes, is kept beside the newest few only, as an application that never
	// deals with its reports would otherwise keep sixteen.
	constexpr size_t max_kept_reports = 16;
	constexpr size_t max_kept_dumps = 4;
	// A writer that died leaves its report unfinished; it is whole to the next start once it has been left this long.
	constexpr double stale_part_seconds = 60.0;
	constexpr size_t max_read_bytes = 2 * 1024 * 1024;

	constexpr size_t work_slots = platform::max_crash_work_items;
	constexpr uint32_t id_index_bits = 7;
	constexpr uint32_t id_generation_mask = (1u << (32 - id_index_bits)) - 1;
	static_assert(work_slots < (1u << id_index_bits));

	std::mutex text_mutex;
	std::atomic<uint32_t> next_work_slot;

	constexpr std::string_view report_extension = ".txt";
	constexpr std::string_view unfinished_extension = ".txt.part";
	constexpr std::string_view dump_extension = ".dmp";
	constexpr std::string_view unfinished_dump_extension = ".dmp.part";

	std::string utf8_name(const std::filesystem::path& path)
	{
		const auto name = path.filename().u8string();
		return {name.begin(), name.end()};
	}

	bool is_report_name(const std::string_view name, const std::string_view stem)
	{
		return name.starts_with(stem) && name.substr(stem.size()).starts_with("-crash-") &&
		       name.ends_with(report_extension);
	}

	// The name a report's minidump has beside it, or its report beside it: the same name, with the other extension.
	std::string with_extension(const std::string_view name, const std::string_view from, const std::string_view to)
	{
		return std::string(name.substr(0, name.size() - from.size())) + std::string(to);
	}

	std::optional<int64_t> parse_integer(const std::string_view text, const int base = 10)
	{
		int64_t value = 0;
		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
		if (error != std::errc{} || end != text.data() + text.size()) return {};
		return value;
	}

	// Decimal, or hex after 0x, as a Windows exception code is written.
	std::optional<int64_t> parse_number(const std::string_view text)
	{
		return text.starts_with("0x") ? parse_integer(text.substr(2), 16) : parse_integer(text);
	}

	core::date_t date_from_seconds(const int64_t seconds)
	{
		if (seconds <= 0) return {};
		return core::date_t(core::date_t::offset_1970 +
		                    static_cast<uint64_t>(seconds) * core::date_t::intervals_per_second);
	}

	// A line of a maps listing with the path of anything that is not a program or a library left out: the file a
	// decoder had mapped is the user's, and a report goes where the application sends it.
	std::string without_media_paths(const std::string_view line, const std::string_view executable)
	{
		// address perms offset dev inode path: the path starts after the fifth field's blanks.
		size_t at = 0;

		for (auto field = 0; field < 5; ++field)
		{
			at = line.find(' ', at);
			if (at == std::string_view::npos) return std::string(line);
			while (at < line.size() && line[at] == ' ') ++at;
		}

		const auto path = line.substr(at);
		if (path.empty() || path.front() != '/' || path == executable) return std::string(line);

		// A library's name has `.so` in it, followed by its version or nothing.
		const auto name = path.substr(path.rfind('/') + 1);
		const auto so = name.find(".so");
		if (so != std::string_view::npos && (so + 3 == name.size() || name[so + 3] == '.')) return std::string(line);

		return std::string(line.substr(0, at)) + "(file)";
	}

	// The report for a person to read or to send on: without the work the application had in flight, whose paths are
	// the user's, without the paths of mapped files that are not programs, and with the account name left out of every
	// path that is left.
	std::string shareable_text(const std::string_view text, const std::string_view executable)
	{
		std::string result;
		result.reserve(text.size());
		size_t at = 0;
		auto in_maps = false;

		while (at < text.size())
		{
			const auto end = text.find('\n', at);
			const auto line_end = end == std::string_view::npos ? text.size() : end;
			const auto next = end == std::string_view::npos ? text.size() : end + 1;
			const auto line = text.substr(at, line_end - at);

			// The text and the work are as long as their headers say, whatever they hold.
			if (line.starts_with("-- text ") || line.starts_with("-- work "))
			{
				const auto length = parse_integer(line.substr(line.rfind(' ') + 1)).value_or(0);
				const auto content_end = std::min(text.size(),
				                                  next + static_cast<size_t>(std::max<int64_t>(length, 0)) + 1);
				if (line.starts_with("-- text ")) result.append(text.substr(at, content_end - at));
				at = content_end;
				in_maps = false;
				continue;
			}

			if (line.starts_with("-- ")) in_maps = line == "-- maps";

			if (in_maps && !line.starts_with("-- ")) result += without_media_paths(line, executable);
			else result += line;

			if (end != std::string_view::npos) result += '\n';
			at = next;
		}

		return core::scrub_user_identity(result);
	}

	std::optional<platform::crash_report> parse_report(const std::string_view text)
	{
		size_t at = 0;
		const auto next_line = [&]() -> std::optional<std::string_view>
		{
			if (at >= text.size()) return {};
			const auto end = text.find('\n', at);
			const auto line = text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
			at = end == std::string_view::npos ? text.size() : end + 1;
			return line;
		};

		if (next_line() != platform::detail::crash_report_title) return {};

		platform::crash_report report;
		int64_t time = 0;
		int64_t started = 0;

		while (at < text.size() && !text.substr(at).starts_with("-- "))
		{
			const auto line = *next_line();
			const auto colon = line.find(": ");
			if (colon == std::string_view::npos) continue;

			const auto key = line.substr(0, colon);
			const auto value = line.substr(colon + 2);
			const auto first_word = value.substr(0, value.find(' '));
			const auto rest = !value.contains(' ') ? std::string_view{} : value.substr(value.find(' ') + 1);

			if (key == "application") report.application = value;
			else if (key == "executable") report.executable = value;
			else if (key == "build-id") report.build_id = value == "none" ? std::string{} : std::string(value);
			else if (key == "process") report.process = static_cast<uint32_t>(parse_integer(value).value_or(0));
			else if (key == "started") started = parse_integer(value).value_or(0);
			else if (key == "time") time = parse_integer(value).value_or(0);
			else if (key == "thread") report.thread = static_cast<uint32_t>(parse_integer(value).value_or(0));
			else if (key == "thread-name") report.thread_name = value;
			else if (key == "code")
			{
				report.code = static_cast<int>(parse_number(first_word).value_or(0));
				report.code_name = rest;
			}
			else if (key == "signal")
			{
				report.signal = static_cast<int>(parse_number(first_word).value_or(0));
				report.signal_name = rest;
			}
			else if (key == "address" && value.starts_with("0x"))
				report.address = static_cast<uint64_t>(parse_integer(value.substr(2), 16).value_or(0));
		}

		report.started = date_from_seconds(started);
		report.time = date_from_seconds(time);

		// The text and the work, which come first of the sections, and are the only ones read. Each is as long as it says,
		// so what is in them cannot be mistaken for the next section.
		while (const auto header = next_line())
		{
			if (!header->starts_with("-- ")) break;

			const auto space = header->find(' ', 3);
			const auto name = header->substr(3, space == std::string_view::npos ? std::string_view::npos : space - 3);
			if (name != "text" && name != "work") break;

			size_t length = 0;
			uint32_t thread = 0;

			if (name == "work")
			{
				const auto second = space == std::string_view::npos ? space : header->find(' ', space + 1);
				if (second == std::string_view::npos) break;
				thread = static_cast<uint32_t>(
					parse_integer(header->substr(space + 1, second - space - 1)).value_or(0));
				length = static_cast<size_t>(
					std::max<int64_t>(parse_integer(header->substr(second + 1)).value_or(0), 0));
			}
			else if (space != std::string_view::npos)
			{
				length = static_cast<size_t>(
					std::max<int64_t>(parse_integer(header->substr(space + 1)).value_or(0), 0));
			}

			// A report that ends in the middle of a section is cut off, and what is left of it is not what was said.
			if (length > text.size() - at) break;

			const auto content = text.substr(at, length);
			at = std::min(text.size(), at + length + 1);

			if (name == "text") report.text = content;
			else report.work.push_back({thread, std::string(content)});
		}

		report.complete = text.ends_with("\n-- end\n");
		return report;
	}

	bool remove_file(const core::file_path path, const std::string_view what)
	{
		std::error_code error;
		std::filesystem::remove(platform::to_stream_path(path), error);
		if (!error) return true;

		core::log(__FUNCTION__, std::format("cannot remove {} {}: {}", what, path.name(), error.message()));
		return false;
	}
}

size_t platform::detail::read_crash_text(char* const out)
{
	for (auto attempt = 0; attempt < 4; ++attempt)
	{
		const auto before = crash_shared.application_text.sequence.load(std::memory_order_acquire);
		if ((before & 1) != 0) continue;

		const auto length = std::min<size_t>(crash_shared.application_text.length, max_crash_report_text);
		std::memcpy(out, crash_shared.application_text.text, length);
		std::atomic_thread_fence(std::memory_order_acquire);

		if (crash_shared.application_text.sequence.load(std::memory_order_relaxed) == before) return length;
	}

	return 0;
}

void platform::detail::tidy_crash_reports(const core::folder_path folder, const std::string_view stem)
{
	std::error_code error;
	std::vector<std::string> names;

	// Listed whole before anything is renamed or removed, which a directory iterator is not to see.
	for (std::filesystem::directory_iterator entry(to_stream_path(folder), error);
	     !error && entry != std::filesystem::directory_iterator(); entry.increment(error))
	{
		auto name = utf8_name(entry->path());
		if (name.starts_with(stem) && name.substr(stem.size()).starts_with("-crash-")) names.push_back(std::move(name));
	}

	std::set<std::string> whole;
	std::set<std::string> writing;
	std::set<std::string> dumps;

	for (const auto& name : names)
	{
		if (name.ends_with(report_extension))
		{
			whole.insert(name);
		}
		else if (name.ends_with(dump_extension))
		{
			dumps.insert(name);
		}
		else if (name.ends_with(unfinished_dump_extension))
		{
			// Never finished, and never will be once its writer has been gone a minute.
			const auto path = folder.combine_file(name);
			if (const auto age = file_age_seconds(path); age && *age >= stale_part_seconds)
				remove_file(path, "the unfinished minidump");
		}
		else if (name.ends_with(unfinished_extension))
		{
			const auto adopted_name = with_extension(name, unfinished_extension, report_extension);
			const auto age = file_age_seconds(folder.combine_file(name));

			if (!age || *age < stale_part_seconds)
			{
				writing.insert(adopted_name);
				continue;
			}

			std::error_code renamed;
			std::filesystem::rename(to_stream_path(folder.combine_file(name)),
			                        to_stream_path(folder.combine_file(adopted_name)), renamed);
			core::log(__FUNCTION__,
			          renamed ? std::format("could not keep the unfinished report {}: {}", name, renamed.message())
			                  : std::format("kept the unfinished report {}", name));
			if (!renamed) whole.insert(adopted_name);
		}
	}

	while (whole.size() > max_kept_reports)
	{
		const auto& oldest = *whole.begin();
		if (remove_file(folder.combine_file(oldest), "the oldest crash report"))
			core::log(__FUNCTION__, std::format("removed the oldest crash report {}", oldest));
		whole.erase(whole.begin());
	}

	// A minidump goes with its report, and one that has none - the report was removed, or the run died before it was
	// written - is of no use to anyone. Only the newest reports keep theirs.
	std::set<std::string> kept_dumps;
	for (auto report = whole.rbegin(); report != whole.rend() && kept_dumps.size() < max_kept_dumps; ++report)
		kept_dumps.insert(with_extension(*report, report_extension, dump_extension));

	for (const auto& dump : dumps)
	{
		const auto report = with_extension(dump, dump_extension, report_extension);
		if (writing.contains(report) || kept_dumps.contains(dump)) continue;
		remove_file(folder.combine_file(dump), whole.contains(report) ? "the minidump of an older report,"
		                                                              : "the minidump of a report that is gone,");
	}
}

bool platform::crash_reporting()
{
	return detail::crash_shared.reporting.load(std::memory_order_acquire);
}

std::vector<core::file_path> platform::pending_crash_reports()
{
	const auto folder = known_path(known_folder::app_data);
	const auto stem = core::app_file_stem();
	std::vector<std::string> names;
	std::error_code error;

	for (std::filesystem::directory_iterator entry(platform::to_stream_path(folder), error);
	     !error && entry != std::filesystem::directory_iterator(); entry.increment(error))
	{
		auto name = utf8_name(entry->path());
		if (is_report_name(name, stem)) names.push_back(std::move(name));
	}

	// A folder that is not there yet has no reports.
	if (error && error != std::errc::no_such_file_or_directory)
		core::log(__FUNCTION__, std::format("cannot list {}: {}", folder.text(), error.message()));

	std::ranges::sort(names);
	std::vector<core::file_path> result;
	result.reserve(names.size());
	for (const auto& name : names) result.push_back(folder.combine_file(name));
	return result;
}

std::optional<platform::crash_report> platform::read_crash_report(const core::file_path path)
{
	std::ifstream file(to_stream_path(path), std::ios::binary | std::ios::ate);

	if (!file)
	{
		core::log(__FUNCTION__, std::format("cannot open {}", path.str()));
		return {};
	}

	const auto size = static_cast<size_t>(std::max<std::streamoff>(file.tellg(), 0));

	if (size > max_read_bytes)
	{
		core::log(__FUNCTION__, std::format("{} is too large to be a report", path.str()));
		return {};
	}

	std::string text(size, '\0');
	file.seekg(0);
	file.read(text.data(), static_cast<std::streamsize>(size));
	text.resize(static_cast<size_t>(file.gcount()));

	auto report = parse_report(text);

	if (!report)
	{
		core::log(__FUNCTION__, std::format("{} is not a report", path.str()));
		return {};
	}

	report->path = path;
	report->shareable = shareable_text(text, report->executable);

	if (const std::string_view name = path.name(); name.ends_with(report_extension))
	{
		const auto dump = path.folder().combine_file(with_extension(name, report_extension, dump_extension));
		if (exists(dump)) report->dump = dump;
	}

	return report;
}

bool platform::remove_crash_report(const core::file_path path)
{
	// A report is known by its name, wherever it was kept: the application's own are in its data folder, and it can
	// have copied one elsewhere to read it.
	const std::string_view name = path.name();
	if (!is_report_name(name, core::app_file_stem())) return false;

	remove_file(path.folder().combine_file(with_extension(name, report_extension, dump_extension)), "the minidump");
	return remove_file(path, "the crash report");
}

void platform::set_crash_report_text(std::string_view text)
{
	if (text.size() > max_crash_report_text)
	{
		// Not in the middle of a character: back to the byte that starts the one that does not fit.
		auto keep = max_crash_report_text;
		while (keep != 0 && (static_cast<unsigned char>(text[keep]) & 0xC0) == 0x80) --keep;
		text = text.substr(0, keep);
	}

	std::lock_guard lock(text_mutex);
	auto& slot = detail::crash_shared.application_text;
	const auto before = slot.sequence.load(std::memory_order_relaxed);
	slot.sequence.store(before + 1, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
	slot.length = static_cast<uint32_t>(text.size());
	std::memcpy(slot.text, text.data(), text.size());
	slot.sequence.store(before + 2, std::memory_order_release);
}

platform::crash_work_id platform::add_crash_work(const std::string_view text)
{
	if (text.empty() || text.size() > max_crash_work_text || !crash_reporting()) return 0;

	const auto thread = detail::crash_thread_id();
	const auto first = next_work_slot.fetch_add(1, std::memory_order_relaxed);

	for (size_t n = 0; n != work_slots; ++n)
	{
		const auto index = (first + n) % work_slots;
		auto& slot = detail::crash_shared.work[index];
		auto before = slot.state.load(std::memory_order_acquire);

		if ((before & 3) != detail::crash_work_free) continue;
		if (!slot.state.compare_exchange_strong(before, (before & ~3u) | detail::crash_work_writing,
		                                        std::memory_order_acq_rel))
			continue;

		slot.thread = thread;
		slot.length = static_cast<uint32_t>(text.size());
		std::memcpy(slot.text, text.data(), text.size());
		slot.state.store((before & ~3u) | detail::crash_work_live, std::memory_order_release);

		return (((before >> 2) & id_generation_mask) << id_index_bits) | static_cast<uint32_t>(index + 1);
	}

	return 0;
}

void platform::remove_crash_work(const crash_work_id id)
{
	const auto slot_number = id & ((1u << id_index_bits) - 1);
	if (slot_number == 0 || slot_number > work_slots) return;

	auto& slot = detail::crash_shared.work[slot_number - 1];
	auto before = slot.state.load(std::memory_order_acquire);

	if ((before & 3) != detail::crash_work_live || ((before >> 2) & id_generation_mask) != id >> id_index_bits) return;

	// The next work to take the slot has a generation of its own.
	slot.state.compare_exchange_strong(before, (((before >> 2) + 1) << 2) | detail::crash_work_free,
	                                   std::memory_order_acq_rel);
}

void platform::detail::keep_log_tail(std::string_view text)
{
	// Only the end of a line that is longer than the ring is kept, and the count still goes by the whole of it.
	auto position = crash_shared.log_written.load(std::memory_order_relaxed);

	if (text.size() > crash_log_tail_bytes)
	{
		position += text.size() - crash_log_tail_bytes;
		text = text.substr(text.size() - crash_log_tail_bytes);
	}

	for (size_t i = 0; i != text.size(); ++i) crash_shared.log_ring[(position + i) % crash_log_tail_bytes] = text[i];

	crash_shared.log_written.store(position + text.size(), std::memory_order_release);
}
