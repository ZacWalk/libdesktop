// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: hello, in C on the views design (docs/ui.md): one window, its arrangement one slot, showing one view - a
// heading, a count, a greeting, an edit, a button, a check that shows more, and a close button - and, where the platform
// hit-tests a drawn caption, a caption the view draws itself. Its definition is static data; its block is the struct
// below, which it writes and then calls ui_update; what the user does reaches it as events. It is the README's C
// program, and a test: --offscreen opens the window where the desktop never shows it, and ends with 0 once a frame has
// been presented - 1 if none was. A run nobody sees - that test, or an agent's session that does not ask to be seen -
// has no name, so its log and settings stay in memory and it writes no file; the agent still hears its name.

#include "libdesktop/platform.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/ui.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	WINDOW_MAIN = 1,
	SLOT_MAIN = 1,
	TIMER_SELF_TEST = 1
};

/* The controls the application names. */
enum
{
	ID_CAPTION = 1,
	ID_TITLE,
	ID_MINIMISE,
	ID_MAXIMISE,
	ID_CAPTION_CLOSE,
	ID_HEADING,
	ID_COUNT,
	ID_GREETING,
	ID_NAME,
	ID_PRESS,
	ID_DETAILS,
	ID_MORE,
	ID_CLOSE
};

/* The view's block: its header, then each control's state and the buffers of the text it changes. */
typedef struct hello_view
{
	ui_view view;
	ui_box_state root;
	ui_box_state caption;
	ui_label_state title;
	ui_button_state minimise;
	ui_button_state maximise;
	ui_button_state caption_close;
	ui_box_state content;
	ui_label_state heading;
	ui_label_state count;
	char count_text[64];
	ui_label_state greeting;
	char greeting_text[96];
	ui_edit_state name;
	char name_text[64];
	ui_button_state press;
	ui_check_state details;
	ui_label_state more;
	ui_button_state close;
} hello_view;

/* The definition: each control's kind, id, layout and label, and where its state lives in the block. */
static const ui_def hello_def[] = {
	{.kind = UI_COLUMN, .children = 2, .state = offsetof(hello_view, root)},
	/* A caption it draws: dragging it moves the window; its buttons run ui's own commands. */
	{.kind = UI_ROW,
     .children = 4,
     .id = ID_CAPTION,
     .height = 32,
     .pad_x = 8,
     .align = UI_ALIGN_CENTRE,
     .state = offsetof(hello_view, caption),
     .flags = UI_CAPTION},
	{.kind = UI_LABEL,
     .id = ID_TITLE,
     .grow = 1,
     .state = offsetof(hello_view, title),
     .text = DD_STR("libdesktop hello")},
	{.kind = UI_BUTTON,
     .id = ID_MINIMISE,
     .width = 46,
     .state = offsetof(hello_view, minimise),
     .icon = 0xE921,
     .command = UI_CMD_MINIMISE,
     .style = UI_BUTTON_ICON,
     .flags = UI_NO_FOCUS},
	{.kind = UI_BUTTON,
     .id = ID_MAXIMISE,
     .width = 46,
     .state = offsetof(hello_view, maximise),
     .icon = 0xE922,
     .command = UI_CMD_MAXIMISE,
     .style = UI_BUTTON_ICON,
     .flags = UI_NO_FOCUS,
     .restore_icon = 0xE923},
	{.kind = UI_BUTTON,
     .id = ID_CAPTION_CLOSE,
     .width = 46,
     .state = offsetof(hello_view, caption_close),
     .icon = 0xE8BB,
     .command = UI_CMD_CLOSE,
     .style = UI_BUTTON_ICON,
     .flags = UI_NO_FOCUS},
	/* What it shows. */
	{.kind = UI_COLUMN, .children = 8, .grow = 1, .pad = 16, .gap = 12, .state = offsetof(hello_view, content)},
	{.kind = UI_LABEL,
     .id = ID_HEADING,
     .state = offsetof(hello_view, heading),
     .text = DD_STR("Hello from C"),
     .style = UI_TEXT_HEADING},
	{.kind = UI_LABEL,
     .id = ID_COUNT,
     .state = offsetof(hello_view, count),
     .buffer = offsetof(hello_view, count_text),
     .capacity = sizeof(((hello_view*)0)->count_text)},
	{.kind = UI_LABEL,
     .id = ID_GREETING,
     .state = offsetof(hello_view, greeting),
     .buffer = offsetof(hello_view, greeting_text),
     .capacity = sizeof(((hello_view*)0)->greeting_text)},
	{.kind = UI_EDIT,
     .id = ID_NAME,
     .width = 240,
     .state = offsetof(hello_view, name),
     .buffer = offsetof(hello_view, name_text),
     .capacity = sizeof(((hello_view*)0)->name_text),
     .text = DD_STR("Your name")},
	{.kind = UI_BUTTON,
     .id = ID_PRESS,
     .state = offsetof(hello_view, press),
     .text = DD_STR("&Press me"),
     .flags = UI_PRIMARY},
	{.kind = UI_CHECK, .id = ID_DETAILS, .state = offsetof(hello_view, details), .text = DD_STR("Show &details")},
	{.kind = UI_LABEL,
     .id = ID_MORE,
     .state = offsetof(hello_view, more),
     .text = DD_STR("Every pixel is drawn by draw's rasteriser or a GPU, from the list ui recorded for the view."),
     .style = UI_TEXT_MUTED,
     .flags = UI_HIDDEN | UI_WRAP,
     .motion = UI_MOTION_FADE},
	{.kind = UI_BUTTON,
     .id = ID_CLOSE,
     .state = offsetof(hello_view, close),
     .text = DD_STR("&Close"),
     .command = UI_CMD_CLOSE,
     .flags = UI_CANCEL},
};

/* The window's arrangement: one slot that fills it. */
static const ui_slot hello_slots[] = {
	{.slot = SLOT_MAIN, .dock = UI_FILL},
};

typedef struct hello_app
{
	hello_view main;
	int32_t presses;
	bool offscreen;
	int exit_code;
} hello_app;

static hello_app app;

static dd_string text_of(const char* s)
{
	return dd_string_cstr(s);
}

static void show_count(hello_view* v, int32_t presses)
{
	(void)snprintf(v->count_text, sizeof v->count_text, "The button has been pressed %" PRId32 " times.", presses);
	ui_update(&v->view, ID_COUNT);
}

static void show_greeting(hello_view* v, dd_string name)
{
	if (name.len == 0)
	{
		(void)snprintf(v->greeting_text, sizeof v->greeting_text, "Hello, stranger!");
	}
	else
	{
		(void)snprintf(v->greeting_text, sizeof v->greeting_text, "Hello, %.*s!", (int)(name.len < 60 ? name.len : 60),
		               (const char*)name.p);
	}
	ui_update(&v->view, ID_GREETING);
}

/* What the view hears: what each control means, and its own life. What it does not take - a command's key, a close -
   it leaves to ui with UI_DEFAULT. */
static uint32_t hello_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	hello_app* a = (hello_app*)ctx;
	hello_view* v = (hello_view*)view;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_OPENED:
		/* The self-test looks at the window once it has had time to draw. */
		if (a->offscreen)
		{
			(void)ui_view_timer(view, TIMER_SELF_TEST, 300);
		}
		return UI_DONE;
	case UI_EV_PRESS:
		if (e->id == ID_PRESS)
		{
			a->presses += 1;
			show_count(v, a->presses);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_TOGGLE:
		if (e->id == ID_DETAILS)
		{
			ui_show(view, ID_MORE, e->in.value != 0);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CHANGE:
		/* The edit keeps its own text in its buffer; the greeting follows it as it is typed. */
		if (e->id == ID_NAME)
		{
			show_greeting(v, e->in.text);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_TIMER:
		if (e->id == TIMER_SELF_TEST)
		{
			pf_window_info info;
			bool drew = pf_window_get(WINDOW_MAIN, &info) == DD_OK && info.frames > 0;
			a->exit_code = drew ? 0 : 1;
			sys_log_write(pf_log(), SYS_LOG_MESSAGE, text_of("hello"),
			              text_of(drew ? "the self-test saw a frame" : "the self-test saw no frame"));
			pf_quit(a->exit_code);
			return UI_DONE;
		}
		return UI_DEFAULT;
	default: return UI_DEFAULT;
	}
}

static dd_status app_start(void* ctx, const pf_start* start)
{
	hello_app* a = (hello_app*)ctx;
	pf_window_desc desc;
	ui_window* w;
	bool drawn_caption = (pf_capabilities() & PF_CAP_DRAWN_CAPTION) != 0;
	dd_status status;
	size_t i;
	/* The application's log is the platform's, open before start: <name>.log beside the program, with the last run's as
	   <name>.previous.log - or, for a run with no name, in memory alone. */
	sys_log_write(pf_log(), SYS_LOG_MESSAGE, text_of("hello"), text_of("started"));
	for (i = 1; i < start->args.len; ++i)
	{
		dd_string arg = start->args.p[i];
		if (arg.len == 11 && memcmp(arg.p, "--offscreen", 11) == 0)
		{
			a->offscreen = true;
		}
	}
	memset(&desc, 0, sizeof desc);
	desc.title = text_of("libdesktop hello");
	desc.size.width = 640;
	desc.size.height = 420;
	if (drawn_caption)
	{
		desc.flags |= PF_WINDOW_DRAWN_CAPTION;
	}
	/* An agent's session keeps it out of sight itself, unless the session asks to be seen. */
	if (a->offscreen)
	{
		desc.flags |= PF_WINDOW_OFFSCREEN;
	}
	status = pf_window_open(WINDOW_MAIN, &desc);
	if (status != DD_OK)
	{
		return status;
	}
	/* The window's ui lives in its block: the application gives it its slots and shows its view in one. */
	w = pf_window_ui(WINDOW_MAIN);
	ui_window_set_slots(w, (ui_slot_list){hello_slots, sizeof hello_slots / sizeof hello_slots[0]});
	a->main.view.def = hello_def;
	a->main.view.count = (uint32_t)(sizeof hello_def / sizeof hello_def[0]);
	a->main.view.size = (uint32_t)sizeof a->main;
	a->main.view.name = text_of("hello");
	(void)snprintf(a->main.count_text, sizeof a->main.count_text, "The button has been pressed 0 times.");
	(void)snprintf(a->main.greeting_text, sizeof a->main.greeting_text, "Hello, stranger!");
	status = ui_window_set_view(w, SLOT_MAIN, &a->main.view, hello_heard, a);
	if (status != DD_OK)
	{
		return status;
	}
	/* Where the system draws the caption, the view's own is hidden: it takes no room. */
	if (!drawn_caption)
	{
		ui_show(&a->main.view, ID_CAPTION, false);
	}
	return DD_OK;
}

/* The tables name the application to an agent, whether or not the run has a name of its own. */
static const ui_app_def hello_tables = {.name = DD_STR("Hello")};

/* Whether the command line asks for a run nobody sees: --offscreen, or an agent's session or tool that does not ask to
   be seen. Its switches are ASCII, so the bytes main is given serve, whatever their encoding. */
static bool unseen_run(int argc, char** argv)
{
	dd_string parts[64];
	ui_agent_command_line line;
	ui_agent_options options;
	size_t count = 0;
	for (int i = 0; i < argc && count < sizeof parts / sizeof parts[0]; ++i)
	{
		if (i > 0 && strcmp(argv[i], "--offscreen") == 0)
		{
			return true;
		}
		parts[count] = text_of(argv[i]);
		count += 1;
	}
	ui_agent_command_line_parse(dd_view_string_make(parts, count), &line);
	ui_agent_command_line_options(&line, &options);
	return ui_agent_command_line_wanted(&line) && options.presence != (uint32_t)UI_AGENT_PRESENCE_VISIBLE;
}

int main(int argc, char** argv)
{
	pf_config config;
	pf_app callbacks;
	int code;
	memset(&config, 0, sizeof config);
	/* A run nobody sees keeps no files: with no name, its log and settings are held in memory. */
	if (!unseen_run(argc, argv))
	{
		config.name = hello_tables.name;
	}
	config.ui = &hello_tables;
	config.alloc = sys_heap_allocator();
	memset(&callbacks, 0, sizeof callbacks);
	callbacks.ctx = &app;
	callbacks.start = app_start;
	code = pf_run(&config, &callbacks);
	return code != 0 ? code : app.exit_code;
}
