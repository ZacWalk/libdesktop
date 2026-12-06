// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The agent host (ui/agent.h): the switches and tiers a session is started with, the jobs long work runs as
// and the calls that wait on them, the thread that ticks them, the window made when a tool first needs it, the copies
// of the program long work runs in, the log lines a session keeps, the commands it counts and holds to its tiers, the
// session's own tools - help, status, waiting, diagnostics, the log, jobs and the window - and one tool called from
// the command line.

#include "libdesktop/ui.h"
#include "agent_internal.h"
#include "menu_tree.h"

#include <cstdio>

namespace
{
	using namespace std::literals;

	// The latest lines the log was written, numbered so a caller can ask for those since a mark.
	struct log_ring
	{
		std::mutex mutex;
		std::deque<std::pair<uint64_t, std::string>> lines;
		uint64_t next = 1;
	};

	constexpr size_t kept_log_lines = 4000;

	log_ring& ring()
	{
		static log_ring r;
		return r;
	}

	void observe_log(const std::string_view line)
	{
		auto text = std::string(line);
		while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();

		auto& r = ring();
		std::lock_guard lock(r.mutex);
		r.lines.emplace_back(r.next++, std::move(text));
		while (r.lines.size() > kept_log_lines) r.lines.pop_front();
	}

	// A job's output is kept to this much: enough for a test run's report, bounded for a render's.
	constexpr size_t kept_output_bytes = 256 * 1024;
	// Finished jobs are kept for a while, for a job_wait that comes late; the oldest go first.
	constexpr size_t kept_jobs = 64;
	// How often the waiting calls are looked at: about a frame.
	constexpr auto tick_interval = std::chrono::milliseconds(16);

	std::string_view presence_name(const ui::agent_presence p)
	{
		switch (p)
		{
		case ui::agent_presence::offscreen: return "offscreen";
		case ui::agent_presence::visible: return "visible";
		case ui::agent_presence::none: break;
		}
		return "none";
	}

	std::string_view build_name()
	{
#ifdef NDEBUG
		return "release";
#else
		return "debug";
#endif
	}

	// A switch's name, without its - or -- or, where paths are Windows', its /; empty for what is not a switch.
	std::string_view switch_name(const std::string_view part)
	{
		const auto starts_switch = !part.empty() &&
		                           (part[0] == '-' || (core::windows_path_semantics && part[0] == '/'));
		if (!starts_switch || part.size() < 2) return {};
		return part.substr(part[1] == '-' ? 2 : 1);
	}

	bool switch_value(const std::string_view op, const std::string_view prefix, std::string_view& value)
	{
		if (op.size() <= prefix.size() || core::icmp(op.substr(0, prefix.size()), prefix) != 0) return false;
		value = op.substr(prefix.size());
		return true;
	}

	void print_line(FILE* const stream, const std::string_view text)
	{
		std::fprintf(stream, "%.*s\n", static_cast<int>(text.size()), text.data());
		std::fflush(stream);
	}
}

namespace ui::agent_detail
{
	const std::string_view wait_property =
		R"("wait_s":{"type":"number","minimum":0,"maximum":600,"description":"How long to wait for the answer before replying with a job to wait on; 50 by default."})";

	std::string join(const std::vector<std::string>& parts, const std::string_view separator)
	{
		std::string result;

		for (const auto& part : parts)
		{
			if (!result.empty()) result += separator;
			result += part;
		}

		return result;
	}

	std::string plain_label(const std::string_view text)
	{
		return parse_mnemonic(text).text;
	}

	std::string short_label(const std::string_view text)
	{
		constexpr size_t longest = 60;
		const auto parsed = parse_mnemonic(text.substr(0, text.find_first_of("\r\n"))).text;
		const std::string_view view(parsed);
		std::string result;
		auto space = false;

		for (auto i = view.begin(); i != view.end();)
		{
			const auto start = i;
			const auto c = core::pop_utf8_char(i, view.end());
			if (i == start) break;

			if (c == ' ' || c == '\t')
			{
				space = !result.empty();
				continue;
			}

			if (c < 0x20 || (c >= 0xE000 && c <= 0xF8FF)) continue;
			if (space) result += ' ';
			space = false;
			result.append(start, i);
		}

		if (result.size() > longest)
		{
			auto end = longest;
			while (end > 0 && (static_cast<uint8_t>(result[end]) & 0xC0) == 0x80) --end;
			result.resize(end);
			result += "...";
		}

		return result;
	}
	void own_operation(agent_host& host, std::unique_ptr<active_operation> operation)
	{
		if (!operation) return;
		auto& ops = host_access::state(host).operations;
		std::erase_if(ops, [](const auto& op) { return !op || op->is_done(); });
		ops.push_back(std::move(operation));
	}

	void prune_operations(agent_host& host)
	{
		auto& ops = host_access::state(host).operations;
		std::erase_if(ops, [](const auto& op) { return !op || op->is_done(); });
	}
}

using ui::agent_detail::join;

///////////////////////////////////////////////////////////////////////////////////////////////////
// What a session is started with
///////////////////////////////////////////////////////////////////////////////////////////////////

std::string_view ui::agent_tier_name(const agent_tier tier)
{
	switch (tier)
	{
	case agent_tier::write: return "write";
	case agent_tier::capture: return "capture";
	case agent_tier::network: return "network";
	case agent_tier::dev: return "dev";
	case agent_tier::launch: return "launch";
	case agent_tier::refused: return "refused";
	case agent_tier::read: break;
	}

	return {};
}

bool ui::agent_allow::allows(const agent_tier tier) const
{
	switch (tier)
	{
	case agent_tier::read: return true;
	case agent_tier::write: return write;
	case agent_tier::capture: return capture;
	case agent_tier::network: return network;
	case agent_tier::dev: return dev;
	case agent_tier::launch: return launch;
	case agent_tier::refused: break;
	}

	return false;
}

ui::agent_options ui::parse_agent_options(const std::string_view ui, const std::string_view allow)
{
	agent_options result;

	if (ui.empty() || core::icmp(ui, "none") == 0) result.presence = agent_presence::none;
	else if (core::icmp(ui, "offscreen") == 0) result.presence = agent_presence::offscreen;
	else if (core::icmp(ui, "visible") == 0) result.presence = agent_presence::visible;
	else result.problems.emplace_back(std::format("-mcp-ui:{} is not none, offscreen or visible", ui));

	for (const auto part : core::split(allow, false, [](const char c) { return c == ','; }))
	{
		const auto tier = core::trim(part);
		if (tier.empty()) continue;
		if (core::icmp(tier, "write") == 0) result.allow.write = true;
		else if (core::icmp(tier, "capture") == 0) result.allow.capture = true;
		else if (core::icmp(tier, "network") == 0) result.allow.network = true;
		else if (core::icmp(tier, "dev") == 0) result.allow.dev = true;
		else if (core::icmp(tier, "launch") == 0) result.allow.launch = true;
		else
			result.problems.emplace_back(
				std::format("-mcp-allow:{} is not write, capture, network, dev or launch", tier));
	}

	return result;
}

bool ui::agent_command_line::read(const std::string_view part)
{
	const auto op = switch_name(part);

	// After -tool:<name>, what is not a switch is one of its arguments: name=value.
	if (!tool.empty() && op.empty() && !part.empty())
	{
		tool_arguments.emplace_back(part);
		return true;
	}

	std::string_view value;
	if (core::icmp(op, "mcp") == 0) session = true;
	else if (switch_value(op, "mcp-ui:", value)) ui = value;
	else if (switch_value(op, "mcp-allow:", value))
	{
		if (allow.empty()) allow = value;
		else if (!value.empty()) allow += "," + std::string(value);
	}
	else if (switch_value(op, "tool:", value)) tool = value;
	else return false;
	return true;
}

void ui::agent_command_line::parse(const std::string_view command_line)
{
	for (const auto part : core::split(core::trim(command_line), true, core::is_white_space))
	{
		if (!part.empty()) read(part);
	}
}

ui::agent_options ui::agent_command_line::options() const
{
	auto result = parse_agent_options(ui, allow);
	if (!tool.empty()) result.allow = {.write = true, .capture = true, .network = true, .dev = true, .launch = true};
	return result;
}

std::string ui::tool_arguments_json(const std::string_view input_schema, const std::vector<std::string>& pairs,
                                    std::string& error)
{
	rapidjson::Document schema;
	schema.Parse(input_schema.data(), input_schema.size());
	const auto* const properties = schema.IsObject() && schema.HasMember("properties") ? &schema["properties"]
	                                                                                   : nullptr;

	const auto type_of = [properties](const std::string& name) -> std::string
	{
		if (!properties || !properties->IsObject() || !properties->HasMember(name.c_str())) return {};
		const auto& p = (*properties)[name.c_str()];
		return p.IsObject() && p.HasMember("type") && p["type"].IsString() ? p["type"].GetString() : "";
	};

	core::json::writer json;
	json.object();

	for (const auto& pair : pairs)
	{
		const auto equals = pair.find('=');

		if (equals == std::string::npos || equals == 0)
		{
			error = std::format("{} is not name=value", pair);
			return {};
		}

		const auto name = pair.substr(0, equals);
		const auto value = std::string_view(pair).substr(equals + 1);
		const auto type = type_of(name);
		json.key(name);

		if (type == "integer" || type == "number")
		{
			double number = 0;
			if (!core::parse_floating_point(value, number))
			{
				error = std::format("{} is a number, not {}", name, value);
				return {};
			}

			if (type == "integer") json.integer(static_cast<int64_t>(number));
			else json.number(number);
		}
		else if (type == "boolean")
		{
			const auto yes = value == "true" || value == "1" || value == "yes";
			const auto no = value == "false" || value == "0" || value == "no";

			if (!yes && !no)
			{
				error = std::format("{} is true or false, not {}", name, value);
				return {};
			}

			json.boolean(yes);
		}
		else if (type == "array")
		{
			json.array();
			for (const auto part : core::split(value, false, [](const char c) { return c == ','; })) json.text(part);
			json.end_array();
		}
		else if (type == "object")
		{
			rapidjson::Document object;

			if (object.Parse(value.data(), value.size()).HasParseError() || !object.IsObject())
			{
				error = std::format("{} is a JSON object, not {}", name, value);
				return {};
			}

			json.raw(value);
		}
		else
		{
			json.text(value);
		}
	}

	json.end_object();
	return json.str();
}

bool ui::parse_key_chord(std::string_view chord, platform::key& key, platform::key_state& keys)
{
	for (auto plus = chord.find('+'); plus != std::string_view::npos && plus + 1 < chord.size(); plus = chord.find('+'))
	{
		const auto modifier = chord.substr(0, plus);
		if (core::icmp(modifier, "ctrl") == 0) keys.control = true;
		else if (core::icmp(modifier, "shift") == 0) keys.shift = true;
		else if (core::icmp(modifier, "alt") == 0) keys.alt = true;
		else if (core::icmp(modifier, "cmd") == 0 || core::icmp(modifier, "meta") == 0 ||
		         core::icmp(modifier, "super") == 0)
			keys.meta = true;
		else if (core::icmp(modifier, "primary") == 0)
		{
#ifdef __APPLE__
			keys.meta = true;
#else
			keys.control = true;
#endif
		}
		else return false;
		chord.remove_prefix(plus + 1);
	}

	if (chord.size() == 1)
	{
		const auto c = static_cast<char32_t>(static_cast<unsigned char>(chord[0]));

		// A letter names its key in either case; punctuation is the key that types it, with Shift where it needs it.
		if (const auto ascii_key = platform::key_from_ascii(c); ascii_key != platform::key::none)
		{
			key = ascii_key;
		}
		else
		{
			auto shift = false;
			if (!key_for_character(c, key, shift)) return false;
			keys.shift = keys.shift || shift;
		}

		return true;
	}

	using enum platform::key;
	// clang-format off
	static constexpr std::array<std::pair<std::string_view, platform::key>, 64> named{{
		{"enter", enter},            {"escape", escape},
		{"space", space},            {"tab", tab},
		{"backspace", backspace},    {"delete", del},
		{"left", left},              {"right", right},
		{"up", up},                  {"down", down},
		{"home", home},              {"end", end},
		{"page-up", page_up},        {"page-down", page_down},
		{"insert", insert},          {"apps", menu},
		{"plus", equal},             {"equals", equal},
		{"minus", minus},            {"comma", comma},
		{"period", period},          {"slash", slash},
		{"semicolon", semicolon},    {"quote", apostrophe},
		{"left-bracket", left_bracket}, {"right-bracket", right_bracket},
		{"backslash", backslash},    {"grave", grave},
		{"ctrl", control},           {"shift", shift},
		{"alt", alt},                {"cmd", left_meta},
		{"meta", left_meta},         {"pause", pause},
		{"caps-lock", caps_lock},    {"num-lock", num_lock},
		{"scroll-lock", scroll_lock},{"add", numpad_add},
		{"subtract", numpad_subtract},{"multiply", numpad_multiply},
		{"divide", numpad_divide},   {"decimal", numpad_decimal},
		{"numpad0", numpad0},        {"numpad1", numpad1},
		{"numpad2", numpad2},        {"numpad3", numpad3},
		{"numpad4", numpad4},        {"numpad5", numpad5},
		{"numpad6", numpad6},        {"numpad7", numpad7},
		{"numpad8", numpad8},        {"numpad9", numpad9},
		{"f1", f1},                  {"f2", f2},
		{"f3", f3},                  {"f4", f4},
		{"f5", f5},                  {"f6", f6},
		{"f7", f7},                  {"f8", f8},
		{"f9", f9},                  {"f10", f10},
		{"f11", f11},                {"f12", f12},
	}};
	// clang-format on

	for (const auto& [name, code] : named)
	{
		if (core::icmp(name, chord) == 0)
		{
			key = code;
			// A modifier pressed is held as it goes down.
			keys.control = keys.control || code == control;
			keys.shift = keys.shift || code == shift;
			keys.alt = keys.alt || code == alt;
			keys.meta = keys.meta || code == left_meta || code == right_meta;
			return true;
		}
	}

	return false;
}

bool ui::key_for_character(const char32_t ch, platform::key& key, bool& shifted)
{
	shifted = false;

	if (const auto ascii_key = platform::key_from_ascii(ch); ascii_key != platform::key::none)
	{
		key = ascii_key;
		shifted = ch >= U'A' && ch <= U'Z';
		return true;
	}

	using enum platform::key;

	struct typed
	{
		char32_t ch;
		platform::key key;
		bool shifted;
	};

	// clang-format off
	static constexpr std::array<typed, 35> characters{{
		{U' ', space, false},       {U'\n', enter, false},      {U'\t', tab, false},
		{U'-', minus, false},       {U'_', minus, true},        {U'=', equal, false},
		{U'+', equal, true},        {U'[', left_bracket, false},{U'{', left_bracket, true},
		{U']', right_bracket, false},{U'}', right_bracket, true},{U'\\', backslash, false},
		{U'|', backslash, true},    {U';', semicolon, false},   {U':', semicolon, true},
		{U'\'', apostrophe, false}, {U'"', apostrophe, true},   {U',', comma, false},
		{U'<', comma, true},        {U'.', period, false},      {U'>', period, true},
		{U'/', slash, false},       {U'?', slash, true},        {U'`', grave, false},
		{U'~', grave, true},        {U'!', d1, true},           {U'@', d2, true},
		{U'#', d3, true},           {U'$', d4, true},           {U'%', d5, true},
		{U'^', d6, true},           {U'&', d7, true},           {U'*', d8, true},
		{U'(', d9, true},           {U')', d0, true},
	}};
	// clang-format on

	const auto found = std::ranges::find_if(characters, [ch](const typed& t) { return t.ch == ch; });
	if (found == characters.end()) return false;
	key = found->key;
	shifted = found->shifted;
	return true;
}

std::string ui::agent_command_name(const std::string_view menu_text)
{
	// Whichever rule the application's menus mark their letters by, a name has no & in it.
	const auto label = parse_mnemonic(menu_text.substr(0, menu_text.find('\t')), mnemonic_rule::anywhere);
	std::string result;
	auto gap = false;

	for (const auto c : label.text)
	{
		const auto u = static_cast<unsigned char>(c);
		if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9'))
		{
			if (gap && !result.empty()) result += '_';
			result += static_cast<char>(u >= 'A' && u <= 'Z' ? u + ('a' - 'A') : u);
			gap = false;
		}
		else
		{
			gap = true;
		}
	}

	return result;
}

namespace
{
	void add_menu_commands(const std::vector<ui::command_ptr>& commands, std::vector<ui::agent_command>& result)
	{
		struct ancestry
		{
			std::optional<size_t> named_parent;
			bool hidden = false;
		};
		using ui::detail::menu_walk;
		ui::detail::walk_menu(commands, ancestry{}, [&result](const ui::command_ptr& row, ancestry& state)
		{
			const auto hidden = state.hidden;
			state.hidden = hidden || !row->visible;
			if (!row->buttons.empty())
			{
				return menu_walk::descend;
			}

			auto name = row->id.empty() ? ui::agent_command_name(row->text) : row->id;
			if (name.empty()) return menu_walk::prune;
			if (row->id.empty() && state.named_parent)
				name = std::format("{}_{}", result[*state.named_parent].name, name);
			if (std::ranges::any_of(result, [&name](const ui::agent_command& c) { return c.name == name; }))
				name += std::format("_{}", result.size());
			state.named_parent = result.size();
			result.push_back({.name = std::move(name), .command = row, .in_hidden_menu = hidden});
			return menu_walk::descend;
		});
	}
}

std::vector<ui::agent_command> ui::agent_commands_of(const std::vector<command_ptr>& menus)
{
	std::vector<agent_command> result;
	add_menu_commands(menus, result);
	return result;
}

std::vector<ui::agent_command> ui::agent_commands_of(const command_set& commands)
{
	std::vector<agent_command> result;

	for (const auto& command : commands.added())
	{
		if (!command || command->id.empty()) continue;
		if (std::ranges::any_of(result, [&command](const agent_command& c) { return c.name == command->id; })) continue;
		result.push_back({.name = command->id, .command = command});
	}

	add_menu_commands(commands.menus(), result);

	// A row of a menu that is also added is listed once, as the added command.
	std::vector<agent_command> unique;
	unique.reserve(result.size());
	for (auto& c : result)
	{
		if (std::ranges::none_of(unique, [&c](const agent_command& u) { return u.command == c.command; }))
			unique.push_back(std::move(c));
	}
	return unique;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Jobs
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::agent_job::agent_job(std::string id, std::string tool) :
	_id(std::move(id)), _tool(std::move(tool)), _started(core::now())
{
}

void ui::agent_job::progress(const double fraction, const std::string_view message)
{
	std::lock_guard lock(_mutex);
	_fraction = fraction;
	if (!message.empty()) _message = message;
}

void ui::agent_job::output(const std::string_view line)
{
	std::lock_guard lock(_mutex);
	if (_output_bytes > kept_output_bytes) return;
	_lines.emplace_back(line);
	_output_bytes += line.size() + 1;
	if (_output_bytes > kept_output_bytes) _lines.emplace_back("(the rest of the output is not kept)");
}

void ui::agent_job::complete(core::mcp::tool_result result)
{
	std::lock_guard lock(_mutex);
	if (_done) return;
	_done = true;
	_result = std::move(result);
	_cancel = {};
}

void ui::agent_job::on_cancel(core::move_only_function<void()> cancel)
{
	std::lock_guard lock(_mutex);
	if (!_done) _cancel = std::move(cancel);
}

void ui::agent_job::cancel()
{
	core::move_only_function<void()> cancel;
	{
		std::lock_guard lock(_mutex);
		if (_done || _cancelled) return;
		_cancelled = true;
		cancel = std::exchange(_cancel, {});
	}

	if (cancel) cancel();
	else complete(core::mcp::tool_result::error(std::format("{} was cancelled", _tool)));
}

bool ui::agent_job::is_done() const
{
	std::lock_guard lock(_mutex);
	return _done;
}

core::mcp::tool_result ui::agent_job::result() const
{
	std::lock_guard lock(_mutex);
	return _result;
}

double ui::agent_job::fraction() const
{
	std::lock_guard lock(_mutex);
	return _fraction;
}

std::string ui::agent_job::message() const
{
	std::lock_guard lock(_mutex);
	return _message;
}

std::string ui::agent_job::recent_output(const size_t lines) const
{
	std::lock_guard lock(_mutex);
	std::string result;
	const auto first = _lines.size() > lines ? _lines.size() - lines : 0;

	for (auto i = first; i < _lines.size(); ++i)
	{
		result += _lines[i];
		result += '\n';
	}

	return result;
}

std::string ui::agent_job::all_output() const
{
	return recent_output(SIZE_MAX);
}

double ui::agent_job::seconds() const
{
	return core::now() - _started;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What the host asks of the application, by default
///////////////////////////////////////////////////////////////////////////////////////////////////

core::mcp::server_info ui::agent_app::agent_info()
{
	return {.name = std::string(core::app_name()), .version = {}, .instructions = {}};
}

bool ui::agent_app::make_agent_window(std::string& why)
{
	if (&agent_window() != &no_frame()) return true;
	why = "The window is made as the application starts, and it has none";
	return false;
}

ui::command_result ui::agent_app::agent_run(const agent_command& c)
{
	core::log("agent session", std::format("Running {}", c.name));
	return run_command(c.command);
}

void ui::agent_app::agent_open_menu(const command_ptr& c)
{
	auto& window = agent_window();
	if (!c || !c->menu) return;
	const auto middle = window.client_to_screen(core::recti(window.client_extent()).center());
	window.track_menu(core::recti(middle, core::sizei{}), c->menu());
}

void ui::agent_app::agent_targets(agent_walk& walk)
{
	if (auto* const host = agent_window_host()) walk.host({.scope = "window", .frame = agent_window().id()}, *host);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The host
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::agent_host::agent_host(agent_app& app, agent_options options, const bool console) :
	_app(app), _options(std::move(options)), _console(console), _state(std::make_unique<state>())
{
	auto info = _app.agent_info();
	if (info.name.empty()) info.name = std::string(core::app_name());

	if (info.instructions.empty())
	{
		info.instructions = std::format(
			"{}'s window, served over the Model Context Protocol. Start with status: what the session may do, where "
			"its window is and the tools it withholds. ui_state shows what the window shows, and ui_controls lists "
			"everything it offers - its buttons, boxes, tabs and links, the dialog in front, the open menu's rows - "
			"which ui_act works by id with the input a user gives; screenshot takes a picture of it. command_list and "
			"command_run work its commands. Long work answers with a job when it has not finished within wait_s "
			"seconds: job_wait waits on, job_cancel stops it. A dialog that shows or a menu that opens stops input and "
			"interrupts the call: dialog_respond answers a dialog and menu_respond chooses from a menu. "
			"wait_until_idle waits for the window to settle. help with topic tiers says what each -mcp-allow tier "
			"allows.",
			info.name);
	}

	_server = std::make_shared<core::mcp::server>(std::move(info));

	if (!_console)
	{
		core::set_log_observer(&observe_log);
		_state->observing_log = true;
	}

	// Another program, a folder or a web page would open on the user's desktop, beyond the session.
	platform::allow_agent_to_open(_options.allow.launch);

	add_session_tools();
	add_window_tools();
}

ui::agent_host::~agent_host()
{
	{
		std::lock_guard lock(_state->tick_mutex);
		_state->stopping = true;
	}

	_state->tick_wake.notify_all();
	if (_state->ticker.joinable()) _state->ticker.join();

	_state->waiting = false;
	_state->conditions.clear();

	// Explicitly cancel and complete all outstanding jobs before tearing down state and closing the server,
	// so operations release held input and no job retains dangling callbacks or references.
	std::vector<agent_job_ptr> active;
	{
		std::lock_guard lock(_state->jobs_mutex);
		active.reserve(_state->jobs.size());
		for (const auto& [id, job] : _state->jobs)
		{
			if (job && !job->is_done()) active.push_back(job);
		}
	}

	for (const auto& job : active)
	{
		job->cancel();
		if (!job->is_done()) job->complete(core::mcp::tool_result::error(std::format("{} was cancelled", job->tool())));
	}

	_state->operations.clear();
	_state->children.clear();
	_state->waiters.clear();
	{
		std::lock_guard lock(_state->jobs_mutex);
		_state->jobs.clear();
	}

	if (_state->usage.tracking) on_control_used({});
	if (_state->observing_log) core::set_log_observer(nullptr);
	_server->close();
}

std::unique_ptr<ui::agent_host> ui::agent_host::from_command_line(agent_app& app, const std::string_view command_line)
{
	agent_command_line asked;
	asked.parse(command_line);
	if (!asked.wanted()) return nullptr;

	auto host = std::make_unique<agent_host>(app, asked.options(), !asked.tool.empty());
	host->_state->tool = asked.tool;
	host->_state->tool_arguments = asked.tool_arguments;
	return host;
}

core::mcp::server_ptr ui::agent_server(const agent_host_ptr& host)
{
	return host && !host->is_console() ? host->server() : nullptr;
}

void ui::agent_host::add(core::mcp::tool tool, const agent_tier tier, const bool needs_window)
{
	remove(tool.name);
	_state->tiers[tool.name] = tier;

	if (!_options.allow.allows(tier))
	{
		_withheld.emplace_back(tool.name, std::format("-mcp-allow:{}", agent_tier_name(tier)));
		return;
	}

	_state->schemas[tool.name] = tool.input_schema;
	auto handler = std::move(tool.handler);

	tool.handler = _scope.guard(
		[this, handler = std::move(handler), needs_window, name = tool.name](const core::mcp::call_ptr& call)
	{
		// A session's first call finds what init made, where the application did not say it had started.
		if (!_state->started) started();

		if (needs_window)
		{
			if (_console)
			{
				call->finish(core::mcp::tool_result::error(
					std::format("{} works in a session, with the window: start {} with -mcp", name,
				                _server->info().name)));
				return;
			}

			std::string why;

			if (!ensure_window(why))
			{
				call->finish(core::mcp::tool_result::error(why));
				return;
			}
		}

		handler(call);
	});

	_server->add_tool(std::move(tool));
}

void ui::agent_host::remove(const std::string_view name)
{
	_server->remove_tool(name);
	if (const auto found = _state->schemas.find(name); found != _state->schemas.end()) _state->schemas.erase(found);
	if (const auto found = _state->tiers.find(name); found != _state->tiers.end()) _state->tiers.erase(found);
	std::erase_if(_withheld, [name](const auto& w) { return w.first == name; });
}

std::string ui::agent_host::input_schema(const std::string_view tool) const
{
	const auto found = _state->schemas.find(tool);
	return found == _state->schemas.end() ? std::string{} : found->second;
}

void ui::agent_host::started()
{
	if (_console) return;

	if (!_state->started)
	{
		_state->started = true;
		for (const auto& problem : _options.problems) core::log("agent session", problem);
		const auto& allow = _options.allow;
		core::log("agent session",
		          std::format("Window {}, allowing {}{}{}{}{}", presence_name(_options.presence),
		                      allow.write ? "write " : "", allow.capture ? "capture " : "",
		                      allow.network ? "network " : "", allow.dev ? "dev " : "", allow.launch ? "launch" : ""));
	}

	auto& usage = _state->usage;
	if (usage.tracking || !has_window()) return;

	const auto listed = _app.agent_commands();
	if (listed.empty()) return;
	usage.tracking = true;

	struct rule
	{
		std::string name;
		agent_tier need = agent_tier::read;
		std::string why;
		bool user_may_run = false;
	};

	// The commands are the application's, and can outlast the session: once it has gone they count and refuse nothing.
	auto refused = _scope.guard([this](const rule& counted) -> std::optional<bool>
	{
		if (!counted.user_may_run)
		{
			const auto why = command_refusal(
				agent_command{.name = counted.name, .need = counted.need, .why = counted.why});

			if (!why.empty())
			{
				core::log("agent session", why);
				return true;
			}
		}

		++_state->usage.runs[counted.name];
		return false;
	});
	auto opened = _scope.guard([this](const std::string& name) { ++_state->usage.menus[name]; });

	for (const auto& c : listed)
	{
		if (!c.command) continue;
		const rule counted{c.name, c.need, c.why, c.user_may_run};

		if (c.command->invoke)
		{
			// The session's tiers hold however a command is reached: a key, a toolbar's button, a menu row.
			c.command->invoke = [refused, counted, run = std::move(c.command->invoke)]() mutable
			{
				if (refused(counted).value_or(false)) return;
				run();
			};
		}

		if (c.command->menu)
		{
			c.command->menu = [opened, name = c.name, open = std::move(c.command->menu)]() mutable
			{
				opened(name);
				return open();
			};
		}
	}

	on_control_used(_scope.guard([this](const control& used, const command_ptr& command)
	{
		auto& record = _state->usage;
		const auto toolbar = used.traits.kind == control_kind::toolbar;

		if (const auto found = record.ids.find({used.id(), toolbar ? command.get() : nullptr});
		    found != record.ids.end())
		{
			++record.used[found->second];
		}
		else
		{
			const auto name = command ? agent_detail::short_label(command->text) : std::string{};
			const auto what = agent_detail::type_label(used);
			++record.used_unlisted[name.empty() ? what : std::format("{} {}", what, name)];
		}
	}));
}

bool ui::agent_host::has_window() const
{
	return &_app.agent_window() != &no_frame();
}

bool ui::agent_host::ensure_window(std::string& why)
{
	if (has_window()) return true;

	if (_console)
	{
		why = std::format("This needs a session, with the window: start {} with -mcp", _server->info().name);
		return false;
	}

	core::log("agent session", "A tool needs the window: making it");

	if (!_app.make_agent_window(why) || !has_window())
	{
		if (why.empty()) why = "The window could not be made";
		return false;
	}

	started();
	return true;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Waiting
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::agent_job_ptr ui::agent_host::start_job(const std::string_view tool)
{
	std::lock_guard lock(_state->jobs_mutex);
	auto& jobs = _state->jobs;
	auto job = std::make_shared<agent_job>(std::format("job-{}", _state->next_job++), std::string(tool));
	jobs.emplace(job->id(), job);

	while (jobs.size() > kept_jobs)
	{
		const auto oldest = std::ranges::find_if(jobs, [](const auto& entry) { return entry.second->is_done(); });
		if (oldest == jobs.end()) break;
		jobs.erase(oldest);
	}

	return job;
}

ui::agent_job_ptr ui::agent_host::find_job(const std::string_view id) const
{
	std::lock_guard lock(_state->jobs_mutex);
	const auto found = _state->jobs.find(id);
	return found == _state->jobs.end() ? nullptr : found->second;
}

std::vector<ui::agent_job_ptr> ui::agent_host::jobs() const
{
	std::lock_guard lock(_state->jobs_mutex);
	std::vector<agent_job_ptr> result;
	result.reserve(_state->jobs.size());
	for (const auto& [id, job] : _state->jobs) result.push_back(job);
	return result;
}

double ui::agent_host::wait_seconds(const core::mcp::call& call)
{
	const auto asked = call.number("wait_s");
	if (!asked) return default_wait_seconds;
	return std::clamp(*asked, 0.0, longest_wait_seconds);
}

void ui::agent_host::wait(const core::mcp::call_ptr& call, const agent_job_ptr& job, const double wait_s,
                          const bool interruptible)
{
	if (job->is_done())
	{
		call->finish(job->result());
		return;
	}

	state::waiter w;
	w.call = call;
	w.job = job;
	w.deadline = core::now() + wait_s;
	w.interruptible = interruptible;
	_state->waiters.push_back(std::move(w));

	// A single call from the command line has no loop of its own: it is answered here.
	if (_console)
	{
		while (!call->is_finished())
		{
			platform::pump_ui_tasks(std::chrono::milliseconds(20));
			tick();
		}

		return;
	}

	_state->waiting = true;

	if (!_state->ticker.joinable())
	{
		// A tick is posted to the UI thread while anything waits; the main loop, a modal loop and an application's own
		// loop - which pumps with platform::pump_events - each run it.
		_state->ticker = std::thread([s = _state.get(), tick_ui = _scope.guard([this] { tick(); })]
		{
			core::set_thread_description("agent ticks");
			std::unique_lock lock(s->tick_mutex);

			while (!s->stopping)
			{
				s->tick_wake.wait(lock, [s] { return s->stopping || s->waiting.load(); });
				if (s->stopping) break;
				s->tick_wake.wait_for(lock, tick_interval, [s] { return s->stopping; });
				if (s->stopping) break;

				if (!s->tick_posted.exchange(true))
				{
					platform::run_ui(tick_ui);
				}
			}
		});
	}

	_state->tick_wake.notify_all();
}

void ui::agent_host::when(std::function<bool()> ready, const double quiet_seconds, const double timeout_seconds,
                          std::function<void(bool ready)> then)
{
	_state->conditions.push_back(
		{std::move(ready), std::move(then), quiet_seconds, -1.0, core::now() + timeout_seconds});
	_state->waiting = true;
	_state->tick_wake.notify_all();
}

void ui::agent_host::answer_when(const core::mcp::call_ptr& call, const std::string_view tool,
                                 std::function<bool()> ready, const double quiet_seconds, const double timeout_seconds,
                                 const bool interruptible, std::function<core::mcp::tool_result(bool ready)> answer)
{
	const auto job = start_job(tool);
	when(std::move(ready), quiet_seconds, timeout_seconds, [job, answer = std::move(answer)](const bool met)
	{
		if (!job->is_done()) job->complete(answer(met));
	});
	wait(call, job, timeout_seconds + 1.0, interruptible);
}

void ui::agent_host::tick()
{
	_state->tick_posted = false;
	const auto now = core::now();

	// A condition is met once it has held for its quiet time, or given up on at its limit. What follows runs once the
	// list is settled, since it may add to it.
	std::vector<std::pair<std::function<void(bool)>, bool>> due;
	auto& conditions = _state->conditions;

	for (auto i = conditions.begin(); i != conditions.end();)
	{
		auto& c = *i;

		if (c.ready())
		{
			if (c.since < 0.0) c.since = now;
		}
		else
		{
			c.since = -1.0;
		}

		const auto met = c.since >= 0.0 && now - c.since >= c.quiet_seconds;

		if (met || now >= c.deadline)
		{
			due.emplace_back(std::move(c.then), met);
			i = conditions.erase(i);
			continue;
		}

		++i;
	}

	for (const auto& [then, met] : due) then(met);

	// A waiting call is answered with what it waits behind only once there is something to answer: a dialog that
	// shows, or a menu. Work holding the window for a moment is waited out.
	const auto modal = answerable_ui_open();
	auto& waiters = _state->waiters;

	for (auto i = waiters.begin(); i != waiters.end();)
	{
		auto& w = *i;

		if (w.call->is_cancelled() || w.call->is_finished())
		{
			if (w.call->is_cancelled()) w.job->cancel();
			i = waiters.erase(i);
			continue;
		}

		if (w.job->is_done())
		{
			w.call->finish(w.job->result());
			i = waiters.erase(i);
			continue;
		}

		const auto fraction = w.job->fraction();
		const auto message = w.job->message();

		if (fraction != w.last_fraction || message != w.last_message)
		{
			w.last_fraction = fraction;
			w.last_message = message;
			// Progress must rise with each notification: a fraction where there is one, otherwise the seconds spent.
			if (fraction >= 0.0) w.call->progress(fraction * 100.0, 100.0, message);
			else w.call->progress(w.job->seconds(), 0.0, message);
		}

		const auto release = (w.interruptible && modal) || now >= w.deadline;

		if (release)
		{
			const auto& job = w.job;
			const auto dialog = w.interruptible && modal;
			const auto job_fraction = job->fraction();
			const auto recent = job->recent_output(12);

			core::json::writer json;
			json.object();
			json.text("job", job->id());
			json.text("state", dialog ? "waiting_for_dialog" : "running");
			if (job_fraction >= 0.0) json.number("progress", job_fraction);
			json.text("message", job->message());
			json.number("seconds", job->seconds());
			if (dialog)
			{
				json.key("dialogs").raw(dialogs_json());
				json.key("menu").raw(menu_json());
			}
			json.end_object();

			auto text = dialog ? std::format("{} is waiting on a dialog or menu that opened. Answer a dialog with "
			                                 "dialog_respond or a menu with menu_respond, then job_wait for {}.{}{}",
			                                 job->tool(), job->id(), dialogs_text(), menu_text())
			                   : std::format("{} is still running after {:.0f} s. job_wait waits for {}; job_cancel "
			                                 "stops it.",
			                                 job->tool(), job->seconds(), job->id());
			if (!recent.empty()) text += "\n\nLatest output:\n" + recent;

			w.call->finish(core::mcp::structured_result(std::move(text), json.str()));
			i = waiters.erase(i);
			continue;
		}

		++i;
	}

	agent_detail::prune_operations(*this);
	std::erase_if(_state->children, [](const auto& c) { return c.first->is_done(); });
	_state->waiting = !waiters.empty() || !conditions.empty();
}

void ui::agent_host::run_child(
	const core::mcp::call_ptr& call, const std::string_view tool, std::vector<std::string> arguments,
	std::function<core::mcp::tool_result(int exit_code, const std::string& out, const agent_job& job)> answer,
	std::function<void(std::string_view line, agent_job& job)> read_line)
{
	const auto job = start_job(tool);
	const auto out = std::make_shared<std::string>();

	platform::child_process_callbacks callbacks;

	callbacks.on_stdout_line = [out, job, read_line = std::move(read_line)](const std::string_view line)
	{
		*out += line;
		*out += '\n';
		if (read_line) read_line(line, *job);
	};

	callbacks.on_stderr_line = [job](const std::string_view line)
	{
		job->output(line);

		// A line with a percentage in it - a render's - says how far the work has got.
		if (const auto percent = line.find('%'); percent != std::string_view::npos && percent > 0)
		{
			auto digits = percent;
			while (digits > 0 && line[digits - 1] >= '0' && line[digits - 1] <= '9') --digits;
			if (digits < percent)
				job->progress(core::to_int(line.substr(digits, percent - digits)) / 100.0, core::trim(line));
		}
	};

	callbacks.on_exit = [out, job, answer = std::move(answer)](const int exit_code)
	{
		job->complete(answer ? answer(exit_code, *out, *job) : core::mcp::tool_result::error("No answer"));
	};

	auto child = platform::spawn_child_process(platform::running_app_path(), arguments, {}, std::move(callbacks));

	if (!child)
	{
		job->complete(
			core::mcp::tool_result::error(std::format("{} could not start a copy of {}", tool, _server->info().name)));
		call->finish(job->result());
		return;
	}

	core::log("agent session", std::format("{} runs as {}", tool, job->id()));

	const std::shared_ptr<platform::child_process> running(std::move(child));
	job->on_cancel([running, weak_job = std::weak_ptr(job)]
	{
		running->terminate();
		if (const auto active = weak_job.lock())
			active->complete(core::mcp::tool_result::error(std::format("{} was cancelled", active->tool())));
	});

	// The process lives as long as the job: its callbacks belong to it.
	std::erase_if(_state->children, [](const auto& c) { return c.first->is_done(); });
	_state->children.emplace_back(job, running);

	wait(call, job, wait_seconds(*call), false);
}

uint64_t ui::agent_host::log_mark() const
{
	auto& r = ring();
	std::lock_guard lock(r.mutex);
	return r.next;
}

std::vector<std::string> ui::agent_host::log_since(const uint64_t mark, const size_t most) const
{
	auto& r = ring();
	std::lock_guard lock(r.mutex);
	std::vector<std::string> result;

	for (const auto& [number, line] : r.lines)
		if (number >= mark) result.push_back(line);

	if (result.size() > most) result.erase(result.begin(), result.end() - static_cast<ptrdiff_t>(most));
	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The session's own tools
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	std::string tiers_text(const std::map<std::string, ui::agent_tier, std::less<>>& tiers)
	{
		const auto tools = [&tiers](const ui::agent_tier tier)
		{
			std::vector<std::string> names;
			for (const auto& [name, t] : tiers)
				if (t == tier) names.push_back(name);
			return names.empty() ? std::string{} : ": " + join(names, ", ");
		};

		return std::format(
			"A session reads by default. The client's configuration starts it with -mcp-allow: to allow more, "
			"comma-separated:\n"
			"  write    change files{}, and the commands, dialog buttons and menu rows that change files\n"
			"  capture  pictures of the window and of the user's own{}\n"
			"  network  work that reaches the network{}\n"
			"  dev      the developer's tools{}\n"
			"  launch   opening another program, a folder or a web page on the user's desktop. Without it, each is "
			"skipped and logged.\n"
			"A tool the session may not use is not offered: status names each one withheld and the tier that would "
			"allow it. -mcp-ui:offscreen or visible makes the window at once, out of sight or on the desktop.",
			tools(ui::agent_tier::write), tools(ui::agent_tier::capture), tools(ui::agent_tier::network),
			tools(ui::agent_tier::dev));
	}
}

void ui::agent_host::add_session_tools()
{
	{
		core::mcp::tool t;
		t.name = "status";
		t.title = "Session status";
		t.description = "What this session is: the application's version, where its window is and what it shows, what "
						"the session may do and the tools it withholds, and its jobs. Start here.";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto& info = _server->info();
			const auto made = has_window();

			core::json::writer json;
			json.object();
			json.text("name", info.name).text("version", info.version).text("build", build_name());
			json.text("platform", platform::OS());

			json.key("window").object();
			json.text("presence", presence_name(_options.presence));
			json.boolean("made", made);

			if (made)
			{
				const auto client = _app.agent_window().client_extent();
				json.integer("width", client.cx).integer("height", client.cy);
				_app.agent_window_status(json);
			}

			json.end_object();
			const auto phrase = _app.agent_status(json);

			json.key("allow").object();
			json.boolean("write", _options.allow.write);
			json.boolean("capture", _options.allow.capture);
			json.boolean("network", _options.allow.network);
			json.boolean("dev", _options.allow.dev);
			json.boolean("launch", _options.allow.launch);
			json.end_object();

			json.key("withheld").array();
			for (const auto& [name, needs] : _withheld)
				json.object().text("tool", name).text("needs", needs).end_object();
			json.end_array();

			json.key("jobs").array();
			for (const auto& job : jobs())
			{
				json.object().text("job", job->id()).text("tool", job->tool());
				json.text("state", job->is_done() ? "done" : "running").end_object();
			}
			json.end_array();

			json.key("problems").array();
			for (const auto& problem : _options.problems) json.text(problem);
			json.end_array();
			json.end_object();

			auto summary = std::format("{}{}{} - window {}{}", info.name, info.version.empty() ? "" : " ", info.version,
			                           presence_name(_options.presence), made ? " (made)" : " (not made yet)");
			if (!phrase.empty()) summary += "; " + phrase;
			summary += std::format("; {} tools withheld", _withheld.size());
			call->finish(core::mcp::structured_result(std::move(summary), json.str()));
		};
		add(std::move(t), agent_tier::read, false);
	}

	{
		core::mcp::tool t;
		t.name = "help";
		t.title = "How to use the tools";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;

		std::vector<std::string> names{"overview", "tiers"};

		for (const auto& [name, text] : _app.agent_help())
			if (std::ranges::find(names, name) == names.end()) names.push_back(name);

		std::string schema_names;
		for (const auto& name : names) schema_names += (schema_names.empty() ? "" : ",") + core::mcp::quote(name);
		t.input_schema = std::format(
			R"({{"type":"object","properties":{{"topic":{{"type":"string","enum":[{}]}}}},"additionalProperties":false}})",
			schema_names);
		const std::vector<std::string> more(names.begin() + 2, names.end());
		t.description = std::format("Guidance: overview (the default), tiers (what each -mcp-allow tier allows){}.",
		                            more.empty() ? ""s : ", " + join(more, ", "));
		// Each topic's text as it reads now: the application's can depend on what it has loaded since.
		t.handler = [this, names](const core::mcp::call_ptr& call)
		{
			const auto topic = call->text("topic", "overview");

			for (const auto& [name, text] : _app.agent_help())
			{
				if (name == topic)
				{
					call->finish(core::mcp::tool_result::text(text));
					return;
				}
			}

			if (topic == "tiers")
			{
				call->finish(core::mcp::tool_result::text(tiers_text(_state->tiers)));
				return;
			}

			call->finish(core::mcp::tool_result::text(
				std::format("{}\n\nTopics: {}.", _server->info().instructions, join(names, ", "))));
		};
		add(std::move(t), agent_tier::read, false);
	}

	{
		core::mcp::tool t;
		t.name = "wait_until_idle";
		t.title = "Wait until idle";
		t.description =
			"Waits until the window has settled - nothing the application reports busy, no dialog showing work under "
			"way, the window caught up - quiet for quiet_ms, or until timeout_s; says what is still busy if it gives "
			"up. A dialog the system shows ends the wait at once, since nothing settles until it is answered: ui_state "
			"shows it and dialog_respond answers it. Before a screenshot, or after starting work whose effects you "
			"want to read.";
		t.input_schema =
			R"({"type":"object","properties":{"timeout_s":{"type":"number","minimum":0,"maximum":600},"quiet_ms":{"type":"integer","minimum":0,"maximum":10000}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto timeout = call->number("timeout_s").value_or(60.0);
			const auto quiet = call->number("quiet_ms").value_or(500.0) / 1000.0;
			const auto started = core::now();

			answer_when(call, "wait_until_idle",
			            [this] { return (settled() && _app.agent_caught_up()) || platform::system_prompt_shown(); },
			            quiet, timeout, false, [this, started](const bool met)
			{
				const auto asking = platform::system_prompt_shown();
				const auto idle = met && !asking;
				const auto waited = core::now() - started;
				const auto still = busy();

				core::json::writer json;
				json.object().boolean("idle", idle).number("waited_s", waited);
				json.key("busy").array();
				for (const auto& b : still) json.text(b);
				json.end_array();
				if (asking) json.key("dialogs").raw(dialogs_json());
				json.end_object();

				const auto text = idle ? std::format("Idle after {:.1f} s", waited)
				                  : asking
				                      ? std::format("Waiting on a dialog the system shows, after {:.1f} s: "
				                                    "dialog_respond answers it.{}",
				                                    waited, dialogs_text())
				                      : std::format("Still busy after {:.1f} s: {}", waited,
				                                    still.empty() ? "the window is catching up"s : join(still, ", "));
				return core::mcp::structured_result(text, json.str());
			});
		};
		add(std::move(t), agent_tier::read, false);
	}

	{
		core::mcp::tool t;
		t.name = "diagnostics";
		t.title = "Diagnostics";
		t.description = "What the application knows of itself: its version, the system, memory and graphics, what the "
						"application adds, and the session's performance counters - painting, and the application's "
						"own - since it started. Ask before and after an action to see what it cost.";
		t.annotations.read_only = true;
		t.annotations.idempotent = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto& info = _server->info();
			core::json::writer json;
			std::string text;
			const auto fact = [&json, &text](const std::string_view name, const std::string_view value)
			{
				json.text(name, value);
				text += std::format("{}: {}\n", name, value);
			};

			json.object().key("app").object();
			fact("name", info.name);
			if (!info.version.empty()) fact("version", info.version);
			fact("build", build_name());
			fact("system", platform::OS());
			if (!render::gpu_desc.empty()) fact("graphics", render::gpu_desc);

			if (platform::memory_usage_t memory; platform::memory_usage(memory))
			{
				fact("memory_private_mb", std::to_string(memory.private_working_set / (1024 * 1024)));
				fact("memory_peak_mb", std::to_string(memory.peak_working_set / (1024 * 1024)));
			}

			for (const auto& [name, value] : _app.agent_facts())
			{
				auto key = core::trim(name);
				if (key.ends_with(':')) key.remove_suffix(1);
				fact(core::trim(key), value);
			}

			json.end_object();
			json.key("render");
			render::write_counters(json);

			for (const auto& line : render::counters_summary()) text += line + "\n";

			json.key("counters").object();

			for (const auto& [name, value] : _app.agent_counters())
			{
				json.integer(name, value);
				text += std::format("{}: {}\n", name, value);
			}

			json.end_object().end_object();
			call->finish(core::mcp::structured_result(std::move(text), json.str()));
		};
		add(std::move(t), agent_tier::read, false);
	}

	{
		core::mcp::tool t;
		t.name = "log_read";
		t.title = "Read the log";
		t.description = "The latest lines the application wrote to its log - most, 200 by default - optionally only "
						"those containing some text, or only those since a mark an earlier call returned. Returns a "
						"mark to read on from.";
		t.input_schema =
			R"({"type":"object","properties":{"lines":{"type":"integer","minimum":1,"maximum":4000},"contains":{"type":"string"},"since":{"type":"integer","minimum":0}},"additionalProperties":false})";
		t.annotations.read_only = true;
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto most = static_cast<size_t>(call->number("lines").value_or(200));
			const auto since = static_cast<uint64_t>(call->number("since").value_or(0));
			const auto contains = call->text("contains");
			const auto mark = log_mark();
			auto lines = log_since(since, kept_log_lines);

			if (!contains.empty())
			{
				std::erase_if(lines, [&contains](const std::string& l)
				{ return core::ifind(l, contains) == std::string::npos; });
			}

			if (lines.size() > most) lines.erase(lines.begin(), lines.end() - static_cast<ptrdiff_t>(most));

			core::json::writer json;
			json.object().integer("mark", static_cast<int64_t>(mark));
			json.integer("lines", static_cast<int64_t>(lines.size())).key("entries").array();
			for (const auto& line : lines) json.text(line);
			json.end_array().end_object();

			auto text = join(lines, "\n");
			if (text.empty()) text = "(no lines)";
			call->finish(core::mcp::structured_result(std::format("{}\n\nmark {}", text, mark), json.str()));
		};
		add(std::move(t), agent_tier::read, false);
	}

	{
		core::mcp::tool w;
		w.name = "job_wait";
		w.title = "Wait for a job";
		w.description = "Waits up to wait_s seconds for a job a tool started, and answers with its result once it has "
						"finished, or with how far it has got.";
		w.input_schema =
			R"({"type":"object","properties":{"job":{"type":"string"},"wait_s":{"type":"number","minimum":0,"maximum":600}},"required":["job"],"additionalProperties":false})";
		w.annotations.read_only = true;
		w.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto job = find_job(call->text("job"));

			if (!job)
			{
				call->finish(core::mcp::tool_result::error(
					std::format("There is no job {}: status lists the session's jobs", call->text("job"))));
				return;
			}

			wait(call, job, wait_seconds(*call), true);
		};
		add(std::move(w), agent_tier::read, false);

		core::mcp::tool c;
		c.name = "job_cancel";
		c.title = "Cancel a job";
		c.description = "Stops a job a tool started.";
		c.input_schema =
			R"({"type":"object","properties":{"job":{"type":"string"}},"required":["job"],"additionalProperties":false})";
		c.handler = [this](const core::mcp::call_ptr& call)
		{
			const auto job = find_job(call->text("job"));

			if (!job)
			{
				call->finish(core::mcp::tool_result::error(std::format("There is no job {}", call->text("job"))));
				return;
			}

			job->cancel();
			agent_detail::prune_operations(*this);
			call->finish(core::mcp::tool_result::text(job->is_done() ? std::format("{} has stopped", job->id())
			                                                         : std::format("{} is stopping", job->id())));
		};
		add(std::move(c), agent_tier::read, false);
	}

	{
		core::mcp::tool t;
		t.name = "window";
		t.title = "Make or size the window";
		t.description =
			"Makes the window, if no tool has yet, restores it where it is minimized, and sizes it: width and height "
			"are its client area in pixels, the size screenshots are made at. Where it is - out of sight or on the "
			"desktop - is the session's, set by -mcp-ui.";
		t.input_schema =
			R"({"type":"object","properties":{"width":{"type":"integer","minimum":320,"maximum":7680},"height":{"type":"integer","minimum":240,"maximum":4320},"maximized":{"type":"boolean"}},"additionalProperties":false})";
		t.handler = [this](const core::mcp::call_ptr& call)
		{
			auto& frame = _app.agent_window();
			const auto maximize = call->has("maximized") && call->flag("maximized", false);
			const auto width = call->number("width");
			const auto height = call->number("height");
			const auto resize = !maximize && (width || height || call->has("maximized"));

			// Run once the window has had the commands, which are posted to it: a restore it had yet to have would undo
			// the size.
			const auto size_and_answer = [this, call, resize, width, height]
			{
				auto& frame = _app.agent_window();

				if (resize && (width || height))
				{
					// The client area is what is asked for; the window grows by whatever frames it.
					auto bounds = frame.window_bounds();
					const auto client = frame.client_extent();
					const auto border_x = std::max(0, bounds.width() - client.cx);
					const auto border_y = std::max(0, bounds.height() - client.cy);
					bounds.right = bounds.left + static_cast<int>(width.value_or(client.cx)) + border_x;
					bounds.bottom = bounds.top + static_cast<int>(height.value_or(client.cy)) + border_y;
					frame.window_bounds(bounds, true);
				}

				const auto client = frame.client_extent();
				const auto presence = presence_name(_options.presence);
				core::json::writer json;
				json.object().text("presence", presence);
				json.integer("width", client.cx).integer("height", client.cy);
				json.boolean("maximized", frame.is_maximized()).end_object();
				call->finish(
					core::mcp::structured_result(std::format("The window is {}x{}, {}", client.cx, client.cy, presence),
				                                 json.str()));
			};

			if (maximize)
			{
				frame.sys_command(platform::sys_command_type::maximize);
				_scope.run_ui(size_and_answer);
				return;
			}

			// A minimized window is restored to be seen, and a maximized one to be sized; one minimized from maximized
			// comes back maximized, and is restored again.
			const auto restore = [this, resize]
			{
				auto& frame = _app.agent_window();
				const auto restoring = frame.is_minimized() || (resize && frame.is_maximized());
				if (restoring) frame.sys_command(platform::sys_command_type::restore);
				return restoring;
			};

			if (!restore())
			{
				_scope.run_ui(size_and_answer);
				return;
			}

			_scope.run_ui([this, restore, size_and_answer]
			{
				if (restore()) _scope.run_ui(size_and_answer);
				else size_and_answer();
			});
		};
		add(std::move(t), agent_tier::read, true);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// -tool:
///////////////////////////////////////////////////////////////////////////////////////////////////

int ui::agent_host::run_tool_once()
{
	return run_tool_once(_state->tool, _state->tool_arguments);
}

int ui::agent_host::run_tool_once(const std::string_view name, const std::vector<std::string>& pairs)
{
	// Through the C runtime's streams, which the console mode bound to whatever the caller redirected.
	const auto schema = input_schema(name);

	if (schema.empty())
	{
		const auto withheld = std::ranges::find_if(_withheld, [name](const auto& w) { return w.first == name; });
		print_line(stderr, withheld != _withheld.end() ? std::format("-tool: {} needs {}", name, withheld->second)
		                                               : std::format("-tool: there is no tool {}; the tools are: {}",
		                                                             name, join(_server->tool_names(), ", ")));
		return 2;
	}

	std::string error;
	const auto arguments = tool_arguments_json(schema, pairs, error);

	if (!error.empty())
	{
		print_line(stderr, std::format("-tool:{}: {}", name, error));
		return 2;
	}

	std::string answer;
	_server->connect([&answer](const std::string_view message) { answer = message; },
	                 [](const std::function<void()>& task) { task(); });
	_server->receive(
		std::format(R"({{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{{"name":{},"arguments":{}}}}})",
	                core::mcp::quote(name), arguments));

	rapidjson::Document response;
	response.Parse(answer.c_str());

	if (!response.IsObject() || !response.HasMember("result"))
	{
		const auto message = response.IsObject() && response.HasMember("error") && response["error"].IsObject() &&
		                             response["error"].HasMember("message") && response["error"]["message"].IsString()
		                         ? std::string(response["error"]["message"].GetString())
		                         : answer;
		print_line(stderr, std::format("-tool:{}: {}", name, message));
		return 2;
	}

	const auto& result = response["result"];
	const auto is_error = result.HasMember("isError") && result["isError"].IsBool() && result["isError"].GetBool();

	if (result.HasMember("structuredContent"))
	{
		print_line(stdout, core::mcp::to_json(result["structuredContent"]));
	}
	else if (result.HasMember("content") && result["content"].IsArray())
	{
		for (const auto& c : result["content"].GetArray())
		{
			// What went wrong is not a result: stdout is kept for those.
			if (c.IsObject() && c.HasMember("text") && c["text"].IsString())
				print_line(is_error ? stderr : stdout, c["text"].GetString());
		}
	}

	return is_error ? 1 : 0;
}
