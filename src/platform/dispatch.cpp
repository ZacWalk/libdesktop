// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The dispatch scope that holds destruction back until the outermost event has returned, and the UI scope
// that drops queued work once its owner has gone.

#include "libdesktop/platform.h"

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace
{
	struct parked
	{
		void* object = nullptr;
		void (*destroy)(void*) = nullptr;
	};

	thread_local int dispatch_depth = 0;
	thread_local std::vector<parked> graveyard;

	// Over-aligned deferred_deletion objects (alignas(32)/alignas(64)) need matching std::align_val_t on delete.
	// Almost every UI object is default-aligned, so an atomic count skips the lock on the common path.
	std::atomic<size_t> over_aligned_count{0};
	std::mutex over_aligned_mutex;
	std::unordered_map<void*, std::align_val_t>& over_aligned_blocks()
	{
		static auto* const map = new std::unordered_map<void*, std::align_val_t>();
		return *map;
	}
}

void* platform::detail::allocate_deferred_aligned(const size_t size, const std::align_val_t alignment)
{
	void* const ptr = ::operator new(size, alignment);
	if (static_cast<size_t>(alignment) > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
	{
		const std::scoped_lock lock(over_aligned_mutex);
		over_aligned_blocks()[ptr] = alignment;
		over_aligned_count.fetch_add(1, std::memory_order_release);
	}
	return ptr;
}

void platform::detail::deallocate_deferred(void* const block) noexcept
{
	if (!block) return;
	if (over_aligned_count.load(std::memory_order_acquire) != 0)
	{
		std::optional<std::align_val_t> alignment;
		{
			const std::scoped_lock lock(over_aligned_mutex);
			auto& blocks = over_aligned_blocks();
			if (const auto found = blocks.find(block); found != blocks.end())
			{
				alignment = found->second;
				blocks.erase(found);
				over_aligned_count.fetch_sub(1, std::memory_order_release);
			}
		}
		if (alignment)
		{
			::operator delete(block, *alignment);
			return;
		}
	}
	::operator delete(block);
}

platform::dispatch_scope::dispatch_scope() noexcept
{
	++dispatch_depth;
}

platform::dispatch_scope::~dispatch_scope()
{
	if (dispatch_depth > 1)
	{
		--dispatch_depth;
		return;
	}

	// The outermost event has returned, so nothing of its handlers is left on the stack: what it destroyed goes now,
	// and what those destructors destroy in turn goes at once, as it would outside any event.
	dispatch_depth = 0;
	while (!graveyard.empty())
	{
		auto round = std::exchange(graveyard, {});
		for (const auto& p : round) p.destroy(p.object);
	}
}

bool platform::in_dispatch() noexcept
{
	return dispatch_depth > 0;
}

void platform::destroy_after_dispatch(void* const object, void (*const destroy)(void*))
{
	if (!object || !destroy) return;
	if (dispatch_depth > 0) graveyard.push_back({object, destroy});
	else destroy(object);
}

platform::ui_scope::ui_scope() : _alive(detail::lifetime::begin())
{
}

platform::ui_scope::~ui_scope()
{
	_alive.end();
}

bool platform::ui_scope::run_ui(core::move_only_function<void()> task) const
{
	if (!task) return false;
	return platform::run_ui([life = _alive, task = std::move(task)]() mutable
	{
		if (life.alive()) task();
	});
}
