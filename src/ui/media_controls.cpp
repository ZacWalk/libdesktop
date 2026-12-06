// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Draw and work the media controls: the scrubber drawn and worked by hand, the buttons as toolbars, the row
// that places them, and the pictures the scrubber's bubble shows, made on a thread of their own.

#include "libdesktop/ui/media_controls.h"
#include "libdesktop/platform.h"
#include "controls_internal.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
#include <map>
#include <mutex>

namespace ui
{
	struct media_scrubber::model
	{
		media_transport_state state;
		media_transport_events events;
		media_text text;
		frame_id tooltip_frame = 0;
		double step = default_media_seek_step;
	};

	namespace
	{
		// The picture under the scrubber's pointer, in its bubble: as wide as the bubble lets it be, up to 200 pixels
		// at 100%, and as tall as its shape makes that.
		class media_preview_element final : public element
		{
		public:
			explicit media_preview_element(core::const_surface_ptr picture) : _picture(std::move(picture))
			{
				padding(0);
			}

			core::sizei measure(render::measure_context& mc, const int width_limit) const override
			{
				if (!_picture) return {};
				const auto size = _picture->dimensions();
				if (size.cx <= 0 || size.cy <= 0) return {};
				const auto widest = core::round(200 * mc.scale_factor);
				const auto width = width_limit > 0 ? std::min(width_limit, widest) : widest;
				return {width, std::max(1, static_cast<int>(static_cast<int64_t>(width) * size.cy / size.cx))};
			}

			void render(render::draw_context& dc, const core::pointi element_offset) const override
			{
				if (!_picture) return;
				if (!_texture) _texture = dc.create_texture();
				if (!_texture) return;
				if (!_uploaded)
				{
					if (_texture->update(_picture) == render::texture_update_result::failed) return;
					_uploaded = true;
				}
				dc.draw_texture(_texture, bounds.offset(element_offset), dc.colors.alpha,
				                render::texture_sampler::bilinear);
			}

			void dispatch_event(const element_event& event) override
			{
				if (event.type != element_event_type::free_graphics_resources) return;
				_texture.reset();
				_uploaded = false;
			}

		private:
			core::const_surface_ptr _picture;
			mutable render::texture_ptr _texture;
			mutable bool _uploaded = false;
		};

		bool has_stream_choice(const std::vector<media_stream>& streams)
		{
			const auto count = [&streams](const media_stream_kind kind)
			{
				return std::ranges::count(streams, kind, &media_stream::kind);
			};
			return count(media_stream_kind::video) > 1 || count(media_stream_kind::audio) > 1 ||
			       count(media_stream_kind::subtitle) > 0;
		}

		command_ptr make_heading(const std::string_view text)
		{
			auto heading = std::make_shared<command>();
			heading->text = text;
			auto label = std::make_unique<text_element>(text, render::font_face::dialog,
			                                            render::text_style::single_line, element_options{});
			label->foreground_color(style::colors.menu_shortcut_text);
			heading->content = std::move(label);
			return heading;
		}

		// A kind with a choice under its heading, each stream checked as it plays; subtitles, which may be left off, with
		// Off first.
		std::vector<command_ptr> streams_rows(const std::shared_ptr<media_scrubber::model>& model)
		{
			std::vector<command_ptr> rows;
			if (!model) return rows;
			const std::weak_ptr weak = model;
			const auto add_kind = [&](const media_stream_kind kind, const std::string& heading, const bool may_be_off)
			{
				std::vector<media_stream> of_kind;
				for (const auto& stream : model->state.streams)
					if (stream.kind == kind) of_kind.push_back(stream);
				if (of_kind.empty() || (of_kind.size() < 2 && !may_be_off)) return;
				if (!rows.empty()) rows.push_back(nullptr);
				rows.push_back(make_heading(heading));
				const auto choose = [weak, kind](const int id)
				{
					return [weak, kind, id]
					{
						if (const auto m = weak.lock(); m && m->events.select_stream) m->events.select_stream(kind, id);
					};
				};
				if (may_be_off)
				{
					auto off = std::make_shared<command>();
					off->text = model->text.no_subtitles;
					off->checkable = true;
					off->checked = std::ranges::none_of(of_kind, &media_stream::selected);
					off->invoke = choose(-1);
					rows.push_back(std::move(off));
				}
				for (const auto& stream : of_kind)
				{
					auto row = std::make_shared<command>();
					// A stream's name is the file's, shown as it is: its ampersands are not mnemonics.
					row->text = escape_mnemonic(stream.name);
					row->checkable = true;
					row->checked = stream.selected;
					row->invoke = choose(stream.id);
					rows.push_back(std::move(row));
				}
			};
			add_kind(media_stream_kind::video, model->text.video, false);
			add_kind(media_stream_kind::audio, model->text.audio, false);
			add_kind(media_stream_kind::subtitle, model->text.subtitles, true);
			return rows;
		}
	}

	std::string format_media_time(double seconds, const double longest)
	{
		constexpr double most = 1e9;
		if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
		const auto total = static_cast<int64_t>(std::min(seconds, most));
		const auto hours = total / 3600;
		if (hours > 0 || (std::isfinite(longest) && longest >= 3600.0))
			return std::format("{}:{:02}:{:02}", hours, total / 60 % 60, total % 60);
		return std::format("{}:{:02}", total / 60, total % 60);
	}

	scrubber_parts arrange_scrubber(const core::recti bounds, const int label_width)
	{
		scrubber_parts parts;
		if (bounds.is_empty()) return parts;
		if (bounds.width() <= label_width * 3)
		{
			const auto middle = bounds.top + bounds.height() / 2;
			const auto centre = bounds.left + bounds.width() / 2;
			parts.stacked = true;
			parts.track = {bounds.left, bounds.top, bounds.right, middle};
			parts.elapsed = {bounds.left, middle, centre, bounds.bottom};
			parts.length = {centre, middle, bounds.right, bounds.bottom};
			return parts;
		}
		parts.track = {bounds.left + label_width, bounds.top, bounds.right - label_width, bounds.bottom};
		parts.elapsed = {bounds.left, bounds.top, parts.track.left, bounds.bottom};
		parts.length = {parts.track.right, bounds.top, bounds.right, bounds.bottom};
		return parts;
	}

	double scrubber_time_at(const core::recti track, const int x, const double start, const double end)
	{
		if (!(end > start) || track.width() <= 0) return start;
		const auto offset = std::clamp(x, track.left, track.right) - track.left;
		return start + (end - start) * offset / track.width();
	}

	int scrubber_x_of(const core::recti track, const double time, const double start, const double end)
	{
		if (!(end > start) || track.width() <= 0 || !std::isfinite(time)) return track.left;
		const auto fraction = std::clamp((time - start) / (end - start), 0.0, 1.0);
		return track.left + static_cast<int>(std::lround(fraction * track.width()));
	}

	std::optional<double> scrubber_key_seek(const platform::key key, const platform::key_state keys,
	                                        const double position, const double start, const double end,
	                                        const double step)
	{
		if (keys.alt || keys.meta || !(end > start)) return std::nullopt;
		const auto page = std::max(10.0, (end - start) / 10.0);
		const auto stride = keys.control ? 1.0 : std::isfinite(step) && step > 0.0 ? step : default_media_seek_step;
		// With Shift , and . type < and >, and with Ctrl they are no key of the scrubber's.
		const auto alone = !keys.has_command_modifier() && !keys.shift;
		double target{};
		switch (key)
		{
		case platform::key::left: target = position - stride; break;
		case platform::key::right: target = position + stride; break;
		case platform::key::comma:
			if (!alone) return std::nullopt;
			target = position - stride;
			break;
		case platform::key::period:
			if (!alone) return std::nullopt;
			target = position + stride;
			break;
		case platform::key::page_up: target = position - page; break;
		case platform::key::page_down: target = position + page; break;
		case platform::key::home: target = start; break;
		case platform::key::end: target = end; break;
		default: return std::nullopt;
		}
		return std::clamp(std::isfinite(target) ? target : start, start, end);
	}

	std::optional<double> scrubber_wheel_seek(const int notches, const double position, const double start,
	                                          const double end, const double step)
	{
		if (notches == 0 || !(end > start)) return std::nullopt;
		const auto stride = std::isfinite(step) && step > 0.0 ? step : default_media_seek_step;
		const auto target = position + notches * stride;
		return std::clamp(std::isfinite(target) ? target : start, start, end);
	}

	media_scrubber::media_scrubber(std::shared_ptr<model> shared) : _model(std::move(shared))
	{
	}

	media_scrubber::~media_scrubber()
	{
		if (_bubble) _bubble->hide();
	}

	double media_scrubber::shown_position() const
	{
		return _dragging ? _drag_time : _model->state.position;
	}

	scrubber_parts media_scrubber::parts() const
	{
		return arrange_scrubber(bounds, _label_width);
	}

	core::sizei media_scrubber::measure_content(render::measure_context& mc, const int width_limit) const
	{
		const auto label = mc.measure_text("00:00:00", render::font_face::dialog, render::text_style::single_line,
		                                   1000);
		_label_width = label.cx + mc.padding2;
		const auto natural = _label_width * 4;
		const auto stacked = width_limit > 0 && width_limit <= _label_width * 3;
		return {width_limit > 0 ? std::min(width_limit, natural) : natural,
		        std::max(label.cy * (stacked ? 2 : 1), mc.scroll_width)};
	}

	void media_scrubber::paint(render::draw_context& dc, const bool focused) const
	{
		const auto& state = _model->state;
		if (_label_width == 0)
			_label_width = dc.measure_text("00:00:00", render::font_face::dialog, render::text_style::single_line, 1000)
			                   .cx +
			               dc.padding2;
		const auto parts = this->parts();
		const auto alpha = enabled ? dc.colors.alpha : dc.colors.alpha * 0.5f;
		const auto text = core::color(dc.colors.foreground, alpha);
		const auto active = enabled && state.can_seek && (hovered || _dragging);
		const auto thickness = std::max(2, core::round((active ? 6 : 4) * dc.scale_factor));
		const auto middle = parts.track.center().y;
		const core::recti bar(parts.track.left, middle - thickness / 2, parts.track.right,
		                      middle - thickness / 2 + thickness);
		const auto radius = std::max(1, thickness / 2);

		if (!bar.is_empty())
		{
			dc.draw_rounded_rect(bar, core::color(dc.colors.foreground, alpha * 0.25f), radius);
			if (state.has_length())
			{
				const auto x = scrubber_x_of(bar, shown_position(), state.start, state.end);
				const auto played = core::color(style::colors.dialog_selected_background, alpha);
				if (x > bar.left) dc.draw_rounded_rect({bar.left, bar.top, x, bar.bottom}, played, radius);
				if (state.can_seek)
				{
					const auto knob = std::max(thickness + 4, core::round((active ? 14 : 10) * dc.scale_factor));
					dc.draw_rounded_rect({x - knob / 2, middle - knob / 2, x - knob / 2 + knob,
					                      middle - knob / 2 + knob},
					                     played, knob / 2);
				}
				if (_hover && !_dragging)
				{
					const auto hover_x = scrubber_x_of(bar, *_hover, state.start, state.end);
					const auto line = std::max(1, core::round(2 * dc.scale_factor));
					dc.draw_rect({hover_x - line / 2, bar.top - line, hover_x - line / 2 + line, bar.bottom + line},
					             text);
				}
			}
		}

		const auto longest = state.has_length() ? state.end : shown_position();
		dc.draw_text(format_media_time(shown_position() - state.start, longest - state.start), parts.elapsed,
		             render::font_face::dialog, render::text_style::single_line_center, text, {});
		dc.draw_text(state.has_length() ? format_media_time(state.end - state.start, state.end - state.start)
		                                : std::string("--:--"),
		             parts.length, render::font_face::dialog, render::text_style::single_line_center, text, {});
		if (focused) draw_keyboard_ring(dc, parts.track, true);
	}

	bool media_scrubber::can_focus() const
	{
		return enabled && _model->state.can_seek && _model->state.has_length();
	}

	void media_scrubber::step_to(const double time)
	{
		_model->state.position = time;
		invalidate();
		if (_model->events.seek) _model->events.seek(time, false);
	}

	void media_scrubber::drag_to(const int x, const bool scrubbing)
	{
		const auto& state = _model->state;
		_drag_time = scrubber_time_at(parts().track, x, state.start, state.end);
		invalidate();
		if (_model->events.seek) _model->events.seek(_drag_time, scrubbing);
	}

	bool media_scrubber::on_event(const control_event& event)
	{
		return ui::dispatch(event,
		                    [this](const placed_event& e)
		{
			// The times either side of the track are as wide as the longest, so the track does not move as they change.
			_label_width =
				e.mc().measure_text("00:00:00", render::font_face::dialog, render::text_style::single_line, 1000).cx +
				e.mc().padding2;
		},
		                    [this](const key_event& e) -> bool
		{
			if (!can_focus()) return false;
			// Space plays and pauses, as it does wherever the keyboard is in a player.
			if (e.key == platform::key::space && !e.keys.has_command_modifier() && !e.keys.shift)
			{
				if (_model->events.play_pause) _model->events.play_pause();
				return true;
			}
			const auto& state = _model->state;
			const auto target = scrubber_key_seek(e.key, e.keys, shown_position(), state.start, state.end,
			                                      _model->step);
			if (!target) return false;
			step_to(*target);
			return true;
		},
		                    [this](const wheel_event& e) -> bool
		{
			// Where the scrubber cannot seek, or a press is dragging the playhead, the wheel is not its.
			if (!can_focus() || _dragging) return false;
			const auto notches = platform::accumulate_wheel_steps(_wheel_pending, e.delta);
			const auto& state = _model->state;
			if (const auto target = scrubber_wheel_seek(notches, shown_position(), state.start, state.end,
			                                            _model->step))
				step_to(*target);
			return true;
		},
		                    [this](const pointer_down_event& e)
		{
			if (!can_focus()) return;
			_dragging = true;
			_hover.reset();
			drag_to(e.loc.x, true);
			show_bubble(e.loc.x);
		},
		                    [this](const pointer_move_event& e)
		{
			if (_dragging && e.captured)
			{
				drag_to(e.loc.x, true);
				show_bubble(e.loc.x);
				return;
			}
			const auto& state = _model->state;
			const auto track = parts().track;
			if (!state.has_length() || track.is_empty() || e.loc.x < track.left || e.loc.x > track.right)
			{
				if (_hover)
				{
					_hover.reset();
					if (!_dragging) hide_bubble();
					invalidate();
				}
				return;
			}
			_hover = scrubber_time_at(track, e.loc.x, state.start, state.end);
			_hover_x = e.loc.x;
			invalidate();
			show_bubble(e.loc.x);
		},
		                    [this](const pointer_up_event& e)
		{
			if (!_dragging) return;
			_dragging = false;
			// The last frame of a scrub is found exactly, where the drag let go.
			drag_to(e.loc.x, false);
			_model->state.position = _drag_time;
			hide_bubble();
		},
		                    [this](const pointer_leave_event&)
		{
			_hover.reset();
			if (!_dragging) hide_bubble();
			invalidate();
		}, [this](const capture_lost_event&)
		{
			hide_bubble();
			if (!_dragging) return;
			// The press ends where it had got to, rather than back at the start.
			_dragging = false;
			_model->state.position = _drag_time;
			invalidate();
			if (_model->events.seek) _model->events.seek(_drag_time, false);
		}, [this](const focus_event&) { invalidate(); });
	}

	void media_scrubber::hide_bubble()
	{
		if (_bubble) _bubble->hide();
	}

	void media_scrubber::refresh_bubble()
	{
		if (_hover && !_dragging) show_bubble(_hover_x);
	}

	void media_scrubber::show_bubble(const int x)
	{
		const auto& state = _model->state;
		auto* const frame = find_frame(_model->tooltip_frame);
		const auto track = parts().track;
		if (!frame || !state.has_length() || track.is_empty()) return;
		const auto time = scrubber_time_at(track, x, state.start, state.end);
		auto content = std::make_unique<elements>();
		content->flex_container.direction = flex_direction::column;
		content->flex_container.align_items = flex_align::center;
		// While a press drags the playhead the player shows the frames itself.
		if (_model->events.preview && !_dragging)
			if (auto picture = _model->events.preview(time))
				content->add(std::make_unique<media_preview_element>(std::move(picture)));
		// The nearest second, where the elapsed time beside the track counts whole seconds played.
		content->add(
			std::make_unique<text_element>(format_media_time(std::round(time - state.start), state.end - state.start),
		                                   render::font_face::dialog, render::text_style::single_line_center,
		                                   element_options{}));
		// The keys the owner steps through the timeline with, as a hint in the colour hints are drawn in.
		if (!_model->text.seek_keys.empty())
		{
			auto keys = std::make_unique<text_element>(_model->text.seek_keys, render::font_face::dialog,
			                                           render::text_style::single_line_center, element_options{});
			keys->foreground_color(style::tone_text(style::tone::accent));
			content->add(std::move(keys));
		}
		if (!_bubble) _bubble = frame->create_bubble();
		if (!_bubble) return;
		// The arrow points at the time under the pointer, given from the track's left edge as a bubble takes it.
		const auto origin = screen_offset();
		_bubble->show(std::move(content), track.offset(origin), std::clamp(x, track.left, track.right) - track.left,
		              hover_bubble::default_preferred_size, false);
	}

	media_transport::media_transport(const media_icons& icons, media_transport_events events, media_text text) :
		_model(std::make_shared<media_scrubber::model>()), _icons(icons)
	{
		padding(0);
		_model->events = std::move(events);
		_model->text = std::move(text);
		const std::weak_ptr weak = _model;

		_play = std::make_shared<command>();
		_play->icon_can_change = true;
		_play->text_can_change = true;
		_play->invoke = [weak]
		{
			if (const auto m = weak.lock(); m && m->events.play_pause) m->events.play_pause();
		};
		_mute = std::make_shared<command>();
		_mute->icon_can_change = true;
		_mute->text_can_change = true;
		_mute->invoke = [weak]
		{
			if (const auto m = weak.lock(); m && m->events.mute) m->events.mute(!m->state.muted);
		};
		_streams = std::make_shared<command>();
		_streams->icon = icons.streams;
		_streams->text = _model->text.streams;
		_streams->tooltip_text = _model->text.streams;
		_streams->menu = [weak]
		{
			return streams_rows(weak.lock());
		};

		toolbar_styles buttons;
		buttons.button_extent = {32, 32};
		_play_bar = make_toolbar(buttons, {_play});
		_sound_bar = make_toolbar(buttons, {_mute});
		_streams_bar = make_toolbar(buttons, {_streams});
		_volume = detail::make_slider(0, 100, [weak](const int position, bool)
		{
			const auto m = weak.lock();
			if (!m) return;
			m->state.volume = position / 100.0;
			if (m->events.volume) m->events.volume(m->state.volume);
			// Turning the sound up is asking to hear it.
			if (position > 0 && m->state.muted && m->events.mute) m->events.mute(false);
		});
		_scrubber = std::make_unique<media_scrubber>(_model);
		refresh_commands(false);
	}

	media_transport_ptr make_media_transport(const media_icons& icons, media_transport_events events, media_text text)
	{
		return std::make_unique<media_transport>(icons, std::move(events), std::move(text));
	}

	const media_transport_state& media_transport::state() const
	{
		return _model->state;
	}

	void media_transport::tooltip_frame(const ui::frame& frame)
	{
		_model->tooltip_frame = frame.id();
	}

	void media_transport::seek_step(const double seconds)
	{
		_model->step = std::isfinite(seconds) && seconds > 0.0 ? seconds : default_media_seek_step;
	}

	void media_transport::preview_ready()
	{
		_scrubber->refresh_bubble();
	}

	std::vector<command_ptr> media_transport::streams_menu() const
	{
		return streams_rows(_model);
	}

	void media_transport::update(const media_transport_state& state)
	{
		const auto& was = _model->state;
		const auto rearranged = state.streams != was.streams || state.has_audio != was.has_audio;
		const auto buttons = rearranged || state.playing != was.playing || state.can_play != was.can_play ||
		                     state.muted != was.muted || state.has_audio != was.has_audio;
		const auto moved = state.position != was.position || state.start != was.start || state.end != was.end ||
		                   state.can_seek != was.can_seek;
		const auto louder = state.volume != was.volume;
		_model->state = state;
		// The position moves ten times a second while playing: only the scrubber is drawn again for it.
		if (buttons || !_refreshed) refresh_commands(rearranged);
		if (louder || !_refreshed)
			_volume->value(static_cast<int>(std::lround(std::clamp(state.volume, 0.0, 1.0) * 100.0)));
		_refreshed = true;
		_volume->enable(state.has_audio);
		_scrubber->enable(state.can_seek && state.has_length());
		if (moved || buttons) _scrubber->invalidate();
		if (rearranged) _scrubber->invalidate_layout();
	}

	void media_transport::refresh_commands(const bool resize)
	{
		const auto& state = _model->state;
		const auto& text = _model->text;
		_play->icon = state.playing ? _icons.pause : _icons.play;
		_play->text = state.playing ? text.pause : text.play;
		_play->tooltip_text = _play->text;
		_play->accelerator_text = text.play_keys;
		_play->enable = state.playing || state.can_play;
		_mute->icon = state.muted ? _icons.muted : _icons.volume;
		_mute->text = state.muted ? text.unmute : text.mute;
		_mute->tooltip_text = _mute->text;
		_mute->accelerator_text = text.mute_keys;
		_mute->enable = state.has_audio;
		_streams->visible = has_stream_choice(state.streams);
		for (auto* const bar : {_play_bar.get(), _sound_bar.get(), _streams_bar.get()})
			bar->update_button_state(resize, true);
	}

	core::sizei media_transport::measure(render::measure_context& mc, const int width_limit) const
	{
		const auto button = core::round(32 * mc.scale_factor);
		const auto scrubber = _scrubber->measure(mc, width_limit).cy;
		return {std::max(0, width_limit), std::max(button, scrubber)};
	}

	void media_transport::layout(render::measure_context& mc, const core::recti bounds_in)
	{
		bounds = bounds_in;
		const auto scale = mc.scale_factor;
		const auto gap = core::round(4 * scale);
		const auto button = [&mc](const toolbar_ptr& bar)
		{
			return bar->measure(mc, 10000).cx;
		};
		const auto slider = core::round(72 * scale);
		const auto least = core::round(96 * scale);
		const auto play = button(_play_bar);
		const auto sound = _model->state.has_audio ? button(_sound_bar) : 0;
		const auto streams = _streams->visible ? button(_streams_bar) : 0;

		// The scrubber keeps a usable width: the volume gives way first, then the streams, then the sound button.
		const auto room = bounds.width() - play - gap;
		_show_volume = sound > 0 && room - sound - slider - streams - 3 * gap >= least;
		_show_streams = streams > 0 && room - streams - gap - (_show_volume ? sound + slider + 2 * gap : 0) >= least;
		const auto show_sound = sound > 0 && room - sound - gap - (_show_streams ? streams + gap : 0) -
		                                             (_show_volume ? slider + gap : 0) >=
		                                         least;

		const auto place = [&mc](control* const control, const core::recti where, const bool shown)
		{
			control->is_visible(shown && !where.is_empty());
			control->layout(mc, shown ? where : core::recti{});
		};
		// A bar draws its buttons at its top, so it is given their height, centred on the row as the sliders are.
		const auto centred = [&mc, this](const toolbar_ptr& bar, const int bar_left, const int bar_right)
		{
			const auto height = std::min(bounds.height(), bar->measure(mc, 10000).cy);
			const auto top = bounds.top + (bounds.height() - height) / 2;
			return core::recti{bar_left, top, bar_right, top + height};
		};
		auto left = bounds.left;
		auto right = bounds.right;
		place(_play_bar.get(), centred(_play_bar, left, left + play), true);
		left += play + gap;
		if (_show_streams)
		{
			place(_streams_bar.get(), centred(_streams_bar, right - streams, right), true);
			right -= streams + gap;
		}
		else place(_streams_bar.get(), {}, false);
		if (_show_volume)
		{
			place(_volume.get(), {right - slider, bounds.top, right, bounds.bottom}, true);
			right -= slider + gap;
		}
		else place(_volume.get(), {}, false);
		if (show_sound)
		{
			place(_sound_bar.get(), centred(_sound_bar, right - sound, right), true);
			right -= sound + gap;
		}
		else place(_sound_bar.get(), {}, false);
		place(_scrubber.get(), {left, bounds.top, std::max(left, right), bounds.bottom}, true);
	}

	void media_transport::render(render::draw_context& dc, const core::pointi element_offset) const
	{
		render_children(dc, element_offset);
	}

	void media_transport::visit_children(core::function_ref<void(element&)> visit) const
	{
		if (_play_bar) visit(*_play_bar);
		if (_scrubber) visit(*_scrubber);
		if (_sound_bar) visit(*_sound_bar);
		if (_volume) visit(*_volume);
		if (_streams_bar) visit(*_streams_bar);
	}

	struct media_previews::shared
	{
		std::mutex mutex;
		std::condition_variable_any wake;
		// The step asked for last, until the thread takes it up, and the one it is making, which is given up on once
		// another is asked for.
		std::optional<int64_t> wanted;
		std::stop_source making;
		double step = 1.0;
		// The UI thread's own: what has been made by step, the order it came in, what came last, and the step asked
		// for last, which is not asked for again while it is made.
		std::function<void()> ready;
		std::map<int64_t, core::const_surface_ptr> made;
		std::deque<int64_t> order;
		core::const_surface_ptr last;
		std::optional<int64_t> asked;
	};

	media_previews::media_previews(maker make, std::function<void()> ready, const double step) :
		_shared(std::make_shared<shared>())
	{
		_shared->ready = std::move(ready);
		_shared->step = std::isfinite(step) && step > 0.0 ? step : 1.0;
		_thread = std::jthread([s = _shared, make = std::move(make)](const std::stop_token& stop)
		{
			const platform::thread_init init(platform::thread_purpose::worker);
			core::set_thread_description("media previews");
			while (true)
			{
				int64_t key = 0;
				std::stop_source current;
				{
					std::unique_lock lock(s->mutex);
					if (!s->wake.wait(lock, stop, [&s] { return s->wanted.has_value(); })) return;
					key = *s->wanted;
					s->wanted.reset();
					s->making = current;
				}
				const std::stop_callback ending(stop, [&current] { current.request_stop(); });
				auto picture = make ? make(static_cast<double>(key) * s->step, current.get_token()) : nullptr;
				if (stop.stop_requested()) return;
				// One given up on may be of another time than its own.
				if (!picture || current.stop_requested()) continue;
				platform::run_ui([weak = std::weak_ptr(s), key, picture = std::move(picture)]() mutable
				{
					const auto shown = weak.lock();
					if (!shown) return;
					// Enough for the pointer to go back over what it passed without making it again.
					constexpr size_t kept = 64;
					if (shown->made.emplace(key, picture).second) shown->order.push_back(key);
					while (shown->order.size() > kept)
					{
						shown->made.erase(shown->order.front());
						shown->order.pop_front();
					}
					shown->last = std::move(picture);
					if (shown->ready) shown->ready();
				});
			}
		});
	}

	media_previews::~media_previews() = default;

	core::const_surface_ptr media_previews::at(const double seconds)
	{
		auto& s = *_shared;
		if (!std::isfinite(seconds)) return s.last;
		const auto key = static_cast<int64_t>(std::llround(std::clamp(seconds / s.step, -1e15, 1e15)));
		if (const auto found = s.made.find(key); found != s.made.end()) return found->second;
		if (s.asked != key)
		{
			s.asked = key;
			{
				const std::scoped_lock lock(s.mutex);
				s.wanted = key;
				s.making.request_stop();
			}
			s.wake.notify_one();
		}
		return s.last;
	}
}
