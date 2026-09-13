// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The agent mode an application adopts in a few lines: a Model Context Protocol session (-mcp) and one tool
// called from the command line (-tool:), what the session may do (-mcp-allow) and where its window is (-mcp-ui), the
// jobs long work runs as and the calls that wait on them, and the tools any window answers - status, help, waiting,
// diagnostics, the log, what the window shows, its controls and their input, dialogs, menus, commands, coverage and
// screenshots. The application offers its own tools beside them through the same host, and answers what the host
// asks of it through agent_app. docs/mcp.md owns the session.

#pragma once

#include "libdesktop/core/mcp.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/frame.h"
#include "libdesktop/ui/menu_bar.h"

namespace ui
{
	namespace agent_detail
	{
		struct host_access;
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// What a session is started with
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// Where a session's window is: made when a tool first needs it, where the application can wait until then, and kept
	// where nobody sees it; made at once where nobody sees it; or made at once on the desktop.
	enum class agent_presence
	{
		none,
		offscreen,
		visible,
	};

	// What a tool or a command needs of the session beyond reading: changing files, pictures of the window and of the
	// user's own, the network, the developer's tools, or opening another program on the user's desktop - or nothing it
	// may be given, as a command that ends the session.
	enum class agent_tier
	{
		read,
		write,
		capture,
		network,
		dev,
		launch,
		refused,
	};

	// A tier as -mcp-allow names it: empty for read.
	std::string_view agent_tier_name(agent_tier tier);

	// What a session may do beyond reading: each the user's to grant, in the client's configuration.
	struct agent_allow
	{
		bool write = false;
		bool capture = false;
		bool network = false;
		bool dev = false;
		bool launch = false;

		// Never one that is refused.
		bool allows(agent_tier tier) const;
	};

	struct agent_options
	{
		agent_presence presence = agent_presence::none;
		agent_allow allow;
		// What -mcp-ui and -mcp-allow said that was not understood, which status reports.
		std::vector<std::string> problems;
	};

	// -mcp-ui's value and -mcp-allow's comma-separated tiers. What is not understood is reported, not guessed at.
	agent_options parse_agent_options(std::string_view ui, std::string_view allow);

	// What a command line asks of the agent mode: -mcp, -mcp-ui:<presence>, -mcp-allow:<tiers>, and -tool:<name>
	// followed by its name=value arguments. A switch starts with - or --, or with / where paths are Windows'; its name is
	// matched without regard to case.
	struct agent_command_line
	{
		bool session = false;
		std::string ui;
		std::string allow;
		std::string tool;
		std::vector<std::string> tool_arguments;

		// One part of a command line - a switch, or after -tool: a name=value - and whether it was the agent mode's.
		bool read(std::string_view part);
		// Every part of a whole command line, quotes taken off; what is not the agent mode's is passed over.
		void parse(std::string_view command_line);
		bool wanted() const { return session || !tool.empty(); }
		// The session's options. A -tool: call may do all it was asked to do: the tool it names.
		agent_options options() const;
	};

	// name=value pairs as a tool's JSON arguments, each value read as the input schema types it: a number, true or
	// false, a list split at commas, an object as JSON, or text. Why not, where a pair cannot be read.
	std::string tool_arguments_json(std::string_view input_schema, const std::vector<std::string>& pairs,
	                                std::string& error);

	// ctrl+, shift+ and alt+, in any order, before a letter, a digit, a key's name or the character a key types: enter,
	// escape, space, tab, backspace, delete, insert, left, right, up, down, home, end, page-up, page-down, apps, f1 to
	// f12; the punctuation - comma, period, slash, semicolon, quote, left-bracket, right-bracket, backslash, grave, minus
	// and equals (or plus) - or , . / ; ' [ ] \ ` - and =, and a character Shift types, ? or !, with Shift; ctrl, shift
	// and alt alone; pause, caps-lock, num-lock and scroll-lock; and the keypad's numpad0 to numpad9, add, subtract,
	// multiply, divide and decimal. False for what is no key.
	bool parse_key_chord(std::string_view chord, platform::key& key, platform::key_state& keys);
	// The key that types a character on a US keyboard - a letter, a digit, punctuation, a space, Enter for a new line,
	// Tab - and whether Shift is held for it; false for a character no key types.
	bool key_for_character(char32_t c, platform::key& key, bool& shift);

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Long work
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// Long work - a render, a test run, a command that can open a dialog - runs as a job, which the call that started it
	// waits for. Every member is safe from any thread.
	class agent_job
	{
	public:
		agent_job(std::string id, std::string tool);

		const std::string& id() const { return _id; }
		const std::string& tool() const { return _tool; }

		// How far it has got, from 0 to 1, or below 0 for work of unknown size; and what it is doing.
		void progress(double fraction, std::string_view message);
		// A line of what it reports, the latest of which a call still waiting is shown.
		void output(std::string_view line);
		// Its answer. Only the first counts.
		void complete(core::mcp::tool_result result);
		// How to stop it; it completes itself once stopped. Run on the UI thread.
		void on_cancel(core::move_only_function<void()> cancel);
		void cancel();

		bool is_done() const;
		core::mcp::tool_result result() const;
		double fraction() const;
		std::string message() const;
		// The last lines it reported, joined.
		std::string recent_output(size_t lines) const;
		// The whole of what it reported, up to a bound.
		std::string all_output() const;
		double seconds() const;

	private:
		std::string _id;
		std::string _tool;
		double _started = 0.0;
		mutable std::mutex _mutex;
		core::move_only_function<void()> _cancel;
		double _fraction = -1.0;
		std::string _message;
		std::deque<std::string> _lines;
		size_t _output_bytes = 0;
		bool _done = false;
		bool _cancelled = false;
		core::mcp::tool_result _result;
	};

	using agent_job_ptr = std::shared_ptr<agent_job>;

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// What the window offers
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// A command the session may run - what the window's menus, toolbars and keys run - by a name that stays the same
	// from run to run, with what it needs of the session and why. Every member has its default, so an application
	// names only those it sets.
	struct agent_command
	{
		std::string name{};
		command_ptr command{};
		agent_tier need = agent_tier::read;
		// Why it needs that tier - "changes files" - or why it is refused.
		std::string why{};
		// Refused to the agent, but left to the user who watches a visible session: the window's own Close.
		bool user_may_run = false;
		// Hidden with the row whose menu holds it, however visible it is itself, as agent_commands_of finds it. The
		// session lists and runs neither such a command nor one that is not visible, as the menus show neither.
		bool in_hidden_menu = false;
	};

	// A menu row's text as a command's name, for a command with no id: its words in lower case, joined by _, without the
	// letter it marks, which the & before a letter does anywhere in a word - "Save &As..." is save_as, and "E&xit" exit.
	std::string agent_command_name(std::string_view menu_text);
	// The commands of menus: each row, and each button of a row, by its id - or, where it has none, by its text, a
	// submenu's rows after the name of the row that opens it (file_open) - and a name already taken followed by its
	// place; what a hidden row's menu holds is in_hidden_menu. For an application whose menu is a button's rather than
	// a menu bar's.
	std::vector<agent_command> agent_commands_of(const std::vector<command_ptr>& menus);
	// The commands of a set: each command added to it by its id, then the rows of its menus as they stand, named as the
	// overload above names them.
	std::vector<agent_command> agent_commands_of(const command_set& commands);

	// A dialog showing now: one of libdesktop's drawn dialogs (shown_dialogs), or one of the application's own, which
	// it lists through agent_app::agent_dialogs. A prompt the system puts up itself is the platform's
	// (platform::system_prompts), which the host lists last, as the one in front.
	struct agent_dialog
	{
		// Its window, whose host's elements (frame::listener) hold its text and controls, in the order Tab visits them.
		frame_id frame = 0;
		// Read before what its elements say: its title, and its message where no element shows it as text.
		std::string title{};
		std::string message{};
		// Shows work under way - "Saving photo.avif..." - which is waited out rather than answered.
		bool shows_work = false;
		// Cancels it as Escape does, a dialog showing work stopping the work; empty closes its frame, cancelled.
		std::function<void()> cancel{};
	};

	// What the walk makes of an element of the application's own type, which it cannot tell from libdesktop's: the text
	// it shows, the label it gives what it holds, the command it runs, its parts, or the rows of its list.
	struct agent_element
	{
		// A title names a dialog where it comes first; text is read, and names a field after it where it is short.
		std::string title{};
		std::string text{};
		// The label of the fields and check boxes it holds.
		std::string label{};
		// The command it runs, where it is a link to one.
		command_ptr command{};
		// Where a press or a key acts on it, each in content coordinates, as its bounds are: an element with parts is
		// listed as them and not walked into, and one whose list is empty as an area, only pointed into - a picture,
		// a chart.
		std::optional<std::vector<core::recti>> parts{};

		// A row of a list a search fills, chosen as a click chooses it.
		struct row
		{
			std::string text{};
			bool selected = false;
			std::function<void()> choose{};
		};

		std::vector<row> rows{};
	};

	// A control a call works after it has read the window, by ids: found again as the call reaches it, since what the
	// call does first - typing in one field, ticking a box, moving the pointer - can take the controls after it away.
	struct agent_control
	{
		uint32_t input = 0;
		element_id id = 0;

		// c, where a window holds it; nothing where none does.
		static agent_control of(const control& c);
		// The control while it is there and is a T; null otherwise.
		template <class T> T* find() const { return ui::control_cast<T>(find_control()); }

	private:
		control* find_control() const;
	};

	// Something a user can work: a control, a toolbar's button, a tab, a link or another part of what is drawn, an area
	// only pointed into, the content itself, or a row of the open menu. Its id is where it is, what it is and what it
	// says, numbered where several say the same: "status/button/Rotate clockwise", "menu/item/Sort by > Name".
	struct agent_target
	{
		std::string id{};
		// Where it is - its region, "dialog" or "menu" - and what it is: button, check, radio, edit, slider, date,
		// choice, tab, progress, link, part, area, content, control or item.
		std::string scope{};
		std::string kind{};
		std::string label{};
		bool enabled = true;
		std::optional<bool> checked{};
		std::optional<std::string> value{};
		std::string why_disabled{};
		// The frame its input goes to, and where that frame draws it, in its client pixels.
		frame_id frame = 0;
		core::recti bounds{};
		// Where its frame shows what scrolls, and how to scroll it into view; empty and null where it is always shown.
		core::recti visible{};
		std::function<void(core::recti)> reveal{};
		// Gives it the keyboard before a key is pressed, as Tab takes it there; empty for a control, which takes it
		// itself, or where its frame does.
		std::function<void()> focus{};
		command_ptr command{};
		// What working it needs of the session beyond reading where no command says - a link in text, which opens in
		// another program, needs launch - and why.
		agent_tier need = agent_tier::read;
		std::string why_needs{};
		agent_control control{};
		// A menu's row: whether it opens a submenu, and the rows it is in from the first level down, itself last.
		bool submenu = false;
		std::vector<std::string> path{};
	};

	// A part of a window ui_controls walks: its scope, the first part of each id in it - "title", "panel" - the frame
	// that draws it, how that frame scrolls it, and how the keyboard is taken to a part of it.
	struct agent_region
	{
		std::string scope{};
		frame_id frame = 0;
		core::recti visible{};
		std::function<void(core::recti)> reveal{};
		// Gives the keyboard to a part of what it holds - an element, and which of its parts - before a key is pressed
		// there; empty where its frame takes the keyboard for what is not a control.
		std::function<void(element& element, int part, core::recti bounds)> focus{};
	};

	class agent_host;

	// Where the targets of a window are collected, in the order Tab visits them.
	class agent_walk
	{
	public:
		agent_walk(const agent_host& host, std::vector<agent_target>& out);

		// What a tree of elements offers: its controls, the parts that act, and what is only pointed into, as one area;
		// disabled ones too, said to be.
		void elements(const agent_region& region, element& root, core::pointi offset);
		// Everything a frame host draws, as visit_elements gives it.
		void host(const agent_region& region, frame_host& host);
		// A drawn control, called label where it says nothing of itself: a box by its purpose, as "address".
		void control(const agent_region& region, ui::control& c, std::string_view label = {});
		// One the application names itself: the view's own content, a logo. Its scope, frame and scrolling are the
		// region's.
		void target(const agent_region& region, agent_target t);

	private:
		void walk_element(const agent_region& region, element& e, core::pointi offset, bool enabled,
		                  const std::string& label);
		void add_control(const agent_region& region, ui::control& c, bool enabled, const std::string& label);
		// A part of an element, which the region's focus takes the keyboard to.
		void add(const agent_region& region, agent_target t, element* element, int part);
		std::string part_label(const element& e, core::recti bounds, core::pointi offset, command_ptr& command) const;

		const agent_host& _host;
		std::vector<agent_target>& _out;
		// The text read last, which names the field after it.
		std::string _read_before;
	};

	// What a dialog or a panel shows and the controls an answer works, read from its elements as the walk reads them:
	// its titles and text, its buttons, its check boxes and radio buttons, its fields - each named by its own label,
	// or else by what is read just before it - and the rows of a list a search fills.
	struct agent_form
	{
		struct button_part
		{
			agent_control control;
			std::string text;
			bool is_default = false;
			bool enabled = true;
		};

		struct check_part
		{
			agent_control control;
			std::string text;
			bool checked = false;
			bool radio = false;
			bool enabled = true;
		};

		// A field is typed into, holds a date, or chooses one of a list.
		struct field_part
		{
			enum class kind
			{
				text,
				date,
				choice
			};

			agent_control control;
			kind type = kind::text;
			std::string label;
			std::string text;
			// What a choice offers.
			std::vector<std::string> choices;
			bool enabled = true;
		};

		std::vector<std::string> titles;
		std::vector<std::string> texts;
		std::vector<button_part> buttons;
		std::vector<check_part> checks;
		std::vector<field_part> fields;
		std::vector<agent_element::row> rows;

		// Its check boxes and fields, into an open object; and as lines of text.
		void write_checks_and_fields(core::json::writer& json) const;
		std::string checks_and_fields_text() const;
	};

	// The fields and check boxes an answer names, found and checked before anything is touched, so a wrong name
	// changes nothing.
	struct agent_form_answer
	{
		// How ready a field an answer names must be: there and taking input, as one about to be typed into; there,
		// enabled or not, where a check box set by the same answer can still enable it; or not there yet, where such a
		// check box can still show it.
		enum class field_need
		{
			enabled,
			present,
			may_appear,
		};

		std::vector<std::pair<agent_form::field_part, std::string>> fills;
		std::vector<std::pair<agent_form::check_part, bool>> ticks;

		// fields and checks: objects of a field's label or a check box's text to its value.
		void find_fields(const agent_form& form, const core::mcp::value& fields, field_need need,
		                 std::vector<std::string>& problems);
		void find_checks(const agent_form& form, const core::mcp::value& checks, std::vector<std::string>& problems);
		// Whether setting the check boxes changes any.
		bool changes_checks() const;
		// As clicks set them, and as typing or choosing a date fills them: each owner hears of each change.
		void tick() const;
		void fill() const;
	};

	// The object a call's argument holds, where it names anything.
	const core::mcp::value* agent_named_values(const core::mcp::value& arguments, std::string_view name);

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// What the host asks of the application
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// Each has an answer for an application with nothing more to say but the window and its host, which ui::shell
	// answers for its own.
	class agent_app
	{
	public:
		virtual ~agent_app() = default;

		// The server's name and version, and guidance for the model on the application as a whole; the application's
		// name alone by default.
		virtual core::mcp::server_info agent_info();
		// The main window, and the host that draws it; no_frame() and null while there is none.
		virtual window_frame& agent_window() = 0;
		virtual frame_host* agent_window_host() = 0;
		// Makes the window for a session started without one, when a tool first needs it: false, with why, where it
		// cannot be. By default the window init made is the one there is.
		virtual bool make_agent_window(std::string& why);
		// help's topics beside the overview and the tiers, each a name and its text, asked for again as one is read; one
		// named overview or tiers takes that topic's place.
		virtual std::vector<std::pair<std::string, std::string>> agent_help() { return {}; }
		// The commands command_list names and command_run runs; none by default.
		virtual std::vector<agent_command> agent_commands() { return {}; }
		// Runs a command as its menu row would, once the session has allowed it.
		virtual command_result agent_run(const agent_command& c);
		// Opens a command's menu where no button the walk finds shows it: by default in the middle of the window.
		virtual void agent_open_menu(const command_ptr& c);
		// What is busy - loading, saving, working something out - which wait_until_idle waits out and a screenshot
		// waits for; empty once it has settled.
		virtual std::vector<std::string> agent_busy() { return {}; }
		// Whether the window has caught up with what was just done - nothing waiting to be laid out or drawn - which a
		// tool that acts waits for before it reads back.
		virtual bool agent_caught_up() { return true; }
		// Brings what the window shows up to date before it is read: its commands' states.
		virtual void agent_update() {}
		// More of what status says, into its open object, and a phrase for its summary: "index ready, 3 items".
		virtual std::string agent_status(core::json::writer& /*json*/) { return {}; }
		// More of what status says of the window, into its open object, once there is one.
		virtual void agent_window_status(core::json::writer& /*json*/) {}
		// What the window shows - its view, what is selected - into an open object, naming the first `listed` of what
		// it lists; and the same as text. ui_state, command_run and the tools that act answer with it.
		virtual std::string agent_view(core::json::writer& /*json*/, size_t /*listed*/) { return {}; }
		// diagnostics' facts beside the version, the system and memory, and its counters beside the renderer's.
		virtual std::vector<std::pair<std::string, std::string>> agent_facts() { return {}; }
		virtual std::vector<std::pair<std::string, int64_t>> agent_counters() { return {}; }
		// The targets ui_controls lists before the dialog in front and the open menu: by default everything the
		// window's host draws, in the scope "window".
		virtual void agent_targets(agent_walk& walk);
		// What the walk makes of an element of the application's own type: false to leave it to the walk.
		virtual bool agent_describe(const element& /*e*/, agent_element& /*description*/) { return false; }
		// The application's own dialogs showing now, oldest first.
		virtual std::vector<agent_dialog> agent_dialogs() { return {}; }
		// The file types a screenshot may be saved as beside PNG, by extension - ".jpg" - and a picture as one of their
		// files' bytes: empty where it cannot be.
		virtual std::vector<std::string> agent_image_types() { return {}; }
		virtual std::vector<uint8_t> agent_encode(const core::const_surface_ptr& /*image*/,
		                                          std::string_view /*extension*/)
		{
			return {};
		}
	};

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// The host
	///////////////////////////////////////////////////////////////////////////////////////////////////

	// Serves the tools to one client - in a session, or once from the command line - for an application that outlives
	// it. Made with the generic tools, which a tool the application adds of the same name replaces. On the UI thread
	// but where it says otherwise.
	class agent_host
	{
	public:
		// How long a call waits for its job before answering with how far it has got, unless it asks for longer.
		static constexpr double default_wait_seconds = 50.0;
		static constexpr double longest_wait_seconds = 600.0;

		// console: a -tool: call, run once, rather than a session.
		agent_host(agent_app& app, agent_options options, bool console);
		~agent_host();
		agent_host(const agent_host&) = delete;
		agent_host& operator=(const agent_host&) = delete;

		// The host a command line asks for, which remembers a -tool: call for run_tool_once: null where it asks for none.
		static std::unique_ptr<agent_host> from_command_line(agent_app& app, std::string_view command_line);

		const core::mcp::server_ptr& server() const { return _server; }
		const agent_options& options() const { return _options; }
		// A -tool: call, run once in the console, rather than a session.
		bool is_console() const { return _console; }
		agent_app& app() const { return _app; }
		// Queues what runs only while the host is there, so a task may refer to it.
		const platform::ui_scope& scope() const { return _scope; }

		// Offers the tool where the session's tiers allow it, and otherwise says what would; a tool that needs the
		// window makes it first. One named as a tool offered already takes its place.
		void add(core::mcp::tool tool, agent_tier tier, bool needs_window);
		void remove(std::string_view name);
		// The tools withheld, each with what would let it in.
		const std::vector<std::pair<std::string, std::string>>& withheld() const { return _withheld; }
		// A tool's input schema, as -tool: types its arguments by; empty for one the session withholds.
		std::string input_schema(std::string_view tool) const;

		// Once the application has made its window, or has none to make yet: from then on each command run is counted,
		// and the tiers hold however a command is reached - a key, a button, a menu row. ui::shell calls it.
		void started();

		// The window and whatever the application makes with it, made when a tool first needs it. False, with why,
		// where it cannot be - and always in a -tool: call.
		bool ensure_window(std::string& why);
		bool has_window() const;
		// Whether a dialog or a menu holds the window, which is what input waits behind; and whether one shows that a
		// client can answer - work that holds the window with a dialog that only shows it under way is not one.
		bool modal_ui_open() const;
		bool answerable_ui_open() const;
		// What is busy: the application's own, the dialogs showing work, and a prompt the system shows.
		std::vector<std::string> busy() const;
		bool settled() const { return busy().empty(); }

		agent_job_ptr start_job(std::string_view tool);
		agent_job_ptr find_job(std::string_view id) const;
		std::vector<agent_job_ptr> jobs() const;
		// Answers the call with the job's result once it is done; sooner where the wait passes - with how far it has
		// got, and the job to wait on - or, where interruptible, where a dialog shows or a menu opens.
		void wait(const core::mcp::call_ptr& call, const agent_job_ptr& job, double wait_s, bool interruptible);
		// The wait a call asked for, in seconds: its wait_s, bounded, or the default.
		static double wait_seconds(const core::mcp::call& call);
		// Runs then once ready has held for quiet_seconds, with true, or once timeout_seconds pass, with false.
		void when(std::function<bool()> ready, double quiet_seconds, double timeout_seconds,
		          std::function<void(bool ready)> then);
		// Answers the call, as a job of the tool's, once ready has held for quiet_seconds or once timeout_seconds pass,
		// with what answer makes of whether it held; and sooner, where interruptible, if a dialog or menu opens - the
		// job then goes on, for job_wait.
		void answer_when(const core::mcp::call_ptr& call, std::string_view tool, std::function<bool()> ready,
		                 double quiet_seconds, double timeout_seconds, bool interruptible,
		                 std::function<core::mcp::tool_result(bool ready)> answer);
		// Runs a copy of this program with these arguments as the call's job, for work that must not share the
		// session's process: what it writes to stderr is the job's output, a line with a percentage in it its progress,
		// and read_line hears each line of its stdout. Once it exits, answer makes the result of its exit code and what
		// it wrote to stdout.
		void run_child(
			const core::mcp::call_ptr& call, std::string_view tool, std::vector<std::string> arguments,
			std::function<core::mcp::tool_result(int exit_code, const std::string& out, const agent_job& job)> answer,
			std::function<void(std::string_view line, agent_job& job)> read_line = {});

		// Answers the waiting calls and the conditions that have held; the host ticks itself while any wait.
		void tick();

		// A mark in the log, and the lines written since one: what a session keeps of the log for its client.
		uint64_t log_mark() const;
		std::vector<std::string> log_since(uint64_t mark, size_t most) const;

		// The dialogs showing, oldest first and a prompt the system shows last: each one's title, text, buttons, check
		// boxes, fields and rows, as a JSON array and as text.
		std::string dialogs_json() const;
		std::string dialogs_text() const;
		// The open menu: each level's rows - text, keys, and whether each is enabled, checked and opens a submenu - as a
		// JSON object, or null where none is; and as text, empty where none is.
		std::string menu_json() const;
		std::string menu_text() const;
		// What the window shows, as the application describes it: a JSON object and its text.
		std::string view_json(size_t listed) const;
		std::string view_text(size_t listed) const;
		// The form a tree of elements shows: a dialog's, a panel's.
		agent_form read_form(std::span<element* const> roots) const;

		// The commands as the application gives them but for those the menus do not show - one that is not visible,
		// one in a hidden row's menu - and the one of a name or behind a command among them.
		std::vector<agent_command> commands() const;
		std::optional<agent_command> find_command(std::string_view name) const;
		std::optional<agent_command> find_command(const command_ptr& command) const;
		// Why the session does not run a command; empty where it does. One the application does not name runs.
		std::string command_refusal(const agent_command& c) const;
		std::string command_refusal(const command_ptr& command) const;
		// Why the session does not work a target: what its command needs, or it needs itself, beyond what it may do.
		std::string target_refusal(const agent_target& t) const;
		// Refuses the call, saying why, where a dialog or a menu holds the window and input waits behind it.
		bool refused_while_modal(const core::mcp::call_ptr& call) const;
		// Opens a command's menu as a press on its button does, beside the button where the window shows one; the
		// menu's loop runs inside the call. False where the command has no menu.
		bool open_command_menu(const command_ptr& command);
		// Everything the window offers now, in the order Tab visits it, the dialog in front and the open menu last;
		// each one listed is remembered, for coverage.
		std::vector<agent_target> targets() const;

		// Calls the tool once, without a session, and prints its result: its structured content as JSON on stdout
		// where it has some, otherwise its text, and what it reports on the way on stderr. The exit code: 0 for a
		// result, 1 for an error, 2 for a call that could not be made. Without a name, the call the command line asked
		// for.
		int run_tool_once();
		int run_tool_once(std::string_view name, const std::vector<std::string>& pairs);

	private:
		friend class agent_walk;
		friend struct agent_detail::host_access;
		struct state;

		void add_session_tools();
		void add_window_tools();

		agent_app& _app;
		agent_options _options;
		bool _console = false;
		core::mcp::server_ptr _server;
		std::vector<std::pair<std::string, std::string>> _withheld;
		std::unique_ptr<state> _state;
		// What the host queues for later, and hands the application's commands, does nothing once it has gone.
		platform::ui_scope _scope;
	};

	using agent_host_ptr = std::unique_ptr<agent_host>;

	// What platform::app::agent_server answers: the host's server for a session, and null for none or a -tool: call.
	core::mcp::server_ptr agent_server(const agent_host_ptr& host);
}
