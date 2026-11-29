// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The child process whose output arrives a line at a time on the UI thread, read from the binary streams each
// backend's process_spawn gives on a thread for each.

#include "libdesktop/platform.h"
#include "crash_internal.h"
#include "process_internal.h"

#include <array>
#include <atomic>
#include <thread>

namespace
{
	class line_child_process final : public platform::child_process
	{
		platform::process_ptr _process;
		platform::child_process_callbacks _callbacks;
		std::shared_ptr<std::atomic_bool> _cancelled = std::make_shared<std::atomic_bool>(false);
		std::atomic_int _streams_left{2};
		std::thread _stdout;
		std::thread _stderr;

		void read_lines(const bool error_stream)
		{
			platform::detail::use_crash_stack();
			platform::line_splitter splitter;
			std::array<char, 4096> buffer{};
			const auto emit = [this, error_stream](const std::string_view line)
			{
				const auto state = _cancelled;
				const auto callback = error_stream ? _callbacks.on_stderr_line : _callbacks.on_stdout_line;
				if (!callback) return;
				platform::run_ui([state, callback, line = std::string(line)]
				{
					if (!state->load()) callback(line);
				});
			};
			for (;;)
			{
				const auto read = platform::detail::read_child_output(_process, error_stream, buffer.data(),
				                                                      buffer.size());
				if (!read) break;
				splitter.feed(std::string_view(buffer.data(), read), emit);
			}
			splitter.flush(emit);
			if (_streams_left.fetch_sub(1) == 1)
			{
				while (platform::process_alive(_process) && !_cancelled->load())
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
				const auto callback = _callbacks.on_exit;
				const auto state = _cancelled;
				if (callback)
				{
					const auto exit_code = platform::detail::process_exit_code(_process);
					const auto completed = [state, callback, exit_code]
					{
						if (!state->load()) callback(exit_code);
					};
					// Unlike a line of output, losing the exit notification leaves the command running in the UI.
					while (!state->load() && !platform::run_ui(completed))
					{
						if (platform::is_closing()) break;
						std::this_thread::sleep_for(std::chrono::milliseconds(20));
					}
				}
			}
		}

	public:
		line_child_process(platform::process_ptr process, platform::child_process_callbacks callbacks) :
			_process(std::move(process)), _callbacks(std::move(callbacks))
		{
			_stdout = std::thread([this] { read_lines(false); });
			_stderr = std::thread([this] { read_lines(true); });
		}

		~line_child_process() override
		{
			_cancelled->store(true);
			platform::process_terminate(_process);
			platform::process_close_input(_process);
			if (_stdout.joinable()) _stdout.join();
			if (_stderr.joinable()) _stderr.join();
		}

		bool write_line(const std::string_view text) override
		{
			if (text.find_first_of("\r\n") != std::string_view::npos) return false;
			std::string line(text);
			line.push_back('\n');
			return platform::process_write(_process, line);
		}

		void close_input() override { platform::process_close_input(_process); }
		void terminate() override { platform::process_terminate(_process); }
		bool is_running() const override { return platform::process_alive(_process); }
	};
}

platform::child_process_ptr platform::spawn_child_process(const core::file_path& exe,
                                                          const std::span<const std::string> args,
                                                          const core::file_path& working_dir,
                                                          child_process_callbacks callbacks)
{
	if (exe.is_empty()) return nullptr;
	process_options options;
	options.exe = exe.str();
	options.cwd = working_dir.str();
	options.args.assign(args.begin(), args.end());
	auto process = process_spawn(options);
	return process ? std::make_unique<line_child_process>(std::move(process), std::move(callbacks)) : nullptr;
}
