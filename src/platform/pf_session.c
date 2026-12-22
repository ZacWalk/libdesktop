// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the agent's session, which the platform serves so that every application serves agent mode with no code of
// its own. pf_begin reads the command line - -mcp, -mcp-ui:, -mcp-allow:, -tool: - before the application starts, so
// the windows it opens are kept out of sight unless the session says otherwise. The session itself is ui's
// (ui/agent.h): the platform fills its host table - the clock, the windows, input through each window's ui, screenshots
// from the layers the platform keeps, the loop's pump - carries its lines through the transport (pf_agent.c) and ticks
// it after each pass.

#include "pf_internal.h"

#include <string.h>

bool pf_session_wanted(void)
{
	ui_agent_command_line_parse(pf.args, &pf.command_line);
	pf.session_wanted = ui_agent_command_line_wanted(&pf.command_line);
	pf.session_tool = pf.command_line.tool.len != 0;
	return pf.session_wanted;
}

static ui_agent* session_get(void)
{
	return (ui_agent*)sys_atomic_load_uptr(&pf.session);
}

bool pf_session_active(void)
{
	return session_get() != NULL;
}

bool pf_session_offscreen(void)
{
	return session_get() != NULL && pf.session_presence != UI_AGENT_PRESENCE_VISIBLE;
}

/* ---- What the session asks of the platform ----------------------------------------------------------------------- */

static uint64_t host_now_ms(void* ctx)
{
	(void)ctx;
	return pf_now_ms();
}

static uint32_t window_kind(const pf_window* w)
{
	if (w->ui == NULL)
	{
		return UI_AGENT_WINDOW_OTHER;
	}
	return w->kind == PF_WINDOW_PRESENTATION ? (uint32_t)UI_AGENT_WINDOW_PRESENTATION : (uint32_t)UI_AGENT_WINDOW_APP;
}

static size_t host_windows(void* ctx, ui_agent_window_info_slice out)
{
	(void)ctx;
	size_t count = 0;
	size_t title_used = 0;
	for (uint32_t n = 0; count < out.len; ++n)
	{
		pf_window* w = pf_window_at(n);
		if (w == NULL)
		{
			break;
		}
		if (w->kind == PF_WINDOW_POPUP || w->closing || w->native == NULL)
		{
			continue;
		}
		pf_native_state state;
		memset(&state, 0, sizeof state);
		pf_native_get(w->native, &state);
		ui_agent_window_info* info = &out.p[count++];
		memset(info, 0, sizeof *info);
		info->key = w->key;
		info->ui = w->ui;
		info->kind = window_kind(w);
		/* A window a session keeps out of sight is visible to it all the same: it is drawn, and can be captured. */
		if (w->shown && (state.visible || (w->flags & PF_WINDOW_OFFSCREEN) != 0))
		{
			info->flags |= UI_AGENT_WINDOW_VISIBLE;
		}
		if (state.minimised)
		{
			info->flags |= UI_AGENT_WINDOW_MINIMISED;
		}
		if (state.maximised)
		{
			info->flags |= UI_AGENT_WINDOW_MAXIMISED;
		}
		info->size = w->client;
		info->bounds = state.bounds;
		/* The titles last until the next call: copied into one buffer of the session's, each after the last. */
		const size_t len = w->title_len;
		if (len <= sizeof pf.session_title - title_used)
		{
			if (len != 0)
			{
				memcpy(pf.session_title + title_used, w->title, len);
			}
			info->title = dd_string_make(pf.session_title + title_used, len);
			title_used += len;
		}
	}
	return count;
}

static pf_window* session_window(uint64_t key)
{
	pf_window* w = pf_window_find(key);
	return w != NULL && !w->closing && w->native != NULL ? w : NULL;
}

static dd_status host_input(void* ctx, uint64_t window, const ui_input* input, bool* handled)
{
	(void)ctx;
	*handled = false;
	pf_window* w = session_window(window);
	if (w == NULL || w->ui == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (input == NULL || input->kind < UI_IN_POINTER_MOVE || input->kind > UI_IN_MOVED)
	{
		return DD_INVALID_ARGUMENT;
	}
	/* The pointer's and the keyboard's state follow the window the input is on: the window itself, or the popup it
	   names. */
	pf_window* surface = input->surface == 0 ? w : pf_popup_find(w, input->surface);
	if (surface == NULL)
	{
		return DD_NOT_FOUND;
	}
	/* Whatever the session sends is the agent's: the window holds the commands it runs to the session's tiers by it. */
	ui_input agent_input = *input;
	agent_input.via = (uint16_t)UI_VIA_AGENT;
	pf_track_input(surface, &agent_input);
	pf_busy_enter();
	*handled = ui_window_input(w->ui, &agent_input);
	pf_busy_leave();
	return DD_OK;
}

static bool host_caught_up(void* ctx)
{
	(void)ctx;
	return pf.deferred_count == 0 && !pf_mailbox_pending() && pf_windows_caught_up();
}

static dd_status host_screenshot(void* ctx, uint64_t window, dd_arena* arena, dd_image_view* out)
{
	(void)ctx;
	memset(out, 0, sizeof *out);
	pf_window* w = session_window(window);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (!w->framed || w->client.width <= 0 || w->client.height <= 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t bytes = 0;
	if (!dd_mul_size((size_t)w->client.width * 4, (size_t)w->client.height, &bytes))
	{
		return DD_TOO_LARGE;
	}
	uint8_t* pixels = (uint8_t*)dd_arena_alloc_uninit(arena, bytes, 16);
	if (pixels == NULL)
	{
		return DD_NO_MEMORY;
	}
	dd_image_slice target;
	memset(&target, 0, sizeof target);
	target.pixels = pixels;
	target.stride = (ptrdiff_t)w->client.width * 4;
	target.width = w->client.width;
	target.height = w->client.height;
	target.format = DD_PIXEL_BGRA8;
	const dd_status status = pf_window_compose_shot(w, target);
	if (status == DD_OK)
	{
		*out = dd_image_slice_view(target);
	}
	return status;
}

static dd_status host_window_command(void* ctx, uint64_t window, uint32_t command)
{
	(void)ctx;
	pf_window* w = session_window(window);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	pf_native_state state;
	memset(&state, 0, sizeof state);
	pf_native_get(w->native, &state);
	if (command == UI_AGENT_CMD_RESTORE)
	{
		if (state.minimised || state.maximised)
		{
			pf_native_command(w->native, PF_CMD_RESTORE);
		}
	}
	else if (command == UI_AGENT_CMD_MAXIMISE)
	{
		/* The platform's maximise restores a window that is maximised: one already is is left so. */
		if (!state.maximised)
		{
			pf_native_command(w->native, PF_CMD_MAXIMISE);
		}
	}
	else
	{
		return DD_INVALID_ARGUMENT;
	}
	w->native_dirty = true;
	return DD_OK;
}

static dd_status host_window_size(void* ctx, uint64_t window, ld_size client)
{
	(void)ctx;
	pf_window* w = session_window(window);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	if (client.width <= 0 || client.height <= 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_native_set_client_size(w->native, client);
	w->native_dirty = true;
	pf_window_sync_native(w);
	return DD_OK;
}

static void host_quit(void* ctx, int code)
{
	(void)ctx;
	pf_quit(code);
}

static bool host_pump(void* ctx, uint32_t timeout_ms)
{
	(void)ctx;
	if (!pf_is_running() || pf.in_pass || pf.busy != 0)
	{
		return pf_is_running() && sys_atomic_load_u32(&pf.quit_flag) == 0;
	}
	return pf_pump(timeout_ms);
}

static dd_status host_encode_png(void* ctx, const dd_image_view* image, dd_arena* arena, dd_view_u8* out)
{
	(void)ctx;
	return pf.encode_png != NULL ? pf.encode_png(image, arena, out) : DD_UNSUPPORTED;
}

static dd_string host_os(void* ctx)
{
	(void)ctx;
	return pf_system_description();
}

typedef struct facts_out
{
	txt_json_writer* json;
	ld_string_buf* text;
	ui_agent_list* list;
} facts_out;

static void fact_out(void* ctx, dd_string name, dd_string value)
{
	facts_out* f = (facts_out*)ctx;
	if (f->json != NULL)
	{
		txt_json_writer_member_text(f->json, name, value);
	}
	if (f->text != NULL)
	{
		ld_string_buf_add(f->text, name);
		ld_string_buf_add(f->text, pf_str(": "));
		ld_string_buf_add(f->text, value);
		ld_string_buf_add(f->text, pf_str("\n"));
	}
	if (f->list != NULL)
	{
		ui_agent_list_add(f->list, name);
		ui_agent_list_add(f->list, value);
	}
}

static void host_facts(void* ctx, txt_json_writer* json, ld_string_buf* text)
{
	(void)ctx;
	facts_out f;
	f.json = json;
	f.text = text;
	f.list = NULL;
	pf_native_facts(fact_out, &f);
}

static void host_system_facts(void* ctx, ui_agent_list* names_and_values)
{
	(void)ctx;
	facts_out f;
	f.json = NULL;
	f.text = NULL;
	f.list = names_and_values;
	pf_native_facts(fact_out, &f);
}

static void host_log(void* ctx, dd_string source, dd_string text)
{
	(void)ctx;
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, source, text);
}

static bool host_file_exists(void* ctx, dd_string path)
{
	(void)ctx;
	sys_file_info info;
	memset(&info, 0, sizeof info);
	return sys_path_info(path, &info, NULL) == DD_OK;
}

static dd_status host_write_file(void* ctx, dd_string path, dd_view_u8 bytes)
{
	(void)ctx;
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_ALWAYS;
	mode.share = SYS_SHARE_READ;
	sys_file file;
	memset(&file, 0, sizeof file);
	dd_status status = sys_file_open(path, mode, &file, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	size_t done = 0;
	status = bytes.len == 0 ? DD_OK : sys_file_write_at(&file, 0, bytes, &done, NULL);
	if (status == DD_OK && done != bytes.len)
	{
		status = DD_IO;
	}
	if (status == DD_OK)
	{
		status = sys_file_flush(&file, NULL);
	}
	sys_file_close(&file);
	return status;
}

static dd_status transport_write(void* ctx, dd_string message)
{
	(void)ctx;
	return pf_agent_write(message);
}

static void transport_note(void* ctx, dd_string text)
{
	(void)ctx;
	pf_agent_note(text);
}

/* ---- The session ------------------------------------------------------------------------------------------------- */

dd_status pf_session_begin(void)
{
	if (!pf.session_wanted)
	{
		return DD_OK;
	}
	ui_agent_config config;
	memset(&config, 0, sizeof config);
	ui_agent_command_line_options(&pf.command_line, &config.options);
	config.name = pf.config.name.len != 0 ? pf.config.name : pf.tables->name;
	config.console = pf.session_tool;
	config.host.now_ms = host_now_ms;
	config.host.windows = host_windows;
	config.host.input = host_input;
	config.host.caught_up = host_caught_up;
	config.host.screenshot = host_screenshot;
	config.host.window_command = host_window_command;
	config.host.window_size = host_window_size;
	config.host.quit = host_quit;
	config.host.pump = host_pump;
	config.host.encode_png = pf.encode_png != NULL ? host_encode_png : NULL;
	config.host.os = host_os;
	config.host.facts = host_facts;
	config.host.log = host_log;
	config.host.system_facts = host_system_facts;
	config.host.file_exists = host_file_exists;
	config.host.write_file = host_write_file;
	config.transport.write = transport_write;
	config.transport.note = transport_note;
	config.app = pf.config.agent;
	dd_arena_init_growable(&pf.session_scratch, pf_alloc(), PF_UI_CHUNK);
	config.scratch = &pf.session_scratch;
	ui_agent* agent = NULL;
	const dd_status status = ui_agent_create(&config, pf_alloc(), &agent);
	if (status != DD_OK)
	{
		dd_arena_free(&pf.session_scratch);
		pf_agent_note(pf_str("the agent's session could not be made"));
		pf_note("agent", "the agent's session could not be made");
		return status;
	}
	sys_atomic_store_uptr(&pf.session, (uintptr_t)agent);
	pf.session_presence = ui_agent_get_options(agent)->presence;
	/* What -mcp-ui and -mcp-allow said that was not understood is said, not guessed at. */
	const ui_agent_options* options = ui_agent_get_options(agent);
	for (uint32_t i = 0; i < options->problem_count; ++i)
	{
		pf_agent_note(ui_agent_options_problem(options, i));
	}
	return DD_OK;
}

dd_status pf_session_serve(void)
{
	ui_agent* session = session_get();
	if (session == NULL)
	{
		return DD_OK;
	}
	if (pf.session_tool)
	{
		/* One tool, called once: its result is one line on standard output, and the run ends with its code. */
		dd_status status = pf_agent_start_output();
		if (status != DD_OK)
		{
			return status;
		}
		const int code = ui_agent_run_tool(session, &pf.command_line);
		pf_quit(code);
		return DD_OK;
	}
	pf_agent agent;
	memset(&agent, 0, sizeof agent);
	agent.ctx = session;
	agent.line = ui_agent_line;
	agent.ended = ui_agent_ended;
	return pf_agent_start(&agent);
}

static void log_line(void* ctx, dd_string line)
{
	ui_agent_log_line(ctx, line);
}

void pf_session_tick(void)
{
	ui_agent* session = session_get();
	if (session == NULL)
	{
		pf.session_next_ns = 0;
		return;
	}
	pf_log_queue_take(log_line, session);
	pf_busy_enter();
	const uint32_t ms = ui_agent_tick(session);
	pf_busy_leave();
	pf.session_next_ns = ms == UINT32_MAX ? 0 : pf_now_ns() + (uint64_t)ms * UINT64_C(1000000);
}

void pf_session_end(void)
{
	ui_agent* session = (ui_agent*)sys_atomic_exchange_uptr(&pf.session, 0);
	if (session != NULL)
	{
		pf_agent_stop();
		ui_agent_destroy(session, pf_alloc());
		dd_arena_free(&pf.session_scratch);
	}
	pf.session_next_ns = 0;
	pf_log_queue_clear();
}
