// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Threads: a thread's initialisation for the system, the UI thread, waits on events, and what may be destroyed
// in the middle of an event.

#pragma once

#include "libdesktop/core.h"

#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <new>
#include <type_traits>
#include <utility>

namespace platform
{
	// What a thread the application starts itself needs before it uses the system's shell, media, clipboard or drag
	// and drop, held for the thread's work on the thread that made it: COM on Windows - a single-threaded apartment,
	// as the shell's functions ask; the shared multithreaded one, for a worker that keeps no window; or OLE as well,
	// for a thread with windows that uses the clipboard or drag and drop - and on Linux the crash handler's stack and
	// SDL's per-thread state.
	enum class thread_purpose
	{
		shell,
		worker,
		windows
	};

	class thread_init
	{
		uint32_t _hr = 0;
		thread_purpose _purpose = thread_purpose::shell;

	public:
		thread_init();
		explicit thread_init(thread_purpose purpose);
		~thread_init();
		thread_init(const thread_init&) = delete;
		thread_init& operator=(const thread_init&) = delete;

		// Whether the thread is ready for what the purpose asks: false where COM refused it, as it does a thread
		// already in the other apartment.
		bool ready() const;
	};

	// RAII helper that registers the current thread with the Multimedia Class
	// Scheduler Service (MMCSS) as a "Pro Audio" task so it is not starved by
	// heavier CPU work (notably video decoding) - starvation of the audio thread
	// lets the WASAPI ring underrun and replay its stale contents.
	class media_thread_priority
	{
		void* _task = nullptr;

	public:
		media_thread_priority();
		// NOLINTNEXTLINE(performance-trivially-destructible): Windows' leaves the MMCSS class the thread joined
		~media_thread_priority();
	};

	// The thread the application's UI runs on. The entry point names it before anything else runs;
	// services that show system UI, such as the share sheet or a mail draft, are called on it.
	void set_ui_thread();
	bool is_ui_thread();

	// The calling thread is inside an event while one of these lives - a window's message, a task run_ui queued, a
	// timer, a frame, the idle work - and what is destroyed through destroy_after_dispatch meanwhile waits until the
	// outermost event has returned, so nothing a handler still holds on its stack goes from under it, whatever the
	// handler deletes. Scopes nest: a modal loop an event runs is inside it.
	class dispatch_scope
	{
	public:
		dispatch_scope() noexcept;
		~dispatch_scope();
		dispatch_scope(const dispatch_scope&) = delete;
		dispatch_scope& operator=(const dispatch_scope&) = delete;
	};

	// Whether the calling thread is inside a dispatch_scope.
	[[nodiscard]] bool in_dispatch() noexcept;
	// Runs destroy(object) at once outside an event, or once the outermost dispatch_scope on the calling thread has
	// ended, when what it destroys in turn goes at once.
	void destroy_after_dispatch(void* object, void (*destroy)(void*));

	namespace detail
	{
		// Whether something is still there, shared by it and by what may outlive it - a callback it guards, a borrow of
		// it - and freed with the last of them: a word in each. Begun and ended on the UI thread; a copy may be dropped
		// on any thread.
		class lifetime
		{
		public:
			lifetime() noexcept = default;
			lifetime(const lifetime& other) noexcept : _state(other._state)
			{
				if (_state) _state->holders.fetch_add(1, std::memory_order_relaxed);
			}
			lifetime(lifetime&& other) noexcept : _state(std::exchange(other._state, nullptr)) {}
			lifetime& operator=(lifetime other) noexcept
			{
				std::swap(_state, other._state);
				return *this;
			}
			~lifetime()
			{
				if (_state && _state->holders.fetch_sub(1, std::memory_order_acq_rel) == 1) delete _state;
			}

			[[nodiscard]] static lifetime begin()
			{
				lifetime begun;
				begun._state = new state;
				return begun;
			}

			// False once it has ended, and for none.
			[[nodiscard]] bool alive() const noexcept
			{
				return _state && _state->alive.load(std::memory_order_acquire);
			}

			void end() const noexcept
			{
				if (_state) _state->alive.store(false, std::memory_order_release);
			}

			// Whether it was begun, ended or not.
			explicit operator bool() const noexcept { return _state != nullptr; }

			// f, called on the UI thread, doing nothing - and answering a value-initialized result - once this has
			// ended. Like std::function, it can be called whether it is const or not, and calls f as it was given,
			// mutable or not.
			template <class F> auto guard(F f) const
			{
				struct held
				{
					mutable F f;
				};
				return [life = *this, h = held{std::move(f)}]<class... Args>(Args&&... args)
				{
					using result = std::invoke_result_t<F&, Args...>;
					if (!life.alive())
					{
						if constexpr (std::is_void_v<result>) return;
						else return result{};
					}
					return std::invoke(h.f, std::forward<Args>(args)...);
				};
			}

		private:
			struct state
			{
				std::atomic<std::uint32_t> holders{1};
				std::atomic_bool alive{true};
			};

			state* _state = nullptr;
		};
	}

	// The base of what may be destroyed in the middle of an event - a window, and in ui an element, a gesture, a frame
	// and a frame's host: deleting one then leaves it in place until the event has returned (dispatch_scope), so a
	// handler may let go of the object it is running in. Root names the kind, each a base of its own, since a virtual
	// base with a destroying delete is beyond GCC; so nothing is two kinds - a pane owns its host rather than being it. A
	// class lists the base it is deleted through first, so that base starts the object: GCC cannot see that the delete
	// finds the start itself, and warns otherwise.
	//
	// What may outlive it is made safe by it: guard(f) is a callback that does nothing once it has been let go of, and
	// borrowed<T> a reference that answers null once it has. It is let go of as it is deleted, before any wait, or as it
	// is destroyed in place.
	namespace detail
	{
		void* allocate_deferred_aligned(size_t size, std::align_val_t alignment);
		void deallocate_deferred(void* block) noexcept;
	}

#pragma push_macro("new")
#undef new
	template <class Root> class deferred_deletion
	{
	public:
		static void* operator new(const size_t size) { return ::operator new(size); }
		static void* operator new(const size_t size, const std::align_val_t alignment)
		{
			return detail::allocate_deferred_aligned(size, alignment);
		}
		static void* operator new(size_t, void* ptr) noexcept { return ptr; }
		static void operator delete(void* ptr, void*) noexcept { (void)ptr; }
		static void operator delete(void* ptr, const std::align_val_t) noexcept { detail::deallocate_deferred(ptr); }
#pragma pop_macro("new")

		static void operator delete(deferred_deletion* object, std::destroying_delete_t)
		{
			if (!object) return;
			object->let_go();
			object->released();
			destroy_after_dispatch(object, [](void* p)
			{
				auto* const self = static_cast<deferred_deletion*>(p);
				// The allocation began at the most derived object, which this base need not be.
				void* const block = dynamic_cast<void*>(self);
				self->~deferred_deletion();
				detail::deallocate_deferred(block);
			});
		}

		// f, called on the UI thread, doing nothing - and answering a value-initialized result - once this has been let
		// go of: a callback handed to what may outlive it, a menu, a popup, a dictionary, a worker's answer through
		// platform::run_ui. Like std::function, it can be called whether it is const or not, and calls f as it was
		// given, mutable or not.
		template <class F> auto guard(F f) const { return alive_token().guard(std::move(f)); }

	protected:
		deferred_deletion() noexcept = default;
		// A copy is an object of its own, which is let go of on its own.
		deferred_deletion(const deferred_deletion&) noexcept {}
		deferred_deletion& operator=(const deferred_deletion&) noexcept { return *this; }
		virtual ~deferred_deletion() { let_go(); }

		// Called as it is deleted, before any wait: what finds it by id, or calls back into what it refers to, stops
		// here, while what is running in it carries on to the end of the event.
		virtual void released() noexcept {}

	private:
		template <class R> friend const detail::lifetime& alive_token_of(const deferred_deletion<R>&);

		// Begun the first time something is guarded or borrowed, on the UI thread, and ended as this is let go of.
		const detail::lifetime& alive_token() const
		{
			if (!_alive) _alive = detail::lifetime::begin();
			return _alive;
		}

		void let_go() noexcept { _alive.end(); }

		mutable detail::lifetime _alive;
	};

	template <class Root> const detail::lifetime& alive_token_of(const deferred_deletion<Root>& object)
	{
		return object.alive_token();
	}

	// What another owns, which may be let go of first - a part a bar shows, the view a split lays out - borrowed: it
	// answers null once its owner has let go of it, so it never dangles. T is a kind of deferred_deletion; borrow and
	// reach it on the UI thread.
	template <class T> class borrowed
	{
	public:
		borrowed() noexcept = default;
		borrowed(std::nullptr_t) noexcept {}
		borrowed(T* const object) : _object(object), _alive(object ? alive_token_of(*object) : detail::lifetime{}) {}
		borrowed(T& object) : borrowed(&object) {}

		template <class U>
			requires(std::convertible_to<U*, T*> && !std::same_as<U, T>)
		borrowed(U* const object) : borrowed(static_cast<T*>(object))
		{
		}

		// What is borrowed, while its owner holds it; null once it has let go of it, or for none.
		[[nodiscard]] T* get() const noexcept { return _alive.alive() ? _object : nullptr; }

		explicit operator bool() const noexcept { return get() != nullptr; }

		// Whether this borrows object, there or not: for comparing, never for reaching it.
		[[nodiscard]] bool is(const T* const object) const noexcept { return _object == object; }

	private:
		T* _object = nullptr;
		detail::lifetime _alive;
	};

	// Waits until one of events is set or timeout passes - max() waits as long as it takes - and ends at once when the
	// process closes. On the UI thread it runs the UI's tasks and messages meanwhile, since what it waits for is often
	// set by one of them. Which event was set, an auto-reset one reset as it answers; none at the timeout, or the close.
	std::optional<size_t> wait_for(const std::vector<std::reference_wrapper<const core::thread_event>>& events,
	                               std::chrono::milliseconds timeout = std::chrono::milliseconds::max());
}
