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

// Single-backend platform types are concrete value/pImpl handles with no vtable overhead.
static_assert(!std::is_polymorphic_v<platform::worker>);
static_assert(!std::is_polymorphic_v<platform::serial_executor>);
static_assert(!std::is_polymorphic_v<platform::worker_thread>);
static_assert(!std::is_polymorphic_v<platform::work_observer>);
static_assert(!std::is_polymorphic_v<platform::mapped_file>);
static_assert(!std::is_polymorphic_v<platform::atomic_file_writer>);
static_assert(!std::is_polymorphic_v<platform::async_http_request>);
static_assert(!std::is_polymorphic_v<platform::async_http_session>);
static_assert(!std::is_polymorphic_v<platform::sound_buffer>);
static_assert(!std::is_polymorphic_v<platform::tray_service>);
static_assert(!std::is_polymorphic_v<platform::instance_lock>);
static_assert(!std::is_polymorphic_v<platform::instance_receiver>);
static_assert(!std::is_polymorphic_v<platform::spell_checker>);
static_assert(!std::is_polymorphic_v<platform::setting_file>);
static_assert(!std::is_polymorphic_v<platform::modal_filter>);
static_assert(!std::is_polymorphic_v<platform::accessibility_provider>);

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
		const size_t workers = std::min<size_t>(4, std::max<size_t>(1, platform::worker_pool_max_threads()));
		for (size_t i = 0; i != workers; ++i)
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
		const auto limit = platform::worker_pool_max_threads();
		auto release = std::make_shared<std::promise<void>>();
		const auto gate = release->get_future().share();
		std::vector<std::future<void>> started;
		std::vector<std::future<void>> finished;
		for (size_t i = 0; i != limit; ++i)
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
			assert_equal(true, future.wait_for(5s) == std::future_status::ready, "all pool workers start");
		auto extra = std::make_shared<std::promise<void>>();
		auto extra_done = extra->get_future();
		platform::run_async([extra] { extra->set_value(); });
		assert_equal(true, extra_done.wait_for(50ms) == std::future_status::timeout,
		             "task beyond cap waits for a worker");
		release->set_value();
		for (auto& future : finished)
			assert_equal(true, future.wait_for(5s) == std::future_status::ready, "gated task finishes");
		assert_equal(true, extra_done.wait_for(5s) == std::future_status::ready, "queued task finishes");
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

	// A guard calls what it was given, mutable or not, whether the guard is const or not - as a callback captured by a
	// lambda that is not mutable is - until its scope goes, and then does nothing and answers a value-initialized result.
	void should_guard_callbacks_with_a_ui_scope()
	{
		auto scope = std::make_unique<platform::ui_scope>();
		const auto counted = scope->guard([n = 0]() mutable { return ++n; });
		assert_equal(1, counted(), "a const guard calls a mutable callback");
		assert_equal(2, counted(), "which keeps its state between calls");

		auto calls = 0;
		auto noted = scope->guard([&calls] { ++calls; });
		noted();
		assert_equal(1, calls, "a guard calls what it was given while its scope stands");

		scope.reset();
		noted();
		assert_equal(1, calls, "and not once the scope has gone");
		assert_equal(0, counted(), "when it answers a value-initialized result");
	}

	// What may be deleted in the middle of an event is let go of as it is deleted, though it stays in place until the
	// event has returned: a borrow of it answers null and a callback it guarded does nothing from then on. One
	// destroyed in place, as a member is, is let go of as it is destroyed.
	void should_let_go_of_what_is_deleted_in_an_event()
	{
		struct held final : platform::deferred_deletion<held>
		{
			int& destroyed;
			explicit held(int& count) : destroyed(count) {}
			~held() override { ++destroyed; }
		};

		auto destroyed = 0;
		auto owned = std::make_unique<held>(destroyed);
		const platform::borrowed<held> borrowed = owned.get();
		auto calls = 0;
		const auto noted = owned->guard([&calls] { ++calls; });
		const auto answer = owned->guard([] { return 42; });
		noted();
		assert_equal(true, borrowed.get() == owned.get(), "a borrow reaches what its owner holds");
		assert_equal(true, calls == 1 && answer() == 42, "and a guard calls what it was given");

		{
			const platform::dispatch_scope event;
			owned.reset();
			assert_equal(0, destroyed, "deleted in an event, it stays in place until the event has returned");
			assert_equal(false, static_cast<bool>(borrowed), "but the borrow answers null at once");
			noted();
			assert_equal(1, calls, "and the guard does nothing");
			assert_equal(0, answer(), "answering a value-initialized result");
		}
		assert_equal(1, destroyed, "it goes once the event has returned");

		std::optional<held> member;
		member.emplace(destroyed);
		const platform::borrowed<held> borrowed_member = *member;
		assert_equal(true, borrowed_member.get() == &*member, "a member is borrowed as well");
		member.reset();
		assert_equal(false, static_cast<bool>(borrowed_member), "and let go of as it is destroyed");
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
	class counting_observer final
	{
	public:
		std::shared_ptr<platform::work_observer> make_observer()
		{
			return std::make_shared<platform::work_observer>(platform::work_observer{
				.batch_begins =
					[this](const std::string_view queue, const size_t count)
			{
				std::scoped_lock lock(_mutex);
				_batches[std::string(queue)] += 1;
				_announced[std::string(queue)] += count;
			},
				.ran =
					[this](const std::string_view queue, std::chrono::microseconds, std::chrono::microseconds)
			{
				std::scoped_lock lock(_mutex);
				_ran[std::string(queue)] += 1;
			},
			});
		}

		size_t ran(const std::string& queue)
		{
			std::scoped_lock lock(_mutex);
			return _ran[queue];
		}

		size_t announced(const std::string& queue)
		{
			std::scoped_lock lock(_mutex);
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
		counting_observer observer;
		auto worker = platform::start_worker({&first, &second},
		                                     {.name = "test-worker", .observer = observer.make_observer()});
		assert_equal(true, worker != nullptr, "the worker starts");
		if (!worker) return;

		std::mutex mutex;
		std::vector<std::string> ran;
		const auto note = [&mutex, &ran](std::string what)
		{
			return [&mutex, &ran, what = std::move(what)]
			{
				std::scoped_lock lock(mutex);
				ran.push_back(what);
			};
		};
		const auto seen = [&mutex, &ran]
		{
			std::scoped_lock lock(mutex);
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

		assert_equal(true, observer.ran("first") == 3 && observer.ran("second") == 1,
		             "the observer hears each piece, by its queue's name");
		assert_equal(true, observer.announced("first") == 3, "and each batch, with its size");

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
		assert_equal(true, std::chrono::steady_clock::now() - start < 2s,
		             "termination does not wait for descendant EOF");
	}
#endif

	void should_complete_key_contract()
	{
		assert_equal(true, platform::key::f12 != platform::key::none, "F12 is defined");
		assert_equal(true, platform::key::numpad0 != platform::key::numpad1, "numpad keys are distinct");
		assert_equal(true, platform::normalize_numpad(platform::key::numpad0) == platform::key::d0,
		             "numpad normalizes");
		assert_equal(true, platform::normalize_numpad(platform::key::numpad9) == platform::key::d9,
		             "last numpad normalizes");
		assert_equal(true, platform::normalize_numpad(platform::key::a) == platform::key::a,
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
		platform::parallel_for(8, [&inner](size_t) { platform::parallel_for(8, [&inner](size_t) { ++inner; }); });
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
		assert_equal(true, !self.empty() && self.front().contains("libdesktop_platform_tests"),
		             "a program's own name comes first");
		if (self.empty()) return;

		const auto record = temps.next_path(".args");
		const std::vector<std::string> arguments{"plain",
		                                         "with space",
		                                         "quote\"inside",
		                                         "trailing\\",
		                                         "back\\\\slash \"quoted\"",
		                                         "",
		                                         "$HOME `tick` ;&|",
		                                         "na\xc3\xafve \xc3\xbcnicode"};
		std::vector<std::string> given{"--record-arguments", record.str()};
		given.insert(given.end(), arguments.begin(), arguments.end());
		assert_equal(true, platform::launch(platform::running_app_path(), given), "the program starts");

		const auto deadline = std::chrono::steady_clock::now() + 20s;
		while (!platform::exists(record) && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(20ms);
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

		const std::array<std::string, 2> arguments{"--print-lines", "LIBDESKTOP_TEST_ENV"};
		const std::array<std::string, 1> env{"LIBDESKTOP_TEST_ENV=cmake-ok"};
		child = platform::spawn_child_process(platform::running_app_path(), arguments, {}, callbacks, env);
		assert_equal(true, child != nullptr, "the child starts");
		if (!child) return;
		const auto deadline = std::chrono::steady_clock::now() + 20s;
		while (!exit_code && std::chrono::steady_clock::now() < deadline)
			platform::pump_ui_tasks(std::chrono::milliseconds(25));
		assert_equal(true, output == std::vector<std::string>{"one", "two", "cmake-ok"},
		             "its output arrives a line at a time with env override");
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
		callbacks.on_stdout_line = [&](std::string_view line)
		{
			output += line;
		};
		callbacks.on_stderr_line = [&](std::string_view line)
		{
			errors += line;
		};
		callbacks.on_exit = [&](const int code)
		{
			exit_code = code;
			child.reset();
		};
		const bool windows = core::windows_path_semantics;
		const auto exe = windows ? platform::running_app_path() : core::file_path("/bin/sh");
		const std::vector<std::string> args =
			windows
				? std::vector<std::string>{"--inherit-line-pipes"}
				: std::vector<std::string>{"-c", "sleep 8 & printf 'last stdout'; printf 'last stderr' >&2; exit 7"};
		child = platform::spawn_child_process(exe, args, {}, std::move(callbacks));
		assert_equal(true, child != nullptr, "a command with a descendant starts");
		if (!child) return;
		const auto deadline = std::chrono::steady_clock::now() + 4s;
		while (!exit_code && std::chrono::steady_clock::now() < deadline) platform::pump_ui_tasks(25ms);
		assert_equal(true, exit_code == 7, "the command's exit is reported while the descendant still holds its pipes");
		assert_equal_strict("last stdout", output, "final unterminated stdout is drained before exit");
		assert_equal_strict("last stderr", errors, "final unterminated stderr is drained before exit");
	}

	void should_serialize_queues_on_pooled_strand_and_respect_priority()
	{
		platform::work_queue high("high");
		platform::work_queue low("low");
		std::mutex mutex;
		std::vector<std::string> log;
		std::atomic_int active{0};
		std::atomic_int peak{0};
		std::atomic_int batches{0};

		platform::strand_options options;
		options.name = "disk_strand";
		options.priority = platform::task_priority::background;
		options.after_batch = [&batches]
		{
			++batches;
		};

		auto started_first = std::make_shared<std::promise<void>>();
		auto release_first = std::make_shared<std::promise<void>>();
		auto gate = release_first->get_future().share();

		low.post([&, started_first, gate]
		{
			const auto cur = ++active;
			peak = std::max(peak.load(), cur);
			started_first->set_value();
			gate.wait();
			{
				std::scoped_lock lock(mutex);
				log.emplace_back("low-1");
			}
			--active;
		});

		auto strand = platform::start_strand({&high, &low}, std::move(options));
		assert_equal(true, strand != nullptr, "pooled strand starts");
		assert_equal(true, started_first->get_future().wait_for(5s) == std::future_status::ready,
		             "pre-queued work starts");

		auto done_all = std::make_shared<std::promise<void>>();
		low.post([&, done_all]
		{
			const auto cur = ++active;
			peak = std::max(peak.load(), cur);
			{
				std::scoped_lock lock(mutex);
				log.emplace_back("low-2");
			}
			--active;
			done_all->set_value();
		});
		high.post([&]
		{
			const auto cur = ++active;
			peak = std::max(peak.load(), cur);
			{
				std::scoped_lock lock(mutex);
				log.emplace_back("high-1");
			}
			--active;
		});

		release_first->set_value();
		assert_equal(true, done_all->get_future().wait_for(5s) == std::future_status::ready, "all strand tasks finish");
		strand->stop();

		assert_equal(1, peak.load(), "serial strand never overlaps tasks");
		assert_equal(true, batches.load() >= 1, "after_batch runs");
		assert_equal(size_t{3}, log.size(), "three tasks ran");
		assert_equal("low-1"s, log[0], "first running task finishes first");
		assert_equal("high-1"s, log[1], "higher-priority queue preempts lower queue");
		assert_equal("low-2"s, log[2], "lower-priority queue runs after high");
	}

	void should_coalesce_delayed_work_on_pooled_strand_and_shrink_idle_pool()
	{
		platform::set_worker_pool_idle_timeout(std::chrono::milliseconds(60));
		const core::scope_exit restore_timeout([]
		{ platform::set_worker_pool_idle_timeout(std::chrono::seconds(15)); });

		platform::work_queue q("debounced");
		auto strand = platform::start_strand({&q}, {.name = "debounced"});
		assert_equal(true, strand != nullptr, "debounced strand starts");

		std::atomic_int ran{0};
		std::atomic_int last_value{0};
		auto finished = std::make_shared<std::promise<void>>();

		q.replace_after(std::chrono::milliseconds(30), [&]
		{
			++ran;
			last_value = 1;
		});
		q.replace_after(std::chrono::milliseconds(30), [&, finished]
		{
			++ran;
			last_value = 2;
			finished->set_value();
		});

		assert_equal(true, finished->get_future().wait_for(5s) == std::future_status::ready,
		             "coalesced delayed task runs");
		assert_equal(1, ran.load(), "earlier replaced task never ran");
		assert_equal(2, last_value.load(), "latest replaced task ran");
		strand->stop();

		assert_equal(true, eventually([] { return platform::worker_pool_thread_count() == 0; }),
		             "idle pool threads retire down to zero");
	}

	void should_read_files_asynchronously_in_batch()
	{
		const auto root = temps.next_folder("async-read");

		const auto p0 = root.combine_file("a.bin");
		const auto p1 = root.combine_file("empty.bin");
		const auto p2 = root.combine_file("missing.bin");
		const auto p3 = root.combine_file("large.bin");

		const core::blob payload_a(8192, static_cast<uint8_t>('A'));
		assert_equal(true, platform::write_file_atomically(p0, core::cspan(payload_a)).success(), "write a.bin");
		assert_equal(true, platform::write_file_atomically(p1, core::cspan{}).success(), "write empty.bin");
		const core::blob payload_large(256, static_cast<uint8_t>('L'));
		assert_equal(true, platform::write_file_atomically(p3, core::cspan(payload_large)).success(),
		             "write large.bin");

		const std::array<core::file_path, 4> paths{p0, p1, p2, p3};
		std::mutex mutex;
		std::array<std::optional<platform::async_file_read_result>, 4> results;

		platform::read_files_async(paths, [&](const size_t idx, platform::async_file_read_result r)
		{
			std::scoped_lock lock(mutex);
			results[idx] = std::move(r);
		}, {}, 4, 16384);

		assert_equal(true, results[0].has_value() && results[0]->status.success(), "a.bin read succeeds");
		assert_equal(payload_a.size(), results[0]->data.size(), "a.bin size matches");
		assert_equal(true, results[1].has_value() && results[1]->status.success(), "empty.bin read succeeds");
		assert_equal(size_t{0}, results[1]->data.size(), "empty.bin size is zero");
		assert_equal(true, results[2].has_value() && results[2]->status.failed(), "missing.bin fails cleanly");
		assert_equal(true, results[3].has_value() && results[3]->status.success(), "large.bin read succeeds");

		// Size cap check
		std::optional<platform::async_file_read_result> capped;
		const std::array<core::file_path, 1> one{p0};
		platform::read_files_async(one, [&](const size_t, platform::async_file_read_result r)
		{ capped = std::move(r); }, {}, 2, 1024);
		assert_equal(true, capped.has_value() && capped->status.failed(), "file exceeding max_file_size is rejected");
	}

	void should_keep_worker_thread_self_alive_until_handle_release()
	{
		std::atomic<platform::worker_thread*> captured = nullptr;
		auto entered = std::make_shared<std::promise<void>>();
		auto handle = platform::start_thread("self-identity", [&, entered](platform::worker_thread& self)
		{
			captured.store(&self);
			entered->set_value();
			while (!self.stopping()) self.wait(50ms);
		});
		assert_equal(true, handle != nullptr, "worker thread starts");
		assert_equal(true, entered->get_future().wait_for(5s) == std::future_status::ready,
		             "worker thread enters loop");
		assert_equal(true, captured.load() == handle.get(), "loop receives the handle's own worker_thread instance");
		handle->stop();
		// A sibling thread waking a stopped thread before handles are released must remain safe.
		captured.load()->wake();
		handle.reset();
	}
}

// The child the line test starts: two lines out, one in error with no line break, and an exit code.
std::optional<int> run_line_printing_child(const int argc, char* argv[])
{
	if (argc < 2 || std::string_view(argv[1]) != "--print-lines") return std::nullopt;
	std::fputs("one\ntwo\n", stdout);
	if (argc >= 3)
	{
#ifdef _MSC_VER
		char* raw = nullptr;
		size_t length = 0;
		const auto ok = _dupenv_s(&raw, &length, argv[2]) == 0 && raw != nullptr;
		std::fprintf(stdout, "%s\n", ok ? raw : "");
		std::free(raw);
#else
		const auto* value = std::getenv(argv[2]);
		std::fprintf(stdout, "%s\n", value ? value : "");
#endif
	}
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

static void should_defer_delete_over_aligned_and_check_window_handle()
{
	struct alignas(64) aligned_node final : platform::deferred_deletion<aligned_node>
	{
		int& destroyed;
		uint64_t payload[8]{};
		explicit aligned_node(int& d) : destroyed(d) {}
		~aligned_node() override { ++destroyed; }
	};

	int destroyed = 0;
	{
		auto direct = std::make_unique<aligned_node>(destroyed);
		assert_equal(0_z, reinterpret_cast<uintptr_t>(direct.get()) % 64, "over-aligned object honours alignas(64)");
	}
	assert_equal(1, destroyed, "outside dispatch_scope over-aligned object destroys at once");

	{
		const platform::dispatch_scope dispatching;
		auto deferred = std::make_unique<aligned_node>(destroyed);
		assert_equal(0_z, reinterpret_cast<uintptr_t>(deferred.get()) % 64, "deferred object honours alignas(64)");
		deferred.reset();
		assert_equal(1, destroyed, "deferred over-aligned object waits until dispatch_scope ends");
	}
	assert_equal(2, destroyed, "deferred over-aligned object is destroyed and freed safely after dispatch_scope");

	int dummy = 7;
	const platform::native_window_handle h(platform::native_window_kind::sdl, &dummy);
	assert_equal(true, static_cast<bool>(h), "non-null handle is truthy");
	assert_equal(true, h.as<int*>(platform::native_window_kind::sdl) == &dummy, "matching tag extracts pointer");
	assert_equal(true, h.as<int*>(platform::native_window_kind::win32) == nullptr,
	             "mismatched tag returns nullptr without throwing");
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
	tests.add("Should guard callbacks with a UI scope"s, should_guard_callbacks_with_a_ui_scope);
	tests.add("Should let go of what is deleted in an event"s, should_let_go_of_what_is_deleted_in_an_event);
	tests.add("Should run work where an executor says"s, should_run_work_where_an_executor_says);
	tests.add("Should serve queues with a worker"s, should_serve_queues_with_a_worker);
	tests.add("Should share a queue between threads"s, should_share_a_queue_between_threads);
	tests.add("Should replace and drop serial work"s, should_replace_and_drop_serial_work);
	tests.add("Should run a loop on its own thread"s, should_run_a_loop_on_its_own_thread);
	tests.add("Should keep worker thread self alive until handle release"s,
	          should_keep_worker_thread_self_alive_until_handle_release);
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
	tests.add("Should finish the command with inherited output pipes"s,
	          should_finish_the_command_with_inherited_output_pipes);
	tests.add("Should serialize queues on a pooled strand and respect priority"s,
	          should_serialize_queues_on_pooled_strand_and_respect_priority);
	tests.add("Should coalesce delayed work on a pooled strand and shrink idle pool"s,
	          should_coalesce_delayed_work_on_pooled_strand_and_shrink_idle_pool);
	tests.add("Should read files asynchronously in batch"s, should_read_files_asynchronously_in_batch);
	tests.add("Should defer-delete over-aligned objects and validate native_window_handle"s,
	          should_defer_delete_over_aligned_and_check_window_handle);
}
