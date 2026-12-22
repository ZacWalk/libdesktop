// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: agent mode, which every application serves. A session is a Model Context Protocol server (-mcp) or one tool
// called from the command line (-tool:). Its generic tools list windows and views, read a view by name and its
// controls by id and name, press, set, select, scroll, type keys, wait, and take screenshots, through the same events
// as input; an application adds tools only for what those cannot reach, as a table. What a tool may do is held to
// tiers the user grants. Long work runs as a job a call waits for. The protocol is JSON-RPC lines, read and written
// through text's bounded JSON; the transport is platform's. docs/mcp.md says what a session does. C17 that also
// compiles as C++.

#ifndef LIBDESKTOP_UI_AGENT_H
#define LIBDESKTOP_UI_AGENT_H

#include "libdesktop/ui/snapshot.h"
#include "libdesktop/text/json_write.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- What a session is started with --------------------------------------------------------------------------- */

/* Where a session's windows are: made when a tool first needs them and kept where nobody sees them; made at once where
   nobody sees them; or made at once on the desktop. */
typedef enum ui_agent_presence
{
	UI_AGENT_PRESENCE_NONE = 0,
	UI_AGENT_PRESENCE_OFFSCREEN,
	UI_AGENT_PRESENCE_VISIBLE
} ui_agent_presence;

/* What a tool or a command needs of the session beyond reading: changing files, pictures of the windows and of the
   user's own, the network, the developer's tools, or opening another program on the user's desktop - or nothing it may
   be given, as a command that ends the session. */
typedef enum ui_agent_tier
{
	UI_AGENT_TIER_READ = 0,
	UI_AGENT_TIER_WRITE,
	UI_AGENT_TIER_CAPTURE,
	UI_AGENT_TIER_NETWORK,
	UI_AGENT_TIER_DEV,
	UI_AGENT_TIER_LAUNCH,
	UI_AGENT_TIER_REFUSED
} ui_agent_tier;

enum
{
	UI_AGENT_TIER_COUNT = UI_AGENT_TIER_REFUSED + 1
};

/* A tier as -mcp-allow names it: empty for read. Static. */
dd_string ui_agent_tier_name(uint32_t tier);

/* What a session may do beyond reading: each the user's to grant, in the client's configuration. */
typedef struct ui_agent_allow
{
	bool write;
	bool capture;
	bool network;
	bool dev;
	bool launch;
} ui_agent_allow;

/* Whether the session may use a tier: reading always, a refused one never. */
bool ui_agent_allows(const ui_agent_allow* allow, uint32_t tier);

enum
{
	UI_AGENT_MAX_PROBLEMS = 8, /* what -mcp-ui and -mcp-allow said that was not understood, at most */
	UI_AGENT_PROBLEM_BYTES = 160,
	UI_AGENT_MAX_ALLOW_FLAGS = 8,
	UI_AGENT_MAX_TOOL_PAIRS = 64,
	UI_AGENT_MAX_WINDOWS = 64, /* the most windows the agent looks at */
	UI_AGENT_MAX_TOOLS = 128
};

typedef struct ui_agent_options
{
	uint32_t presence; /* ui_agent_presence */
	ui_agent_allow allow;
	uint32_t problem_count;
	uint8_t problem_len[UI_AGENT_MAX_PROBLEMS];
	uint8_t problem_text[UI_AGENT_MAX_PROBLEMS][UI_AGENT_PROBLEM_BYTES];
} ui_agent_options;

/* The words of problem index, valid while options is; empty past the last. */
dd_string ui_agent_options_problem(const ui_agent_options* options, uint32_t index);

/* -mcp-ui's value and -mcp-allow's comma-separated tiers, a name matched without regard to case and spaces round it
   ignored. What is not understood is reported, not guessed at, and what is understood is kept. Writes *out whole. */
void ui_agent_parse_options(dd_string ui, dd_string allow, ui_agent_options* out);

/* What a command line asks of agent mode: -mcp, -mcp-ui:<presence>, -mcp-allow:<tiers> (given again, it adds), and
   -tool:<name> followed by its name=value arguments. A switch starts with - or --, or with / where paths are
   Windows'; its name is matched without regard to case. Every string is a view of the argument it came from, which must
   outlive this. */
typedef struct ui_agent_command_line
{
	bool session;
	dd_string ui;
	dd_string allow[UI_AGENT_MAX_ALLOW_FLAGS];
	uint32_t allow_count;
	dd_string tool;
	dd_string tool_arguments[UI_AGENT_MAX_TOOL_PAIRS];
	uint32_t tool_argument_count;
	uint32_t overflow; /* flags and pairs past what the struct holds */
} ui_agent_command_line;

/* One part of a command line, and whether it was agent mode's. Writes *line. */
bool ui_agent_command_line_read(ui_agent_command_line* line, dd_string part);
/* Every part of args, what is not agent mode's passed over. Zeroes *line first. */
void ui_agent_command_line_parse(dd_view_string args, ui_agent_command_line* line);
/* Whether it asks for a session or a tool. */
bool ui_agent_command_line_wanted(const ui_agent_command_line* line);
/* The session's options. A -tool: call may do all it was asked to do: the tool it names, whatever its tier. */
void ui_agent_command_line_options(const ui_agent_command_line* line, ui_agent_options* out);

/* name=value pairs as a tool's JSON arguments - an object - each value read as the input schema types it: a number,
   true or false, a list split at commas, an object as JSON, or text; with no schema, text. The JSON is written into
   storage and *json views it; DD_TOO_SMALL where it does not fit; DD_INVALID_ARGUMENT, with the words in error, where a
   pair or the schema cannot be read; DD_NO_MEMORY where scratch is refused. Working memory is scratch's, restored. */
dd_status ui_agent_tool_arguments_json(dd_string input_schema, dd_view_string pairs, dd_arena* scratch,
                                       dd_slice_u8 storage, dd_string* json, dd_error* error);

/* ---- Keys ----------------------------------------------------------------------------------------------------- */

/* ctrl+, shift+, alt+ and cmd+ in any order before a letter, a digit, a key's name or the character a key types:
   enter, escape, space, tab, backspace, delete, insert, left, right, up, down, home, end, page-up, page-down, apps,
   f1 to f12; comma, period, slash, semicolon, quote, left-bracket, right-bracket, backslash, grave, minus and equals
   (or plus), or the characters themselves, and a character Shift types with Shift; ctrl, shift and alt alone; pause,
   caps-lock, num-lock and scroll-lock; and the keypad's numpad0 to numpad9, add, subtract, multiply, divide and
   decimal. *key is a UI_KEY_* code or a letter's or digit's upper-case ASCII; the modifiers named are added to *mods.
   False for what is no key. */
bool ui_agent_parse_key_chord(dd_string chord, uint16_t* key, uint16_t* mods);
/* The key that types a character on a US keyboard, and whether Shift is held for it; false for one no key types. */
bool ui_agent_key_for_character(uint32_t c, uint16_t* key, bool* shift);

/* ---- The transport and what the agent asks of the windows ----------------------------------------------------- */

/* The transport out, which the platform fills from the process's standard output (and standard error for what is not
   protocol). The lines in are pushed: the platform calls ui_agent_line for each line it reads and ui_agent_ended when
   its input ends, on the loop's thread. */
typedef struct ui_agent_transport
{
	void* ctx;
	/* One protocol message as one line to the client, with no line end of its own, flushed. Any thread, calls taking
	   turns. A -tool: call's result goes through it too. */
	dd_status (*write)(void* ctx, dd_string message);
	/* A line for standard error: a -tool: call's progress and errors, never protocol. Optional. */
	void (*note)(void* ctx, dd_string text);
} ui_agent_transport;

typedef enum ui_agent_window_kind
{
	UI_AGENT_WINDOW_APP = 0,      /* a top-level window; the first is the application's main window */
	UI_AGENT_WINDOW_PRESENTATION, /* what the application shows on another screen */
	UI_AGENT_WINDOW_OTHER         /* a window that draws itself, with no ui */
} ui_agent_window_kind;

/* ui_agent_window_info.flags */
enum
{
	UI_AGENT_WINDOW_VISIBLE = 1,
	UI_AGENT_WINDOW_MINIMISED = 2,
	UI_AGENT_WINDOW_MAXIMISED = 4
};

/* One window as the agent sees it. Its popups and dialogs are surfaces of its ui, which the snapshot holds. */
typedef struct ui_agent_window_info
{
	uint64_t key;   /* the application's key for it */
	ui_window* ui;  /* its ui; null for a window that draws itself */
	uint32_t kind;  /* ui_agent_window_kind */
	uint32_t flags; /* UI_AGENT_WINDOW_* */
	ld_size size;   /* its client area, in pixels */
	ld_rect bounds; /* where it is on the screen, in pixels */
	dd_string title;
} ui_agent_window_info;

/* Where the host lists its windows: the agent's array and its room. */
typedef struct ui_agent_window_info_slice
{
	ui_agent_window_info* p;
	size_t len;
} ui_agent_window_info_slice;

/* What a window is told by window_command. */
enum
{
	UI_AGENT_CMD_RESTORE = 1, /* a minimised or maximised window is brought back */
	UI_AGENT_CMD_MAXIMISE = 2
};

/* A list of text a hook fills: each added string is copied, and lasts as long as the call that asked. */
typedef struct ui_agent_list ui_agent_list;
void ui_agent_list_add(ui_agent_list* list, dd_string text);

/* What the agent asks of the system and the platform's windows, a table the platform fills. Every function is called
   on the loop's thread, between its passes. Those marked optional may be null. */
typedef struct ui_agent_host
{
	void* ctx;
	/* The clock in milliseconds. */
	uint64_t (*now_ms)(void* ctx);
	/* The open windows, oldest first, the main window first, into out: how many it wrote, at most out.len. Titles last
	   until the next call. */
	size_t (*windows)(void* ctx, ui_agent_window_info_slice out);
	/* Gives a window an input as the system gives a person's, in the pixels of the surface it names: the platform
	   routes it through ui_window_input, so its own state follows, keeping its via - UI_VIA_AGENT - by which the window
	   holds the commands it runs to the session's tiers. *handled is what that answered. */
	dd_status (*input)(void* ctx, uint64_t window, const ui_input* input, bool* handled);
	/* Whether no window has anything due to be laid out, drawn or presented, and the mailbox is empty. A timer yet to
	   fire does not count. */
	bool (*caught_up)(void* ctx);
	/* The window's last frame, its popups composited over it, as pixels: its layers drawn by the CPU rasteriser into a
	   BGRA8 picture in arena. DD_INVALID_ARGUMENT before a first frame. */
	dd_status (*screenshot)(void* ctx, uint64_t window, dd_arena* arena, dd_image_view* out);
	/* Brings a minimised or maximised window back, or maximises it: UI_AGENT_CMD_*. */
	dd_status (*window_command)(void* ctx, uint64_t window, uint32_t command);
	/* Resizes the client area, in pixels. */
	dd_status (*window_size)(void* ctx, uint64_t window, ld_size client);
	/* Ends the application: the client closed its input, or a tool asked. */
	void (*quit)(void* ctx, int code);
	/* Optional. Runs one pass of the loop, waiting at most timeout_ms for something to do; false once the run has
	   ended. A -tool: call that waits on a job pumps this until it is answered. */
	bool (*pump)(void* ctx, uint32_t timeout_ms);
	/* Optional. A picture as PNG bytes, in arena. Without it the agent writes an uncompressed PNG. */
	dd_status (*encode_png)(void* ctx, const dd_image_view* image, dd_arena* arena, dd_view_u8* out);
	/* Optional. The system's own description, for status: "Windows 11". Valid until the next call. */
	dd_string (*os)(void* ctx);
	/* Optional. What the platform adds to diagnostics: members of its object into json, which is open, and a line
	   each into text. */
	void (*facts)(void* ctx, txt_json_writer* json, ld_string_buf* text);
	/* Optional. A line for the application's log: where it came from, and what happened. */
	void (*log)(void* ctx, dd_string source, dd_string text);
	/* Optional. Names and values, alternating, for diagnostics' application object: the graphics, the memory. */
	void (*system_facts)(void* ctx, ui_agent_list* names_and_values);
	/* Optional. Whether a file is there, and writing one whole, for a screenshot saved to a path, UTF-8. */
	bool (*file_exists)(void* ctx, dd_string path);
	dd_status (*write_file)(void* ctx, dd_string path, dd_view_u8 bytes);
} ui_agent_host;

/* ---- What the session asks of the application ----------------------------------------------------------------- */

/* What a hook says: members it adds to the JSON object that is open, and the words beside them. */
typedef struct ui_agent_out
{
	txt_json_writer* json;
	ld_string_buf* text;
} ui_agent_out;

/* A topic help offers beside the overview and the tiers; one named overview or tiers takes that topic's place. */
typedef struct ui_agent_topic
{
	dd_string name;
	dd_string text;
} ui_agent_topic;

typedef struct ui_agent_call ui_agent_call;

/* What a tool does. It runs on the loop's thread, at once, and must not block: its arguments have passed its input
   schema and are read through ui_agent_arg_*; it answers by writing the call's result and returning, or by starting a
   job and ui_agent_call_wait for it. */
typedef void (*ui_agent_tool_fn)(void* ctx, ui_agent_call* call);

/* ui_agent_tool.flags: what a client may assume of a tool, as hints; and whether it needs a window made. */
enum
{
	UI_AGENT_TOOL_READ_ONLY = 1,
	UI_AGENT_TOOL_DESTRUCTIVE = 2,
	UI_AGENT_TOOL_IDEMPOTENT = 4,
	UI_AGENT_TOOL_OPEN_WORLD = 8, /* it reaches beyond the machine: the network */
	UI_AGENT_TOOL_NEEDS_WINDOW = 16
};

/* A tool the application adds, as a table: static data that outlives the session. The session offers it where its
   tiers allow it, and otherwise says what would; one named as a generic tool takes its place. */
typedef struct ui_agent_tool
{
	dd_string name; /* letters, digits, '_', '-' and '.', at most 128 */
	dd_string title;
	dd_string description;
	dd_string input_schema;  /* a JSON object; empty: {"type":"object","additionalProperties":false} */
	dd_string output_schema; /* a JSON object; empty: none */
	uint32_t tier;           /* ui_agent_tier */
	uint32_t flags;          /* UI_AGENT_TOOL_* */
	ui_agent_tool_fn run;
	void* ctx;
} ui_agent_tool;

/* What an application tells the agent that only it knows. Every hook may be null: the windows, their views, their
   snapshots and the command table are what the generic tools read, and a command's tier is its table's. */
typedef struct ui_agent_app
{
	void* ctx;
	dd_string name;         /* the server's name; empty: the tables' */
	dd_string version;      /* the server's version; empty: none */
	dd_string instructions; /* guidance for the model on the application as a whole; empty: the default */
	const ui_agent_topic* topics;
	size_t topic_count;
	const ui_agent_tool* tools;
	size_t tool_count;
	/* Makes the window for a session started without one, when a tool first needs it. */
	dd_status (*make_window)(void* ctx, dd_error* error);
	/* Brings what the windows show up to date before they are read: its command states. */
	void (*update)(void* ctx);
	/* What is busy - loading, saving, working out - which wait_until_idle waits out and a screenshot waits for. */
	void (*busy)(void* ctx, ui_agent_list* out);
	/* Whether the windows have caught up with what was just done, beyond what the platform knows. Null: they have. */
	bool (*caught_up)(void* ctx);
	/* More of what status says, into its open object, and a phrase for its summary: "index ready, 3 items". */
	void (*status)(void* ctx, ui_agent_out* out);
	/* What the application shows - its mode, what is selected - into an open object, naming the first `listed` of
	   what it lists, and the same as words: the tools that act answer with it. */
	void (*view)(void* ctx, ui_agent_out* out, size_t listed);
	/* The diagnostics tool's facts, names and values alternating, and its counters, members of the open object. */
	void (*facts)(void* ctx, ui_agent_list* names_and_values);
	void (*counters)(void* ctx, ui_agent_out* out);
	/* The file types the screenshot tool may save as beside PNG, by extension (".jpg", matched without regard to
	   case), and a picture as one's bytes, in arena: encode is given the extension as image_types spells it. */
	const dd_string* image_types;
	size_t image_type_count;
	dd_status (*encode)(void* ctx, const dd_image_view* image, dd_string extension, dd_arena* arena, dd_view_u8* out);
} ui_agent_app;

/* ---- A call, its arguments and its answer --------------------------------------------------------------------- */

/* The words and structure a tool answers with: text for the model; json, where structured, the same as a JSON object
   for a client that reads it; a picture beside them. */
typedef struct ui_agent_result
{
	ld_string_buf text;
	txt_json_writer json;
	bool structured;
	bool is_error;
	dd_view_u8 image;     /* a picture's encoded bytes, which outlive the answer; empty: none */
	dd_string image_type; /* "image/png" */
} ui_agent_result;

/* A result over storage the caller gives: words and structure each bounded, what does not fit cut and said so. */
void ui_agent_result_init(ui_agent_result* result, dd_slice_u8 text_storage, dd_slice_u8 json_storage);
/* Adds words. */
void ui_agent_result_say(ui_agent_result* result, dd_string text);
/* The writer of the structured content. The first call marks the result structured; the tool opens and closes the
   root object itself. */
txt_json_writer* ui_agent_result_json(ui_agent_result* result);
/* An error the model can act on: what failed, why, and what to do. Sets is_error and adds the text. */
void ui_agent_result_fail(ui_agent_result* result, dd_string text);

/* The call's own answer, which a tool writes; valid until the call is answered. */
ui_agent_result* ui_agent_call_result(ui_agent_call* call);
/* The session the call came to: what a tool starts its jobs on and reads its options from. */
struct ui_agent* ui_agent_call_agent(const ui_agent_call* call);
dd_string ui_agent_call_tool(const ui_agent_call* call);
/* Whether the client has cancelled it. */
bool ui_agent_call_cancelled(const ui_agent_call* call);
/* How far it has got, where the client asked to hear: a total of zero is work of unknown size. */
void ui_agent_call_progress(ui_agent_call* call, double done, double total, dd_string message);

/* The arguments, which have passed the tool's input schema, valid only while the tool runs: copy what it keeps. */
bool ui_agent_arg_has(const ui_agent_call* call, dd_string name);
dd_string ui_agent_arg_text(const ui_agent_call* call, dd_string name, dd_string fallback);
bool ui_agent_arg_number(const ui_agent_call* call, dd_string name, double* out);
bool ui_agent_arg_flag(const ui_agent_call* call, dd_string name, bool fallback);
/* A string, or an array of strings, as a list: how many were found, at most out.len written. */
size_t ui_agent_arg_texts(const ui_agent_call* call, dd_string name, dd_slice_string out);
/* A nested value's JSON text, for what the accessors above do not reach; empty where it is absent. */
dd_string ui_agent_arg_json(const ui_agent_call* call, dd_string name);

/* ---- Long work ------------------------------------------------------------------------------------------------ */

/* Long work - a render, a test run - runs as a job, which the call that started it waits for. A job is named by a
   number a stale handle cannot mistake for another's; 0 is none. A call that starts long work answers within its
   wait_s seconds (50 by default) with its result, or with its job and how far it has got; job_wait waits again,
   job_cancel stops it. Jobs are the loop's thread's: a worker hands its result to the loop, which completes the job. */
typedef uint64_t ui_agent_job_id;

typedef struct ui_agent ui_agent;

typedef void (*ui_agent_cancel_fn)(void* ctx);

/* A new job of a tool's; 0 when the session's jobs are all running. */
ui_agent_job_id ui_agent_job_start(ui_agent* agent, dd_string tool);
/* How far it has got, from 0 to 1, or below 0 for work of unknown size; and what it is doing. */
void ui_agent_job_progress(ui_agent* agent, ui_agent_job_id job, double fraction, dd_string message);
/* A line of what it reports, the latest of which a call still waiting is shown. */
void ui_agent_job_output(ui_agent* agent, ui_agent_job_id job, dd_string line);
/* Its answer, copied. Only the first counts. A job keeps a sixteenth of result_bytes, at least 4 KiB, of each of its
   words, its structure and its image: DD_LIMIT where the answer was more, its words cut at a character's boundary, its
   structure or image left out, and the call that waits told so; DD_OK otherwise. A job's result is kept until the
   call waiting on it is answered: a new job never takes its place first. */
dd_status ui_agent_job_complete(ui_agent* agent, ui_agent_job_id job, const ui_agent_result* result);
/* How to stop it: called once, on the loop's thread; the job completes itself, cancelled, if that does not. */
void ui_agent_job_on_cancel(ui_agent* agent, ui_agent_job_id job, ui_agent_cancel_fn cancel, void* ctx);
void ui_agent_job_cancel(ui_agent* agent, ui_agent_job_id job);
bool ui_agent_job_is_done(const ui_agent* agent, ui_agent_job_id job);
/* Answers the call with the job's result once it is done; sooner after the call's wait_s with how far it has got and
   the job to wait on - or, where interruptible, where a dialog shows or a menu opens. Call it from the tool. */
void ui_agent_call_wait(ui_agent_call* call, ui_agent_job_id job, bool interruptible);

/* A condition the agent watches for a call: whether it holds, and what answers once it has held for quiet_ms or
   timeout_ms passed. A static pair of functions and the application's own context. */
typedef bool (*ui_agent_ready_fn)(void* ctx);
typedef void (*ui_agent_answer_fn)(void* ctx, bool ready, ui_agent_result* result);
void ui_agent_call_answer_when(ui_agent_call* call, ui_agent_ready_fn ready, void* ready_ctx, uint32_t quiet_ms,
                               uint32_t timeout_ms, bool interruptible, ui_agent_answer_fn answer, void* answer_ctx);

/* ---- The session ---------------------------------------------------------------------------------------------- */

/* What a session is made from. Zero is the default of every field it can be. */
typedef struct ui_agent_config
{
	ui_agent_options options;
	dd_string name; /* the application's name: the server's, and what status calls it */
	bool console;   /* a -tool: call, run once, rather than a session: ui_agent_run_tool */
	ui_agent_host host;
	ui_agent_transport transport;
	const ui_agent_app* app; /* may be null; its tables outlive the session */
	dd_arena* scratch;       /* where each line's work is done, restored after it: the platform's, growable */
	uint32_t jobs;           /* jobs at once; 0: 16 */
	uint32_t calls;          /* calls waiting at once; 0: 16 */
	uint32_t log_bytes;      /* the log's ring for log_read; 0: 64 KiB */
	uint32_t result_bytes;   /* a result's words and structure, each; 0: 256 KiB */
} ui_agent_config;

/* The block a session made from config needs, in bytes. */
size_t ui_agent_size(const ui_agent_config* config);
/* A session in block, at least ui_agent_size bytes, aligned to 16, which it does not own: the generic tools offered
   where the tiers allow, the application's after them. DD_INVALID_ARGUMENT for a config with no clock, no windows, no
   transport or no scratch. */
dd_status ui_agent_init(dd_slice_u8 block, const ui_agent_config* config, ui_agent** out);
/* A session in a block of its own from alloc, and its end: ui_agent_destroy gives the block back to the same alloc. */
dd_status ui_agent_create(const ui_agent_config* config, const dd_allocator* alloc, ui_agent** out);
/* Cancels every job and answers nothing more. For a session ui_agent_create made, gives its block back to alloc;
   alloc may be null for one ui_agent_init made in the caller's block. */
void ui_agent_destroy(ui_agent* agent, const dd_allocator* alloc);

/* The options it was made with; what -mcp-ui says is the platform's to carry out. */
const ui_agent_options* ui_agent_get_options(const ui_agent* agent);

/* Offers a tool where the session's tiers allow it, and otherwise says what would; one named as a tool offered
   already takes its place. DD_INVALID_ARGUMENT for a name or a schema that is not valid; DD_LIMIT for more than
   UI_AGENT_MAX_TOOLS. The tool is static data, held. */
dd_status ui_agent_add_tool(ui_agent* agent, const ui_agent_tool* tool);
void ui_agent_remove_tool(ui_agent* agent, dd_string name);
/* A tool's input schema, which -tool: types its arguments by; empty for one withheld or missing. */
dd_string ui_agent_tool_schema(const ui_agent* agent, dd_string name);

/* A line the client wrote, valid for the call; and the end of the client's input: its calls are cancelled, none is
   answered, and the application ends. Both on the loop's thread; ctx is the session, so they stand as platform's
   pf_agent callbacks. */
void ui_agent_line(void* ctx, dd_string line);
void ui_agent_ended(void* ctx);
/* A line the application's log wrote, for log_read's ring. On the loop's thread. */
void ui_agent_log_line(void* ctx, dd_string line);

/* Runs the jobs and conditions that wait and answers the calls that are due; in how many milliseconds it next wants a
   pass: about one frame while any call waits, UINT32_MAX when nothing does. Once a pass, after it. */
uint32_t ui_agent_tick(ui_agent* agent);

/* Calls the tool the command line names once, without a session, and gives its result to the transport as one line -
   its structured content as JSON where it has some, else its text - and what it reports on the way to the transport's
   note. A tool that waits is waited for through the host's pump. The exit code: 0 for a result, 1 for an error the tool
   reports, 2 for a call that could not be made. */
int ui_agent_run_tool(ui_agent* agent, const ui_agent_command_line* line);

#ifdef __cplusplus
}
#endif

#endif
