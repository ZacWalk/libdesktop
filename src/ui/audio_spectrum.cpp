// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements audio_spectrum: Hann-windowed radix-2 FFT, logarithmic 64-bar grouping,
// attack/release bar smoothing, and cosine-palette vertex-buffer rendering.

#include "libdesktop/ui/audio_spectrum.h"
#include "libdesktop/ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace ui
{
	namespace
	{
		class fast_fft
		{
			static constexpr uint32_t size_log = audio_spectrum::fft_size_log;
			static constexpr uint32_t size = audio_spectrum::fft_size;

			uint32_t _reversed[size]{};
			float _sin_table[size / 2]{};
			float _cos_table[size / 2]{};
			float _window[size]{};

			static uint32_t reverse_bits(uint32_t initial) noexcept
			{
				uint32_t result = 0;
				for (uint32_t loop = 0; loop < size_log; ++loop)
				{
					result <<= 1;
					result += initial & 1u;
					initial >>= 1;
				}
				return result;
			}

			void prepare(const int16_t* input, float* re, float* im) const noexcept
			{
				auto* real_ptr = re;
				auto* imag_ptr = im;
				for (const auto i : _reversed)
				{
					*real_ptr++ = input[i] * _window[i];
					*imag_ptr++ = 0.0f;
				}
			}

			void calculate(float* re, float* im) const noexcept
			{
				uint32_t exchanges = 1;
				uint32_t fact_step = size / 2;

				for (uint32_t i = size_log; i != 0; --i)
				{
					for (uint32_t j = 0; j != exchanges; ++j)
					{
						const float fact_real = _cos_table[j * fact_step];
						const float fact_imag = _sin_table[j * fact_step];

						for (uint32_t k = j; k < size; k += exchanges << 1)
						{
							const auto k1 = k + exchanges;
							const float tmp_real = fact_real * re[k1] - fact_imag * im[k1];
							const float tmp_imag = fact_real * im[k1] + fact_imag * re[k1];
							re[k1] = re[k] - tmp_real;
							im[k1] = im[k] - tmp_imag;
							re[k] += tmp_real;
							im[k] += tmp_imag;
						}
					}
					exchanges <<= 1;
					fact_step >>= 1;
				}
			}

			static void calc_output(const float* re, const float* im, float* output) noexcept
			{
				auto* out_ptr = output;
				const auto* real_ptr = re;
				const auto* imag_ptr = im;
				auto* const end_ptr = output + size / 2;

				while (out_ptr <= end_ptr)
				{
					*out_ptr = *real_ptr * *real_ptr + *imag_ptr * *imag_ptr;
					++out_ptr;
					++real_ptr;
					++imag_ptr;
				}

				*output /= 4.0f;
				*end_ptr /= 4.0f;
			}

		public:
			fast_fft()
			{
				constexpr double pi = std::numbers::pi;
				for (uint32_t i = 0; i < size; ++i)
				{
					_reversed[i] = reverse_bits(i);
					_window[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * pi * i / (size - 1)));
				}

				for (uint32_t i = 0; i < size / 2; ++i)
				{
					const auto j = 2.0 * pi * i / size;
					_cos_table[i] = static_cast<float>(std::cos(j));
					_sin_table[i] = static_cast<float>(std::sin(j));
				}
			}

			void calc(const int16_t* input, float* output) const noexcept
			{
				float real[size];
				float imag[size];
				prepare(input, real, imag);
				calculate(real, imag);
				calc_output(real, imag, output);
			}
		};

		const fast_fft& shared_fft()
		{
			static const fast_fft instance;
			return instance;
		}
	}

	void audio_spectrum::frame::include_peak(const frame& other) noexcept
	{
		for (auto ch = 0; ch < 2; ++ch)
		{
			for (auto i = 0; i < bar_count; ++i)
			{
				data[ch][i] = std::max(data[ch][i], other.data[ch][i]);
			}
		}
	}

	bool audio_spectrum::frame::animate(const frame& latest, const frame& peak, const double elapsed)
	{
		auto changed = false;
		const auto attack = 1.0 - std::exp(-elapsed / attack_seconds);
		const auto release = 1.0 - std::exp(-elapsed / release_seconds);

		for (auto ch = 0; ch < 2; ++ch)
		{
			for (auto i = 0; i < bar_count; ++i)
			{
				const auto current = data[ch][i];
				const auto target = peak.data[ch][i] > current ? peak.data[ch][i] : latest.data[ch][i];

				if (current != target)
				{
					const auto alpha = target > current ? attack : release;
					auto next = core::round(current + (target - current) * alpha);
					if (next == current) next += target > current ? 1 : -1;
					data[ch][i] = next;
					changed = true;
				}
			}
		}

		return changed;
	}

	bool audio_spectrum::frame::at_rest() const noexcept
	{
		for (auto ch = 0; ch < 2; ++ch)
		{
			for (auto i = 0; i < bar_count; ++i)
			{
				if (data[ch][i] != 0) return false;
			}
		}
		return true;
	}

	void audio_spectrum::frame_queue::clear()
	{
		_q.clear();
		_current = frame(0.0);
	}

	void audio_spectrum::frame_queue::push(const frame& f)
	{
		// Backstop against an undrained queue: visualization only ever looks a little way ahead.
		constexpr size_t max_queued_frames = 1024;
		if (_q.size() >= max_queued_frames) _q.pop_front();

		const auto found = std::lower_bound(_q.begin(), _q.end(), f,
		                                    [](const frame& l, const frame& r) { return l.time < r.time; });
		_q.emplace(found, f);
	}

	bool audio_spectrum::frame_queue::pop_animate(frame& output, const double time, const double elapsed)
	{
		bool popped = false;
		frame peak = _current;

		while (!_q.empty() && _q.front().time <= time)
		{
			_current = _q.front();
			peak.include_peak(_current);
			_q.pop_front();
			popped = true;
		}

		return elapsed > 0.0 && output.animate(_current, popped ? peak : _current, elapsed);
	}

	std::atomic<int>& audio_spectrum::frequency_scale_init_count()
	{
		static std::atomic<int> result = 0;
		return result;
	}

	const std::array<int, audio_spectrum::bar_count + 1>& audio_spectrum::frequency_scale()
	{
		static const auto scale = []
		{
			++frequency_scale_init_count();
			std::array<int, bar_count + 1> result{};

			for (auto i = 0; i <= bar_count; ++i)
			{
				result[i] = core::round(0.5 + std::pow(fft_size / 2.0, static_cast<double>(i) / bar_count));
				if (i > 0 && result[i] <= result[i - 1]) result[i] = result[i - 1] + 1;
				result[i] = std::min(result[i], static_cast<int>(fft_size / 2 - 1));
			}

			return result;
		}();

		return scale;
	}

	void audio_spectrum::calc_bars(const int16_t* src, int* bars)
	{
		float tmp_out[fft_size / 2 + 1];
		shared_fft().calc(src, tmp_out);
		const auto& scale = frequency_scale();

		for (auto i = 0; i < bar_count; ++i)
		{
			auto y = 0;

			for (auto c = scale[i]; c < scale[i + 1]; ++c)
			{
				const auto d = static_cast<int>(std::sqrt(tmp_out[c + 1]));
				if (d > y) y = d;
			}

			y >>= 12;
			if (y > 0)
			{
				y = static_cast<int>(std::log(static_cast<float>(y)) * 28.0f *
				                     (1.8f + static_cast<float>(i) / bar_count));
			}

			bars[i] = y;
		}
	}

	size_t audio_spectrum::update(const int16_t* stereo, const size_t frames, const int sample_rate, double time)
	{
		int16_t l_buffer[fft_size];
		int16_t r_buffer[fft_size];
		size_t used = 0;

		while (frames - used >= fft_size)
		{
			const auto* p = stereo + used * 2;

			for (uint32_t i = 0; i < fft_size; ++i)
			{
				l_buffer[i] = *p++;
				r_buffer[i] = *p++;
			}

			const auto window_center = sample_rate > 0 ? fft_size * 0.5 / sample_rate : 0.0;
			frame f(time + window_center);

			calc_bars(l_buffer, f.data[0]);
			calc_bars(r_buffer, f.data[1]);

			{
				core::exclusive_lock lock(_mutex);
				_frames.push(f);
			}

			used += fft_size;
			time += sample_rate > 0 ? static_cast<double>(fft_size) / sample_rate : 0.0;
		}

		return used;
	}

	size_t audio_spectrum::update_float(const float* stereo, const size_t frames, const int sample_rate, double time)
	{
		int16_t l_buffer[fft_size];
		int16_t r_buffer[fft_size];
		size_t used = 0;

		while (frames - used >= fft_size)
		{
			const auto* p = stereo + used * 2;

			for (uint32_t i = 0; i < fft_size; ++i)
			{
				l_buffer[i] = static_cast<int16_t>(std::lround(std::clamp(static_cast<double>(*p++), -1.0, 1.0) * 32767.0));
				r_buffer[i] = static_cast<int16_t>(std::lround(std::clamp(static_cast<double>(*p++), -1.0, 1.0) * 32767.0));
			}

			const auto window_center = sample_rate > 0 ? fft_size * 0.5 / sample_rate : 0.0;
			frame f(time + window_center);

			calc_bars(l_buffer, f.data[0]);
			calc_bars(r_buffer, f.data[1]);

			{
				core::exclusive_lock lock(_mutex);
				_frames.push(f);
			}

			used += fft_size;
			time += sample_rate > 0 ? static_cast<double>(fft_size) / sample_rate : 0.0;
		}

		return used;
	}

	bool audio_spectrum::step(const double time)
	{
		core::exclusive_lock lock(_mutex);
		const auto elapsed = _last_step_time < 0.0 ? 1.0 / 60.0 : std::clamp(time - _last_step_time, 0.0, 0.1);
		_last_step_time = time;
		return _frames.pop_animate(_frame, time + animation_lead, elapsed);
	}

	bool audio_spectrum::step(const double time, const double elapsed)
	{
		core::exclusive_lock lock(_mutex);
		_last_step_time = time;
		return _frames.pop_animate(_frame, time + animation_lead, std::clamp(elapsed, 0.0, 0.1));
	}

	bool audio_spectrum::at_rest() const
	{
		core::shared_lock lock(_mutex);
		return _frames.empty() && _frame.at_rest();
	}

	void audio_spectrum::clear()
	{
		core::exclusive_lock lock(_mutex);
		_frames.clear();
		_frame = frame(0.0);
		_last_step_time = -1.0;
	}

	void audio_spectrum::render(const render::vertices_ptr& verts, const core::recti rect, const core::pointi offset,
	                            const float alpha) const
	{
		if (!verts) return;
		std::array<render::vertex_rect, bar_count> bars{};

		{
			core::shared_lock lock(_mutex);

			constexpr double scale_y = 444.0;
			const double hh = rect.height() / 2.0;
			const double y = static_cast<double>(rect.top + rect.bottom) / 2.0;
			const double step = std::clamp(static_cast<double>(rect.width()) / (static_cast<double>(bar_count) + 1.0),
			                               3.0, std::max(3.0, rect.height() / 6.0));
			double x = static_cast<double>(rect.left) +
			           (static_cast<double>(rect.width()) - (static_cast<double>(bar_count) + 1.0) * step) / 2.0;

			for (auto i = 0; i < bar_count; ++i)
			{
				x += step;

				const auto yl = static_cast<double>(_frame.data[0][i]);
				const auto yr = static_cast<double>(_frame.data[1][i]);
				const double yy = yl + yr;
				const double a = std::clamp((yy + scale_y / 2.0) / (scale_y * 2.0) * alpha, 0.4, 1.0);
				const double inflate = step / 2.0 + yy * (step / 2.0) / (scale_y * 3.0);

				constexpr auto pi4 = std::numbers::pi / 0.25;
				const auto ic = (0.25 + i * 0.003 + yy * 0.04 / scale_y) * pi4;
				const auto rr = static_cast<float>((std::cos(ic) + 1.0) / 2.0);
				const auto gg = static_cast<float>((std::cos(ic - 0.125 * pi4) + 1.0) / 2.0);
				const auto bb = static_cast<float>((std::cos(ic - 0.25 * pi4) + 1.0) / 2.0);

				const core::recti col(core::round(x - inflate), core::round(y - yl * hh / scale_y),
				                      core::round(x + inflate), core::round(y + yr * hh / scale_y));
				bars[i] = {col.offset(offset), core::color(rr, gg, bb, static_cast<float>(a))};
			}
		}

		verts->update_bars(bars);
	}

	void audio_spectrum::draw_resting_line(render::draw_context& dc, const core::recti band, const float alpha)
	{
		const auto middle = (band.top + band.bottom) / 2;
		dc.draw_rect(core::recti(band.left, middle, band.right, middle + std::max(1, core::round(dc.scale_factor))),
		             core::color(ui::style::colors.view_text, alpha * 0.12f));
	}

	void audio_spectrum::test_push_frame(const frame& f)
	{
		core::exclusive_lock lock(_mutex);
		_frames.push(f);
	}

	audio_spectrum::frame audio_spectrum::test_current_frame() const
	{
		core::shared_lock lock(_mutex);
		return _frame;
	}
}
