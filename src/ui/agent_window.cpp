// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The agent tools over the window (ui/agent.h): what it shows (ui_state), the dialogs showing and their
// answers (dialog_respond), the open menu (menu_respond), everything that can be worked and the input that works it
// (ui_controls, ui_act), what has been exercised (coverage), the commands (command_list, command_run) and pictures of
// it (screenshot) - each from what the window shows, through the platform's own input path, so it reaches what a
// user's input would.

#include "libdesktop/ui.h"
#include "libdesktop/ui/dialogs.h"
#include "libdesktop/ui/menu.h"
#include "libdesktop/ui/menu_bar.h"
#include "agent_internal.h"

using namespace std::literals;
using ui::agent_detail::caught_up_quiet_s;
using ui::agent_detail::caught_up_timeout_s;
using ui::agent_detail::dialog_awaits_answer;
using ui::agent_detail::dialogs_and_prompts;
using ui::agent_detail::front_dialog;
using ui::agent_detail::join;
using ui::agent_detail::modal_now;
using ui::agent_detail::open_menu;
using ui::agent_detail::opened_since;
using ui::agent_detail::plain_label;
using ui::agent_detail::send_click;
using ui::agent_detail::send_context_menu;
using ui::agent_detail::send_key;
using ui::agent_detail::send_key_down;
using ui::agent_detail::send_key_up;
using ui::agent_detail::send_pointer;
using ui::agent_detail::send_text;
using ui::agent_detail::send_wheel;
using ui::agent_detail::short_label;
using ui::agent_detail::wait_property;
using ui::agent_detail::work_shown;
using ui::agent_detail::write_dialogs;

namespace
{
	// A click on a button to make later: what runs before it can take the button away. Empty for none.
	std::function<void()> later_click(const ui::agent_control& button)
	{
		if (button.id == 0) return {};

		return [button]
		{
			if (auto* const b = button.find<ui::button>()) b->click();
		};
	}

	const ui::agent_target* find_target(const std::vector<ui::agent_target>& targets, const std::string_view id)
	{
		const auto found = std::ranges::find_if(targets, [id](const ui::agent_target& t) { return t.id == id; });
		return found == targets.end() ? nullptr : &*found;
	}

	// The application's commands by what each runs, looked up once a call rather than once a target.
	using command_index = std::unordered_map<const ui::command*, ui::agent_command>;

	command_index index_commands(const ui::agent_host& host)
	{
		command_index index;
		for (auto& c : host.commands())
			if (c.command) index.emplace(c.command.get(), std::move(c));
		return index;
	}

	const ui::agent_command* indexed(const command_index& index, const ui::command_ptr& command)
	{
		const auto found = command ? index.find(command.get()) : index.end();
		return found == index.end() ? nullptr : &found->second;
	}

	// The ids most like one not found, for the error that says so.
	std::vector<std::string> similar_ids(const std::vector<ui::agent_target>& targets, const std::string_view id)
	{
		constexpr size_t most = 8;
		const auto slash = id.rfind('/');
		const auto last = id.substr(slash == std::string_view::npos ? 0 : slash + 1);
		std::vector<std::string> result;

		for (const auto& t : targets)
		{
			if (result.size() >= most) break;
			if (core::ifind(t.id, last) != std::string_view::npos) result.push_back(t.id);
		}

		return result;
	}

	void write_target(core::json::writer& json, const command_index& index, const ui::agent_target& t,
	                  const std::map<std::string, int, std::less<>>& used, const core::pointi offset)
	{
		json.object().text("id", t.id).text("scope", t.scope).text("kind", t.kind).text("label", t.label);
		json.boolean("enabled", t.enabled);
		if (!t.why_disabled.empty()) json.text("why_disabled", t.why_disabled);
		if (t.checked) json.boolean("checked", *t.checked);
		if (t.value) json.text("value", *t.value);

		if (const auto* const c = indexed(index, t.command))
		{
			json.text("command", c->name);
			if (const auto need = ui::agent_tier_name(c->need); !need.empty()) json.text("needs", need);
		}
		else if (const auto need = ui::agent_tier_name(t.need); !need.empty())
		{
			json.text("needs", need);
		}

		if (t.submenu) json.boolean("submenu", true);

		if (!t.path.empty())
		{
			json.key("path").array();
			for (const auto& row : t.path) json.text(row);
			json.end_array();
		}

		if (!t.visible.is_empty() && !t.visible.contains(t.bounds.center())) json.boolean("scrolled_away", true);
		const auto bounds = t.bounds.offset(offset);
		json.key("bounds").array().integer(bounds.left).integer(bounds.top).integer(bounds.width());
		json.integer(bounds.height()).end_array();
		if (const auto found = used.find(t.id); found != used.end()) json.integer("used", found->second);
		json.end_object();
	}

	std::string target_text(const command_index& index, const ui::agent_target& t)
	{
		auto text = t.id;
		if (t.checked) text += *t.checked ? " [x]" : " [ ]";
		if (t.value) text += std::format(" = '{}'", short_label(*t.value));
		if (t.submenu) text += " >";
		if (const auto* const c = indexed(index, t.command);
		    c && t.kind != "button" && t.kind != "item" && t.kind != "menu")
			text += std::format(" ({})", c->name);
		if (!t.enabled)
			text += t.why_disabled.empty() ? " (disabled)"s : std::format(" (disabled: {})", t.why_disabled);
		return text;
	}
	struct act_request
	{
		std::string tool;
		std::string id;
		std::string action = "press";
		std::string text;
		platform::key key = platform::key::none;
		platform::key_state keys;
		core::pointi drag;
		int notches = 0;
		// menu_respond's: the rows to press, from the first level down, or none with cancel.
		std::vector<std::string> path;
		bool cancel = false;
	};

	core::mcp::tool_result act_answer(const ui::agent_host& host, const act_request& r, const bool opened,
	                                  const std::string& failed)
	{
		const auto what = r.tool == "menu_respond"
		                      ? (r.cancel ? "Cancelled the menu"s : std::format("Chose {}", join(r.path, " > ")))
		                      : std::format("{} {}", r.action, r.id);
		core::json::writer json;
		json.object().text("tool", r.tool).text("id", r.id).text("action", r.cancel ? "cancel"sv : r.action);
		json.boolean("opened", opened);
		if (!failed.empty()) json.text("failed", failed);
		json.key("window").raw(host.view_json(10));
		json.key("dialogs").raw(host.dialogs_json());
		json.key("menu").raw(host.menu_json());
		json.end_object();

		const auto view = host.view_text(0);
		auto text = !failed.empty() ? std::format("{}: {}. {}", what, failed, view)
		            : opened        ? std::format("{}: a dialog or menu opened, which waits on an answer.", what)
		                            : std::format("{}. {}", what, view);
		text += host.dialogs_text();
		text += host.menu_text();
		return core::mcp::structured_result(std::move(text), json.str(), !failed.empty());
	}

	// Presses the open menu's rows along a path: each submenu on the way opened as a press opens it, then the last row
	// chosen. A row named alone is looked for in the deepest level open first. Why not, where it cannot be.
	std::string press_menu_path(ui::agent_host& host, const std::vector<std::string>& path,
	                            std::map<std::string, int, std::less<>>& used)
	{
		const auto left = platform::pointer_button::left;

		for (size_t i = 0; i < path.size(); ++i)
		{
			const auto targets = host.targets();
			const ui::agent_target* found = nullptr;

			for (auto t = targets.rbegin(); t != targets.rend() && !found; ++t)
			{
				if (t->scope != "menu" || t->path.empty() || core::icmp(t->path.back(), path[i]) != 0) continue;

				// A path from the first level is matched row by row; a row named alone, at any depth.
				const auto matches = path.size() == 1 ||
				                     (t->path.size() == i + 1 &&
				                      std::ranges::equal(t->path, std::span(path).first(i + 1),
				                                         [](const std::string& a, const std::string& b)
				{ return core::icmp(a, b) == 0; }));
				if (matches) found = &*t;
			}

			if (!found)
			{
				return std::format("the menu shows no '{}'",
				                   join(std::vector(path.begin(), path.begin() + static_cast<ptrdiff_t>(i) + 1),
				                        " > "));
			}

			if (!found->enabled)
			{
				return std::format("'{}' is disabled{}", found->label,
				                   found->why_disabled.empty() ? "" : ": " + found->why_disabled);
			}

			const auto last = i + 1 == path.size();

			if (last)
			{
				if (found->submenu) return std::format("'{}' opens a submenu: name a row of it", found->label);

				// What is chosen runs as its command would from command_run, and needs what that needs; a row with no
				// command of the window's own - one made for what the menu is on - can change anything.
				const auto c = host.find_command(found->command);
				const auto why = c                            ? host.command_refusal(*c)
				                 : host.options().allow.write ? std::string{}
				                                              : std::format("'{}' acts on what the menu is on, which "
				                                                            "needs -mcp-allow:write",
				                                                            found->label);
				if (!why.empty()) return why;
				++used[found->id];
			}
			else if (!found->submenu)
			{
				return std::format("'{}' opens no submenu", found->label);
			}

			const auto at = found->bounds.center();
			send_pointer(found->frame, platform::pointer_action::move, left, at);
			if (!send_click(found->frame, at, left, {})) return "the menu took no input";
		}

		return {};
	}

	// A chord as a keyboard sends it: each modifier it names pressed as a key of its own before the key and let go
	// after it, for what reads the keys themselves - an emulator's keyboard.
	void send_chord(const ui::frame_id frame, const platform::key key, const platform::key_state keys)
	{
		using enum platform::key;
		platform::key_state held_mods;
		const auto set = [&held_mods](const platform::key modifier, const bool held)
		{
			if (modifier == control) held_mods.control = held;
			else if (modifier == shift) held_mods.shift = held;
			else if (modifier == left_meta) held_mods.meta = held;
			else held_mods.alt = held;
		};
		std::vector<platform::key> pressed;
		for (const auto& [named, modifier] : {std::pair{keys.control, control}, std::pair{keys.shift, shift},
		                                      std::pair{keys.alt, alt}, std::pair{keys.meta, left_meta}})
		{
			if (!named || key == modifier) continue;
			set(modifier, true);
			send_key_down(frame, modifier, held_mods);
			pressed.push_back(modifier);
		}
		send_key(frame, key, keys);
		for (auto i = pressed.rbegin(); i != pressed.rend(); ++i)
		{
			set(*i, false);
			send_key_up(frame, *i, held_mods);
		}
	}

	// Gives the target the input the action is, as the platform gives its window real input: the pointer moved to it
	// first, as a hand moves it. Why not, where it took none.
	std::string perform(ui::agent_host& host, const act_request& r, std::map<std::string, int, std::less<>>& used)
	{
		using namespace ui;

		if (r.cancel)
		{
			if (auto* const session = open_menu_session()) session->cancel();
			return {};
		}

		if (!r.path.empty()) return press_menu_path(host, r.path, used);

		auto targets = host.targets();
		const auto* found = find_target(targets, r.id);
		if (!found) return "it is no longer shown";

		// One its frame has scrolled out of sight is scrolled into view first, as a user scrolls to it. The frame is laid
		// out then, as it is before any input a user could give next, so the controls in it have moved with the scroll.
		if (found->reveal && !found->visible.is_empty() && !found->visible.contains(found->bounds.center()))
		{
			found->reveal(found->bounds);
			if (auto* const frame = find_frame(found->frame)) frame->layout();
			targets = host.targets();
			found = find_target(targets, r.id);
			if (!found) return "it went once scrolled into view";
		}

		const auto target = *found;
		const auto frame = target.frame;
		const auto at = target.bounds.center();
		const auto left = platform::pointer_button::left;
		const auto keys = r.keys;
		const auto move = [&](const core::pointi p)
		{
			return send_pointer(frame, platform::pointer_action::move, left, p, keys);
		};

		if (!move(at)) return "its window takes no input now: a dialog holds it";
		++used[target.id];

		if (r.action == "hover") return {};

		if (r.action == "press")
		{
			send_click(frame, at, left, keys);
		}
		else if (r.action == "double_click")
		{
			send_click(frame, at, left, keys);
			send_pointer(frame, platform::pointer_action::double_click, left, at, keys);
			send_pointer(frame, platform::pointer_action::up, left, at, keys);
		}
		else if (r.action == "right_click")
		{
			send_click(frame, at, platform::pointer_button::right, keys);
			send_context_menu(frame, at);
		}
		else if (r.action == "drag")
		{
			constexpr auto steps = 8;
			send_pointer(frame, platform::pointer_action::down, left, at, keys);
			for (auto i = 1; i <= steps; ++i) move({at.x + r.drag.x * i / steps, at.y + r.drag.y * i / steps});
			send_pointer(frame, platform::pointer_action::up, left, at + r.drag, keys);
		}
		else if (r.action == "wheel")
		{
			constexpr auto wheel_detent = 120;
			send_wheel(frame, at, r.notches * wheel_detent, keys);
		}
		else if (r.action == "type")
		{
			// As a user replaces what a box holds: a press into it, Ctrl+A, then the text, Enter starting each new line.
			send_click(frame, at, left, {});
			send_key(frame, platform::key::a, platform::key_state::primary_only());
			size_t start = 0;

			for (auto end = r.text.find('\n'); start <= r.text.size(); end = r.text.find('\n', start))
			{
				const auto line = std::string_view(r.text).substr(start, end == std::string::npos ? end : end - start);
				if (!line.empty()) send_text(frame, line);
				if (end == std::string::npos) break;
				send_key(frame, platform::key::enter, {});
				start = end + 1;
			}
		}
		else if (r.action == "key")
		{
			// The keyboard goes to it as Tab takes it there, then the key is pressed.
			if (auto* const control = target.control.find<ui::control>()) control->focus();
			else if (target.focus) target.focus();
			else if (auto* const content = target.kind == "content" ? find_frame(frame) : nullptr) content->focus();

			send_chord(frame, r.key, r.keys);
		}

		// What it did is looked at again where the pointer is now, as the platform's own pointer would be.
		if (r.action != "key" && r.action != "right_click") move(r.action == "drag" ? at + r.drag : at);
		return {};
	}

	// Gives the input as the call's job, in a task of its own, so a dialog or menu it opens runs its loop there. The
	// call is answered as soon as one opens, or once the window has caught up with what the input did.
	void act(ui::agent_host& host, const core::mcp::call_ptr& call, act_request request,
	         std::map<std::string, int, std::less<>>& used)
	{
		const auto job = host.start_job(request.tool);
		const auto before = modal_now(host);

		host.when([&host, job, before] { return job->is_done() || opened_since(host, before); }, 0.0,
		          ui::agent_host::longest_wait_seconds, [&host, job, request](const bool met)
		{
			if (met && !job->is_done()) job->complete(act_answer(host, request, true, {}));
		});

		host.scope().run_ui([&host, &used, job, request = std::move(request)]
		{
			if (job->is_done()) return;
			const auto failed = perform(host, request, used);

			if (!failed.empty())
			{
				if (!job->is_done()) job->complete(act_answer(host, request, false, failed));
				return;
			}

			host.when([&host, job] { return job->is_done() || host.app().agent_caught_up(); }, caught_up_quiet_s,
			          caught_up_timeout_s, [&host, job, request](bool)
			{
				if (job->is_done()) return;
				// Work the input left a dialog showing - a file being saved - is part of it, done once that has gone.
				host.when([&host, job] { return job->is_done() || work_shown(host).empty(); }, 0.0,
				          ui::agent_host::longest_wait_seconds, [&host, job, request](bool)
				{
					if (!job->is_done()) job->complete(act_answer(host, request, false, {}));
				});
			});
		});

		host.wait(call, job, ui::agent_host::wait_seconds(*call), false);
	}

	// Capture makes new files; one saved over a file already there changes the user's files, which needs write.
	std::string replace_refusal(const ui::agent_host& host, const core::file_path& path)
	{
		if (host.options().allow.write || !platform::exists(path)) return {};
		return std::format("{} is there already, and replacing it needs -mcp-allow:write", path.str());
	}

	core::const_surface_ptr fit_within(const core::surface_ptr& captured, const int longest)
	{
		const auto extent = captured->dimensions();
		const auto side = std::max(extent.cx, extent.cy);
		if (longest <= 0 || side <= longest) return captured;

		const auto scale = longest / static_cast<double>(side);
		const core::sizei fitted{std::max(1, core::round(extent.cx * scale)),
		                         std::max(1, core::round(extent.cy * scale))};
		core::surface_ptr reduced;
		if (core::area_downscale(captured, reduced, fitted) && reduced) return reduced;
		return captured;
	}

	// The client area of a capture that holds the window's frame as well, as Windows' does of a window the platform
	// frames: what a screenshot shows, the same on every system.
	core::surface_ptr client_part(const ui::frame& frame, const core::surface_ptr& captured)
	{
		const auto extent = frame.client_extent();
		const auto bounds = frame.window_bounds();
		const auto size = captured->dimensions();
		if (extent.is_empty() || size == extent || size != bounds.extent()) return captured;

		const auto origin = frame.client_to_screen({});
		const core::recti client(core::pointi{origin.x - bounds.left, origin.y - bounds.top}, extent);
		if (client.left < 0 || client.top < 0 || client.right > size.cx || client.bottom > size.cy) return captured;

		auto result = std::make_shared<core::surface>();
		result->copy(*captured, client);
		return result;
	}

	// A window a screenshot draws over the one it captures, as kind names it, and where it is in the picture.
	struct placed_window
	{
		std::string_view kind;
		core::recti bounds;
	};

	// Draws src over dst with its top left at origin, blending by src's straight alpha where it has some.
	void draw_over(core::surface& dst, const core::surface& src, const core::pointi origin, const bool blend)
	{
		const auto size = src.dimensions();
		const auto limit = dst.dimensions();

		for (auto y = std::max(0, -origin.y); y < size.cy && origin.y + y < limit.cy; ++y)
		{
			const auto* const from = std::bit_cast<const uint32_t*>(src.pixels_line(y));
			auto* const to = std::bit_cast<uint32_t*>(dst.pixels_line(origin.y + y));

			for (auto x = std::max(0, -origin.x); x < size.cx && origin.x + x < limit.cx; ++x)
			{
				const auto pixel = from[x];
				const auto alpha = blend ? pixel >> 24 : 255u;
				if (alpha == 0) continue;
				auto& under = to[origin.x + x];
				if (alpha == 255)
				{
					under = pixel | 0xff000000u;
					continue;
				}
				uint32_t mixed = 0xff000000u;
				for (const auto shift : {0u, 8u, 16u})
				{
					const auto over = (pixel >> shift) & 0xffu;
					const auto back = (under >> shift) & 0xffu;
					mixed |= ((over * alpha + back * (255u - alpha) + 127u) / 255u) << shift;
				}
				under = mixed;
			}
		}
	}

	// The picture with the windows the frame shows beside its own - a menu, a bubble - drawn where the user sees them.
	// One that reaches past the window grows the picture to hold it, up to the window's own size on each side, and
	// what lies outside the window is checkered. window_origin is where the window's client area is in the picture.
	core::surface_ptr with_shown_windows(const ui::frame& frame, const core::surface_ptr& picture,
	                                     core::pointi& window_origin, std::vector<placed_window>& placed)
	{
		struct part
		{
			core::recti screen;
			core::surface_ptr pixels;
			std::string_view kind;
		};

		const auto extent = picture->dimensions();
		const core::recti client(frame.client_to_screen({}), extent);
		const auto reach = client.inflate(extent.cx, extent.cy);
		auto area = client;
		std::vector<part> parts;
		std::vector<ui::frame_id> menus;
		if (const auto* const menu = ui::open_menu_session()) menus = menu->popups();

		for (const auto& shown : frame.shown_windows())
		{
			if (shown.type == ui::shown_window::kind::presentation) continue;
			const auto& window = shown.frame.get();
			auto pixels = window.capture();
			if (!pixels) continue;
			const core::recti screen(window.client_to_screen({}), pixels->dimensions());
			const auto kind = shown.type == ui::shown_window::kind::bubble           ? std::string_view{"bubble"}
			                  : std::ranges::find(menus, window.id()) != menus.end() ? std::string_view{"menu"}
			                                                                         : std::string_view{"popup"};
			const auto shown_part = screen.intersection(reach);
			if (!shown_part.is_empty())
			{
				area = core::recti(std::min(area.left, shown_part.left), std::min(area.top, shown_part.top),
				                   std::max(area.right, shown_part.right), std::max(area.bottom, shown_part.bottom));
			}
			parts.push_back({screen, std::move(pixels), kind});
		}

		if (parts.empty()) return picture;

		auto canvas = std::make_shared<core::surface>();
		if (!canvas->alloc(area.width(), area.height(), core::pixel_format::bgra8, core::orientation::top_left))
			return picture;

		for (auto y = 0; y < area.height(); ++y)
		{
			auto* const row = std::bit_cast<uint32_t*>(canvas->pixels_line(y));
			for (auto x = 0; x < area.width(); ++x) row[x] = ((x / 8 + y / 8) % 2) != 0 ? 0xff7a7a7au : 0xff6a6a6au;
		}

		window_origin = {client.left - area.left, client.top - area.top};
		draw_over(*canvas, *picture, window_origin, false);

		for (const auto& p : parts)
		{
			const core::pointi origin{p.screen.left - area.left, p.screen.top - area.top};
			draw_over(*canvas, *p.pixels, origin, p.kind == "bubble");
			placed.push_back({p.kind, core::recti(origin, p.screen.extent())});
		}

		return canvas;
	}

	core::mcp::tool_result take_screenshot(ui::agent_host& host, const std::string& target, const std::string& path,
	                                       const bool include_image, const int max_size, const bool settled,
	                                       const bool popups)
	{
		ui::frame* frame = &host.app().agent_window();
		core::surface_ptr picture;
		core::pointi window_origin;
		std::vector<placed_window> placed;

		if (target == "presentation")
		{
			const auto shown = frame->shown_windows();
			const auto presentation = std::ranges::find_if(shown, [](const ui::shown_window& w)
			{ return w.type == ui::shown_window::kind::presentation; });
			if (presentation == shown.end()) return core::mcp::tool_result::error("Nothing is shown on another screen");
			picture = presentation->frame.get().capture();
			if (!picture)
				return core::mcp::tool_result::error("The other screen could not be captured: log_read says why");
		}
		else
		{
			if (target == "dialog")
			{
				const auto d = front_dialog(host);
				if (!d) return core::mcp::tool_result::error("No dialog is open");
				frame = ui::find_frame(d->frame);
				if (!frame) return core::mcp::tool_result::error("The dialog has closed");
			}

			const auto captured = frame->capture();
			if (!captured) return core::mcp::tool_result::error("The window could not be captured: log_read says why");
			picture = client_part(*frame, captured);
			if (popups) picture = with_shown_windows(*frame, picture, window_origin, placed);
		}

		const auto surface = fit_within(picture, max_size);
		const auto dimensions = surface->dimensions();
		const auto scaled = dimensions.cx / static_cast<double>(std::max(1, picture->dimensions().cx));
		core::mcp::tool_result result;
		std::string text;
		// Encoded once, whether saved, returned or both.
		std::vector<uint8_t> png;
		const auto as_png = [&png, &surface]() -> const std::vector<uint8_t>&
		{
			if (png.empty()) png = platform::encode_png(surface->view());
			return png;
		};

		if (!path.empty())
		{
			const core::file_path file_path(path);
			const auto extension = std::string(file_path.extension());
			const auto bytes = core::icmp(extension, ".png") == 0 ? as_png()
			                                                      : host.app().agent_encode(surface, extension);
			const auto file = bytes.empty() ? platform::file_ptr{}
			                                : platform::open_file(file_path, platform::file_open_mode::create);
			const auto saved = file && file->write(bytes.data(), bytes.size()) == bytes.size();
			if (!saved) return core::mcp::tool_result::error(std::format("The picture could not be saved to {}", path));
			text = std::format("Saved {}, {}x{}", path, dimensions.cx, dimensions.cy);
		}

		if (include_image)
		{
			if (as_png().empty()) return core::mcp::tool_result::error("The picture could not be encoded");

			core::mcp::content image;
			image.kind = core::mcp::content::kind_t::image;
			image.data.assign(reinterpret_cast<const char*>(png.data()), png.size());
			image.mime_type = "image/png";
			result.content.push_back(std::move(image));
			if (text.empty()) text = std::format("{}x{}", dimensions.cx, dimensions.cy);
		}

		if (!settled) text += std::format("; taken while still busy: {}", join(host.busy(), ", "));
		if (!placed.empty())
		{
			std::vector<std::string> kinds;
			kinds.reserve(placed.size());
			for (const auto& p : placed) kinds.emplace_back(p.kind);
			text += std::format("; with {} drawn over the window", join(kinds, ", "));
		}
		result.content.insert(result.content.begin(), core::mcp::content{.text = std::move(text)});

		const auto in_picture = [scaled](const core::recti r)
		{
			return core::recti(core::round(r.left * scaled), core::round(r.top * scaled), core::round(r.right * scaled),
			                   core::round(r.bottom * scaled));
		};
		const auto write_rect = [](core::json::writer& json, const core::recti r)
		{
			json.integer("x", r.left).integer("y", r.top).integer("width", r.width()).integer("height", r.height());
		};

		core::json::writer json;
		json.object().integer("width", dimensions.cx).integer("height", dimensions.cy).boolean("settled", settled);
		if (!path.empty()) json.text("path", path);
		if (!placed.empty())
		{
			json.key("window").object();
			write_rect(json, in_picture(core::recti(window_origin, frame->client_extent())));
			json.end_object().key("popups").array();
			for (const auto& p : placed)
			{
				json.object().text("kind", p.kind);
				write_rect(json, in_picture(p.bounds));
				json.end_object();
			}
			json.end_array();
		}
		json.end_object();
		result.structured = json.str();
		return result;
	}
}

namespace ui
{
	namespace
	{
		void add_state_and_command_tools(agent_host& h)
		{
		{
			core::mcp::tool t;
			t.name = "ui_state";
			t.title = "What the window shows";
			t.description =
				"What the window shows now, as the application describes it - its view and what is selected, "
				"naming the first list of what it lists - its size, whether it is busy, any dialog in front - its "
				"text, buttons, check boxes and fields, for dialog_respond - and the menu open - its rows, for "
				"menu_respond.";
			t.input_schema =
				R"({"type":"object","properties":{"list":{"type":"integer","minimum":0,"maximum":500,"description":"How many items to name, where the window lists any; 20 by default"}},"additionalProperties":false})";
			t.annotations.read_only = true;
			t.annotations.idempotent = true;
			t.handler = [&h](const core::mcp::call_ptr& call)
			{
				const auto listed = static_cast<size_t>(call->number("list").value_or(20));
				const auto dialogs = dialogs_and_prompts(h);
				const auto busy = h.busy();
				auto& window = h.app().agent_window();
				const auto client = window.client_extent();

				core::json::writer json;
				json.object();
				auto text = h.app().agent_view(json, listed);
				json.key("window").object().integer("width", client.cx).integer("height", client.cy);
				json.boolean("maximized", window.is_maximized()).end_object();
				json.key("busy").array();
				for (const auto& b : busy) json.text(b);
				json.end_array();
				json.boolean("menu_open", is_menu_active());
				json.key("menu").raw(h.menu_json());
				write_dialogs(json, dialogs);
				json.end_object();

				if (text.empty()) text = std::format("The window is {}x{}", client.cx, client.cy);
				if (!busy.empty()) text += "\nBusy: " + join(busy, ", ");
				if (is_menu_active())
				{
					const auto menu = h.menu_text();
					text += menu.empty() ? "\nA menu is open."s : menu;
				}
				text += agent_detail::dialogs_text(dialogs);
				call->finish(core::mcp::structured_result(std::move(text), json.str()));
			};
			h.add(std::move(t), agent_tier::read, true);
		}

		{
			core::mcp::tool t;
			t.name = "command_list";
			t.title = "List the commands";
			t.description =
				"Every command the window offers - what its menus, toolbars and keys run - by the name "
				"command_run takes: what each is called, whether it can run now and if not why, whether it is "
				"checked, its keys, and what it needs of the session beyond reading. contains narrows the list to "
				"names or text with those letters.";
			t.input_schema =
				R"({"type":"object","properties":{"contains":{"type":"string"},"enabled_only":{"type":"boolean"}},"additionalProperties":false})";
			t.annotations.read_only = true;
			t.annotations.idempotent = true;
			t.handler = [&h](const core::mcp::call_ptr& call)
			{
				const auto contains = call->text("contains");
				const auto enabled_only = call->flag("enabled_only", false);
				h.app().agent_update();

				core::json::writer json;
				json.object().key("commands").array();
				std::string text;
				auto count = 0;

				for (const auto& c : h.commands())
				{
					const auto& command = c.command;
					if (!command) continue;
					const auto label = plain_label(command->text);

					if (!contains.empty() && core::ifind(c.name, contains) == std::string_view::npos &&
					    core::ifind(label, contains) == std::string_view::npos)
					{
						continue;
					}

					if (enabled_only && !command->enable) continue;

					const auto need = agent_tier_name(c.need);
					json.object().text("name", c.name).text("text", label);
					if (!command->tooltip_text.empty()) json.text("tooltip", command->tooltip_text);
					json.boolean("enabled", command->enable);
					if (!command->enable && !command->disabled_reason.empty())
						json.text("why_disabled", command->disabled_reason);
					if (command->checkable || command->checked) json.boolean("checked", command->checked);
					if (const auto keys = accelerator_text(*command); !keys.empty()) json.text("keys", keys);
					if (!need.empty()) json.text("needs", need);
					json.end_object();

					text += std::format("\n{} - {}{}{}", c.name, label, command->enable ? "" : " (disabled)",
					                    need.empty() ? ""s : std::format(" [{}]", need));
					++count;
				}

				json.end_array().integer("count", count).end_object();
				call->finish(core::mcp::structured_result(std::format("{} commands:{}", count, text), json.str()));
			};
			h.add(std::move(t), agent_tier::read, true);
		}

		{
			core::mcp::tool t;
			t.name = "command_run";
			t.title = "Run a command";
			t.description =
				"Runs a command as its menu item, button or key would, by the name command_list gives. One that "
				"cannot run now says why, and one that needs a tier the session lacks is refused. One that opens "
				"a menu opens it as a press on its button does, and answers with the menu, which menu_respond "
				"chooses from; one that opens a dialog answers with the dialog, which dialog_respond answers.";
			t.input_schema = std::format(
				R"({{"type":"object","properties":{{"command":{{"type":"string"}},{}}},"required":["command"],"additionalProperties":false}})",
				wait_property);
			t.handler = [&h](const core::mcp::call_ptr& call)
			{
				const auto name = call->text("command");
				h.app().agent_update();
				const auto found = h.find_command(name);

				if (!found || !found->command)
				{
					call->finish(core::mcp::tool_result::error(
						std::format("There is no command {}: command_list names them", name)));
					return;
				}

				if (const auto why = h.command_refusal(*found); !why.empty())
				{
					call->finish(core::mcp::tool_result::error(why));
					return;
				}

				if (h.refused_while_modal(call)) return;

				const auto command = found->command;

				if (!command->enable)
				{
					const auto why = !command->disabled_reason.empty() ? command->disabled_reason
					                                                   : "it is not offered here"s;
					auto message = std::format("{} cannot run now: {}", found->name, why);

					// A command waiting on what the window loads is refused meanwhile, and its reason can mislead.
					if (const auto busy = h.busy(); !busy.empty())
					{
						message += std::format(". {} is still busy - {} - which may be why: wait_until_idle, then try "
						                       "again",
						                       h.server()->info().name, join(busy, ", "));
					}

					call->finish(core::mcp::tool_result::error(std::move(message)));
					return;
				}

				const auto job = h.start_job("command_run");

				// A task of its own: a command that opens a dialog or a menu runs its loop in it, and this call is answered
				// with the dialog or menu meanwhile. What the command did is read once the window has caught up with it.
				const auto posted = h.scope().run_ui([&h, job, c = *found]
				{
					if (job->is_done()) return;
					if (!c.command->invoke && c.command->menu)
					{
						if (!h.open_command_menu(c.command))
						{
							job->complete(core::mcp::tool_result::error(std::format("{}: the menu did not open", c.name)));
							return;
						}
					}
					else if (const auto result = h.app().agent_run(c); !result)
					{
						job->complete(core::mcp::tool_result::error(std::format("{}: {}", c.name, result.diagnostic)));
						return;
					}

					h.when([&h, job] { return job->is_done() || h.app().agent_caught_up(); }, caught_up_quiet_s,
					       caught_up_timeout_s, [&h, job, name = c.name](bool)
					{
						if (job->is_done()) return;
						// Work the command left a dialog showing - an edit being saved - is part of it, done once it has gone.
						h.when([&h, job] { return job->is_done() || work_shown(h).empty(); }, 0.0,
						       agent_host::longest_wait_seconds, [&h, job, name](bool)
						{
							if (job->is_done()) return;
							core::json::writer json;
							json.object().text("command", name);
							h.app().agent_view(json, 10);
							json.end_object();
							const auto view = h.view_text(0);
							job->complete(core::mcp::structured_result(view.empty() ? std::format("Ran {}.", name)
							                                                        : std::format("Ran {}. {}", name, view),
							                                           json.str()));
						});
					});
				});

				if (!posted) job->complete(core::mcp::tool_result::error("The command could not be queued"));
				h.wait(call, job, agent_host::wait_seconds(*call), true);
			};
			h.add(std::move(t), agent_tier::read, true);
		}
	}

	void add_dialog_and_menu_tools(agent_host& h, auto& used)
	{
		{
			core::mcp::tool t;
			t.name = "dialog_respond";
			t.title = "Answer a dialog";
			t.description =
				"Answers the dialog in front, as ui_state shows it: fills fields by their label - a date as yyyy-mm-dd "
				"hh:mm:ss, a choice by one of its items - and sets check boxes and radio buttons by their text, then presses "
				"a button by its text - or cancels the dialog, as Escape does. choose picks a row of the list a search fills "
				"by its text, as a click picks it, and then presses the button named, or else the default one. One the "
				"system puts up itself, marked system, is answered by its buttons or cancelled. A session that may not "
				"write can only cancel: the rest can change files. Answers once the dialog has closed or another has "
				"opened, with what is in front then.";
			t.input_schema = std::format(
				R"({{"type":"object","properties":{{"button":{{"type":"string","description":"The text of the button to press"}},"choose":{{"type":"string","description":"The text of a row of the dialog's list"}},"cancel":{{"type":"boolean"}},"checks":{{"type":"object","additionalProperties":{{"type":"boolean"}},"description":"Check boxes and radio buttons, by their text"}},"fields":{{"type":"object","additionalProperties":{{"type":"string"}},"description":"Fields, by their label"}},{}}},"additionalProperties":false}})",
				wait_property);
			t.handler = [&h](const core::mcp::call_ptr& call)
			{
				auto dialogs = dialogs_and_prompts(h);
				const auto refuse = [&call](std::string why)
				{
					call->finish(core::mcp::tool_result::error(std::move(why)));
				};

				if (dialogs.empty())
				{
					return refuse(is_menu_active() ? "A menu is open, not a dialog: menu_respond chooses from it"
					                               : "No dialog is open");
				}

				auto& target = dialogs.back();
				const auto cancel = call->flag("cancel", false);
				const auto button = call->text("button");
				const auto choose = call->text("choose");
				const auto* const checks = agent_named_values(call->arguments(), "checks");
				const auto* const fields = agent_named_values(call->arguments(), "fields");

				if (cancel && (!button.empty() || !choose.empty()))
					return refuse("Press a button or choose a row, or cancel: not both");
				if (!cancel && button.empty() && choose.empty() && !checks && !fields)
					return refuse("Say what to do: fields or checks to set, a row to choose, a button to press, or cancel");

				if ((!button.empty() || !choose.empty() || checks || fields) && !h.options().allow.write)
				{
					return refuse("This session can only cancel a dialog: pressing a button, choosing a row, setting a "
					              "check box or filling a field can change files, which needs -mcp-allow:write");
				}

				const auto answered_with = [&h](const bool closed)
				{
					const auto now = dialogs_and_prompts(h);
					core::json::writer json;
					json.object().boolean("closed", closed);
					write_dialogs(json, now);
					const auto view = h.app().agent_view(json, 0);
					json.end_object();

					auto text = now.empty() ? "The dialog has closed. " + view
					                        : "In front now:" + agent_detail::dialogs_text(now);
					if (!closed) text = "The dialog is still open. " + text;
					return core::mcp::structured_result(std::move(text), json.str());
				};

				// The system's own: pressed by its button's text, or cancelled, through the platform; it has nothing else a
				// session can set. The answer waits for it to go, or for what it asks to have been answered.
				if (const auto prompt = target.system_prompt; prompt != 0)
				{
					if (checks || fields || !choose.empty())
					{
						return refuse("Nothing was changed: a dialog the system shows is answered by its buttons alone." +
						              agent_detail::dialogs_text({target}));
					}

					if (!button.empty() && std::ranges::none_of(target.form.buttons, [&button](const auto& b)
					{ return core::icmp(b.text, button) == 0; }))
					{
						return refuse(std::format("Nothing was changed: there is no button '{}'.{}", button,
						                          agent_detail::dialogs_text({target})));
					}

					platform::run_ui([prompt, button] { platform::answer_system_prompt(prompt, button); });
					h.answer_when(call, "dialog_respond", [prompt] { return !platform::system_prompt_shown(prompt); }, 0.2,
					              agent_host::wait_seconds(*call), false, answered_with);
					return;
				}

				// Everything is found before anything is touched, so a wrong name changes nothing.
				std::vector<std::string> problems;
				agent_form_answer answer;
				const agent_form::button_part* press = nullptr;
				const auto& form = target.form;

				if (fields) answer.find_fields(form, *fields, agent_form_answer::field_need::enabled, problems);
				if (checks) answer.find_checks(form, *checks, problems);

				if (!button.empty())
				{
					const auto found = std::ranges::find_if(form.buttons, [&button](const auto& b)
					{ return core::icmp(b.text, button) == 0; });

					if (found == form.buttons.end()) problems.push_back(std::format("there is no button '{}'", button));
					else if (!found->enabled) problems.push_back(std::format("'{}' is disabled", button));
					else press = &*found;
				}

				// A row is chosen as a click chooses it; the dialog is then answered by its default button, where no other
				// is named.
				const agent_element::row* chosen = nullptr;

				if (!choose.empty())
				{
					const auto found = std::ranges::find_if(form.rows, [&choose](const auto& r)
					{ return core::icmp(r.text, choose) == 0; });

					if (found == form.rows.end()) problems.push_back(std::format("there is no row '{}'", choose));
					else chosen = &*found;

					if (chosen && button.empty())
					{
						const auto answer_button = std::ranges::find_if(form.buttons, [](const auto& b)
						{ return b.is_default && b.enabled; });
						if (answer_button != form.buttons.end()) press = &*answer_button;
					}
				}

				if (!problems.empty())
					return refuse(std::format("Nothing was changed: {}.{}", join(problems, "; "),
					                          agent_detail::dialogs_text({target})));

				answer.fill();
				answer.tick();

				if (!press && !cancel && !chosen)
				{
					const auto now = dialogs_and_prompts(h);
					core::json::writer json;
					json.object();
					write_dialogs(json, now);
					json.end_object();
					call->finish(core::mcp::structured_result("Set." + agent_detail::dialogs_text(now), json.str()));
					return;
				}

				const auto answered = target.dialog.frame;

				// A task of its own: what a button does may open another dialog, whose loop runs there.
				if (chosen)
				{
					h.scope().run_ui([&h, choose_row = chosen->choose, answered,
					                  click = press ? ::later_click(press->control) : std::function<void()>{}]
					{
						if (choose_row) choose_row();
						// A click on a row can answer the dialog itself.
						const auto front = front_dialog(h);
						if (click && front && front->frame == answered) click();
					});
				}
				else if (press)
				{
					if (auto click = ::later_click(press->control)) platform::run_ui(std::move(click));
				}
				else
				{
					platform::run_ui([cancel_dialog = target.dialog.cancel, answered]
					{
						if (cancel_dialog) cancel_dialog();
						else if (auto* const f = find_window_frame(answered)) f->close(true);
					});
				}

				// Answered once the dialog has gone, or another is in front of it - the system's own among them.
				h.answer_when(call, "dialog_respond", [&h, answered]
				{
					const auto front = front_dialog(h);
					return !find_frame(answered) || !front || front->frame != answered || platform::system_prompt_shown();
				}, 0.2, agent_host::wait_seconds(*call), false, answered_with);
			};
			h.add(std::move(t), agent_tier::read, true);
		}

		{
			core::mcp::tool t;
			t.name = "menu_respond";
			t.title = "Choose from a menu";
			t.description =
				"Chooses from the menu open now, as ui_state shows it: a row by its text - Name - or by its path from the "
				"first level down - Sort by > Name - each submenu on the way opened as a press opens it, the row pressed "
				"where the menu shows it; or cancels the menu, as Escape does. A row named alone is looked for in the "
				"deepest level open first. What is chosen needs what its command needs - a row made for what the menu is on "
				"can change anything, so needs -mcp-allow:write - and cancelling needs nothing. command_run opens a "
				"command's menu, and ui_act's right_click a context menu. Answers once the menu has closed, with what the "
				"window shows then, or with the dialog or menu the choice opened.";
			t.input_schema = std::format(
				R"({{"type":"object","properties":{{"choose":{{"type":"string","description":"A row's text, or a path of them joined by >"}},"cancel":{{"type":"boolean"}},{}}},"additionalProperties":false}})",
				wait_property);
			t.handler = [&h, &used](const core::mcp::call_ptr& call)
			{
				const auto refuse = [&call](std::string why)
				{
					call->finish(core::mcp::tool_result::error(std::move(why)));
				};

				if (!open_menu())
				{
					return refuse("No menu is open: command_run opens a command's menu, and ui_act's right_click a context "
					              "menu");
				}

				act_request request;
				request.tool = "menu_respond";
				request.cancel = call->flag("cancel", false);
				const auto choose = call->text("choose");

				if (request.cancel == !choose.empty()) return refuse("Choose a row, or cancel: one of them");

				for (auto rest = std::string_view(choose); !rest.empty();)
				{
					const auto split = rest.find('>');
					const auto row = core::trim(rest.substr(0, split));
					if (!row.empty()) request.path.emplace_back(row);
					rest = split == std::string_view::npos ? std::string_view{} : rest.substr(split + 1);
				}

				if (!request.cancel && request.path.empty()) return refuse("Name the row to choose");
				request.id = request.cancel ? "menu" : join(request.path, " > ");
				act(h, call, std::move(request), used);
			};
			h.add(std::move(t), agent_tier::read, true);
		}
	}

	void add_control_and_capture_tools(agent_host& h, auto& used)
	{
		{
			core::mcp::tool t;
			t.name = "ui_controls";
			t.title = "List what can be worked";
			t.description =
				"Everything in the window a user can work now, each with an id ui_act takes, in the order Tab visits it: "
				"its buttons, boxes, sliders, tabs, menu bar and links, the parts of what it draws, the dialog in front and "
				"the open menu's rows. Each says its scope, its kind - button, check, radio, edit, slider, date, choice, tab, "
				"menu, progress, link, part, area (only pointed into), content, control or item (a menu's) - what it says, "
				"whether it can be used now and why not, its value or whether it is checked, the command it runs and what "
				"that needs - or what it needs itself, as a link in text needs launch - where its window draws it, and for "
				"a menu's row its path, which menu_respond takes. scope, kind and contains narrow the list.";
			t.input_schema =
				R"({"type":"object","properties":{"scope":{"type":"string","description":"Where it is: dialog, menu, or one of the window's own scopes"},"kind":{"type":"string"},"contains":{"type":"string","description":"Only those whose id or command has these letters"},"enabled_only":{"type":"boolean"},"offset":{"type":"integer","minimum":0},"limit":{"type":"integer","minimum":0,"maximum":5000,"description":"How many to name; 500 by default"}},"additionalProperties":false})";
			t.annotations.read_only = true;
			t.annotations.idempotent = true;
			t.handler = [&h, &used](const core::mcp::call_ptr& call)
			{
				const auto scope = call->text("scope");
				const auto kind = call->text("kind");
				const auto contains = call->text("contains");
				const auto enabled_only = call->flag("enabled_only", false);
				const auto offset = static_cast<size_t>(call->number("offset").value_or(0));
				const auto limit = static_cast<size_t>(call->number("limit").value_or(500));

				h.app().agent_update();
				const auto targets = h.targets();
				const auto index = index_commands(h);
				std::vector<const agent_target*> matching;

				for (const auto& target : targets)
				{
					if (!scope.empty() && core::icmp(target.scope, scope) != 0) continue;
					if (!kind.empty() && core::icmp(target.kind, kind) != 0) continue;
					if (enabled_only && !target.enabled) continue;

					if (!contains.empty())
					{
						const auto* const c = indexed(index, target.command);
						const auto in_command = c && core::ifind(c->name, contains) != std::string_view::npos;
						if (core::ifind(target.id, contains) == std::string_view::npos && !in_command) continue;
					}

					matching.push_back(&target);
				}

				const auto first = std::min(offset, matching.size());
				const auto last = std::min(matching.size(), first + limit);
				core::json::writer json;
				json.object().key("controls").array();
				std::string text;

				// Where the window draws each: a pane's own pixels offset by where the pane is in the window, so all are
				// in the window's client pixels, as its screenshot shows them. A menu's rows and a dialog's controls are
				// in their own popup's.
				auto& window = h.app().agent_window();
				const auto origin = window.client_to_screen({});
				const auto in_window = [&window, origin](const agent_target& t)
				{
					auto* const frame = t.frame == window.id() || t.scope == "menu" || t.scope == "dialog"
					                        ? nullptr
					                        : find_frame(t.frame);
					if (!frame) return core::pointi{};
					const auto at = frame->client_to_screen({});
					return core::pointi{at.x - origin.x, at.y - origin.y};
				};

				for (auto i = first; i < last; ++i)
				{
					write_target(json, index, *matching[i], used, in_window(*matching[i]));
					text += "\n" + target_text(index, *matching[i]);
				}

				json.end_array().integer("count", static_cast<int64_t>(matching.size()));
				json.integer("offset", static_cast<int64_t>(first)).boolean("more", last < matching.size());
				json.boolean("menu_open", open_menu() != nullptr);
				json.boolean("dialog_open", dialog_awaits_answer(h)).end_object();

				const auto head = std::format("{} of {} shown{}", last - first, matching.size(),
				                              last < matching.size() ? std::format("; offset {} reads on", last) : ""s);
				call->finish(core::mcp::structured_result(head + text, json.str()));
			};
			h.add(std::move(t), agent_tier::read, true);
		}

		{
			core::mcp::tool t;
			t.name = "ui_act";
			t.title = "Work a control";
			t.description =
				"Works what ui_controls lists, by its id, with the input a user gives it - sent to its window as the "
				"platform's own input is, so it takes the path a user's does, through whatever is in front: press (the "
				"default), double_click, right_click (which opens its context menu), hover, drag by dx and dy pixels, wheel "
				"by notches (positive away from the user, up), type text into a box - pressed into, its text selected and "
				"replaced, Enter for each new line - or key, a key pressed with the keyboard taken there first: ctrl+a, "
				"escape, f2, comma or ,. One scrolled out of sight is scrolled into view first. What it runs needs what its "
				"command needs, and pressing a link in text, which opens it in another program, needs launch - a drag over "
				"it or its menu does not. Answers once the window has caught up, or as soon as a dialog or menu opens: "
				"dialog_respond and menu_respond answer those, and ui_act works them too.";
			t.input_schema = std::format(
				R"({{"type":"object","properties":{{"id":{{"type":"string"}},"action":{{"type":"string","enum":["press","double_click","right_click","hover","drag","wheel","type","key"]}},"text":{{"type":"string"}},"key":{{"type":"string","description":"ctrl+, shift+ and alt+ before a letter, a digit, a key by its name - enter, escape, space, tab, backspace, delete, insert, left, right, up, down, home, end, page-up, page-down, apps, f1 to f12, comma, period, slash, semicolon, quote, left-bracket, right-bracket, backslash, grave, minus, equals, ctrl, shift, alt, numpad0 to numpad9 - or the character it types: , . / ; [ ] = - and the rest"}},"dx":{{"type":"integer"}},"dy":{{"type":"integer"}},"notches":{{"type":"integer","minimum":-50,"maximum":50}},"ctrl":{{"type":"boolean"}},"shift":{{"type":"boolean"}},{}}},"required":["id"],"additionalProperties":false}})",
				wait_property);
			t.annotations.destructive = true;
			t.handler = [&h, &used](const core::mcp::call_ptr& call)
			{
				const auto refuse = [&call](std::string why)
				{
					call->finish(core::mcp::tool_result::error(std::move(why)));
				};

				act_request request;
				request.tool = "ui_act";
				request.id = call->text("id");
				request.action = call->text("action", "press");
				request.text = call->text("text");
				request.drag = {static_cast<int>(call->number("dx").value_or(0)),
				                static_cast<int>(call->number("dy").value_or(0))};
				request.notches = static_cast<int>(call->number("notches").value_or(-1));
				request.keys.control = call->flag("ctrl", false);
				request.keys.shift = call->flag("shift", false);
				request.keys.meta = call->flag("cmd", false) || call->flag("meta", false);

				if (request.action == "key" && !parse_key_chord(call->text("key"), request.key, request.keys))
					return refuse(std::format("'{}' is no key: ctrl+a, escape, f2 and the like", call->text("key")));
				if (request.action == "drag" && request.drag == core::pointi{})
					return refuse("Say how far to drag it: dx, dy or both, in pixels");

				h.app().agent_update();
				const auto targets = h.targets();
				const auto* const target = find_target(targets, request.id);

				if (!target)
				{
					const auto like = similar_ids(targets, request.id);
					return refuse(std::format("Nothing shown now is {}{}", request.id,
					                          like.empty() ? ": ui_controls lists what is"s
					                                       : std::format(". Perhaps: {}", join(like, ", "))));
				}

				const auto pointing = request.action == "hover" || request.action == "wheel";

				if (!pointing && !target->enabled)
				{
					return refuse(std::format("{} is disabled{}", target->id,
					                          target->why_disabled.empty() ? "" : ": " + target->why_disabled));
				}

				if (request.action == "type" && target->kind != "edit")
					return refuse(std::format("{} is a {}, not a box to type into", target->id, target->kind));

				// What a press runs needs what its command needs, or what it needs itself: a link in text opens as it is
				// pressed, but a drag over it selects, and a right-click on it opens its menu.
				if (!pointing)
				{
					const auto opens = request.action != "drag" && request.action != "right_click";
					if (auto why = opens ? h.target_refusal(*target) : h.command_refusal(target->command); !why.empty())
						return refuse(std::move(why));
				}

				if (dialog_awaits_answer(h) && target->scope != "dialog" && target->scope != "menu")
					return refuse("A dialog holds the window, and input waits behind it: work the dialog first");

				act(h, call, std::move(request), used);
			};
			h.add(std::move(t), agent_tier::write, true);
		}

		{
			core::mcp::tool t;
			t.name = "screenshot";
			t.title = "Take a screenshot";
			t.description =
				"A picture of the window - or of the dialog in front, or with target presentation of what the application "
				"shows on another screen - as it is drawn, on the desktop or out of sight. The menus, lists and bubbles "
				"open over the window or the dialog are drawn where the user sees them unless popups is false, the picture "
				"grown to hold one that reaches past it; the result says where each is. Waits up to settle_s seconds for "
				"the window to settle first. Saved to path where one is given, as PNG or another type the application "
				"saves by its extension, and returned as a PNG unless it was saved and image is false. max_size bounds its "
				"longer side in pixels: 1600 for a picture returned, none for one only saved.";
			t.input_schema =
				R"({"type":"object","properties":{"target":{"type":"string","enum":["window","dialog","presentation"]},"popups":{"type":"boolean","description":"Draw the menus, lists and bubbles open over it; true by default"},"path":{"type":"string","description":"The full path to save it to"},"image":{"type":"boolean"},"max_size":{"type":"integer","minimum":64,"maximum":16384},"settle_s":{"type":"number","minimum":0,"maximum":120,"description":"How long to wait for the window to settle; 10 by default"}},"additionalProperties":false})";
			t.annotations.read_only = true;
			t.handler = [&h](const core::mcp::call_ptr& call)
			{
				const auto target = call->text("target", "window");
				const auto popups = call->flag("popups", true);
				const auto path = call->text("path");
				const auto refuse = [&call](std::string why)
				{
					call->finish(core::mcp::tool_result::error(std::move(why)));
				};

				if (!path.empty())
				{
					if (!core::is_path(path)) return refuse(std::format("Give the full path to save to, not {}", path));

					const auto extension = core::file_path(path).extension();
					auto types = h.app().agent_image_types();
					types.insert(types.begin(), ".png");

					if (std::ranges::none_of(types,
					                         [extension](const std::string& t) { return core::icmp(t, extension) == 0; }))
						return refuse(std::format("Save as {}", join(types, ", ")));

					if (auto why = replace_refusal(h, core::file_path(path)); !why.empty()) return refuse(std::move(why));
				}

				const auto include_image = call->flag("image", path.empty());
				const auto max_size = static_cast<int>(call->number("max_size").value_or(include_image ? 1600 : 0));
				const auto settle_s = call->number("settle_s").value_or(10.0);

				h.answer_when(call, "screenshot", [&h, settle_s]
				{ return settle_s <= 0.0 || (h.settled() && h.app().agent_caught_up()); }, settle_s > 0.0 ? 0.3 : 0.0,
				              settle_s, false, [&h, target, path, include_image, max_size, popups](const bool settled)
				{ return take_screenshot(h, target, path, include_image, max_size, settled, popups); });
			};
			h.add(std::move(t), agent_tier::capture, true);
		}
	}
	} // namespace
} // namespace ui

void ui::agent_host::add_window_tools()
{
	auto& h = *this;
	add_state_and_command_tools(h);
	add_dialog_and_menu_tools(h, _state->usage.used);
	add_control_and_capture_tools(h, _state->usage.used);

	{
		core::mcp::tool t;
		t.name = "coverage";
		t.title = "What has been exercised";
		t.description =
			"What the session has exercised: how often each command has run and each command's menu opened - from its "
			"button, a menu, its keys, command_run or ui_act - and the commands that have not, each with whether it can "
			"run now, why not, and what it needs; and of everything ui_controls has listed, what has been used - by "
			"ui_act, menu_respond or any input that reached it - and what has not. reset starts counting again.";
		t.input_schema =
			R"({"type":"object","properties":{"reset":{"type":"boolean"},"list":{"type":"integer","minimum":0,"maximum":5000,"description":"How many of what has not been exercised to name; 200 by default"}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			auto& record = _state->usage;
			const auto listed_most = static_cast<size_t>(call->number("list").value_or(200));

			if (call->flag("reset", false))
			{
				record.runs.clear();
				record.menus.clear();
				record.listed.clear();
				record.used.clear();
				record.used_unlisted.clear();
				call->finish(core::mcp::structured_result("Coverage starts again from nothing.", R"({"reset":true})"));
				return;
			}

			_app.agent_update();
			const auto all = _app.agent_commands();
			const auto count = [](const std::map<std::string, int, std::less<>>& counts, const std::string& name)
			{
				const auto found = counts.find(name);
				return found == counts.end() ? 0 : found->second;
			};

			core::json::writer json;
			json.object().key("commands").object().key("run").array();
			auto total = 0;
			auto exercised = 0;
			// What has run is counted whether the window offers it now or not; what has not, only where it does.
			const auto offered = [](const agent_command& c)
			{
				return c.command->visible && !c.in_hidden_menu;
			};

			for (const auto& c : all)
			{
				if (!c.command) continue;
				const auto runs = count(record.runs, c.name);
				const auto menus = count(record.menus, c.name);

				if (runs == 0 && menus == 0)
				{
					if (offered(c)) ++total;
					continue;
				}

				++total;
				++exercised;
				json.object().text("name", c.name).integer("runs", runs).integer("menus", menus).end_object();
			}

			json.end_array().key("not_run").array();
			std::vector<std::string> not_run_text;

			for (const auto& c : all)
			{
				if (!c.command || !offered(c) || count(record.runs, c.name) != 0 || count(record.menus, c.name) != 0)
					continue;
				if (not_run_text.size() >= listed_most) break;

				const auto& command = c.command;
				const auto need = agent_tier_name(c.need);
				json.object().text("name", c.name).boolean("enabled", command->enable);
				if (!command->enable && !command->disabled_reason.empty())
					json.text("why_disabled", command->disabled_reason);
				if (!need.empty()) json.text("needs", need);
				json.end_object();
				not_run_text.push_back(
					std::format("{}{}{}", c.name, need.empty() ? ""s : std::format(" [{}]", need),
				                command->enable ? ""s
				                                : std::format(" (disabled{})", command->disabled_reason.empty()
				                                                                   ? ""s
				                                                                   : ": " + command->disabled_reason)));
			}

			json.end_array().integer("total", total).integer("exercised", exercised).end_object();

			std::vector<std::string> not_used;
			json.key("controls").object().key("not_used").array();

			for (const auto& [id, where] : record.listed)
			{
				if (record.used.contains(id) || not_used.size() >= listed_most) continue;
				json.text(id);
				not_used.push_back(id);
			}

			const auto used_count = std::ranges::count_if(record.listed, [&record](const auto& entry)
			{ return record.used.contains(entry.first); });
			json.end_array().integer("listed", static_cast<int64_t>(record.listed.size()));
			json.integer("used", static_cast<int64_t>(used_count)).key("used_unlisted").array();
			for (const auto& [what, uses] : record.used_unlisted)
				json.object().text("what", what).integer("uses", uses).end_object();
			json.end_array().end_object().end_object();

			auto text = std::format("Commands: {} of {} exercised. Controls: {} of {} listed used.", exercised, total,
			                        used_count, record.listed.size());
			if (!not_run_text.empty()) text += "\nNot run: " + join(not_run_text, ", ");
			if (!not_used.empty()) text += "\nNot used: " + join(not_used, ", ");
			call->finish(core::mcp::structured_result(std::move(text), json.str()));
		};
		h.add(std::move(t), agent_tier::read, true);
	}

	agent_detail::add_input_tool(h);
}
