// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The shared pool and parallel_for, the executor over them and the UI thread, waits on events, and command-line
// helpers.

#include "libdesktop/platform.h"
#include "crash_internal.h"
#include "threads_internal.h"

#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <thread>

namespace platform::detail
{
	// The UI queue remains owned by each event backend, because only that backend can wake its loop.
	bool pump_backend_ui_tasks(uint32_t timeout_ms);
	void set_task_shutdown_bounded(bool bounded);
}

namespace
{
	struct task_queue_state
	{
		std::mutex mutex;
		std::condition_variable ready;
		std::condition_variable finished;
		std::deque<std::function<void()>> tasks;
		bool accepting = true;
		size_t workers = 0;
	};

	void invoke_task(std::function<void()>& task)
	{
		try
		{
			if (task) task();
		}
		catch (const std::exception& error)
		{
			core::log("platform task", error.what());
		}
		catch (...)
		{
			core::log("platform task", "unknown exception");
		}
	}

	void consume_tasks(const std::shared_ptr<task_queue_state>& state)
	{
		platform::detail::use_crash_stack();

		for (;;)
		{
			std::function<void()> task;
			{
				std::unique_lock lock(state->mutex);
				state->ready.wait(lock, [&] { return !state->accepting || !state->tasks.empty(); });
				if (state->tasks.empty())
				{
					if (state->workers > 0) --state->workers;
					state->finished.notify_all();
					return;
				}
				task = std::move(state->tasks.front());
				state->tasks.pop_front();
			}
			invoke_task(task);
		}
	}

	bool enqueue_task(const std::shared_ptr<task_queue_state>& state, std::function<void()> task)
	{
		if (!task) return false;
		{
			std::lock_guard lock(state->mutex);
			if (!state->accepting) return false;
			state->tasks.push_back(std::move(task));
		}
		state->ready.notify_one();
		return true;
	}

	void stop_queue(const std::shared_ptr<task_queue_state>& state, const bool cancel_pending)
	{
		{
			std::lock_guard lock(state->mutex);
			state->accepting = false;
			if (cancel_pending) state->tasks.clear();
		}
		state->ready.notify_all();
	}

	class async_task_pool
	{
		const std::shared_ptr<task_queue_state> _state = std::make_shared<task_queue_state>();
		std::vector<std::thread> _workers;
		std::mutex _stop_mutex;
		bool _stopped = false;

	public:
		explicit async_task_pool(const size_t worker_count)
		{
			_workers.reserve(worker_count);
			try
			{
				for (size_t i = 0; i != worker_count; ++i)
				{
					{
						std::lock_guard lock(_state->mutex);
						++_state->workers;
					}
					_workers.emplace_back([state = _state] { consume_tasks(state); });
				}
			}
			catch (...)
			{
				stop_queue(_state, true);
				for (auto& worker : _workers)
					if (worker.joinable()) worker.join();
				throw;
			}
		}

		bool post(std::function<void()> task) { return enqueue_task(_state, std::move(task)); }

		void stop(const bool bounded)
		{
			std::lock_guard stop_lock(_stop_mutex);
			if (_stopped) return;
			_stopped = true;
			stop_queue(_state, bounded);

			const auto self = std::this_thread::get_id();
			const bool on_worker = std::any_of(_workers.begin(), _workers.end(),
			                                   [self](const auto& worker) { return worker.get_id() == self; });
			bool finished = on_worker ? false : true;
			if (finished)
			{
				std::unique_lock lock(_state->mutex);
				if (bounded)
					finished = _state->finished.wait_for(lock, std::chrono::seconds(5),
					                                     [&] { return _state->workers == 0; });
				else _state->finished.wait(lock, [&] { return _state->workers == 0; });
			}

			for (auto& worker : _workers)
			{
				if (finished && worker.get_id() != self && worker.joinable()) worker.join();
				else if (worker.joinable()) worker.detach();
			}
			if (!finished) core::log("platform async shutdown", "workers still running after five seconds");
		}
	};

	struct dispatcher
	{
		std::mutex mutex;
		std::unique_ptr<async_task_pool> pool;
		// parallel_for's, one worker fewer than the processors: its caller is the last.
		std::unique_ptr<async_task_pool> parallel;
		bool stopping = false;
		std::once_flag shutdown_hook;
	};

	std::atomic_bool shutdown_bounded = true;

	dispatcher& get_dispatcher()
	{
		static auto* value = new dispatcher;
		return *value;
	}

	void shutdown_async_pool(const bool bounded)
	{
		auto& state = get_dispatcher();
		async_task_pool* pool = nullptr;
		async_task_pool* parallel = nullptr;
		{
			std::lock_guard lock(state.mutex);
			state.stopping = true;
			pool = state.pool.get();
			parallel = state.parallel.get();
		}
		if (pool) pool->stop(bounded);
		if (parallel) parallel->stop(bounded);
	}

	void install_shutdown_hook()
	{
		auto& state = get_dispatcher();
		std::call_once(state.shutdown_hook, []
		{
			// The app loop owns the hook lifetime. The process-exit fallback is needed by
			// command-line callers that never enter platform::run.
			platform::add_shutdown_hook([] { shutdown_async_pool(shutdown_bounded.load()); });
			std::atexit([] { shutdown_async_pool(false); });
		});
	}
}

namespace platform::detail
{
	void set_task_shutdown_bounded(const bool bounded)
	{
		shutdown_bounded = bounded;
	}
}

namespace platform
{
	bool run_async(std::function<void()> task)
	{
		if (!task) return false;
		install_shutdown_hook();
		auto& state = get_dispatcher();
		std::lock_guard lock(state.mutex);
		if (state.stopping) return false;

		try
		{
			if (!state.pool) state.pool = std::make_unique<async_task_pool>(4);
		}
		catch (const std::exception& error)
		{
			core::log("run_async", error.what());
			return false;
		}

		return state.pool->post(std::move(task));
	}

	executor executor::process()
	{
		return {[](std::function<void()> work) { return run_async(std::move(work)); },
		        [](std::function<void()> work) { return run_ui(std::move(work)); }};
	}

	executor executor::immediate()
	{
		const auto run = [](const std::function<void()>& work)
		{
			if (!work) return false;
			work();
			return true;
		};
		return {run, run};
	}

	void parallel_for(const size_t count, const std::function<void(size_t)>& body)
	{
		if (count == 0 || !body) return;

		// What the caller and the workers share. A worker that starts after every index has been taken finds none
		// left and touches the body no more, so the caller may return the moment the last index has run.
		struct shared_work
		{
			const std::function<void(size_t)>* body = nullptr;
			size_t count = 0;
			std::atomic_size_t next = 0;
			std::atomic_size_t done = 0;
			std::mutex mutex;
			std::condition_variable finished;
			std::exception_ptr error;
		};

		const auto work = std::make_shared<shared_work>();
		work->body = &body;
		work->count = count;
		const auto take_share = [](shared_work& shared)
		{
			for (;;)
			{
				const auto i = shared.next.fetch_add(1);
				if (i >= shared.count) return;
				try
				{
					(*shared.body)(i);
				}
				catch (...)
				{
					const std::lock_guard lock(shared.mutex);
					if (!shared.error) shared.error = std::current_exception();
				}
				if (shared.done.fetch_add(1) + 1 == shared.count)
				{
					const std::lock_guard lock(shared.mutex);
					shared.finished.notify_all();
				}
			}
		};

		const auto processors = std::max(1u, std::thread::hardware_concurrency());
		const auto helpers = std::min<size_t>(count - 1, processors - 1);
		if (helpers > 0)
		{
			install_shutdown_hook();
			auto& state = get_dispatcher();
			const std::lock_guard lock(state.mutex);
			if (!state.stopping)
			{
				if (!state.parallel)
					state.parallel = std::make_unique<async_task_pool>(std::min<size_t>(processors - 1, 31));
				for (size_t i = 0; i < helpers; ++i) state.parallel->post([work, take_share] { take_share(*work); });
			}
		}

		take_share(*work);
		std::unique_lock lock(work->mutex);
		work->finished.wait(lock, [&work] { return work->done.load() == work->count; });
		if (work->error) std::rethrow_exception(work->error);
	}

	std::optional<size_t> wait_for(const std::vector<std::reference_wrapper<const core::thread_event>>& events,
	                               const std::chrono::milliseconds timeout)
	{
		auto watched = events;
		watched.emplace_back(detail::event_exit);

		// The backends' zero waits as long as it takes; a timeout shorter than a millisecond waits one.
		const auto timeout_ms = timeout == std::chrono::milliseconds::max()
		                            ? 0u
		                            : static_cast<uint32_t>(std::clamp<int64_t>(timeout.count(), 1, 0xFFFFFFFE));
		const auto index = detail::wait_events(watched, timeout_ms);
		if (index < events.size()) return index;
		return std::nullopt;
	}

	void pump_ui_tasks(const std::chrono::milliseconds timeout)
	{
		detail::pump_backend_ui_tasks(static_cast<uint32_t>(std::clamp<int64_t>(timeout.count(), 0, 0xFFFFFFFE)));
	}

	std::string quote_command_arg(const std::string_view arg)
	{
		if (!arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string_view::npos) return std::string(arg);

		std::string result;
		result.reserve(arg.size() + 2);
		result += '"';
		for (auto i = arg.begin();; ++i)
		{
			size_t backslashes = 0;
			while (i != arg.end() && *i == '\\')
			{
				++i;
				++backslashes;
			}
			if (i == arg.end())
			{
				result.append(backslashes * 2, '\\');
				break;
			}
			result.append(*i == '"' ? backslashes * 2 + 1 : backslashes, '\\');
			result += *i;
		}
		result += '"';
		return result;
	}

	bool has_shell_metacharacter(const std::string_view text)
	{
		return text.find_first_of("&|<>^%!\"\r\n") != std::string_view::npos;
	}
}
