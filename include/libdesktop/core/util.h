// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Core utility types and functions. Defines fundamental types (file_size, date_t, blob),
// memory helpers, logging, performance timers, and common utility functions used throughout the
// application.

#pragma once

#include "libdesktop/core/dialect.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <new>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// SSE2 and SSE4.2 are properties of the processor, not of the compiler. GCC and Clang carry the
// same intrinsics, and x86-64 has SSE2 in its baseline, so the only extra requirement is naming
// SSE4.2 on the one function that uses it - see DF_TARGET_SSE42 in util_simd.h.
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#define COMPILE_SIMD_INTRINSIC
#elif (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
#define COMPILE_SIMD_INTRINSIC
#endif

#if defined(_MSC_VER) && defined(_M_ARM64)
#define COMPILE_ARM_INTRINSIC
#elif (defined(__GNUC__) || defined(__clang__)) && defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
#define COMPILE_ARM_INTRINSIC
#endif

constexpr std::size_t operator""_z(const unsigned long long n)
{
	return static_cast<std::size_t>(n);
}

// Move-semantics contracts. std::is_move_constructible_v is also satisfied by a copy constructor,
// so it proves nothing; declare the role a type plays instead.
//
//   core_assert_pod       passed and stored by value, no move required.
//   core_assert_movable   relocation is noexcept, so container growth moves instead of copying.
//   core_assert_move_only as movable, and a missing std::move fails to compile rather than
//                         silently deep-copying a decoded buffer or scan result.
//
// core_assert_movable cannot be used on core::hash_map / core::hash_set or anything containing one:
// the MSVC unordered containers do not declare a noexcept move constructor.
#define core_assert_pod(T) static_assert(std::is_trivially_copyable_v<T>, #T " must remain trivially copyable")

#define core_assert_movable(T)                                                                                         \
	static_assert(std::is_nothrow_move_constructible_v<T>, #T " must be nothrow move constructible");                  \
	static_assert(std::is_nothrow_move_assignable_v<T>, #T " must be nothrow move assignable")

#define core_assert_move_only(T)                                                                                       \
	core_assert_movable(T);                                                                                            \
	static_assert(!std::is_copy_constructible_v<T>, #T " must not be copy constructible");                             \
	static_assert(!std::is_copy_assignable_v<T>, #T " must not be copy assignable")

namespace core
{
	template <class... Ts> struct overloaded : Ts...
	{
		using Ts::operator()...;
	};
	template <class... Ts> overloaded(Ts...) -> overloaded<Ts...>;

	// The application registers its name before it uses the platform layer. Core owns the stored text.
	void set_app_name(std::string_view name);
	std::string_view app_name();
	// The name a desktop knows the application by apart from the one it shows: a Linux window manager groups the
	// application's windows by it, and its launcher's file name and its Flatpak carry it, as in
	// "org.example.MyApp". Until one is set, and again after setting an empty one, it is app_file_stem().
	void set_app_id(std::string_view id);
	std::string_view app_id();

	// The message is stored rather than passed to a base constructor: std::exception(const char*)
	// is an MSVC extension and does not exist in libstdc++.
	class app_exception final : public std::exception
	{
	public:
		explicit app_exception(std::string message) : _message(std::move(message)) {}

		explicit app_exception(const char* message) : _message(message) {}

		const char* what() const noexcept override { return _message.c_str(); }

	private:
		std::string _message;
	};

	struct text_t
	{
		text_t() = default;

		text_t(const std::string_view t) : text(t) {}

		// A string literal needs its own constructor: reaching text_t through std::string_view is a
		// second user-defined conversion, which MSVC accepts and conforming compilers reject.
		text_t(const char* t) : text(t) {}

		// A copy is a snapshot of whatever translation was published when it was taken, which is what
		// the std::string this replaced already did. The atomic member is what forces them to be
		// written out.
		text_t(const text_t& other) : text(other.text), trans(other.trans.load(std::memory_order_acquire)) {}

		text_t(text_t&& other) noexcept : text(other.text), trans(other.trans.load(std::memory_order_acquire)) {}

		text_t& operator=(const text_t& other)
		{
			if (this != &other)
			{
				text = other.text;
				trans.store(other.trans.load(std::memory_order_acquire), std::memory_order_release);
			}
			return *this;
		}

		text_t& operator=(text_t&& other) noexcept
		{
			if (this != &other)
			{
				text = other.text;
				trans.store(other.trans.load(std::memory_order_acquire), std::memory_order_release);
			}
			return *this;
		}

		operator std::string_view() const { return sv(); }

		std::string_view sv() const
		{
			// Published as a pointer to storage that is never freed. A worker formatting a message while
			// the language is switched keeps a view that stays valid; a std::string assigned in place
			// would reallocate its buffer under that reader.
			const auto* const t = trans.load(std::memory_order_acquire);
			return (t == nullptr || t->empty()) ? text : std::string_view(*t);
		}

		void clear() { trans.store(nullptr, std::memory_order_release); }

		// Publishes a translation. The storage has to outlive every reader, because a worker can hold
		// the pointer across a language switch; app_text_t keeps it in _translation_storage, which is
		// appended to and never cleared.
		void publish(const std::string* translated) { trans.store(translated, std::memory_order_release); }

		const std::string* published() const { return trans.load(std::memory_order_acquire); }

		std::string_view text;
		std::atomic<const std::string*> trans{nullptr};
	};

	constexpr uint32_t sixty_four_k = 1024 * 64;
	constexpr uint32_t two_fifty_six_k = 1024 * 256;
	constexpr uint32_t one_meg = 1024 * 1024;
	constexpr uint32_t one_mega_pixel = 1024 * 1024;
	constexpr double golden_ratio = std::numbers::phi;
	constexpr uint64_t max_file_load_size = 1024ull * 1024ull * 16ull;

	class folder_path;
	class file_path;
	class date_t;
	class file_size;

	// The macro prevents release builds from evaluating assertion expressions.
#if !defined(NDEBUG) || defined(_DEBUG)
	constexpr void assert_true_impl(const bool should_be_true)
	{
		if (!should_be_true)
		{
#if defined(_MSC_VER)
			__debugbreak();
#elif defined(__clang__)
			__builtin_debugtrap();
#else
			__builtin_trap();
#endif
		}
	}
#define assert_true(should_be_true) assert_true_impl(should_be_true)
#else
	constexpr void assert_true_impl()
	{
	}

#define assert_true(should_be_true) assert_true_impl()
#endif // !defined(NDEBUG) || defined(_DEBUG)

	struct free_delete
	{
		static void operator()(void* x) noexcept { core::aligned_free(x); }
	};

	template <typename T> using unique_alloc_ptr = std::unique_ptr<T, free_delete>;

	template <typename T> unique_alloc_ptr<T> unique_alloc(const size_t alloc_size)
	{
		if (alloc_size > std::numeric_limits<size_t>::max() - 16) return {};
		return std::unique_ptr<T, free_delete>(static_cast<T*>(core::aligned_alloc(alloc_size + 16, 16)));
	}

	template <typename T, typename F> class releaser
	{
	public:
		releaser(T* ptr, F destroy_func) noexcept(std::is_nothrow_move_constructible_v<F>) :
			ptr_(ptr), destroy_func_(std::move(destroy_func))
		{
		}

		~releaser() { destroy_func_(ptr_); }

		T* get() const noexcept { return ptr_; }

		releaser(const releaser&) = delete;
		releaser& operator=(const releaser&) = delete;
		releaser(releaser&&) = delete;
		releaser& operator=(releaser&&) = delete;

	private:
		T* ptr_;
		F destroy_func_;
	};

	// Zero-overhead scope guard: no std::function, no allocation, inlinable.
	template <typename F> class scope_exit
	{
	public:
		explicit scope_exit(F f) : _f(std::move(f)) {}

		~scope_exit() { _f(); }

		scope_exit(const scope_exit&) = delete;
		scope_exit& operator=(const scope_exit&) = delete;
		scope_exit(scope_exit&&) = delete;
		scope_exit& operator=(scope_exit&&) = delete;

	private:
		F _f;
	};

	// Non-owning, zero-allocation callable reference for synchronous callbacks such as tree walks.
	template <typename Signature> class function_ref;

	template <typename R, typename... Args> class function_ref<R(Args...)>
	{
		union storage_t
		{
			void* obj = nullptr;
			void (*fn)();
		};

		storage_t _storage{};
		R (*_thunk)(storage_t, Args...) = nullptr;

	public:
		constexpr function_ref() noexcept = default;
		constexpr function_ref(std::nullptr_t) noexcept {}

		constexpr function_ref(R (*fn)(Args...)) noexcept
		{
			if (fn)
			{
				_storage.fn = reinterpret_cast<void (*)()>(fn);
				_thunk = [](const storage_t s, Args... args) -> R
				{
					return reinterpret_cast<R (*)(Args...)>(s.fn)(std::forward<Args>(args)...);
				};
			}
		}

		template <typename F>
			requires(!std::is_same_v<std::remove_cvref_t<F>, function_ref> &&
		             !std::is_same_v<std::remove_cvref_t<F>, std::nullptr_t> && std::is_invocable_r_v<R, F&, Args...>)
		constexpr function_ref(F&& f) noexcept
		{
			_storage.obj = const_cast<void*>(static_cast<const void*>(std::addressof(f)));
			_thunk = [](const storage_t s, Args... args) -> R
			{
				using Fn = std::remove_reference_t<F>;
				if constexpr (std::is_void_v<R>)
				{
					std::invoke(*static_cast<Fn*>(s.obj), std::forward<Args>(args)...);
				}
				else
				{
					return std::invoke(*static_cast<Fn*>(s.obj), std::forward<Args>(args)...);
				}
			};
		}

		constexpr explicit operator bool() const noexcept { return _thunk != nullptr; }

		R operator()(Args... args) const { return _thunk(_storage, std::forward<Args>(args)...); }
	};

#if defined(__cpp_lib_move_only_function) && __cpp_lib_move_only_function >= 202110L
	// Thin wrapper over C++23 std::move_only_function that normalises an empty std::function into an empty
	// move_only_function instead of wrapping an empty callable whose invocation throws std::bad_function_call.
	template <typename Signature> class move_only_function;

	template <typename R, typename... Args>
	class move_only_function<R(Args...)> : public std::move_only_function<R(Args...)>
	{
		using base = std::move_only_function<R(Args...)>;

		template <class T> struct is_std_function : std::false_type
		{
		};
		template <class S> struct is_std_function<std::function<S>> : std::true_type
		{
		};

	public:
		using base::base;
		using base::operator=;
		using base::operator bool;
		using base::operator();

		constexpr move_only_function() noexcept = default;
		move_only_function(move_only_function&&) noexcept = default;
		move_only_function& operator=(move_only_function&&) noexcept = default;
		move_only_function(const move_only_function&) = delete;
		move_only_function& operator=(const move_only_function&) = delete;

		template <typename F, typename Fn = std::decay_t<F>>
			requires(is_std_function<Fn>::value && std::constructible_from<base, F>)
		move_only_function(F&& f) : base(f ? base(std::forward<F>(f)) : base{})
		{
		}

		template <typename F, typename Fn = std::decay_t<F>>
			requires(is_std_function<Fn>::value && std::constructible_from<base, F>)
		move_only_function& operator=(F&& f)
		{
			base::operator=(f ? base(std::forward<F>(f)) : base{});
			return *this;
		}
	};
#else
#pragma push_macro("new")
#undef new
	// Move-only, small-buffer-optimized fallback for standard libraries that do not yet ship std::move_only_function
	// (e.g. older AppleClang libc++). Accepts move-only callables without heap allocation up to 32 bytes.
	template <typename Signature> class move_only_function;

	template <typename R, typename... Args> class move_only_function<R(Args...)>
	{
		static constexpr size_t sbo_size = 32;
		static constexpr size_t sbo_align = alignof(std::max_align_t);

		struct ops_t
		{
			R (*invoke)(void*, Args...);
			void (*move)(void* dst, void* src) noexcept;
			void (*destroy)(void*) noexcept;
		};

		alignas(sbo_align) unsigned char _storage[sbo_size]{};
		const ops_t* _ops = nullptr;

		template <class F>
		static constexpr bool is_inline = sizeof(F) <= sbo_size && alignof(F) <= sbo_align &&
		                                  std::is_nothrow_move_constructible_v<F>;

		template <class F> static const ops_t* ops_for() noexcept
		{
			if constexpr (is_inline<F>)
			{
				static constexpr ops_t ops{
					[](void* p, Args... args) -> R
				{
					if constexpr (std::is_void_v<R>)
						std::invoke(*std::launder(static_cast<F*>(p)), std::forward<Args>(args)...);
					else return std::invoke(*std::launder(static_cast<F*>(p)), std::forward<Args>(args)...);
				},
					[](void* dst, void* src) noexcept
				{
					auto* s = std::launder(static_cast<F*>(src));
					::new (dst) F(std::move(*s));
					s->~F();
				},
					[](void* p) noexcept { std::launder(static_cast<F*>(p))->~F(); },
				};
				return &ops;
			}
			else
			{
				static constexpr ops_t ops{
					[](void* p, Args... args) -> R
				{
					auto* fn = *std::launder(static_cast<F**>(p));
					if constexpr (std::is_void_v<R>) std::invoke(*fn, std::forward<Args>(args)...);
					else return std::invoke(*fn, std::forward<Args>(args)...);
				},
					[](void* dst, void* src) noexcept
				{
					auto** s = std::launder(static_cast<F**>(src));
					::new (dst) F*(*s);
					*s = nullptr;
				},
					[](void* p) noexcept
				{
					auto** s = std::launder(static_cast<F**>(p));
					delete *s;
				},
				};
				return &ops;
			}
		}

		void reset() noexcept
		{
			if (_ops)
			{
				_ops->destroy(_storage);
				_ops = nullptr;
			}
		}

	public:
		constexpr move_only_function() noexcept = default;
		constexpr move_only_function(std::nullptr_t) noexcept {}

		move_only_function(const move_only_function&) = delete;
		move_only_function& operator=(const move_only_function&) = delete;

		move_only_function(move_only_function&& other) noexcept : _ops(std::exchange(other._ops, nullptr))
		{
			if (_ops) _ops->move(_storage, other._storage);
		}

		move_only_function& operator=(move_only_function&& other) noexcept
		{
			if (this != &other)
			{
				reset();
				_ops = std::exchange(other._ops, nullptr);
				if (_ops) _ops->move(_storage, other._storage);
			}
			return *this;
		}

		move_only_function& operator=(std::nullptr_t) noexcept
		{
			reset();
			return *this;
		}

		template <typename F, typename Fn = std::decay_t<F>>
			requires(!std::is_same_v<Fn, move_only_function> && !std::is_same_v<Fn, std::nullptr_t> &&
		             std::is_invocable_r_v<R, Fn&, Args...>)
		move_only_function(F&& f)
		{
			if constexpr (std::is_pointer_v<Fn> || std::is_member_pointer_v<Fn>)
			{
				if (!f) return;
			}
			else if constexpr (requires { static_cast<bool>(f); } && std::is_same_v<Fn, std::function<R(Args...)>>)
			{
				if (!f) return;
			}
			if constexpr (is_inline<Fn>) ::new (_storage) Fn(std::forward<F>(f));
			else ::new (_storage) Fn*(new Fn(std::forward<F>(f)));
			_ops = ops_for<Fn>();
		}

		~move_only_function() { reset(); }

		[[nodiscard]] explicit operator bool() const noexcept { return _ops != nullptr; }

		R operator()(Args... args) { return _ops->invoke(_storage, std::forward<Args>(args)...); }
	};
#pragma pop_macro("new")
#endif

	// Standard C++23 expected / unexpected for explicit value-or-error returns.
	using std::expected;
	using std::unexpected;

	using log_sink = void (*)(std::string_view line);
	void set_log_sink(log_sink sink);
	// Hears every line the log is written as it is written, beside the sink: an application that keeps the latest
	// lines for itself. Called holding the log's lock, so it must be quick and must not log. Null for none.
	void set_log_observer(log_sink observer);

	void log(std::string_view context, std::string_view message);
	// The text with the account name left out of every path in it: the folder after `\users\`, `/users/` or
	// `/home/` becomes `%user%`. The log does this to each line, since it is attached to support reports and crash
	// uploads; text that goes the same way does it too.
	std::string scrub_user_identity(std::string_view text);
	// For messages a codec can emit once per scanned item. Each distinct message reaches the log once.
	void log_once(std::string_view context, std::string_view message);
	void trace(std::string_view message);
	// The application's name in lower case: the stem of the files, folders and temporary names the
	// foundation and the platform layer make for it.
	std::string_view app_file_stem();

	// The one clock: steady, from an arbitrary start, in seconds, whole milliseconds or whole microseconds. Every
	// timer, frame, step, animation, idle measure and log time reads it.
	double now();
	int64_t now_ms();
	int64_t now_us();

	// Session-aggregate performance diagnostics. Counters only: they publish no state, nothing
	// branches on their value, and they are read once at exit after the worker queues have drained.
	// Increments are relaxed and arrive from every execution context, so no single-context owner
	// exists and no ordering guarantee is needed - only the totals matter.

	inline void bump(std::atomic_uint64_t& counter, const uint64_t n = 1)
	{
		counter.fetch_add(n, std::memory_order_relaxed);
	}

	inline void bump(std::atomic_uint32_t& counter)
	{
		counter.fetch_add(1, std::memory_order_relaxed);
	}

	inline void record_peak(std::atomic_uint32_t& peak, const uint32_t value)
	{
		auto current = peak.load(std::memory_order_relaxed);
		while (value > current && !peak.compare_exchange_weak(current, value, std::memory_order_relaxed))
		{
		}
	}

	struct latency_counters
	{
		std::atomic_uint64_t over_16ms = 0;
		std::atomic_uint64_t over_50ms = 0;
		std::atomic_uint64_t over_100ms = 0;
	};

	inline void record_latency(latency_counters& counters, const uint64_t elapsed_us)
	{
		if (elapsed_us >= 16'667) bump(counters.over_16ms);
		if (elapsed_us >= 50'000) bump(counters.over_50ms);
		if (elapsed_us >= 100'000) bump(counters.over_100ms);
	}

	// Totals answer "where did the session spend its time"; the paired maximum answers "did any
	// single occurrence stall a thread", which an average hides.
	class perf_timer
	{
		std::atomic_uint64_t& _total_us;
		std::atomic_uint32_t* const _max_us;
		latency_counters* const _latency;
		const int64_t _start = now_us();

	public:
		explicit perf_timer(std::atomic_uint64_t& total_us, std::atomic_uint32_t* max_us = nullptr,
		                    latency_counters* latency = nullptr) noexcept :
			_total_us(total_us), _max_us(max_us), _latency(latency)
		{
		}

		~perf_timer()
		{
			const auto elapsed = static_cast<uint64_t>(now_us() - _start);
			bump(_total_us, elapsed);
			if (_max_us) record_peak(*_max_us, static_cast<uint32_t>(std::min<uint64_t>(elapsed, UINT32_MAX)));
			if (_latency) record_latency(*_latency, elapsed);
		}

		perf_timer(const perf_timer&) = delete;
		perf_timer& operator=(const perf_timer&) = delete;
		perf_timer(perf_timer&&) = delete;
		perf_timer& operator=(perf_timer&&) = delete;
	};

	class measure_ms
	{
		int& _ms;
		int64_t _start = 0;

	public:
		measure_ms(int& ms) : _ms(ms), _start(now_ms()) {}

		~measure_ms()
		{
			const auto t = now_ms() - _start;
			// average if existing value
			_ms = static_cast<int>(_ms == 0 ? t : (_ms + t) / 2);
		}
	};

	constexpr uint32_t byte_clamp(const int n)
	{
		return n > 255 ? 255u : n < 0 ? 0u : static_cast<uint32_t>(n);
	}

	constexpr uint32_t byte_clamp(const uint32_t n)
	{
		return n > 255u ? 255u : n;
	}

	constexpr int round_up(const int i, const int d)
	{
		return i % d ? i / d + 1 : i / d;
	}

	inline int round_up(const float d)
	{
		if (!std::isnormal(d)) return 0;
		return static_cast<int>(d < 0.0f ? std::floor(d) : std::ceil(d));
	}

	// Round half away from zero. The hand-rolled form this replaced inverted negatives:
	// round(-100.6) gave -100 and round(-100.4) gave -101.
	inline int32_t round(const double d)
	{
		if (!std::isnormal(d)) return 0;
		return static_cast<int32_t>(std::round(d));
	}

	inline int64_t round64(const double d)
	{
		if (!std::isnormal(d)) return 0;
		return static_cast<int64_t>(std::round(d));
	}

	inline int round(const float d)
	{
		if (!std::isnormal(d)) return 0;
		return static_cast<int>(std::round(d));
	}

	constexpr int round(const int i, const int d)
	{
		return (i + d / 2) / d;
	}

	constexpr uint64_t round64(const uint64_t i, const uint64_t d)
	{
		return (i + d / 2) / d;
	}

	constexpr int64_t round64(const int64_t i, const int64_t d)
	{
		return (i + d / 2) / d;
	}

	constexpr bool in_range(const uint8_t* section, const size_t section_size, const uint8_t* limit,
	                        const size_t limit_size)
	{
		return section >= limit && section + section_size <= limit + limit_size;
	}

	// Returns true if x is in range [low..high], else false
	constexpr bool in_range(const int low, const int high, const int x)
	{
		return low <= x && high >= x;
	}

	constexpr int64_t mul_div(const int64_t n64, const int64_t num64, const int64_t den64)
	{
		return den64 ? (n64 * num64 + den64 / 2) / den64 : -1;
	}

	constexpr int mul_div(const int32_t n, const int32_t num, const int32_t den)
	{
		if (in_range(INT16_MIN, INT16_MAX, n) && in_range(INT16_MIN, INT16_MAX, num))
		{
			return den ? (n * num + den / 2) / den : -1;
		}

		const int64_t n64 = n;
		const int64_t num64 = num;
		const int64_t den64 = den;

		return static_cast<int>(mul_div(n64, num64, den64));
	}

	template <typename FloatingPoint> constexpr FloatingPoint fabs(FloatingPoint x)
	{
		return x >= 0 ? x : x < 0 ? -x : 0;
	}

	constexpr bool equiv(const double x, const double y, const double epsilon = std::numeric_limits<double>::epsilon())
	{
		return fabs(x - y) <= epsilon;
	}

	constexpr bool equiv(const float x, const float y)
	{
		return fabs(x - y) <= std::numeric_limits<float>::epsilon();
	}

	constexpr bool is_zero(const float x)
	{
		return fabs(x) <= std::numeric_limits<float>::epsilon();
	}

	constexpr bool is_zero(const double x)
	{
		return fabs(x) <= std::numeric_limits<double>::epsilon();
	}

	struct no_copy
	{
		no_copy(const no_copy&) = delete;
		no_copy& operator=(const no_copy&) = delete;

	protected:
		constexpr no_copy() noexcept = default;
		~no_copy() noexcept = default;
	};

	static constexpr int max_blob_size = 1024 * 1024 * 100;

	// Skips value-initialization. Blob buffers are sized then immediately overwritten by a
	// read or decode, so the implicit zero-fill is a wasted pass over every byte.
	// Any blob sized this way MUST be fully written, or trimmed to what was written.
	template <typename T> struct default_init_allocator : std::allocator<T>
	{
		using std::allocator<T>::allocator;

		template <typename U> struct rebind
		{
			using other = default_init_allocator<U>;
		};

		template <typename U> void construct(U* p) noexcept(std::is_nothrow_default_constructible_v<U>)
		{
			::new (static_cast<void*>(p)) U;
		}

		template <typename U, typename... Args> void construct(U* p, Args&&... args)
		{
			std::allocator_traits<std::allocator<T>>::construct(static_cast<std::allocator<T>&>(*this), p,
			                                                    std::forward<Args>(args)...);
		}
	};

	// A move-only byte buffer. Blobs hold decoded images, file contents and metadata blocks, so an
	// accidental copy is an unbounded allocation plus a full memcpy on a hot path. Copying is spelled
	// clone() so it cannot happen silently; everything else forwards to the underlying vector.
	//
	// The storage deliberately uses the standard vector allocator. Encoders and decoders commonly
	// already own their bytes in a std::vector<uint8_t>; taking that vector by rvalue is then a
	// pointer-and-size move rather than a second allocation and memcpy. Blobs sized for an in-place
	// read still have the same value-initialized std::vector semantics as the adopted storage.
	class blob
	{
	public:
		using storage = std::vector<uint8_t>;
		using value_type = uint8_t;
		using size_type = storage::size_type;
		using iterator = storage::iterator;
		using const_iterator = storage::const_iterator;

		blob() noexcept = default;
		~blob() noexcept = default;

		blob(blob&&) noexcept = default;
		blob& operator=(blob&&) noexcept = default;

		blob(const blob&) = delete;
		blob& operator=(const blob&) = delete;

		explicit blob(const size_type n) : _v(n) {}

		blob(const size_type n, const uint8_t fill) : _v(n, fill) {}

		// Takes ownership of the vector's allocation. The source is left in the usual valid,
		// unspecified moved-from state and no bytes are copied.
		explicit blob(storage&& bytes) noexcept : _v(std::move(bytes)) {}

		blob(const std::initializer_list<uint8_t> il) : _v(il) {}

		template <typename Iter> blob(Iter first, Iter last) : _v(first, last) {}

		blob clone() const
		{
			blob result;
			result._v = _v;
			return result;
		}

		uint8_t* data() noexcept { return _v.data(); }
		const uint8_t* data() const noexcept { return _v.data(); }
		size_type size() const noexcept { return _v.size(); }
		size_type capacity() const noexcept { return _v.capacity(); }
		bool empty() const noexcept { return _v.empty(); }

		iterator begin() noexcept { return _v.begin(); }
		iterator end() noexcept { return _v.end(); }
		const_iterator begin() const noexcept { return _v.begin(); }
		const_iterator end() const noexcept { return _v.end(); }
		const_iterator cbegin() const noexcept { return _v.cbegin(); }
		const_iterator cend() const noexcept { return _v.cend(); }

		uint8_t& operator[](const size_type i) noexcept { return _v[i]; }
		const uint8_t& operator[](const size_type i) const noexcept { return _v[i]; }
		uint8_t& front() noexcept { return _v.front(); }
		const uint8_t& front() const noexcept { return _v.front(); }
		uint8_t& back() noexcept { return _v.back(); }
		const uint8_t& back() const noexcept { return _v.back(); }

		void clear() noexcept { _v.clear(); }
		void resize(const size_type n) { _v.resize(n); }
		void resize(const size_type n, const uint8_t fill) { _v.resize(n, fill); }
		void reserve(const size_type n) { _v.reserve(n); }
		void shrink_to_fit() { _v.shrink_to_fit(); }
		void push_back(const uint8_t v) { _v.push_back(v); }
		void pop_back() { _v.pop_back(); }
		void swap(blob& other) noexcept { _v.swap(other._v); }

		template <typename... Args> auto insert(Args&&... args) { return _v.insert(std::forward<Args>(args)...); }

		template <typename... Args> auto erase(Args&&... args) { return _v.erase(std::forward<Args>(args)...); }

		template <typename... Args> void assign(Args&&... args) { _v.assign(std::forward<Args>(args)...); }

		friend bool operator==(const blob& a, const blob& b) { return a._v == b._v; }
		friend bool operator!=(const blob& a, const blob& b) { return a._v != b._v; }

	private:
		storage _v;
	};

	struct cspan
	{
		const uint8_t* data = nullptr;
		size_t size = 0;

		cspan() noexcept = default;
		~cspan() noexcept = default;
		cspan(const cspan&) noexcept = default;
		cspan& operator=(const cspan&) noexcept = default;
		cspan(cspan&&) noexcept = default;
		cspan& operator=(cspan&&) noexcept = default;

		cspan(const uint8_t* d, const size_t s) noexcept : data(d), size(s) {}

		cspan(const blob& b) noexcept : data(b.data()), size(b.size()) {}

		bool operator>(const size_t other) const { return size > other; }

		// Compare in the wider type: truncating size to int reinterprets a large span as a negative
		// number, and this overload is the only bound in front of several unchecked parser reads.
		bool operator>(const int other) const { return other < 0 || size > static_cast<size_t>(other); }

		const uint8_t* begin() const { return data; }

		const uint8_t* end() const { return data + size; }

		cspan sub(const size_t pos) const
		{
			// Clamped: an over-long pos would otherwise wrap size and answer a span past the end.
			const auto n = pos < size ? pos : size;
			cspan result;
			result.data = data + n;
			result.size = size - n;
			return result;
		}

		bool empty() const { return size == 0 || data == nullptr; }
	};

	// CRC-32C (Castagnoli), with the processor's CRC instruction where it has one. A running value
	// starts at crc32c_init and its caller inverts the result; the one-shot forms do both.
	constexpr uint32_t crc32c_init = 0xFFFFFFFFu;
	uint32_t crc32c(const void* data, size_t len);
	uint32_t crc32c(uint32_t crc, const void* data, size_t len);
	uint32_t crc32c(std::string_view sv);

	struct span
	{
		uint8_t* data = nullptr;
		size_t size = 0;

		span() noexcept = default;
		~span() noexcept = default;
		span(const span&) noexcept = default;
		span& operator=(const span&) noexcept = default;
		span(span&&) noexcept = default;
		span& operator=(span&&) noexcept = default;

		span(uint8_t* d, const size_t s) noexcept : data(d), size(s) {}

		span(blob& b) noexcept : data(b.data()), size(b.size()) {}

		bool operator>(const size_t other) const { return size > other; }

		bool operator>(const int other) const { return other < 0 || size > static_cast<size_t>(other); }

		span sub(const size_t pos) const
		{
			// Clamped: an over-long pos would otherwise wrap size and answer a span past the end.
			const auto n = pos < size ? pos : size;
			span result;
			result.data = data + n;
			result.size = size - n;
			return result;
		}

		operator bool() const { return size > 0 && data; }

		operator cspan() const { return {data, size}; }

	private:
		span operator+(int) const;
	};

#pragma pack(push, 1)

	struct xy8
	{
		int16_t x, y;

		xy8() noexcept = default;
		constexpr xy8& operator=(const xy8&) noexcept = default;
		constexpr xy8& operator=(xy8&&) noexcept = default;
		constexpr xy8(const xy8&) noexcept = default;
		constexpr xy8(xy8&&) noexcept = default;

		constexpr xy8(const uint8_t xx, const uint8_t yy) : x(xx), y(yy) {}

		constexpr static xy8 make(const uint8_t xx, const uint8_t yy)
		{
			const xy8 result = {xx, yy};
			return result;
		}

		constexpr bool operator==(const xy8 other) const { return x == other.x && y == other.y; }

		constexpr bool operator!=(const xy8 other) const { return x != other.x || y != other.y; }

		static xy8 parse(std::string_view r);
		std::string str() const;
	};

#pragma pack(pop)

	struct xy16
	{
		int16_t x, y;

		xy16() noexcept = default;
		constexpr xy16& operator=(const xy16&) noexcept = default;
		constexpr xy16& operator=(xy16&&) noexcept = default;
		constexpr xy16(const xy16&) noexcept = default;
		constexpr xy16(xy16&&) noexcept = default;

		constexpr xy16(const int16_t xx, const int16_t yy) : x(xx), y(yy) {}

		constexpr static xy16 make(const int16_t xx, const int16_t yy) noexcept
		{
			const xy16 result = {xx, yy};
			return result;
		}

		friend auto operator<=>(const xy16&, const xy16&) = default;
	};

	struct xy32
	{
		int32_t x, y;
		static xy32 null;

		xy32() noexcept = default;
		constexpr xy32& operator=(const xy32&) noexcept = default;
		constexpr xy32& operator=(xy32&&) noexcept = default;
		constexpr xy32(const xy32&) noexcept = default;
		constexpr xy32(xy32&&) noexcept = default;

		constexpr xy32(const int32_t xx, const int32_t yy) : x(xx), y(yy) {}

		constexpr static xy32 make(const int32_t xx, const int32_t yy)
		{
			const xy32 result = {xx, yy};
			return result;
		}

		constexpr static xy32 make(const uint32_t xx, const uint32_t yy)
		{
			const xy32 result = {static_cast<int32_t>(xx), static_cast<int32_t>(yy)};
			return result;
		}

		static xy32 parse(std::string_view r);

		constexpr operator xy16() const { return xy16::make(static_cast<int16_t>(x), static_cast<int16_t>(y)); }

		constexpr bool is_empty() const { return x == 0 && y == 0; }

		std::string str() const;

		friend auto operator<=>(const xy32&, const xy32&) = default;
	};

	class file_size
	{
	public:
		uint64_t _i = 0;

		constexpr file_size() noexcept = default;

		constexpr explicit file_size(const uint32_t d) noexcept : _i(d) {}

		constexpr explicit file_size(const uint64_t i) noexcept : _i(i) {}

		constexpr explicit file_size(const int64_t i) noexcept : _i(i) {}

		constexpr explicit file_size(const int32_t i) noexcept : _i(static_cast<uint64_t>(i)) {}

		constexpr explicit file_size(const float f) noexcept : _i(static_cast<uint64_t>(f)) {}

		constexpr explicit file_size(const double d) noexcept : _i(static_cast<uint64_t>(d)) {}

#if !CORE_LONG_IS_INT64
		constexpr explicit file_size(const long i) noexcept : _i(static_cast<uint64_t>(i)) {}

		constexpr explicit file_size(const unsigned long i) noexcept : _i(static_cast<uint64_t>(i)) {}
#endif

		constexpr file_size(const file_size&) noexcept = default;
		constexpr file_size& operator=(const file_size&) noexcept = default;
		constexpr file_size(file_size&&) noexcept = default;
		constexpr file_size& operator=(file_size&&) noexcept = default;

		constexpr file_size& operator=(const uint32_t s) noexcept
		{
			_i = s;
			return *this;
		}

		constexpr file_size& operator=(const uint64_t s) noexcept
		{
			_i = s;
			return *this;
		}

		constexpr file_size operator+(const file_size other) const noexcept { return file_size(_i + other._i); }

		constexpr file_size operator-(const file_size other) const noexcept { return file_size(_i - other._i); }

		constexpr file_size operator/(const size_t other) const noexcept { return file_size(_i / other); }

		constexpr file_size& operator+=(const file_size other) noexcept
		{
			_i += other._i;
			return *this;
		}

		constexpr void clear() { _i = 0; }

		constexpr bool is_empty() const { return _i == 0; }

		constexpr bool is_valid() const { return _i != 0; }

		friend auto operator<=>(const file_size&, const file_size&) = default;

		constexpr int to_int() const { return static_cast<int>(_i); }

		constexpr uint64_t to_int64() const { return _i; }

		constexpr float to_float() const { return static_cast<float>(_i); }

		static file_size null;
	};

	// A size in the largest unit it fills a fifth of, to one decimal place.
	struct size_rounded
	{
		std::string_view unit;
		std::string_view short_unit;
		uint64_t n = 0;
		uint64_t dec = 0;
		uint64_t div = 0;
		int rounded = 0;

		uint64_t total() const { return n * div + dec * div / 10; }
	};

	size_rounded round_size(uint64_t s);

	struct count_and_size
	{
		uint64_t count = 0;
		file_size size;

		count_and_size operator+(const count_and_size other) const { return {count + other.count, size + other.size}; }

		count_and_size operator+=(const count_and_size other)
		{
			count += other.count;
			size += other.size;
			return *this;
		}

		void add(const file_size& s)
		{
			++count;
			size += s;
		}

		friend bool operator==(const count_and_size&, const count_and_size&) = default;
	};

	// In-flight gauges answer "is anything of this kind running". Nothing reads the count itself, so
	// entering needs no ordering; leaving still releases, and because every leave is an RMW they form
	// one release sequence, so a reader that sees zero has synchronized with all of them. That is the
	// guarantee seq_cst was providing here, kept at the price ARM64 charges for it rather than double.
	inline void gauge_enter(std::atomic_int& gauge) noexcept
	{
		gauge.fetch_add(1, std::memory_order_relaxed);
	}

	inline void gauge_leave(std::atomic_int& gauge) noexcept
	{
		gauge.fetch_sub(1, std::memory_order_release);
	}

	class scope_locked_inc final : public no_copy
	{
		std::atomic_int& _i;

	public:
		scope_locked_inc(std::atomic_int& i) : _i(i) { gauge_enter(_i); }

		~scope_locked_inc() { gauge_leave(_i); }
	};

	struct int_counter
	{
		int i = 0;

		void operator++() { i++; }

		void operator+=(const int n) { i += n; }

		int_counter& operator=(const int n)
		{
			i = n;
			return *this;
		}

		operator int() const { return i; }
	};

	class cancel_token
	{
		static std::atomic_int empty;
		std::atomic_int* version = nullptr;
		std::atomic_bool* flag = nullptr;
		int job_version = 0;

	public:
		bool is_cancelled() const
		{
			return (flag && flag->load(std::memory_order_relaxed)) ||
			       (version && job_version != version->load(std::memory_order_relaxed));
		}

		~cancel_token() noexcept = default;
		cancel_token& operator=(const cancel_token& other) noexcept = delete;
		cancel_token& operator=(cancel_token&& other) noexcept = delete;
		cancel_token(const cancel_token& other) noexcept = default;
		cancel_token(cancel_token&& other) noexcept = default;

		cancel_token() noexcept : version(&empty)
		{
			// empty version
		}

		cancel_token(std::atomic_int& v) : version(&v)
		{
			job_version = version->fetch_add(1, std::memory_order_relaxed) + 1;
		}

		static cancel_token current(std::atomic_int& v)
		{
			cancel_token result;
			result.version = &v;
			result.job_version = v.load(std::memory_order_relaxed);
			return result;
		}

		cancel_token(std::atomic_bool& f) : flag(&f) {}
	};

	constexpr uint32_t byteswap32(const uint32_t n) noexcept
	{
		return std::byteswap(n);
	}

	// Callers pass an offset into a file buffer, so the address carries no alignment guarantee.
	inline uint32_t byteswap32(const uint8_t* addr) noexcept
	{
		uint32_t n;
		std::memcpy(&n, addr, sizeof(n));
		return std::byteswap(n);
	}

	constexpr uint16_t byteswap16(const uint16_t n) noexcept
	{
		return std::byteswap(n);
	}

	inline uint16_t byteswap16(const uint8_t* addr) noexcept
	{
		uint16_t n;
		std::memcpy(&n, addr, sizeof(n));
		return std::byteswap(n);
	}

	std::string url_extract(std::string_view text);

	// Where text names a web page or a mail address - http://, https:// or mailto: at the start of a word - in reading
	// order. Each runs to the space, quote or angle bracket after it, less the punctuation that ends a sentence around
	// it and a closing bracket it did not open.
	struct url_range
	{
		size_t start = 0;
		size_t end = 0;
	};

	std::vector<url_range> url_ranges(std::string_view text);

	// Every distinct link url_ranges finds, in source order, so a caller can offer a choice rather than the first hit.
	std::vector<std::string> url_extract_all(std::string_view text);

	inline std::string url_encode(const std::string_view url)
	{
		std::string result;

		for (const auto c : url)
		{
			if ((48 <= c && c <= 57) ||  // 0-9
			    (65 <= c && c <= 90) ||  // ABC...XYZ
			    (97 <= c && c <= 122) || // abc...xyz
			    c == '~' || c == '-' || c == '_' || c == '.')
			{
				result += c;
			}
			else
			{
				static constexpr auto chars = "0123456789ABCDEF";

				result += '%';
				result += chars[(c & 0xF0) >> 4];
				result += chars[c & 0x0F];
			}
		}

		return result;
	}
} // namespace

template <> struct std::formatter<core::text_t, char> : std::formatter<std::string_view, char>
{
	auto format(const core::text_t& t, std::format_context& ctx) const
	{
		return std::formatter<std::string_view, char>::format(t.sv(), ctx);
	}
};

// Helper for formatting with runtime format strings (e.g. text_t).
// Takes args by value so temporaries can be passed to std::make_format_args.
template <class... Args> std::string str_format(const std::string_view fmt, Args... args)
{
	return std::vformat(fmt, std::make_format_args(args...));
}
