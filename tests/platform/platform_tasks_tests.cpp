// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for the pool, executors, work queues and their workers, serial executors and worker threads, waits on
// events, process argument helpers, child processes' lines, and key contracts.

#include "libdesktop/platform.h"
#include "platform/test_support.h"
#include "test.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <future>
#include <map>
#include <optional>
#include <stdexcept>
#include <thread>

using namespace std::literals;

namespace
{
	void should_run_serial_work_fifo()
	{
		auto executor = platform::create_serial_executor("test-serial");
		assert_equal(true, executor != nullptr, "executor created");
		if (!executor) return;
		assert_equal(false, executor->post({}), "empty work is refused");
		std::vector<int> order;
		for (int i = 0; i != 16; ++i)
			assert_equal(true, executor->post([&, i] { order.push_back(i); }), "work accepted");
		assert_equal(true, executor->post([] { throw std::runtime_error("expected serial task failure"); }),
		             "exception work accepted");
		executor->stop();
		assert_equal(16, static_cast<int>(order.size()), "all work drained");
		for (int i = 0; i != 16; ++i) assert_equal(i, order[static_cast<size_t>(i)], "FIFO order");
		assert_equal(false, executor->post([] {}), "stopped executor refuses work");
	}

	void should_stop_serial_work_from_its_worker()
	{
		auto executor = platform::create_serial_executor();
		assert_equal(true, executor != nullptr, "executor created");
		if (!executor) return;
		std::promise<void> release;
		const auto gate = release.get_future().share();
		bool tail_ran = false;
		assert_equal(true,
		             executor->post(
						 [&executor, gate]
		{
			gate.wait();
			executor->stop();
		}),
		             "self-stop accepted");
		assert_equal(true, executor->post([&tail_ran] { tail_ran = true; }), "tail accepted");
		release.set_value();
		executor->stop();
		assert_equal(true, tail_ran, "self-stop drains the tail");

		auto owner = std::make_shared<platform::serial_executor_ptr>(platform::create_serial_executor());
		assert_equal(true, *owner != nullptr, "owned executor created");
		if (!*owner) return;
		std::promise<void> destroy_release;
		const auto destroy_gate = destroy_release.get_future().share();
		auto destroyed_tail = std::make_shared<std::promise<void>>();
		const auto destroyed_done = destroyed_tail->get_future();
		assert_equal(true,
		             (*owner)->post(
						 [owner, destroy_gate]
		{
			destroy_gate.wait();
			owner->reset();
		}),
		             "worker destruction accepted");
		assert_equal(true, (*owner)->post([destroyed_tail] { destroyed_tail->set_value(); }),
		             "post-destruction tail accepted");
		destroy_release.set_value();
		assert_equal(true, destroyed_done.wait_for(5s) == std::future_status::ready, "worker destruction drains tail");
	}

	void should_serialize_pool_jobs_without_blocking_the_pool()
	{
		std::shared_ptr<platform::serial_executor> writer;
		{
			auto unique = platform::create_serial_executor("test-writer");
			writer = std::move(unique);
		}
		assert_equal(true, writer != nullptr, "writer created");
		if (!writer) return;
		std::promise<void> release;
		const auto gate = release.get_future().share();
		std::vector<std::future<void>> started;
		std::vector<std::future<bool>> completed;
		for (int i = 0; i != 4; ++i)
		{
			auto begin = std::make_shared<std::promise<void>>();
			auto done = std::make_shared<std::promise<bool>>();
			started.push_back(begin->get_future());
			completed.push_back(done->get_future());
			platform::run_async([writer, begin, done, gate]
			{
				begin->set_value();
				gate.wait();
				auto write_done = std::make_shared<std::promise<void>>();
				auto finished = write_done->get_future();
				const bool posted = writer->post([write_done] { write_done->set_value(); });
				done->set_value(posted && finished.wait_for(5s) == std::future_status::ready);
			});
		}
		for (auto& future : started)
			assert_equal(true, future.wait_for(5s) == std::future_status::ready, "pool workers start");
		release.set_value();
		for (auto& future : completed)
		{
			assert_equal(true, future.wait_for(10s) == std::future_status::ready, "pool job completes");
			if (future.wait_for(0ms) == std::future_status::ready)
				assert_equal(true, future.get(), "serial write completes");
		}
		writer->stop();
	}

	void should_bound_async_pool_work()
	{
		auto release = std::make_shared<std::promise<void>>();
		const auto gate = release->get_future().share();
		std::vector<std::future<void>> started;
		std::vector<std::future<void>> finished;
		for (int i = 0; i != 4; ++i)
		{
			auto begin = std::make_shared<std::promise<void>>();
			auto done = std::make_shared<std::promise<void>>();
			started.push_back(begin->get_future());
			finished.push_back(done->get_future());
			platform::run_async([begin, done, gate]
			{
				begin->set_value();
				gate.wait();
				done->set_value();
			});
		}
		for (auto& future : started)
			assert_equal(true, future.wait_for(5s) == std::future_status::ready, "all four workers start");
		auto fifth = std::make_shared<std::promise<void>>();
		auto fifth_done = fifth->get_future();
		platform::run_async([fifth] { fifth->set_value(); });
		assert_equal(true, fifth_done.wait_for(50ms) == std::future_status::timeout, "fifth task waits for a worker");
		release->set_value();
		for (auto& future : finished)
			assert_equal(true, future.wait_for(5s) == std::future_status::ready, "gated task finishes");
		assert_equal(true, fifth_done.wait_for(5s) == std::future_status::ready, "queued task finishes");
	}

	void should_run_async_work_and_pump_ui_callbacks()
	{
		constexpr int count = 4;
		std::vector<std::future<void>> completed;
		for (int i = 0; i != count; ++i)
		{
			auto promise = std::make_shared<std::promise<void>>();
			completed.push_back(promise->get_future());
			platform::run_async([promise] { promise->set_value(); });
		}
		for (auto& future : completed)
			assert_equal(true, future.wait_for(5s) == std::future_status::ready, "async task completes");

		auto ui_promise = std::make_shared<std::promise<std::thread::id>>();
		auto ui_done = ui_promise->get_future();
		platform::run_async([ui_promise]
		{ platform::run_ui([ui_promise] { ui_promise->set_value(std::this_thread::get_id()); }); });
		const auto deadline = std::chrono::steady_clock::now() + 5s;
		while (ui_done.wait_for(0ms) != std::future_status::ready && std::chrono::steady_clock::now() < deadline)
			platform::pump_ui_tasks(std::chrono::milliseconds(25));
		assert_equal(true, ui_done.wait_for(0ms) == std::future_status::ready, "UI callback is delivered");
		if (ui_done.wait_for(0ms) == std::future_status::ready)
			assert_equal(true, ui_done.get() == std::this_thread::get_id(), "UI callback runs on pump thread");
	}

	// Waits until done answers true, for five seconds at most.
	template <class Done> bool eventually(const Done done)
	{
		const auto deadline = std::chrono::steady_clock::now() + 5s;
		while (!done())
		{
			if (std::chrono::steady_clock::now() > deadline) return false;
			std::this_thread::sleep_for(1ms);
		}
		return true;
	}

	// Work handed over through an executor runs where it says: the process's on a worker, a test's inline. Neither
	// takes empty work.
	void should_run_work_where_an_executor_says()
	{
		assert_equal(false, platform::run_async({}), "the pool refuses empty work");

		const auto immediate = platform::executor::immediate();
		auto ran = 0;
		assert_equal(true, immediate.background([&ran] { ++ran; }) && immediate.foreground([&ran] { ++ran; }),
		             "an immediate executor takes work");
		assert_equal(2, ran, "and runs it at once, on the thread that hands it over");
		assert_equal(false, immediate.background({}), "though not empty work");

		const auto process = platform::executor::process();
		auto done = std::make_shared<std::promise<std::thread::id>>();
		auto ran_on = done->get_future();
		assert_equal(true, process.background([done] { done->set_value(std::this_thread::get_id()); }),
		             "the process's takes work");
		assert_equal(true, ran_on.wait_for(5s) == std::future_status::ready, "and runs it");
		if (ran_on.valid() && ran_on.wait_for(0ms) == std::future_status::ready)
			assert_equal(true, ran_on.get() != std::this_thread::get_id(), "on a worker");
	}

	// Counts what a worker's observer hears, by queue.
	class counting_observer final : public platform::work_observer
	{
	public:
		void batch_begins(const std::string_view queue, const size_t count) override
		{
			std::lock_guard lock(_mutex);
			_batches[std::string(queue)] += 1;
			_announced[std::string(queue)] += count;
		}

		void ran(const std::string_view queue, std::chrono::microseconds, std::chrono::microseconds) override
		{
			std::lock_guard lock(_mutex);
			_ran[std::string(queue)] += 1;
		}

		size_t ran(const std::string& queue)
		{
			std::lock_guard lock(_mutex);
			return _ran[queue];
		}

		size_t announced(const std::string& queue)
		{
			std::lock_guard lock(_mutex);
			return _announced[queue];
		}

	private:
		std::mutex _mutex;
		std::map<std::string, size_t> _batches;
		std::map<std::string, size_t> _announced;
		std::map<std::string, size_t> _ran;
	};

	// A worker runs the first queue's work before the second's; replace drops what waits for the newer request;
	// replace_after settles a burst once; and stopping closes the queues.
	void should_serve_queues_with_a_worker()
	{
		platform::work_queue first("first");
		platform::work_queue second("second");
		const auto observer = std::make_shared<counting_observer>();
		auto worker = platform::start_worker({&first, &second}, {.name = "test-worker", .observer = observer});
		assert_equal(true, worker != nullptr, "the worker starts");
		if (!worker) return;

		std::mutex mutex;
		std::vector<std::string> ran;
		const auto note = [&mutex, &ran](std::string what)
		{
			return [&mutex, &ran, what = std::move(what)]
			{
				std::lock_guard lock(mutex);
				ran.push_back(what);
			};
		};
		const auto seen = [&mutex, &ran]
		{
			std::lock_guard lock(mutex);
			return ran;
		};

		// The worker is held in a piece of work while more arrives, so what it does next is the queues' order.
		std::promise<void> release;
		const auto gate = release.get_future().share();
		std::atomic_bool holding = false;
		assert_equal(true,
		             first.post(
						 [gate, &holding]
		{
			holding = true;
			gate.wait();
		}),
		             "work is queued");
		assert_equal(true, eventually([&holding] { return holding.load(); }), "and taken");
		assert_equal(true, second.post(note("second")), "the second queue takes work");
		assert_equal(true, first.post(note("dropped")), "and so does the first");
		assert_equal(true, first.replace(note("newer")), "which a newer request replaces");
		release.set_value();
		assert_equal(true, eventually([&seen] { return seen().size() == 2; }), "what waited runs");
		assert_equal(true, seen() == std::vector<std::string>{"newer", "second"},
		             "the first queue's before the second's, and what was replaced not at all");

		for (auto i = 0; i < 5; ++i) first.replace_after(30ms, note(std::format("burst {}", i)));
		assert_equal(true, eventually([&seen] { return seen().size() == 3; }), "a burst settles");
		std::this_thread::sleep_for(60ms);
		assert_equal(true, seen().size() == 3 && seen().back() == "burst 4", "once, as its last request");

		assert_equal(true, observer->ran("first") == 3 && observer->ran("second") == 1,
		             "the observer hears each piece, by its queue's name");
		assert_equal(true, observer->announced("first") == 3, "and each batch, with its size");

		worker->stop();
		assert_equal(false, first.post(note("late")), "a stopped worker's queues take no more");
	}

	// Several threads share a queue, a piece each, so its pieces run side by side.
	void should_share_a_queue_between_threads()
	{
		platform::work_queue jobs("jobs");
		auto worker = platform::start_worker({&jobs}, {.name = "test-pool", .threads = 3});
		assert_equal(true, worker != nullptr, "the pool starts");
		if (!worker) return;

		std::atomic_int running = 0;
		std::atomic_int done = 0;
		std::atomic_bool together = false;

		for (auto i = 0; i < 3; ++i)
		{
			jobs.post([&running, &done, &together]
			{
				++running;
				if (eventually([&running] { return running.load() == 3; })) together = true;
				++done;
			});
		}

		assert_equal(true, eventually([&done] { return done.load() == 3; }), "every piece runs");
		assert_equal(true, together.load(), "three at once");
		worker->stop();
	}

	// A serial executor's replace drops what waits for the newer request, and a stop that drops what waits runs none
	// of it. Its thread takes what is due a batch at a time, so the gate is running before anything waits behind it.
	void should_replace_and_drop_serial_work()
	{
		auto executor = platform::create_serial_executor("test-replace");
		assert_equal(true, executor != nullptr, "executor created");
		if (!executor) return;

		std::vector<std::string> ran;
		std::promise<void> release;
		const auto gate = release.get_future().share();
		std::atomic_bool holding = false;
		executor->post([gate, &holding]
		{
			holding = true;
			gate.wait();
		});
		assert_equal(true, eventually([&holding] { return holding.load(); }), "the gate is taken");
		executor->post([&ran] { ran.emplace_back("first"); });
		executor->post([&ran] { ran.emplace_back("second"); });
		assert_equal(true, executor->replace([&ran] { ran.emplace_back("newer"); }), "a newer request replaces them");
		release.set_value();
		executor->stop();
		assert_equal(true, ran == std::vector<std::string>{"newer"}, "only the newer one runs");

		auto dropping = platform::create_serial_executor("test-drop");
		if (!dropping) return;
		std::promise<void> let_go;
		const auto held = let_go.get_future().share();
		auto dropped_ran = false;
		dropping->post([held] { held.wait(); });
		dropping->post([&dropped_ran] { dropped_ran = true; });
		std::thread releaser([&let_go]
		{
			std::this_thread::sleep_for(20ms);
			let_go.set_value();
		});
		dropping->stop(platform::pending_work::drop);
		releaser.join();
		assert_equal(false, dropped_ran, "a stop that drops what waits runs none of it");
		assert_equal(false, dropping->post([] {}), "and takes no more");
	}

	// A loop on a thread of its own waits until woken, and stop ends it and joins its thread.
	void should_run_a_loop_on_its_own_thread()
	{
		std::atomic_int wakes = 0;
		std::atomic_bool ended = false;
		auto thread = platform::start_thread("test-loop", [&wakes, &ended](platform::worker_thread& self)
		{
			while (!self.stopping())
				if (self.wait(5s)) ++wakes;
			ended = true;
		});
		assert_equal(true, thread != nullptr, "the thread starts");
		if (!thread) return;

		thread->wake();
		assert_equal(true, eventually([&wakes] { return wakes.load() == 1; }), "a wake ends its wait");
		thread->stop();
		assert_equal(true, ended.load(), "stop ends the loop and joins its thread");
		assert_equal(true, thread->stopping(), "which is stopping from then on");
	}

	// A loop that waits as the platform does - an audio output's wait_for_buffer - ends that wait on the thread's
	// wake event, which a wake or a request to stop sets and the thread's own wait clears; a request to stop does
	// not wait for the loop to end.
	void should_wake_a_platform_wait_and_stop_without_waiting()
	{
		std::atomic_int woken = 0;
		std::atomic_bool ended = false;
		auto thread = platform::start_thread("test-wake", [&woken, &ended](platform::worker_thread& self)
		{
			while (!self.stopping())
			{
				if (platform::wait_for({self.wake_event()}, 5s) && !self.stopping()) ++woken;
				self.wait(0ms);
			}
			ended = true;
		});
		assert_equal(true, thread != nullptr, "the thread starts");
		if (!thread) return;

		thread->wake();
		assert_equal(true, eventually([&woken] { return woken.load() == 1; }), "a wake ends a wait on its event");
		thread->wake();
		assert_equal(true, eventually([&woken] { return woken.load() == 2; }), "which the loop's own wait cleared");
		thread->request_stop();
		assert_equal(true, eventually([&ended] { return ended.load(); }), "a request to stop ends the loop");
		thread->stop();
	}

	// A wait for events answers which was set, or none at its timeout.
	void should_wait_for_an_event()
	{
		core::thread_event first(false, false);
		core::thread_event second(false, false);
		assert_equal(false, platform::wait_for({first, second}, 10ms).has_value(),
		             "a wait for events nobody sets times out");

		std::thread setter([&second]
		{
			std::this_thread::sleep_for(20ms);
			second.set();
		});
		const auto which = platform::wait_for({first, second}, 5s);
		setter.join();
		assert_equal(true, which == std::optional<size_t>(1), "and answers which was set");
	}
	void should_reassemble_process_lines()
	{
		platform::line_splitter splitter;
		std::vector<std::string> lines;
		const auto emit = [&lines](const std::string_view line)
		{
			lines.emplace_back(line);
		};
		splitter.feed("on", emit);
		splitter.feed("e\ntw", emit);
		splitter.feed("o\nthr", emit);
		splitter.feed("ee\n", emit);
		splitter.feed("tail", emit);
		splitter.flush(emit);
		assert_equal(4, static_cast<int>(lines.size()), "line count");
		assert_equal_strict("one", lines[0], "split records join");
		assert_equal_strict("two", lines[1], "second record joins across chunks");
		assert_equal_strict("three", lines[2], "third record joins across chunks");
		assert_equal_strict("tail", lines[3], "partial record flushes");

		lines.clear();
		platform::line_splitter crlf;
		crlf.feed("one\r\ntwo\r\n", emit);
		crlf.flush(emit);
		assert_equal(2, static_cast<int>(lines.size()), "CRLF line count");
		assert_equal_strict("one", lines[0], "CRLF first record");
		assert_equal_strict("two", lines[1], "CRLF second record");

		platform::line_splitter bounded;
		bounded.max_line_bytes = 4;
		lines.clear();
		bounded.feed("12345\nok\n", emit);
		assert_equal(1, static_cast<int>(lines.size()), "oversize line is dropped");
		assert_equal_strict("ok", lines[0], "line splitter resynchronizes");
	}

	void should_quote_process_arguments()
	{
		assert_equal_strict("simple", platform::quote_command_arg("simple"), "simple argument");
		assert_equal_strict("\"\"", platform::quote_command_arg(""), "empty argument");
		assert_equal_strict("\"a b\"", platform::quote_command_arg("a b"), "space argument");
		assert_equal_strict("\"a\\\"b\"", platform::quote_command_arg("a\"b"), "quote argument");
		assert_equal_strict("C:\\path\\file", platform::quote_command_arg("C:\\path\\file"), "plain path argument");
		assert_equal_strict("\"C:\\my path\\\\\"", platform::quote_command_arg("C:\\my path\\"),
		                    "trailing slash argument");
		assert_equal_strict("\"a\\\\\\\"b\"", platform::quote_command_arg("a\\\"b"), "slash quote argument");
		assert_equal(false, platform::has_shell_metacharacter("--safe"), "safe shell text");
		assert_equal(false, platform::has_shell_metacharacter("C:\\path\\file.txt"), "safe path text");
		assert_equal(true, platform::has_shell_metacharacter("a & b"), "shell operator");
		assert_equal(true, platform::has_shell_metacharacter("a | b"), "shell pipe");
		assert_equal(true, platform::has_shell_metacharacter("%PATH%"), "environment expansion");
		assert_equal(true, platform::has_shell_metacharacter("a > b"), "shell redirection");
		assert_equal(true, platform::has_shell_metacharacter("a\nb"), "shell newline");

		// A program's file is an .exe image on Windows, and any file elsewhere.
		const bool images = std::filesystem::path::preferred_separator == '\\';
		assert_equal_strict(images ? "paint.exe" : "paint", platform::executable_file_name("paint"),
		                    "a program's bare name names its file");
		assert_equal_strict("Paint.EXE", platform::executable_file_name("Paint.EXE"), "an image keeps its name");
		assert_equal_strict(images ? "" : "notes.txt", platform::executable_file_name("notes.txt"),
		                    "another kind of file is a program only where any file may be");
		assert_equal_strict("", platform::executable_file_name(""), "and no name is no file");
	}

#ifdef __linux__
	void should_cancel_reads_with_inherited_pipes()
	{
		platform::process_options options;
		options.exe = "/bin/sh";
		options.args = {"-c", "sleep 4 & printf R"};
		options.kill_descendants_on_close = false;
		const auto child = platform::process_spawn(options);
		assert_equal(true, child != nullptr, "spawn shell with inherited pipes");
		if (!child) return;
		char ready{};
		assert_equal(size_t{1}, platform::process_read(child, &ready, 1), "descendant has inherited the pipes");
		auto read = std::async(std::launch::async, [&]
		{
			char byte{};
			return platform::process_read_err(child, &byte, 1);
		});
		assert_equal(true, read.wait_for(50ms) == std::future_status::timeout, "empty pipe is still open");
		const auto start = std::chrono::steady_clock::now();
		platform::process_terminate(child);
		assert_equal(size_t{0}, read.get(), "cancelled read returns EOF");
		assert_equal(true, std::chrono::steady_clock::now() - start < 2s, "termination does not wait for descendant EOF");
	}
#endif

	void should_complete_key_contract()
	{
		assert_equal(true, platform::keys::F12 != 0, "F12 is defined");
		assert_equal(true, platform::keys::NUMPAD0 != platform::keys::NUMPAD1, "numpad keys are distinct");
		assert_equal(static_cast<uint32_t>(U'0'),
		             static_cast<uint32_t>(platform::keys::normalize_numpad(platform::keys::NUMPAD0)),
		             "numpad normalizes");
		assert_equal(static_cast<uint32_t>(U'9'),
		             static_cast<uint32_t>(platform::keys::normalize_numpad(platform::keys::NUMPAD9)),
		             "last numpad normalizes");
		assert_equal(static_cast<uint32_t>(U'A'), static_cast<uint32_t>(platform::keys::normalize_numpad(U'A')),
		             "ordinary keys pass through");
	}

	// Every index runs once, whatever the processors, and the caller takes a share: a call from inside a body - where
	// every worker may already be busy with the outer call - still finishes.
	void should_run_every_index_of_a_parallel_for_once()
	{
		constexpr size_t count = 1000;
		std::vector<std::atomic_int> runs(count);
		platform::parallel_for(count, [&runs](const size_t i) { ++runs[i]; });
		assert_equal(true, std::ranges::all_of(runs, [](const auto& n) { return n.load() == 1; }),
		             "each index runs exactly once");

		std::atomic_int inner = 0;
		platform::parallel_for(8, [&inner](size_t)
		{
			platform::parallel_for(8, [&inner](size_t) { ++inner; });
		});
		assert_equal(64, inner.load(), "a parallel_for inside another finishes");

		std::atomic_int ran = 0;
		auto threw = false;
		try
		{
			platform::parallel_for(64, [&ran](const size_t i)
			{
				++ran;
				if (i == 7) throw std::runtime_error("expected parallel failure");
			});
		}
		catch (const std::runtime_error&)
		{
			threw = true;
		}
		assert_equal(true, threw, "a body's exception reaches the caller");
		assert_equal(64, ran.load(), "after every other index has run");

		auto none = 0;
		platform::parallel_for(0, [&none](size_t) { ++none; });
		assert_equal(0, none, "no index, no call");
	}

	// Each purpose readies a thread of its own; a thread that started in one apartment is refused the other on
	// Windows, which Linux, with none, never refuses.
	void should_ready_a_thread_for_each_purpose()
	{
		for (const auto purpose :
		     {platform::thread_purpose::shell, platform::thread_purpose::worker, platform::thread_purpose::windows})
		{
			auto ready = false;
			std::thread worker([purpose, &ready]
			{
				const platform::thread_init init(purpose);
				ready = init.ready();
			});
			worker.join();
			assert_equal(true, ready, "a fresh thread is readied");
		}
	}

	// The program is given each argument as it is - spaces, quotes, backslashes, an empty one, a shell's own
	// characters and text that is not ASCII - and reads them back as they were given.
	void should_launch_a_program_with_its_arguments_as_they_are()
	{
		const auto self = platform::command_line_arguments();
		assert_equal(true, !self.empty() && self.front().find("libdesktop_platform_tests") != std::string::npos,
		             "a program's own name comes first");
		if (self.empty()) return;

		const auto record = temps.next_path(".args");
		const std::vector<std::string> arguments{
			"plain", "with space", "quote\"inside", "trailing\\", "back\\\\slash \"quoted\"", "", "$HOME `tick` ;&|",
			"na\xc3\xafve \xc3\xbcnicode"};
		std::vector<std::string> given{"--record-arguments", record.str()};
		given.insert(given.end(), arguments.begin(), arguments.end());
		assert_equal(true, platform::launch(platform::running_app_path(), given), "the program starts");

		const auto deadline = std::chrono::steady_clock::now() + 20s;
		while (!platform::exists(record) && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
		const auto text = read_test_file(record);
		std::vector<std::string> received;
		for (size_t start = 0; start < text.size();)
		{
			const auto end = text.find('\0', start);
			if (end == std::string::npos) break;
			received.push_back(text.substr(start, end - start));
			start = end + 1;
		}
		assert_equal(true, received == arguments, "and reads back every argument as it was given");
		if (received != arguments)
			for (const auto& argument : received) std::printf("  received: [%s]\n", argument.c_str());
	}

	// What a child writes arrives on the UI thread a line at a time, its errors apart, and then its exit code.
	void should_deliver_a_child_process_lines_on_the_ui_thread()
	{
		const auto ui = std::this_thread::get_id();
		auto elsewhere = false;
		std::vector<std::string> output;
		std::vector<std::string> errors;
		std::optional<int> exit_code;
		platform::child_process_ptr child;
		platform::child_process_callbacks callbacks;
		callbacks.on_stdout_line = [&](const std::string_view line)
		{
			elsewhere |= std::this_thread::get_id() != ui;
			output.emplace_back(line);
		};
		callbacks.on_stderr_line = [&](const std::string_view line)
		{
			elsewhere |= std::this_thread::get_id() != ui;
			errors.emplace_back(line);
		};
		callbacks.on_exit = [&](const int code)
		{
			elsewhere |= std::this_thread::get_id() != ui;
			exit_code = code;
			child.reset();
		};

		const std::array<std::string, 1> arguments{"--print-lines"};
		child = platform::spawn_child_process(platform::running_app_path(), arguments, {}, callbacks);
		assert_equal(true, child != nullptr, "the child starts");
		if (!child) return;
		const auto deadline = std::chrono::steady_clock::now() + 20s;
		while (!exit_code && std::chrono::steady_clock::now() < deadline)
			platform::pump_ui_tasks(std::chrono::milliseconds(25));
		assert_equal(true, output == std::vector<std::string>{"one", "two"}, "its output arrives a line at a time");
		assert_equal(true, errors == std::vector<std::string>{"three"}, "its errors apart, the last line unended");
		assert_equal(true, exit_code == 3, "then its exit code");
		assert_equal(false, elsewhere, "each on the UI thread");
	}

	void should_finish_the_command_with_inherited_output_pipes()
	{
		std::string output;
		std::string errors;
		std::optional<int> exit_code;
		platform::child_process_ptr child;
		platform::child_process_callbacks callbacks;
		callbacks.on_stdout_line = [&](std::string_view line) { output += line; };
		callbacks.on_stderr_line = [&](std::string_view line) { errors += line; };
		callbacks.on_exit = [&](const int code)
		{
			exit_code = code;
			child.reset();
		};
		const bool windows = core::windows_path_semantics;
		const auto exe = windows ? platform::running_app_path() : core::file_path("/bin/sh");
		const std::vector<std::string> args = windows
		                                         ? std::vector<std::string>{"--inherit-line-pipes"}
		                                         : std::vector<std::string>{
			                                         "-c", "sleep 8 & printf 'last stdout'; printf 'last stderr' >&2; exit 7"};
		child = platform::spawn_child_process(exe, args, {}, std::move(callbacks));
		assert_equal(true, child != nullptr, "a command with a descendant starts");
		if (!child) return;
		const auto deadline = std::chrono::steady_clock::now() + 4s;
		while (!exit_code && std::chrono::steady_clock::now() < deadline) platform::pump_ui_tasks(25ms);
		assert_equal(true, exit_code == 7, "the command's exit is reported while the descendant still holds its pipes");
		assert_equal_strict("last stdout", output, "final unterminated stdout is drained before exit");
		assert_equal_strict("last stderr", errors, "final unterminated stderr is drained before exit");
	}
}

// The child the line test starts: two lines out, one in error with no line break, and an exit code.
std::optional<int> run_line_printing_child(const int argc, char* argv[])
{
	if (argc < 2 || std::string_view(argv[1]) != "--print-lines") return std::nullopt;
	std::fputs("one\ntwo\n", stdout);
	std::fputs("three", stderr);
	std::fflush(stdout);
	std::fflush(stderr);
	return 3;
}

// The child the launch test starts: what it was given after its record's name, each argument ended by a NUL,
// written aside and renamed so the test never reads a record half written.
std::optional<int> run_argument_record_child(const int argc, char* argv[])
{
	if (argc < 3 || std::string_view(argv[1]) != "--record-arguments") return std::nullopt;
	const auto arguments = platform::command_line_arguments();
	if (arguments.size() < 3) return 1;
	std::string record;
	for (size_t i = 3; i < arguments.size(); ++i)
	{
		record += arguments[i];
		record += '\0';
	}
	const core::file_path path(arguments[2]);
	const core::file_path part(arguments[2] + ".part");
	{
		std::ofstream file(platform::to_stream_path(part), std::ios::binary | std::ios::trunc);
		file << record;
		if (!file) return 1;
	}
	return platform::move_file(part, path, false).success() ? 0 : 1;
}

void register_platform_tasks_tests(test_registry& tests)
{
#ifdef __linux__
	tests.add("Should cancel reads with inherited pipes"s, should_cancel_reads_with_inherited_pipes);
#endif
	tests.add("Should run serial work FIFO"s, should_run_serial_work_fifo);
	tests.add("Should stop serial work from its worker"s, should_stop_serial_work_from_its_worker);
	tests.add("Should serialize pool jobs without blocking the pool"s,
	          should_serialize_pool_jobs_without_blocking_the_pool);
	tests.add("Should bound async pool work"s, should_bound_async_pool_work);
	tests.add("Should run async work and pump UI callbacks"s, should_run_async_work_and_pump_ui_callbacks);
	tests.add("Should run work where an executor says"s, should_run_work_where_an_executor_says);
	tests.add("Should serve queues with a worker"s, should_serve_queues_with_a_worker);
	tests.add("Should share a queue between threads"s, should_share_a_queue_between_threads);
	tests.add("Should replace and drop serial work"s, should_replace_and_drop_serial_work);
	tests.add("Should run a loop on its own thread"s, should_run_a_loop_on_its_own_thread);
	tests.add("Should wake a platform wait and stop without waiting"s,
	          should_wake_a_platform_wait_and_stop_without_waiting);
	tests.add("Should wait for an event"s, should_wait_for_an_event);
	tests.add("Should reassemble process lines"s, should_reassemble_process_lines);
	tests.add("Should quote process arguments"s, should_quote_process_arguments);
	tests.add("Should complete the key contract"s, should_complete_key_contract);
	tests.add("Should run every index of a parallel_for once"s, should_run_every_index_of_a_parallel_for_once);
	tests.add("Should ready a thread for each purpose"s, should_ready_a_thread_for_each_purpose);
	tests.add("Should launch a program with its arguments as they are"s,
	          should_launch_a_program_with_its_arguments_as_they_are);
	tests.add("Should deliver a child process's lines on the UI thread"s,
	          should_deliver_a_child_process_lines_on_the_ui_thread);
	tests.add("Should finish the command with inherited output pipes"s, should_finish_the_command_with_inherited_output_pipes);
}
