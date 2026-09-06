// This file is part of libdesktop, a C++23 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Compiler and C runtime dialect differences between MSVC and GCC/Clang, wrapped in neutral
// core:: helpers rather than leaking platform CRT names into portable code. This declares no operating
// system facilities: those belong to platform.h and its platform_* implementations.

#pragma once

#include <cerrno>
#include <charconv>
#include <climits>
#include <clocale>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <string>
#include <string_view>

// `long` is distinct from both int32_t and int64_t under Windows LLP64 (32-bit `long`) and macOS LP64
// (where Apple defines int64_t as `long long` and uint64_t as `unsigned long long`). On Linux LP64,
// `long` *is* int64_t, so `unsigned long long` is the distinct 64-bit type instead.
#if LONG_MAX == INT64_MAX && !defined(__APPLE__)
#define CORE_LONG_IS_INT64 1
#else
#define CORE_LONG_IS_INT64 0
#endif

#ifdef _MSC_VER

#include <malloc.h>
#include <sal.h>

#else

#include <locale.h>
#if defined(__APPLE__)
#include <xlocale.h>
#endif
// The size of a block malloc gave: glibc and musl declare malloc_usable_size in <malloc.h>, which Apple's C library has
// not, declaring malloc_size in <malloc/malloc.h>.
#if __has_include(<malloc/malloc.h>)
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif

// SAL annotations document ownership and locking for MSVC's static analyser; compile away on GCC/Clang.
// NOLINTBEGIN(bugprone-reserved-identifier)
#define _Guarded_by_(lock)
#define _Requires_lock_held_(lock)
#define _When_(expr, annotes)
#define _Acquires_exclusive_lock_(lock)
#define _Releases_exclusive_lock_(lock)
#define _Acquires_shared_lock_(lock)
#define _Releases_shared_lock_(lock)
#define __in_z
#define __format_string

#define __forceinline inline __attribute__((always_inline))
// NOLINTEND(bugprone-reserved-identifier)

#endif // _MSC_VER

namespace core
{
	inline void* aligned_alloc(const size_t size, const size_t alignment) noexcept
	{
#ifdef _MSC_VER
		return ::_aligned_malloc(size, alignment);
#else
		void* result = nullptr;
		// posix_memalign requires a power-of-two multiple of sizeof(void*).
		const size_t required = alignment < sizeof(void*) ? sizeof(void*) : alignment;
		if (::posix_memalign(&result, required, size) != 0) return nullptr;
		return result;
#endif
	}

	inline void aligned_free(void* const p) noexcept
	{
#ifdef _MSC_VER
		::_aligned_free(p);
#else
		std::free(p);
#endif
	}

	inline void* aligned_realloc(void* const p, const size_t size, const size_t alignment) noexcept
	{
#ifdef _MSC_VER
		return ::_aligned_realloc(p, size, alignment);
#else
		if (p == nullptr) return aligned_alloc(size, alignment);
		if (size == 0)
		{
			std::free(p);
			return nullptr;
		}

		void* const result = aligned_alloc(size, alignment);
		if (result == nullptr) return nullptr;

#if __has_include(<malloc/malloc.h>)
		const size_t old_size = ::malloc_size(p);
#else
		const size_t old_size = ::malloc_usable_size(p);
#endif
		std::memcpy(result, p, old_size < size ? old_size : size);
		std::free(p);
		return result;
#endif
	}

	inline bool local_time(const std::time_t value, std::tm& out) noexcept
	{
#ifdef _MSC_VER
		return ::localtime_s(&out, &value) == 0;
#else
		return ::localtime_r(&value, &out) != nullptr;
#endif
	}

	namespace detail
	{
#ifdef _MSC_VER
		inline _locale_t utf8_ctype_locale() noexcept
		{
			static const _locale_t loc = ::_create_locale(LC_CTYPE, ".UTF-8");
			return loc;
		}
#else
		inline locale_t utf8_ctype_locale() noexcept
		{
			static const locale_t loc = []() noexcept
			{
				if (auto l = ::newlocale(LC_CTYPE_MASK, "C.UTF-8", static_cast<locale_t>(0))) return l;
				if (auto l = ::newlocale(LC_CTYPE_MASK, "UTF-8", static_cast<locale_t>(0))) return l;
				return ::newlocale(LC_CTYPE_MASK, "C", static_cast<locale_t>(0));
			}();
			return loc;
		}
#endif
	}

	inline int to_lower_wide(const int c) noexcept
	{
#ifdef _MSC_VER
		return static_cast<int>(::_towlower_l(static_cast<wint_t>(c), detail::utf8_ctype_locale()));
#else
		return static_cast<int>(::towlower_l(static_cast<wint_t>(c), detail::utf8_ctype_locale()));
#endif
	}

	inline int to_upper_wide(const int c) noexcept
	{
#ifdef _MSC_VER
		return static_cast<int>(::_towupper_l(static_cast<wint_t>(c), detail::utf8_ctype_locale()));
#else
		return static_cast<int>(::towupper_l(static_cast<wint_t>(c), detail::utf8_ctype_locale()));
#endif
	}

	// Parses a complete C-locale floating-point value (no leading whitespace or '+', entire view consumed,
	// no hex prefix, no range overflow/underflow). Bridges older libc++ (Xcode 16) lacking floating-point from_chars.
	template <std::floating_point T> inline bool parse_floating_point(const std::string_view text, T& out)
	{
		if (text.empty()) return false;
#if defined(_LIBCPP_VERSION) && _LIBCPP_VERSION < 200100
		const auto first = static_cast<unsigned char>(text.front());
		if (first <= ' ' || first == '+') return false;
		if (text.find('\0') != std::string_view::npos) return false;
		const auto body = text.front() == '-' ? text.substr(1) : text;
		if (body.size() >= 2 && body[0] == '0' && (body[1] == 'x' || body[1] == 'X')) return false;
		static const locale_t c_locale = ::newlocale(LC_NUMERIC_MASK, "C", static_cast<locale_t>(0));
		char stack_buf[64];
		std::string heap_buf;
		const char* src = nullptr;
		if (text.size() < sizeof(stack_buf))
		{
			std::memcpy(stack_buf, text.data(), text.size());
			stack_buf[text.size()] = '\0';
			src = stack_buf;
		}
		else
		{
			heap_buf.assign(text);
			src = heap_buf.c_str();
		}
		errno = 0;
		char* end = nullptr;
		const double parsed = std::same_as<T, float> ? static_cast<double>(::strtof_l(src, &end, c_locale))
		                                             : ::strtod_l(src, &end, c_locale);
		if (errno == ERANGE || end != src + text.size()) return false;
		out = static_cast<T>(parsed);
		return true;
#else
		const auto* const last = text.data() + text.size();
		const auto [end, ec] = std::from_chars(text.data(), last, out);
		return ec == std::errc{} && end == last;
#endif
	}
}
