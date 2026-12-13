// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A tiny executable smoke-check for libdesktop_add_app(), embedded resources, the UI task
// queue of an application platform::run started, its idle work while input arrives without pause, the work the
// UI thread handles while it waits on an event, the folders its event loop watches, and on Linux the audio output an
// application still holds when that loop ends, the report platform::run leaves when its application crashes and what
// an X server's refusal of a message to a closed window leaves of the process; and the agent session it serves on
// stdin and stdout, checked over real pipes by a copy of itself - which opens no other program until its application
// allows it.

#include "libdesktop/platform.h"
#include "libdesktop/core/mcp.h"
#ifdef __linux__
#include "platform/linux/x11_guard_check.h"
#endif

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <format>
#include <mutex>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <spawn.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace
{
	// A console mode whose worker queues UI work and runs it itself while the UI thread waits for the
	// worker, as a test suite run from a console mode does.
	class ui_pump_check final : public platform::app
	{
	public:
		bool parse_command_line(std::string_view) override { return true; }

		int run_console_mode() override
		{
			auto delivered = false;
			std::thread worker([&delivered]
			{
				platform::run_ui([&delivered] { delivered = true; });
				platform::pump_ui_tasks(std::chrono::milliseconds(1000));
			});
			worker.join();
			platform::write_stdout(delivered ? "UI task pump: 1 check, 0 failed\n"
			                                 : "UI task pump: 1 check, 1 failed\n");
			return delivered ? 0 : 1;
		}

		bool init(std::string_view) override { return false; }
		void crash(const platform::crash_info&) override {}
		void save_recovery_state() override {}
	};

	// Input that keeps arriving - here a UI task queueing itself again each time it runs, as a drag keeps posting
	// moves - must not hold the event loop on messages: the application's idle work, which runs what it queued for
	// the UI thread, still runs while the gesture lasts rather than once it ends.
	class busy_input_check final : public platform::app
	{
		std::atomic_bool _flooding = true;
		std::atomic_bool _timed_out = false;
		int _idle_during_flood = 0;
		std::thread _watchdog;

		void flood()
		{
			if (_flooding) platform::run_ui([this] { flood(); });
		}

		void finish(const bool passed)
		{
			_flooding = false;
			platform::write_stdout(passed ? "Busy input: 1 check, 0 failed\n" : "Busy input: 1 check, 1 failed\n");
			platform::quit(passed ? 0 : 1);
		}

	public:
		~busy_input_check() override
		{
			_flooding = false;
			if (_watchdog.joinable()) _watchdog.join();
		}

		bool init(std::string_view) override
		{
			flood();

			// A loop held on messages never comes back to say so: after five seconds the flood is stopped from
			// outside, and the idle work that then runs reports the failure.
			_watchdog = std::thread([this]
			{
				for (auto i = 0; i < 100 && _flooding; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
				if (_flooding.exchange(false)) _timed_out = true;
			});
			return true;
		}

		void idle() override
		{
			if (_timed_out.exchange(false)) finish(false);
			else if (_flooding && ++_idle_during_flood >= 3) finish(true);
		}

		void crash(const platform::crash_info&) override {}
		void save_recovery_state() override {}
	};

	// The UI thread waits on an event, as it does for a worker it has asked to finish, and what sets the event is often
	// work queued for the UI thread itself: a task, or the idle work of the application. The wait handles both, as it
	// does the window's messages, or it would run its whole timeout with them behind it.
	class ui_wait_check final : public platform::app
	{
		static constexpr uint32_t wait_ms = 3000;
		core::thread_event _task_ran{false, false};
		core::thread_event _idle_ran{false, false};
		std::atomic_bool _idle_wanted = false;
		int _ticks = 0;
		bool _finished = false;

		// Whether the wait ended on the event rather than on its timeout.
		static bool set_within_wait(core::thread_event& event)
		{
			return platform::wait_for({event}, std::chrono::milliseconds(wait_ms)).has_value();
		}

		void finish(const int failed)
		{
			if (_finished) return;
			_finished = true;
			platform::write_stdout(std::format("UI thread wait: 2 checks, {} failed\n", failed));
			platform::quit(failed == 0 ? 0 : 1);
		}

		void check()
		{
			platform::run_ui([this] { _task_ran.set(); });
			const auto task_handled = set_within_wait(_task_ran);

			_idle_wanted = true;
			platform::queue_idle();
			const auto idle_handled = set_within_wait(_idle_ran);

			finish((task_handled ? 0 : 1) + (idle_handled ? 0 : 1));
		}

	public:
		bool init(std::string_view) override
		{
			platform::set_frame_delay(std::chrono::milliseconds(50));
			platform::run_ui([this] { check(); });
			return true;
		}

		void idle() override
		{
			if (_idle_wanted.exchange(false)) _idle_ran.set();
		}

		// Ten seconds, longer than both waits together, in case the check never ran.
		void frame_tick() override
		{
			if (++_ticks >= 200) finish(2);
		}

		void crash(const platform::crash_info&) override {}
		void save_recovery_state() override {}
	};

	// Frames asked for come at the display's refresh, each asking for the next, whatever the frame delay; and the
	// application's own ticks keep their delay meanwhile rather than coming with the frames.
	class frame_request_check final : public platform::app
	{
		static constexpr int frames_wanted = 20;
		int _frames = 0;
		int _ticks = 0;
		double _started = 0.0;
		bool _finished = false;

		void ask()
		{
			const auto asked = platform::request_frame([this]
			{
				if (++_frames < frames_wanted) ask();
				else finish();
			});
			if (!asked) finish();
		}

		void finish()
		{
			if (_finished) return;
			_finished = true;
			const auto elapsed = core::now() - _started;
			// At the 100 ms delay the frames would take two seconds; at any display's refresh they take well under one.
			const auto failed = (_frames == frames_wanted && elapsed < 1.0 ? 0 : 1) +
			                    (_ticks <= static_cast<int>(elapsed * 10.0) + 2 ? 0 : 1);
			platform::write_stdout(std::format("Frame requests: 2 checks, {} failed\n", failed));
			platform::quit(failed == 0 ? 0 : 1);
		}

	public:
		bool init(std::string_view) override
		{
			platform::set_frame_delay(std::chrono::milliseconds(100));
			_started = core::now();
			ask();
			return true;
		}

		// Ten seconds, in case the frames never came.
		void frame_tick() override
		{
			if (++_ticks >= 100) finish();
		}

		void crash(const platform::crash_info&) override {}
		void save_recovery_state() override {}
	};

	// A folder watched with its subfolders reports a change two folders down as the folder it happened in,
	// and one in the folder itself as that folder, so an application showing the whole tree can tell what
	// to look at again.
	class folder_watch_check final : public platform::app
	{
		core::folder_path _root;
		core::folder_path _nested;
		bool _nested_reported = false;
		bool _root_written = false;
		bool _root_reported = false;
		bool _finished = false;
		int _ticks = 0;

		static bool write(const core::file_path path)
		{
			constexpr std::string_view text = "changed";
			return platform::blob_save_to_file({reinterpret_cast<const uint8_t*>(text.data()), text.size()}, path);
		}

		void finish()
		{
			if (_finished) return;
			_finished = true;
			platform::monitor_folders({});
			platform::delete_items({}, {_root}, false);
			const auto failed = (_nested_reported ? 0 : 1) + (_root_reported ? 0 : 1);
			platform::write_stdout(std::format("Folder watch: 2 checks, {} failed\n", failed));
			platform::quit(failed == 0 ? 0 : 1);
		}

	public:
		bool init(std::string_view) override
		{
			const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
			_root = platform::temp_folder().combine(std::format("libdesktop-folder-watch-{}", unique));
			_nested = _root.combine("a").combine("b");
			if (platform::create_folder(_nested).failed())
			{
				platform::write_stdout("Folder watch: the folders to watch could not be made\n");
				platform::quit(1);
				return false;
			}

			platform::monitor_folders({{_root, true}});
			platform::set_frame_delay(std::chrono::milliseconds(50));
			if (!write(_nested.combine_file("nested.txt"))) finish();
			return true;
		}

		void folder_changed(const core::folder_path folder) override
		{
			if (folder == _nested && !_nested_reported)
			{
				_nested_reported = true;
				_root_written = write(_root.combine_file("root.txt"));
				if (!_root_written) finish();
			}
			else if (folder == _root && _root_written)
			{
				_root_reported = true;
				finish();
			}
		}

		// Ten seconds, far longer than a notification takes.
		void frame_tick() override
		{
			if (++_ticks >= 200) finish();
		}

		void crash(const platform::crash_info&) override {}
		void save_recovery_state() override {}
	};

#ifndef _WIN32
	// Held past platform::run, as a static of the application's or a worker's would be.
	std::shared_ptr<platform::audio_output> held_output;
	bool held_output_played = false;

	// Plays to an output and ends its event loop with the output still held. The loop closes the output before SDL
	// quits, so the release of it afterwards touches nothing SDL has freed.
	class audio_shutdown_check final : public platform::app
	{
		std::vector<uint8_t> _silence;
		int _ticks = 0;
		bool _finished = false;

		void feed()
		{
			while (held_output->write({_silence.data(), _silence.size()}) == _silence.size())
			{
			}
		}

	public:
		bool init(std::string_view) override
		{
			held_output = platform::create_audio_output({});

			if (!held_output)
			{
				platform::write_stdout("Audio shutdown: no output could be made\n");
				platform::quit(1);
				return false;
			}

			const auto format = held_output->format();
			const size_t sample_bytes = format.sample_format == platform::audio_sample_format::int16 ? 2 : 4;
			_silence.resize(512 * sample_bytes * format.channels);
			feed();
			held_output->start();
			platform::set_frame_delay(std::chrono::milliseconds(50));
			return true;
		}

		// Ten seconds at most, far longer than the device takes to play its first buffer.
		void frame_tick() override
		{
			if (_finished) return;

			feed();
			held_output_played = held_output->time() > 0.05;

			if (held_output_played || ++_ticks >= 200)
			{
				_finished = true;
				platform::quit(0);
			}
		}

		void crash(const platform::crash_info&) override {}
		void save_recovery_state() override {}
	};

	// What an output the application still held when the event loop ended answers once SDL has quit.
	int check_audio_after_run(const int code)
	{
		auto checks = 0;
		auto failures = 0;
		const auto check = [&](const bool ok, const std::string_view what)
		{
			++checks;
			if (!ok)
			{
				++failures;
				platform::write_stdout(std::format("  FAIL  {}\n", what));
			}
		};

		const std::array<uint8_t, 64> frames{};
		check(code == 0, "the event loop ends");
		check(held_output_played, "the output played while the loop ran");
		check(held_output && held_output->is_device_lost(), "an output held past the loop is lost with SDL");
		check(held_output && held_output->write({frames.data(), frames.size()}) == 0, "and takes nothing more");
		check(platform::create_audio_output({}) == nullptr, "no output starts once SDL has quit");
		held_output.reset();

		platform::write_stdout(std::format("Audio shutdown: {} checks, {} failed\n", checks, failures));
		return failures == 0 ? 0 : 1;
	}

	// Faults before the window, in the application's first call, as a crash at startup does: platform::run has
	// installed its crash reporter by then, and the log has a line in it for the report to carry.
	class crash_in_run final : public platform::app
	{
	public:
		bool pre_init() override
		{
			// A crash that is only reported, with no dump for a system that collects them to take.
			const rlimit no_core{0, 0};
			::setrlimit(RLIMIT_CORE, &no_core);
#ifdef __linux__
			::prctl(PR_SET_DUMPABLE, 0);
#endif

			platform::set_crash_report_text("Version: smoke 1");
			core::log("crash smoke", "about to fault");
			volatile int* const target = reinterpret_cast<volatile int*>(static_cast<intptr_t>(std::atoi("0")));
			*target = 1;
			return true;
		}

		bool init(std::string_view) override { return false; }
	};

	// What platform::run leaves behind when its application crashes: it ends with the signal, and the report it wrote
	// carries the application's name and text, and the log's last line, which its file may not have had time to keep.
	int check_crash()
	{
		auto checks = 0;
		auto failures = 0;
		const auto check = [&](const bool ok, const std::string_view what)
		{
			++checks;
			if (!ok)
			{
				++failures;
				platform::write_stdout(std::format("  FAIL  {}\n", what));
			}
		};

		const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto home = platform::temp_folder().combine(std::format("libdesktop-crash-run-{}", unique));
		check(platform::create_folder(home).success(), "a data folder is made for the child");
		::setenv("XDG_DATA_HOME", std::string(home.text()).c_str(), 1);

		std::string exe = platform::running_app_path().str();
		std::string flag = "--crash-in-run";
		char* const argv[] = {exe.data(), flag.data(), nullptr};
		pid_t child = 0;
		check(::posix_spawn(&child, exe.c_str(), nullptr, nullptr, argv, environ) == 0, "the child starts");

		int status = 0;
		while (::waitpid(child, &status, 0) < 0 && errno == EINTR)
		{
		}

		check(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "the child is ended by the signal it faulted with");

		const auto reports = platform::pending_crash_reports();
		check(reports.size() == 1, "and leaves a report");

		if (reports.size() == 1)
		{
			const auto report = platform::read_crash_report(reports.front());
			check(report.has_value() && report->complete, "which is whole");
			check(report && report->signal == SIGSEGV, "names the signal");
			check(report && report->application == "libdesktop-platform-smoke", "and the application");
			check(report && report->text == "Version: smoke 1", "carries the text the application set");
			check(report && report->shareable.contains("about to fault"), "and the last line the log was given");
			check(platform::remove_crash_report(reports.front()), "and is removed once handled");
		}

		platform::delete_items({}, {home}, false);
		platform::write_stdout(std::format("Crash report: {} checks, {} failed\n", checks, failures));
		return failures == 0 ? 0 : 1;
	}
#endif

	// An agent session with no window: its tools say which thread they ran on, and one prints where the
	// protocol must never see it.
	class agent_serve final : public platform::app
	{
		std::shared_ptr<core::mcp::server> _server;

	public:
		agent_serve()
		{
			_server = std::make_shared<core::mcp::server>(core::mcp::server_info{.name = "smoke", .version = "1"});

			core::mcp::tool echo;
			echo.name = "echo";
			echo.description = "Says the text back, and whether it ran on the UI thread.";
			echo.input_schema = R"({"type":"object","properties":{"text":{"type":"string"}}})";
			echo.handler = [](const core::mcp::call_ptr& c)
			{
				auto result = core::mcp::tool_result::text(c->text("text"));
				result.structured = std::format(R"({{"ui_thread":{}}})", platform::is_ui_thread());
				c->finish(std::move(result));
			};
			_server->add_tool(echo);

			core::mcp::tool print;
			print.name = "print";
			print.description = "Prints to stdout, and answers from a worker.";
			print.handler = [](const core::mcp::call_ptr& c)
			{
				std::printf("stray printf\n");
				std::fflush(stdout);
				platform::write_stdout("stray write_stdout\n");
				std::thread([c] { c->finish(core::mcp::tool_result::text("printed")); }).detach();
			};
			_server->add_tool(print);

			// Starts a copy of this program that leaves a marker, through platform::run, as an application opens
			// another program: only where the session's application has allowed it.
			core::mcp::tool launch;
			launch.name = "launch";
			launch.description = "Runs a copy of this program that writes the marker, where the session may.";
			launch.input_schema =
				R"({"type":"object","properties":{"allow":{"type":"boolean"},"marker":{"type":"string"}}})";
			launch.handler = [](const core::mcp::call_ptr& c)
			{
				platform::allow_agent_to_open(c->flag("allow", false));
				const auto exe = platform::running_app_path();
				const auto ran = platform::run(exe, std::format(R"("{}" --mark "{}")", exe.str(), c->text("marker")));
				auto result = core::mcp::tool_result::text(ran ? "ran" : "not run");
				result.structured = std::format(R"({{"ran":{}}})", ran);
				c->finish(std::move(result));
			};
			_server->add_tool(launch);
		}

		bool parse_command_line(std::string_view) override { return false; }
		std::shared_ptr<core::mcp::server> agent_server() override { return _server; }
		bool init(std::string_view) override { return platform::is_agent_session(); }
		void crash(const platform::crash_info&) override {}
		void save_recovery_state() override {}
	};

	// Starts a copy of this program serving an agent session, and talks to it as a client does: every line it
	// writes to stdout must be a message, answered in turn, and closing its input must end it.
	int check_agent()
	{
		platform::process_options options;
		options.exe = platform::running_app_path().str();
		options.args = {"--serve-agent"};
		const auto child = platform::process_spawn(options);

		if (!child)
		{
			platform::write_stdout("Agent session: the server could not be started\n");
			return 1;
		}

		std::mutex mutex;
		std::condition_variable arrived;
		std::vector<std::string> lines;
		auto ended = false;

		std::thread reader([&]
		{
			platform::line_splitter splitter;
			std::array<char, 4096> buffer{};

			for (;;)
			{
				const auto read = platform::process_read(child, buffer.data(), buffer.size());
				if (read == 0) break;
				splitter.feed(std::string_view(buffer.data(), read), [&](const std::string_view line)
				{
					std::scoped_lock lock(mutex);
					lines.emplace_back(line);
					arrived.notify_all();
				});
			}

			std::scoped_lock lock(mutex);
			ended = true;
			arrived.notify_all();
		});

		auto checks = 0;
		auto failures = 0;
		const auto check = [&](const bool ok, const std::string_view what)
		{
			++checks;
			if (!ok)
			{
				++failures;
				platform::write_stdout(std::format("  FAIL  {}\n", what));
			}
		};

		// Sends a request and waits for the line that answers it.
		const auto ask = [&](const std::string_view request, const std::string_view id) -> rapidjson::Document
		{
			platform::process_write(child, std::string(request) + "\n");
			std::unique_lock lock(mutex);
			const auto answered = [&]
			{
				return ended || std::ranges::any_of(lines, [id](const std::string& l)
				{ return l.find(std::format(R"("id":{})", id)) != std::string::npos; });
			};
			arrived.wait_for(lock, std::chrono::seconds(20), answered);

			rapidjson::Document d;
			for (const auto& l : lines)
				if (l.find(std::format(R"("id":{})", id)) != std::string::npos) d.Parse(l.c_str());
			return d;
		};

		constexpr std::string_view meta =
			R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}})";

		const auto discover =
			ask(std::format(R"({{"jsonrpc":"2.0","id":1,"method":"server/discover","params":{{{}}}}})", meta), "1");
		check(discover.IsObject() && discover.HasMember("result"), "server/discover answers");

		const auto echo = ask(
			std::format(
				R"({{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{{"name":"echo","arguments":{{"text":"hi"}},{}}}}})",
				meta),
			"2");
		check(echo.IsObject() && echo.HasMember("result") && echo["result"]["structuredContent"]["ui_thread"].GetBool(),
		      "a tool's handler runs on the UI thread");

		const auto print = ask(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"print"}})", "3");
		check(print.IsObject() && print.HasMember("result"), "a tool answers from a worker");

		// A session opens no other program until its application allows it: the copy that would leave the marker is
		// not run, then is.
		const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto marker = platform::temp_folder().combine_file(std::format("libdesktop-agent-launch-{}.txt", unique));
		std::string escaped;
		for (const auto ch : marker.str())
		{
			if (ch == '\\' || ch == '"') escaped += '\\';
			escaped += ch;
		}
		const auto launch = [&](const bool allow, const std::string_view id)
		{
			return ask(
				std::format(
					R"({{"jsonrpc":"2.0","id":{},"method":"tools/call","params":{{"name":"launch","arguments":{{"allow":{},"marker":"{}"}}}}}})",
					id, allow, escaped),
				id);
		};
		const auto ran = [](const rapidjson::Document& d)
		{
			return d.IsObject() && d.HasMember("result") && d["result"]["structuredContent"]["ran"].GetBool();
		};

		const auto refused = launch(false, "4");
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		check(refused.IsObject() && refused.HasMember("result") && !ran(refused) && !platform::exists(marker),
		      "a session opens no other program until its application allows it");
		const auto allowed = launch(true, "5");
		for (auto waited = 0; waited < 200 && !platform::exists(marker); ++waited)
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		check(ran(allowed) && platform::exists(marker), "and opens one once it does");
		platform::delete_items({marker}, {}, false);

		{
			std::scoped_lock lock(mutex);

			for (const auto& l : lines)
			{
				rapidjson::Document d;
				check(!d.Parse(l.c_str()).HasParseError() && d.IsObject(),
				      std::format("stdout carries only messages: {}", l));
			}
		}

		platform::process_close_input(child);
		{
			std::unique_lock lock(mutex);
			arrived.wait_for(lock, std::chrono::seconds(20), [&] { return ended; });
			check(ended, "closing the input ends the session");
		}

		for (auto waited = 0; waited < 200 && platform::process_alive(child); ++waited)
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		check(!platform::process_alive(child), "and the process exits");

		if (platform::process_alive(child)) platform::process_terminate(child);
		reader.join();

		platform::write_stdout(std::format("Agent session: {} checks, {} failed\n", checks, failures));
		return failures == 0 ? 0 : 1;
	}

	// The platform runs a check as it runs an application, which lives on the stack for the length of the run.
	template <class App> int run_app(const int argc, char** argv)
	{
		App app;
		return platform::run(app, argc, argv);
	}
}

int main(const int argc, char** argv)
{
	if (argc == 2 && std::strcmp(argv[1], "--check-agent") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return check_agent();
	}

	if (argc == 2 && std::strcmp(argv[1], "--serve-agent") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return run_app<agent_serve>(argc, argv);
	}

	if (argc == 2 && std::strcmp(argv[1], "--check-embedded") == 0)
	{
		const auto available = !platform::embedded_resource_data("sample.css").empty();
		platform::write_stdout(available ? "Embedded resources: 1 check, 0 failed\n"
		                                 : "Embedded resources: 1 check, 1 failed\n");
		return available ? 0 : 1;
	}

	if (argc == 2 && std::strcmp(argv[1], "--check-ui-pump") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return run_app<ui_pump_check>(argc, argv);
	}

	if (argc == 2 && std::strcmp(argv[1], "--check-busy-input") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return run_app<busy_input_check>(argc, argv);
	}

	if (argc == 2 && std::strcmp(argv[1], "--check-ui-wait") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return run_app<ui_wait_check>(argc, argv);
	}

	if (argc == 2 && std::strcmp(argv[1], "--check-frames") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return run_app<frame_request_check>(argc, argv);
	}

#ifdef __linux__
	// Skipped, by the code CTest takes for that, where no X server answers.
	if (argc == 2 && std::strcmp(argv[1], "--check-x11-guard") == 0)
	{
		constexpr auto skipped = 77;
		const auto check = x11_server_reachable() ? make_x11_guard_check() : nullptr;

		if (!check)
		{
			platform::write_stdout("X11 error guard: skipped, no X server answers\n");
			return skipped;
		}

		core::set_app_name("libdesktop-platform-smoke");
		return platform::run(*check, argc, argv);
	}
#endif

	if (argc == 2 && std::strcmp(argv[1], "--check-folder-watch") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return run_app<folder_watch_check>(argc, argv);
	}

#ifndef _WIN32
	if (argc == 2 && std::strcmp(argv[1], "--check-audio") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return check_audio_after_run(run_app<audio_shutdown_check>(argc, argv));
	}

	if (argc == 2 && std::strcmp(argv[1], "--check-crash") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return check_crash();
	}

	if (argc == 2 && std::strcmp(argv[1], "--crash-in-run") == 0)
	{
		core::set_app_name("libdesktop-platform-smoke");
		return run_app<crash_in_run>(argc, argv);
	}
#endif

	// The copy the agent session's launch tool starts: it leaves its marker, and nothing else.
	if (argc == 3 && std::strcmp(argv[1], "--mark") == 0)
	{
		constexpr std::string_view text = "launched";
		return platform::blob_save_to_file({reinterpret_cast<const uint8_t*>(text.data()), text.size()},
		                                   core::file_path(argv[2]))
		           ? 0
		           : 1;
	}

	return 1;
}
