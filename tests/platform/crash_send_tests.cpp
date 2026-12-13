// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Sending the crash reports earlier runs left, on every platform: what a run tells its report, what becomes
// of each report, and what reaches the host - the form, the message, and the zip of the report, its minidump and the
// crashed run's log - through the seam that stands in for the network.

#include "platform/test_support.h"
#include "test.h"

#include <map>

namespace
{
	// A file of the zip, as the zip's directory has it, and its bytes as they are in the zip.
	struct zip_entry
	{
		std::string name;
		uint16_t method = 0;
		uint32_t crc = 0;
		uint32_t compressed = 0;
		uint32_t size = 0;
		std::string bytes;
	};

	// The zip's files, from its central directory: the writer leaves no comment, so the directory's end is the last 22
	// bytes.
	std::vector<zip_entry> read_zip(const core::file_path path)
	{
		const auto zip = read_test_file(path);
		const auto u16 = [&zip](const size_t at) -> uint32_t
		{
			if (at + 2 > zip.size()) return 0;
			return static_cast<uint8_t>(zip[at]) | static_cast<uint32_t>(static_cast<uint8_t>(zip[at + 1])) << 8;
		};
		const auto u32 = [&u16](const size_t at)
		{
			return u16(at) | u16(at + 2) << 16;
		};

		std::vector<zip_entry> entries;
		if (zip.size() < 22 || u32(zip.size() - 22) != 0x06054B50) return entries;

		const auto count = u16(zip.size() - 22 + 10);
		size_t at = u32(zip.size() - 22 + 16);

		for (uint32_t i = 0; i < count && u32(at) == 0x02014B50; ++i)
		{
			zip_entry e;
			e.method = static_cast<uint16_t>(u16(at + 10));
			e.crc = u32(at + 16);
			e.compressed = u32(at + 20);
			e.size = u32(at + 24);
			const auto name_length = u16(at + 28);
			e.name = zip.substr(at + 46, name_length);

			const size_t local = u32(at + 42);
			const auto data = local + 30 + u16(local + 26) + u16(local + 28);
			if (u32(local) == 0x04034B50 && data + e.compressed <= zip.size()) e.bytes = zip.substr(data, e.compressed);

			entries.push_back(std::move(e));
			at += 46 + name_length + u16(at + 30) + u16(at + 32);
		}

		return entries;
	}

	// The host, taken the place of: what it was sent, and what is in the zip it was sent.
	struct crash_host
	{
		int status = 200;
		int posts = 0;
		std::map<std::string, std::string> fields;
		std::string file_name;
		std::vector<zip_entry> entries;

		crash_host()
		{
			platform::test_crash_post = [this](const platform::web_request& request)
			{
				++posts;
				fields.clear();
				for (const auto& [name, value] : request.form_data) fields[name] = value;
				file_name = request.file_name;
				entries = request.file_path.is_empty() ? std::vector<zip_entry>{} : read_zip(request.file_path);
				return platform::web_response{.status_code = status};
			};
		}

		~crash_host() { platform::test_crash_post = nullptr; }
		crash_host(const crash_host&) = delete;
		crash_host& operator=(const crash_host&) = delete;

		const zip_entry* entry(const std::string_view ending) const
		{
			const auto found = std::ranges::find_if(entries,
			                                        [ending](const zip_entry& e) { return e.name.ends_with(ending); });
			return found == entries.end() ? nullptr : &*found;
		}
	};

	// The previous log is not what a test is about unless it says so.
	struct previous_log_override
	{
		core::file_path saved = platform::previous_log_path;

		explicit previous_log_override(const core::file_path path) { platform::previous_log_path = path; }
		~previous_log_override() { platform::previous_log_path = saved; }
		previous_log_override(const previous_log_override&) = delete;
		previous_log_override& operator=(const previous_log_override&) = delete;
	};

	const platform::crash_report_destination test_destination{.host = "crash.invalid", .product = "Tester"};
	const platform::crash_report_policy ready{.run_may_report = true, .user_allows = true, .online = true};

	// What a run that crashed leaves, as a start reads it, with the report planted where it can be removed.
	platform::crash_report report_of_a_run(const bool reports = true)
	{
		static int next = 0;
		const auto now = core::utc_now();
		const auto seconds = static_cast<int64_t>(core::date_t::intervals_per_second);

		platform::crash_report report;
		report.path = temps.next_folder("crash-send")
		                  .combine_file(std::format("{}-crash-20260101-000000-{}.txt", core::app_file_stem(), ++next));
		write_test_file(report.path, "a report, as far as sending can tell");
		report.application = "Tester";
		report.build_id = "8c7d00112233445566778899aabbccddeeff0011";
		report.started = now - 90 * seconds;
		report.time = now - 5 * seconds;
		report.signal = 11;
		report.signal_name = "SIGSEGV";
		report.code = 1;
		report.code_name = "SEGV_MAPERR";
		report.thread = 100;
		report.thread_name = "thumbnail_decode";
		report.text = platform::crash_run_text("1.2.3", "456", reports) + "\nId: 0badf00d";
		report.work = {{100, std::format("decode thumbnail source\t{}", temps.folder().combine_file("one.jpg"))},
		               {200, std::format("hash\t{}", temps.folder().combine_file("two.png"))}};
		// The standard check value: CRC-32 of these nine bytes is CBF43926.
		report.shareable = "123456789";
		report.complete = true;
		return report;
	}

	void should_say_what_a_run_tells_its_report()
	{
		const auto text = platform::crash_run_text("1.2.3", "456", true);
		assert_equal("Release: 1.2.3\nBuild: 456\nReports: yes", text, "the run's lines");
		const auto run = platform::read_crashed_run(text + "\nVersion: 1.2.3.456");
		assert_equal("1.2.3", run.release, "the release is read back");
		assert_equal("456", run.build, "and the build");
		assert_equal(true, run.reports, "and that the run reports");

		const auto silent = platform::read_crashed_run(platform::crash_run_text("3.0.0.9", {}, false));
		assert_equal(true, silent.release == "3.0.0.9" && silent.build.empty(), "a release with no build has none");
		assert_equal(false, silent.reports, "and a run that sends none says so");

		const auto none = platform::read_crashed_run("");
		assert_equal(true, none.release.empty() && none.build.empty() && none.reports,
		             "no text names no run, and is not a report that was declined");
	}

	void should_decide_what_becomes_of_a_crash_report()
	{
		using platform::crash_report_fate;
		const platform::crashed_run reporting{.release = "1.2.3", .build = "456", .reports = true};
		const platform::crashed_run silent{.release = "1.2.3", .build = "456", .reports = false};

		assert_equal(true, platform::decide_crash_report_fate(reporting, ready) == crash_report_fate::send,
		             "it is sent");
		assert_equal(true, platform::decide_crash_report_fate(silent, ready) == crash_report_fate::remove,
		             "unless the run that crashed reported nothing");

		auto declined = ready;
		declined.user_allows = false;
		assert_equal(true, platform::decide_crash_report_fate(reporting, declined) == crash_report_fate::remove,
		             "or the user has turned crash reports off, which drops it");

		auto offline = ready;
		offline.online = false;
		assert_equal(true, platform::decide_crash_report_fate(reporting, offline) == crash_report_fate::keep,
		             "or there is no network, which keeps it for a start that has");

		// A run whose settings are its own says nothing of what the user wants: the report waits for one that is theirs.
		auto borrowed = ready;
		borrowed.run_may_report = false;
		borrowed.user_allows = false;
		assert_equal(true, platform::decide_crash_report_fate(reporting, borrowed) == crash_report_fate::keep,
		             "a run that may not report keeps it for one that may, whatever its own setting says");
		assert_equal(true, platform::decide_crash_report_fate(silent, borrowed) == crash_report_fate::remove,
		             "though a report no run could send is dropped by any");
	}

	void should_send_a_report_with_its_minidump_and_the_crashed_runs_log()
	{
		auto report = report_of_a_run();
		report.dump = report.path.extension(".dmp");
		write_test_file(report.dump, "MDMP, as far as sending can tell");

		const auto log = temps.next_path(".log");
		write_test_file(log, "the log the start rotated to the previous one");
		platform::set_file_attributes(log, report.time._i - 3 * core::date_t::intervals_per_second);
		const previous_log_override previous(log);

		crash_host host;
		assert_equal(static_cast<uint64_t>(1),
		             static_cast<uint64_t>(platform::send_crash_reports({report}, ready, test_destination)),
		             "the report is sent");
		assert_equal(1, host.posts, "once");
		assert_equal("Tester CRASH report", host.fields["subject"], "under the product's subject");
		assert_equal("1.2.3", host.fields["diffractor"], "naming the release that crashed");
		assert_equal("456", host.fields["build"], "and its build");
		assert_equal("crash.zip", host.file_name, "in a zip");

		const auto& message = host.fields["message"];
		assert_equal(true, message.starts_with("Release: 1.2.3\nBuild: 456\nReports: yes\nId: 0badf00d\n"),
		             "the message carries what the run said of itself");
		assert_equal(true, message.contains("Crash: SIGSEGV (SEGV_MAPERR) at 0x0\nThread: thumbnail_decode\n"),
		             "what the crash was, on which thread");
		assert_equal(true,
		             message.contains("Running: 85 seconds\nBuild id: 8c7d00112233445566778899aabbccddeeff0011\n"),
		             "after how long, in which binary");
		assert_equal(true, message.contains("Open file .jpg in decode thumbnail source (faulting thread)\n"),
		             "the type and stage of what the faulting thread had open");
		assert_equal(true, message.contains("Open file .png in hash\n"), "and of what another had");
		assert_equal(true, !message.contains("one.jpg") && !message.contains(std::string(temps.folder().text())),
		             "but never a file's name, for the report is uploaded");

		const auto date = report.time.date();
		const auto entry = std::format("Tester-1.2.3-456-{:04}{:02}{:02}-{:02}{:02}{:02}", date.year, date.month,
		                               date.day, date.hour, date.minute, date.second);
		assert_equal(static_cast<uint64_t>(3), static_cast<uint64_t>(host.entries.size()),
		             "the zip holds the report, the log and the minidump");
		const auto* const text = host.entry(".crash.txt");
		assert_equal(true, text && text->name == entry + ".crash.txt", "the report, named for the run and the time");
		assert_equal(true, text && text->method == 0 && text->bytes == "123456789", "stored as it is shared");
		assert_equal(true, text && text->crc == 0xCBF43926u && text->size == 9, "with zip's own check of it");
		const auto* const dump = host.entry(".dmp");
		assert_equal(true, dump && dump->name == entry + ".dmp" && dump->bytes.starts_with("MDMP"),
		             "the minidump beside it, under the same name");
		const auto* const sent_log = host.entry(".log");
		assert_equal(true, sent_log && sent_log->name == std::format("{}.log", core::app_file_stem()),
		             "and the crashed run's log, under the name it had");

		assert_equal(false, platform::exists(report.path) || platform::exists(report.dump),
		             "the report and its minidump are gone once sent");
	}

	void should_leave_out_a_log_that_is_not_the_crashed_runs()
	{
		const auto log = temps.next_path(".log");
		write_test_file(log, "a later or an earlier run's log");
		const previous_log_override previous(log);
		const auto minutes = static_cast<int64_t>(60 * core::date_t::intervals_per_second);

		for (const auto& [offset, what] : {std::pair{10 * minutes, "one written after the run died is a later run's"},
		                                   std::pair{-90 * minutes, "nor is one last written before it began"}})
		{
			const auto report = report_of_a_run();
			platform::set_file_attributes(log, static_cast<uint64_t>(static_cast<int64_t>(report.time._i) + offset));
			crash_host host;
			platform::send_crash_reports({report}, ready, test_destination);
			assert_equal(true, host.posts == 1 && host.entry(".log") == nullptr, what);
		}
	}

	void should_leave_out_a_minidump_the_host_cannot_take()
	{
		const previous_log_override previous({});
		auto report = report_of_a_run();
		report.dump = report.path.extension(".dmp");
		write_test_file(report.dump, std::string(64 * 1024, 'M'));

		auto small = test_destination;
		small.max_upload_bytes = 16 * 1024;

		crash_host host;
		assert_equal(static_cast<uint64_t>(1),
		             static_cast<uint64_t>(platform::send_crash_reports({report}, ready, small)), "the report is sent");
		assert_equal(true, host.entry(".crash.txt") != nullptr && host.entry(".dmp") == nullptr,
		             "without a minidump that would take it past what the host takes");
		assert_equal(false, platform::exists(report.dump), "which goes with the report it was beside");
	}

	void should_store_or_deflate_as_the_application_compresses()
	{
		const previous_log_override previous({});
		auto report = report_of_a_run();
		report.shareable = std::string(1000, 'a');

		auto compressing = test_destination;
		compressing.deflate = [](const std::span<const uint8_t> data) -> std::optional<std::vector<uint8_t>>
		{
			if (data.size() < 100) return std::nullopt;
			return std::vector<uint8_t>{0x4B, 0x4C, 0x24, 0x0F, 0x00};
		};

		crash_host host;
		platform::send_crash_reports({report}, ready, compressing);
		const auto* const text = host.entry(".crash.txt");
		assert_equal(true, text && text->method == 8 && text->compressed == 5 && text->size == 1000,
		             "a file the compressor makes smaller is deflated, and keeps its own size");

		auto stored = report_of_a_run();
		platform::send_crash_reports({stored}, ready, compressing);
		const auto* const short_text = host.entry(".crash.txt");
		assert_equal(true, short_text && short_text->method == 0 && short_text->bytes == "123456789",
		             "and one it declines is stored");
	}

	void should_keep_drop_and_retry_as_the_host_and_the_run_decide()
	{
		const previous_log_override previous({});

		// What the host says decides whether it is tried again: not a transfer that failed, nor a host that could not,
		// nor one that timed the request out or asked for fewer.
		for (const auto& [status, sent, kept] : std::vector<std::tuple<int, size_t, bool>>{{200, 1, false},
		                                                                                   {204, 1, false},
		                                                                                   {0, 0, true},
		                                                                                   {408, 0, true},
		                                                                                   {429, 0, true},
		                                                                                   {500, 0, true},
		                                                                                   {503, 0, true},
		                                                                                   {400, 0, false},
		                                                                                   {404, 0, false}})
		{
			crash_host host;
			host.status = status;
			const auto report = report_of_a_run();
			assert_equal(static_cast<uint64_t>(sent),
			             static_cast<uint64_t>(platform::send_crash_reports({report}, ready, test_destination)),
			             std::format("status {} is sent or not", status));
			assert_equal(1, host.posts, "the host was asked", std::to_string(status));
			assert_equal(kept, platform::exists(report.path), std::format("status {} keeps the report or not", status));
		}

		// The newest goes first, and once the host has not taken one those still to go wait for the next start: a host
		// that asks for fewer, or cannot be reached, would answer them no differently.
		const auto hour = 3600 * static_cast<int64_t>(core::date_t::intervals_per_second);
		for (const auto status : {0, 429, 503})
		{
			auto oldest = report_of_a_run();
			oldest.time = oldest.time - 2 * hour;
			auto middle = report_of_a_run();
			middle.time = middle.time - hour;
			const auto newest = report_of_a_run();

			crash_host host;
			platform::test_crash_post = [&host, status](const platform::web_request&)
			{
				return platform::web_response{.status_code = ++host.posts == 1 ? 200 : status};
			};

			assert_equal(static_cast<uint64_t>(1),
			             static_cast<uint64_t>(
							 platform::send_crash_reports({oldest, middle, newest}, ready, test_destination)),
			             "the newest is sent", std::to_string(status));
			assert_equal(false, platform::exists(newest.path), "and removed", std::to_string(status));
			assert_equal(2, host.posts, "the host is asked no more once it has not taken one", std::to_string(status));
			assert_equal(true, platform::exists(middle.path) && platform::exists(oldest.path),
			             "and what it did not take, and what was still to go, is kept", std::to_string(status));
		}

		auto declined = ready;
		declined.user_allows = false;
		auto offline = ready;
		offline.online = false;

		struct how
		{
			std::string_view what;
			platform::crash_report_policy policy;
			bool reports;
			bool kept;
		};

		for (const auto& [what, policy, reports, kept] :
		     {how{"the user turned crash reports off", declined, true, false},
		      how{"the run that crashed reported nothing", ready, false, false},
		      how{"there is no network", offline, true, true}})
		{
			crash_host host;
			const auto report = report_of_a_run(reports);
			assert_equal(static_cast<uint64_t>(0),
			             static_cast<uint64_t>(platform::send_crash_reports({report}, policy, test_destination)),
			             "nothing is sent", what);
			assert_equal(0, host.posts, "the network is not asked", what);
			assert_equal(kept, platform::exists(report.path), "and the report is kept or dropped as it should be",
			             what);
		}
	}

	// Two instances started together find the same reports: the one dealing with them has them to itself, and one it
	// has dealt with is not sent again by the other.
	void should_leave_reports_to_the_instance_dealing_with_them()
	{
		const previous_log_override previous({});
		const auto report = report_of_a_run();
		crash_host host;

		{
			const auto other = platform::try_lock_instance(std::format("{}.crash-reports", core::app_file_stem()));
			assert_equal(true, other.lock != nullptr, "another instance deals with the reports", other.error);
			assert_equal(static_cast<uint64_t>(0),
			             static_cast<uint64_t>(platform::send_crash_reports({report}, ready, test_destination)),
			             "nothing is sent meanwhile");
			assert_equal(0, host.posts, "the host is not asked");
			assert_equal(true, platform::exists(report.path), "and the report is left to it");
		}

		// As the other instance would, once it had sent it.
		assert_equal(true, platform::remove_crash_report(report.path), "the other instance sends it");
		assert_equal(static_cast<uint64_t>(0),
		             static_cast<uint64_t>(platform::send_crash_reports({report}, ready, test_destination)),
		             "and a report read before then is not sent again");
		assert_equal(0, host.posts, "the host is not asked for it");
	}
}

void register_crash_send_tests(test_registry& tests)
{
	tests.add("Should say what a run tells its report", should_say_what_a_run_tells_its_report);
	tests.add("Should decide what becomes of a crash report", should_decide_what_becomes_of_a_crash_report);
	tests.add("Should send a report with its minidump and the crashed run's log",
	          should_send_a_report_with_its_minidump_and_the_crashed_runs_log);
	tests.add("Should leave out a log that is not the crashed run's",
	          should_leave_out_a_log_that_is_not_the_crashed_runs);
	tests.add("Should leave out a minidump the host cannot take", should_leave_out_a_minidump_the_host_cannot_take);
	tests.add("Should store or deflate as the application compresses",
	          should_store_or_deflate_as_the_application_compresses);
	tests.add("Should keep, drop and retry as the host and the run decide",
	          should_keep_drop_and_retry_as_the_host_and_the_run_decide);
	tests.add("Should leave reports to the instance dealing with them",
	          should_leave_reports_to_the_instance_dealing_with_them);
}
