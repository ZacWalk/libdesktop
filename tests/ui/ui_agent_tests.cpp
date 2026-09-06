// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The agent mode's switches and what they ask of a session, a tool call's arguments typed from the command
// line, and key chords; tools/test_agent_session.py serves whole sessions.

#include "libdesktop/ui.h"
#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

#include <stdexcept>

using namespace std::literals;

// What -mcp-ui and -mcp-allow ask of a session. What is not understood is reported, not guessed at, and nothing
// beyond reading is allowed unless asked for.
static void should_read_an_agent_session_s_options()
{
	const auto options = ui::parse_agent_options("visible", "write, capture,dev");
	assert_equal(true, options.presence == ui::agent_presence::visible, "the window on the desktop");
	assert_equal(true, options.allow.write && options.allow.capture && options.allow.dev, "each tier asked for");
	assert_equal(false, options.allow.network || options.allow.launch, "and no other");
	assert_equal(true, options.problems.empty(), "spaces round a tier are allowed");
	assert_equal(true, ui::parse_agent_options({}, "launch").allow.launch,
	             "opening other programs is a tier of its own");

	const auto plain = ui::parse_agent_options({}, {});
	assert_equal(true, plain.presence == ui::agent_presence::none, "no window until a tool needs one");
	assert_equal(false,
	             plain.allow.write || plain.allow.capture || plain.allow.network || plain.allow.dev ||
	                 plain.allow.launch,
	             "reading alone");
	assert_equal(true, plain.allow.allows(ui::agent_tier::read) && !plain.allow.allows(ui::agent_tier::refused),
	             "reading is always allowed, and what is refused never");

	const auto wrong = ui::parse_agent_options("hidden", "write,everything");
	assert_equal(2_z, wrong.problems.size(), "what is not understood is reported");
	assert_equal(true, wrong.presence == ui::agent_presence::none && wrong.allow.write,
	             "and what is understood is kept");
}

// The switches are read wherever they are on a command line, beside the application's own, which are passed over;
// after -tool:<name>, what is not a switch is one of its arguments.
static void should_read_the_agent_mode_s_switches()
{
	ui::agent_command_line session;
	session.parse(R"(--offscreen -MCP -mcp-ui:visible "-mcp-allow:write,capture" -profile:here)");
	assert_equal(true, session.session && session.wanted(), "-mcp asks for a session, whatever its case");
	assert_equal("visible"s, session.ui, "where its window is");
	assert_equal("write,capture"s, session.allow, "what it may do, quoted or not");
	assert_equal(true, session.tool.empty(), "and no tool");
	const auto options = session.options();
	assert_equal(true, options.allow.write && options.allow.capture && !options.allow.dev, "its tiers");

	ui::agent_command_line repeated;
	repeated.parse("-mcp -mcp-allow:write -mcp-allow:capture");
	const auto rep_opts = repeated.options();
	assert_equal(true, rep_opts.allow.write && rep_opts.allow.capture && !rep_opts.allow.dev,
	             "repeated -mcp-allow: flags combine rather than overwriting");

	ui::agent_command_line once;
	once.parse(R"(--tool:screenshot "path=C:\shots\a b.png" max_size=800)");
	assert_equal("screenshot"s, once.tool, "-tool: names one tool");
	assert_equal(2_z, once.tool_arguments.size(), "and what follows is its arguments");
	assert_equal("path=C:\\shots\\a b.png"s, once.tool_arguments.front(), "a quoted pair keeps its space");
	assert_equal(true, once.options().allow.write && once.options().allow.launch,
	             "a single call may do all it asks, since it names the tool");

	ui::agent_command_line neither;
	neither.parse("-test --offscreen file.txt");
	assert_equal(false, neither.wanted(), "a command line with neither switch asks for no agent mode");
	assert_equal(false, neither.read("-mcpx"), "a switch that only starts like one is not the agent mode's");
}

// -tool:<name> takes name=value pairs, each read as the tool's schema types it, so a call from the command line reaches
// the tool with the arguments a client would send.
static void should_type_a_tool_call_s_arguments()
{
	constexpr auto schema =
		R"({"type":"object","properties":{"path":{"type":"string"},"count":{"type":"integer"},"scale":{"type":"number"},"overwrite":{"type":"boolean"},"names":{"type":"array","items":{"type":"string"}},"checks":{"type":"object"}}})"sv;

	std::string error;
	const auto arguments = ui::tool_arguments_json(schema,
	                                               {"path=C:\\a b\\c=d.dfv", "count=3", "scale=0.5", "overwrite=yes",
	                                                "names=a.jpg,b.jpg", R"(checks={"Keep":true})", "other=7"},
	                                               error);
	assert_equal(std::string{}, error, "every pair reads");

	rapidjson::Document json;
	json.Parse(arguments.c_str());
	assert_equal(true, json.IsObject(), "the arguments are an object");
	assert_equal("C:\\a b\\c=d.dfv"s, std::string(json["path"].GetString()), "the first = ends the name");
	assert_equal(3, json["count"].GetInt(), "an integer");
	assert_equal(0.5, json["scale"].GetDouble(), "a number");
	assert_equal(true, json["overwrite"].GetBool(), "yes is true");
	assert_equal(2_z, static_cast<size_t>(json["names"].Size()), "a list is split at its commas");
	assert_equal(true, json["checks"]["Keep"].GetBool(), "an object is given as JSON");
	assert_equal("7"s, std::string(json["other"].GetString()), "a name the schema has not is text, which it refuses");

	error.clear();
	ui::tool_arguments_json(schema, {"count=three"}, error);
	assert_equal(false, error.empty(), "a number that is not one is refused");
	error.clear();
	ui::tool_arguments_json(schema, {"overwrite"}, error);
	assert_equal(false, error.empty(), "and a pair without its =");
}

// A key is named as ui_act and ui_input take it: modifiers in any order before a letter, a digit or a key's name.
static void should_read_a_key_chord()
{
	auto key = platform::key::none;
	platform::key_state keys;
	assert_equal(true, ui::parse_key_chord("shift+Ctrl+a", key, keys), "a letter with modifiers");
	assert_equal(true, key == platform::key::a && keys.control && keys.shift && !keys.alt,
	             "is its key code, held keys and all");

	keys = {};
	assert_equal(true, ui::parse_key_chord("page-down", key, keys) && key == platform::key::page_down, "a key's name");
	keys = {};
	assert_equal(true, ui::parse_key_chord("alt+F4", key, keys) && key == platform::key::f4 && keys.alt,
	             "a function key, in any case");
	keys = {};
	assert_equal(true, ui::parse_key_chord("7", key, keys) && key == platform::key::d7, "a digit");

	assert_equal(false, ui::parse_key_chord("hyper+a", key, keys), "a modifier there is not");
	assert_equal(false, ui::parse_key_chord("banana", key, keys), "a key there is not");
	assert_equal(false, ui::parse_key_chord("", key, keys), "nothing");
}

// Punctuation by its name or as the character it types, one Shift types with Shift, a modifier alone - held as it goes
// down - and the keypad; and the key each character is typed with on a US keyboard, as press types it.
static void should_read_punctuation_and_the_keys_characters_need()
{
	const auto read = [](const std::string_view chord)
	{
		auto key = platform::key::none;
		platform::key_state keys;
		if (!ui::parse_key_chord(chord, key, keys)) return "none"s;
		return std::format("{:x}{}{}", static_cast<uint32_t>(std::to_underlying(key)), keys.shift ? "s" : "",
		                   keys.control ? "c" : "");
	};

	assert_equal("bc bc be bf ba de db dd dc c0 bd bb"s,
	             std::format("{} {} {} {} {} {} {} {} {} {} {} {}", read("comma"), read(","), read("period"), read("/"),
	                         read("semicolon"), read("quote"), read("["), read("right-bracket"), read("backslash"),
	                         read("`"), read("-"), read("equals")),
	             "punctuation by its name or as itself");
	assert_equal("bfs 31s bfs"s, std::format("{} {} {}", read("?"), read("!"), read("shift+slash")),
	             "a character Shift types is its key with Shift");
	assert_equal("bdc 11c 10s"s, std::format("{} {} {}", read("ctrl+-"), read("ctrl"), read("shift")),
	             "a chord ends in punctuation, and a modifier alone is held as it goes down");
	assert_equal("60 6b 13"s, std::format("{} {} {}", read("numpad0"), read("add"), read("pause")),
	             "the keypad and the keys games read");
	assert_equal("none"s, read("ctrl+é"), "what no key types is no key");

	const auto typed = [](const char32_t c)
	{
		auto key = platform::key::none;
		auto shift = false;
		if (!ui::key_for_character(c, key, shift)) return "none"s;
		return std::format("{:x}{}", static_cast<uint32_t>(std::to_underlying(key)), shift ? "s" : "");
	};
	assert_equal("41 41s 37 37s bfs d 20 9 none"s,
	             std::format("{} {} {} {} {} {} {} {} {}", typed(U'a'), typed(U'A'), typed(U'7'), typed(U'&'),
	                         typed(U'?'), typed(U'\n'), typed(U' '), typed(U'\t'), typed(U'é')),
	             "each character's key, and Shift for those that need it");
}

// A menu that is a button's, as a "..." menu is, names its commands as a shell's menu bar does: by each row's words,
// a submenu's after its row, a row's buttons each by its own text.
static void should_name_a_menu_s_commands()
{
	assert_equal("save_as"s, ui::agent_command_name("Save &As..."), "words in lower case, joined by _");
	assert_equal("go_to_line"s, ui::agent_command_name("&Go to Line...\tCtrl+G"), "the keys after a tab are not named");

	const auto named = [](const std::string_view text)
	{
		auto result = std::make_shared<ui::command>();
		result->text = text;
		return result;
	};
	const auto row = std::make_shared<ui::command>();
	row->buttons = {named("Zoom out"), nullptr, named("100%"), named("Zoom in")};
	const auto history = named("&History");
	history->menu = [named]
	{
		return std::vector<ui::command_ptr>{named("&Back"), nullptr, named("&Back")};
	};
	const auto commands = ui::agent_commands_of({named("&Open file..."), nullptr, history, row});

	std::vector<std::string> names;
	names.reserve(commands.size());
	for (const auto& c : commands) names.push_back(c.name);
	assert_equal("open_file, history, history_back, history_back_3, zoom_out, 100, zoom_in"s,
	             core::combine(names, ", ", false),
	             "rows, a submenu's rows and a row's buttons, a name taken twice told apart");
	assert_equal(true, commands[5].command == row->buttons[2], "empty slots are skipped without shifting the target");
}

// A name has no & in it whichever rule the menus mark their letters by: one written for Windows' rule, E&xit, is
// named as one written for the word's start.
static void should_name_a_command_without_its_marked_letter()
{
	const auto previous = ui::current_mnemonic_rule();
	ui::set_mnemonic_rule(ui::mnemonic_rule::word_start);
	assert_equal("exit"s, ui::agent_command_name("E&xit"), "a letter marked inside a word");
	assert_equal("save_all"s, ui::agent_command_name("Save A&ll"), "in a word after the first");
	assert_equal("r_d"s, ui::agent_command_name("R&&D"), "&& is the text's own &, which parts words");

	const auto file = std::make_shared<ui::command>();
	file->text = "&File";
	file->menu = []
	{
		auto exit = std::make_shared<ui::command>();
		exit->text = "E&xit";
		return std::vector<ui::command_ptr>{exit};
	};
	const auto commands = ui::agent_commands_of({file});
	assert_equal("file_exit"s, commands.back().name, "a submenu's row after its menu's name");
	ui::set_mnemonic_rule(previous);
}

// A command's id names it, in every language its text is shown in: a row with one is named by it alone, its submenu's
// rows after it; a set names what was added to it by id and its menus' rows after, a row added as well listed once.
static void should_name_a_command_by_its_id()
{
	const auto file = std::make_shared<ui::command>(ui::command{.id = "file", .text = "&Datei"});
	const auto open = std::make_shared<ui::command>(ui::command{.id = "file_open", .text = "&Öffnen..."});
	const auto close = std::make_shared<ui::command>(ui::command{.text = "&Schließen"});
	file->menu = [open, close]
	{
		return std::vector<ui::command_ptr>{open, close};
	};

	std::vector<std::string> names;
	for (const auto& c : ui::agent_commands_of({file})) names.push_back(c.name);
	assert_equal("file, file_open, file_schlie_en"s, core::combine(names, ", ", false),
	             "an id names its row alone, and a row without one after its menu's name");

	ui::command_set set;
	set.add(std::make_shared<ui::command>(ui::command{.id = "view_refresh", .text = "&Aktualisieren"}));
	set.add(open);
	set.add_menus({file});
	names.clear();
	for (const auto& c : ui::agent_commands_of(set)) names.push_back(c.name);
	assert_equal("view_refresh, file_open, file, file_schlie_en"s, core::combine(names, ", ", false),
	             "a set lists what was added by id, then its menus' rows, each command once");
}

namespace
{
	// An application whose commands are its menus', and which has no window unless a test gives it one.
	class menu_app final : public ui::agent_app
	{
	public:
		std::vector<ui::command_ptr> menus;
		ui::window_frame_ptr window;

		ui::window_frame& agent_window() override { return window ? *window : ui::no_frame(); }
		ui::frame_host* agent_window_host() override { return nullptr; }
		std::vector<ui::agent_command> agent_commands() override { return ui::agent_commands_of(menus); }
	};
}

// The session offers what the menus show: a command that is not visible, and what a hidden row's menu or row of
// buttons holds, are neither listed nor run, though the application lists them, so its tiers hold for them.
static void should_offer_only_the_commands_the_menus_show()
{
	const auto named = [](const std::string_view text)
	{
		auto result = std::make_shared<ui::command>();
		result->text = text;
		result->invoke = [] {};
		return result;
	};
	const auto hidden = named("Hidden");
	hidden->visible = false;
	const auto more = named("More");
	more->visible = false;
	const auto inside = named("Inside");
	more->menu = [inside]
	{
		return std::vector<ui::command_ptr>{inside};
	};
	const auto row = std::make_shared<ui::command>();
	row->visible = false;
	row->buttons = {named("Cut")};

	menu_app app;
	app.menus = {named("Shown"), hidden, more, row};
	const auto listed = ui::agent_commands_of(app.menus);
	std::vector<std::string> flagged;
	for (const auto& c : listed)
		if (c.in_hidden_menu) flagged.push_back(c.name);
	assert_equal("more_inside, cut"s, core::combine(flagged, ", ", false),
	             "what a hidden row holds is said to be hidden with it");

	ui::agent_host host(app, {}, true);
	const auto offered = [&host]
	{
		std::vector<std::string> names;
		for (const auto& c : host.commands()) names.push_back(c.name);
		return core::combine(names, ", ", false);
	};
	assert_equal("shown"s, offered(), "the session lists only what the menus show");
	assert_equal(false, host.find_command("hidden").has_value() || host.find_command("more_inside").has_value(),
	             "and runs nothing else");
	more->visible = true;
	assert_equal("shown, more, more_inside"s, offered(), "a row shown again offers its menu");
}

static void should_report_a_failed_agent_command()
{
	struct enabled_frame final : ui::null_frame
	{
		bool is_enabled() const override { return true; }
	};

	menu_app app;
	app.window = std::make_unique<enabled_frame>();
	app.menus = {std::make_shared<ui::command>(
		ui::command{.id = "throws", .invoke = [] { throw std::runtime_error("command broke"); }})};
	ui::agent_host host(app, ui::agent_options{}, false);
	std::string reply;
	const auto server = host.server();
	server->connect([&reply](const std::string_view message) { reply = message; },
	                [](const std::function<void()>& task) { task(); });
	server->receive(
		R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"command_run","arguments":{"command":"throws"}}})");
	platform::pump_ui_tasks();
	host.tick();
	assert_equal(true, reply.contains("\"isError\":true"), "the tool returns an error");
	assert_equal(true, reply.contains("command broke") && !reply.contains("Ran throws"),
	             "the tool reports the exception instead of success: " + reply);
	server->close();
}

// Tearing down agent_host while ui_input is holding a key down cancels and completes the job, releases held keys,
// leaves no strong reference cycle keeping the job or player alive, and drops queued UI tasks safely.
static void should_cancel_in_progress_input_player_on_host_teardown()
{
	struct empty_host final : ui::frame_host
	{
		void on_window_layout(render::measure_context&, core::sizei, bool) override {}
		void on_window_paint(render::draw_context&) override {}
	};

	struct key_recording_app final : ui::test::fake_app, ui::agent_app
	{
		empty_host view_host;
		ui::window_frame_ptr window;
		std::vector<platform::key> keys_down;
		std::vector<platform::key> keys_up;

		bool key_down(const platform::key key, platform::key_state) override
		{
			keys_down.push_back(key);
			return true;
		}

		bool key_up(const platform::key key, platform::key_state) override
		{
			keys_up.push_back(key);
			return true;
		}

		ui::window_frame& agent_window() override { return window ? *window : ui::no_frame(); }
		ui::frame_host* agent_window_host() override { return &view_host; }
	};

	key_recording_app app;
	app.window = ui::test::make_headless_window(app, app.view_host, {320, 240});

	std::weak_ptr<ui::agent_job> weak_first;
	std::weak_ptr<ui::agent_job> weak_queued;
	{
		ui::agent_options options;
		options.allow.write = true;
		ui::agent_host host(app, options, false);
		const auto& server = host.server();
		server->connect([](std::string_view) {}, [](const std::function<void()>& task) { task(); });

		// First call holds 'A' for 60 s; pumping executes the key-down and parks on the 60 s wait.
		server->receive(
			R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"ui_input","arguments":{"steps":"hold a 60"}}})");
		platform::pump_ui_tasks();

		assert_equal(1_z, app.keys_down.size(), "hold step pressed the key");
		assert_equal(static_cast<uint32_t>(U'A'), static_cast<uint32_t>(app.keys_down.front()), "held key is A");
		assert_equal(true, app.keys_up.empty(), "key stays held while step waits");

		const auto running = host.jobs();
		assert_equal(1_z, running.size(), "one active ui_input job");
		assert_equal(false, running.front()->is_done(), "job is still running before teardown");
		weak_first = running.front();

		// Queue a second ui_input whose first UI task has not yet run when the host tears down.
		server->receive(
			R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"ui_input","arguments":{"steps":"key b"}}})");
		const auto all = host.jobs();
		assert_equal(2_z, all.size(), "second ui_input job started");
		weak_queued = all.back();
	}

	assert_equal(1_z, app.keys_up.size(), "teardown released the held key");
	assert_equal(static_cast<uint32_t>(U'A'), static_cast<uint32_t>(app.keys_up.front()), "released key is A");
	assert_equal(true, weak_first.expired(), "no reference cycle keeps the active input_player or job alive");
	assert_equal(true, weak_queued.expired(), "queued input_player and job are also freed on teardown");

	// Any UI tasks posted before teardown must be safely dropped once the host and player have gone.
	platform::pump_ui_tasks();
	assert_equal(1_z, app.keys_down.size(), "queued step did not run after teardown");
	assert_equal(1_z, app.keys_up.size(), "no duplicate key release after teardown");
}

// Tearing down agent_host cancels and completes outstanding async jobs (including those whose on_cancel does not
// complete synchronously) and drops pending when() conditions without firing them.
static void should_cancel_active_jobs_and_conditions_on_host_teardown()
{
	menu_app app;
	auto cancel_called = false;
	auto when_fired = false;
	ui::agent_job_ptr held_job;
	std::weak_ptr<ui::agent_job> weak_held;
	std::weak_ptr<ui::agent_job> weak_other;

	{
		ui::agent_host host(app, ui::agent_options{}, false);
		held_job = host.start_job("custom_async");
		held_job->on_cancel([&cancel_called] { cancel_called = true; });
		weak_held = held_job;

		const auto other = host.start_job("waiting_job");
		weak_other = other;
		host.when([] { return false; }, 0.0, 60.0, [&when_fired](bool) { when_fired = true; });
	}

	assert_equal(true, cancel_called, "teardown invokes each active job's cancel callback");
	assert_equal(true, held_job->is_done(), "teardown completes jobs whose cancel callback did not complete them");
	assert_equal(true, held_job->result().is_error, "cancelled job completes with an error result");
	assert_equal(true, weak_other.expired(), "unreferenced cancelled jobs are released on teardown");
	assert_equal(false, when_fired, "pending when() conditions are dropped rather than fired on teardown");

	held_job.reset();
	assert_equal(true, weak_held.expired(), "releasing caller reference frees the completed job");
	platform::pump_ui_tasks();
}

static void should_reject_excessive_ui_input_step_counts()
{
	struct minimal_host final : ui::frame_host
	{
		void on_window_layout(render::measure_context&, core::sizei, bool) override {}
		void on_window_paint(render::draw_context&) override {}
	};

	struct minimal_app final : ui::test::fake_app, ui::agent_app
	{
		minimal_host view_host;
		ui::window_frame_ptr window;
		ui::window_frame& agent_window() override { return window ? *window : ui::no_frame(); }
		ui::frame_host* agent_window_host() override { return &view_host; }
	};

	minimal_app app;
	app.window = ui::test::make_headless_window(app, app.view_host, {320, 240});

	ui::agent_options options;
	options.allow.write = true;
	ui::agent_host host(app, options, false);
	const auto& server = host.server();
	std::string reply;
	server->connect([&](const std::string_view message) { reply = message; },
	                [](const std::function<void()>& task) { task(); });

	std::string steps;
	steps.reserve(4100 * 7);
	for (int i = 0; i < 4097; ++i) steps += "settle\n";

	core::json::writer req;
	req.object()
		.text("jsonrpc", "2.0")
		.integer("id", 1)
		.text("method", "tools/call")
		.key("params")
		.object()
		.text("name", "ui_input")
		.key("arguments")
		.object()
		.text("steps", steps)
		.end_object()
		.end_object()
		.end_object();

	server->receive(req.str());
	platform::pump_ui_tasks();
	assert_equal(true, reply.contains("Too many steps"), "excessive ui_input step count is refused");
	assert_equal(true, host.jobs().empty(), "refused ui_input starts no job");
}

void register_ui_agent_tests(test_registry& tests)
{
	tests.add("Should read an agent session's options", should_read_an_agent_session_s_options);
	tests.add("Should read the agent mode's switches", should_read_the_agent_mode_s_switches);
	tests.add("Should type a tool call's arguments", should_type_a_tool_call_s_arguments);
	tests.add("Should read a key chord", should_read_a_key_chord);
	tests.add("Should read punctuation and the keys characters need",
	          should_read_punctuation_and_the_keys_characters_need);
	tests.add("Should name a menu's commands", should_name_a_menu_s_commands);
	tests.add("Should name a command without its marked letter", should_name_a_command_without_its_marked_letter);
	tests.add("Should name a command by its id", should_name_a_command_by_its_id);
	tests.add("Should offer only the commands the menus show", should_offer_only_the_commands_the_menus_show);
	tests.add("Should report a failed agent command", should_report_a_failed_agent_command);
	tests.add("Should cancel in-progress input_player on host teardown",
	          should_cancel_in_progress_input_player_on_host_teardown);
	tests.add("Should cancel active jobs and conditions on host teardown",
	          should_cancel_active_jobs_and_conditions_on_host_teardown);
	tests.add("Should reject excessive ui_input step counts", should_reject_excessive_ui_input_step_counts);
}
