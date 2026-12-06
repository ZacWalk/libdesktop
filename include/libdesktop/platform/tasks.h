// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Where work runs off the UI thread: the shared pool and parallel_for; an executor an application's code is
// handed, so a test can run its work inline or hold it; queues of work and the workers that serve them, a serial
// executor that is one of each, and a thread of the application's own for a long-running loop; and explicit UI task
// pumping.

#pragma once

#include "libdesktop/core.h"
#include "libdesktop/platform/threads.h"

#include <chrono>

namespace platform
{
	// Priority of work submitted to the shared worker pool: higher-priority tasks are taken before lower ones.
	enum class task_priority : uint8_t
	{
		interactive,
		normal,
		background,
		bulk,
	};

	// Work for a worker of the shared idle-shrinking pool, started on demand: false, and nothing runs, for empty work
	// or once the process has closed.
	bool run_async(core::move_only_function<void()> task, task_priority priority = task_priority::normal);

	// Submits work to the shared pool for the given thread purpose (worker or COM STA shell) at priority.
	bool run_on_pool(core::move_only_function<void()> task, thread_purpose purpose,
	                 task_priority priority = task_priority::normal);

	// Runs body for every index below count, spread over the shared pool (capped at max_threads when non-zero), and
	// returns once each has run. The calling thread takes a share, so a call made where every worker is busy - a
	// worker's own included - still finishes, on the caller alone at worst. A body that throws ends no other; the first
	// exception is rethrown here once every index has run.
	void parallel_for(size_t count, core::function_ref<void(size_t)> body, size_t max_threads = 0);

	// Number of live OS threads currently held by the shared worker pools (drops to zero once idle).
	size_t worker_pool_thread_count();

	// Upper bound on worker threads in the shared worker pool.
	size_t worker_pool_max_threads();

	// How long an idle worker thread waits before exiting and releasing its stack and thread-local caches.
	void set_worker_pool_idle_timeout(std::chrono::milliseconds timeout);

	// Where work runs: background, on a worker of the shared pool, and foreground, on the UI thread after what is
	// already queued for it - run_async and run_ui. Code handed one, rather than calling those itself, runs under a test
	// with the test's: work run inline, or held until the test pumps it, to see production's order without threads.
	// Each answers whether it took the work: false for empty work, or once the process has closed.
	struct executor
	{
		std::function<bool(core::move_only_function<void()>)> background{};
		std::function<bool(core::move_only_function<void()>)> foreground{};

		// run_async and run_ui.
		[[nodiscard]] static executor process();
		// Each piece at once, on the thread that hands it over.
		[[nodiscard]] static executor immediate();
	};

	namespace detail
	{
		struct work_queue_access;
	}

	// Work waiting for a worker, run in the order posted. post adds work; replace drops what waits - which a newer
	// request has made moot - and adds this; replace_after does the same, but holds the queue until delay has passed
	// with nothing newer replacing it - work posted meanwhile waits with it - so a burst of requests settles once, and
	// the worker spends the delay waiting rather than holding its thread on a task asleep. What is dropped is
	// destroyed outside the queue's lock, since it may own what it captured. Each answers whether it took the work:
	// false for empty work, or once the queue is closed. Any thread may post; one worker serves it.
	class work_queue
	{
	public:
		using work = core::move_only_function<void()>;

		explicit work_queue(std::string name = {});
		~work_queue();
		work_queue(const work_queue&) = delete;
		work_queue& operator=(const work_queue&) = delete;

		// What a worker's observer and the log call it.
		const std::string& name() const;

		bool post(work w);
		bool replace(work w);
		bool replace_after(std::chrono::milliseconds delay, work w);
		// The work waiting, due or not.
		size_t size() const;
		bool empty() const { return size() == 0; }
		// Drops what waits and takes no more: at shutdown, where what waits may hold what is being torn down.
		void close();

	private:
		friend struct detail::work_queue_access;
		struct state;
		std::shared_ptr<state> _state;
	};

	// What an application learns of its workers' work, to count it: each batch a thread takes from a queue, named as
	// the queue is, before and after it runs, and each piece - how long it waited after it was due, and how long it
	// ran. Called on the threads that run the work.
	struct work_observer
	{
		std::function<void(std::string_view queue, size_t count)> batch_begins{};
		std::function<void(std::string_view queue, std::chrono::microseconds waited, std::chrono::microseconds ran)>
			ran{};
		std::function<void(std::string_view queue)> batch_ends{};
	};

	struct worker_options
	{
		// What a debugger and the log call its threads.
		std::string name{};
		// One thread takes what is due a batch at a time, in order; several share the queues, a piece each, side by
		// side - a pool of decoders.
		int threads = 1;
		thread_purpose purpose = thread_purpose::worker;
		// On each of its threads: before it serves - opening what only that thread may use, a database's
		// connection - after each batch it ran, and once it serves no more, before the thread ends.
		std::function<void()> starting{};
		std::function<void()> after_batch{};
		std::function<void()> stopping{};
		std::shared_ptr<work_observer> observer{};
	};

	// Threads serving queues: each takes what is due from the first queue given that has any - so the first queue
	// comes first, and a long piece of work delays those before it by that piece alone - runs it, and waits for more.
	// One thread serving one queue keeps its work in order; one serving several keeps a thread for work too light to
	// deserve its own. A piece that throws is logged, and the rest run. Its threads stop taking work when stop is
	// called, or the process closes - what waits then would run against what is being torn down - and stop joins them,
	// unless called on one; its queues are closed then, what they hold dropped.
	class worker final
	{
	public:
		~worker();
		worker(const worker&) = delete;
		worker& operator=(const worker&) = delete;

		void stop();

	private:
		struct impl;
		explicit worker(std::unique_ptr<impl> state) noexcept;
		std::unique_ptr<impl> _impl;

		friend std::unique_ptr<worker> start_worker(const std::vector<work_queue*>&, worker_options);
		friend std::unique_ptr<worker> start_strand(const std::vector<work_queue*>&, struct strand_options);
	};

	using worker_ptr = std::unique_ptr<worker>;

	// Null where a thread cannot be made, or the process has closed.
	worker_ptr start_worker(const std::vector<work_queue*>& queues, worker_options options);

	// Options for a pooled strand: serves one or more work_queues on the shared worker pool without owning dedicated
	// OS threads when idle. max_concurrency == 1 (default) guarantees strict serial execution; higher values allow
	// bounded parallelism across the shared pool.
	struct strand_options
	{
		std::string name{};
		task_priority priority = task_priority::normal;
		thread_purpose purpose = thread_purpose::worker;
		int max_concurrency = 1;
		// Runs on the executing thread after each drained batch (for example, flushing batched writes).
		std::function<void()> after_batch{};
		std::shared_ptr<work_observer> observer{};
	};

	// Serves queues on the shared pool with zero idle threads; stops taking work when stopped or when the process
	// closes, and stop() waits for in-flight tasks before returning.
	worker_ptr start_strand(const std::vector<work_queue*>& queues, strand_options options = {});

	// What a serial executor does with work that waits when it stops: runs it first, or drops it.
	enum class pending_work
	{
		run,
		drop,
	};

	// A work queue with a thread of its own, started with it: work run in the order posted, apart from the UI thread
	// and every other worker - an encoder's, a recording's - until stop, the process closing or not, so what finishes
	// a file still runs at shutdown. stop runs what waits first, or drops it - the first stop decides - and joins the
	// thread unless called by the work itself; letting it go stops it, running what waits.
	class serial_executor final
	{
	public:
		~serial_executor();
		serial_executor(const serial_executor&) = delete;
		serial_executor& operator=(const serial_executor&) = delete;

		bool post(core::move_only_function<void()> work);
		bool replace(core::move_only_function<void()> work);
		bool replace_after(std::chrono::milliseconds delay, core::move_only_function<void()> work);
		void stop(pending_work pending = pending_work::run);

	private:
		struct impl;
		explicit serial_executor(std::unique_ptr<impl> state) noexcept;
		std::unique_ptr<impl> _impl;

		friend std::unique_ptr<serial_executor> create_serial_executor(std::string_view, thread_purpose);
	};

	using serial_executor_ptr = std::unique_ptr<serial_executor>;

	// Null where its thread cannot be made.
	serial_executor_ptr create_serial_executor(std::string_view name = {},
	                                           thread_purpose purpose = thread_purpose::worker);

	// A thread of the application's own for a long-running loop - an emulator's, a player's, a synthesizer's - made
	// ready for its purpose and named. The loop asks stopping() as it goes and waits through wait, which wake, stop
	// or the process closing ends early. stop asks the loop to end and joins the thread, unless called by the loop
	// itself; request_stop asks without waiting for it; letting it go stops it too.
	class worker_thread final
	{
	public:
		~worker_thread();
		worker_thread(const worker_thread&) = delete;
		worker_thread& operator=(const worker_thread&) = delete;

		// The loop should end: stop was called, or the process has closed.
		bool stopping() const;
		// Waits up to timeout, or until woken or stopped: true when woken since the last wait.
		bool wait(std::chrono::milliseconds timeout);
		void wake();
		void request_stop();
		void stop();
		// Set while the thread is woken or asked to stop, for a wait of the platform's own - an audio output's or stream's
		// wait_for_buffer - to end on as wait does. Only wait clears it, so a loop that waits the platform's way alone takes
		// each wake with wait({}); until then each such wait ends at once.
		const core::thread_event& wake_event() const;

	private:
		struct impl;
		worker_thread(std::shared_ptr<impl> state, bool owns_thread) noexcept;
		std::shared_ptr<impl> _impl;
		bool _owns_thread = false;

		friend std::unique_ptr<worker_thread> start_thread(std::string_view,
		                                                   core::move_only_function<void(worker_thread&)>,
		                                                   thread_purpose);
	};

	using worker_thread_ptr = std::unique_ptr<worker_thread>;

	// Null where the thread cannot be made, or the process has closed.
	worker_thread_ptr start_thread(std::string_view name, core::move_only_function<void(worker_thread&)> loop,
	                               thread_purpose purpose = thread_purpose::worker);

	// Runs every queued run_ui callback on the calling thread, for headless code and tests. Given a timeout, it first
	// waits up to that long for one: for a headless caller waiting on work another thread posts back.
	void pump_ui_tasks(std::chrono::milliseconds timeout = {});
}
