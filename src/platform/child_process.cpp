// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The child process whose output arrives a line at a time on the UI thread, read from the binary streams each
// backend's process_spawn gives on a thread for each.

#include "libdesktop/platform.h"
#include "process_internal.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace
{
	class line_child_process final : public platform::child_process
	{
		struct pump_state
		{
			platform::process_ptr process;
			platform::child_process_callbacks callbacks;
			std::atomic_bool cancelled{false};
			std::mutex done_mutex;
			std::condition_variable done_cv;
			bool finished = false;
		};

		std::shared_ptr<pump_state> _state;

		static void run_pump(const std::shared_ptr<pump_state>& state)
		{
			platform::line_splitter stdout_splitter;
			platform::line_splitter stderr_splitter;

			const auto emit = [&state](const bool error_stream, const std::string_view line)
			{
				const auto& callback = error_stream ? state->callbacks.on_stderr_line : state->callbacks.on_stdout_line;
				if (!callback) return;
				platform::run_ui([state, callback, line = std::string(line)]
				{
					if (!state->cancelled.load()) callback(line);
				});
			};

			platform::detail::pump_child_output(state->process,
			                                    [&](const bool error_stream, const std::string_view chunk)
			{
				auto& splitter = error_stream ? stderr_splitter : stdout_splitter;
				splitter.feed(chunk, [&](const std::string_view line) { emit(error_stream, line); });
			}, state->cancelled);

			stdout_splitter.flush([&](const std::string_view line) { emit(false, line); });
			stderr_splitter.flush([&](const std::string_view line) { emit(true, line); });

			while (platform::process_alive(state->process) && !state->cancelled.load())
				std::this_thread::sleep_for(std::chrono::milliseconds(10));

			if (const auto callback = state->callbacks.on_exit)
			{
				const auto exit_code = platform::detail::process_exit_code(state->process);
				const auto completed = [state, callback, exit_code]
				{
					if (!state->cancelled.load()) callback(exit_code);
				};
				// Unlike a line of output, losing the exit notification leaves the command running in the UI.
				while (!state->cancelled.load() && !platform::run_ui(completed))
				{
					if (platform::is_closing()) break;
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
				}
			}
		}

		// Marks the pump finished when destroyed, so even if the task pool discards the queued pump during shutdown
		// without running it, ~line_child_process never waits forever.
		struct pump_completion
		{
			std::shared_ptr<pump_state> state;

			explicit pump_completion(std::shared_ptr<pump_state> s) noexcept : state(std::move(s)) {}
			pump_completion(const pump_completion&) = delete;
			pump_completion& operator=(const pump_completion&) = delete;
			pump_completion(pump_completion&&) = delete;
			pump_completion& operator=(pump_completion&&) = delete;

			~pump_completion()
			{
				if (!state) return;
				{
					std::scoped_lock lock(state->done_mutex);
					state->finished = true;
				}
				state->done_cv.notify_all();
			}
		};

	public:
		line_child_process(platform::process_ptr process, platform::child_process_callbacks callbacks) :
			_state(std::make_shared<pump_state>())
		{
			_state->process = std::move(process);
			_state->callbacks = std::move(callbacks);

			auto completion = std::make_shared<pump_completion>(_state);
			(void)platform::run_async([completion = std::move(completion)] { run_pump(completion->state); },
			                          platform::task_priority::normal);
		}

		~line_child_process() override
		{
			_state->cancelled.store(true);
			platform::process_terminate(_state->process);
			platform::process_close_input(_state->process);
			std::unique_lock lock(_state->done_mutex);
			_state->done_cv.wait(lock, [this] { return _state->finished; });
		}

		bool write_line(const std::string_view text) override
		{
			if (text.find_first_of("\r\n") != std::string_view::npos) return false;
			std::string line(text);
			line.push_back('\n');
			return platform::process_write(_state->process, line);
		}

		void close_input() override { platform::process_close_input(_state->process); }
		void terminate() override { platform::process_terminate(_state->process); }
		bool is_running() const override { return platform::process_alive(_state->process); }
	};
}

platform::child_process_ptr platform::spawn_child_process(const core::file_path& exe,
                                                          const std::span<const std::string> args,
                                                          const core::file_path& working_dir,
                                                          child_process_callbacks callbacks,
                                                          const std::span<const std::string> env)
{
	if (exe.is_empty()) return nullptr;
	process_options options;
	options.exe = exe.str();
	options.cwd = working_dir.str();
	options.args.assign(args.begin(), args.end());
	options.env.assign(env.begin(), env.end());
	auto process = process_spawn(options);
	return process ? std::make_unique<line_child_process>(std::move(process), std::move(callbacks)) : nullptr;
}
