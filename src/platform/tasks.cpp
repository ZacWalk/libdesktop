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
#include "tasks_internal.h"
#include "threads_internal.h"

#include <array>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <queue>
#include <thread>

namespace platform::detail
{
	// The UI queue remains owned by each event backend, because only that backend can wake its loop.
	bool pump_backend_ui_tasks(uint32_t timeout_ms);
	void set_task_shutdown_bounded(bool bounded);
}

namespace
{
	constexpr size_t priority_count = 4;

	size_t priority_index(const platform::task_priority p) noexcept
	{
		const auto idx = static_cast<size_t>(p);
		return idx < priority_count ? idx : 1;
	}

	std::atomic_int64_t g_idle_timeout_ms{15000};

	void invoke_task(core::move_only_function<void()>& task)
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

	// Unified priority-aware thread pool whose workers spawn lazily on demand and exit once idle, freeing stacks and
	// thread-local caches. Retired threads are joined cleanly on subsequent spawns or shutdown.
	class shrinking_task_pool
	{
		struct worker_slot
		{
			std::thread thread;
			std::thread::id id;
			bool exited = false;
		};

		const size_t _max_workers;
		const platform::thread_purpose _purpose;
		const std::string _name;

		mutable std::mutex _mutex;
		std::condition_variable _ready;
		std::condition_variable _finished;
		std::array<std::deque<core::move_only_function<void()>>, priority_count> _queues;
		size_t _pending = 0;
		size_t _active = 0;
		size_t _live = 0;
		uint64_t _timeout_gen = 0;
		bool _accepting = true;
		bool _stopped = false;
		std::vector<std::unique_ptr<worker_slot>> _slots;
		std::mutex _stop_mutex;

		core::move_only_function<void()> pop_highest_locked()
		{
			for (auto& q : _queues)
			{
				if (!q.empty())
				{
					auto task = std::move(q.front());
					q.pop_front();
					--_pending;
					return task;
				}
			}
			return {};
		}

		std::vector<std::unique_ptr<worker_slot>> take_exited_locked()
		{
			std::vector<std::unique_ptr<worker_slot>> retired;
			for (auto it = _slots.begin(); it != _slots.end();)
			{
				if ((*it)->exited)
				{
					retired.push_back(std::move(*it));
					it = _slots.erase(it);
				}
				else
				{
					++it;
				}
			}
			return retired;
		}

		static void join_retired(std::vector<std::unique_ptr<worker_slot>>& retired)
		{
			const auto self = std::this_thread::get_id();
			for (auto& slot : retired)
			{
				if (slot && slot->thread.joinable() && slot->id != self) slot->thread.join();
			}
		}

		void worker_loop(worker_slot* const slot)
		{
			platform::detail::use_crash_stack();
			if (!_name.empty()) core::set_thread_description(_name);
			const platform::thread_init init(_purpose);

			for (;;)
			{
				core::move_only_function<void()> task;
				{
					std::unique_lock lock(_mutex);
					const auto gen = _timeout_gen;
					const auto timeout = std::chrono::milliseconds(std::max<int64_t>(10, g_idle_timeout_ms.load()));
					_ready.wait_for(lock, timeout, [&] { return !_accepting || _pending > 0 || _timeout_gen != gen; });

					if (_pending == 0 && _timeout_gen != gen && _accepting) continue;

					if (_pending == 0)
					{
						slot->exited = true;
						if (_live > 0) --_live;
						if (_live == 0) _finished.notify_all();
						return;
					}

					task = pop_highest_locked();
					++_active;
				}

				invoke_task(task);
				task = nullptr;

				{
					std::scoped_lock lock(_mutex);
					if (_active > 0) --_active;
				}
			}
		}

	public:
		shrinking_task_pool(const size_t max_workers, const platform::thread_purpose purpose, std::string name) :
			_max_workers(std::max<size_t>(1, max_workers)), _purpose(purpose), _name(std::move(name))
		{
		}

		size_t live_threads() const
		{
			std::scoped_lock lock(_mutex);
			return _live;
		}

		size_t max_workers() const noexcept { return _max_workers; }

		void notify_timeout_changed()
		{
			{
				std::scoped_lock lock(_mutex);
				++_timeout_gen;
			}
			_ready.notify_all();
		}

		bool post(core::move_only_function<void()> task, const platform::task_priority priority)
		{
			if (!task) return false;
			std::vector<std::unique_ptr<worker_slot>> retired;

			{
				std::scoped_lock lock(_mutex);
				if (!_accepting) return false;

				retired = take_exited_locked();
				_queues[priority_index(priority)].push_back(std::move(task));
				++_pending;

				if (_active + _pending > _live && _live < _max_workers)
				{
					auto slot = std::make_unique<worker_slot>();
					auto* const raw = slot.get();
					++_live;
					try
					{
						slot->thread = std::thread([this, raw] { worker_loop(raw); });
						slot->id = slot->thread.get_id();
						_slots.push_back(std::move(slot));
					}
					catch (...)
					{
						--_live;
						// Still queued: if other live threads exist they will drain it; otherwise fail.
						if (_live == 0)
						{
							_queues[priority_index(priority)].pop_back();
							--_pending;
							return false;
						}
					}
				}
			}

			_ready.notify_one();
			join_retired(retired);
			return true;
		}

		void stop(const bool bounded)
		{
			std::scoped_lock stop_lock(_stop_mutex);
			if (_stopped) return;
			_stopped = true;

			bool on_worker = false;
			const auto self = std::this_thread::get_id();
			{
				std::scoped_lock lock(_mutex);
				_accepting = false;
				if (bounded)
				{
					for (auto& q : _queues) q.clear();
					_pending = 0;
				}
				for (const auto& slot : _slots)
				{
					if (slot->id == self)
					{
						on_worker = true;
						break;
					}
				}
			}
			_ready.notify_all();

			bool finished = !on_worker;
			if (finished)
			{
				std::unique_lock lock(_mutex);
				if (bounded) finished = _finished.wait_for(lock, std::chrono::seconds(5), [&] { return _live == 0; });
				else _finished.wait(lock, [&] { return _live == 0; });
			}

			std::vector<std::unique_ptr<worker_slot>> slots;
			{
				std::scoped_lock lock(_mutex);
				slots.swap(_slots);
			}
			for (auto& slot : slots)
			{
				if (finished && slot->id != self && slot->thread.joinable()) slot->thread.join();
				else if (slot->thread.joinable()) slot->thread.detach();
			}
			if (!finished) core::log("platform async shutdown", "workers still running after five seconds");
		}
	};

	// Shared idle-shrinking timer for delayed pooled-strand wakeups (replace_after): holds 0 threads when idle.
	class delayed_scheduler
	{
		struct entry
		{
			std::chrono::steady_clock::time_point due;
			uint64_t seq = 0;
			mutable core::move_only_function<void()> callback;

			bool operator>(const entry& other) const noexcept
			{
				return due != other.due ? due > other.due : seq > other.seq;
			}
		};

		std::mutex _mutex;
		std::condition_variable _cv;
		std::priority_queue<entry, std::vector<entry>, std::greater<entry>> _heap;
		uint64_t _next_seq = 0;
		bool _stopping = false;
		bool _running = false;
		std::thread _thread;

		void loop()
		{
			platform::detail::use_crash_stack();
			core::set_thread_description("platform timer");

			for (;;)
			{
				core::move_only_function<void()> due_cb;
				{
					std::unique_lock lock(_mutex);
					if (_stopping)
					{
						_running = false;
						return;
					}

					if (_heap.empty())
					{
						const auto timeout = std::chrono::milliseconds(std::max<int64_t>(10, g_idle_timeout_ms.load()));
						_cv.wait_for(lock, timeout, [&] { return _stopping || !_heap.empty(); });
						if (_stopping || _heap.empty())
						{
							_running = false;
							return;
						}
					}

					const auto now = std::chrono::steady_clock::now();
					if (_heap.top().due > now)
					{
						const auto wake = _heap.top().due;
						_cv.wait_until(lock, wake,
						               [&] { return _stopping || (!_heap.empty() && _heap.top().due < wake); });
						continue;
					}

					due_cb = std::move(const_cast<entry&>(_heap.top()).callback);
					_heap.pop();
				}

				invoke_task(due_cb);
			}
		}

	public:
		void schedule(const std::chrono::steady_clock::time_point due, core::move_only_function<void()> cb)
		{
			if (!cb) return;
			std::thread exited;
			{
				std::scoped_lock lock(_mutex);
				if (_stopping) return;
				_heap.push({due, ++_next_seq, std::move(cb)});
				if (!_running)
				{
					exited = std::move(_thread);
					_running = true;
					_thread = std::thread([this] { loop(); });
				}
			}
			_cv.notify_one();
			if (exited.joinable()) exited.join();
		}

		void stop()
		{
			std::thread th;
			{
				std::scoped_lock lock(_mutex);
				_stopping = true;
				while (!_heap.empty()) _heap.pop();
				th = std::move(_thread);
			}
			_cv.notify_all();
			if (th.joinable() && th.get_id() != std::this_thread::get_id()) th.join();
		}
	};

	struct dispatcher
	{
		std::mutex mutex;
		std::unique_ptr<shrinking_task_pool> worker_pool;
#ifdef _WIN32
		std::unique_ptr<shrinking_task_pool> shell_pool;
#endif
		delayed_scheduler timer;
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
		shrinking_task_pool* worker = nullptr;
#ifdef _WIN32
		shrinking_task_pool* shell = nullptr;
#endif
		{
			std::scoped_lock lock(state.mutex);
			state.stopping = true;
			worker = state.worker_pool.get();
#ifdef _WIN32
			shell = state.shell_pool.get();
#endif
		}
		state.timer.stop();
		if (worker) worker->stop(bounded);
#ifdef _WIN32
		if (shell) shell->stop(bounded);
#endif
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

	shrinking_task_pool* ensure_pool(const platform::thread_purpose purpose)
	{
		install_shutdown_hook();
		auto& state = get_dispatcher();
		std::scoped_lock lock(state.mutex);
		if (state.stopping) return nullptr;

#ifdef _WIN32
		if (purpose == platform::thread_purpose::shell)
		{
			if (!state.shell_pool)
				state.shell_pool = std::make_unique<shrinking_task_pool>(4, platform::thread_purpose::shell,
				                                                         "platform shell pool");
			return state.shell_pool.get();
		}
#else
		(void)purpose;
#endif

		if (!state.worker_pool)
		{
			const auto cores = std::max(2u, std::thread::hardware_concurrency());
			const auto limit = std::min<size_t>(cores, 16u);
			state.worker_pool = std::make_unique<shrinking_task_pool>(limit, platform::thread_purpose::worker,
			                                                          "platform pool");
		}
		return state.worker_pool.get();
	}
}

namespace platform::detail
{
	void set_task_shutdown_bounded(const bool bounded)
	{
		shutdown_bounded = bounded;
	}

	void schedule_delayed(const std::chrono::steady_clock::time_point due, core::move_only_function<void()> callback)
	{
		install_shutdown_hook();
		get_dispatcher().timer.schedule(due, std::move(callback));
	}
}

namespace platform
{
	bool run_on_pool(core::move_only_function<void()> task, const thread_purpose purpose, const task_priority priority)
	{
		if (!task) return false;
		auto* const pool = ensure_pool(purpose);
		return pool && pool->post(std::move(task), priority);
	}

	bool run_async(core::move_only_function<void()> task, const task_priority priority)
	{
		return run_on_pool(std::move(task), thread_purpose::worker, priority);
	}

	size_t worker_pool_max_threads()
	{
		const auto cores = std::max(2u, std::thread::hardware_concurrency());
		return std::min<size_t>(cores, 16u);
	}

	size_t worker_pool_thread_count()
	{
		auto& state = get_dispatcher();
		std::scoped_lock lock(state.mutex);
		size_t total = state.worker_pool ? state.worker_pool->live_threads() : 0;
#ifdef _WIN32
		if (state.shell_pool) total += state.shell_pool->live_threads();
#endif
		return total;
	}

	void set_worker_pool_idle_timeout(const std::chrono::milliseconds timeout)
	{
		g_idle_timeout_ms.store(std::max<int64_t>(10, timeout.count()));
		auto& state = get_dispatcher();
		std::scoped_lock lock(state.mutex);
		if (state.worker_pool) state.worker_pool->notify_timeout_changed();
#ifdef _WIN32
		if (state.shell_pool) state.shell_pool->notify_timeout_changed();
#endif
	}

	executor executor::process()
	{
		return {[](core::move_only_function<void()> work) { return run_async(std::move(work)); },
		        [](core::move_only_function<void()> work) { return run_ui(std::move(work)); }};
	}

	executor executor::immediate()
	{
		const auto run = [](core::move_only_function<void()> work)
		{
			if (!work) return false;
			work();
			return true;
		};
		return {run, run};
	}

	void parallel_for(const size_t count, const core::function_ref<void(size_t)> body, const size_t max_threads)
	{
		if (count == 0 || !body) return;

		if (count == 1 || max_threads == 1)
		{
			for (size_t i = 0; i < count; ++i) body(i);
			return;
		}

		// What the caller and the workers share. A worker that starts after every index has been taken finds none
		// left and touches the body no more, so the caller may return the moment the last index has run.
		struct shared_work
		{
			core::function_ref<void(size_t)> body;
			size_t count = 0;
			std::atomic_size_t next = 0;
			std::atomic_size_t done = 0;
			std::mutex mutex;
			std::condition_variable finished;
			std::exception_ptr error;
		};

		const auto work = std::make_shared<shared_work>();
		work->body = body;
		work->count = count;
		const auto take_share = [](shared_work& shared)
		{
			for (;;)
			{
				const auto i = shared.next.fetch_add(1);
				if (i >= shared.count) return;
				try
				{
					shared.body(i);
				}
				catch (...)
				{
					const std::scoped_lock lock(shared.mutex);
					if (!shared.error) shared.error = std::current_exception();
				}
				if (shared.done.fetch_add(1) + 1 == shared.count)
				{
					const std::scoped_lock lock(shared.mutex);
					shared.finished.notify_all();
				}
			}
		};

		const auto processors = std::max(1u, std::thread::hardware_concurrency());
		const auto target_threads = max_threads > 0 ? std::min<size_t>(max_threads, processors) : processors;
		const auto helpers = std::min<size_t>(count - 1, target_threads > 1 ? target_threads - 1 : 0);
		if (helpers > 0)
		{
			if (auto* const pool = ensure_pool(thread_purpose::worker))
			{
				const auto posted = std::min(helpers, pool->max_workers());
				for (size_t i = 0; i < posted; ++i)
					pool->post([work, take_share] { take_share(*work); }, task_priority::interactive);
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
