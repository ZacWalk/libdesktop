// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the event loop and the tests ask of the audio endpoint, which owns SDL's audio subsystem.

#pragma once

#include "libdesktop/platform.h"

#include <SDL3/SDL.h>

namespace platform::sdl_detail
{
	// The event loop calls these around SDL's own life. Audio starts only between them, and end closes every output
	// and quits the audio subsystem, so SDL's own quit never frees a stream an output still holds.
	void begin_audio();
	void end_audio();

	// SDL reported a playback device gone, by its own id or an output's: the outputs on it are lost. Every audio event
	// the loop meets comes here, and the others are for nobody: a device's id is not a window's.
	void audio_event(const SDL_Event& event);

	// The SDL stream behind an output, for a test to read what was queued; null for any other output.
	SDL_AudioStream* test_audio_stream(const platform::audio_output& output);
}
