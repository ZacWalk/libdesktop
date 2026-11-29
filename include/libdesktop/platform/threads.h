// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Threads: a thread's initialisation for the system, the UI thread, and waits on events.

#pragma once

#include "libdesktop/core.h"

#include <chrono>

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

	// Waits until one of events is set or timeout passes - max() waits as long as it takes - and ends at once when the
	// process closes. On the UI thread it runs the UI's tasks and messages meanwhile, since what it waits for is often
	// set by one of them. Which event was set, an auto-reset one reset as it answers; none at the timeout, or the close.
	std::optional<size_t> wait_for(const std::vector<std::reference_wrapper<const core::thread_event>>& events,
	                               std::chrono::milliseconds timeout = std::chrono::milliseconds::max());
}
