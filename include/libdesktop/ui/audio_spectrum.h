// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Audio spectrum visualization using a 512-sample Hann-windowed FFT, 64 logarithmic
// frequency bars with attack/release animation, and GPU/software vertex-buffer bar rendering.

#pragma once

#include "libdesktop/render.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>

namespace ui
{
	class audio_spectrum final : core::no_copy
	{
	public:
		static constexpr uint32_t fft_size_log = 9u;
		static constexpr uint32_t fft_size = 1u << fft_size_log;
		static constexpr int bar_count = 64;
		static constexpr double animation_lead = 0.030;
		static constexpr double attack_seconds = 0.025;
		static constexpr double release_seconds = 0.150;
		static constexpr uint32_t min_sample_bytes = fft_size * 4;

		struct frame
		{
			int data[2][bar_count]{};
			double time = 0.0;

			explicit frame(double t = 0.0) noexcept : time(t) {}

			void include_peak(const frame& other) noexcept;
			bool animate(const frame& latest, const frame& peak, double elapsed);
			bool at_rest() const noexcept;
			bool operator<(const frame& other) const noexcept { return time < other.time; }
		};

		audio_spectrum() = default;

		// Interleaved 16-bit stereo samples whose first sample is heard at `time`. Returns how many
		// sample pairs were consumed; trailing pairs shorter than fft_size remain for the caller.
		size_t update(const int16_t* stereo, size_t frames, int sample_rate, double time);

		// Interleaved float32 stereo samples in [-1, 1] whose first sample is heard at `time`.
		size_t update_float(const float* stereo, size_t frames, int sample_rate, double time);

		// Advances bar heights toward the queued frames at playback `time` (seconds).
		bool step(double time);

		// Advances bar heights with an explicit frame interval `elapsed` (seconds).
		bool step(double time, double elapsed);

		// True when all bars have decayed to zero and no frames remain queued.
		[[nodiscard]] bool at_rest() const;

		void clear();

		// Populates `verts` with the 64 stereo bars centred across `rect`, keeping bars proportional
		// when the band is wide and shallow.
		void render(const render::vertices_ptr& verts, core::recti rect, core::pointi offset, float alpha) const;

		// Draws the resting centre line across `band` in the current palette's text colour.
		static void draw_resting_line(render::draw_context& dc, core::recti band, float alpha);

		// The shared logarithmic FFT-bin boundaries for the 64 bars.
		static const std::array<int, bar_count + 1>& frequency_scale();
		static std::atomic<int>& frequency_scale_init_count();

		void test_push_frame(const frame& f);
		[[nodiscard]] frame test_current_frame() const;

	private:
		class frame_queue
		{
			std::deque<frame> _q;
			frame _current;

		public:
			void clear();
			void push(const frame& f);
			bool pop_animate(frame& output, double time, double elapsed);
			[[nodiscard]] bool empty() const noexcept { return _q.empty(); }
		};

		static void calc_bars(const int16_t* src, int* bars);

		mutable core::mutex _mutex;
		_Guarded_by_(_mutex) frame_queue _frames;
		_Guarded_by_(_mutex) frame _frame;
		_Guarded_by_(_mutex) double _last_step_time = -1.0;
	};
}
