// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: an agent session - a Model Context Protocol server over JSON-RPC lines, or one tool called from the
// command line - its generic tools, which read windows and views through the snapshot and act through the same events
// as input, held to the tiers the user grants; the application's tools beside them; calls that wait on jobs and
// conditions; their results, arguments and progress; and the log's ring.

#include "core.h"

#include "libdesktop/text/base64.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/utf.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>

enum
{
	AGENT_MAGIC = 0x544E4741, /* "AGNT" */
	AGENT_ID = 64,            /* a request id, or a progress token, as JSON */
	AGENT_NAME = 128,
	AGENT_MESSAGE = 160,
	AGENT_OUTPUT = 256,
	AGENT_WAIT_S = 50,
	AGENT_LISTED = 400 /* the nodes a snapshot's words list */
};

typedef enum call_state
{
	CALL_FREE = 0,
	CALL_RUNNING,
	CALL_WAIT_JOB,
	CALL_WAIT_READY
} call_state;

typedef struct agent_job
{
	ui_agent_job_id id;
	uint32_t used;
	uint32_t done;
	uint32_t cancel_called;
	uint32_t is_error;
	uint32_t structured;
	uint32_t text_len;
	uint32_t json_len;
	uint32_t image_len;
	uint32_t cut; /* its result was more than a job keeps: its words were cut, its structure or its image dropped */
	double fraction;
	ui_agent_cancel_fn cancel;
	void* cancel_ctx;
	uint8_t* text;
	uint8_t* json;
	uint8_t* image_buf;
	char image_type[64];
	char tool[AGENT_NAME];
	char message[AGENT_MESSAGE];
	char output[AGENT_OUTPUT];
} agent_job;

struct ui_agent_call
{
	ui_agent* agent;
	uint32_t state;
	uint32_t interruptible;
	uint32_t quiet_ms;
	uint32_t timeout_ms;
	ui_agent_job_id job;
	uint64_t started_ms;
	uint64_t deadline_ms;
	uint64_t ready_since_ms;
	ui_agent_ready_fn ready;
	void* ready_ctx;
	ui_agent_answer_fn answer;
	void* answer_ctx;
	bool has_ready_since;
	bool cancelled;
	bool console;
	const txt_json* doc; /* its arguments, while its tool runs */
	txt_json_node args;
	char id[AGENT_ID];
	char tool[AGENT_NAME];
	char progress[AGENT_ID];
};

struct ui_agent_list
{
	ld_string_buf* text;   /* the words: "name: value" a line each, or the items run together */
	txt_json_writer* json; /* names and values as members of the object open, or items into the array open; null */
	uint32_t count;
	bool pairs; /* names and values alternate */
	uint8_t name_len;
	uint8_t name[128]; /* the name whose value is to come */
};

struct ui_agent
{
	uint32_t magic;
	uint32_t tool_count;
	size_t size;
	const dd_allocator* alloc; /* ui_agent_create's, and the allocation the block lies in */
	void* origin;
	size_t origin_size;
	ui_agent_config config;
	const ui_agent_tool* tools[UI_AGENT_MAX_TOOLS];
	uint32_t job_cap;
	uint32_t call_cap;
	uint32_t job_bytes;
	uint32_t result_bytes;
	uint32_t log_cap;
	uint32_t log_len;
	uint32_t log_head;
	uint32_t ended;
	int exit_code;
	uint32_t answered;
	uint64_t next_job;
	agent_job* jobs;
	ui_agent_call* calls;
	uint8_t* log;
	uint8_t* text_storage;
	uint8_t* json_storage;
	ui_agent_result result;
};

/* ---- Small things --------------------------------------------------------------------------------------------- */

static dd_string cstr(const char* s)
{
	return dd_string_cstr(s);
}

/* A string's bytes for printf's %.*s, never null. */
static const char* sp(dd_string s)
{
	return s.p != NULL ? (const char*)s.p : "";
}

/* s into to as C text: cut at a character's boundary where it does not fit, and ended by a zero. */
static void copy_cstr(dd_slice_u8 to, dd_string s)
{
	size_t n;
	LD_CHECK(to.len != 0);
	n = s.len < to.len - 1 ? s.len : to.len - 1;
	while (n > 0 && n < s.len && (s.p[n] & 0xC0u) == 0x80u)
	{
		n -= 1;
	}
	if (n != 0)
	{
		memcpy(to.p, s.p, n);
	}
	to.p[n] = 0;
}

static uint64_t now_ms(const ui_agent* a)
{
	return a->config.host.now_ms(a->config.host.ctx);
}

static void note(const ui_agent* a, dd_string text)
{
	if (a->config.transport.note != NULL)
	{
		a->config.transport.note(a->config.transport.ctx, text);
	}
}

static bool checked_add_size(size_t a, size_t b, size_t* out)
{
	if (a > SIZE_MAX - b)
	{
		return false;
	}
	*out = a + b;
	return true;
}

static bool checked_mul_size(size_t a, size_t b, size_t* out)
{
	if (a != 0 && b > SIZE_MAX / a)
	{
		return false;
	}
	*out = a * b;
	return true;
}

static bool checked_align16(size_t v, size_t* out)
{
	if (v > SIZE_MAX - 15u)
	{
		return false;
	}
	*out = (v + 15u) & ~(size_t)15u;
	return true;
}

static bool double_to_u32(double v, uint32_t* out)
{
	if (!isfinite(v) || v < 0.0 || v > (double)UINT32_MAX)
	{
		return false;
	}
	*out = (uint32_t)v;
	return true;
}

static bool double_to_u64(double v, uint64_t* out)
{
	if (!isfinite(v) || v < 0.0 || v >= 18446744073709551616.0)
	{
		return false;
	}
	*out = (uint64_t)v;
	return true;
}

static bool double_to_i32(double v, int32_t* out)
{
	if (!isfinite(v) || v < (double)INT32_MIN || v > (double)INT32_MAX)
	{
		return false;
	}
	*out = (int32_t)v;
	return true;
}

static bool double_to_size(double v, size_t* out)
{
	uint64_t u = 0;
	if (!double_to_u64(v, &u))
	{
		return false;
	}
	*out = (size_t)u;
	return (uint64_t)*out == u;
}

static uint32_t clamp_ms(double ms)
{
	if (!isfinite(ms) || ms <= 0.0)
	{
		return 0u;
	}
	if (ms >= (double)UINT32_MAX)
	{
		return UINT32_MAX;
	}
	return (uint32_t)ms;
}

static bool same_text(dd_string a, dd_string b)
{
	size_t i;
	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		uint8_t x = a.p[i] >= 'A' && a.p[i] <= 'Z' ? (uint8_t)(a.p[i] + 32) : a.p[i];
		uint8_t y = b.p[i] >= 'A' && b.p[i] <= 'Z' ? (uint8_t)(b.p[i] + 32) : b.p[i];
		if (x != y)
		{
			return false;
		}
	}
	return true;
}

/* ---- Results -------------------------------------------------------------------------------------------------- */

void ui_agent_result_init(ui_agent_result* result, dd_slice_u8 text_storage, dd_slice_u8 json_storage)
{
	memset(result, 0, sizeof *result);
	result->text = ld_string_buf_make(text_storage);
	txt_json_writer_init(&result->json, json_storage);
}

void ui_agent_result_say(ui_agent_result* result, dd_string text)
{
	ld_string_buf_add(&result->text, text);
}

txt_json_writer* ui_agent_result_json(ui_agent_result* result)
{
	result->structured = true;
	return &result->json;
}

void ui_agent_result_fail(ui_agent_result* result, dd_string text)
{
	result->is_error = true;
	if (result->text.len != 0)
	{
		ld_string_buf_add(&result->text, cstr("\n"));
	}
	ld_string_buf_add(&result->text, text);
}

/* What a tool says, formatted by snprintf into a bounded buffer and added to the result's words. */
typedef struct agent_said
{
	char text[512];
} agent_said;

/* Adds what snprintf wrote into said - n is its answer - to the result's words, cut where it did not fit. */
static void say_said(ui_agent_result* r, const agent_said* said, int n)
{
	if (n > 0)
	{
		ui_agent_result_say(r, dd_string_make((const uint8_t*)said->text,
		                                      (size_t)n < sizeof said->text ? (size_t)n : sizeof said->text - 1));
	}
}

static void say_cstr(ui_agent_result* r, const char* s)
{
	ui_agent_result_say(r, cstr(s));
}

static void say_prefix(ui_agent_result* r, const char* prefix, dd_string s)
{
	ui_agent_result_say(r, cstr(prefix));
	ui_agent_result_say(r, s);
}

static void say_wrapped(ui_agent_result* r, const char* before, dd_string s, size_t max_len, const char* after)
{
	size_t n = s.len < max_len ? s.len : txt_utf8_floor(s, max_len);
	ui_agent_result_say(r, cstr(before));
	ui_agent_result_say(r, dd_string_make(s.p, n));
	ui_agent_result_say(r, cstr(after));
}

static void say_u64(ui_agent_result* r, uint64_t v)
{
	char buf[32];
	int n = snprintf(buf, sizeof buf, "%" PRIu64, v);
	if (n > 0)
	{
		size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
		ui_agent_result_say(r, dd_string_make((const uint8_t*)buf, len));
	}
}

static void say_dims(ui_agent_result* r, int32_t width, int32_t height)
{
	char buf[48];
	int n = snprintf(buf, sizeof buf, "%" PRId32 "x%" PRId32, width, height);
	if (n > 0)
	{
		size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
		ui_agent_result_say(r, dd_string_make((const uint8_t*)buf, len));
	}
}

static void say_count_word(ui_agent_result* r, size_t count, const char* word)
{
	say_u64(r, (uint64_t)count);
	say_cstr(r, " ");
	say_cstr(r, word);
	if (count != 1)
	{
		say_cstr(r, "s");
	}
}

static void say_refused_name(ui_agent_result* r, dd_string name)
{
	ui_agent_result_say(r, name);
	say_cstr(r, " is never run by an agent");
}

static void fail(ui_agent_result* r, const char* text)
{
	ui_agent_result_fail(r, cstr(text));
}

void ui_agent_list_add(ui_agent_list* list, dd_string text)
{
	if (list == NULL || list->text == NULL)
	{
		return;
	}
	if (!list->pairs)
	{
		if (list->count != 0)
		{
			ld_string_buf_add(list->text, cstr(", "));
		}
		ld_string_buf_add(list->text, text);
		if (list->json != NULL)
		{
			txt_json_writer_text(list->json, text);
		}
	}
	else if (list->count % 2 == 0)
	{
		size_t n = text.len < sizeof list->name ? text.len : sizeof list->name;
		if (n != 0)
		{
			memcpy(list->name, text.p, n);
		}
		list->name_len = (uint8_t)n;
		if (list->text->len != 0)
		{
			ld_string_buf_add(list->text, cstr("\n"));
		}
		ld_string_buf_add(list->text, text);
		ld_string_buf_add(list->text, cstr(": "));
	}
	else
	{
		ld_string_buf_add(list->text, text);
		if (list->json != NULL)
		{
			txt_json_writer_member_text(list->json, dd_string_make(list->name, list->name_len), text);
		}
	}
	list->count += 1;
}

/* A list a hook fills: its words into text, and with json its names and values as members, or its items. */
static ui_agent_list list_of(ld_string_buf* text, txt_json_writer* json, bool pairs)
{
	ui_agent_list list;
	memset(&list, 0, sizeof list);
	list.text = text;
	list.json = json;
	list.pairs = pairs;
	return list;
}

/* ---- The session ---------------------------------------------------------------------------------------------- */

typedef struct agent_layout
{
	uint32_t jobs;
	uint32_t calls;
	uint32_t log;
	uint32_t result;
	uint32_t job_bytes;
	size_t at_jobs;
	size_t at_job_storage;
	size_t at_calls;
	size_t at_log;
	size_t at_text;
	size_t at_json;
	size_t size;
} agent_layout;

static bool plan_agent(const ui_agent_config* c, agent_layout* l)
{
	size_t at = 0;
	size_t bytes = 0;
	size_t per_job = 0;
	memset(l, 0, sizeof *l);
	if (c == NULL)
	{
		return false;
	}
	l->jobs = c->jobs != 0 ? c->jobs : 16;
	l->calls = c->calls != 0 ? c->calls : 16;
	l->log = c->log_bytes != 0 ? c->log_bytes : 64u * 1024u;
	l->result = c->result_bytes != 0 ? c->result_bytes : 256u * 1024u;
	l->job_bytes = l->result / 16u < 4096u ? 4096u : l->result / 16u;
	if (!checked_align16(sizeof(ui_agent), &at))
	{
		return false;
	}
	l->at_jobs = at;
	if (!checked_mul_size((size_t)l->jobs, sizeof(agent_job), &bytes) || !checked_add_size(at, bytes, &at) ||
	    !checked_align16(at, &at))
	{
		return false;
	}
	l->at_job_storage = at;
	if (!checked_mul_size((size_t)l->job_bytes, 3u, &per_job) || !checked_mul_size((size_t)l->jobs, per_job, &bytes) ||
	    !checked_add_size(at, bytes, &at) || !checked_align16(at, &at))
	{
		return false;
	}
	l->at_calls = at;
	if (!checked_mul_size((size_t)l->calls, sizeof(ui_agent_call), &bytes) || !checked_add_size(at, bytes, &at) ||
	    !checked_align16(at, &at))
	{
		return false;
	}
	l->at_log = at;
	if (!checked_add_size(at, (size_t)l->log, &at) || !checked_align16(at, &at))
	{
		return false;
	}
	l->at_text = at;
	if (!checked_add_size(at, (size_t)l->result, &at) || !checked_align16(at, &at))
	{
		return false;
	}
	l->at_json = at;
	if (!checked_add_size(at, (size_t)l->result, &at) || !checked_align16(at, &at))
	{
		return false;
	}
	l->size = at;
	return true;
}

size_t ui_agent_size(const ui_agent_config* config)
{
	agent_layout l;
	if (!plan_agent(config, &l))
	{
		return 0;
	}
	return l.size;
}

dd_status ui_agent_init(dd_slice_u8 block, const ui_agent_config* config, ui_agent** out)
{
	agent_layout l;
	ui_agent* a;
	uint32_t i;
	if (out == NULL || config == NULL || config->host.now_ms == NULL || config->host.windows == NULL ||
	    config->transport.write == NULL || config->scratch == NULL || !plan_agent(config, &l))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (block.p == NULL || block.len < l.size || ((uintptr_t)block.p & 15u) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(block.p, 0, l.size);
	a = (ui_agent*)(void*)block.p;
	a->magic = AGENT_MAGIC;
	a->size = l.size;
	a->config = *config;
	a->job_cap = l.jobs;
	a->call_cap = l.calls;
	a->job_bytes = l.job_bytes;
	a->result_bytes = l.result;
	a->log_cap = l.log;
	a->jobs = (agent_job*)(void*)(block.p + l.at_jobs);
	a->calls = (ui_agent_call*)(void*)(block.p + l.at_calls);
	a->log = block.p + l.at_log;
	a->text_storage = block.p + l.at_text;
	a->json_storage = block.p + l.at_json;
	for (i = 0; i < l.jobs; ++i)
	{
		a->jobs[i].text = block.p + l.at_job_storage + (size_t)i * 3u * l.job_bytes;
		a->jobs[i].json = a->jobs[i].text + l.job_bytes;
		a->jobs[i].image_buf = a->jobs[i].json + l.job_bytes;
	}
	a->next_job = 1;
	if (config->app != NULL)
	{
		size_t k;
		for (k = 0; k < config->app->tool_count; ++k)
		{
			(void)ui_agent_add_tool(a, &config->app->tools[k]);
		}
	}
	*out = a;
	return DD_OK;
}

dd_status ui_agent_create(const ui_agent_config* config, const dd_allocator* alloc, ui_agent** out)
{
	agent_layout l;
	size_t alloc_size = 0;
	uint8_t* block;
	uint8_t* aligned;
	dd_status st;
	if (out == NULL || config == NULL || alloc == NULL || !plan_agent(config, &l) ||
	    !checked_add_size(l.size, 16u, &alloc_size))
	{
		return DD_INVALID_ARGUMENT;
	}
	block = (uint8_t*)alloc->alloc(alloc->ctx, alloc_size);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	/* The allocator promises 8: the session lies at the first 16 inside. */
	aligned = (uint8_t*)(((uintptr_t)block + 15u) & ~(uintptr_t)15u);
	st = ui_agent_init(dd_slice_u8_make(aligned, l.size), config, out);
	if (st != DD_OK)
	{
		alloc->free(alloc->ctx, block, alloc_size);
		return st;
	}
	(*out)->alloc = alloc;
	(*out)->origin = block;
	(*out)->origin_size = alloc_size;
	return DD_OK;
}

void ui_agent_destroy(ui_agent* agent, const dd_allocator* alloc)
{
	uint32_t i;
	if (agent == NULL)
	{
		return;
	}
	for (i = 0; i < agent->job_cap; ++i)
	{
		if (agent->jobs[i].used != 0 && agent->jobs[i].done == 0)
		{
			ui_agent_job_cancel(agent, agent->jobs[i].id);
		}
	}
	agent->ended = 1;
	agent->magic = 0;
	if (alloc != NULL && agent->origin != NULL)
	{
		alloc->free(alloc->ctx, agent->origin, agent->origin_size);
	}
}

const ui_agent_options* ui_agent_get_options(const ui_agent* agent)
{
	return &agent->config.options;
}

/* ---- Tools ---------------------------------------------------------------------------------------------------- */

static const char default_schema[] = "{\"type\":\"object\",\"additionalProperties\":false}";

static bool name_ok(dd_string name)
{
	size_t i;
	if (name.len == 0 || name.len > 128)
	{
		return false;
	}
	for (i = 0; i < name.len; ++i)
	{
		uint8_t c = name.p[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
		      c == '.'))
		{
			return false;
		}
	}
	return true;
}

/* A JSON text parsed into scratch, or null. */
static const txt_json* parse_json(dd_arena* scratch, dd_string text)
{
	size_t cap = text.len * 4u + 1024u;
	uint32_t tries;
	for (tries = 0; tries < 3; ++tries)
	{
		uint8_t* p = (uint8_t*)dd_arena_alloc(scratch, cap, 8);
		dd_pack pack;
		const txt_json* doc = NULL;
		dd_status st;
		if (p == NULL)
		{
			return NULL;
		}
		pack = dd_pack_into(dd_slice_u8_make(p, cap));
		st = txt_json_parse(text, scratch, &pack, &doc, NULL);
		if (st == DD_OK)
		{
			return doc;
		}
		if (st != DD_TOO_SMALL)
		{
			return NULL;
		}
		cap = pack.needed + 64u;
	}
	return NULL;
}

dd_status ui_agent_add_tool(ui_agent* agent, const ui_agent_tool* tool)
{
	uint32_t i;
	if (tool == NULL || !name_ok(tool->name) || tool->run == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (tool->input_schema.len != 0)
	{
		dd_arena_mark mark = dd_arena_save(agent->config.scratch);
		const txt_json* doc = parse_json(agent->config.scratch, tool->input_schema);
		bool ok = doc != NULL && txt_json_kind_of(doc, txt_json_root(doc)) == TXT_JSON_OBJECT;
		dd_arena_restore(agent->config.scratch, mark);
		if (!ok)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	for (i = 0; i < agent->tool_count; ++i)
	{
		if (dd_string_eq(agent->tools[i]->name, tool->name))
		{
			agent->tools[i] = tool;
			return DD_OK;
		}
	}
	if (agent->tool_count >= UI_AGENT_MAX_TOOLS)
	{
		return DD_LIMIT;
	}
	agent->tools[agent->tool_count] = tool;
	agent->tool_count += 1;
	return DD_OK;
}

void ui_agent_remove_tool(ui_agent* agent, dd_string name)
{
	uint32_t i;
	for (i = 0; i < agent->tool_count; ++i)
	{
		if (dd_string_eq(agent->tools[i]->name, name))
		{
			memmove(&agent->tools[i], &agent->tools[i + 1],
			        (size_t)(agent->tool_count - i - 1) * sizeof agent->tools[0]);
			agent->tool_count -= 1;
			return;
		}
	}
}

static const ui_agent_tool* generic_tool(dd_string name);
static size_t generic_count(void);
static const ui_agent_tool* generic_at(size_t i);

static const ui_agent_tool* find_tool(const ui_agent* a, dd_string name)
{
	uint32_t i;
	for (i = 0; i < a->tool_count; ++i)
	{
		if (dd_string_eq(a->tools[i]->name, name))
		{
			return a->tools[i];
		}
	}
	return generic_tool(name);
}

static bool allowed(const ui_agent* a, const ui_agent_tool* t)
{
	return ui_agent_allows(&a->config.options.allow, t->tier);
}

static dd_string schema_of(const ui_agent_tool* t)
{
	return t->input_schema.len != 0 ? t->input_schema : cstr(default_schema);
}

dd_string ui_agent_tool_schema(const ui_agent* agent, dd_string name)
{
	const ui_agent_tool* t = find_tool(agent, name);
	if (t == NULL || !allowed(agent, t))
	{
		return dd_string_make(NULL, 0);
	}
	return schema_of(t);
}

/* ---- A call's arguments --------------------------------------------------------------------------------------- */

static txt_json_node arg(const ui_agent_call* call, dd_string name)
{
	if (call->doc == NULL || call->args == TXT_JSON_NONE || txt_json_kind_of(call->doc, call->args) != TXT_JSON_OBJECT)
	{
		return TXT_JSON_NONE;
	}
	return txt_json_find(call->doc, call->args, name);
}

/* A row's key or a command's item, all 64 bits of it: a snapshot writes it as a signed integer, and a double keeps only
   the first 53. 0 where the call gives none. */
static uint64_t arg_key(const ui_agent_call* call, dd_string name)
{
	const txt_json_node node = arg(call, name);
	double number = 0.0;
	uint64_t key = 0;
	if (node == TXT_JSON_NONE)
	{
		return 0;
	}
	if (txt_json_is_uint64(call->doc, node))
	{
		return txt_json_get_uint64(call->doc, node);
	}
	if (txt_json_is_int64(call->doc, node))
	{
		return (uint64_t)txt_json_get_int64(call->doc, node);
	}
	return ui_agent_arg_number(call, name, &number) && double_to_u64(number, &key) ? key : 0;
}

bool ui_agent_arg_has(const ui_agent_call* call, dd_string name)
{
	return arg(call, name) != TXT_JSON_NONE;
}

dd_string ui_agent_arg_text(const ui_agent_call* call, dd_string name, dd_string fallback)
{
	txt_json_node n = arg(call, name);
	if (n == TXT_JSON_NONE || txt_json_kind_of(call->doc, n) != TXT_JSON_STRING)
	{
		return fallback;
	}
	return txt_json_string(call->doc, n);
}

bool ui_agent_arg_number(const ui_agent_call* call, dd_string name, double* out)
{
	txt_json_node n = arg(call, name);
	if (n == TXT_JSON_NONE || txt_json_kind_of(call->doc, n) != TXT_JSON_NUMBER)
	{
		return false;
	}
	*out = txt_json_get_double(call->doc, n);
	return true;
}

bool ui_agent_arg_flag(const ui_agent_call* call, dd_string name, bool fallback)
{
	txt_json_node n = arg(call, name);
	if (n == TXT_JSON_NONE)
	{
		return fallback;
	}
	switch (txt_json_kind_of(call->doc, n))
	{
	case TXT_JSON_TRUE: return true;
	case TXT_JSON_FALSE: return false;
	case TXT_JSON_NULL:
	case TXT_JSON_OBJECT:
	case TXT_JSON_ARRAY:
	case TXT_JSON_STRING:
	case TXT_JSON_NUMBER: return fallback;
	}
	return fallback;
}

size_t ui_agent_arg_texts(const ui_agent_call* call, dd_string name, dd_slice_string out)
{
	txt_json_node n = arg(call, name);
	size_t count;
	size_t i;
	size_t found = 0;
	if (n == TXT_JSON_NONE)
	{
		return 0;
	}
	if (txt_json_kind_of(call->doc, n) == TXT_JSON_STRING)
	{
		if (out.len != 0)
		{
			out.p[0] = txt_json_string(call->doc, n);
		}
		return 1;
	}
	if (txt_json_kind_of(call->doc, n) != TXT_JSON_ARRAY)
	{
		return 0;
	}
	count = txt_json_element_count(call->doc, n);
	for (i = 0; i < count; ++i)
	{
		txt_json_node e = txt_json_element(call->doc, n, i);
		if (txt_json_kind_of(call->doc, e) == TXT_JSON_STRING)
		{
			if (found < out.len)
			{
				out.p[found] = txt_json_string(call->doc, e);
			}
			found += 1;
		}
	}
	return found;
}

static void write_node(txt_json_writer* jw, const txt_json* doc, txt_json_node n, uint32_t depth)
{
	size_t i;
	size_t count;
	if (depth > 64)
	{
		txt_json_writer_null(jw);
		return;
	}
	switch (txt_json_kind_of(doc, n))
	{
	case TXT_JSON_NULL: txt_json_writer_null(jw); return;
	case TXT_JSON_FALSE: txt_json_writer_boolean(jw, false); return;
	case TXT_JSON_TRUE: txt_json_writer_boolean(jw, true); return;
	case TXT_JSON_STRING: txt_json_writer_text(jw, txt_json_string(doc, n)); return;
	case TXT_JSON_NUMBER:
		if (txt_json_is_int64(doc, n))
		{
			txt_json_writer_integer(jw, txt_json_get_int64(doc, n));
		}
		else
		{
			txt_json_writer_number(jw, txt_json_get_double(doc, n));
		}
		return;
	case TXT_JSON_OBJECT:
		count = txt_json_member_count(doc, n);
		txt_json_writer_object(jw);
		for (i = 0; i < count; ++i)
		{
			txt_json_writer_key(jw, txt_json_member_key(doc, n, i));
			write_node(jw, doc, txt_json_member_value(doc, n, i), depth + 1);
		}
		txt_json_writer_end_object(jw);
		return;
	case TXT_JSON_ARRAY:
		count = txt_json_element_count(doc, n);
		txt_json_writer_array(jw);
		for (i = 0; i < count; ++i)
		{
			write_node(jw, doc, txt_json_element(doc, n, i), depth + 1);
		}
		txt_json_writer_end_array(jw);
		return;
	}
}

/* A value as JSON text in scratch; empty where it does not fit. */
static dd_string node_json(dd_arena* scratch, const txt_json* doc, txt_json_node n, size_t cap)
{
	txt_json_writer* jw = (txt_json_writer*)dd_arena_alloc(scratch, sizeof *jw, 8);
	uint8_t* storage = (uint8_t*)dd_arena_alloc(scratch, cap, 1);
	dd_string text;
	if (jw == NULL || storage == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	txt_json_writer_init(jw, dd_slice_u8_make(storage, cap));
	write_node(jw, doc, n, 0);
	return txt_json_writer_finish(jw, &text) == DD_OK ? text : dd_string_make(NULL, 0);
}

dd_string ui_agent_arg_json(const ui_agent_call* call, dd_string name)
{
	txt_json_node n = arg(call, name);
	if (n == TXT_JSON_NONE)
	{
		return dd_string_make(NULL, 0);
	}
	return node_json(call->agent->config.scratch, call->doc, n, 64u * 1024u);
}

ui_agent_result* ui_agent_call_result(ui_agent_call* call)
{
	return &call->agent->result;
}

ui_agent* ui_agent_call_agent(const ui_agent_call* call)
{
	return call->agent;
}

dd_string ui_agent_call_tool(const ui_agent_call* call)
{
	return cstr(call->tool);
}

bool ui_agent_call_cancelled(const ui_agent_call* call)
{
	return call->cancelled;
}

static bool schema_type_matches(const txt_json* doc, txt_json_node value, dd_string type)
{
	const txt_json_kind kind = txt_json_kind_of(doc, value);
	if (dd_string_eq(type, cstr("null")))
	{
		return kind == TXT_JSON_NULL;
	}
	if (dd_string_eq(type, cstr("boolean")))
	{
		return kind == TXT_JSON_TRUE || kind == TXT_JSON_FALSE;
	}
	if (dd_string_eq(type, cstr("object")))
	{
		return kind == TXT_JSON_OBJECT;
	}
	if (dd_string_eq(type, cstr("array")))
	{
		return kind == TXT_JSON_ARRAY;
	}
	if (dd_string_eq(type, cstr("string")))
	{
		return kind == TXT_JSON_STRING;
	}
	if (dd_string_eq(type, cstr("number")))
	{
		return kind == TXT_JSON_NUMBER;
	}
	return dd_string_eq(type, cstr("integer")) && kind == TXT_JSON_NUMBER && txt_json_is_int64(doc, value);
}

static bool schema_accepts_type(const txt_json* schema, txt_json_node rule, const txt_json* doc, txt_json_node value)
{
	const txt_json_node type = txt_json_find(schema, rule, cstr("type"));
	if (type == TXT_JSON_NONE)
	{
		return true;
	}
	if (txt_json_kind_of(schema, type) == TXT_JSON_STRING)
	{
		return schema_type_matches(doc, value, txt_json_string(schema, type));
	}
	if (txt_json_kind_of(schema, type) == TXT_JSON_ARRAY)
	{
		for (size_t i = 0; i < txt_json_element_count(schema, type); ++i)
		{
			const txt_json_node option = txt_json_element(schema, type, i);
			if (txt_json_kind_of(schema, option) == TXT_JSON_STRING &&
			    schema_type_matches(doc, value, txt_json_string(schema, option)))
			{
				return true;
			}
		}
	}
	return false;
}

static bool schema_say(agent_said* why, dd_string name, const char* message)
{
	(void)snprintf(why->text, sizeof why->text, "%.*s %s", (int)(name.len < 60 ? name.len : 60), sp(name), message);
	return false;
}

static bool schema_say_type(const txt_json* schema, txt_json_node rule, dd_string name, agent_said* why)
{
	const txt_json_node type = txt_json_find(schema, rule, cstr("type"));
	if (txt_json_kind_of(schema, type) == TXT_JSON_STRING)
	{
		const dd_string text = txt_json_string(schema, type);
		(void)snprintf(why->text, sizeof why->text, "%.*s is a %.*s", (int)(name.len < 60 ? name.len : 60), sp(name),
		               (int)(text.len < 20 ? text.len : 20), sp(text));
		return false;
	}
	return schema_say(why, name, "has the wrong type");
}

static bool schema_size_limit(const txt_json* schema, txt_json_node rule, const char* name, bool* found, size_t* out)
{
	const txt_json_node limit = txt_json_find(schema, rule, cstr(name));
	*found = limit != TXT_JSON_NONE;
	if (!*found)
	{
		return true;
	}
	const double value = txt_json_get_double(schema, limit);
	if (txt_json_kind_of(schema, limit) != TXT_JSON_NUMBER || !isfinite(value) || value < 0.0 ||
	    value != floor(value) || value > (double)SIZE_MAX)
	{
		return false;
	}
	*out = (size_t)value;
	return true;
}

static bool schema_enum_match(const txt_json* schema, txt_json_node option, const txt_json* doc, txt_json_node value)
{
	const txt_json_kind kind = txt_json_kind_of(doc, value);
	if (txt_json_kind_of(schema, option) != kind)
	{
		return false;
	}
	switch (kind)
	{
	case TXT_JSON_NULL:
	case TXT_JSON_TRUE:
	case TXT_JSON_FALSE: return true;
	case TXT_JSON_STRING: return dd_string_eq(txt_json_string(doc, value), txt_json_string(schema, option));
	case TXT_JSON_NUMBER: return txt_json_get_double(doc, value) == txt_json_get_double(schema, option);
	case TXT_JSON_ARRAY:
	case TXT_JSON_OBJECT: return false;
	}
	return false;
}

static bool schema_check_value(const txt_json* schema, txt_json_node rule, const txt_json* doc, txt_json_node value,
                               dd_string name, uint32_t depth, agent_said* why);

static bool schema_check_object(const txt_json* schema, txt_json_node rule, const txt_json* doc, txt_json_node value,
                                dd_string name, uint32_t depth, agent_said* why)
{
	const txt_json_node properties = txt_json_find(schema, rule, cstr("properties"));
	const txt_json_node required = txt_json_find(schema, rule, cstr("required"));
	const txt_json_node additional = txt_json_find(schema, rule, cstr("additionalProperties"));
	if (required != TXT_JSON_NONE && txt_json_kind_of(schema, required) == TXT_JSON_ARRAY)
	{
		for (size_t i = 0; i < txt_json_element_count(schema, required); ++i)
		{
			const txt_json_node member = txt_json_element(schema, required, i);
			if (txt_json_kind_of(schema, member) == TXT_JSON_STRING &&
			    txt_json_find(doc, value, txt_json_string(schema, member)) == TXT_JSON_NONE)
			{
				return schema_say(why, txt_json_string(schema, member), "is required");
			}
		}
	}
	for (size_t i = 0; i < txt_json_member_count(doc, value); ++i)
	{
		const dd_string key = txt_json_member_key(doc, value, i);
		const txt_json_node member = txt_json_member_value(doc, value, i);
		const txt_json_node property = properties != TXT_JSON_NONE &&
		                                       txt_json_kind_of(schema, properties) == TXT_JSON_OBJECT
		                                   ? txt_json_find(schema, properties, key)
		                                   : TXT_JSON_NONE;
		if (property != TXT_JSON_NONE)
		{
			if (!schema_check_value(schema, property, doc, member, key, depth + 1, why))
			{
				return false;
			}
		}
		else if (additional == TXT_JSON_NONE || txt_json_kind_of(schema, additional) == TXT_JSON_TRUE)
		{
			continue;
		}
		else if (txt_json_kind_of(schema, additional) == TXT_JSON_OBJECT)
		{
			if (!schema_check_value(schema, additional, doc, member, key, depth + 1, why))
			{
				return false;
			}
		}
		else if (txt_json_kind_of(schema, additional) == TXT_JSON_FALSE)
		{
			return schema_say(why, key, "is not an argument of this tool");
		}
		else
		{
			return schema_say(why, name, "has an invalid additionalProperties rule");
		}
	}
	return true;
}

static bool schema_check_value(const txt_json* schema, txt_json_node rule, const txt_json* doc, txt_json_node value,
                               dd_string name, uint32_t depth, agent_said* why)
{
	if (depth >= 512 || txt_json_kind_of(schema, rule) != TXT_JSON_OBJECT)
	{
		return schema_say(why, name, "has an invalid input schema");
	}
	if (!schema_accepts_type(schema, rule, doc, value))
	{
		return schema_say_type(schema, rule, name, why);
	}
	const txt_json_node enum_values = txt_json_find(schema, rule, cstr("enum"));
	if (enum_values != TXT_JSON_NONE)
	{
		bool found = false;
		if (txt_json_kind_of(schema, enum_values) != TXT_JSON_ARRAY)
		{
			return schema_say(why, name, "has an invalid enum");
		}
		for (size_t i = 0; i < txt_json_element_count(schema, enum_values) && !found; ++i)
		{
			found = schema_enum_match(schema, txt_json_element(schema, enum_values, i), doc, value);
		}
		if (!found)
		{
			return schema_say(why, name, "is not one of the allowed values");
		}
	}
	const txt_json_kind kind = txt_json_kind_of(doc, value);
	if (kind == TXT_JSON_NUMBER)
	{
		const double number = txt_json_get_double(doc, value);
		const txt_json_node minimum = txt_json_find(schema, rule, cstr("minimum"));
		const txt_json_node maximum = txt_json_find(schema, rule, cstr("maximum"));
		if ((minimum != TXT_JSON_NONE && txt_json_kind_of(schema, minimum) != TXT_JSON_NUMBER) ||
		    (maximum != TXT_JSON_NONE && txt_json_kind_of(schema, maximum) != TXT_JSON_NUMBER))
		{
			return schema_say(why, name, "has an invalid number range");
		}
		if (minimum != TXT_JSON_NONE && number < txt_json_get_double(schema, minimum))
		{
			return schema_say(why, name, "is below the minimum");
		}
		if (maximum != TXT_JSON_NONE && number > txt_json_get_double(schema, maximum))
		{
			return schema_say(why, name, "is above the maximum");
		}
	}
	else if (kind == TXT_JSON_STRING)
	{
		bool has_minimum = false;
		bool has_maximum = false;
		size_t minimum = 0;
		size_t maximum = 0;
		const size_t length = txt_utf8_count(txt_json_string(doc, value));
		if (!schema_size_limit(schema, rule, "minLength", &has_minimum, &minimum) ||
		    !schema_size_limit(schema, rule, "maxLength", &has_maximum, &maximum))
		{
			return schema_say(why, name, "has an invalid string length");
		}
		if ((has_minimum && length < minimum) || (has_maximum && length > maximum))
		{
			return schema_say(why, name, "is outside its allowed length");
		}
	}
	else if (kind == TXT_JSON_ARRAY)
	{
		bool has_minimum = false;
		bool has_maximum = false;
		size_t minimum = 0;
		size_t maximum = 0;
		const size_t count = txt_json_element_count(doc, value);
		if (!schema_size_limit(schema, rule, "minItems", &has_minimum, &minimum) ||
		    !schema_size_limit(schema, rule, "maxItems", &has_maximum, &maximum))
		{
			return schema_say(why, name, "has an invalid item count");
		}
		if ((has_minimum && count < minimum) || (has_maximum && count > maximum))
		{
			return schema_say(why, name, "is outside its allowed item count");
		}
		const txt_json_node items = txt_json_find(schema, rule, cstr("items"));
		if (items != TXT_JSON_NONE)
		{
			for (size_t i = 0; i < count; ++i)
			{
				if (!schema_check_value(schema, items, doc, txt_json_element(doc, value, i), cstr("item"), depth + 1,
				                        why))
				{
					return false;
				}
			}
		}
	}
	else if (kind == TXT_JSON_OBJECT)
	{
		return schema_check_object(schema, rule, doc, value, name, depth, why);
	}
	return true;
}

/* Whether args pass the tool's schema, recursively. The schema cannot be read - not JSON, not an object, or no room
   to parse it in - passes nothing, and the application's log says so. */
static bool check_args(ui_agent* a, const ui_agent_tool* tool, const txt_json* doc, txt_json_node args, agent_said* why)
{
	const txt_json* schema = parse_json(a->config.scratch, schema_of(tool));
	why->text[0] = 0;
	if (schema == NULL || txt_json_kind_of(schema, txt_json_root(schema)) != TXT_JSON_OBJECT)
	{
		(void)snprintf(why->text, sizeof why->text, "%.*s's input schema could not be read, so it is not called",
		               (int)tool->name.len, sp(tool->name));
		if (a->config.host.log != NULL)
		{
			a->config.host.log(a->config.host.ctx, cstr("agent"), cstr(why->text));
		}
		return false;
	}
	if (args == TXT_JSON_NONE)
	{
		const txt_json_node required = txt_json_find(schema, txt_json_root(schema), cstr("required"));
		if (required != TXT_JSON_NONE && txt_json_kind_of(schema, required) == TXT_JSON_ARRAY &&
		    txt_json_element_count(schema, required) != 0)
		{
			const txt_json_node first = txt_json_element(schema, required, 0);
			return schema_say(why, txt_json_string(schema, first), "is required");
		}
		return true;
	}
	if (txt_json_kind_of(doc, args) != TXT_JSON_OBJECT)
	{
		(void)snprintf(why->text, sizeof why->text, "the arguments are an object");
		return false;
	}
	return schema_check_value(schema, txt_json_root(schema), doc, args, cstr("arguments"), 0, why);
}

/* ---- Writing messages ----------------------------------------------------------------------------------------- */

static txt_json_writer* writer(ui_agent* a, size_t cap)
{
	txt_json_writer* jw = (txt_json_writer*)dd_arena_alloc(a->config.scratch, sizeof *jw, 8);
	uint8_t* storage = (uint8_t*)dd_arena_alloc(a->config.scratch, cap, 1);
	if (jw == NULL || storage == NULL)
	{
		return NULL;
	}
	txt_json_writer_init(jw, dd_slice_u8_make(storage, cap));
	return jw;
}

static void send(ui_agent* a, txt_json_writer* jw)
{
	dd_string text;
	if (jw != NULL && txt_json_writer_finish(jw, &text) == DD_OK)
	{
		(void)a->config.transport.write(a->config.transport.ctx, text);
	}
}

static void begin_reply(txt_json_writer* jw, dd_string id)
{
	txt_json_writer_object(jw);
	txt_json_writer_member_text(jw, cstr("jsonrpc"), cstr("2.0"));
	txt_json_writer_key(jw, cstr("id"));
	if (id.len != 0)
	{
		txt_json_writer_raw(jw, id);
	}
	else
	{
		txt_json_writer_null(jw);
	}
}

static void send_error(ui_agent* a, dd_string id, int64_t code, const char* message)
{
	txt_json_writer* jw = writer(a, 4096);
	if (jw == NULL)
	{
		return;
	}
	begin_reply(jw, id);
	txt_json_writer_key(jw, cstr("error"));
	txt_json_writer_object(jw);
	txt_json_writer_member_integer(jw, cstr("code"), code);
	txt_json_writer_member_text(jw, cstr("message"), cstr(message));
	txt_json_writer_end_object(jw);
	txt_json_writer_end_object(jw);
	send(a, jw);
}

/* A tool's result as MCP's: its words, a picture, its structure. */
static void write_content(ui_agent* a, txt_json_writer* jw, ui_agent_result* r)
{
	dd_string json = dd_string_make(NULL, 0);
	dd_string text = ld_string_buf_text(&r->text);
	if (r->structured && txt_json_writer_finish(&r->json, &json) != DD_OK)
	{
		json = dd_string_make(NULL, 0);
	}
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, cstr("content"));
	txt_json_writer_array(jw);
	txt_json_writer_object(jw);
	txt_json_writer_member_text(jw, cstr("type"), cstr("text"));
	txt_json_writer_member_text(jw, cstr("text"), text.len != 0 ? text : (json.len != 0 ? json : cstr("done")));
	txt_json_writer_end_object(jw);
	if (r->image.len != 0)
	{
		size_t need = txt_base64_encoded_size(r->image.len);
		uint8_t* b64 = (uint8_t*)dd_arena_alloc(a->config.scratch, need + 1, 1);
		size_t written = 0;
		if (b64 != NULL && txt_base64_encode(r->image, dd_slice_u8_make(b64, need + 1), &written) == DD_OK)
		{
			txt_json_writer_object(jw);
			txt_json_writer_member_text(jw, cstr("type"), cstr("image"));
			txt_json_writer_member_text(jw, cstr("data"), dd_string_make(b64, written));
			txt_json_writer_member_text(jw, cstr("mimeType"),
			                            r->image_type.len != 0 ? r->image_type : cstr("image/png"));
			txt_json_writer_end_object(jw);
		}
	}
	txt_json_writer_end_array(jw);
	if (json.len != 0)
	{
		txt_json_writer_key(jw, cstr("structuredContent"));
		txt_json_writer_raw(jw, json);
	}
	txt_json_writer_member_boolean(jw, cstr("isError"), r->is_error);
	txt_json_writer_end_object(jw);
}

static size_t reply_room(const ui_agent* a, const ui_agent_result* r)
{
	return (size_t)a->result_bytes * 3u + r->image.len * 2u + 4096u;
}

/* Answers a call: a response to the client, or - for a -tool: call - its result as one line. */
static void answer(ui_agent* a, ui_agent_call* c, ui_agent_result* r)
{
	txt_json_writer* jw;
	if (c->console)
	{
		dd_string json;
		a->exit_code = r->is_error ? 1 : 0;
		a->answered = 1;
		if (r->structured && txt_json_writer_finish(&r->json, &json) == DD_OK)
		{
			(void)a->config.transport.write(a->config.transport.ctx, json);
		}
		else
		{
			(void)a->config.transport.write(a->config.transport.ctx, ld_string_buf_text(&r->text));
		}
		return;
	}
	jw = writer(a, reply_room(a, r));
	if (jw == NULL)
	{
		send_error(a, cstr(c->id), -32603, "the result does not fit in the session's memory");
		return;
	}
	begin_reply(jw, cstr(c->id));
	txt_json_writer_key(jw, cstr("result"));
	write_content(a, jw, r);
	txt_json_writer_end_object(jw);
	send(a, jw);
}

void ui_agent_call_progress(ui_agent_call* call, double done, double total, dd_string message)
{
	ui_agent* a = call->agent;
	txt_json_writer* jw;
	dd_arena_mark mark;
	if (call->progress[0] == 0 || call->console)
	{
		if (call->console && message.len != 0)
		{
			note(a, message);
		}
		return;
	}
	mark = dd_arena_save(a->config.scratch);
	jw = writer(a, 4096);
	if (jw != NULL)
	{
		txt_json_writer_object(jw);
		txt_json_writer_member_text(jw, cstr("jsonrpc"), cstr("2.0"));
		txt_json_writer_member_text(jw, cstr("method"), cstr("notifications/progress"));
		txt_json_writer_key(jw, cstr("params"));
		txt_json_writer_object(jw);
		txt_json_writer_key(jw, cstr("progressToken"));
		txt_json_writer_raw(jw, cstr(call->progress));
		txt_json_writer_member_number(jw, cstr("progress"), done);
		if (total > 0.0)
		{
			txt_json_writer_member_number(jw, cstr("total"), total);
		}
		if (message.len != 0)
		{
			txt_json_writer_member_text(jw, cstr("message"), message);
		}
		txt_json_writer_end_object(jw);
		txt_json_writer_end_object(jw);
		send(a, jw);
	}
	dd_arena_restore(a->config.scratch, mark);
}

/* ---- Jobs ----------------------------------------------------------------------------------------------------- */

static agent_job* job_of(const ui_agent* a, ui_agent_job_id id)
{
	uint32_t i;
	for (i = 0; i < a->job_cap && id != 0; ++i)
	{
		if (a->jobs[i].used != 0 && a->jobs[i].id == id)
		{
			return &a->jobs[i];
		}
	}
	return NULL;
}

/* Whether a call waits on job: its result is kept until the call is answered. */
static bool job_awaited(const ui_agent* a, ui_agent_job_id job)
{
	for (uint32_t i = 0; i < a->call_cap; ++i)
	{
		if (a->calls[i].state == CALL_WAIT_JOB && a->calls[i].job == job)
		{
			return true;
		}
	}
	return false;
}

ui_agent_job_id ui_agent_job_start(ui_agent* agent, dd_string tool)
{
	agent_job* free_job = NULL;
	agent_job* oldest_done = NULL;
	uint32_t i;
	for (i = 0; i < agent->job_cap; ++i)
	{
		agent_job* j = &agent->jobs[i];
		if (j->used == 0 && free_job == NULL)
		{
			free_job = j;
		}
		if (j->used != 0 && j->done != 0 && (oldest_done == NULL || j->id < oldest_done->id) &&
		    !job_awaited(agent, j->id))
		{
			oldest_done = j;
		}
	}
	if (free_job == NULL)
	{
		free_job = oldest_done;
	}
	if (free_job == NULL)
	{
		return 0;
	}
	{
		uint8_t* text = free_job->text;
		uint8_t* json = free_job->json;
		uint8_t* image_buf = free_job->image_buf;
		memset(free_job, 0, sizeof *free_job);
		free_job->text = text;
		free_job->json = json;
		free_job->image_buf = image_buf;
	}
	free_job->used = 1;
	free_job->id = agent->next_job;
	free_job->fraction = -1.0;
	agent->next_job += 1;
	copy_cstr(dd_slice_u8_make((uint8_t*)free_job->tool, sizeof free_job->tool), tool);
	return free_job->id;
}

void ui_agent_job_progress(ui_agent* agent, ui_agent_job_id job, double fraction, dd_string message)
{
	agent_job* j = job_of(agent, job);
	if (j != NULL && j->done == 0)
	{
		j->fraction = fraction;
		copy_cstr(dd_slice_u8_make((uint8_t*)j->message, sizeof j->message), message);
	}
}

void ui_agent_job_output(ui_agent* agent, ui_agent_job_id job, dd_string line)
{
	agent_job* j = job_of(agent, job);
	if (j != NULL && j->done == 0)
	{
		copy_cstr(dd_slice_u8_make((uint8_t*)j->output, sizeof j->output), line);
	}
}

dd_status ui_agent_job_complete(ui_agent* agent, ui_agent_job_id job, const ui_agent_result* result)
{
	agent_job* j = job_of(agent, job);
	dd_string text;
	dd_string json = {0};
	bool structured;
	bool image;
	if (j == NULL || j->done != 0)
	{
		return DD_OK;
	}
	text = ld_string_buf_text(&result->text);
	j->cut = 0;
	j->text_len = (uint32_t)(text.len < agent->job_bytes ? text.len : agent->job_bytes);
	if (j->text_len < text.len)
	{
		/* Cut at a character's boundary. */
		while (j->text_len > 0 && ((uint8_t)text.p[j->text_len] & 0xC0u) == 0x80u)
		{
			j->text_len -= 1;
		}
		j->cut = 1;
	}
	if (j->text_len != 0)
	{
		memcpy(j->text, text.p, j->text_len);
	}
	j->json_len = 0;
	j->structured = 0;
	structured = result->structured && txt_json_writer_finish(&result->json, &json) == DD_OK;
	if (structured && json.len > agent->job_bytes)
	{
		j->cut = 1;
	}
	else if (structured)
	{
		memcpy(j->json, json.p, json.len);
		j->json_len = (uint32_t)json.len;
		j->structured = 1;
	}
	j->is_error = result->is_error ? 1u : 0u;
	j->image_len = 0;
	j->image_type[0] = 0;
	image = result->image.len != 0 && result->image.p != NULL;
	if (image && result->image.len > agent->job_bytes)
	{
		j->cut = 1;
	}
	else if (image)
	{
		memcpy(j->image_buf, result->image.p, result->image.len);
		j->image_len = (uint32_t)result->image.len;
		copy_cstr(dd_slice_u8_make((uint8_t*)j->image_type, sizeof j->image_type), result->image_type);
	}
	j->done = 1;
	j->fraction = 1.0;
	return j->cut != 0 ? DD_LIMIT : DD_OK;
}

void ui_agent_job_on_cancel(ui_agent* agent, ui_agent_job_id job, ui_agent_cancel_fn cancel, void* ctx)
{
	agent_job* j = job_of(agent, job);
	if (j != NULL)
	{
		j->cancel = cancel;
		j->cancel_ctx = ctx;
	}
}

void ui_agent_job_cancel(ui_agent* agent, ui_agent_job_id job)
{
	agent_job* j = job_of(agent, job);
	if (j == NULL || j->done != 0)
	{
		return;
	}
	if (j->cancel != NULL && j->cancel_called == 0)
	{
		j->cancel_called = 1;
		j->cancel(j->cancel_ctx);
	}
	if (j->done == 0)
	{
		ui_agent_result r;
		uint8_t text[64];
		uint8_t json[16];
		ui_agent_result_init(&r, dd_slice_u8_make(text, sizeof text), dd_slice_u8_make(json, sizeof json));
		ui_agent_result_fail(&r, cstr("cancelled"));
		(void)ui_agent_job_complete(agent, job, &r);
	}
}

bool ui_agent_job_is_done(const ui_agent* agent, ui_agent_job_id job)
{
	const agent_job* j = job_of(agent, job);
	return j == NULL || j->done != 0;
}

/* ---- Calls that wait ------------------------------------------------------------------------------------------ */

static ui_agent_call* call_new(ui_agent* a)
{
	uint32_t i;
	for (i = 0; i < a->call_cap; ++i)
	{
		if (a->calls[i].state == CALL_FREE)
		{
			memset(&a->calls[i], 0, sizeof a->calls[i]);
			a->calls[i].agent = a;
			a->calls[i].state = CALL_RUNNING;
			a->calls[i].args = TXT_JSON_NONE;
			a->calls[i].started_ms = now_ms(a);
			return &a->calls[i];
		}
	}
	return NULL;
}

void ui_agent_call_wait(ui_agent_call* call, ui_agent_job_id job, bool interruptible)
{
	double wait_s = AGENT_WAIT_S;
	uint64_t now = now_ms(call->agent);
	uint64_t wait_ms = 0;
	(void)ui_agent_arg_number(call, cstr("wait_s"), &wait_s);
	if (!isfinite(wait_s) || wait_s < 0.0)
	{
		wait_s = 0.0;
	}
	else if (wait_s > 86400.0)
	{
		wait_s = 86400.0;
	}
	wait_ms = (uint64_t)(wait_s * 1000.0);
	call->state = CALL_WAIT_JOB;
	call->job = job;
	call->interruptible = interruptible ? 1u : 0u;
	call->deadline_ms = now <= UINT64_MAX - wait_ms ? now + wait_ms : UINT64_MAX;
}

void ui_agent_call_answer_when(ui_agent_call* call, ui_agent_ready_fn ready, void* ready_ctx, uint32_t quiet_ms,
                               uint32_t timeout_ms, bool interruptible, ui_agent_answer_fn answer_fn, void* answer_ctx)
{
	call->state = CALL_WAIT_READY;
	call->ready = ready;
	call->ready_ctx = ready_ctx;
	call->quiet_ms = quiet_ms;
	call->timeout_ms = timeout_ms;
	call->interruptible = interruptible ? 1u : 0u;
	call->answer = answer_fn;
	call->answer_ctx = answer_ctx;
	call->ready_since_ms = 0;
	call->has_ready_since = false;
}

static size_t host_windows(ui_agent* a, ui_agent_window_info_slice out)
{
	size_t n = a->config.host.windows(a->config.host.ctx, out);
	return n < out.len ? n : out.len;
}

/* Whether a dialog shows or a menu is open in any window: what interrupts a call that may be. */
static bool interrupted(ui_agent* a)
{
	ui_agent_window_info infos[UI_AGENT_MAX_WINDOWS];
	size_t n = host_windows(a, (ui_agent_window_info_slice){infos, UI_AGENT_MAX_WINDOWS});
	size_t i;
	for (i = 0; i < n; ++i)
	{
		const ui_window* w = infos[i].ui;
		uint32_t k;
		if (w == NULL)
		{
			continue;
		}
		for (k = 0; k < w->config.popups; ++k)
		{
			const ui_popup_rt* p = &w->popups[k];
			if (p->used != 0 && p->closing == 0 &&
			    (p->kind == (uint32_t)UI_POPUP_DIALOG || p->kind == (uint32_t)UI_POPUP_MENU))
			{
				return true;
			}
		}
	}
	return false;
}

static void begin_result(ui_agent* a)
{
	ui_agent_result_init(&a->result, dd_slice_u8_make(a->text_storage, a->result_bytes),
	                     dd_slice_u8_make(a->json_storage, a->result_bytes));
}

/* Answers a call waiting on a job: the job's result, or how far it has got and the job to wait on. */
static void answer_job(ui_agent* a, ui_agent_call* c, bool early)
{
	agent_job* j = job_of(a, c->job);
	ui_agent_result* r = &a->result;
	begin_result(a);
	if (j != NULL && j->done != 0)
	{
		ui_agent_result_say(r, dd_string_make(j->text, j->text_len));
		if (j->cut != 0)
		{
			say_cstr(r, "\n(the job's result was more than a job keeps: what did not fit was left out)");
		}
		if (j->structured != 0)
		{
			txt_json_writer_raw(ui_agent_result_json(r), dd_string_make(j->json, j->json_len));
		}
		r->is_error = j->is_error != 0;
		r->image = j->image_len != 0 ? dd_view_u8_make(j->image_buf, j->image_len) : dd_view_u8_make(NULL, 0);
		r->image_type = j->image_type[0] != 0 ? cstr(j->image_type) : dd_string_make(NULL, 0);
	}
	else
	{
		txt_json_writer* jw = ui_agent_result_json(r);
		say_cstr(r, "job ");
		say_u64(r, (uint64_t)c->job);
		say_cstr(r, " (");
		say_cstr(r, j != NULL ? j->tool : "?");
		say_cstr(r, ") is still running");
		if (early)
		{
			say_cstr(r, ", interrupted by a dialog or a menu");
		}
		if (j != NULL && j->fraction >= 0.0)
		{
			agent_said said;
			const int len = snprintf(said.text, sizeof said.text, ": %.0f%% done", j->fraction * 100.0);
			say_said(r, &said, len);
		}
		if (j != NULL && j->message[0] != 0)
		{
			say_prefix(r, ", ", cstr(j->message));
		}
		if (j != NULL && j->output[0] != 0)
		{
			say_prefix(r, "\nlast output: ", cstr(j->output));
		}
		say_cstr(r, "\ncall job_wait with job=");
		say_u64(r, (uint64_t)c->job);
		say_cstr(r, " to wait again, or job_cancel to stop it.");
		txt_json_writer_object(jw);
		txt_json_writer_member_integer(jw, cstr("job"), (int64_t)c->job);
		txt_json_writer_member_boolean(jw, cstr("done"), false);
		txt_json_writer_member_number(jw, cstr("progress"), j != NULL ? j->fraction : -1.0);
		txt_json_writer_end_object(jw);
	}
	answer(a, c, r);
	c->state = CALL_FREE;
}

uint32_t ui_agent_tick(ui_agent* agent)
{
	uint32_t i;
	bool waiting = false;
	uint64_t now = now_ms(agent);
	for (i = 0; i < agent->call_cap; ++i)
	{
		ui_agent_call* c = &agent->calls[i];
		dd_arena_mark mark;
		if (c->state != CALL_WAIT_JOB && c->state != CALL_WAIT_READY)
		{
			continue;
		}
		if (c->cancelled)
		{
			c->state = CALL_FREE;
			continue;
		}
		mark = dd_arena_save(agent->config.scratch);
		if (c->state == CALL_WAIT_JOB)
		{
			bool done = ui_agent_job_is_done(agent, c->job);
			bool early = !done && c->interruptible != 0 && interrupted(agent);
			if (done || early || now >= c->deadline_ms)
			{
				answer_job(agent, c, early);
			}
		}
		else
		{
			bool ready = c->ready != NULL && c->ready(c->ready_ctx);
			bool timed_out = now >= c->started_ms && (now - c->started_ms) >= (uint64_t)c->timeout_ms;
			bool early = !ready && c->interruptible != 0 && interrupted(agent);
			bool quiet_met = false;
			if (ready && !c->has_ready_since)
			{
				c->ready_since_ms = now;
				c->has_ready_since = true;
			}
			if (!ready)
			{
				c->ready_since_ms = 0;
				c->has_ready_since = false;
			}
			quiet_met = ready && c->has_ready_since && now >= c->ready_since_ms &&
			            (now - c->ready_since_ms) >= (uint64_t)c->quiet_ms;
			if (quiet_met || timed_out || early)
			{
				begin_result(agent);
				if (c->answer != NULL)
				{
					c->answer(c->answer_ctx, ready, &agent->result);
				}
				answer(agent, c, &agent->result);
				c->state = CALL_FREE;
			}
		}
		dd_arena_restore(agent->config.scratch, mark);
		waiting = waiting || c->state != CALL_FREE;
	}
	return waiting ? 16u : UINT32_MAX;
}

/* ---- Windows, views and controls ------------------------------------------------------------------------------ */

typedef struct target
{
	ui_agent_window_info info;
	ui_window* w;
	ui_view* view;
	uint32_t id;
} target;

static size_t windows(ui_agent* a, ui_agent_window_info_slice out)
{
	size_t n = host_windows(a, out);
	if (n == 0 && a->config.app != NULL && a->config.app->make_window != NULL)
	{
		dd_error e;
		if (a->config.app->make_window(a->config.app->ctx, &e) == DD_OK)
		{
			n = host_windows(a, out);
		}
	}
	return n;
}

/* The tiers the session grants, a bit each, as a window holds them (ui_window_set_agent_tiers). */
static uint32_t tiers_of(const ui_agent_allow* allow)
{
	uint32_t tiers = 1u << UI_AGENT_TIER_READ;
	uint32_t tier;
	for (tier = (uint32_t)UI_AGENT_TIER_WRITE; tier < (uint32_t)UI_AGENT_TIER_REFUSED; ++tier)
	{
		if (ui_agent_allows(allow, tier))
		{
			tiers |= 1u << tier;
		}
	}
	return tiers;
}

/* Whether the session may run command c, else the result failed saying which tier would let it. */
static bool command_allowed(ui_agent* a, const ui_command* c)
{
	dd_string tier;
	if (c == NULL || ui_agent_allows(&a->config.options.allow, c->tier))
	{
		return true;
	}
	tier = ui_agent_tier_name(c->tier);
	if (c->tier >= (uint8_t)UI_AGENT_TIER_REFUSED)
	{
		say_refused_name(&a->result, c->name);
	}
	else
	{
		ui_agent_result_say(&a->result, c->name);
		say_prefix(&a->result, " needs the ", tier);
		say_prefix(&a->result, " tier: -mcp-allow:", tier);
	}
	a->result.is_error = true;
	return false;
}

/* Whether what was just done ran into a command the session's tiers refuse - the window refused it - and then the
   result says so. */
static bool refused(ui_agent* a, ui_window* w)
{
	uint32_t command = ui_window_agent_refused(w);
	const ui_command* c;
	if (command == 0)
	{
		return false;
	}
	c = ui_app_command(ui_window_tables(w), command);
	if (command == (uint32_t)UI_CMD_CLOSE)
	{
		say_refused_name(&a->result, c != NULL && c->name.len != 0 ? c->name : cstr("close"));
	}
	else if (c != NULL)
	{
		(void)command_allowed(a, c);
	}
	else
	{
		say_refused_name(&a->result, cstr("command"));
	}
	a->result.is_error = true;
	return true;
}

/* The window the call names (its "window", from 0; the main window), or false with the result failed. It is told the
   session's tiers before anything is done to it. */
static bool window_of(ui_agent_call* call, target* t)
{
	ui_agent* a = call->agent;
	ui_agent_window_info infos[UI_AGENT_MAX_WINDOWS];
	size_t n = windows(a, (ui_agent_window_info_slice){infos, UI_AGENT_MAX_WINDOWS});
	double index = 0.0;
	size_t idx = 0;
	(void)ui_agent_arg_number(call, cstr("window"), &index);
	memset(t, 0, sizeof *t);
	if (!double_to_size(index, &idx) || idx >= n)
	{
		fail(&a->result, n == 0 ? "there is no window yet" : "no such window: list_windows lists them");
		return false;
	}
	t->info = infos[idx];
	t->w = t->info.ui;
	if (t->w == NULL)
	{
		fail(&a->result, "that window draws itself: it has no views to read");
		return false;
	}
	ui_window_set_agent_tiers(t->w, tiers_of(&a->config.options.allow));
	(void)ui_window_agent_refused(t->w);
	return true;
}

static ui_view* view_named(ui_window* w, dd_string name)
{
	ui_view* v;
	uint32_t i;
	if (name.len == 0)
	{
		if (w->focus != NULL)
		{
			return w->focus;
		}
		for (i = 0; i < w->slot_count; ++i)
		{
			if (w->slots[i].view != NULL)
			{
				return w->slots[i].view;
			}
		}
		return NULL;
	}
	v = ui_window_find(w, name);
	if (v != NULL)
	{
		return v;
	}
	{
		uint32_t number = 0;
		size_t k;
		for (k = 0; k < name.len; ++k)
		{
			if (name.p[k] < '0' || name.p[k] > '9')
			{
				return NULL;
			}
			number = number * 10u + (uint32_t)(name.p[k] - '0');
		}
		return ui_core_view(w, number);
	}
}

static const ui_snapshot* take_snapshot(ui_agent* a, ui_window* w)
{
	dd_arena* scratch = a->config.scratch;
	size_t cap = 256u * 1024u;
	uint32_t tries;
	for (tries = 0; tries < 4; ++tries)
	{
		uint8_t* p = (uint8_t*)dd_arena_alloc(scratch, cap, 8);
		dd_pack pack;
		const ui_snapshot* s = NULL;
		dd_status st;
		if (p == NULL)
		{
			return NULL;
		}
		pack = dd_pack_into(dd_slice_u8_make(p, cap));
		st = ui_window_snapshot(w, &pack, &s);
		if (st == DD_OK)
		{
			return s;
		}
		if (st != DD_TOO_SMALL)
		{
			return NULL;
		}
		cap = pack.needed + 1024u;
	}
	return NULL;
}

/* The control the call names in its view: "id", or "name" found in the snapshot. */
static bool control_of(ui_agent_call* call, target* t)
{
	ui_agent* a = call->agent;
	double id = 0.0;
	dd_string name = ui_agent_arg_text(call, cstr("name"), dd_string_make(NULL, 0));
	t->view = view_named(t->w, ui_agent_arg_text(call, cstr("view"), dd_string_make(NULL, 0)));
	if (t->view == NULL)
	{
		fail(&a->result, "no such view: snapshot names them");
		return false;
	}
	if (ui_agent_arg_number(call, cstr("id"), &id))
	{
		uint32_t cid = 0;
		if (!double_to_u32(id, &cid))
		{
			fail(&a->result, "invalid control id");
			return false;
		}
		t->id = cid;
		return true;
	}
	if (name.len != 0)
	{
		const ui_snapshot* s = take_snapshot(a, t->w);
		const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
		size_t i;
		for (i = 0; i < nodes.len; ++i)
		{
			if (nodes.p[i].view == t->view->index && nodes.p[i].id != 0 &&
			    same_text(ui_snapshot_string(s, nodes.p[i].name), name))
			{
				t->id = nodes.p[i].id;
				return true;
			}
		}
		fail(&a->result, "no control of that name in the view: snapshot names them");
		return false;
	}
	t->id = 0;
	return true;
}

/* ---- The snapshot as words and JSON --------------------------------------------------------------------------- */

static void state_words(ui_agent_result* r, uint64_t state)
{
	static const struct
	{
		uint64_t bit;
		const char* word;
	} words[] = {
		{UI_STATE_DISABLED, "disabled"},   {UI_STATE_FOCUSED, "focused"},   {UI_STATE_CHECKED, "checked"},
		{UI_STATE_MIXED, "mixed"},         {UI_STATE_SELECTED, "selected"}, {UI_STATE_EXPANDED, "expanded"},
		{UI_STATE_READ_ONLY, "read-only"}, {UI_STATE_INVALID, "invalid"},   {UI_STATE_BUSY, "busy"},
		{UI_STATE_MODAL, "modal"},         {UI_STATE_BLOCKED, "blocked"},   {UI_STATE_OFFSCREEN, "offscreen"},
	};
	size_t i;
	for (i = 0; i < sizeof words / sizeof words[0]; ++i)
	{
		if ((state & words[i].bit) != 0)
		{
			say_prefix(r, " ", cstr(words[i].word));
		}
	}
}

static void list_snapshot(ui_agent* a, const ui_snapshot* s, const ui_view* only)
{
	ui_agent_result* r = &a->result;
	txt_json_writer* jw = ui_agent_result_json(r);
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(s);
	dd_arena_mark mark = dd_arena_save(a->config.scratch);
	uint32_t* depths = nodes.len != 0 ? (uint32_t*)dd_arena_array(a->config.scratch, nodes.len, sizeof(uint32_t), 4)
	                                  : NULL;
	size_t listed = 0;
	size_t i;
	txt_json_writer_object(jw);
	txt_json_writer_member_text(jw, cstr("window"), ui_snapshot_string(s, s->title));
	txt_json_writer_key(jw, cstr("nodes"));
	txt_json_writer_array(jw);
	for (i = 0; i < nodes.len; ++i)
	{
		const ui_snapshot_node* n = &nodes.p[i];
		uint32_t d = 0;
		dd_string name = ui_snapshot_string(s, n->name);
		dd_string text = ui_snapshot_string(s, n->text);
		dd_string hint = ui_snapshot_string(s, n->hint);
		if (n->parent != UINT32_MAX && n->parent < i)
		{
			if (depths != NULL)
			{
				d = depths[n->parent] + 1u;
			}
			else
			{
				uint32_t cur = n->parent;
				d = 1u;
				while (d < 64u && cur < i && nodes.p[cur].parent != UINT32_MAX && nodes.p[cur].parent < cur)
				{
					cur = nodes.p[cur].parent;
					d += 1u;
				}
			}
		}
		if (depths != NULL)
		{
			depths[i] = d;
		}
		if (only != NULL && n->view != only->index)
		{
			continue;
		}
		if (listed < AGENT_LISTED)
		{
			uint32_t k;
			for (k = 0; k < d && k < 12; ++k)
			{
				say_cstr(r, "  ");
			}
			ui_agent_result_say(r, ui_role_name(n->role));
			if (name.len != 0)
			{
				say_wrapped(r, " \"", name, 80, "\"");
			}
			if (text.len != 0)
			{
				say_wrapped(r, " = \"", text, 80, "\"");
			}
			say_cstr(r, " [view ");
			say_u64(r, n->view);
			say_cstr(r, " id ");
			say_u64(r, n->id);
			say_cstr(r, "]");
			if (n->key != 0)
			{
				say_cstr(r, " key ");
				say_u64(r, (uint64_t)n->key);
			}
			if (n->max > n->min || n->value != 0.0)
			{
				agent_said said;
				const int len = snprintf(said.text, sizeof said.text, " value %g", n->value);
				say_said(r, &said, len);
			}
			state_words(r, n->state);
			if (hint.len != 0)
			{
				say_wrapped(r, " (", hint, 40, ")");
			}
			say_cstr(r, "\n");
			txt_json_writer_object(jw);
			txt_json_writer_member_integer(jw, cstr("view"), n->view);
			txt_json_writer_member_integer(jw, cstr("id"), n->id);
			txt_json_writer_member_text(jw, cstr("role"), ui_role_name(n->role));
			txt_json_writer_member_text(jw, cstr("name"), name);
			if (text.len != 0)
			{
				txt_json_writer_member_text(jw, cstr("text"), text);
			}
			if (n->key != 0)
			{
				txt_json_writer_member_integer(jw, cstr("key"), (int64_t)n->key);
			}
			txt_json_writer_member_number(jw, cstr("value"), n->value);
			txt_json_writer_member_integer(jw, cstr("state"), (int64_t)n->state);
			txt_json_writer_member_integer(jw, cstr("actions"), (int64_t)n->actions);
			txt_json_writer_member_integer(jw, cstr("depth"), d);
			txt_json_writer_end_object(jw);
		}
		listed += 1;
	}
	txt_json_writer_end_array(jw);
	txt_json_writer_member_integer(jw, cstr("count"), (int64_t)listed);
	txt_json_writer_end_object(jw);
	if (listed > AGENT_LISTED)
	{
		say_cstr(r, "... and ");
		say_u64(r, (uint64_t)(listed - AGENT_LISTED));
		say_cstr(r, " more nodes\n");
	}
	dd_arena_restore(a->config.scratch, mark);
}

/* ---- The generic tools ---------------------------------------------------------------------------------------- */

static void tool_status(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	ui_agent_result* r = &a->result;
	txt_json_writer* jw = ui_agent_result_json(r);
	ui_agent_window_info infos[UI_AGENT_MAX_WINDOWS];
	size_t n = host_windows(a, (ui_agent_window_info_slice){infos, UI_AGENT_MAX_WINDOWS});
	dd_string name = a->config.name;
	uint8_t busy_text[1024];
	ld_string_buf busy = ld_string_buf_make(dd_slice_u8_make(busy_text, sizeof busy_text));
	(void)ctx;
	if (a->config.app != NULL && a->config.app->busy != NULL)
	{
		ui_agent_list list = list_of(&busy, NULL, false);
		a->config.app->busy(a->config.app->ctx, &list);
	}
	ui_agent_result_say(r, name);
	say_cstr(r, ": ");
	say_count_word(r, n, "window");
	if (busy.len != 0)
	{
		say_prefix(r, "; busy: ", ld_string_buf_text(&busy));
	}
	txt_json_writer_object(jw);
	txt_json_writer_member_text(jw, cstr("name"), name);
	if (a->config.app != NULL && a->config.app->version.len != 0)
	{
		txt_json_writer_member_text(jw, cstr("version"), a->config.app->version);
	}
	if (a->config.host.os != NULL)
	{
		txt_json_writer_member_text(jw, cstr("os"), a->config.host.os(a->config.host.ctx));
	}
	txt_json_writer_member_integer(jw, cstr("windows"), (int64_t)n);
	txt_json_writer_member_text(jw, cstr("busy"), ld_string_buf_text(&busy));
	if (a->config.app != NULL && a->config.app->status != NULL)
	{
		ui_agent_out out;
		out.json = jw;
		out.text = &r->text;
		a->config.app->status(a->config.app->ctx, &out);
	}
	txt_json_writer_end_object(jw);
}

/* What the application, the platform and the system report of themselves, for a bug report: the application's facts
   and the system's - the graphics, the memory - its counters, the platform's facts, and the tiers granted. */
static void tool_diagnostics(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	ui_agent_result* r = &a->result;
	txt_json_writer* jw = ui_agent_result_json(r);
	const ui_agent_app* app = a->config.app;
	const ui_agent_host* h = &a->config.host;
	ui_agent_window_info infos[UI_AGENT_MAX_WINDOWS];
	size_t n = host_windows(a, (ui_agent_window_info_slice){infos, UI_AGENT_MAX_WINDOWS});
	ui_agent_list list;
	uint32_t tier;
	(void)ctx;
	txt_json_writer_object(jw);
	txt_json_writer_member_text(jw, cstr("name"), a->config.name);
	ui_agent_result_say(r, a->config.name);
	if (app != NULL && app->version.len != 0)
	{
		txt_json_writer_member_text(jw, cstr("version"), app->version);
		say_prefix(r, " ", app->version);
	}
	if (h->os != NULL)
	{
		dd_string os = h->os(h->ctx);
		txt_json_writer_member_text(jw, cstr("os"), os);
		say_prefix(r, " on ", os);
	}
	txt_json_writer_member_integer(jw, cstr("windows"), (int64_t)n);
	say_cstr(r, ", ");
	say_count_word(r, n, "window");
	say_cstr(r, "\n");
	txt_json_writer_key(jw, cstr("application"));
	txt_json_writer_object(jw);
	if (app != NULL && app->facts != NULL)
	{
		list = list_of(&r->text, jw, true);
		app->facts(app->ctx, &list);
	}
	if (h->system_facts != NULL)
	{
		list = list_of(&r->text, jw, true);
		h->system_facts(h->ctx, &list);
	}
	if (app != NULL && app->counters != NULL)
	{
		ui_agent_out out;
		out.json = jw;
		out.text = &r->text;
		txt_json_writer_key(jw, cstr("counters"));
		txt_json_writer_object(jw);
		say_cstr(r, "\ncounters:\n");
		app->counters(app->ctx, &out);
		txt_json_writer_end_object(jw);
	}
	txt_json_writer_end_object(jw);
	txt_json_writer_key(jw, cstr("platform"));
	txt_json_writer_object(jw);
	if (h->facts != NULL)
	{
		say_cstr(r, "\n");
		h->facts(h->ctx, jw, &r->text);
	}
	txt_json_writer_end_object(jw);
	txt_json_writer_key(jw, cstr("tiers"));
	txt_json_writer_array(jw);
	say_cstr(r, "\ntiers: read");
	for (tier = (uint32_t)UI_AGENT_TIER_WRITE; tier < (uint32_t)UI_AGENT_TIER_REFUSED; ++tier)
	{
		if (ui_agent_allows(&a->config.options.allow, tier))
		{
			dd_string word = ui_agent_tier_name(tier);
			txt_json_writer_text(jw, word);
			say_prefix(r, ", ", word);
		}
	}
	txt_json_writer_end_array(jw);
	{
		uint64_t paints = 0;
		size_t i;
		for (i = 0; i < n; ++i)
		{
			if (infos[i].ui != NULL)
			{
				paints += ui_window_paints(infos[i].ui);
			}
		}
		txt_json_writer_key(jw, cstr("render"));
		txt_json_writer_object(jw);
		txt_json_writer_key(jw, cstr("ui"));
		txt_json_writer_object(jw);
		txt_json_writer_member_integer(jw, cstr("paints"), (int64_t)paints);
		txt_json_writer_end_object(jw);
		txt_json_writer_end_object(jw);
	}
	txt_json_writer_end_object(jw);
}

static void tool_help(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	ui_agent_result* r = &a->result;
	dd_string topic = ui_agent_arg_text(call, cstr("topic"), cstr("overview"));
	const ui_agent_app* app = a->config.app;
	size_t i;
	(void)ctx;
	if (app != NULL)
	{
		for (i = 0; i < app->topic_count; ++i)
		{
			if (same_text(app->topics[i].name, topic))
			{
				ui_agent_result_say(r, app->topics[i].text);
				return;
			}
		}
	}
	if (same_text(topic, cstr("tiers")))
	{
		say_cstr(r, "Reading is always allowed. Beyond it the user grants tiers in the client's "
		            "configuration with -mcp-allow: write (acting on the windows), capture "
		            "(screenshots), network, dev and launch. A tool that needs a tier not granted "
		            "says which.");
		return;
	}
	if (!same_text(topic, cstr("overview")))
	{
		fail(&a->result, "unknown help topic");
		return;
	}
	if (app != NULL && app->instructions.len != 0)
	{
		ui_agent_result_say(r, app->instructions);
	}
	else
	{
		say_cstr(r, "snapshot reads a window's views and controls - each with its view number and "
		            "id - and act, press, set_text, run_command, keys and type_text work them "
		            "through the same events as a person's input. wait_until_idle waits for the "
		            "application to catch up; screenshot pictures a window.");
	}
	say_cstr(r, "\nTools:");
	for (i = 0; i < generic_count(); ++i)
	{
		const ui_agent_tool* t = generic_at(i);
		if (allowed(a, t))
		{
			say_prefix(r, " ", t->name);
		}
	}
	for (i = 0; i < a->tool_count; ++i)
	{
		if (allowed(a, a->tools[i]))
		{
			say_prefix(r, " ", a->tools[i]->name);
		}
	}
	if (app != NULL && app->topic_count != 0)
	{
		say_cstr(r, "\nTopics: tiers");
		for (i = 0; i < app->topic_count; ++i)
		{
			say_prefix(r, ", ", app->topics[i].name);
		}
	}
}

static void tool_list_windows(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	ui_agent_result* r = &a->result;
	txt_json_writer* jw = ui_agent_result_json(r);
	ui_agent_window_info infos[UI_AGENT_MAX_WINDOWS];
	size_t n = windows(a, (ui_agent_window_info_slice){infos, UI_AGENT_MAX_WINDOWS});
	size_t i;
	(void)ctx;
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, cstr("windows"));
	txt_json_writer_array(jw);
	for (i = 0; i < n; ++i)
	{
		const ui_agent_window_info* info = &infos[i];
		uint32_t k;
		say_u64(r, (uint64_t)i);
		say_prefix(r, ": \"", info->title);
		say_cstr(r, "\" ");
		say_dims(r, info->size.width, info->size.height);
		if ((info->flags & UI_AGENT_WINDOW_VISIBLE) != 0)
		{
			say_cstr(r, " visible");
		}
		if ((info->flags & UI_AGENT_WINDOW_MINIMISED) != 0)
		{
			say_cstr(r, " minimised");
		}
		say_cstr(r, "\n");
		txt_json_writer_object(jw);
		txt_json_writer_member_integer(jw, cstr("window"), (int64_t)i);
		txt_json_writer_member_text(jw, cstr("title"), info->title);
		txt_json_writer_member_integer(jw, cstr("width"), info->size.width);
		txt_json_writer_member_integer(jw, cstr("height"), info->size.height);
		txt_json_writer_member_integer(jw, cstr("flags"), info->flags);
		txt_json_writer_key(jw, cstr("views"));
		txt_json_writer_array(jw);
		if (info->ui != NULL)
		{
			for (k = 0; k < info->ui->view_cap; ++k)
			{
				const ui_view* v = info->ui->views[k];
				if (v != NULL)
				{
					txt_json_writer_text(jw, v->name);
					say_cstr(r, "  view ");
					say_u64(r, k);
					say_prefix(r, " \"", v->name);
					say_cstr(r, "\"\n");
				}
			}
		}
		txt_json_writer_end_array(jw);
		txt_json_writer_end_object(jw);
	}
	txt_json_writer_end_array(jw);
	txt_json_writer_end_object(jw);
}

static void tool_snapshot(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	target t;
	const ui_snapshot* s;
	dd_string view = ui_agent_arg_text(call, cstr("view"), dd_string_make(NULL, 0));
	(void)ctx;
	if (!window_of(call, &t))
	{
		return;
	}
	if (view.len != 0)
	{
		t.view = view_named(t.w, view);
		if (t.view == NULL)
		{
			fail(&a->result, "no such view");
			return;
		}
	}
	s = take_snapshot(a, t.w);
	if (s == NULL)
	{
		fail(&a->result, "the snapshot did not fit in the session's memory");
		return;
	}
	list_snapshot(a, s, t.view);
}

static uint32_t action_kind(dd_string word)
{
	static const struct
	{
		const char* word;
		uint32_t kind;
	} kinds[] = {
		{"press", UI_DO_PRESS},       {"toggle", UI_DO_TOGGLE},       {"focus", UI_DO_FOCUS},
		{"set_text", UI_DO_SET_TEXT}, {"set_value", UI_DO_SET_VALUE}, {"select", UI_DO_SELECT},
		{"expand", UI_DO_EXPAND},     {"collapse", UI_DO_COLLAPSE},   {"scroll", UI_DO_SCROLL},
		{"open", UI_DO_OPEN},         {"rename", UI_DO_RENAME},       {"dismiss", UI_DO_DISMISS},
		{"context", UI_DO_CONTEXT},
	};
	size_t i;
	for (i = 0; i < sizeof kinds / sizeof kinds[0]; ++i)
	{
		if (same_text(word, cstr(kinds[i].word)))
		{
			return kinds[i].kind;
		}
	}
	return 0;
}

/* Does an action on the control the call names, and answers with what came of it and what the application shows. */
static void act(ui_agent_call* call, uint32_t kind)
{
	ui_agent* a = call->agent;
	ui_agent_result* r = &a->result;
	target t;
	ui_action action;
	double number = -1.0;
	double dx = 0.0;
	double dy = 0.0;
	dd_status st;
	txt_json_writer* jw;
	if (!window_of(call, &t) || !control_of(call, &t))
	{
		return;
	}
	memset(&action, 0, sizeof action);
	(void)ui_agent_arg_number(call, cstr("value"), &number);
	(void)ui_agent_arg_number(call, cstr("dx"), &dx);
	(void)ui_agent_arg_number(call, cstr("dy"), &dy);
	action.kind = kind;
	action.via = UI_VIA_AGENT;
	action.view = t.view->index;
	action.id = t.id;
	action.key = arg_key(call, cstr("key"));
	action.number = isfinite(number) ? number : -1.0;
	action.text = ui_agent_arg_text(call, cstr("text"), dd_string_make(NULL, 0));
	action.delta = ui_pointf(isfinite(dx) ? (float)dx : 0.0f, isfinite(dy) ? (float)dy : 0.0f);
	action.extend = ui_agent_arg_flag(call, cstr("extend"), false) ? 1u : 0u;
	if (kind == UI_DO_PRESS && t.id == 0)
	{
		dd_string command = ui_agent_arg_text(call, cstr("command"), dd_string_make(NULL, 0));
		const ui_app_def* tables = ui_window_tables(t.w);
		uint32_t i;
		for (i = 0; i < tables->command_count && command.len != 0; ++i)
		{
			if (same_text(tables->commands[i].name, command))
			{
				action.command = tables->commands[i].id;
			}
		}
		if (command.len != 0 && action.command == 0)
		{
			fail(r, "no command of that name: the commands are the tables' names");
			return;
		}
		/* The tier run_command holds a command to, whichever tool runs it. */
		if (action.command != 0 && !command_allowed(a, ui_app_command(tables, action.command)))
		{
			return;
		}
	}
	st = ui_window_act(t.w, &action);
	jw = ui_agent_result_json(r);
	txt_json_writer_object(jw);
	txt_json_writer_member_boolean(jw, cstr("ok"), st == DD_OK);
	txt_json_writer_member_text(jw, cstr("status"), dd_status_name(st));
	/* Refused for the session's tiers, the result names the command and the tier; otherwise it says why. */
	if (st == DD_OK)
	{
		say_cstr(r, "done: view ");
		/* The action may have closed the view, so its state is not read again. */
		say_u64(r, action.view);
		say_cstr(r, " id ");
		say_u64(r, t.id);
	}
	else if (!refused(a, t.w))
	{
		say_prefix(r, "could not: ", dd_status_name(st));
		r->is_error = true;
		if (st == DD_NOT_FOUND)
		{
			ui_agent_result_say(r, cstr(" - snapshot lists the views, ids and keys"));
		}
		else if (st == DD_ACCESS_DENIED)
		{
			ui_agent_result_say(r, cstr(" - the control is disabled, hidden or under a dialog"));
		}
		else if (st == DD_UNSUPPORTED)
		{
			ui_agent_result_say(r, cstr(" - the control does not take that action"));
		}
	}
	if (a->config.app != NULL && a->config.app->view != NULL)
	{
		ui_agent_out out;
		txt_json_writer_key(jw, cstr("view"));
		txt_json_writer_object(jw);
		out.json = jw;
		out.text = &r->text;
		ui_agent_result_say(r, cstr("\n"));
		a->config.app->view(a->config.app->ctx, &out, 20);
		txt_json_writer_end_object(jw);
	}
	txt_json_writer_end_object(jw);
}

static void tool_act(void* ctx, ui_agent_call* call)
{
	uint32_t kind = action_kind(ui_agent_arg_text(call, cstr("action"), dd_string_make(NULL, 0)));
	(void)ctx;
	if (kind == 0)
	{
		fail(&call->agent->result, "action is one of press, toggle, focus, set_text, set_value, select, expand, "
		                           "collapse, scroll, open, rename, dismiss, context");
		return;
	}
	act(call, kind);
}

static void tool_press(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	act(call, UI_DO_PRESS);
}

static void tool_set_text(void* ctx, ui_agent_call* call)
{
	(void)ctx;
	act(call, UI_DO_SET_TEXT);
}

static void tool_run_command(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	target t;
	dd_string name = ui_agent_arg_text(call, cstr("command"), dd_string_make(NULL, 0));
	const ui_app_def* tables;
	uint32_t i;
	(void)ctx;
	if (!window_of(call, &t))
	{
		return;
	}
	tables = ui_window_tables(t.w);
	for (i = 0; i < tables->command_count; ++i)
	{
		const ui_command* c = &tables->commands[i];
		if (same_text(c->name, name))
		{
			dd_status st;
			if (!command_allowed(a, c))
			{
				return;
			}
			st = ui_command_run(t.w, c->id, arg_key(call, cstr("item")), UI_VIA_AGENT);
			if (refused(a, t.w))
			{
				return;
			}
			if (st == DD_OK)
			{
				say_prefix(&a->result, "ran ", name);
			}
			else
			{
				fail(&a->result, st == DD_ACCESS_DENIED ? "that command is disabled now" : "that command did not run");
			}
			return;
		}
	}
	fail(&a->result, "no command of that name: the commands are the tables' names");
}

static bool send_key(ui_agent* a, const target* t, uint16_t key, uint16_t mods)
{
	ui_input in;
	bool handled = false;
	memset(&in, 0, sizeof in);
	in.kind = (uint16_t)UI_IN_KEY_DOWN;
	in.via = (uint16_t)UI_VIA_AGENT;
	in.key = key;
	in.mods = mods;
	if (a->config.host.input == NULL || a->config.host.input(a->config.host.ctx, t->info.key, &in, &handled) != DD_OK)
	{
		return false;
	}
	in.kind = (uint16_t)UI_IN_KEY_UP;
	(void)a->config.host.input(a->config.host.ctx, t->info.key, &in, &handled);
	return true;
}

static bool press_one_key(ui_agent* a, const target* t, dd_string key_text)
{
	uint16_t key = 0;
	uint16_t mods = 0;
	if (!ui_agent_parse_key_chord(key_text, &key, &mods))
	{
		ui_agent_result_say(&a->result, key_text);
		say_cstr(&a->result, " is no key: write ctrl+shift+O, enter, page-down, f5");
		a->result.is_error = true;
		return false;
	}
	if (!send_key(a, t, key, mods))
	{
		fail(&a->result, "the window took no input");
		return false;
	}
	if (refused(a, t->w))
	{
		say_prefix(&a->result, " - ", key_text);
		say_cstr(&a->result, " ran it, and was refused");
		return false;
	}
	return true;
}

static void tool_keys(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	target t;
	txt_json_node node;
	size_t pressed = 0;
	(void)ctx;
	if (!window_of(call, &t))
	{
		return;
	}
	node = arg(call, cstr("keys"));
	if (node != TXT_JSON_NONE && txt_json_kind_of(call->doc, node) == TXT_JSON_STRING)
	{
		if (!press_one_key(a, &t, txt_json_string(call->doc, node)))
		{
			return;
		}
		pressed = 1;
	}
	else if (node != TXT_JSON_NONE && txt_json_kind_of(call->doc, node) == TXT_JSON_ARRAY)
	{
		size_t count = txt_json_element_count(call->doc, node);
		size_t i;
		for (i = 0; i < count; ++i)
		{
			txt_json_node e = txt_json_element(call->doc, node, i);
			if (txt_json_kind_of(call->doc, e) == TXT_JSON_STRING)
			{
				if (!press_one_key(a, &t, txt_json_string(call->doc, e)))
				{
					return;
				}
				pressed += 1;
			}
		}
	}
	say_cstr(&a->result, "pressed ");
	say_count_word(&a->result, pressed, "key");
}

static void tool_type_text(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	target t;
	dd_string text = ui_agent_arg_text(call, cstr("text"), dd_string_make(NULL, 0));
	size_t start = 0;
	size_t i;
	(void)ctx;
	if (!window_of(call, &t) || a->config.host.input == NULL)
	{
		if (a->config.host.input == NULL)
		{
			fail(&a->result, "the platform gives no input");
		}
		return;
	}
	for (i = 0; i <= text.len; ++i)
	{
		bool end = i == text.len;
		if (end || text.p[i] == '\n' || text.p[i] == '\t')
		{
			if (i > start)
			{
				ui_input in;
				bool handled = false;
				memset(&in, 0, sizeof in);
				in.kind = (uint16_t)UI_IN_TEXT;
				in.via = (uint16_t)UI_VIA_AGENT;
				in.text = dd_string_make(text.p + start, i - start);
				(void)a->config.host.input(a->config.host.ctx, t.info.key, &in, &handled);
			}
			if (!end)
			{
				(void)send_key(a, &t, text.p[i] == '\n' ? (uint16_t)UI_KEY_ENTER : (uint16_t)UI_KEY_TAB, 0);
			}
			if (refused(a, t.w))
			{
				say_cstr(&a->result, " - what was typed ran it, and was refused after ");
				say_u64(&a->result, (uint64_t)i);
				say_cstr(&a->result, " bytes");
				return;
			}
			start = i + 1;
		}
	}
	say_cstr(&a->result, "typed ");
	say_u64(&a->result, (uint64_t)text.len);
	say_cstr(&a->result, " bytes");
}

static bool idle(void* ctx)
{
	ui_agent* a = (ui_agent*)ctx;
	const ui_agent_app* app = a->config.app;
	if (a->config.host.caught_up != NULL && !a->config.host.caught_up(a->config.host.ctx))
	{
		return false;
	}
	if (app != NULL && app->caught_up != NULL && !app->caught_up(app->ctx))
	{
		return false;
	}
	if (app != NULL && app->busy != NULL)
	{
		uint8_t text[256];
		ld_string_buf busy = ld_string_buf_make(dd_slice_u8_make(text, sizeof text));
		ui_agent_list list = list_of(&busy, NULL, false);
		app->busy(app->ctx, &list);
		return list.count == 0;
	}
	return true;
}

static void idle_answer(void* ctx, bool ready, ui_agent_result* result)
{
	ui_agent* a = (ui_agent*)ctx;
	txt_json_writer* jw = ui_agent_result_json(result);
	const ui_agent_app* app = a != NULL ? a->config.app : NULL;
	if (ready)
	{
		ui_agent_result_say(result, cstr("idle: the windows have caught up"));
	}
	else
	{
		ui_agent_result_say(result, cstr("still busy when the wait ran out: status says with what"));
	}
	txt_json_writer_object(jw);
	txt_json_writer_member_boolean(jw, cstr("idle"), ready);
	txt_json_writer_key(jw, cstr("busy"));
	txt_json_writer_array(jw);
	if (!ready && app != NULL && app->busy != NULL)
	{
		uint8_t text[1024];
		ld_string_buf buf = ld_string_buf_make(dd_slice_u8_make(text, sizeof text));
		ui_agent_list list = list_of(&buf, jw, false);
		app->busy(app->ctx, &list);
	}
	txt_json_writer_end_array(jw);
	txt_json_writer_end_object(jw);
}

static void tool_wait_until_idle(void* ctx, ui_agent_call* call)
{
	double timeout = 10000.0;
	double timeout_s = 0.0;
	double quiet = 50.0;
	(void)ctx;
	if (ui_agent_arg_number(call, cstr("timeout_s"), &timeout_s))
	{
		timeout = isfinite(timeout_s) ? timeout_s * 1000.0 : 0.0;
	}
	(void)ui_agent_arg_number(call, cstr("timeout_ms"), &timeout);
	(void)ui_agent_arg_number(call, cstr("quiet_ms"), &quiet);
	ui_agent_call_answer_when(call, idle, call->agent, clamp_ms(quiet), clamp_ms(timeout), true, idle_answer,
	                          call->agent);
}

/* ---- Pictures ------------------------------------------------------------------------------------------------- */

static const uint32_t crc32_table[256] = {
	0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u, 0x0EDB8832u,
	0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u, 0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u, 0x1DB71064u, 0x6AB020F2u,
	0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u, 0x136C9856u, 0x646BA8C0u, 0xFD62F97Au,
	0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u, 0xFA0F3D63u, 0x8D080DF5u, 0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u,
	0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu, 0x35B5A8FAu, 0x42B2986Cu, 0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u,
	0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u, 0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u,
	0xCFBA9599u, 0xB8BDA50Fu, 0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u, 0x2F6F7C87u, 0x58684C11u, 0xC1611DABu,
	0xB6662D3Du, 0x76DC4190u, 0x01DB7106u, 0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
	0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du, 0x91646C97u, 0xE6635C01u, 0x6B6B51F4u,
	0x1C6C6162u, 0x856530D8u, 0xF262004Eu, 0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u, 0x65B0D9C6u, 0x12B7E950u,
	0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u, 0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u,
	0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u, 0xA4D1C46Du, 0xD3D6F4FBu, 0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u,
	0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u, 0x5005713Cu, 0x270241AAu, 0xBE0B1010u, 0xC90C2086u, 0x5768B525u,
	0x206F85B3u, 0xB966D409u, 0xCE61E49Fu, 0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u,
	0xB7BD5C3Bu, 0xC0BA6CADu, 0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au, 0xEAD54739u, 0x9DD277AFu, 0x04DB2615u,
	0x73DC1683u, 0xE3630B12u, 0x94643B84u, 0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
	0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu, 0x196C3671u, 0x6E6B06E7u, 0xFED41B76u,
	0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu, 0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u, 0xD6D6A3E8u, 0xA1D1937Eu,
	0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu, 0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u,
	0x41047A60u, 0xDF60EFC3u, 0xA867DF55u, 0x316E8EEFu, 0x4669BE79u, 0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u,
	0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu, 0xC5BA3BBEu, 0xB2BD0B28u, 0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u,
	0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du, 0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu,
	0x72076785u, 0x05005713u, 0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u, 0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u,
	0x0BDBDF21u, 0x86D3D2D4u, 0xF1D4E242u, 0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
	0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u, 0x616BFFD3u, 0x166CCF45u, 0xA00AE278u,
	0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u, 0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu, 0xAED16A4Au, 0xD9D65ADCu,
	0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u, 0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u,
	0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u, 0x54DE5729u, 0x23D967BFu, 0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u,
	0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du,
};

static uint32_t crc32_of(uint32_t crc, dd_view_u8 bytes)
{
	size_t i;
	crc = ~crc;
	for (i = 0; i < bytes.len; ++i)
	{
		crc = crc32_table[(crc ^ bytes.p[i]) & 0xFFu] ^ (crc >> 8);
	}
	return ~crc;
}

static void put_be32(uint8_t* p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* A picture as an uncompressed PNG - stored deflate blocks - in arena: what a screenshot is where the host has no
   encoder. */
static bool png_stored(const dd_image_view* image, dd_arena* arena, dd_view_u8* out)
{
	size_t row = (size_t)image->width * 4u + 1u;
	size_t raw = row * (size_t)image->height;
	size_t blocks = (raw + 65534u) / 65535u;
	size_t idat = 2u + raw + blocks * 5u + 4u;
	size_t total = 8u + 25u + 12u + idat + 12u;
	uint8_t* p;
	uint8_t* at;
	uint32_t adler_a = 1;
	uint32_t adler_b = 0;
	size_t left = raw;
	size_t y = 0;
	size_t x = 0;
	if (image->width <= 0 || image->height <= 0 || total > 0x7FFFFFFFu)
	{
		return false;
	}
	p = (uint8_t*)dd_arena_alloc(arena, total, 8);
	if (p == NULL)
	{
		return false;
	}
	memcpy(p, "\x89PNG\r\n\x1a\n", 8);
	at = p + 8;
	put_be32(at, 13);
	memcpy(at + 4, "IHDR", 4);
	put_be32(at + 8, (uint32_t)image->width);
	put_be32(at + 12, (uint32_t)image->height);
	at[16] = 8;
	at[17] = 6;
	at[18] = 0;
	at[19] = 0;
	at[20] = 0;
	put_be32(at + 21, crc32_of(0, dd_view_u8_make(at + 4, 17)));
	at += 25;
	put_be32(at, (uint32_t)idat);
	memcpy(at + 4, "IDAT", 4);
	{
		uint8_t* d = at + 8;
		d[0] = 0x78;
		d[1] = 0x01;
		d += 2;
		while (left > 0)
		{
			size_t n = left < 65535u ? left : 65535u;
			size_t k;
			d[0] = (uint8_t)(left == n ? 1 : 0);
			d[1] = (uint8_t)(n & 0xFFu);
			d[2] = (uint8_t)(n >> 8);
			d[3] = (uint8_t)(~n & 0xFFu);
			d[4] = (uint8_t)((~n >> 8) & 0xFFu);
			d += 5;
			for (k = 0; k < n; ++k)
			{
				/* Each row: a filter byte of none, then its pixels as RGBA from BGRA. */
				uint8_t v;
				if (x == 0)
				{
					v = 0;
				}
				else
				{
					const uint8_t* src = image->pixels + (ptrdiff_t)y * image->stride + (ptrdiff_t)((x - 1) / 4) * 4;
					size_t c = (x - 1) % 4;
					v = c == 0 ? src[2] : (c == 1 ? src[1] : (c == 2 ? src[0] : src[3]));
					if (image->format == DD_PIXEL_BGRX8 && c == 3)
					{
						v = 0xFF;
					}
				}
				d[k] = v;
				adler_a = (adler_a + v) % 65521u;
				adler_b = (adler_b + adler_a) % 65521u;
				x += 1;
				if (x == row)
				{
					x = 0;
					y += 1;
				}
			}
			d += n;
			left -= n;
		}
		put_be32(d, (adler_b << 16) | adler_a);
		d += 4;
		put_be32(d, crc32_of(0, dd_view_u8_make(at + 4, (size_t)(d - (at + 4)))));
		at = d + 4;
	}
	put_be32(at, 0);
	memcpy(at + 4, "IEND", 4);
	put_be32(at + 8, crc32_of(0, dd_view_u8_make(at + 4, 4)));
	at += 12;
	*out = dd_view_u8_make(p, (size_t)(at - p));
	return true;
}

/* A path's extension, its dot included: ".jpg"; empty for one with none. */
static dd_string extension_of(dd_string path)
{
	size_t i;
	for (i = path.len; i-- > 0;)
	{
		if (path.p[i] == '.')
		{
			return dd_string_make(path.p + i, path.len - i);
		}
		if (path.p[i] == '/' || path.p[i] == '\\')
		{
			break;
		}
	}
	return dd_string_make(NULL, 0);
}

/* Whether a screenshot may be saved at path as its extension says, else the result failed saying why: a file is
   changed, so the write tier too; PNG, or a type the application names - *type, as it names it; and a file already
   there only with overwrite. */
static bool saving_allowed(ui_agent* a, ui_agent_call* call, dd_string path, bool* png, dd_string* type)
{
	const ui_agent_app* app = a->config.app;
	dd_string ext = extension_of(path);
	size_t i;
	*type = dd_string_make(NULL, 0);
	if (!ui_agent_allows(&a->config.options.allow, UI_AGENT_TIER_WRITE))
	{
		fail(&a->result, "saving a screenshot to a file needs the write tier: -mcp-allow:write; without a path it is "
		                 "answered as a picture");
		return false;
	}
	if (a->config.host.write_file == NULL)
	{
		fail(&a->result, "the platform writes no files: leave out the path");
		return false;
	}
	*png = ext.len == 0 || same_text(ext, cstr(".png"));
	if (!*png)
	{
		for (i = 0; app != NULL && app->encode != NULL && i < app->image_type_count && type->len == 0; ++i)
		{
			if (same_text(app->image_types[i], ext))
			{
				*type = app->image_types[i];
			}
		}
		if (type->len == 0)
		{
			say_cstr(&a->result, "a screenshot is saved as .png");
			for (i = 0; app != NULL && app->encode != NULL && i < app->image_type_count; ++i)
			{
				say_prefix(&a->result, ", ", app->image_types[i]);
			}
			a->result.is_error = true;
			return false;
		}
	}
	if (a->config.host.file_exists != NULL && a->config.host.file_exists(a->config.host.ctx, path) &&
	    !ui_agent_arg_flag(call, cstr("overwrite"), false))
	{
		fail(&a->result, "a file is there already: overwrite=true replaces it");
		return false;
	}
	return true;
}

static void tool_screenshot(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	target t;
	dd_image_view image;
	dd_view_u8 png = {NULL, 0};
	dd_string path = ui_agent_arg_text(call, cstr("path"), dd_string_make(NULL, 0));
	dd_string type = dd_string_make(NULL, 0);
	bool as_png = true;
	dd_status st;
	(void)ctx;
	if (!window_of(call, &t))
	{
		return;
	}
	if (path.len != 0 && !saving_allowed(a, call, path, &as_png, &type))
	{
		return;
	}
	if (a->config.host.screenshot == NULL)
	{
		fail(&a->result, "the platform takes no screenshots");
		return;
	}
	memset(&image, 0, sizeof image);
	st = a->config.host.screenshot(a->config.host.ctx, t.info.key, a->config.scratch, &image);
	if (st != DD_OK)
	{
		fail(&a->result, st == DD_INVALID_ARGUMENT ? "the window has drawn no frame yet: wait_until_idle first"
		                                           : "the screenshot failed");
		return;
	}
	if (!as_png)
	{
		/* A type the application encodes. */
		dd_view_u8 bytes = {NULL, 0};
		const ui_agent_app* app = a->config.app;
		if (app->encode(app->ctx, &image, type, a->config.scratch, &bytes) != DD_OK)
		{
			fail(&a->result, "the application could not encode the picture as that type");
			return;
		}
		if (a->config.host.write_file(a->config.host.ctx, path, bytes) != DD_OK)
		{
			fail(&a->result, "the picture could not be written there");
			return;
		}
		say_cstr(&a->result, "saved ");
		say_dims(&a->result, image.width, image.height);
		say_prefix(&a->result, " to ", path);
		return;
	}
	if (a->config.host.encode_png == NULL ||
	    a->config.host.encode_png(a->config.host.ctx, &image, a->config.scratch, &png) != DD_OK)
	{
		if (!png_stored(&image, a->config.scratch, &png))
		{
			fail(&a->result, "the picture did not fit in the session's memory");
			return;
		}
	}
	if (path.len != 0)
	{
		if (a->config.host.write_file(a->config.host.ctx, path, png) != DD_OK)
		{
			fail(&a->result, "the picture could not be written there");
			return;
		}
		say_cstr(&a->result, "saved ");
		say_dims(&a->result, image.width, image.height);
		say_prefix(&a->result, " to ", path);
		return;
	}
	say_dims(&a->result, image.width, image.height);
	{
		txt_json_writer* jw = ui_agent_result_json(&a->result);
		txt_json_writer_object(jw);
		txt_json_writer_member_integer(jw, cstr("width"), image.width);
		txt_json_writer_member_integer(jw, cstr("height"), image.height);
		txt_json_writer_end_object(jw);
	}
	a->result.image = png;
	a->result.image_type = cstr("image/png");
}

void ui_agent_log_line(void* ctx, dd_string line)
{
	ui_agent* a = (ui_agent*)ctx;
	size_t i;
	if (a == NULL || a->log_cap == 0)
	{
		return;
	}
	for (i = 0; i <= line.len; ++i)
	{
		uint8_t b = i < line.len ? line.p[i] : (uint8_t)'\n';
		a->log[(a->log_head + a->log_len) % a->log_cap] = b;
		if (a->log_len < a->log_cap)
		{
			a->log_len += 1;
		}
		else
		{
			a->log_head = (a->log_head + 1) % a->log_cap;
		}
	}
}

static void tool_log_read(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	double lines = 50.0;
	uint32_t want = 1u;
	uint32_t seen = 0;
	uint32_t start = a->log_len;
	(void)ctx;
	if (a->log_len == 0 || a->log_cap == 0)
	{
		say_cstr(&a->result, "the log is empty");
		return;
	}
	(void)ui_agent_arg_number(call, cstr("lines"), &lines);
	if (double_to_u32(lines, &want))
	{
		if (want == 0)
		{
			want = 1u;
		}
	}
	else if (isfinite(lines) && lines > (double)UINT32_MAX)
	{
		want = UINT32_MAX;
	}
	else
	{
		want = 1u;
	}
	/* Back from the end to the start of the last `want` lines. */
	while (start > 0)
	{
		uint8_t b = a->log[((uint64_t)a->log_head + start - 1u) % a->log_cap];
		if (b == '\n' && start != a->log_len)
		{
			seen += 1;
			if (seen == want)
			{
				break;
			}
		}
		start -= 1;
	}
	{
		uint32_t pos = (uint32_t)(((uint64_t)a->log_head + start) % a->log_cap);
		uint32_t count = a->log_len - start;
		uint32_t first = a->log_cap - pos;
		if (first > count)
		{
			first = count;
		}
		if (first != 0)
		{
			ui_agent_result_say(&a->result, dd_string_make(a->log + pos, first));
		}
		if (count > first)
		{
			ui_agent_result_say(&a->result, dd_string_make(a->log, count - first));
		}
	}
}

static void tool_job_wait(void* ctx, ui_agent_call* call)
{
	double job = 0.0;
	uint64_t job_id = 0;
	(void)ctx;
	if (!ui_agent_arg_number(call, cstr("job"), &job) || !double_to_u64(job, &job_id) ||
	    job_of(call->agent, job_id) == NULL)
	{
		fail(&call->agent->result, "no such job");
		return;
	}
	ui_agent_call_wait(call, job_id, false);
}

static void tool_job_cancel(void* ctx, ui_agent_call* call)
{
	double job = 0.0;
	uint64_t job_id = 0;
	(void)ctx;
	if (!ui_agent_arg_number(call, cstr("job"), &job) || !double_to_u64(job, &job_id) ||
	    job_of(call->agent, job_id) == NULL)
	{
		fail(&call->agent->result, "no such job");
		return;
	}
	ui_agent_job_cancel(call->agent, job_id);
	say_cstr(&call->agent->result, "cancelled");
}

static void tool_resize_window(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	target t;
	double width = 0.0;
	double height = 0.0;
	int32_t w = 0;
	int32_t h = 0;
	ld_size size;
	(void)ctx;
	if (!window_of(call, &t))
	{
		return;
	}
	(void)ui_agent_arg_number(call, cstr("width"), &width);
	(void)ui_agent_arg_number(call, cstr("height"), &height);
	if (!double_to_i32(width, &w) || !double_to_i32(height, &h) || w <= 0 || h <= 0 ||
	    a->config.host.window_size == NULL)
	{
		fail(&a->result, "the window was not resized");
		return;
	}
	size.width = w;
	size.height = h;
	if (a->config.host.window_size(a->config.host.ctx, t.info.key, size) != DD_OK)
	{
		fail(&a->result, "the window was not resized");
		return;
	}
	say_cstr(&a->result, "resized to ");
	say_dims(&a->result, size.width, size.height);
}

static void tool_window_command(void* ctx, ui_agent_call* call)
{
	ui_agent* a = call->agent;
	target t;
	dd_string word = ui_agent_arg_text(call, cstr("command"), dd_string_make(NULL, 0));
	uint32_t command = same_text(word, cstr("maximise")) || same_text(word, cstr("maximize")) ? UI_AGENT_CMD_MAXIMISE
	                   : same_text(word, cstr("restore"))                                     ? UI_AGENT_CMD_RESTORE
	                                                                                          : 0u;
	(void)ctx;
	if (!window_of(call, &t))
	{
		return;
	}
	if (command == 0 || a->config.host.window_command == NULL ||
	    a->config.host.window_command(a->config.host.ctx, t.info.key, command) != DD_OK)
	{
		fail(&a->result, "command is restore or maximise");
		return;
	}
	ui_agent_result_say(&a->result, cstr("done"));
}

static const ui_agent_tool generic_tools[] = {
	{DD_STR("status"), DD_STR("Status"), DD_STR("What the application is and is doing: its windows and its busy work."),
     DD_STR("{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}"), DD_STR(""), UI_AGENT_TIER_READ,
     UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT, tool_status, NULL},
	{DD_STR("diagnostics"), DD_STR("Diagnostics"),
     DD_STR("What the application, the platform and the system report of themselves - versions, the graphics, the "
            "memory, the application's counters - and the tiers the session has: what a bug report needs."),
     DD_STR("{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}"), DD_STR(""), UI_AGENT_TIER_READ,
     UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT, tool_diagnostics, NULL},
	{DD_STR("help"), DD_STR("Help"), DD_STR("How to use this application's tools: the overview, the tiers, topics."),
     DD_STR("{\"type\":\"object\",\"properties\":{\"topic\":{\"type\":\"string\"}},\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT, tool_help, NULL},
	{DD_STR("list_windows"), DD_STR("List windows"), DD_STR("The application's windows and the views each shows."),
     DD_STR("{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}"), DD_STR(""), UI_AGENT_TIER_READ,
     UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT, tool_list_windows, NULL},
	{DD_STR("snapshot"), DD_STR("Read the window"),
     DD_STR("Every view of a window and what it holds - each control's role, name, value, state, view number and id "
            "- in Tab order; or one view's."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"view\":{\"type\":\"string\"}},\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
     tool_snapshot, NULL},
	{DD_STR("act"), DD_STR("Act on a control"),
     DD_STR("Does an action to a control, as input would: press, toggle, focus, set_text, set_value, select, expand, "
            "collapse, scroll, open, rename, dismiss or context."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"view\":{\"type\":\"string\",\"description\":\"a view's name or number\"},\"id\":{\"type\":"
            "\"integer\"},\"name\":{\"type\":\"string\",\"description\":\"a control's name, where its id is not "
            "given\"}"
            ",\"action\":{\"type\":\"string\"},\"key\":{\"type\":\"integer\"},\"value\":{\"type\":\"number\"},"
            "\"text\":{\"type\":\"string\"},\"dx\":{\"type\":\"number\"},\"dy\":{\"type\":\"number\"},\"extend\":{"
            "\"type\":\"boolean\"}},\"required\":[\"action\"],\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_NEEDS_WINDOW, tool_act, NULL},
	{DD_STR("press"), DD_STR("Press"), DD_STR("Presses a control - a button, a link, a menu row - or runs a command."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"view\":{\"type\":\"string\",\"description\":\"a view's name or number\"},\"id\":{\"type\":"
            "\"integer\"},\"name\":{\"type\":\"string\",\"description\":\"a control's name, where its id is not "
            "given\"}"
            ",\"key\":{\"type\":\"integer\"},\"command\":{\"type\":\"string\"}},\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_NEEDS_WINDOW, tool_press, NULL},
	{DD_STR("set_text"), DD_STR("Set text"), DD_STR("Sets an entry's text and commits it, as Enter would."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"view\":{\"type\":\"string\",\"description\":\"a view's name or number\"},\"id\":{\"type\":"
            "\"integer\"},\"name\":{\"type\":\"string\",\"description\":\"a control's name, where its id is not "
            "given\"}"
            ",\"text\":{\"type\":\"string\"}},\"required\":[\"text\"],\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_NEEDS_WINDOW, tool_set_text, NULL},
	{DD_STR("run_command"), DD_STR("Run a command"),
     DD_STR("Runs one of the application's commands by its name, as its menu row or key would."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"command\":{\"type\":\"string\"},\"item\":{\"type\":\"integer\"}},\"required\":[\"command\"],"
            "\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_NEEDS_WINDOW, tool_run_command, NULL},
	{DD_STR("keys"), DD_STR("Press keys"),
     DD_STR("Presses keys and chords in turn: ctrl+shift+O, enter, page-down, f5."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"keys\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}},\"required\":[\"keys\"],"
            "\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_NEEDS_WINDOW, tool_keys, NULL},
	{DD_STR("type_text"), DD_STR("Type text"), DD_STR("Types text into the control with the keyboard."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"text\":{\"type\":\"string\"}},\"required\":[\"text\"],\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_NEEDS_WINDOW, tool_type_text, NULL},
	{DD_STR("wait_until_idle"), DD_STR("Wait until idle"),
     DD_STR("Waits until the windows have caught up and nothing is busy, or the time runs out."),
     DD_STR("{\"type\":\"object\",\"properties\":{\"timeout_ms\":{\"type\":\"integer\"},\"timeout_s\":{\"type\":"
            "\"number\",\"minimum\":0},\"quiet_ms\":{\"type\":\"integer\"}},\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY, tool_wait_until_idle, NULL},
	{DD_STR("screenshot"), DD_STR("Screenshot"),
     DD_STR("A picture of a window as it was last drawn, as PNG; or saved to a path - .png, or a type the application "
            "names - which needs the write tier too, and overwrite to replace a file."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"path\":{\"type\":\"string\"},\"overwrite\":{\"type\":\"boolean\"},"
            "\"settle_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":120}},\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_CAPTURE, UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW, tool_screenshot, NULL},
	{DD_STR("log_read"), DD_STR("Read the log"), DD_STR("The application's log's last lines."),
     DD_STR("{\"type\":\"object\",\"properties\":{\"lines\":{\"type\":\"integer\"}},\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY, tool_log_read, NULL},
	{DD_STR("job_wait"), DD_STR("Wait for a job"), DD_STR("Waits again for long work a tool started."),
     DD_STR("{\"type\":\"object\",\"properties\":{\"job\":{\"type\":\"integer\"},\"wait_s\":{\"type\":\"number\"}},"
            "\"required\":[\"job\"],\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_READ, UI_AGENT_TOOL_READ_ONLY, tool_job_wait, NULL},
	{DD_STR("job_cancel"), DD_STR("Cancel a job"), DD_STR("Stops long work a tool started."),
     DD_STR("{\"type\":\"object\",\"properties\":{\"job\":{\"type\":\"integer\"}},\"required\":[\"job\"],"
            "\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_READ, 0, tool_job_cancel, NULL},
	{DD_STR("resize_window"), DD_STR("Resize a window"), DD_STR("Sets a window's client area, in pixels."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"width\":{\"type\":\"integer\"},\"height\":{\"type\":\"integer\"}},\"required\":[\"width\","
            "\"height\"],\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_NEEDS_WINDOW, tool_resize_window, NULL},
	{DD_STR("window_command"), DD_STR("Restore or maximise"), DD_STR("Restores or maximises a window."),
     DD_STR("{\"type\":\"object\",\"properties\":{"
            "\"window\":{\"type\":\"integer\",\"description\":\"from list_windows; 0, the main window\"}"
            ",\"command\":{\"type\":\"string\"}},\"required\":[\"command\"],\"additionalProperties\":false}"),
     DD_STR(""), UI_AGENT_TIER_WRITE, UI_AGENT_TOOL_NEEDS_WINDOW, tool_window_command, NULL},
};

static size_t generic_count(void)
{
	return sizeof generic_tools / sizeof generic_tools[0];
}

static const ui_agent_tool* generic_at(size_t i)
{
	return i < generic_count() ? &generic_tools[i] : NULL;
}

static const ui_agent_tool* generic_tool(dd_string name)
{
	size_t i;
	for (i = 0; i < generic_count(); ++i)
	{
		if (dd_string_eq(generic_tools[i].name, name))
		{
			return &generic_tools[i];
		}
	}
	return NULL;
}

/* ---- The protocol --------------------------------------------------------------------------------------------- */

static void write_tool(txt_json_writer* jw, const ui_agent_tool* t)
{
	txt_json_writer_object(jw);
	txt_json_writer_member_text(jw, cstr("name"), t->name);
	if (t->title.len != 0)
	{
		txt_json_writer_member_text(jw, cstr("title"), t->title);
	}
	txt_json_writer_member_text(jw, cstr("description"), t->description);
	txt_json_writer_key(jw, cstr("inputSchema"));
	txt_json_writer_raw(jw, schema_of(t));
	if (t->output_schema.len != 0)
	{
		txt_json_writer_key(jw, cstr("outputSchema"));
		txt_json_writer_raw(jw, t->output_schema);
	}
	txt_json_writer_key(jw, cstr("annotations"));
	txt_json_writer_object(jw);
	txt_json_writer_member_boolean(jw, cstr("readOnlyHint"), (t->flags & UI_AGENT_TOOL_READ_ONLY) != 0);
	txt_json_writer_member_boolean(jw, cstr("destructiveHint"), (t->flags & UI_AGENT_TOOL_DESTRUCTIVE) != 0);
	txt_json_writer_member_boolean(jw, cstr("idempotentHint"), (t->flags & UI_AGENT_TOOL_IDEMPOTENT) != 0);
	txt_json_writer_member_boolean(jw, cstr("openWorldHint"), (t->flags & UI_AGENT_TOOL_OPEN_WORLD) != 0);
	txt_json_writer_end_object(jw);
	txt_json_writer_end_object(jw);
}

static void tools_list(ui_agent* a, dd_string id)
{
	txt_json_writer* jw = writer(a, 256u * 1024u);
	size_t i;
	if (jw == NULL)
	{
		send_error(a, id, -32603, "no memory for the tools");
		return;
	}
	begin_reply(jw, id);
	txt_json_writer_key(jw, cstr("result"));
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, cstr("tools"));
	txt_json_writer_array(jw);
	for (i = 0; i < generic_count(); ++i)
	{
		const ui_agent_tool* t = &generic_tools[i];
		uint32_t k;
		bool replaced = false;
		for (k = 0; k < a->tool_count; ++k)
		{
			replaced = replaced || dd_string_eq(a->tools[k]->name, t->name);
		}
		if (!replaced && allowed(a, t))
		{
			write_tool(jw, t);
		}
	}
	for (i = 0; i < a->tool_count; ++i)
	{
		if (allowed(a, a->tools[i]))
		{
			write_tool(jw, a->tools[i]);
		}
	}
	txt_json_writer_end_array(jw);
	txt_json_writer_end_object(jw);
	txt_json_writer_end_object(jw);
	send(a, jw);
}

/* Runs a tool for call, its arguments args of doc: at once, or waiting; true where it answered. */
static void run(ui_agent* a, ui_agent_call* c, const ui_agent_tool* t, const txt_json* doc, txt_json_node args)
{
	agent_said why;
	begin_result(a);
	if (!allowed(a, t))
	{
		if (t->tier >= (uint32_t)UI_AGENT_TIER_REFUSED)
		{
			say_refused_name(&a->result, t->name);
		}
		else
		{
			dd_string tier = ui_agent_tier_name(t->tier);
			ui_agent_result_say(&a->result, t->name);
			say_prefix(&a->result, " needs the ", tier);
			say_prefix(&a->result, " tier, which the user grants with -mcp-allow:", tier);
		}
		a->result.is_error = true;
		answer(a, c, &a->result);
		c->state = CALL_FREE;
		return;
	}
	if (!check_args(a, t, doc, args, &why))
	{
		fail(&a->result, why.text);
		answer(a, c, &a->result);
		c->state = CALL_FREE;
		return;
	}
	if ((t->flags & UI_AGENT_TOOL_NEEDS_WINDOW) != 0 && a->config.app != NULL && a->config.app->make_window != NULL)
	{
		ui_agent_window_info one;
		if (a->config.host.windows(a->config.host.ctx, (ui_agent_window_info_slice){&one, 1}) == 0)
		{
			dd_error e;
			memset(&e, 0, sizeof e);
			if (a->config.app->make_window(a->config.app->ctx, &e) != DD_OK)
			{
				fail(&a->result, e.text[0] != '\0' ? e.text : "the window could not be made");
				answer(a, c, &a->result);
				c->state = CALL_FREE;
				return;
			}
		}
	}
	if (a->config.app != NULL && a->config.app->update != NULL)
	{
		a->config.app->update(a->config.app->ctx);
	}
	c->doc = doc;
	c->args = args;
	t->run(t->ctx, c);
	c->doc = NULL;
	c->args = TXT_JSON_NONE;
	if (c->state == CALL_RUNNING)
	{
		answer(a, c, &a->result);
		c->state = CALL_FREE;
	}
}

static void tools_call(ui_agent* a, dd_string id, const txt_json* doc, txt_json_node params)
{
	txt_json_node name = params != TXT_JSON_NONE && txt_json_kind_of(doc, params) == TXT_JSON_OBJECT
	                         ? txt_json_find(doc, params, cstr("name"))
	                         : TXT_JSON_NONE;
	txt_json_node args = name != TXT_JSON_NONE ? txt_json_find(doc, params, cstr("arguments")) : TXT_JSON_NONE;
	txt_json_node meta = name != TXT_JSON_NONE ? txt_json_find(doc, params, cstr("_meta")) : TXT_JSON_NONE;
	const ui_agent_tool* t;
	ui_agent_call* c;
	if (name == TXT_JSON_NONE || txt_json_kind_of(doc, name) != TXT_JSON_STRING)
	{
		send_error(a, id, -32602, "tools/call names its tool");
		return;
	}
	t = find_tool(a, txt_json_string(doc, name));
	if (t == NULL)
	{
		send_error(a, id, -32602, "no such tool: tools/list lists them");
		return;
	}
	c = call_new(a);
	if (c == NULL)
	{
		send_error(a, id, -32603, "too many calls are waiting");
		return;
	}
	copy_cstr(dd_slice_u8_make((uint8_t*)c->id, sizeof c->id), id);
	copy_cstr(dd_slice_u8_make((uint8_t*)c->tool, sizeof c->tool), t->name);
	if (meta != TXT_JSON_NONE && txt_json_kind_of(doc, meta) == TXT_JSON_OBJECT)
	{
		txt_json_node token = txt_json_find(doc, meta, cstr("progressToken"));
		if (token != TXT_JSON_NONE)
		{
			copy_cstr(dd_slice_u8_make((uint8_t*)c->progress, sizeof c->progress),
			          node_json(a->config.scratch, doc, token, AGENT_ID));
		}
	}
	run(a, c, t, doc, args);
}

static void server_discover(ui_agent* a, dd_string id)
{
	txt_json_writer* jw = writer(a, 16u * 1024u);
	const ui_agent_app* app = a->config.app;
	if (jw == NULL)
	{
		return;
	}
	begin_reply(jw, id);
	txt_json_writer_key(jw, cstr("result"));
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, cstr("supportedVersions"));
	txt_json_writer_array(jw);
	txt_json_writer_text(jw, cstr("2026-07-28"));
	txt_json_writer_text(jw, cstr("2025-11-25"));
	txt_json_writer_text(jw, cstr("2025-06-18"));
	txt_json_writer_text(jw, cstr("2025-03-26"));
	txt_json_writer_end_array(jw);
	txt_json_writer_key(jw, cstr("capabilities"));
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, cstr("tools"));
	txt_json_writer_object(jw);
	txt_json_writer_member_boolean(jw, cstr("listChanged"), true);
	txt_json_writer_end_object(jw);
	txt_json_writer_end_object(jw);
	txt_json_writer_member_integer(jw, cstr("ttlMs"), 600000);
	txt_json_writer_member_text(jw, cstr("cacheScope"), cstr("private"));
	if (app != NULL && app->instructions.len != 0)
	{
		txt_json_writer_member_text(jw, cstr("instructions"), app->instructions);
	}
	txt_json_writer_end_object(jw);
	txt_json_writer_end_object(jw);
	send(a, jw);
}

static void initialize(ui_agent* a, dd_string id, const txt_json* doc, txt_json_node params)
{
	txt_json_writer* jw = writer(a, 16u * 1024u);
	dd_string version = cstr("2025-06-18");
	const ui_agent_app* app = a->config.app;
	if (jw == NULL)
	{
		return;
	}
	if (params != TXT_JSON_NONE && txt_json_kind_of(doc, params) == TXT_JSON_OBJECT)
	{
		txt_json_node v = txt_json_find(doc, params, cstr("protocolVersion"));
		if (v != TXT_JSON_NONE && txt_json_kind_of(doc, v) == TXT_JSON_STRING)
		{
			version = txt_json_string(doc, v);
		}
	}
	begin_reply(jw, id);
	txt_json_writer_key(jw, cstr("result"));
	txt_json_writer_object(jw);
	txt_json_writer_member_text(jw, cstr("protocolVersion"), version);
	txt_json_writer_key(jw, cstr("capabilities"));
	txt_json_writer_object(jw);
	txt_json_writer_key(jw, cstr("tools"));
	txt_json_writer_object(jw);
	txt_json_writer_member_boolean(jw, cstr("listChanged"), true);
	txt_json_writer_end_object(jw);
	txt_json_writer_end_object(jw);
	txt_json_writer_key(jw, cstr("serverInfo"));
	txt_json_writer_object(jw);
	txt_json_writer_member_text(jw, cstr("name"), app != NULL && app->name.len != 0 ? app->name : a->config.name);
	txt_json_writer_member_text(jw, cstr("version"), app != NULL && app->version.len != 0 ? app->version : cstr("1.0"));
	txt_json_writer_end_object(jw);
	if (app != NULL && app->instructions.len != 0)
	{
		txt_json_writer_member_text(jw, cstr("instructions"), app->instructions);
	}
	txt_json_writer_end_object(jw);
	txt_json_writer_end_object(jw);
	send(a, jw);
}

static void cancelled(ui_agent* a, const txt_json* doc, txt_json_node params)
{
	txt_json_node rid = params != TXT_JSON_NONE && txt_json_kind_of(doc, params) == TXT_JSON_OBJECT
	                        ? txt_json_find(doc, params, cstr("requestId"))
	                        : TXT_JSON_NONE;
	dd_string id;
	uint32_t i;
	if (rid == TXT_JSON_NONE)
	{
		return;
	}
	id = node_json(a->config.scratch, doc, rid, AGENT_ID);
	for (i = 0; i < a->call_cap; ++i)
	{
		ui_agent_call* c = &a->calls[i];
		if (c->state != CALL_FREE && dd_string_eq(cstr(c->id), id))
		{
			c->cancelled = true;
			if (c->state == CALL_WAIT_JOB)
			{
				ui_agent_job_cancel(a, c->job);
			}
			c->state = CALL_FREE;
		}
	}
}

static void handle(ui_agent* a, dd_string line)
{
	const txt_json* doc = parse_json(a->config.scratch, line);
	txt_json_node root;
	txt_json_node method;
	txt_json_node idn;
	txt_json_node params;
	dd_string id = dd_string_make(NULL, 0);
	dd_string m;
	if (doc == NULL)
	{
		send_error(a, dd_string_make(NULL, 0), -32700, "the line is not JSON");
		return;
	}
	root = txt_json_root(doc);
	if (txt_json_kind_of(doc, root) != TXT_JSON_OBJECT)
	{
		send_error(a, dd_string_make(NULL, 0), -32600, "a request is an object");
		return;
	}
	method = txt_json_find(doc, root, cstr("method"));
	idn = txt_json_find(doc, root, cstr("id"));
	params = txt_json_find(doc, root, cstr("params"));
	if (idn != TXT_JSON_NONE)
	{
		id = node_json(a->config.scratch, doc, idn, AGENT_ID);
	}
	if (method == TXT_JSON_NONE || txt_json_kind_of(doc, method) != TXT_JSON_STRING)
	{
		if (idn != TXT_JSON_NONE && txt_json_find(doc, root, cstr("result")) == TXT_JSON_NONE &&
		    txt_json_find(doc, root, cstr("error")) == TXT_JSON_NONE)
		{
			send_error(a, id, -32600, "a request names its method");
		}
		return;
	}
	m = txt_json_string(doc, method);
	if (dd_string_eq(m, cstr("initialize")))
	{
		initialize(a, id, doc, params);
	}
	else if (dd_string_eq(m, cstr("server/discover")))
	{
		server_discover(a, id);
	}
	else if (dd_string_eq(m, cstr("ping")))
	{
		txt_json_writer* jw = writer(a, 256);
		if (jw != NULL)
		{
			begin_reply(jw, id);
			txt_json_writer_key(jw, cstr("result"));
			txt_json_writer_object(jw);
			txt_json_writer_end_object(jw);
			txt_json_writer_end_object(jw);
			send(a, jw);
		}
	}
	else if (dd_string_eq(m, cstr("tools/list")))
	{
		tools_list(a, id);
	}
	else if (dd_string_eq(m, cstr("tools/call")))
	{
		tools_call(a, id, doc, params);
	}
	else if (dd_string_eq(m, cstr("notifications/cancelled")))
	{
		cancelled(a, doc, params);
	}
	else if (idn != TXT_JSON_NONE)
	{
		send_error(a, id, -32601, "no such method");
	}
}

void ui_agent_line(void* ctx, dd_string line)
{
	ui_agent* a = (ui_agent*)ctx;
	dd_arena_mark mark;
	if (a == NULL || a->magic != AGENT_MAGIC || a->ended != 0)
	{
		return;
	}
	mark = dd_arena_save(a->config.scratch);
	handle(a, line);
	dd_arena_restore(a->config.scratch, mark);
}

void ui_agent_ended(void* ctx)
{
	ui_agent* a = (ui_agent*)ctx;
	uint32_t i;
	if (a == NULL || a->magic != AGENT_MAGIC)
	{
		return;
	}
	for (i = 0; i < a->call_cap; ++i)
	{
		if (a->calls[i].state == CALL_WAIT_JOB)
		{
			ui_agent_job_cancel(a, a->calls[i].job);
		}
		a->calls[i].state = CALL_FREE;
	}
	a->ended = 1;
	if (a->config.host.quit != NULL)
	{
		a->config.host.quit(a->config.host.ctx, 0);
	}
}

int ui_agent_run_tool(ui_agent* agent, const ui_agent_command_line* line)
{
	dd_arena_mark mark = dd_arena_save(agent->config.scratch);
	const ui_agent_tool* t = find_tool(agent, line->tool);
	ui_agent_call* c;
	dd_string json;
	dd_error error;
	uint8_t* storage;
	const txt_json* doc;
	uint32_t guard;
	int code;
	if (t == NULL)
	{
		note(agent, cstr("no such tool: the session's tools/list names them"));
		dd_arena_restore(agent->config.scratch, mark);
		return 2;
	}
	storage = (uint8_t*)dd_arena_alloc(agent->config.scratch, 64u * 1024u, 1);
	memset(&error, 0, sizeof error);
	if (storage == NULL ||
	    ui_agent_tool_arguments_json(schema_of(t), ld_view_string_make(line->tool_arguments, line->tool_argument_count),
	                                 agent->config.scratch, dd_slice_u8_make(storage, 64u * 1024u), &json,
	                                 &error) != DD_OK)
	{
		note(agent, cstr(error.text[0] != 0 ? error.text : "the arguments could not be read"));
		dd_arena_restore(agent->config.scratch, mark);
		return 2;
	}
	doc = parse_json(agent->config.scratch, json);
	c = call_new(agent);
	if (doc == NULL || c == NULL)
	{
		note(agent, cstr("the call could not be made"));
		dd_arena_restore(agent->config.scratch, mark);
		return 2;
	}
	c->console = true;
	copy_cstr(dd_slice_u8_make((uint8_t*)c->tool, sizeof c->tool), t->name);
	agent->answered = 0;
	agent->exit_code = 2;
	run(agent, c, t, doc, txt_json_root(doc));
	/* A tool that waits is pumped until it is answered. */
	for (guard = 0; c->state != CALL_FREE && guard < 1000000u; ++guard)
	{
		uint32_t wait = ui_agent_tick(agent);
		if (c->state == CALL_FREE || agent->config.host.pump == NULL)
		{
			break;
		}
		if (!agent->config.host.pump(agent->config.host.ctx, wait == UINT32_MAX ? 16u : wait))
		{
			break;
		}
	}
	code = agent->answered != 0 ? agent->exit_code : 2;
	/* A loop that stops - the application quitting - while the call still waits stops its job, as an ended session
	   does. */
	if (c->state == CALL_WAIT_JOB)
	{
		ui_agent_job_cancel(agent, c->job);
	}
	c->state = CALL_FREE;
	dd_arena_restore(agent->config.scratch, mark);
	return code;
}
