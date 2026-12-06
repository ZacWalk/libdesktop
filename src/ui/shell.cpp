// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The simple application, its realtime loop and keys, its agent mode, and the canvas and surface elements.

#include "libdesktop/ui.h"
#include "libdesktop/ui/shell.h"
#include "libdesktop/render/software.h"

#include <thread>

using namespace std::literals;

void ui::key_input::down(const platform::key key)
{
	const auto code = std::to_underlying(key);
	if (code >= key_count) return;
	if (!_held[code]) _pressed[code] = true;
	_held[code] = true;
}

void ui::key_input::up(const platform::key key)
{
	const auto code = std::to_underlying(key);
	if (code >= key_count) return;
	if (_held[code]) _released[code] = true;
	_held[code] = false;
}

void ui::key_input::release_all()
{
	for (size_t code = 0; code < key_count; ++code)
		if (_held[code]) up(static_cast<platform::key>(code));
}

void ui::key_input::next_step()
{
	_pressed.fill(false);
	_released.fill(false);
}

bool ui::key_input::held(const platform::key key) const
{
	const auto code = std::to_underlying(key);
	return code < key_count && _held[code];
}

bool ui::key_input::pressed(const platform::key key) const
{
	const auto code = std::to_underlying(key);
	return code < key_count && _pressed[code];
}

bool ui::key_input::released(const platform::key key) const
{
	const auto code = std::to_underlying(key);
	return code < key_count && _released[code];
}

ui::step_pacer::step_pacer(const double steps_per_second, const int max_steps) : _max_steps(std::max(1, max_steps))
{
	rate(steps_per_second);
}

void ui::step_pacer::rate(const double steps_per_second)
{
	// A pacer with no rate steps once a second rather than dividing by nothing; the shell runs none.
	_step = steps_per_second > 0.0 ? 1.0 / steps_per_second : 1.0;
}

void ui::step_pacer::pace_by(platform::audio_stream_ptr stream)
{
	_stream = std::move(stream);
	_pending = 0.0;
}

int ui::step_pacer::due(const double elapsed)
{
	if (_stream) return _stream->can_write() ? 1 : 0;

	_pending += std::max(0.0, elapsed);

	// A step is due a hair before rounding says it is, so a clock that ticks exactly a step at a time never
	// waits a whole extra step for the last bit.
	auto steps = static_cast<int>((_pending + 1e-9) / _step);

	if (steps > _max_steps)
	{
		steps = _max_steps;
		_pending = 0.0;
	}
	else
	{
		_pending = std::max(0.0, _pending - steps * _step);
	}

	return steps;
}

std::chrono::milliseconds ui::step_pacer::wait() const
{
	// A stream makes room a block at a time, at a pace the pacer cannot see, so it is asked again shortly.
	if (_stream) return std::chrono::milliseconds(1);
	// The same hair as due allows, so a wait of exactly a few milliseconds does not round up to one more.
	return std::chrono::ceil<std::chrono::milliseconds>(
		std::chrono::duration<double>(std::max(0.0, _step - _pending - 1e-9)));
}

ui::shell::shell(shell_options options) : _options(std::move(options)), _pacer(_options.steps_per_second)
{
}

void ui::shell::step_rate(const double steps_per_second)
{
	if (steps_per_second <= 0.0 || _options.steps_per_second <= 0.0) return;
	_options.steps_per_second = steps_per_second;
	_pacer.rate(steps_per_second);
}

void ui::shell::pace_by(platform::audio_stream_ptr stream)
{
	_pacer.pace_by(std::move(stream));
}

void ui::shell::pause(const bool paused)
{
	if (_paused == paused) return;
	_paused = paused;
	_pacer.restart();
	if (!paused) _keys.next_step();
}

int ui::shell::run_steps(const int count, const core::function_ref<bool(int step)> script)
{
	auto run = 0;

	while (run < count && !_quitting && platform::pump_events())
	{
		if (script && !script(run)) break;
		step(_pacer.step_seconds());
		_keys.next_step();
		++run;
		present();
	}

	return run;
}

void ui::shell::quit(const int code)
{
	_exit_code = code;
	_quitting = true;
	platform::quit(code);
}

void ui::shell::system_event(const platform::os_event_type event)
{
	if (event == platform::os_event_type::graphics_device_lost)
	{
		// What the content holds belongs to the device that went; it makes it again as it next paints.
		free_graphics();
		frame().invalidate();
	}
}

void ui::shell::free_graphics()
{
	if (_root) _root->dispatch_event({element_event_type::free_graphics_resources, this});
}

bool ui::shell::init(const std::string_view command_line)
{
	_root = std::make_unique<elements>();
	_root->padding = {0, 0};
	_root->margin = {0, 0};
	_root->flex_container.direction = flex_direction::column;
	_root->flex_container.wrap = flex_wrap::no_wrap;
	_root->flex_container.align_items = flex_align::stretch;

	const auto scale = std::max(96, platform::primary_screen_dpi()) / 96.0;
	const auto scaled = [scale](const core::sizei s)
	{
		return core::sizei{core::round(s.cx * scale), core::round(s.cy * scale)};
	};

	frame_style style;
	style.drawn_caption = _options.drawn_caption;
	style.can_focus = true;
	style.can_drop = _options.accepts_drops;
	style.offscreen = _options.offscreen;
	style.resizable = _options.resizable;
	style.hardware_accelerated = _options.gpu;
	style.client_size = scaled(_options.client_size);
	style.minimum_client = scaled(_options.minimum_client);
	style.colors = _options.colors.value_or(render::color_style{style::colors.view_background, style::colors.view_text,
	                                                            style::colors.view_selected_background});

	const auto store = _options.remember_placement && !_options.offscreen ? platform::settings()
	                                                                      : platform::setting_file_ptr{};
	const auto restored = store && platform::read_placement(store, platform::placement_setting_name()).has_value();

	_frame = create_app_frame(*this, store, *this, style);

	if (!_frame)
	{
		core::log("shell", "the application's window could not be made");
		quit(1);
		return false;
	}

	_frame->title(_options.title.empty() ? std::string(core::app_name()) : _options.title);

	// Made once the window is, which no one sees before init returns, so they can read its scale.
	auto menus = make_menus();
	auto made = make_content();
	if (made) _content = made->id();
	if (!menus.empty())
	{
		if (platform::has_global_menu_bar())
		{
			ui::publish_app_menu_bar(menus);
		}
		else
		{
			_root->add(make_menu_bar(menus));
		}
	}
	_commands.add_menus(std::move(menus));

	if (made)
	{
		// The content takes what the menu bar leaves.
		made->flex = made->flex | flex_item::grow | flex_item::stretch;
		_root->add(std::move(made));
	}

	if (!restored && !_options.offscreen)
	{
		const auto window = _frame->window_bounds();
		const auto screen = platform::desktop_bounds(true);

		if (!window.is_empty() && !screen.is_empty())
		{
			// The size asked for, though no larger than the work area, in its middle.
			const core::sizei extent{std::min(window.width(), screen.width()),
			                         std::min(window.height(), screen.height())};
			_frame->window_bounds(core::center_rect(extent, screen), false);
		}
	}

	_frame->layout();
	if (!start(command_line)) return false;
	if (_agent) _agent->started();
	return true;
}

bool ui::shell::serve_agent(const std::string_view command_line)
{
	_agent = agent_host::from_command_line(*this, command_line);
	if (!_agent) return false;
	if (_agent->is_console()) return true;

	// A window nobody sees is drawn by the software renderer, whose pictures a screenshot captures, and remembers no
	// place on the desktop.
	if (_agent->options().presence != agent_presence::visible)
	{
		_options.offscreen = true;
		_options.gpu = false;
	}

	return false;
}

int ui::shell::run_console_mode()
{
	return _agent ? _agent->run_tool_once() : 0;
}

std::vector<ui::agent_command> ui::shell::agent_commands()
{
	return agent_commands_of(_commands);
}

void ui::shell::agent_targets(agent_walk& walk)
{
	const agent_region region{.scope = "window", .frame = frame().id()};
	walk.host(region, *this);
	const auto* const shown = content();
	if (!shown || !shown->is_visible()) return;

	agent_target content;
	content.kind = "content";
	content.label = "content";
	content.bounds = content_bounds();
	walk.target(region, std::move(content));
}

int ui::shell::main_loop()
{
	auto previous = core::now();

	while (platform::pump_events())
	{
		const auto now = core::now();
		const auto elapsed = now - previous;
		previous = now;

		// Nothing is stepped while nothing can be seen, unless the application runs on, or while it is paused; the
		// time is not caught up after.
		const auto standing = _minimized && !_options.run_minimized;
		if (standing || _paused)
		{
			_pacer.restart();
			std::this_thread::sleep_for(standing ? 50ms : 15ms);
			continue;
		}

		const auto steps = _pacer.due(elapsed);

		for (auto i = 0; i < steps && !_quitting; ++i)
		{
			step(_pacer.step_seconds());
			_keys.next_step();
		}

		if (steps > 0 && !_minimized) present();
		else if (steps == 0) std::this_thread::sleep_for(std::min(_pacer.wait(), std::chrono::milliseconds(2)));
	}

	return _exit_code;
}

void ui::shell::present()
{
	if (const auto* const shown = content(); shown && _frame) _frame->invalidate(shown->bounds);
}

void ui::shell::save_placement()
{
	if (_frame && _options.remember_placement && !_options.offscreen)
	{
		auto store = platform::settings();
		if (store) _frame->save_placement(store);
	}
}

bool ui::shell::can_exit()
{
	// The window still stands while the application is asked; once it is gone there is no placement to save.
	save_placement();
	return true;
}

void ui::shell::exit()
{
	// A quit that closed no window leaves it standing.
	save_placement();
	stop();
}

ui::shell::~shell()
{
	reset_controller();
}

void ui::shell::final_exit()
{
	// The gesture under the pointer can refer to the content, which goes below.
	reset_controller();
	free_graphics();

	// A frame must not outlive the renderer, which shuts down after this.
	_frame.reset();
	_root.reset();
	_commands = {};
}

bool ui::shell::key_down(const platform::key c, const platform::key_state keys)
{
	const auto code = static_cast<size_t>(std::to_underlying(c));
	const auto accelerated = code < _accelerated.size() && _accelerated[code];

	// A game's held key does not repeat its menu command: a toggle would flicker.
	if (keys.repeat && accelerated && owns_loop()) return true;

	if (_commands.key(c, keys))
	{
		if (code < _accelerated.size()) _accelerated[code] = true;
		return true;
	}

	// Alt and F10 belong to the menu bar, which takes their release, so they are never held.
	if (!keys.alt && c != platform::key::alt && c != platform::key::f10) _keys.down(c);
	return key(c, keys);
}

bool ui::shell::key_up(const platform::key c, const platform::key_state /*keys*/)
{
	const auto code = static_cast<size_t>(std::to_underlying(c));
	if (code < _accelerated.size()) _accelerated[code] = false;
	_keys.up(c);
	return false;
}

void ui::shell::track_menu(ui::frame& parent, const core::recti bounds, const std::vector<command_ptr>& commands)
{
	parent.track_menu(bounds, commands);
}

void ui::shell::track_menu(const core::recti bounds, const std::vector<command_ptr>& commands)
{
	frame().track_menu(bounds, commands);
}

void ui::shell::controller_changed()
{
	frame().invalidate();
}

ui::controller_ptr ui::shell::controller_from_location(const core::pointi loc, hit_test_context& ctx)
{
	if (!_root) return nullptr;
	return _root->controller_from_location(*this, loc, {}, ctx);
}

void ui::shell::invalidate_element(const element& e)
{
	frame().invalidate(e.invalidate_bounds());
}

void ui::shell::invalidate(const host_invalid what)
{
	if (what && host_invalid::layout) frame().layout();
	if (what && host_invalid::redraw) frame().invalidate();
}

void ui::shell::on_window_layout(render::measure_context& mc, const core::sizei extent, const bool is_minimized)
{
	const auto was_minimized = _minimized;
	_minimized = is_minimized || extent.is_empty();
	if (_minimized && !was_minimized && owns_loop() && !_options.run_minimized) minimized();
	if (_minimized) return;
	_extent = extent;
	if (_root) _root->layout(mc, core::recti(extent));
}

void ui::shell::on_window_paint(render::draw_context& dc)
{
	dc.clear(core::color(dc.colors.background, dc.colors.alpha));
	if (_root) _root->render(dc, {});
}

bool ui::shell::on_event(const frame_event& event)
{
	return ui::dispatch_or(event, [this](const frame_event& e) { return element_host::on_event(e); },
	                       [this](const pointer_move_event& e)
	{
		// Over content with nothing under the pointer to answer it, a move changes nothing on screen: the element host
		// would test again and paint the whole window for each one.
		if (!e.captured && !_tracking && !active_controller() && !_controller_invalid && _tooltip_bounds.is_empty())
		{
			hit_test_context ctx{e.loc, core::recti(_extent)};

			if (!controller_from_location(e.loc, ctx))
			{
				update_tracking(e.loc, false);
				update_cursor();
				return;
			}
		}

		element_host::on_event(pointer_move_event{{.loc = e.loc, .captured = e.captured}});
	},
	                       [this](const pointer_leave_event& e)
	{
		// With nothing under the pointer as it went, nothing on screen changes for its going.
		if (!_tracking && !active_controller() && _tooltip_bounds.is_empty())
		{
			_hover = false;
			return;
		}

		element_host::on_event(pointer_leave_event{{.loc = e.loc}});
	},
	                       [this](const wheel_event& e) -> bool
	{
		if (e.axis != platform::wheel_axis::vertical || !_root || !_root->wheel(e.loc, {}, e.delta)) return false;
		frame().invalidate();
		return true;
	},
	                       [this](const activate_event& e)
	{
		if (e.is_active) return;
		_keys.release_all();
		_commands.cancel();
		// A tooltip goes with the window's turn in front, as the pointer may never come back to take it away.
		_tooltips.hover(window(), nullptr, {});
	},
	                       [this](const focus_changed_event& e)
	{
		if (!e.has_focus) _keys.release_all();
	}, [this](const command_hover_event& e) { _tooltips.hover(window(), e.command, e.window_bounds); },
	                       [this](const tick_event&) { _tooltips.tick(); },
	                       [this](const key_event& e) -> bool { return key_down(e.key, e.keys); });
}

void ui::shell::visit_elements(core::function_ref<void(element&, core::pointi)> visit)
{
	if (_root) visit(*_root, {});
}

ui::canvas_element::canvas_element(draw_function draw) :
	element(element_options(flex_item::grow | flex_item::stretch)), _draw(std::move(draw))
{
	padding = {0, 0};
	margin = {0, 0};
}

void ui::canvas_element::render(render::draw_context& dc, const core::pointi element_offset) const
{
	const auto area = bounds.offset(element_offset);
	if (area.is_empty() || !_draw) return;

	render::scoped_clip clip(dc, area);
	_draw(dc, area);
}

core::recti ui::fit_picture(const core::sizei extent, const core::recti bounds, const bool whole_multiples,
                            const double pixel_aspect)
{
	if (extent.cx < 1 || extent.cy < 1 || bounds.is_empty()) return {};

	const auto aspect = pixel_aspect > 0.0 ? pixel_aspect : 1.0;
	const auto fit = std::min(bounds.width() / static_cast<double>(extent.cx), bounds.height() / (extent.cy * aspect));
	auto scale_x = fit;
	auto scale_y = fit * aspect;

	if (whole_multiples && fit >= 1.0)
	{
		scale_x = std::floor(fit);
		scale_y = std::max(1.0, std::round(scale_x * aspect));
		// Rounding the height up can overflow the bounds by a multiple; one less then fits.
		if (extent.cy * scale_y > bounds.height()) scale_y = std::max(1.0, scale_y - 1.0);
	}

	const auto width = std::max(1, core::round(extent.cx * scale_x));
	const auto height = std::max(1, core::round(extent.cy * scale_y));
	const auto left = bounds.left + (bounds.width() - width) / 2;
	const auto top = bounds.top + (bounds.height() - height) / 2;
	return {left, top, left + width, top + height};
}

ui::surface_element::surface_element(style s) :
	element(element_options(flex_item::grow | flex_item::stretch)), _style(s)
{
	padding = {0, 0};
	margin = {0, 0};
}

void ui::surface_element::present(const core::const_surface_ptr& picture, ui::frame& frame)
{
	_picture = picture;
	++_generation;

	// A picture the size of the last one updates the texture in place, and the scene recorded with it is
	// shown again over the picture alone.
	if (_texture && picture && !picture->empty() && picture->dimensions() == _texture_extent && !_drawn.is_empty())
	{
		if (_texture->update(picture) == render::texture_update_result::tex_updated)
		{
			_uploaded = _generation;
			frame.redraw(_drawn);
			return;
		}

		_texture.reset();
		_texture_extent = {};
	}

	frame.invalidate(bounds);
}

bool ui::surface_element::present(const core::surface_view& picture, ui::frame& frame)
{
	// The copy is written over in place while only the element holds it; one held elsewhere is left as it is.
	const auto held_elsewhere = _copy && _copy.use_count() > (_picture == _copy ? 2 : 1);
	const auto target = !_copy || held_elsewhere ? std::make_shared<core::surface>() : _copy;
	if (!target->assign(picture)) return false;
	_copy = target;
	present(_copy, frame);
	return true;
}

core::recti ui::surface_element::picture_bounds() const
{
	return _drawn;
}

std::optional<core::pointi> ui::surface_element::picture_point(const core::pointi client) const
{
	if (!_picture || _picture->empty() || _drawn.is_empty() || client.x < _drawn.left || client.y < _drawn.top ||
	    client.x >= _drawn.right || client.y >= _drawn.bottom)
	{
		return std::nullopt;
	}

	const auto extent = _picture->dimensions();
	return core::pointi{static_cast<int>(static_cast<int64_t>(client.x - _drawn.left) * extent.cx / _drawn.width()),
	                    static_cast<int>(static_cast<int64_t>(client.y - _drawn.top) * extent.cy / _drawn.height())};
}

void ui::surface_element::render(render::draw_context& dc, const core::pointi element_offset) const
{
	const auto area = bounds.offset(element_offset);
	if (_style.background.a > 0.0f) dc.draw_rect(area, _style.background);

	_drawn = {};
	if (!_picture || _picture->empty() || area.is_empty()) return;

	if (!_texture || _texture_extent != _picture->dimensions())
	{
		_texture = dc.create_texture();
		_texture_extent = {};
		_uploaded = 0;
	}

	if (!_texture) return;

	if (_uploaded != _generation)
	{
		if (_texture->update(_picture) == render::texture_update_result::failed)
		{
			_texture.reset();
			return;
		}

		_texture_extent = _picture->dimensions();
		_uploaded = _generation;
	}

	if (_placed)
	{
		_drawn = _placed->offset(element_offset);
		const render::scoped_clip clip(dc, area);
		dc.draw_texture(_texture, _drawn, 1.0f, _style.sampler);
		return;
	}

	_drawn = fit_picture(_picture->dimensions(), area, _style.whole_multiples, _style.pixel_aspect);
	dc.draw_texture(_texture, _drawn, 1.0f, _style.sampler);
}

void ui::surface_element::dispatch_event(const element_event& event)
{
	if (event.type == element_event_type::free_graphics_resources)
	{
		_texture.reset();
		_texture_extent = {};
		_uploaded = 0;
	}
}

core::surface_ptr ui::render_to_surface(element& root, const core::sizei extent, const core::color background,
                                        const double scale)
{
	if (extent.cx < 1 || extent.cy < 1) return {};

	auto surface = std::make_shared<core::surface>();
	const auto context = render::create_surface_context(surface);
	if (!context) return {};

	context->begin_draw(extent, render::default_font_size, {});
	context->scale_metrics(scale);
	root.layout(*context, core::recti(extent));
	context->clear(background);
	root.render(*context, {});
	if (context->render().failed) return {};
	return surface;
}
