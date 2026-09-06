// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI palette, themes, and animation styling.

#pragma once

#include "libdesktop/render.h"

namespace ui
{
	namespace style
	{
		// The colours everything is drawn in, as one palette: the product's own, with the few the running
		// system theme decides.
		struct theme
		{
			core::color32 menu_background = 0;
			core::color32 menu_text = 0;
			core::color32 menu_shortcut_text = 0;

			core::color32 toolbar_background = 0;
			core::color32 sidebar_background = 0;
			core::color32 bubble_background = 0;
			core::color32 group_background = 0;

			core::color32 view_selected_background = 0;
			core::color32 view_background = 0;
			core::color32 view_text = 0;
			// The characters of a name that what was typed matched, in a list of completions or results.
			core::color32 match_text = 0;

			core::color32 dialog_background = 0;
			core::color32 dialog_text = 0;
			core::color32 dialog_selected_text = 0;
			core::color32 dialog_selected_background = 0;

			core::color32 button_background = 0;
			core::color32 edit_background = 0;
			core::color32 edit_text = 0;

			core::color32 desktop_background = 0;
			core::color32 important_background = 0;
			core::color32 warning_background = 0;
			core::color32 success_background = 0;
			core::color32 info_background = 0;
		};

		// The colours a platform takes from the running theme. The rest of the palette is the product's own and
		// identical on every platform.
		struct system_colors
		{
			core::color32 edit_background = 0x00ffffff;
			core::color32 edit_text = 0x00000000;
			core::color32 desktop_background = 0x00000000;
		};

		// The field text is typed into in a dark palette an application makes its own: dark, with white text, like the
		// bars round it. The palette install makes takes its fields from the system.
		constexpr core::color32 dark_edit_background = 0x00202020;
		constexpr core::color32 dark_edit_text = 0x00ffffff;

		// The installed palette, which everything that draws reads.
		extern const theme& colors;

		// Installs the palette. The platform layer calls this once at startup, before anything draws.
		void install(const system_colors& system);

		// Installs an application's own complete palette, on the UI thread, in place of the one install made.
		void set_palette(const theme& value);

		// How a row reads at a glance by what it does or what became of it: as it is; nothing - left as it is, or
		// never reached; something made, copied or added; something replaced, moved or removed; and what a run did
		// to it. Each is the palette's own colour, lightened or dimmed to read as text.
		enum class tone
		{
			normal,
			muted,
			accent,
			caution,
			succeeded,
			failed
		};

		// True when the active palette's view surface is light (luma >= 128).
		[[nodiscard]] inline bool is_light() noexcept
		{
			const auto bg = colors.view_background;
			const auto luma = (core::get_r(bg) * 299 + core::get_g(bg) * 587 + core::get_b(bg) * 114) / 1000;
			return luma >= 128;
		}

		// A tone's text colour. Normal answers 0, which leaves text the colour it would have been.
		[[nodiscard]] inline core::color32 tone_text(const tone t)
		{
			const auto light = is_light();

			switch (t)
			{
			case tone::muted:
				return light ? core::lighten(colors.view_text, 0.35f) : core::darken(colors.view_text, 0.22f);
			case tone::accent:
				return light ? core::darken(colors.dialog_selected_background, 0.25f)
				             : core::lerp(colors.dialog_selected_background, 0x00ffffffu, 0.50f);
			case tone::caution:
				return light ? core::darken(colors.important_background, 0.25f)
				             : core::lerp(colors.important_background, 0x00ffffffu, 0.50f);
			case tone::succeeded:
				return light ? core::darken(colors.success_background, 0.25f)
				             : core::lerp(colors.success_background, 0x00ffffffu, 0.50f);
			case tone::failed:
				return light ? core::darken(colors.warning_background, 0.25f)
				             : core::lerp(colors.warning_background, 0x00ffffffu, 0.50f);
			case tone::normal: break;
			}

			return 0;
		}
	}
	// Exponential decay rate for alpha fades, per second. Chosen as -ln(1 - 0.333) * 60 so that a
	// 60Hz frame reproduces exactly the fixed 0.333 per frame this replaced.
	constexpr float alpha_fade_rate = 24.33f;

	// The animations the library and the application run: each step is called once a frame until it answers false.
	// owner keys one - starting another for the same owner replaces it - and an owner that goes away stops its own.
	// While any runs, the library asks the platform for each frame (platform::request_frame); on the UI thread.
	void animate(const void* owner, std::function<bool()> step);
	void stop_animation(const void* owner);
	// Every animation, where it stands: a test between cases, or an application closing.
	void stop_animations();
	bool is_animating(const void* owner);
	size_t animation_count();
	// Runs each animation once and drops those that finish; true while any remain. A frame lasts the real time since
	// the last, held between 1/240 and 1/15 of a second so a stall, a breakpoint or a first frame cannot snap a fade to
	// its end. Given seconds, the frame lasts that long: a test's frame of known length.
	bool step_animations();
	bool step_animations(double seconds);
	// The fraction of the remaining distance a fade closes this frame, set by step_animations from the frame's length.
	// Without it a fade advances per frame, so its duration is set by how fast the machine renders - the same fade
	// runs twice as fast on a 120Hz display as on a 60Hz one.
	float animation_step();
	// The fraction a fade closes in a frame that lasts seconds: for a fade an application steps on its own clock.
	float animation_step(double seconds);

	inline bool step_color_alpha(core::color& value, const core::color target)
	{
		const auto delta = target - value;
		if (delta.abs_sum() <= core::color::color_epsilon) return false;
		value += render::animations_enabled() ? delta * animation_step() : delta;
		return true;
	}

	inline int fade_alpha_step(const int current, const int target)
	{
		auto result = (current * 5 + target * 2) / 7;
		if (std::abs(result - target) <= 1) result = target;
		return result;
	}

	inline int gated_fade_alpha_step(const int current, const int target)
	{
		return render::animations_enabled() ? fade_alpha_step(current, target) : target;
	}

	class animate_alpha
	{
		float _val = 0.0f;
		float _target = 0.0f;

	public:
		animate_alpha() {}

		animate_alpha(const float v) : _val(v), _target(v) {}

		float val() const { return _val; };

		float target() const { return _target; }

		void reset(const float v) { _target = _val = v; }

		void reset(const float v, const float t)
		{
			_target = t;
			_val = render::animations_enabled() ? v : t;
		}

		void val(const float v) { _val = v; }

		void target(const float v)
		{
			_target = v;
			if (!render::animations_enabled()) _val = v;
		}

		bool step() { return step(animation_step()); }

		// Closes part of the distance to the target: animation_step() a frame, or animation_step(seconds) for a fade
		// an application steps on its own clock.
		bool step(const float part)
		{
			const auto dd = _target - _val;

			if (!render::animations_enabled() || std::abs(dd) < 0.001f)
			{
				const auto changed = _val != _target;
				_val = _target;
				return changed;
			}

			_val += dd * part;
			return true;
		}
	};
}
