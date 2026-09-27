// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the agent suite - key chords and the characters keys type, -mcp-ui and -mcp-allow with what they do not
// understand, the command line, a -tool: call's name=value arguments as JSON, and a session over a transport the test
// reads: initialize, ping, errors, tools listed and refused by tier, a window read, pressed and typed into through its
// snapshot, a command its tier refuses by every path that could run it, diagnostics, screenshots saved by type, an
// application's tool that waits on a job, one whose schema cannot be read refused, a -tool: call and one whose job is
// stopped when the loop stops, and the end of the client's input.

#include "core_tests.h"

enum
{
	ID_NAME = 1,
	ID_EDIT,
	ID_SAVE,
	ID_LAUNCH,
	CMD_SAFE = 10,
	CMD_LAUNCH,
	AGENT_LAST = 256 * 1024,
	AGENT_FILES = 4
};

static const ui_def agent_def[] = {
	{.kind = UI_COLUMN, .children = 4, .pad = 8, .gap = 6, .state = offsetof(core_view, root)},
	{.kind = UI_LABEL, .id = ID_NAME, .state = offsetof(core_view, label), .text = DD_STR("Name")},
	{.kind = UI_EDIT,
     .id = ID_EDIT,
     .width = 200,
     .state = offsetof(core_view, edit),
     .buffer = offsetof(core_view, edit_text),
     .capacity = sizeof(((core_view*)0)->edit_text)},
	{.kind = UI_BUTTON, .id = ID_SAVE, .state = offsetof(core_view, button), .text = DD_STR("&Save")},
	{.kind = UI_BUTTON,
     .id = ID_LAUNCH,
     .state = offsetof(core_view, button) + 1 * sizeof(ui_button_state),
     .text = DD_STR("&Launch"),
     .command = CMD_LAUNCH},
};

/* A session over the fixture's window, and what it wrote. */
typedef struct agent_fixture
{
	dd_test* t;
	ui_test_fixture* fx;
	core_view v;
	dd_arena scratch;
	ui_agent* agent;
	char* last;     /* the last line written, zero-ended */
	uint32_t lines; /* lines written */
	uint32_t notes;
	uint32_t quits;
	ui_agent_job_id job;
	uint32_t files;                  /* files written */
	char file_path[AGENT_FILES][64]; /* where, in turn */
	size_t file_bytes[AGENT_FILES];
	uint32_t encodes;  /* pictures the application encoded */
	uint32_t logs;     /* lines for the application's log */
	char log_last[96]; /* the last of them, zero-ended */
	uint32_t runs;     /* calls the application's tools ran */
	uint32_t pumps;    /* turns of the loop a -tool: call asked for, each refused */
	uint32_t cancels;  /* jobs told to stop */
} agent_fixture;

static uint64_t fake_now_ms(void* ctx)
{
	const agent_fixture* f = (const agent_fixture*)ctx;
	return (uint64_t)(f->fx->host.now * 1000.0);
}

static size_t fake_windows(void* ctx, ui_agent_window_info_slice out)
{
	agent_fixture* f = (agent_fixture*)ctx;
	ui_agent_window_info* info = out.p;
	if (out.len == 0)
	{
		return 0;
	}
	memset(info, 0, sizeof *info);
	info->key = 1;
	info->ui = f->fx->window.w;
	info->kind = UI_AGENT_WINDOW_APP;
	info->flags = UI_AGENT_WINDOW_VISIBLE;
	info->size = f->fx->window.size;
	info->bounds.right = f->fx->window.size.width;
	info->bounds.bottom = f->fx->window.size.height;
	info->title = dd_string_cstr("Agent test");
	return 1;
}

static dd_status fake_input(void* ctx, uint64_t window, const ui_input* input, bool* handled)
{
	agent_fixture* f = (agent_fixture*)ctx;
	if (window != 1)
	{
		return DD_NOT_FOUND;
	}
	*handled = ui_test_input(&f->fx->window, input);
	return DD_OK;
}

static bool fake_caught_up(void* ctx)
{
	(void)ctx;
	return true;
}

static dd_status fake_screenshot(void* ctx, uint64_t window, dd_arena* arena, dd_image_view* out)
{
	agent_fixture* f = (agent_fixture*)ctx;
	(void)arena;
	if (window != 1)
	{
		return DD_NOT_FOUND;
	}
	(void)ui_test_frame(&f->fx->window);
	*out = ui_test_pixels(&f->fx->window, 0);
	return DD_OK;
}

static void fake_quit(void* ctx, int code)
{
	(void)code;
	((agent_fixture*)ctx)->quits += 1;
}

static dd_status fake_write(void* ctx, dd_string message)
{
	agent_fixture* f = (agent_fixture*)ctx;
	size_t n = message.len < AGENT_LAST - 1 ? message.len : AGENT_LAST - 1;
	if (n != 0)
	{
		memcpy(f->last, message.p, n);
	}
	f->last[n] = '\0';
	f->lines += 1;
	return DD_OK;
}

static void fake_note(void* ctx, dd_string text)
{
	(void)text;
	((agent_fixture*)ctx)->notes += 1;
}

static bool fake_file_exists(void* ctx, dd_string path)
{
	(void)ctx;
	return dd_string_eq(path, dd_string_cstr("exists.png"));
}

static dd_status fake_write_file(void* ctx, dd_string path, dd_view_u8 bytes)
{
	agent_fixture* f = (agent_fixture*)ctx;
	if (f->files < AGENT_FILES)
	{
		(void)snprintf(f->file_path[f->files], sizeof f->file_path[f->files], "%.*s", (int)path.len,
		               (const char*)path.p);
		f->file_bytes[f->files] = bytes.len;
	}
	f->files += 1;
	return DD_OK;
}

static dd_string fake_os(void* ctx)
{
	(void)ctx;
	return dd_string_cstr("Test OS 1");
}

static void fake_facts(void* ctx, txt_json_writer* json, ld_string_buf* text)
{
	(void)ctx;
	txt_json_writer_member_text(json, dd_string_cstr("backend"), dd_string_cstr("test"));
	ld_string_buf_add(text, dd_string_cstr("backend: test\n"));
}

static void fake_system_facts(void* ctx, ui_agent_list* names_and_values)
{
	(void)ctx;
	ui_agent_list_add(names_and_values, dd_string_cstr("graphics"));
	ui_agent_list_add(names_and_values, dd_string_cstr("Test GPU"));
}

static void fake_log(void* ctx, dd_string source, dd_string text)
{
	agent_fixture* f = (agent_fixture*)ctx;
	(void)source;
	(void)snprintf(f->log_last, sizeof f->log_last, "%.*s", (int)text.len, (const char*)text.p);
	f->logs += 1;
}

/* The loop, which has stopped: the application is quitting. */
static bool fake_pump(void* ctx, uint32_t wait_ms)
{
	(void)wait_ms;
	((agent_fixture*)ctx)->pumps += 1;
	return false;
}

static void agent_end(agent_fixture* f)
{
	if (f->agent != NULL)
	{
		ui_agent_destroy(f->agent, f->t->alloc);
	}
	dd_arena_free(&f->scratch);
	if (f->last != NULL)
	{
		dd_free(f->t->alloc, f->last, AGENT_LAST);
	}
	ui_test_end(f->fx);
}

/* A session allowed allow (-mcp-allow's words) with app, over a window of tables (null: none), as a -tool: call where
   console says. False, with the test failed and nothing held, where it cannot be made. */
static bool agent_begin_with(dd_test* t, agent_fixture* f, const char* allow, const ui_agent_app* app, bool console,
                             const ui_app_def* tables)
{
	ui_agent_config config;
	memset(f, 0, sizeof *f);
	f->t = t;
	core_view_init(&f->v, ui_def_list_make(agent_def, 5), "agent");
	f->fx = core_begin(t, tables, &f->v.view, 400, 300);
	if (f->fx == NULL)
	{
		return false;
	}
	dd_arena_init_growable(&f->scratch, t->alloc, 256u * 1024u);
	f->last = (char*)dd_alloc(t->alloc, AGENT_LAST);
	if (!DD_EXPECT(t, f->last != NULL))
	{
		agent_end(f);
		return false;
	}
	f->last[0] = '\0';
	memset(&config, 0, sizeof config);
	ui_agent_parse_options(dd_string_cstr("offscreen"), dd_string_cstr(allow), &config.options);
	config.name = dd_string_cstr("agent-test");
	config.console = console;
	config.host.ctx = f;
	config.host.now_ms = fake_now_ms;
	config.host.windows = fake_windows;
	config.host.input = fake_input;
	config.host.caught_up = fake_caught_up;
	config.host.screenshot = fake_screenshot;
	config.host.quit = fake_quit;
	config.host.os = fake_os;
	config.host.facts = fake_facts;
	config.host.system_facts = fake_system_facts;
	config.host.log = fake_log;
	config.host.pump = fake_pump;
	config.host.file_exists = fake_file_exists;
	config.host.write_file = fake_write_file;
	config.transport.ctx = f;
	config.transport.write = fake_write;
	config.transport.note = fake_note;
	config.app = app;
	config.scratch = &f->scratch;
	config.jobs = 4;
	config.calls = 4;
	config.log_bytes = 4096;
	config.result_bytes = 16u * 1024u;
	if (!DD_EXPECT_OK(t, ui_agent_create(&config, t->alloc, &f->agent)))
	{
		f->agent = NULL;
		agent_end(f);
		return false;
	}
	return true;
}

static bool agent_begin(dd_test* t, agent_fixture* f, const char* allow, const ui_agent_app* app, bool console)
{
	return agent_begin_with(t, f, allow, app, console, NULL);
}

/* Gives the session a line, and whether it answered with one. */
static bool say(agent_fixture* f, const char* line)
{
	uint32_t before = f->lines;
	ui_agent_line(f->agent, dd_string_cstr(line));
	return f->lines != before;
}

static bool heard(const agent_fixture* f, const char* text)
{
	return strstr(f->last, text) != NULL;
}

/* ---- Keys, options and the command line ----------------------------------------------------------------------- */

static void test_key_chords(dd_test* t)
{
	uint16_t key = 0;
	uint16_t mods = 0;
	bool shift = false;
	DD_EXPECT(t, ui_agent_parse_key_chord(dd_string_cstr("ctrl+shift+O"), &key, &mods));
	DD_EXPECT_EQ_U64(t, 'O', key);
	DD_EXPECT_EQ_U64(t, UI_MOD_CTRL | UI_MOD_SHIFT, mods);
	mods = 0;
	DD_EXPECT(t, ui_agent_parse_key_chord(dd_string_cstr("enter"), &key, &mods));
	DD_EXPECT_EQ_U64(t, UI_KEY_ENTER, key);
	DD_EXPECT_EQ_U64(t, 0, mods);
	DD_EXPECT(t, ui_agent_parse_key_chord(dd_string_cstr("Alt+F4"), &key, &mods));
	DD_EXPECT_EQ_U64(t, UI_KEY_F1 + 3, key);
	DD_EXPECT_EQ_U64(t, UI_MOD_ALT, mods);
	mods = 0;
	DD_EXPECT(t, ui_agent_parse_key_chord(dd_string_cstr("page-down"), &key, &mods));
	DD_EXPECT_EQ_U64(t, UI_KEY_PAGE_DOWN, key);
	DD_EXPECT(t, ui_agent_parse_key_chord(dd_string_cstr("pgdn"), &key, &mods));
	DD_EXPECT_EQ_U64(t, UI_KEY_PAGE_DOWN, key);
	/* A character Shift types is its key with Shift. */
	mods = 0;
	DD_EXPECT(t, ui_agent_parse_key_chord(dd_string_cstr("?"), &key, &mods));
	DD_EXPECT_EQ_U64(t, UI_KEY_SLASH, key);
	DD_EXPECT_EQ_U64(t, UI_MOD_SHIFT, mods);
	mods = 0;
	DD_EXPECT(t, ui_agent_parse_key_chord(dd_string_cstr("ctrl++"), &key, &mods));
	DD_EXPECT_EQ_U64(t, UI_KEY_EQUALS, key);
	DD_EXPECT_EQ_U64(t, UI_MOD_CTRL | UI_MOD_SHIFT, mods);
	mods = 0;
	DD_EXPECT(t, !ui_agent_parse_key_chord(dd_string_cstr("hyper+x"), &key, &mods));
	DD_EXPECT(t, !ui_agent_parse_key_chord(dd_string_cstr("nonsense"), &key, &mods));
	DD_EXPECT(t, !ui_agent_parse_key_chord(dd_string_cstr(""), &key, &mods));
	DD_EXPECT(t, ui_agent_key_for_character('a', &key, &shift));
	DD_EXPECT(t, key == 'A' && !shift);
	DD_EXPECT(t, ui_agent_key_for_character('A', &key, &shift));
	DD_EXPECT(t, key == 'A' && shift);
	DD_EXPECT(t, ui_agent_key_for_character('!', &key, &shift));
	DD_EXPECT(t, key == '1' && shift);
	DD_EXPECT(t, ui_agent_key_for_character('"', &key, &shift));
	DD_EXPECT(t, key == UI_KEY_QUOTE && shift);
	DD_EXPECT(t, ui_agent_key_for_character('\n', &key, &shift));
	DD_EXPECT_EQ_U64(t, UI_KEY_ENTER, key);
	DD_EXPECT(t, !ui_agent_key_for_character(0x263A, &key, &shift));
}

static void test_options_and_command_line(dd_test* t)
{
	static const dd_string args[] = {
		DD_STR("app"),
		DD_STR("-mcp"),
		DD_STR("--MCP-UI:visible"),
		DD_STR("-mcp-allow:write"),
		DD_STR("file.txt"),
		DD_STR("--mcp-allow=capture, dev"),
	};
	static const dd_string tool_args[] = {DD_STR("app"), DD_STR("-tool:press"), DD_STR("id=3"), DD_STR("name=Save")};
	ui_agent_options o;
	ui_agent_command_line line;
	ui_agent_parse_options(dd_string_cstr(" Offscreen "), dd_string_cstr("write, capture ,bogus"), &o);
	DD_EXPECT_EQ_U64(t, UI_AGENT_PRESENCE_OFFSCREEN, o.presence);
	DD_EXPECT(t, o.allow.write && o.allow.capture && !o.allow.network && !o.allow.dev && !o.allow.launch);
	DD_EXPECT_EQ_U64(t, 1, o.problem_count);
	DD_EXPECT(t, ui_agent_options_problem(&o, 0).len != 0);
	DD_EXPECT_EQ_U64(t, 0, ui_agent_options_problem(&o, 1).len);
	ui_agent_parse_options(dd_string_cstr("sideways"), dd_string_cstr(""), &o);
	DD_EXPECT_EQ_U64(t, 1, o.problem_count);
	DD_EXPECT(t, ui_agent_allows(&o.allow, UI_AGENT_TIER_READ));
	DD_EXPECT(t, !ui_agent_allows(&o.allow, UI_AGENT_TIER_WRITE));
	o.allow.write = true;
	DD_EXPECT(t, ui_agent_allows(&o.allow, UI_AGENT_TIER_WRITE));
	DD_EXPECT(t, !ui_agent_allows(&o.allow, UI_AGENT_TIER_REFUSED));
	DD_EXPECT_STR(t, "write", ui_agent_tier_name(UI_AGENT_TIER_WRITE));
	DD_EXPECT_STR(t, "capture", ui_agent_tier_name(UI_AGENT_TIER_CAPTURE));
	DD_EXPECT_EQ_U64(t, 0, ui_agent_tier_name(UI_AGENT_TIER_READ).len);
	/* A session's switches, what is not agent mode's passed over, -mcp-allow adding each time it is given. */
	ui_agent_command_line_parse(ld_view_string_make(args, sizeof args / sizeof args[0]), &line);
	DD_EXPECT(t, line.session);
	DD_EXPECT(t, ui_agent_command_line_wanted(&line));
	DD_EXPECT_STR(t, "visible", line.ui);
	DD_EXPECT_EQ_U64(t, 2, line.allow_count);
	DD_EXPECT_EQ_U64(t, 0, line.tool.len);
	ui_agent_command_line_options(&line, &o);
	DD_EXPECT_EQ_U64(t, UI_AGENT_PRESENCE_VISIBLE, o.presence);
	DD_EXPECT(t, o.allow.write && o.allow.capture && o.allow.dev && !o.allow.network);
	/* A -tool: call, its pairs, and all it was asked to do allowed, out of sight. */
	ui_agent_command_line_parse(ld_view_string_make(tool_args, sizeof tool_args / sizeof tool_args[0]), &line);
	DD_EXPECT(t, !line.session);
	DD_EXPECT(t, ui_agent_command_line_wanted(&line));
	DD_EXPECT_STR(t, "press", line.tool);
	DD_EXPECT_EQ_U64(t, 2, line.tool_argument_count);
	ui_agent_command_line_options(&line, &o);
	DD_EXPECT(t, o.allow.write && o.allow.launch);
	DD_EXPECT_EQ_U64(t, UI_AGENT_PRESENCE_OFFSCREEN, o.presence);
	ui_agent_command_line_parse(ld_view_string_make(args, 1), &line);
	DD_EXPECT(t, !ui_agent_command_line_wanted(&line));
}

static void test_tool_arguments_json(dd_test* t)
{
	static const dd_string pairs[] = {DD_STR("id=3"),        DD_STR("name=Save as"),    DD_STR("keys=ctrl+s, enter"),
	                                  DD_STR("flag=yes"),    DD_STR("where={\"x\":1}"), DD_STR("target=$1234"),
	                                  DD_STR("probes=1,$02")};
	static const dd_string bad_number[] = {DD_STR("id=three")};
	static const dd_string no_equals[] = {DD_STR("oops")};
	const char* schema = "{\"type\":\"object\",\"properties\":{\"id\":{\"type\":\"integer\"},\"name\":{\"type\":"
						 "\"string\"},\"keys\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},\"flag\":{"
						 "\"type\":\"boolean\"},\"where\":{\"type\":\"object\"},\"target\":{\"type\":[\"integer\","
						 "\"string\"]},\"probes\":{\"type\":\"array\",\"items\":{\"type\":[\"integer\",\"string\"]}}}}";
	dd_arena scratch;
	uint8_t storage[512];
	uint8_t tiny[8];
	dd_string json;
	dd_error error;
	dd_arena_init_growable(&scratch, t->alloc, 64u * 1024u);
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, ui_agent_tool_arguments_json(dd_string_cstr(schema), ld_view_string_make(pairs, 7), &scratch,
	                                                 dd_slice_u8_make(storage, sizeof storage), &json, &error)))
	{
		DD_EXPECT_STR(
			t,
			"{\"id\":3,\"name\":\"Save as\",\"keys\":[\"ctrl+s\",\"enter\"],\"flag\":true,\"where\":{\"x\":1},"
			"\"target\":\"$1234\",\"probes\":[1,\"$02\"]}",
			json);
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 ui_agent_tool_arguments_json(dd_string_cstr(schema), ld_view_string_make(bad_number, 1), &scratch,
	                                              dd_slice_u8_make(storage, sizeof storage), &json, &error));
	DD_EXPECT(t, error.text[0] != 0);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 ui_agent_tool_arguments_json(dd_string_cstr(schema), ld_view_string_make(no_equals, 1), &scratch,
	                                              dd_slice_u8_make(storage, sizeof storage), &json, &error));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 ui_agent_tool_arguments_json(dd_string_cstr(schema), ld_view_string_make(pairs, 5), &scratch,
	                                              dd_slice_u8_make(tiny, sizeof tiny), &json, &error));
	/* With no schema every value is text. */
	if (DD_EXPECT_OK(t, ui_agent_tool_arguments_json(dd_string_cstr(""), ld_view_string_make(pairs, 1), &scratch,
	                                                 dd_slice_u8_make(storage, sizeof storage), &json, &error)))
	{
		DD_EXPECT_STR(t, "{\"id\":\"3\"}", json);
	}
	/* A schema that cannot be read types nothing. */
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 ui_agent_tool_arguments_json(dd_string_cstr("{\"type\":\"object\","),
	                                              ld_view_string_make(pairs, 1), &scratch,
	                                              dd_slice_u8_make(storage, sizeof storage), &json, &error));
	DD_EXPECT(t, strstr(error.text, "input schema could not be read") != NULL);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 ui_agent_tool_arguments_json(dd_string_cstr("[1]"), ld_view_string_make(pairs, 1), &scratch,
	                                              dd_slice_u8_make(storage, sizeof storage), &json, &error));
	/* A one-shot tool still packs its schema when it takes no arguments. On x86 the writer ends between 8-byte boundaries. */
	if (DD_EXPECT_OK(t, ui_agent_tool_arguments_json(dd_string_cstr("{\"type\":\"object\",\"properties\":{}}"),
	                                                 (dd_view_string){0}, &scratch,
	                                                 dd_slice_u8_make(storage, sizeof storage), &json, &error)))
	{
		DD_EXPECT_STR(t, "{}", json);
	}
	dd_arena_free(&scratch);
}

/* ---- A session ------------------------------------------------------------------------------------------------ */

static void test_protocol_basics(dd_test* t)
{
	agent_fixture f;
	if (!agent_begin(t, &f, "", NULL, false))
	{
		return;
	}
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":"
	                     "\"2025-06-18\",\"capabilities\":{},\"clientInfo\":{\"name\":\"test\",\"version\":\"1\"}}}"));
	DD_EXPECT(t, heard(&f, "\"id\":1"));
	DD_EXPECT(t, heard(&f, "\"protocolVersion\":\"2025-06-18\""));
	DD_EXPECT(t, heard(&f, "\"serverInfo\":{\"name\":\"agent-test\""));
	/* A notification is answered by nothing. */
	DD_EXPECT(t, !say(&f, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":\"p\",\"method\":\"ping\"}"));
	DD_EXPECT(t, heard(&f, "\"id\":\"p\",\"result\":{}"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"no/such\"}"));
	DD_EXPECT(t, heard(&f, "-32601"));
	DD_EXPECT(t, say(&f, "this is not json"));
	DD_EXPECT(t, heard(&f, "-32700"));
	DD_EXPECT(t, say(&f, "[1,2]"));
	DD_EXPECT(t, heard(&f, "-32600"));
	/* Reading is offered; acting on the windows waits for the write tier, and a screenshot for capture. */
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/list\"}"));
	DD_EXPECT(t, heard(&f, "\"name\":\"snapshot\""));
	DD_EXPECT(t, heard(&f, "\"name\":\"status\""));
	DD_EXPECT(t, !heard(&f, "\"name\":\"press\""));
	DD_EXPECT(t, !heard(&f, "\"name\":\"screenshot\""));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"id\":3}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	DD_EXPECT(t, heard(&f, "needs the write tier"));
	DD_EXPECT_EQ_U64(t, 0, ui_test_count(&f.fx->heard, UI_EV_PRESS));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"nosuch\"}}"));
	DD_EXPECT(t, heard(&f, "-32602"));
	DD_EXPECT_EQ_U64(t, 0, ui_agent_tool_schema(f.agent, dd_string_cstr("press")).len);
	DD_EXPECT(t, ui_agent_tool_schema(f.agent, dd_string_cstr("snapshot")).len != 0);
	agent_end(&f);
}

static void test_read_press_and_set(dd_test* t)
{
	agent_fixture f;
	const ui_test_heard* press;
	if (!agent_begin(t, &f, "write", NULL, false))
	{
		return;
	}
	DD_EXPECT(t,
	          say(&f,
	              "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"list_windows\"}}"));
	DD_EXPECT(t, heard(&f, "Agent test"));
	DD_EXPECT(t, heard(&f, "\"isError\":false"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\",\"params\":"
	                     "{\"name\":\"list_windows\",\"arguments\":[]}}"));
	DD_EXPECT(t, heard(&f, "the arguments are an object"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"snapshot\","
	                     "\"arguments\":{}}}"));
	DD_EXPECT(t, heard(&f, "\"role\":\"button\",\"name\":\"Save\""));
	DD_EXPECT(t, heard(&f, "\"role\":\"edit\""));
	ui_test_recorder_clear(&f.fx->heard);
	/* A control by its id, and by its name. */
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"view\":\"agent\",\"id\":3}}}"));
	DD_EXPECT(t, heard(&f, "\"ok\":true"));
	press = ui_test_last(&f.fx->heard, UI_EV_PRESS);
	if (DD_EXPECT(t, press != NULL))
	{
		DD_EXPECT_EQ_U64(t, ID_SAVE, press->id);
		DD_EXPECT_EQ_U64(t, UI_VIA_AGENT, press->via);
	}
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"view\":\"agent\",\"name\":\"save\"}}}"));
	DD_EXPECT(t, heard(&f, "\"ok\":true"));
	DD_EXPECT_EQ_U64(t, 2, ui_test_count(&f.fx->heard, UI_EV_PRESS));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"set_text\","
	                     "\"arguments\":{\"view\":\"agent\",\"id\":2,\"text\":\"Ada\"}}}"));
	DD_EXPECT(t, heard(&f, "\"ok\":true"));
	DD_EXPECT_STR(t, "Ada", dd_string_cstr(f.v.edit_text));
	/* What cannot be done says why. */
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"view\":\"agent\",\"id\":99}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	DD_EXPECT(t, heard(&f, "could not: not found"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"id\":\"three\"}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	DD_EXPECT(t, heard(&f, "id is a integer"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"colour\":\"red\"}}}"));
	DD_EXPECT(t, heard(&f, "colour is not an argument of this tool"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\",\"params\":{\"name\":\"act\","
	                     "\"arguments\":{\"view\":\"agent\",\"id\":2,\"action\":\"focus\"}}}"));
	DD_EXPECT(t, heard(&f, "\"ok\":true"));
	DD_EXPECT(t, (f.v.edit.control.live & UI_FOCUSED) != 0);
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\",\"params\":{\"name\":\"act\","
	                     "\"arguments\":{\"view\":\"agent\",\"id\":2,\"action\":\"juggle\"}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	agent_end(&f);
}

/* ---- What the session's tiers hold back ----------------------------------------------------------------------- */

static const ui_command tier_commands[] = {
	{.id = CMD_SAFE, .text = DD_STR("&Safe"), .name = DD_STR("safe")},
	{.id = CMD_LAUNCH,
     .text = DD_STR("&Launch"),
     .name = DD_STR("launch"),
     .keys = {UI_MOD_CTRL | 'L'},
     .tier = UI_AGENT_TIER_LAUNCH},
};

static const ui_app_def tier_tables = {
	.name = DD_STR("Tiers"),
	.command_count = (uint32_t)(sizeof tier_commands / sizeof tier_commands[0]),
	.commands = tier_commands,
};

static uint32_t commands_heard(const agent_fixture* f, uint32_t command)
{
	uint32_t n = 0;
	uint32_t i;
	for (i = 0; i < f->fx->heard.count; ++i)
	{
		n += f->fx->heard.heard[i].type == UI_EV_COMMAND && f->fx->heard.heard[i].id == command ? 1u : 0u;
	}
	for (i = 0; i < f->fx->window_heard.count; ++i)
	{
		n += f->fx->window_heard.heard[i].type == UI_EV_COMMAND && f->fx->window_heard.heard[i].id == command ? 1u : 0u;
	}
	return n;
}

static void test_command_tiers(dd_test* t)
{
	agent_fixture f;
	if (!agent_begin_with(t, &f, "write", NULL, false, &tier_tables))
	{
		return;
	}
	/* A command the session's tiers do not grant runs by no path: a control's press, a press naming it, run_command,
	   an action, its key. */
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"view\":\"agent\",\"id\":4}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	DD_EXPECT(t, heard(&f, "launch needs the launch tier"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"command\":\"launch\"}}}"));
	DD_EXPECT(t, heard(&f, "launch needs the launch tier"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"run_command\","
	                     "\"arguments\":{\"command\":\"launch\"}}}"));
	DD_EXPECT(t, heard(&f, "launch needs the launch tier"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"act\","
	                     "\"arguments\":{\"view\":\"agent\",\"id\":4,\"action\":\"press\"}}}"));
	DD_EXPECT(t, heard(&f, "launch needs the launch tier"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"keys\","
	                     "\"arguments\":{\"keys\":[\"ctrl+L\"]}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	DD_EXPECT(t, heard(&f, "launch needs the launch tier"));
	DD_EXPECT_EQ_U64(t, 0, commands_heard(&f, CMD_LAUNCH));
	/* What the tiers grant runs. */
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":{\"name\":\"run_command\","
	                     "\"arguments\":{\"command\":\"safe\"}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":false"));
	DD_EXPECT(t, commands_heard(&f, CMD_SAFE) > 0);
	/* An item keeps all 64 bits, written signed as a snapshot writes a row's key. */
	{
		static const struct
		{
			const char* item;
			uint64_t want;
		} items[] = {
			{"9007199254740993", 9007199254740993u},
			{"-9007199254740993", (uint64_t)-9007199254740993},
			{"-1", UINT64_MAX},
			{"7", 7},
		};
		for (size_t i = 0; i < sizeof items / sizeof items[0]; ++i)
		{
			char line[256];
			uint64_t got = 0;
			(void)snprintf(line, sizeof line,
			               "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":"
			               "\"run_command\",\"arguments\":{\"command\":\"safe\",\"item\":%s}}}",
			               items[i].item);
			f.fx->heard.count = 0;
			f.fx->window_heard.count = 0;
			DD_EXPECT(t, say(&f, line));
			DD_EXPECT(t, heard(&f, "\"isError\":false"));
			DD_EXPECT(t, commands_heard(&f, CMD_SAFE) > 0);
			for (uint32_t k = 0; k < f.fx->heard.count; ++k)
			{
				if (f.fx->heard.heard[k].type == UI_EV_COMMAND) got = f.fx->heard.heard[k].item;
			}
			for (uint32_t k = 0; k < f.fx->window_heard.count; ++k)
			{
				if (f.fx->window_heard.heard[k].type == UI_EV_COMMAND) got = f.fx->window_heard.heard[k].item;
			}
			DD_EXPECT_EQ_U64(t, items[i].want, got);
		}
	}
	/* The window holds a command to the tiers by its via alone: a person's press, or a test's, is not held back. */
	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, ui_command_run(f.fx->window.w, CMD_LAUNCH, 0, UI_VIA_AGENT));
	DD_EXPECT_EQ_U64(t, CMD_LAUNCH, ui_window_agent_refused(f.fx->window.w));
	DD_EXPECT_EQ_U64(t, 0, ui_window_agent_refused(f.fx->window.w));
	DD_EXPECT_OK(t, ui_command_run(f.fx->window.w, CMD_LAUNCH, 0, UI_VIA_TEST));
	DD_EXPECT(t, commands_heard(&f, CMD_LAUNCH) > 0);
	agent_end(&f);
	/* Granted, it runs by a control's press. */
	if (!agent_begin_with(t, &f, "write, launch", NULL, false, &tier_tables))
	{
		return;
	}
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"press\","
	                     "\"arguments\":{\"view\":\"agent\",\"id\":4}}}"));
	DD_EXPECT(t, heard(&f, "\"ok\":true"));
	DD_EXPECT(t, commands_heard(&f, CMD_LAUNCH) > 0);
	agent_end(&f);
}

/* ---- Diagnostics and screenshots ------------------------------------------------------------------------------ */

static void app_facts(void* ctx, ui_agent_list* names_and_values)
{
	(void)ctx;
	ui_agent_list_add(names_and_values, dd_string_cstr("index"));
	ui_agent_list_add(names_and_values, dd_string_cstr("ready"));
}

static void app_counters(void* ctx, ui_agent_out* out)
{
	(void)ctx;
	txt_json_writer_member_integer(out->json, dd_string_cstr("items"), 42);
	ld_string_buf_add(out->text, dd_string_cstr("items: 42\n"));
}

static dd_status app_encode(void* ctx, const dd_image_view* image, dd_string extension, dd_arena* arena,
                            dd_view_u8* out)
{
	agent_fixture* f = (agent_fixture*)ctx;
	uint8_t* bytes = (uint8_t*)dd_arena_alloc(arena, 3, 1);
	(void)image;
	if (bytes == NULL || !dd_string_eq(extension, dd_string_cstr(".jpg")))
	{
		return DD_UNSUPPORTED;
	}
	memcpy(bytes, "JPG", 3);
	*out = dd_view_u8_make(bytes, 3);
	f->encodes += 1;
	return DD_OK;
}

static void test_diagnostics(dd_test* t)
{
	agent_fixture f;
	ui_agent_app app;
	memset(&app, 0, sizeof app);
	app.facts = app_facts;
	app.counters = app_counters;
	app.version = dd_string_cstr("2.1");
	if (!agent_begin(t, &f, "write", &app, false))
	{
		return;
	}
	DD_EXPECT(t, say(&f,
	                 "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"diagnostics\"}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":false"));
	DD_EXPECT(t, heard(&f, "\"version\":\"2.1\""));
	DD_EXPECT(t, heard(&f, "\"os\":\"Test OS 1\""));
	DD_EXPECT(t,
	          heard(&f, "\"application\":{\"index\":\"ready\",\"graphics\":\"Test GPU\",\"counters\":{\"items\":42}}"));
	DD_EXPECT(t, heard(&f, "\"platform\":{\"backend\":\"test\"}"));
	DD_EXPECT(t, heard(&f, "\"tiers\":[\"write\"]"));
	agent_end(&f);
}

static void test_screenshot_saving(dd_test* t)
{
	static const dd_string types[] = {DD_STR(".jpg")};
	agent_fixture f;
	ui_agent_app app;
	memset(&app, 0, sizeof app);
	app.ctx = &f;
	app.image_types = types;
	app.image_type_count = 1;
	app.encode = app_encode;
	/* Capture alone: a picture, but no file. */
	if (!agent_begin(t, &f, "capture", &app, false))
	{
		return;
	}
	DD_EXPECT(t,
	          say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"screenshot\"}}"));
	DD_EXPECT(t, heard(&f, "\"type\":\"image\",\"data\":\"iVBORw0KGgo"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"screenshot\","
	                     "\"arguments\":{\"path\":\"shot.png\"}}}"));
	DD_EXPECT(t, heard(&f, "needs the write tier"));
	DD_EXPECT_EQ_U64(t, 0, f.files);
	agent_end(&f);
	/* With write too: as PNG, as a type the application encodes, never as one it does not, and over a file only when
	   told. */
	if (!agent_begin(t, &f, "capture, write", &app, false))
	{
		return;
	}
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"screenshot\","
	                     "\"arguments\":{\"path\":\"shot.png\"}}}"));
	DD_EXPECT(t, heard(&f, "saved 400x300 to shot.png"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"screenshot\","
	                     "\"arguments\":{\"path\":\"shot.JPG\"}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":false"));
	DD_EXPECT(t, heard(&f, "saved 400x300 to shot.JPG"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"screenshot\","
	                     "\"arguments\":{\"path\":\"shot.bmp\"}}}"));
	DD_EXPECT(t, heard(&f, "a screenshot is saved as .png, .jpg"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"screenshot\","
	                     "\"arguments\":{\"path\":\"exists.png\"}}}"));
	DD_EXPECT(t, heard(&f, "overwrite=true replaces it"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"screenshot\","
	                     "\"arguments\":{\"path\":\"exists.png\",\"overwrite\":true}}}"));
	DD_EXPECT(t, heard(&f, "saved 400x300 to exists.png"));
	if (DD_EXPECT_EQ_U64(t, 3, f.files))
	{
		DD_EXPECT_STR(t, "shot.png", dd_string_cstr(f.file_path[0]));
		DD_EXPECT(t, f.file_bytes[0] > 8);
		DD_EXPECT_STR(t, "shot.JPG", dd_string_cstr(f.file_path[1]));
		DD_EXPECT_EQ_U64(t, 3, f.file_bytes[1]);
	}
	DD_EXPECT_EQ_U64(t, 1, f.encodes);
	agent_end(&f);
}

/* An application's tool that starts long work and waits for it. */
static void slow_tool(void* ctx, ui_agent_call* call)
{
	agent_fixture* f = (agent_fixture*)ctx;
	f->job = ui_agent_job_start(f->agent, ui_agent_call_tool(call));
	ui_agent_job_progress(f->agent, f->job, 0.25, dd_string_cstr("warming up"));
	ui_agent_call_wait(call, f->job, false);
}

static void net_tool(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	ui_agent_result_say(ui_agent_call_result(call), dd_string_cstr("fetched"));
}

static void test_app_tools_and_jobs(dd_test* t)
{
	static agent_fixture f;
	static const ui_agent_tool tools[] = {
		{DD_STR("slow"), DD_STR("Slow"), DD_STR("Long work."),
	     DD_STR(
			 "{\"type\":\"object\",\"properties\":{\"wait_s\":{\"type\":\"number\"}},\"additionalProperties\":false}"),
	     DD_STR(""), UI_AGENT_TIER_READ, 0, slow_tool, &f},
		{DD_STR("net"), DD_STR("Net"), DD_STR("Reaches the network."), DD_STR(""), DD_STR(""), UI_AGENT_TIER_NETWORK,
	     UI_AGENT_TOOL_OPEN_WORLD, net_tool, &f},
	};
	static const ui_agent_tool bad = {DD_STR("bad name!"), DD_STR(""), DD_STR(""), DD_STR(""), DD_STR(""),
	                                  UI_AGENT_TIER_READ,  0,          net_tool,   NULL};
	ui_agent_app app;
	ui_agent_result r;
	uint8_t text[256];
	uint8_t json[64];
	memset(&app, 0, sizeof app);
	app.tools = tools;
	app.tool_count = 2;
	if (!agent_begin(t, &f, "", &app, false))
	{
		return;
	}
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}"));
	DD_EXPECT(t, heard(&f, "\"name\":\"slow\""));
	DD_EXPECT(t, !heard(&f, "\"name\":\"net\""));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"net\"}}"));
	DD_EXPECT(t, heard(&f, "needs the network tier"));
	/* A call that waits on a job is answered once the job is done. */
	DD_EXPECT(t, !say(&f, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"slow\"}}"));
	DD_EXPECT(t, f.job != 0);
	DD_EXPECT(t, !ui_agent_job_is_done(f.agent, f.job));
	DD_EXPECT_EQ_U64(t, 16, ui_agent_tick(f.agent));
	ui_agent_result_init(&r, dd_slice_u8_make(text, sizeof text), dd_slice_u8_make(json, sizeof json));
	ui_agent_result_say(&r, dd_string_cstr("finished"));
	DD_EXPECT_OK(t, ui_agent_job_complete(f.agent, f.job, &r));
	DD_EXPECT(t, ui_agent_job_is_done(f.agent, f.job));
	{
		uint32_t before = f.lines;
		DD_EXPECT_EQ_U64(t, UINT32_MAX, ui_agent_tick(f.agent));
		DD_EXPECT_EQ_U64(t, before + 1, f.lines);
	}
	DD_EXPECT(t, heard(&f, "\"id\":3"));
	DD_EXPECT(t, heard(&f, "finished"));
	/* One that waits no time is answered with how far its job has got, and job_cancel stops it. */
	DD_EXPECT(t, !say(&f, "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"slow\","
	                      "\"arguments\":{\"wait_s\":0}}}"));
	(void)ui_agent_tick(f.agent);
	DD_EXPECT(t, heard(&f, "\"id\":4"));
	DD_EXPECT(t, heard(&f, "still running"));
	DD_EXPECT(t, heard(&f, "warming up"));
	DD_EXPECT(t, !ui_agent_job_is_done(f.agent, f.job));
	ui_agent_job_cancel(f.agent, f.job);
	DD_EXPECT(t, ui_agent_job_is_done(f.agent, f.job));
	/* Tools are checked as they are added, and go when removed. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_agent_add_tool(f.agent, &bad));
	DD_EXPECT(t, ui_agent_tool_schema(f.agent, dd_string_cstr("slow")).len != 0);
	ui_agent_remove_tool(f.agent, dd_string_cstr("slow"));
	DD_EXPECT_EQ_U64(t, 0, ui_agent_tool_schema(f.agent, dd_string_cstr("slow")).len);
	agent_end(&f);
}

/* A job's result is kept while a call waits on it, and one too long for a job is cut at a character and said so. */
static void test_job_kept_and_cut(dd_test* t)
{
	static agent_fixture f;
	static const ui_agent_tool tools[] = {
		{DD_STR("slow"), DD_STR("Slow"), DD_STR("Long work."), DD_STR(""), DD_STR(""), UI_AGENT_TIER_READ, 0, slow_tool,
	     &f},
	};
	static uint8_t text[8192];
	static uint8_t words[5001];
	ui_agent_app app;
	ui_agent_result r;
	uint8_t json[64];
	ui_agent_job_id held;
	memset(&app, 0, sizeof app);
	app.tools = tools;
	app.tool_count = 1;
	if (!agent_begin(t, &f, "", &app, false))
	{
		return;
	}
	DD_EXPECT(t, !say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"slow\"}}"));
	held = f.job;
	/* "a" then two-byte characters: a job's 4096 bytes end inside one. */
	words[0] = 'a';
	for (uint32_t i = 1; i + 1 < sizeof words; i += 2)
	{
		words[i] = 0xC3u;
		words[i + 1] = 0xA9u;
	}
	ui_agent_result_init(&r, dd_slice_u8_make(text, sizeof text), dd_slice_u8_make(json, sizeof json));
	ui_agent_result_say(&r, dd_string_make(words, sizeof words));
	DD_EXPECT_STATUS(t, DD_LIMIT, ui_agent_job_complete(f.agent, held, &r));
	/* Every other job's slot is taken; the done one a call waits on is not given away. */
	for (uint32_t i = 0; i < 3; ++i)
	{
		DD_EXPECT(t, ui_agent_job_start(f.agent, dd_string_cstr("slow")) != 0);
	}
	DD_EXPECT_EQ_U64(t, 0, ui_agent_job_start(f.agent, dd_string_cstr("slow")));
	(void)ui_agent_tick(f.agent);
	DD_EXPECT(t, heard(&f, "\"id\":1"));
	DD_EXPECT(t, heard(&f, "\xC3\xA9\\n(the job's result was more than a job keeps"));
	/* Once answered, its slot is free for the next. */
	DD_EXPECT(t, ui_agent_job_start(f.agent, dd_string_cstr("slow")) != 0);
	agent_end(&f);
}

static void counted_tool(void* ctx, ui_agent_call* call)
{
	((agent_fixture*)ctx)->runs += 1;
	ui_agent_result_say(ui_agent_call_result(call), dd_string_cstr("ran"));
}

/* A tool whose schema cannot be read when it is called - changed under the session here, as a scratch with no room to
   parse it in would leave it - is not called: the call is refused, and the application's log says so. */
static void test_unreadable_schema_refuses_the_call(dd_test* t)
{
	agent_fixture f;
	ui_agent_tool picky;
	memset(&picky, 0, sizeof picky);
	picky.name = dd_string_cstr("picky");
	picky.input_schema = dd_string_cstr(
		"{\"type\":\"object\",\"properties\":{\"n\":{\"type\":\"integer\"}},\"additionalProperties\":false}");
	picky.tier = UI_AGENT_TIER_READ;
	picky.run = counted_tool;
	picky.ctx = &f;
	if (!agent_begin(t, &f, "", NULL, false))
	{
		return;
	}
	DD_EXPECT_OK(t, ui_agent_add_tool(f.agent, &picky));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"picky\","
	                     "\"arguments\":{\"n\":3}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":false"));
	DD_EXPECT_EQ_U64(t, 1, f.runs);
	picky.input_schema = dd_string_cstr("{\"type\":\"object\",\"properties\":");
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"picky\","
	                     "\"arguments\":{\"n\":\"three\",\"m\":4}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	DD_EXPECT(t, heard(&f, "picky's input schema could not be read"));
	DD_EXPECT_EQ_U64(t, 1, f.runs);
	DD_EXPECT_EQ_U64(t, 1, f.logs);
	DD_EXPECT(t, strstr(f.log_last, "picky's input schema could not be read") != NULL);
	/* JSON that is not an object is no schema either. */
	picky.input_schema = dd_string_cstr("[1]");
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"picky\","
	                     "\"arguments\":{\"n\":3}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	DD_EXPECT_EQ_U64(t, 1, f.runs);
	DD_EXPECT_EQ_U64(t, 2, f.logs);
	agent_end(&f);
}

static void test_recursive_schema_refuses_bad_values(dd_test* t)
{
	agent_fixture f;
	ui_agent_tool nested;
	memset(&nested, 0, sizeof nested);
	nested.name = dd_string_cstr("nested");
	nested.input_schema = dd_string_cstr(
		"{\"type\":\"object\",\"properties\":{\"rows\":{\"type\":\"array\",\"minItems\":1,\"maxItems\":2,\"items\":{"
		"\"type\":\"object\",\"properties\":{\"n\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":5},\"target\":{"
		"\"type\":[\"integer\",\"string\"]},\"tag\":{\"type\":\"string\",\"minLength\":2,\"maxLength\":4}},"
		"\"required\":[\"n\",\"target\"],\"additionalProperties\":false}}},\"additionalProperties\":false}");
	nested.tier = UI_AGENT_TIER_READ;
	nested.run = counted_tool;
	nested.ctx = &f;
	if (!agent_begin(t, &f, "", NULL, false))
	{
		return;
	}
	DD_EXPECT_OK(t, ui_agent_add_tool(f.agent, &nested));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"nested\","
	                     "\"arguments\":{\"rows\":[{\"n\":2,\"target\":\"$1234\",\"tag\":\"ok\"}]}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":false"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"nested\","
	                     "\"arguments\":{\"rows\":[]}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true") && heard(&f, "allowed item count"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"nested\","
	                     "\"arguments\":{\"rows\":[{\"n\":0,\"target\":1}]}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true") && heard(&f, "minimum"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"nested\","
	                     "\"arguments\":{\"rows\":[{\"n\":1,\"target\":true}]}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true") && heard(&f, "wrong type"));
	DD_EXPECT(t, say(&f, "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"nested\","
	                     "\"arguments\":{\"rows\":[{\"n\":1,\"target\":2,\"tag\":\"x\",\"extra\":4}]}}}"));
	DD_EXPECT(t, heard(&f, "\"isError\":true"));
	DD_EXPECT_EQ_U64(t, 1, f.runs);
	agent_end(&f);
}

static void fake_cancel(void* ctx)
{
	((agent_fixture*)ctx)->cancels += 1;
}

/* An application's tool that starts long work, says how to stop it, and waits for it. */
static void stoppable_tool(void* ctx, ui_agent_call* call)
{
	agent_fixture* f = (agent_fixture*)ctx;
	f->job = ui_agent_job_start(f->agent, ui_agent_call_tool(call));
	ui_agent_job_on_cancel(f->agent, f->job, fake_cancel, f);
	ui_agent_call_wait(call, f->job, false);
}

static void test_tool_from_command_line(dd_test* t)
{
	static const dd_string args[] = {DD_STR("app"), DD_STR("-tool:status")};
	static const dd_string missing[] = {DD_STR("app"), DD_STR("-tool:no-such-tool")};
	static const dd_string stoppable_args[] = {DD_STR("app"), DD_STR("-tool:stoppable")};
	agent_fixture f;
	ui_agent_tool stoppable;
	ui_agent_command_line line;
	memset(&stoppable, 0, sizeof stoppable);
	stoppable.name = dd_string_cstr("stoppable");
	stoppable.tier = UI_AGENT_TIER_READ;
	stoppable.run = stoppable_tool;
	stoppable.ctx = &f;
	if (!agent_begin(t, &f, "", NULL, true))
	{
		return;
	}
	ui_agent_command_line_parse(ld_view_string_make(args, 2), &line);
	DD_EXPECT_EQ_I64(t, 0, ui_agent_run_tool(f.agent, &line));
	DD_EXPECT(t, heard(&f, "\"name\":\"agent-test\""));
	DD_EXPECT(t, heard(&f, "\"windows\":1"));
	ui_agent_command_line_parse(ld_view_string_make(missing, 2), &line);
	DD_EXPECT_EQ_I64(t, 2, ui_agent_run_tool(f.agent, &line));
	DD_EXPECT(t, f.notes != 0);
	/* A call whose job is still running when the loop stops is not answered, and its job is told to stop. */
	DD_EXPECT_OK(t, ui_agent_add_tool(f.agent, &stoppable));
	ui_agent_command_line_parse(ld_view_string_make(stoppable_args, 2), &line);
	DD_EXPECT_EQ_I64(t, 2, ui_agent_run_tool(f.agent, &line));
	DD_EXPECT_EQ_U64(t, 1, f.pumps);
	DD_EXPECT_EQ_U64(t, 1, f.cancels);
	DD_EXPECT(t, ui_agent_job_is_done(f.agent, f.job));
	agent_end(&f);
}

static void test_input_ended(dd_test* t)
{
	agent_fixture f;
	if (!agent_begin(t, &f, "", NULL, false))
	{
		return;
	}
	ui_agent_ended(f.agent);
	DD_EXPECT_EQ_U64(t, 1, f.quits);
	/* Nothing more is answered. */
	DD_EXPECT(t, !say(&f, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}"));
	agent_end(&f);
}

static const dd_test_case agent_cases[] = {
	{"key_chords", test_key_chords},
	{"options_and_command_line", test_options_and_command_line},
	{"tool_arguments_json", test_tool_arguments_json},
	{"protocol_basics", test_protocol_basics},
	{"read_press_and_set", test_read_press_and_set},
	{"command_tiers", test_command_tiers},
	{"diagnostics", test_diagnostics},
	{"screenshot_saving", test_screenshot_saving},
	{"app_tools_and_jobs", test_app_tools_and_jobs},
	{"job_kept_and_cut", test_job_kept_and_cut},
	{"unreadable_schema", test_unreadable_schema_refuses_the_call},
	{"recursive_schema", test_recursive_schema_refuses_bad_values},
	{"tool_from_command_line", test_tool_from_command_line},
	{"input_ended", test_input_ended},
};

const dd_test_suite ui_core_agent_suite = {"core_agent", agent_cases, sizeof agent_cases / sizeof agent_cases[0]};
