// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the agent's transport, each case a child process of this program: lines in and lines out, long and split
// lines, standard output kept for the protocol while what the application prints goes to standard error, the client's
// end of input ending the run, a tool called once, and the session pf_run serves for an application with no code for
// agent mode - MCP's handshake, its tools, a screenshot saved to a file, the log read back - from the command line's
// -mcp and -tool:.

#include "platform_tests.h"

#include <stdio.h>
#include <string.h>

/* ---- The children ----------------------------------------------------------------------------------------------- */

typedef struct echo_child
{
	bool quitting;
	uint8_t line[PF_AGENT_LINE_MAX + 8];
} echo_child;

static echo_child echo;

static void echo_line(void* ctx, dd_string line)
{
	echo_child* c = (echo_child*)ctx;
	if (line.len == 0)
	{
		return;
	}
	if (pt_is(line, "quit"))
	{
		(void)pf_agent_write(dd_string_cstr("bye"));
		c->quitting = true;
		pf_quit(7);
		return;
	}
	if (pt_is(line, "print"))
	{
		(void)fputs("stray output\n", stdout);
		(void)fflush(stdout);
		(void)pf_agent_write(dd_string_cstr("printed"));
		return;
	}
	memcpy(c->line, "echo:", 5);
	memcpy(c->line + 5, line.p, line.len);
	(void)pf_agent_write(dd_string_make(c->line, line.len + 5));
}

static void echo_ended(void* ctx)
{
	echo_child* c = (echo_child*)ctx;
	if (!c->quitting)
	{
		pf_quit(0);
	}
}

static dd_status echo_start(void* ctx, const pf_start* start)
{
	(void)start;
	pf_agent agent;
	agent.ctx = ctx;
	agent.line = echo_line;
	agent.ended = echo_ended;
	return pf_agent_start(&agent);
}

int pt_agent_child_main(int argc, char** argv)
{
	(void)argc;
	(void)argv;
	pf_config config;
	memset(&config, 0, sizeof config);
	config.alloc = sys_heap_allocator();
	config.keep_running = true;
	pf_app app;
	memset(&app, 0, sizeof app);
	app.ctx = &echo;
	app.start = echo_start;
	return pf_run(&config, &app);
}

static dd_status tool_start(void* ctx, const pf_start* start)
{
	(void)ctx;
	(void)start;
	const dd_status status = pf_agent_start_output();
	if (status != DD_OK)
	{
		return status;
	}
	(void)fputs("stray output\n", stdout);
	(void)fflush(stdout);
	(void)pf_agent_write(dd_string_cstr("the result"));
	pf_quit(3);
	return DD_OK;
}

int pt_agent_tool_child_main(int argc, char** argv)
{
	(void)argc;
	(void)argv;
	pf_config config;
	memset(&config, 0, sizeof config);
	config.alloc = sys_heap_allocator();
	config.keep_running = true;
	pf_app app;
	memset(&app, 0, sizeof app);
	app.start = tool_start;
	return pf_run(&config, &app);
}

/* An application with no code for agent mode: it opens a window, and pf_run serves the session the command line asks
   for. */
static dd_status session_start(void* ctx, const pf_start* start)
{
	(void)start;
	if (ctx != NULL && *(const bool*)ctx)
	{
		pf_quit(2);
		return DD_OK;
	}
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("Agent session");
	desc.size.width = 320;
	desc.size.height = 200;
	desc.min_size = desc.size;
	return pf_window_open(1, &desc);
}

int pt_agent_session_child_main(int argc, char** argv)
{
	pf_config config;
	memset(&config, 0, sizeof config);
	config.alloc = sys_heap_allocator();
	/* The test names the application, so that it can remove what the run leaves: argv[2] is its name. */
	config.name = argc > 2 ? dd_string_cstr(argv[2]) : dd_string_cstr("LD_PF_AgentSession");
	config.data_place = PF_DATA_SYSTEM;
	pf_app app;
	memset(&app, 0, sizeof app);
	bool quit_in_start = argc > 4 && strcmp(argv[4], "--quit-in-start") == 0;
	app.ctx = &quit_in_start;
	app.start = session_start;
	return pf_run(&config, &app);
}

static void log_from_a_worker(void* ctx)
{
	(void)ctx;
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("worker"), dd_string_cstr("a line from a worker"));
}

static dd_status log_start(void* ctx, const pf_start* start)
{
	(void)ctx;
	(void)start;
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("loop"), dd_string_cstr("a line from the loop"));
	sys_thread worker;
	memset(&worker, 0, sizeof worker);
	if (sys_thread_start(&worker, log_from_a_worker, NULL, NULL) == DD_OK)
	{
		sys_thread_join(&worker);
	}
	/* What a session sets is kept in memory over the store, which it never writes. */
	(void)sys_settings_set_text(pf_settings(), dd_string_cstr("agent test"), dd_string_cstr("kept"),
	                            dd_string_cstr("kept in memory"));
	return session_start(ctx, start);
}

int pt_agent_log_child_main(int argc, char** argv)
{
	pf_config config;
	memset(&config, 0, sizeof config);
	config.alloc = sys_heap_allocator();
	/* The test names the application: argv[2] is its name. */
	config.name = argc > 2 ? dd_string_cstr(argv[2]) : dd_string_cstr("LD_PF_AgentLog");
	pf_app app;
	memset(&app, 0, sizeof app);
	app.start = log_start;
	return pf_run(&config, &app);
}

/* ---- Running a child -------------------------------------------------------------------------------------------- */

typedef struct child_result
{
	bool ran;
	uint32_t exit_code;
	dd_view_u8 out;
	dd_view_u8 err;
	const dd_block* capture;
} child_result;

/* Runs this program as the child the arguments name, input written to it whole and then closed. */
static child_result run_child(dd_test* t, const dd_view_string args, dd_view_u8 input)
{
	child_result r;
	memset(&r, 0, sizeof r);
	uint8_t program_storage[4096];
	dd_string argv[8];
	argv[0] = pt_program(dd_slice_u8_make(program_storage, sizeof program_storage));
	for (size_t i = 0; i < args.len && i + 1 < 8; ++i)
	{
		argv[i + 1] = args.p[i];
	}
	sys_process_options options;
	memset(&options, 0, sizeof options);
	options.argv.p = argv;
	options.argv.len = args.len + 1 < 8 ? args.len + 1 : 8;
	options.no_window = true;
	options.kill_tree = true;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 64 * 1024);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_status status = sys_process_capture(options, input, PT_PATIENCE_MS, &scratch, &pack, &r.capture, NULL);
	dd_arena_free(&scratch);
	if (DD_EXPECT_OK(t, status) && r.capture != NULL)
	{
		r.ran = true;
		r.exit_code = sys_capture_exit_code(r.capture);
		r.out = sys_capture_out(r.capture);
		r.err = sys_capture_err(r.capture);
	}
	return r;
}

static void child_done(dd_test* t, child_result* r)
{
	if (r->capture != NULL)
	{
		dd_block_free(r->capture, t->alloc);
	}
	r->capture = NULL;
}

/* The number of lines of bytes that are line exactly, with or without a CR before their LF. */
static size_t lines_are(dd_view_u8 bytes, const char* line)
{
	const size_t n = strlen(line);
	size_t count = 0;
	size_t start = 0;
	for (size_t i = 0; i <= bytes.len; ++i)
	{
		if (i == bytes.len || bytes.p[i] == '\n')
		{
			size_t end = i;
			if (end > start && bytes.p[end - 1] == '\r')
			{
				--end;
			}
			if (end - start == n && (n == 0 || memcmp(bytes.p + start, line, n) == 0) &&
			    (i != bytes.len || end > start))
			{
				++count;
			}
			start = i + 1;
		}
	}
	return count;
}

/* ---- Lines in and out ------------------------------------------------------------------------------------------- */

static uint8_t long_input[400000];

static void test_lines_in_and_out(dd_test* t)
{
	/* Lines ended either way, blank ones, several in one write, one of 300,000 bytes, and quit. */
	size_t n = 0;
	const char* head = "hello\nsecond\r\n\n\nsplit\nfour\nfive\n";
	memcpy(long_input, head, strlen(head));
	n = strlen(head);
	for (size_t i = 0; i < 300000; ++i)
	{
		long_input[n++] = 'x';
	}
	long_input[n++] = '\n';
	memcpy(long_input + n, "quit\n", 5);
	n += 5;
	static const dd_string args[] = {DD_STR("--agent-child")};
	child_result r = run_child(t, dd_view_string_make(args, 1), dd_view_u8_make(long_input, n));
	if (r.ran)
	{
		DD_EXPECT_EQ_U64(t, 7, r.exit_code);
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "echo:hello"));
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "echo:second"));
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "echo:split"));
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "echo:four"));
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "echo:five"));
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "bye"));
		DD_EXPECT_EQ_U64(t, 0, lines_are(r.out, "echo:"));
		/* The long line, whole. */
		static char expected[300016];
		memcpy(expected, "echo:", 5);
		memset(expected + 5, 'x', 300000);
		expected[300005] = '\0';
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, expected));
	}
	child_done(t, &r);
}

static void test_standard_output_is_the_protocol(dd_test* t)
{
	static const dd_string args[] = {DD_STR("--agent-child")};
	child_result r = run_child(t, dd_view_string_make(args, 1), dd_view_u8_make((const uint8_t*)"print\n", 6));
	if (r.ran)
	{
		DD_EXPECT_EQ_U64(t, 0, r.exit_code);
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "printed"));
		DD_EXPECT(t, !pt_bytes_hold(r.out, "stray output"));
		DD_EXPECT(t, pt_bytes_hold(r.err, "stray output"));
	}
	child_done(t, &r);
}

static void test_the_client_ending_ends_the_run(dd_test* t)
{
	static const dd_string args[] = {DD_STR("--agent-child")};
	child_result r = run_child(t, dd_view_string_make(args, 1), dd_view_u8_make((const uint8_t*)"ping\n", 5));
	if (r.ran)
	{
		DD_EXPECT_EQ_U64(t, 0, r.exit_code);
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "echo:ping"));
	}
	child_done(t, &r);
}

static void test_a_tool_called_once_writes_alone(dd_test* t)
{
	static const dd_string args[] = {DD_STR("--agent-tool-child")};
	child_result r = run_child(t, dd_view_string_make(args, 1), dd_view_u8_make(NULL, 0));
	if (r.ran)
	{
		DD_EXPECT_EQ_U64(t, 3, r.exit_code);
		DD_EXPECT_EQ_U64(t, 1, lines_are(r.out, "the result"));
		DD_EXPECT(t, !pt_bytes_hold(r.out, "stray output"));
		DD_EXPECT(t, pt_bytes_hold(r.err, "stray output"));
	}
	child_done(t, &r);
}

static void test_one_session_at_a_time(dd_test* t)
{
	pf_agent agent;
	memset(&agent, 0, sizeof agent);
	agent.line = echo_line;
	agent.ended = echo_ended;
	agent.ctx = &echo;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_agent_start(&agent));
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	DD_EXPECT(t, !pf_agent_active());
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_agent_write(dd_string_cstr("nobody")));
	pf_agent_stop();
	DD_EXPECT(t, !pf_agent_active());
	pf_agent_note(dd_string_cstr("a note for standard error"));
	(void)pt_end(&f);
}

/* ---- The session pf_run serves ---------------------------------------------------------------------------------- */

/* Removes what a child's runs of the application of a name left - its log, the log before it, its settings and their
   folder - noted by a run of the same name here. */
static void remove_what_runs_left(dd_test* t, dd_string name)
{
	pt_app_files files;
	pt_app_files_init(&files, name);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = name;
	if (DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		pt_app_files_note(&files);
		(void)pt_end(&f);
	}
	pt_app_files_remove(&files);
}

static uint8_t session_input[4096];

static void test_a_session_is_served_by_pf_run(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("AgentSession", dd_slice_u8_make(name_storage, sizeof name_storage));
	uint8_t path_storage[1024];
	const dd_string shot = sys_test_temp_path(t, "agent shot.png", dd_slice_u8_make(path_storage, sizeof path_storage));
	if (shot.len == 0)
	{
		return;
	}
	/* The path as a JSON string: its separators doubled where they are backslashes. */
	char json_path[2048];
	size_t j = 0;
	for (size_t i = 0; i < shot.len && j + 2 < sizeof json_path; ++i)
	{
		if (shot.p[i] == '\\' || shot.p[i] == '"')
		{
			json_path[j++] = '\\';
		}
		json_path[j++] = (char)shot.p[i];
	}
	json_path[j] = '\0';
	const int n = snprintf(
		(char*)session_input, sizeof session_input,
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-06-18\","
		"\"capabilities\":{},\"clientInfo\":{\"name\":\"platform tests\",\"version\":\"1\"}}}\n"
		"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n"
		"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}\n"
		"{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"status\",\"arguments\":{}}}\n"
		"{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"wait_until_idle\","
		"\"arguments\":{}}}\n"
		"{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"screenshot\","
		"\"arguments\":{\"window\":0,\"path\":\"%s\"}}}\n",
		json_path);
	if (!DD_EXPECT(t, n > 0 && (size_t)n < sizeof session_input))
	{
		return;
	}
	/* A screenshot saved to a file is written by the application, which needs the write tier beside capture. */
	const dd_string args[] = {DD_STR("--agent-session-child"), name, DD_STR("-mcp"),
	                          DD_STR("-mcp-allow:capture,write")};
	child_result r = run_child(t, dd_view_string_make(args, 4), dd_view_u8_make(session_input, (size_t)n));
	if (r.ran)
	{
		DD_EXPECT_EQ_U64(t, 0, r.exit_code);
		DD_EXPECT(t, pt_bytes_hold(r.out, "\"id\":1"));
		DD_EXPECT(t, pt_bytes_hold(r.out, "\"result\""));
		DD_EXPECT(t, pt_bytes_hold(r.out, "\"id\":2"));
		DD_EXPECT(t, pt_bytes_hold(r.out, "\"screenshot\""));
		DD_EXPECT(t, pt_bytes_hold(r.out, "\"id\":3"));
		DD_EXPECT(t, pt_bytes_hold(r.out, "1 window"));
		DD_EXPECT(t, pt_bytes_hold(r.out, "\"id\":5"));
		DD_EXPECT(t, pt_bytes_hold(r.out, "saved"));
		DD_EXPECT(t, !pt_bytes_hold(r.out, "\"isError\":true"));
		static uint8_t png[1 << 20];
		const dd_view_u8 bytes = pt_file_read(shot, dd_slice_u8_make(png, sizeof png));
		static const uint8_t signature[8] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
		DD_EXPECT(t, bytes.len > 8 && memcmp(bytes.p, signature, 8) == 0);
	}
	child_done(t, &r);
	remove_what_runs_left(t, name);
}

static void test_a_tool_from_the_command_line(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("AgentTool", dd_slice_u8_make(name_storage, sizeof name_storage));
	const dd_string args[] = {DD_STR("--agent-session-child"), name, DD_STR("-tool:status")};
	child_result r = run_child(t, dd_view_string_make(args, 3), dd_view_u8_make(NULL, 0));
	if (r.ran)
	{
		DD_EXPECT_EQ_U64(t, 0, r.exit_code);
		DD_EXPECT(t, pt_bytes_hold(r.out, "window"));
	}
	child_done(t, &r);
	remove_what_runs_left(t, name);
}

static void test_startup_quit_precedes_the_agent(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("AgentStartupQuit", dd_slice_u8_make(name_storage, sizeof name_storage));
	const dd_string args[] = {DD_STR("--agent-session-child"), name, DD_STR("-tool:status"), DD_STR("--quit-in-start")};
	child_result r = run_child(t, dd_view_string_make(args, 4), dd_view_u8_make(NULL, 0));
	if (r.ran)
	{
		DD_EXPECT_EQ_U64(t, 2, r.exit_code);
		DD_EXPECT_EQ_U64(t, 0, r.out.len);
	}
	child_done(t, &r);
	remove_what_runs_left(t, name);
}

static void test_a_session_reads_the_log(dd_test* t)
{
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("AgentLog", dd_slice_u8_make(name_storage, sizeof name_storage));
	char name_text[128];
	(void)snprintf(name_text, sizeof name_text, "%.*s", (int)name.len, (const char*)name.p);
	static const char input[] =
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-06-18\","
		"\"capabilities\":{},\"clientInfo\":{\"name\":\"platform tests\",\"version\":\"1\"}}}\n"
		"{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n"
		"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\","
		"\"params\":{\"name\":\"log_read\",\"arguments\":{}}}\n";
	const dd_string args[] = {DD_STR("--agent-log-child"), dd_string_cstr(name_text), DD_STR("-mcp"),
	                          DD_STR("-mcp-allow:capture")};
	child_result r = run_child(t, dd_view_string_make(args, 4),
	                           dd_view_u8_make((const uint8_t*)input, sizeof input - 1));
	if (r.ran)
	{
		DD_EXPECT_EQ_U64(t, 0, r.exit_code);
		DD_EXPECT(t, pt_bytes_hold(r.out, "\"id\":2"));
		DD_EXPECT(t, pt_bytes_hold(r.out, "a line from the loop"));
		DD_EXPECT(t, pt_bytes_hold(r.out, "a line from a worker"));
	}
	child_done(t, &r);
	/* The session's settings were held in memory: the application's next run finds none of them. */
	pt_app_files files;
	pt_app_files_init(&files, name);
	pt_fixture f;
	pt_init(&f, t);
	pf_config config = pt_config(&f);
	config.name = name;
	if (DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		pt_app_files_note(&files);
		uint8_t storage[64];
		dd_string kept;
		DD_EXPECT_STATUS(t, DD_NOT_FOUND,
		                 sys_settings_get_text(pf_settings(), dd_string_cstr("agent test"), dd_string_cstr("kept"),
		                                       dd_slice_u8_make(storage, sizeof storage), &kept, NULL));
		/* The child's log is the application's: it holds both lines. */
		static uint8_t log_text[1 << 20];
		const dd_view_u8 previous = pt_file_read(dd_string_cstr(files.previous),
		                                         dd_slice_u8_make(log_text, sizeof log_text));
		DD_EXPECT(t, pt_log_lines(previous, "loop", "a line from the loop") == 1);
		DD_EXPECT(t, pt_log_lines(previous, "worker", "a line from a worker") == 1);
		(void)pt_end(&f);
	}
	pt_app_files_remove(&files);
}

static const dd_test_case cases[] = {
	{"lines", test_lines_in_and_out},
	{"stdout_is_the_protocol", test_standard_output_is_the_protocol},
	{"client_ends", test_the_client_ending_ends_the_run},
	{"tool_once", test_a_tool_called_once_writes_alone},
	{"one_session", test_one_session_at_a_time},
	{"served_by_pf_run", test_a_session_is_served_by_pf_run},
	{"tool_from_the_command_line", test_a_tool_from_the_command_line},
	{"startup_quit_precedes_agent", test_startup_quit_precedes_the_agent},
	{"log", test_a_session_reads_the_log},
};

const dd_test_suite pt_agent_suite = {"platform_agent", cases, sizeof cases / sizeof cases[0]};
