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
#include <variant>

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
		core::move_only_function<void()> run;
		std::chrono::microseconds waited{};
	};

	enum class placing
	{
		add,
		replace,
	};

	bool place(queue_state& queue, core::move_only_function<void()> work, const placing how,
	           const std::optional<work_clock::duration> hold)
	{
		if (!work) return false;

		// What is replaced may own what it captured, so it is destroyed after the lock is let go.
		std::deque<queue_state::item> dropped;
		std::function<void()> arrived;

		{
			std::scoped_lock lock(queue.mutex);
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
		std::scoped_lock lock(queue.mutex);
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
		std::scoped_lock lock(queue.mutex);
		if (queue.items.empty()) return std::nullopt;
		return queue.held_until.value_or(work_clock::time_point::min());
	}

	void close_queue(queue_state& queue)
	{
		std::deque<queue_state::item> dropped;
		std::function<void()> arrived;

		{
			std::scoped_lock lock(queue.mutex);
			queue.closed = true;
			queue.held_until.reset();
			std::swap(dropped, queue.items);
			std::swap(arrived, queue.arrived);
		}
	}

	void run_logged(core::move_only_function<void()>& work, const std::string_view where)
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

	// What hears that the process is closing, bound at compile time without a virtual base.
	struct closing_watcher
	{
		std::weak_ptr<void> owner;
		void (*close)(void*) = nullptr;
	};

	struct closing_registry
	{
		std::mutex mutex;
		std::vector<closing_watcher> watchers;
	};

	closing_registry& registry()
	{
		static auto* const value = new closing_registry;
		return *value;
	}

	template <class T> void watch_closing(const std::shared_ptr<T>& watcher)
	{
		auto& r = registry();
		std::scoped_lock lock(r.mutex);
		std::erase_if(r.watchers, [](const closing_watcher& w) { return w.owner.expired(); });
		r.watchers.push_back({watcher, [](void* const p) { static_cast<T*>(p)->process_closing(); }});
	}

	// What a worker's threads share with each other and its owner, kept alive by each thread, so a worker stopped
	// and let go by its own work leaves nothing its thread still reads destroyed.
	class worker_core final : public std::enable_shared_from_this<worker_core>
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
				std::scoped_lock lock(queue->mutex);
				queue->arrived = [weak]
				{
					if (const auto core = weak.lock()) core->signal();
				};
			}
		}

		void signal()
		{
			{
				std::scoped_lock lock(_mutex);
				++_signals;
			}
			_changed.notify_all();
		}

		// The first stop decides what becomes of work that waits.
		void request_stop(const bool drain)
		{
			{
				std::scoped_lock lock(_mutex);
				if (_stop) return;
				_stop = true;
				_drain = drain;
			}
			_changed.notify_all();
		}

		void process_closing()
		{
			{
				std::scoped_lock lock(_mutex);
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
					std::scoped_lock lock(_mutex);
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
				std::scoped_lock lock(_mutex);
				ended = _stop || _closing;
			}
			if (ended) close_queues();
		}

	private:
		void hook(const std::function<void()>& f, const std::string_view what) const
		{
			if (!f) return;
			core::move_only_function<void()> call = f;
			run_logged(call, std::format("{} {}", _options.name, what));
		}

		// A stop that drops what waits, or a close, also drops what this batch has not yet begun.
		bool abandoning()
		{
			std::scoped_lock lock(_mutex);
			return _closing || (_stop && !_drain);
		}

		void run_batch(const std::string& queue, std::vector<due_work>& batch)
		{
			const auto& observer = _options.observer;
			if (observer && observer->batch_begins) observer->batch_begins(queue, batch.size());

			for (auto& piece : batch)
			{
				if (abandoning()) break;
				const auto started = work_clock::now();
				run_logged(piece.run, queue);
				// What it captured goes now, not after the batch.
				piece.run = nullptr;

				if (observer && observer->ran)
				{
					const auto took = std::chrono::duration_cast<std::chrono::microseconds>(work_clock::now() -
					                                                                        started);
					observer->ran(queue, piece.waited, took);
				}
			}

			if (observer && observer->batch_ends) observer->batch_ends(queue);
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

	class worker_handle final
	{
	public:
		explicit worker_handle(std::shared_ptr<worker_core> core) : _core(std::move(core)) {}

		~worker_handle()
		{
			finish(false);

			// Let go by its own work: its threads end once that work returns, holding what they need.
			std::scoped_lock lock(_join_mutex);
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

		void stop() { finish(false); }

		void finish(const bool drain)
		{
			_core->request_stop(drain);

			// Work stopping its own worker: its thread ends once that work returns, and a stop from elsewhere joins it.
			if (std::ranges::find(_ids, std::this_thread::get_id()) != _ids.end()) return;

			std::scoped_lock lock(_join_mutex);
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

	// Pooled strand: runs work from its queues on the shared worker pool with zero dedicated threads when idle.
	class strand_core final : public std::enable_shared_from_this<strand_core>
	{
		static thread_local std::vector<const strand_core*> _active_on_thread;

		const std::vector<queue_state_ptr> _queues;
		const platform::strand_options _options;
		const int _max_concurrency;
		std::mutex _mutex;
		std::condition_variable _idle_cv;
		int _in_flight = 0;
		bool _stop = false;
		bool _closing = false;
		std::optional<work_clock::time_point> _scheduled_timer;

		bool abandoning()
		{
			std::scoped_lock lock(_mutex);
			return _stop || _closing;
		}

		void run_batch(const std::string& queue, std::vector<due_work>& batch)
		{
			const auto& observer = _options.observer;
			if (observer && observer->batch_begins) observer->batch_begins(queue, batch.size());

			for (auto& piece : batch)
			{
				if (abandoning()) break;
				const auto started = work_clock::now();
				run_logged(piece.run, queue);
				piece.run = nullptr;

				if (observer && observer->ran)
				{
					const auto took = std::chrono::duration_cast<std::chrono::microseconds>(work_clock::now() -
					                                                                        started);
					observer->ran(queue, piece.waited, took);
				}
			}

			if (observer && observer->batch_ends) observer->batch_ends(queue);
		}

		void execute_one(const std::string& queue_name, std::vector<due_work> batch)
		{
			_active_on_thread.push_back(this);
			const core::scope_exit pop_active([] { _active_on_thread.pop_back(); });

			run_batch(queue_name, batch);
			if (_options.after_batch)
			{
				core::move_only_function<void()> call = _options.after_batch;
				run_logged(call, std::format("{} after_batch", _options.name));
			}

			bool close_now = false;
			{
				std::scoped_lock lock(_mutex);
				if (_in_flight > 0) --_in_flight;
				if (_in_flight == 0) _idle_cv.notify_all();
				close_now = _stop || _closing;
			}

			if (close_now) close_queues();
			else schedule();
		}

	public:
		strand_core(std::vector<queue_state_ptr> queues, platform::strand_options options) :
			_queues(std::move(queues)), _options(std::move(options)),
			_max_concurrency(std::max(1, _options.max_concurrency))
		{
		}

		void connect()
		{
			const std::weak_ptr<strand_core> weak = shared_from_this();
			for (const auto& queue : _queues)
			{
				std::scoped_lock lock(queue->mutex);
				queue->arrived = [weak]
				{
					if (const auto core = weak.lock()) core->schedule();
				};
			}
		}

		void schedule()
		{
			const auto most = _max_concurrency > 1 ? size_t{1} : std::numeric_limits<size_t>::max();
			std::vector<std::pair<std::string, std::vector<due_work>>> to_dispatch;
			std::optional<work_clock::time_point> timer_to_schedule;

			{
				std::scoped_lock lock(_mutex);
				if (_stop || _closing) return;

				while (_in_flight < _max_concurrency)
				{
					bool took = false;
					std::optional<work_clock::time_point> nearest;

					for (const auto& queue : _queues)
					{
						auto batch = take_due(*queue, most, false);
						if (!batch.empty())
						{
							++_in_flight;
							to_dispatch.emplace_back(queue->name, std::move(batch));
							took = true;
							break;
						}
						if (const auto due = due_at(*queue)) nearest = nearest ? std::min(*nearest, *due) : *due;
					}

					if (!took)
					{
						if (nearest && (!_scheduled_timer || *nearest < *_scheduled_timer))
						{
							_scheduled_timer = *nearest;
							timer_to_schedule = *nearest;
						}
						break;
					}
				}
			}

			if (timer_to_schedule)
			{
				const std::weak_ptr<strand_core> weak = shared_from_this();
				platform::detail::schedule_delayed(*timer_to_schedule, [weak, due = *timer_to_schedule]
				{
					if (const auto core = weak.lock())
					{
						{
							std::scoped_lock lock(core->_mutex);
							if (core->_scheduled_timer && *core->_scheduled_timer <= due)
								core->_scheduled_timer.reset();
						}
						core->schedule();
					}
				});
			}

			for (auto& [qname, batch] : to_dispatch)
			{
				auto self = shared_from_this();
				const bool accepted = platform::run_on_pool([self, qname = std::move(qname),
				                                             batch = std::move(batch)]() mutable
				{ self->execute_one(qname, std::move(batch)); },
				                                            _options.purpose, _options.priority);

				if (!accepted)
				{
					std::scoped_lock lock(_mutex);
					if (_in_flight > 0) --_in_flight;
					if (_in_flight == 0) _idle_cv.notify_all();
				}
			}
		}

		void process_closing()
		{
			{
				std::scoped_lock lock(_mutex);
				_closing = true;
			}
			close_queues();
			_idle_cv.notify_all();
		}

		void close_queues()
		{
			for (const auto& queue : _queues) close_queue(*queue);
		}

		void stop()
		{
			{
				std::scoped_lock lock(_mutex);
				_stop = true;
			}
			close_queues();

			if (std::ranges::find(_active_on_thread, this) != _active_on_thread.end()) return;

			std::unique_lock lock(_mutex);
			_idle_cv.wait(lock, [this] { return _in_flight == 0; });
		}
	};

	thread_local std::vector<const strand_core*> strand_core::_active_on_thread;

	struct strand_handle final
	{
		explicit strand_handle(std::shared_ptr<strand_core> core) : _core(std::move(core)) {}
		~strand_handle() { stop(); }
		strand_handle(const strand_handle&) = delete;
		strand_handle& operator=(const strand_handle&) = delete;
		strand_handle(strand_handle&&) noexcept = default;
		strand_handle& operator=(strand_handle&&) noexcept = default;

		void stop()
		{
			if (_core) _core->stop();
		}

		std::shared_ptr<strand_core> _core;
	};
}

struct platform::worker::impl
{
	std::variant<std::unique_ptr<worker_handle>, strand_handle> target;

	void stop()
	{
		std::visit([](auto& h)
		{
			if constexpr (std::is_same_v<std::decay_t<decltype(h)>, std::unique_ptr<worker_handle>>)
			{
				if (h) h->stop();
			}
			else
			{
				h.stop();
			}
		}, target);
	}
};

struct platform::serial_executor::impl
{
	queue_state_ptr queue;
	std::unique_ptr<worker_handle> worker;

	impl(std::string name, const platform::thread_purpose purpose) : queue(std::make_shared<queue_state>(name))
	{
		platform::worker_options options;
		options.name = std::move(name);
		options.purpose = purpose;
		worker = make_worker({queue}, std::move(options), false);
	}

	~impl() { stop(platform::pending_work::run); }

	void stop(const platform::pending_work pending)
	{
		if (worker) worker->finish(pending == platform::pending_work::run);
	}
};

struct platform::worker_thread::impl final
{
	mutable std::mutex mutex;
	std::condition_variable changed;
	core::thread_event wake_ev{true, false};
	bool woken = false;
	bool stop_flag = false;
	bool closing = false;
	std::thread thread;
	std::thread::id id;
	std::mutex join_mutex;

	bool stopping() const
	{
		std::scoped_lock lock(mutex);
		return stop_flag || closing;
	}

	bool wait(const std::chrono::milliseconds timeout)
	{
		std::unique_lock lock(mutex);
		const auto is_woken = [this]
		{
			return woken || stop_flag || closing;
		};
		if (timeout == std::chrono::milliseconds::max()) changed.wait(lock, is_woken);
		else changed.wait_for(lock, timeout, is_woken);
		if (!stop_flag && !closing) wake_ev.reset();
		return std::exchange(woken, false);
	}

	void wake()
	{
		{
			std::scoped_lock lock(mutex);
			woken = true;
			wake_ev.set();
		}
		changed.notify_all();
	}

	void request_stop()
	{
		{
			std::scoped_lock lock(mutex);
			stop_flag = true;
			wake_ev.set();
		}
		changed.notify_all();
	}

	void join()
	{
		request_stop();
		if (std::this_thread::get_id() == id) return;
		std::scoped_lock lock(join_mutex);
		if (thread.joinable()) thread.join();
	}

	void detach_if_needed()
	{
		std::scoped_lock lock(join_mutex);
		if (thread.joinable()) thread.detach();
	}

	void process_closing()
	{
		{
			std::scoped_lock lock(mutex);
			closing = true;
			wake_ev.set();
		}
		changed.notify_all();
	}
};

platform::worker::worker(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::worker::~worker() = default;

void platform::worker::stop()
{
	if (_impl) _impl->stop();
}

platform::serial_executor::serial_executor(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::serial_executor::~serial_executor() = default;

bool platform::serial_executor::post(core::move_only_function<void()> work)
{
	return _impl && place(*_impl->queue, std::move(work), placing::add, std::nullopt);
}

bool platform::serial_executor::replace(core::move_only_function<void()> work)
{
	return _impl && place(*_impl->queue, std::move(work), placing::replace, std::nullopt);
}

bool platform::serial_executor::replace_after(const std::chrono::milliseconds delay,
                                              core::move_only_function<void()> work)
{
	return _impl && place(*_impl->queue, std::move(work), placing::replace, std::max(delay, 0ms));
}

void platform::serial_executor::stop(const pending_work pending)
{
	if (_impl) _impl->stop(pending);
}

platform::worker_thread::worker_thread(std::shared_ptr<impl> state, const bool owns_thread) noexcept :
	_impl(std::move(state)), _owns_thread(owns_thread)
{
}

platform::worker_thread::~worker_thread()
{
	if (_owns_thread && _impl)
	{
		_impl->join();
		_impl->detach_if_needed();
	}
}

bool platform::worker_thread::stopping() const
{
	return _impl->stopping();
}

bool platform::worker_thread::wait(const std::chrono::milliseconds timeout)
{
	return _impl->wait(timeout);
}

void platform::worker_thread::wake()
{
	_impl->wake();
}

void platform::worker_thread::request_stop()
{
	_impl->request_stop();
}

void platform::worker_thread::stop()
{
	if (_owns_thread) _impl->join();
	else _impl->request_stop();
}

const core::thread_event& platform::worker_thread::wake_event() const
{
	return _impl->wake_ev;
}

void platform::detail::process_closing()
{
	std::vector<std::pair<std::shared_ptr<void>, void (*)(void*)>> live;

	{
		auto& r = registry();
		std::scoped_lock lock(r.mutex);
		for (const auto& watcher : r.watchers)
			if (auto c = watcher.owner.lock()) live.emplace_back(std::move(c), watcher.close);
	}

	for (const auto& [owner, close] : live) close(owner.get());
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
	std::scoped_lock lock(_state->mutex);
	return _state->items.size();
}

void platform::work_queue::close()
{
	close_queue(*_state);
}

platform::worker_ptr platform::start_worker(const std::vector<work_queue*>& queues, worker_options options)
{
	if (is_closing()) return nullptr;

	std::vector<queue_state_ptr> states;
	states.reserve(queues.size());
	for (auto* const queue : queues)
		if (queue) states.emplace_back(detail::work_queue_access::state_of(*queue));
	if (states.empty()) return nullptr;

	try
	{
		auto handle = make_worker(std::move(states), std::move(options), true);
		return worker_ptr(new worker(std::make_unique<worker::impl>(worker::impl{std::move(handle)})));
	}
	catch (const std::exception& error)
	{
		core::log("start_worker", error.what());
		return nullptr;
	}
}

platform::worker_ptr platform::start_strand(const std::vector<work_queue*>& queues, strand_options options)
{
	if (is_closing()) return nullptr;

	std::vector<queue_state_ptr> states;
	states.reserve(queues.size());
	for (auto* const queue : queues)
		if (queue) states.emplace_back(detail::work_queue_access::state_of(*queue));
	if (states.empty()) return nullptr;

	auto core = std::make_shared<strand_core>(std::move(states), std::move(options));
	core->connect();
	watch_closing(core);
	core->schedule();
	return worker_ptr(new worker(std::make_unique<worker::impl>(worker::impl{strand_handle{std::move(core)}})));
}

platform::serial_executor_ptr platform::create_serial_executor(const std::string_view name,
                                                               const thread_purpose purpose)
{
	try
	{
		return serial_executor_ptr(
			new serial_executor(std::make_unique<serial_executor::impl>(std::string(name), purpose)));
	}
	catch (const std::exception& error)
	{
		core::log("create_serial_executor", error.what());
		return nullptr;
	}
}

platform::worker_thread_ptr platform::start_thread(const std::string_view name,
                                                   core::move_only_function<void(worker_thread&)> loop,
                                                   const thread_purpose purpose)
{
	if (!loop || is_closing()) return nullptr;

	auto state = std::make_shared<worker_thread::impl>();
	watch_closing(state);
	auto handle = worker_thread_ptr(new worker_thread(state, true));
	auto* const self = handle.get();

	try
	{
		std::scoped_lock lock(state->join_mutex);
		state->thread = std::thread([state, self, name = std::string(name), loop = std::move(loop), purpose]() mutable
		{
			if (!name.empty()) core::set_thread_description(name);
			const thread_init init(purpose);

			try
			{
				loop(*self);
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
		state->id = state->thread.get_id();
	}
	catch (const std::exception& error)
	{
		core::log("start_thread", error.what());
		return nullptr;
	}

	return handle;
}
