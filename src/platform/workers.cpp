// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Work queues and the workers that serve them, the serial executor that is one of each, and worker threads
// for an application's long-running loops - each told when the process closes, so none takes work after.

#include "libdesktop/platform.h"
#include "tasks_internal.h"

#include <condition_variable>
#include <deque>
#include <thread>

using namespace std::chrono_literals;
using work_clock = std::chrono::steady_clock;

struct platform::work_queue::state
{
	struct item
	{
		work run;
		// When it is due: when posted, or when the replace_after that holds the queue lets it go.
		work_clock::time_point due;
	};

	explicit state(std::string queue_name) : name(std::move(queue_name)) {}

	const std::string name;
	mutable std::mutex mutex;
	std::deque<item> items;
	// replace_after's: the queue is held until then.
	std::optional<work_clock::time_point> held_until;
	bool closed = false;
	// The worker serving the queue, told when work arrives.
	std::function<void()> arrived;
};

namespace platform::detail
{
	struct work_queue_access
	{
		using state = work_queue::state;

		static std::shared_ptr<state> state_of(const work_queue& queue) { return queue._state; }
	};
}

namespace
{
	using queue_state = platform::detail::work_queue_access::state;
	using queue_state_ptr = std::shared_ptr<queue_state>;

	struct due_work
	{
		std::function<void()> run;
		std::chrono::microseconds waited{};
	};

	enum class placing
	{
		add,
		replace,
	};

	bool place(queue_state& queue, std::function<void()> work, const placing how,
	           const std::optional<work_clock::duration> hold)
	{
		if (!work) return false;

		// What is replaced may own what it captured, so it is destroyed after the lock is let go.
		std::deque<queue_state::item> dropped;
		std::function<void()> arrived;

		{
			std::lock_guard lock(queue.mutex);
			if (queue.closed) return false;

			const auto now = work_clock::now();
			const auto was_empty = queue.items.empty();

			if (how == placing::replace)
			{
				std::swap(dropped, queue.items);
				queue.held_until.reset();
			}

			if (hold) queue.held_until = now + *hold;
			queue.items.push_back({std::move(work), queue.held_until.value_or(now)});

			// A worker hears of the queue becoming non-empty, and of a change to when its work is due; more work
			// behind work it already knows of finds it when it next looks.
			if (was_empty || how == placing::replace) arrived = queue.arrived;
		}

		if (arrived) arrived();
		return true;
	}

	// What is due, in order and at most most pieces: nothing while a replace_after holds the queue, unless draining.
	std::vector<due_work> take_due(queue_state& queue, const size_t most, const bool draining)
	{
		std::vector<due_work> result;
		std::lock_guard lock(queue.mutex);
		if (queue.items.empty()) return result;

		const auto now = work_clock::now();
		if (queue.held_until && now < *queue.held_until && !draining) return result;
		queue.held_until.reset();

		const auto count = std::min(most, queue.items.size());
		result.reserve(count);

		for (size_t i = 0; i < count; ++i)
		{
			auto& item = queue.items.front();
			const auto waited = now > item.due ? now - item.due : work_clock::duration{};
			result.push_back({std::move(item.run), std::chrono::duration_cast<std::chrono::microseconds>(waited)});
			queue.items.pop_front();
		}

		return result;
	}

	// When work is due: now, or when a replace_after lets the queue go; none where nothing waits.
	std::optional<work_clock::time_point> due_at(const queue_state& queue)
	{
		std::lock_guard lock(queue.mutex);
		if (queue.items.empty()) return std::nullopt;
		return queue.held_until.value_or(work_clock::time_point::min());
	}

	void close_queue(queue_state& queue)
	{
		std::deque<queue_state::item> dropped;
		std::function<void()> arrived;

		{
			std::lock_guard lock(queue.mutex);
			queue.closed = true;
			queue.held_until.reset();
			std::swap(dropped, queue.items);
			std::swap(arrived, queue.arrived);
		}
	}

	void run_logged(std::function<void()>& work, const std::string_view where)
	{
		try
		{
			work();
		}
		catch (const std::exception& error)
		{
			core::log(where, error.what());
		}
		catch (...)
		{
			core::log(where, "unknown exception");
		}
	}

	// What hears that the process is closing.
	class closable
	{
	public:
		virtual ~closable() = default;
		virtual void process_closing() = 0;
	};

	struct closing_registry
	{
		std::mutex mutex;
		std::vector<std::weak_ptr<closable>> watchers;
	};

	closing_registry& registry()
	{
		static auto* const value = new closing_registry;
		return *value;
	}

	void watch_closing(const std::shared_ptr<closable>& watcher)
	{
		auto& r = registry();
		std::lock_guard lock(r.mutex);
		std::erase_if(r.watchers, [](const std::weak_ptr<closable>& w) { return w.expired(); });
		r.watchers.emplace_back(watcher);
	}

	// What a worker's threads share with each other and its owner, kept alive by each thread, so a worker stopped
	// and let go by its own work leaves nothing its thread still reads destroyed.
	class worker_core final : public closable, public std::enable_shared_from_this<worker_core>
	{
	public:
		worker_core(std::vector<queue_state_ptr> queues, platform::worker_options options) :
			_queues(std::move(queues)), _options(std::move(options))
		{
		}

		const platform::worker_options& options() const { return _options; }

		// Each queue tells the worker when work arrives.
		void connect()
		{
			const std::weak_ptr<worker_core> weak = shared_from_this();

			for (const auto& queue : _queues)
			{
				std::lock_guard lock(queue->mutex);
				queue->arrived = [weak]
				{
					if (const auto core = weak.lock()) core->signal();
				};
			}
		}

		void signal()
		{
			{
				std::lock_guard lock(_mutex);
				++_signals;
			}
			_changed.notify_all();
		}

		// The first stop decides what becomes of work that waits.
		void request_stop(const bool drain)
		{
			{
				std::lock_guard lock(_mutex);
				if (_stop) return;
				_stop = true;
				_drain = drain;
			}
			_changed.notify_all();
		}

		void process_closing() override
		{
			{
				std::lock_guard lock(_mutex);
				_closing = true;
			}
			_changed.notify_all();
		}

		void close_queues()
		{
			for (const auto& queue : _queues) close_queue(*queue);
		}

		// One thread's loop.
		void serve()
		{
			if (!_options.name.empty()) core::set_thread_description(_options.name);
			const platform::thread_init init(_options.purpose);
			hook(_options.starting, "starting");

			// Threads sharing queues take a piece each, so the pieces run side by side.
			const auto most = _options.threads > 1 ? size_t{1} : std::numeric_limits<size_t>::max();

			for (;;)
			{
				uint64_t seen = 0;
				auto draining = false;

				{
					std::lock_guard lock(_mutex);
					if (_closing || (_stop && !_drain)) break;
					seen = _signals;
					draining = _stop;
				}

				auto ran = false;
				std::optional<work_clock::time_point> nearest;

				for (const auto& queue : _queues)
				{
					auto batch = take_due(*queue, most, draining);

					if (!batch.empty())
					{
						// A sibling takes the next piece while this one runs.
						if (most == 1 && due_at(*queue)) signal();
						run_batch(queue->name, batch);
						hook(_options.after_batch, "after_batch");
						ran = true;
						break;
					}

					if (const auto due = due_at(*queue)) nearest = nearest ? std::min(*nearest, *due) : *due;
				}

				if (ran) continue;
				// Stopping once what waited has run.
				if (draining) break;

				std::unique_lock lock(_mutex);
				const auto woken = [this, seen]
				{
					return _signals != seen || _stop || _closing;
				};
				if (nearest) _changed.wait_until(lock, *nearest, woken);
				else _changed.wait(lock, woken);
			}

			hook(_options.stopping, "stopping");

			// Work left waiting at a stop or a close would run against what is being torn down: it is dropped here,
			// while what it captured is still alive.
			auto ended = false;
			{
				std::lock_guard lock(_mutex);
				ended = _stop || _closing;
			}
			if (ended) close_queues();
		}

	private:
		void hook(const std::function<void()>& f, const std::string_view what) const
		{
			if (!f) return;
			auto call = f;
			run_logged(call, std::format("{} {}", _options.name, what));
		}

		// A stop that drops what waits, or a close, also drops what this batch has not yet begun.
		bool abandoning()
		{
			std::lock_guard lock(_mutex);
			return _closing || (_stop && !_drain);
		}

		void run_batch(const std::string& queue, std::vector<due_work>& batch)
		{
			const auto& observer = _options.observer;
			if (observer) observer->batch_begins(queue, batch.size());

			for (auto& piece : batch)
			{
				if (abandoning()) break;
				const auto started = work_clock::now();
				run_logged(piece.run, queue);
				// What it captured goes now, not after the batch.
				piece.run = nullptr;

				if (observer)
				{
					const auto took = std::chrono::duration_cast<std::chrono::microseconds>(work_clock::now() -
					                                                                        started);
					observer->ran(queue, piece.waited, took);
				}
			}

			if (observer) observer->batch_ends(queue);
		}

		const std::vector<queue_state_ptr> _queues;
		const platform::worker_options _options;
		std::mutex _mutex;
		std::condition_variable _changed;
		uint64_t _signals = 0;
		bool _stop = false;
		bool _drain = false;
		bool _closing = false;
	};

	class worker_handle final : public platform::worker
	{
	public:
		explicit worker_handle(std::shared_ptr<worker_core> core) : _core(std::move(core)) {}

		~worker_handle() override
		{
			finish(false);

			// Let go by its own work: its threads end once that work returns, holding what they need.
			std::lock_guard lock(_join_mutex);
			for (auto& thread : _threads)
				if (thread.joinable()) thread.detach();
		}

		// Throws where a thread cannot be made; those made by then are stopped, leaving the queues as they were.
		void start(const int count)
		{
			try
			{
				for (auto i = 0; i < count; ++i)
				{
					_threads.emplace_back([core = _core] { core->serve(); });
					_ids.push_back(_threads.back().get_id());
				}
			}
			catch (...)
			{
				_core->request_stop(false);
				for (auto& thread : _threads) thread.join();
				_threads.clear();
				throw;
			}
		}

		void stop() override { finish(false); }

		void finish(const bool drain)
		{
			_core->request_stop(drain);

			// Work stopping its own worker: its thread ends once that work returns, and a stop from elsewhere joins it.
			if (std::ranges::find(_ids, std::this_thread::get_id()) != _ids.end()) return;

			std::lock_guard lock(_join_mutex);
			for (auto& thread : _threads)
				if (thread.joinable()) thread.join();
			_threads.clear();
			_core->close_queues();
		}

	private:
		std::shared_ptr<worker_core> _core;
		std::vector<std::thread> _threads;
		// Set as the threads start and never after, so any thread may ask whether it is one of them.
		std::vector<std::thread::id> _ids;
		std::mutex _join_mutex;
	};

	std::unique_ptr<worker_handle> make_worker(std::vector<queue_state_ptr> queues, platform::worker_options options,
	                                           const bool stops_at_close)
	{
		options.threads = std::max(1, options.threads);
		const auto threads = options.threads;
		auto core = std::make_shared<worker_core>(std::move(queues), std::move(options));
		core->connect();
		if (stops_at_close) watch_closing(core);
		auto handle = std::make_unique<worker_handle>(core);
		handle->start(threads);
		return handle;
	}

	// Its queue is shared with its thread alone, so an executor let go by its own work still runs what waits.
	class serial_executor_impl final : public platform::serial_executor
	{
	public:
		serial_executor_impl(std::string name, const platform::thread_purpose purpose) :
			_queue(std::make_shared<queue_state>(name))
		{
			platform::worker_options options;
			options.name = std::move(name);
			options.purpose = purpose;
			_worker = make_worker({_queue}, std::move(options), false);
		}

		~serial_executor_impl() override { stop(platform::pending_work::run); }

		bool post(std::function<void()> work) override
		{
			return place(*_queue, std::move(work), placing::add, std::nullopt);
		}

		bool replace(std::function<void()> work) override
		{
			return place(*_queue, std::move(work), placing::replace, std::nullopt);
		}

		bool replace_after(const std::chrono::milliseconds delay, std::function<void()> work) override
		{
			return place(*_queue, std::move(work), placing::replace, std::max(delay, 0ms));
		}

		void stop(const platform::pending_work pending) override
		{
			if (_worker) _worker->finish(pending == platform::pending_work::run);
		}

	private:
		queue_state_ptr _queue;
		std::unique_ptr<worker_handle> _worker;
	};

	// What a worker thread's loop and its owner share, kept alive by the thread.
	class thread_control final : public platform::worker_thread, public closable
	{
	public:
		bool stopping() const override
		{
			std::lock_guard lock(_mutex);
			return _stop || _closing;
		}

		bool wait(const std::chrono::milliseconds timeout) override
		{
			std::unique_lock lock(_mutex);
			const auto woken = [this]
			{
				return _woken || _stop || _closing;
			};
			if (timeout == std::chrono::milliseconds::max()) _changed.wait(lock, woken);
			else _changed.wait_for(lock, timeout, woken);
			if (!_stop && !_closing) _wake_event.reset();
			return std::exchange(_woken, false);
		}

		void wake() override
		{
			{
				std::lock_guard lock(_mutex);
				_woken = true;
				_wake_event.set();
			}
			_changed.notify_all();
		}

		void request_stop() override
		{
			{
				std::lock_guard lock(_mutex);
				_stop = true;
				_wake_event.set();
			}
			_changed.notify_all();
		}

		// From the loop itself: it ends once the loop returns.
		void stop() override { request_stop(); }

		const core::thread_event& wake_event() const override { return _wake_event; }

		void process_closing() override
		{
			{
				std::lock_guard lock(_mutex);
				_closing = true;
				_wake_event.set();
			}
			_changed.notify_all();
		}

	private:
		mutable std::mutex _mutex;
		std::condition_variable _changed;
		core::thread_event _wake_event{true, false};
		bool _woken = false;
		bool _stop = false;
		bool _closing = false;
	};

	class thread_handle final : public platform::worker_thread
	{
	public:
		explicit thread_handle(std::shared_ptr<thread_control> control) : _control(std::move(control)) {}

		~thread_handle() override
		{
			stop();

			// Let go by its own loop: the thread ends once the loop returns.
			std::lock_guard lock(_join_mutex);
			if (_thread.joinable()) _thread.detach();
		}

		template <class F> void start(F&& f)
		{
			_thread = std::thread(std::forward<F>(f));
			_id = _thread.get_id();
		}

		bool stopping() const override { return _control->stopping(); }
		bool wait(const std::chrono::milliseconds timeout) override { return _control->wait(timeout); }
		void wake() override { _control->wake(); }
		void request_stop() override { _control->request_stop(); }
		const core::thread_event& wake_event() const override { return _control->wake_event(); }

		void stop() override
		{
			_control->request_stop();
			if (std::this_thread::get_id() == _id) return;
			std::lock_guard lock(_join_mutex);
			if (_thread.joinable()) _thread.join();
		}

	private:
		std::shared_ptr<thread_control> _control;
		std::thread _thread;
		std::thread::id _id;
		std::mutex _join_mutex;
	};
}

void platform::detail::process_closing()
{
	std::vector<std::shared_ptr<closable>> live;

	{
		auto& r = registry();
		std::lock_guard lock(r.mutex);
		for (const auto& watcher : r.watchers)
			if (auto c = watcher.lock()) live.emplace_back(std::move(c));
	}

	for (const auto& c : live) c->process_closing();
}

platform::work_queue::work_queue(std::string name) : _state(std::make_shared<state>(std::move(name)))
{
}

platform::work_queue::~work_queue()
{
	close_queue(*_state);
}

const std::string& platform::work_queue::name() const
{
	return _state->name;
}

bool platform::work_queue::post(work w)
{
	return place(*_state, std::move(w), placing::add, std::nullopt);
}

bool platform::work_queue::replace(work w)
{
	return place(*_state, std::move(w), placing::replace, std::nullopt);
}

bool platform::work_queue::replace_after(const std::chrono::milliseconds delay, work w)
{
	return place(*_state, std::move(w), placing::replace, std::max(delay, 0ms));
}

size_t platform::work_queue::size() const
{
	std::lock_guard lock(_state->mutex);
	return _state->items.size();
}

void platform::work_queue::close()
{
	close_queue(*_state);
}

platform::worker_ptr platform::start_worker(std::vector<work_queue*> queues, worker_options options)
{
	if (is_closing()) return nullptr;

	std::vector<queue_state_ptr> states;
	states.reserve(queues.size());
	for (auto* const queue : queues)
		if (queue) states.emplace_back(detail::work_queue_access::state_of(*queue));
	if (states.empty()) return nullptr;

	try
	{
		return make_worker(std::move(states), std::move(options), true);
	}
	catch (const std::exception& error)
	{
		core::log("start_worker", error.what());
		return nullptr;
	}
}

platform::serial_executor_ptr platform::create_serial_executor(const std::string_view name,
                                                               const thread_purpose purpose)
{
	try
	{
		return std::make_unique<serial_executor_impl>(std::string(name), purpose);
	}
	catch (const std::exception& error)
	{
		core::log("create_serial_executor", error.what());
		return nullptr;
	}
}

platform::worker_thread_ptr platform::start_thread(const std::string_view name,
                                                   std::function<void(worker_thread&)> loop,
                                                   const thread_purpose purpose)
{
	if (!loop || is_closing()) return nullptr;

	auto control = std::make_shared<thread_control>();
	watch_closing(control);
	auto handle = std::make_unique<thread_handle>(control);

	try
	{
		handle->start([control, name = std::string(name), loop = std::move(loop), purpose]
		{
			if (!name.empty()) core::set_thread_description(name);
			const thread_init init(purpose);

			try
			{
				loop(*control);
			}
			catch (const std::exception& error)
			{
				core::log(name, error.what());
			}
			catch (...)
			{
				core::log(name, "unknown exception");
			}
		});
	}
	catch (const std::exception& error)
	{
		core::log("start_thread", error.what());
		return nullptr;
	}

	return handle;
}
