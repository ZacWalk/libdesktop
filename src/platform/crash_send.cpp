// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Sending the crash reports earlier runs left: what a run says of itself, what becomes of each report, the
// message the host is told, the zip of the report, its minidump and the crashed run's log - stored, or deflated by the
// application's compressor - and the post. include/libdesktop/platform/crash_send.h is the contract.

#include "libdesktop/platform.h"
#include "libdesktop/platform/crash_send.h"

#include <algorithm>
#include <array>
#include <functional>
#include <tuple>

std::function<platform::web_response(const platform::web_request&)> platform::test_crash_post;

namespace
{
	// What the crashed run's log may be off by from the report's times: they are whole seconds, and the log goes on
	// being written while a crash is reported, for twenty seconds at most on Windows.
	constexpr int64_t log_slack_before = 5 * static_cast<int64_t>(core::date_t::intervals_per_second);
	constexpr int64_t log_slack_after = 25 * static_cast<int64_t>(core::date_t::intervals_per_second);

	constexpr std::string_view report_entry_extension = ".crash.txt";
	constexpr std::string_view dump_entry_extension = ".dmp";

	std::string_view or_unknown(const std::string_view text)
	{
		return text.empty() ? "unknown" : text;
	}

	// What a piece of work is and the file it has open, as add_crash_work's convention has them: a tab between.
	std::pair<std::string_view, std::string_view> split_work(const std::string_view text)
	{
		const auto tab = text.find('\t');
		if (tab == std::string_view::npos) return {text, {}};
		return {text.substr(0, tab), text.substr(tab + 1)};
	}

	// Where the crashed run's log is, when it is the file this start rotated to the previous log and nothing has
	// rotated it since. A run that started and ended between the crash and now would have written the file after the
	// crash; one that started after the crashed run began, and wrote it, would be the crashed run's own.
	std::optional<core::file_path> log_of_crashed_run(const platform::crash_report& report)
	{
		const auto path = platform::previous_log_path;
		if (path.is_empty() || !platform::exists(path) || report.started._i == 0 || report.time._i == 0) return {};

		const auto modified = static_cast<int64_t>(platform::file_attributes(path).modified);
		if (modified < static_cast<int64_t>(report.started._i) - log_slack_before ||
		    modified > static_cast<int64_t>(report.time._i) + log_slack_after)
			return {};

		return path;
	}

	// What the host is told: the run's own lines, then what the report knows of the crash.
	std::string crash_message(const platform::crash_report& report)
	{
		auto message = report.text;
		if (!message.empty() && message.back() != '\n') message += '\n';

		message += std::format("Crash: {}", or_unknown(report.signal_name));
		if (!report.code_name.empty()) message += std::format(" ({})", report.code_name);
		if (report.code > 0) message += std::format(" at 0x{:x}", report.address);
		message += '\n';
		message += std::format("Thread: {}\n", report.thread_name.empty() ? "unnamed" : report.thread_name);

		if (report.started._i != 0 && report.time._i >= report.started._i)
		{
			message += std::format("Running: {} seconds\n",
			                       (report.time._i - report.started._i) / core::date_t::intervals_per_second);
		}

		message += std::format("Build id: {}\n", report.build_id.empty() ? "none" : report.build_id);
		message += "Reported: by the start after the crash\n";

		// By type and stage, never by name, for the report is uploaded.
		for (const auto& item : report.work)
		{
			const auto [context, path] = split_work(item.text);
			const auto type = core::is_path(path) ? core::file_path(path).extension() : std::string_view{};
			message += std::format("Open file {} in {}{}\n", type, context,
			                       item.thread == report.thread ? " (faulting thread)" : "");
		}

		return message;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// The zip
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// CRC-32 as zip computes it: IEEE 802.3's, reflected.
	uint32_t zip_crc32(const std::span<const uint8_t> data)
	{
		static constexpr auto table = []
		{
			std::array<uint32_t, 256> result{};
			for (uint32_t i = 0; i < 256; ++i)
			{
				auto c = i;
				for (auto bit = 0; bit < 8; ++bit) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
				result[i] = c;
			}
			return result;
		}();

		auto crc = 0xFFFFFFFFu;
		for (const auto byte : data) crc = table[(crc ^ byte) & 0xFF] ^ (crc >> 8);
		return crc ^ 0xFFFFFFFFu;
	}

	// A file's time as zip keeps it: local time in two-second steps, from 1980.
	std::pair<uint16_t, uint16_t> dos_time_and_date(const core::date_t modified)
	{
		auto when = platform::utc_to_local(modified).date();
		if (when.year < 1980) when = {1980, 1, 1, 0, 0, 0};
		if (when.year > 2107) when = {2107, 12, 31, 23, 59, 58};
		const auto time = static_cast<uint16_t>((when.hour << 11) | (when.minute << 5) | (when.second / 2));
		const auto date = static_cast<uint16_t>(((when.year - 1980) << 9) | (when.month << 5) | when.day);
		return {time, date};
	}

	// A zip made in memory, a file at a time, each stored or deflated, whichever is smaller. No file of a crash report
	// comes near the 4 GiB a plain zip holds: the host takes far less.
	class zip_builder
	{
		struct entry
		{
			std::string name;
			uint32_t crc = 0;
			uint32_t compressed = 0;
			uint32_t size = 0;
			uint16_t method = 0;
			uint16_t time = 0;
			uint16_t date = 0;
			uint32_t offset = 0;
		};

		const platform::crash_report_destination& _to;
		std::vector<uint8_t> _bytes;
		std::vector<entry> _entries;

		void put16(const uint32_t value)
		{
			_bytes.push_back(static_cast<uint8_t>(value));
			_bytes.push_back(static_cast<uint8_t>(value >> 8));
		}

		void put32(const uint32_t value)
		{
			put16(value & 0xFFFF);
			put16(value >> 16);
		}

		void put(const std::span<const uint8_t> data) { _bytes.insert(_bytes.end(), data.begin(), data.end()); }

		void put(const std::string_view text)
		{
			put(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
		}

	public:
		explicit zip_builder(const platform::crash_report_destination& to) : _to(to) {}

		// What the zip would be with nothing more added.
		size_t size() const
		{
			size_t central = 22;
			for (const auto& e : _entries) central += 46 + e.name.size();
			return _bytes.size() + central;
		}

		bool add(const std::string_view name, const std::span<const uint8_t> data, const core::date_t modified)
		{
			if (data.size() >= UINT32_MAX || _bytes.size() >= UINT32_MAX) return false;

			entry e;
			e.name = name;
			e.crc = zip_crc32(data);
			e.size = static_cast<uint32_t>(data.size());
			e.offset = static_cast<uint32_t>(_bytes.size());
			std::tie(e.time, e.date) = dos_time_and_date(modified);

			std::optional<std::vector<uint8_t>> deflated;
			if (_to.deflate && !data.empty()) deflated = _to.deflate(data);
			const auto use_deflate = deflated && deflated->size() < data.size();
			const auto stored = use_deflate ? std::span<const uint8_t>(*deflated) : data;
			e.method = use_deflate ? 8 : 0;
			e.compressed = static_cast<uint32_t>(stored.size());

			put32(0x04034B50);
			put16(20);
			put16(0x0800); // UTF-8 names
			put16(e.method);
			put16(e.time);
			put16(e.date);
			put32(e.crc);
			put32(e.compressed);
			put32(e.size);
			put16(static_cast<uint32_t>(e.name.size()));
			put16(0);
			put(e.name);
			put(stored);

			_entries.push_back(std::move(e));
			return true;
		}

		bool add(const std::string_view name, const core::file_path path)
		{
			const auto data = platform::blob_from_file(path);
			if (data.empty() && !platform::exists(path)) return false;
			return add(name, std::span(data.data(), data.size()),
			           core::date_t(platform::file_attributes(path).modified));
		}

		// Takes the last file added back out.
		void remove_last()
		{
			if (_entries.empty()) return;
			_bytes.resize(_entries.back().offset);
			_entries.pop_back();
		}

		std::vector<uint8_t> finish()
		{
			const auto directory = static_cast<uint32_t>(_bytes.size());

			for (const auto& e : _entries)
			{
				put32(0x02014B50);
				put16(20);
				put16(20);
				put16(0x0800);
				put16(e.method);
				put16(e.time);
				put16(e.date);
				put32(e.crc);
				put32(e.compressed);
				put32(e.size);
				put16(static_cast<uint32_t>(e.name.size()));
				put16(0);
				put16(0);
				put16(0);
				put16(0);
				put32(0);
				put32(e.offset);
				put(e.name);
			}

			const auto directory_size = static_cast<uint32_t>(_bytes.size()) - directory;
			put32(0x06054B50);
			put16(0);
			put16(0);
			put16(static_cast<uint32_t>(_entries.size()));
			put16(static_cast<uint32_t>(_entries.size()));
			put32(directory_size);
			put32(directory);
			put16(0);
			return std::move(_bytes);
		}
	};

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// The post
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// Posts one report: the report as a person reads it, the minidump beside it where Windows wrote one, and the crashed
	// run's log. Answers the status the host gave, or 0 where nothing reached it.
	int post_report(const platform::crash_report& report, const platform::crashed_run& run,
	                const platform::crash_report_destination& to)
	{
		const auto release = or_unknown(run.release);
		const auto date = report.time.date();
		const auto entry = std::format("{}-{}{}{}-{:04}{:02}{:02}-{:02}{:02}{:02}", to.product, release,
		                               run.build.empty() ? "" : "-", run.build, date.year, date.month, date.day,
		                               date.hour, date.minute, date.second);

		zip_builder zip(to);
		const std::string_view text = report.shareable;
		zip.add(entry + std::string(report_entry_extension),
		        std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()), report.time);

		// The crashed run's own log goes with it. The run before it is kept nowhere once this one has started: this
		// run's log has taken the name, and the crashed run's is its previous.
		if (const auto log = log_of_crashed_run(report)) zip.add(std::format("{}.log", core::app_file_stem()), *log);
		else core::log(__FUNCTION__, "the log of the crashed run is gone, so it is not sent");

		// The process's memory, which places the crash where the report's addresses alone do not: last, so a host that
		// takes less still gets the rest.
		if (!report.dump.is_empty() && platform::exists(report.dump))
		{
			if (!zip.add(entry + std::string(dump_entry_extension), report.dump) || zip.size() > to.max_upload_bytes)
			{
				zip.remove_last();
				core::log(__FUNCTION__, "the minidump is too large to send, so the report goes without it");
			}
		}

		// Written for the post, and gone when it is made.
		const auto zip_path = platform::temp_file(".zip");
		const core::scope_exit remove_zip([&zip_path]
		{
			if (platform::exists(zip_path)) platform::delete_file(zip_path);
		});

		const auto bytes = zip.finish();
		const auto has_zip = platform::blob_save_to_file({bytes.data(), bytes.size()}, zip_path);
		if (!has_zip) core::log(__FUNCTION__, "the report could not be written to be sent");

		platform::web_request req;
		req.verb = platform::web_request_verb::post;
		req.path = "/crash";
		req.form_data.emplace_back("message", crash_message(report));
		req.form_data.emplace_back("version", platform::OS());
		req.form_data.emplace_back("diffractor", std::string(release));
		req.form_data.emplace_back("build", std::string(or_unknown(run.build)));
		req.form_data.emplace_back("subject", std::format("{} CRASH report", to.product));
		req.form_data.emplace_back("submit", "Send Report");

		// The message still says what crashed where there is no zip to carry the rest.
		if (has_zip)
		{
			req.file_form_data_name = "ff";
			req.file_name = "crash.zip";
			req.file_path = zip_path;
		}

		if (platform::test_crash_post) return platform::test_crash_post(req).status_code;

		const auto host = platform::connect_to_host(to.host);
		return host ? platform::send_request(host, req).status_code : 0;
	}
}

std::string platform::crash_run_text(const std::string_view release, const std::string_view build, const bool reports)
{
	auto text = std::format("Release: {}\n", release);
	if (!build.empty()) text += std::format("Build: {}\n", build);
	text += std::format("Reports: {}", reports ? "yes" : "no");
	return text;
}

platform::crashed_run platform::read_crashed_run(const std::string_view text)
{
	crashed_run run;

	for (size_t at = 0; at < text.size();)
	{
		const auto end = text.find('\n', at);
		const auto line = text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
		at = end == std::string_view::npos ? text.size() : end + 1;

		const auto colon = line.find(": ");
		if (colon == std::string_view::npos) continue;

		const auto key = line.substr(0, colon);
		const auto value = line.substr(colon + 2);

		if (key == "Release") run.release = value;
		else if (key == "Build") run.build = value;
		else if (key == "Reports") run.reports = value != "no";
	}

	return run;
}

platform::crash_report_fate platform::decide_crash_report_fate(const crashed_run& run,
                                                               const crash_report_policy& policy)
{
	// The run that crashed was not to report - a profile of its own, or a session that was not to reach the network.
	if (!run.reports) return crash_report_fate::remove;

	// Said by this run, not by the user's choice: the settings of such a run are its own and say nothing of them.
	if (!policy.run_may_report) return crash_report_fate::keep;

	if (!policy.user_allows) return crash_report_fate::remove;
	return policy.online ? crash_report_fate::send : crash_report_fate::keep;
}

std::vector<platform::crash_report> platform::read_pending_crash_reports()
{
	std::vector<crash_report> reports;

	for (const auto& path : pending_crash_reports())
	{
		if (auto report = read_crash_report(path))
		{
			reports.push_back(std::move(*report));
			continue;
		}

		remove_crash_report(path);
	}

	return reports;
}

size_t platform::send_crash_reports(const std::vector<crash_report>& reports, const crash_report_policy& policy,
                                    const crash_report_destination& to)
{
	size_t sent = 0;

	// One instance at a time: two started together would each find the same reports, and send each twice. Where the
	// lock cannot be had for some other reason, the reports are dealt with all the same.
	const auto dealing = try_lock_instance(std::format("{}.crash-reports", core::app_file_stem()));
	if (dealing.already_running)
	{
		core::log(__FUNCTION__, "another instance is dealing with the crash reports, so they are left to it");
		return 0;
	}

	// The newest first: the crash a user has just had matters most, and a host that takes only so many takes it.
	std::vector<const crash_report*> newest_first;
	newest_first.reserve(reports.size());
	for (const auto& report : reports) newest_first.push_back(&report);
	std::ranges::stable_sort(newest_first, std::ranges::greater{}, [](const crash_report* r) { return r->time._i; });

	// Once the host has not taken one, those still to go wait for the next start: a host that cannot be reached, or
	// asks for fewer, would answer them no differently, and each would wait out the network's timeouts first.
	bool host_unavailable = false;

	for (const auto* const report : newest_first)
	{
		const std::string_view name = report->path.name().sv();

		// Read before an instance that has since let go of the lock dealt with it.
		if (!exists(report->path))
		{
			core::log(__FUNCTION__, std::format("crash report {} has been dealt with already", name));
			continue;
		}

		const auto run = read_crashed_run(report->text);

		switch (decide_crash_report_fate(run, policy))
		{
		case crash_report_fate::keep:
			core::log(__FUNCTION__, std::format("crash report {} is kept for a run that can send it", name));
			break;

		case crash_report_fate::remove:
			core::log(__FUNCTION__,
			          std::format("crash report {} is not sent: {}", name,
			                      run.reports ? "the user has turned crash reports off" : "the run reported none"));
			remove_crash_report(report->path);
			break;

		case crash_report_fate::send:
		{
			if (host_unavailable)
			{
				core::log(__FUNCTION__, std::format("crash report {} is kept for the next start", name));
				break;
			}

			const auto status = post_report(*report, run, to);

			// A host that answered has had its say, and a request it refused is no better the next time - but one that
			// timed the request out (408) or asked for fewer (429) would take it later. What did not reach the host, or
			// what it could not take, goes again at the next start.
			const auto later = status == 408 || status == 429;
			if (status >= 200 && status < 500 && !later)
			{
				const auto accepted = status < 300;
				core::log(__FUNCTION__,
				          std::format("crash report {} was {} ({})", name, accepted ? "sent" : "refused", status));
				remove_crash_report(report->path);
				if (accepted) ++sent;
			}
			else
			{
				core::log(__FUNCTION__, std::format("crash report {} was not taken ({}), so it is kept", name, status));
				host_unavailable = true;
			}

			break;
		}
		}
	}

	return sent;
}
