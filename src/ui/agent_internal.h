// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Internal to ui: what the agent host (ui/agent.h) keeps - the calls waiting, the conditions watched, the
// jobs, the copies of the program running, what the session has exercised, and the thread that ticks it while
// anything waits - and the helpers its sources share.

#pragma once

#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/menu.h"

#include <condition_variable>

namespace ui::agent_detail
{
	// A selection, a command's effect and a layout reach what the window reports on its next frame: what a tool reads
	// back once nothing is waiting for one.
	constexpr double caught_up_quiet_s = 0.05;
	constexpr double caught_up_timeout_s = 5.0;

	// A host-owned asynchronous operation (such as ui_input playback), destroyed once done or when the host tears down.
	struct active_operation
	{
		virtual ~active_operation() = default;
		virtual bool is_done() const = 0;
	};

	// A dialog listed for the agent: the application's, libdesktop's drawn one, or a prompt the system shows, which is
	// answered through the platform by its buttons alone.
	struct listed_dialog
	{
		agent_dialog dialog;
		agent_form form;
		uintptr_t system_prompt = 0;
	};

	// What is in front of the window: the dialog that waits on an answer, and the open menu with how deep it is open.
	struct modal_state
	{
		frame_id dialog = 0;
		const void* menu = nullptr;
		size_t levels = 0;

		bool operator==(const modal_state&) const = default;
	};

	// What text reads as in an id: its first line, without its mnemonic marker, its runs of space made one, and short.
	// An icon font's glyphs - the private use area - and control characters read as nothing.
	std::string short_label(std::string_view text);
	// A control's text as it reads: its mnemonic marker taken out.
	std::string plain_label(std::string_view text);
	// What an element is, by its type's name, for one that says nothing of itself: "photo_control".
	std::string type_label(const element& e);
	std::string join(const std::vector<std::string>& parts, std::string_view separator);
	// The wait_s property every tool that can take long has.
	extern const std::string_view wait_property;

	// Transfers ownership of an active operation to the host and prunes completed ones.
	void own_operation(agent_host& host, std::unique_ptr<active_operation> operation);
	void prune_operations(agent_host& host);

	// Dialog, menu and modal-state queries shared by the window tools and input playback.
	std::vector<agent_dialog> showing(const agent_host& host, bool visible_only = true);
	std::optional<agent_dialog> front_dialog(const agent_host& host);
	std::vector<listed_dialog> dialogs_and_prompts(const agent_host& host);
	std::vector<std::string> work_shown(const agent_host& host);
	bool dialog_awaits_answer(const agent_host& host);
	void write_dialogs(core::json::writer& json, const std::vector<listed_dialog>& dialogs);
	std::string dialogs_text(const std::vector<listed_dialog>& dialogs);
	const menu_session* open_menu();
	modal_state modal_now(const agent_host& host);
	bool opened_since(const agent_host& host, const modal_state& before);

	// Synthetic input to a frame by id: found again for each event, taking nothing once the frame has gone.
	bool send_pointer(frame_id id, platform::pointer_action action, platform::pointer_button button, core::pointi loc,
	                  platform::key_state keys = {});
	bool send_wheel(frame_id id, core::pointi loc, int delta, platform::key_state keys = {});
	bool send_context_menu(frame_id id, core::pointi loc);
	bool send_key(frame_id id, platform::key key, platform::key_state keys = {});
	bool send_text(frame_id id, std::string_view utf8);
	bool send_key_down(frame_id id, platform::key key, platform::key_state keys = {});
	bool send_key_up(frame_id id, platform::key key, platform::key_state keys = {});
	bool send_click(frame_id frame, core::pointi at, platform::pointer_button button, platform::key_state keys);

	// ui_input: steps of input acted out in the window.
	void add_input_tool(agent_host& host);
}

struct ui::agent_host::state
{
	struct waiter
	{
		core::mcp::call_ptr call;
		agent_job_ptr job;
		double deadline = 0.0;
		bool interruptible = false;
		std::string last_message;
		double last_fraction = -2.0;
	};

	struct condition
	{
		std::function<bool()> ready;
		std::function<void(bool)> then;
		double quiet_seconds = 0.0;
		double since = -1.0;
		double deadline = 0.0;
	};

	// What the session has exercised: how often each command has run and each menu opened, by the command's name; the
	// targets listed, and how often each has been used - by ui_act or menu_respond, or by any input that reached it.
	struct usage_record
	{
		bool tracking = false;
		std::map<std::string, int, std::less<>> runs;
		std::map<std::string, int, std::less<>> menus;
		// Each id listed, with its scope and kind.
		std::map<std::string, std::pair<std::string, std::string>, std::less<>> listed;
		std::map<std::string, int, std::less<>> used;
		// The id the latest listing gave each control, and each button of a toolbar by its command, which is compared,
		// never followed.
		std::map<std::pair<element_id, const command*>, std::string> ids;
		// Controls used that no listing named, by what they are and say.
		std::map<std::string, int, std::less<>> used_unlisted;
	};

	std::vector<waiter> waiters;
	std::vector<condition> conditions;

	std::map<std::string, agent_job_ptr, std::less<>> jobs;
	uint64_t next_job = 1;
	mutable std::mutex jobs_mutex;

	// Each tool offered, with its input schema; and the tier of every tool added, withheld or not, for help.
	std::map<std::string, std::string, std::less<>> schemas;
	std::map<std::string, agent_tier, std::less<>> tiers;
	// Each copy of the program a job runs, kept until its job is done: its callbacks end with it.
	std::vector<std::pair<agent_job_ptr, std::shared_ptr<platform::child_process>>> children;
	// Host-owned async operations (such as ui_input playback), cleared once done or on host teardown.
	std::vector<std::unique_ptr<agent_detail::active_operation>> operations;
	// The -tool: call the command line asked for.
	std::string tool;
	std::vector<std::string> tool_arguments;

	bool started = false;
	bool observing_log = false;
	usage_record usage;

	// Posts a tick to the UI thread while anything waits, as often as a frame is drawn.
	std::thread ticker;
	std::mutex tick_mutex;
	std::condition_variable tick_wake;
	bool stopping = false;
	std::atomic_bool waiting = false;
	std::atomic_bool tick_posted = false;
};

struct ui::agent_detail::host_access
{
	static agent_host::state& state(agent_host& host) noexcept { return *host._state; }
	static const agent_host::state& state(const agent_host& host) noexcept { return *host._state; }
};
