// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what ui's tests run over - an offscreen ui with no system under it: a fake host over draw's fixed text
// engine, a clipboard in memory, popups recorded rather than made, a clock the test moves; a window whose block and
// arenas come from the test's tally; input simulated in pixels or at a control; frames drawn by the CPU rasteriser,
// each layer into a picture of its own and composited per surface; golden pictures; a recorder of what a view hears.
// Everything is taken from the test's tally and given back by ui_test_end, so a test leaks nothing.

#ifndef UI_TEST_SUPPORT_H
#define UI_TEST_SUPPORT_H

#include "dd_test.h"
#include "libdesktop/ui.h"
#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/raster.h"
#include "libdesktop/draw/test_host.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	UI_TEST_POPUPS = 16,
	UI_TEST_TEXTURES = 64,
	UI_TEST_LAYERS = 64,
	UI_TEST_SURFACES = 17, /* the window and its popups */
	UI_TEST_CLIPBOARD = 4096,
	UI_TEST_EVENTS = 128,
	UI_TEST_EVENT_TEXT = 8192,
	UI_TEST_COMMANDS = 16
};

/* ---- The fake host -------------------------------------------------------------------------------------------- */

/* A popup the host was asked to make. */
typedef struct ui_test_popup
{
	uint32_t popup; /* ui's number for it; 0: never asked */
	uint32_t kind;  /* ui_popup_kind */
	uint32_t flags;
	ld_rect bounds;
	bool open;
	char title[64];
} ui_test_popup;

/* The host: draw's fixed text engine and a text cache over it, the atlas and textures the frames are drawn from, a
   clock, and a record of everything ui asked. Faces are "Test Sans" (the code face "Test Mono") at these sizes, in
   pixels at scale 1: body 16, small 12, title 20, mega 32, code 16, icons 16, small icons 12, headings 28, 24, 20; the
   engine sets every glyph half an em wide (code three fifths) and every line an em tall. */
typedef struct ui_test_host
{
	dd_test* t;
	ui_host host; /* what a window is given */
	draw_text_host engine;
	draw_text_cache* text;
	draw_atlas* atlas;
	draw_textures* textures;
	dd_slice_u8 text_block;
	dd_slice_u8 atlas_block;
	dd_slice_u8 textures_block;
	double now;           /* the clock, in seconds: what host.now answers */
	uint32_t invalidated; /* times a window asked to be drawn */
	uint32_t wakes;       /* times a window asked to be ticked, and the last time it asked for */
	double wake_at;
	uint8_t clipboard[UI_TEST_CLIPBOARD];
	size_t clipboard_len;
	bool clipboard_has; /* the clipboard holds text */
	ui_test_popup popups[UI_TEST_POPUPS];
	uint32_t popup_opens;
	uint32_t popup_closes;
	bool refuse_popups; /* popup_open answers DD_REFUSED */
	uint32_t cursor;
	ld_rect ime;
	bool ime_on;
	uint32_t window_commands[UI_TEST_COMMANDS]; /* what a drawn caption's buttons asked, in turn */
	uint32_t window_command_count;
	uint32_t window_state; /* what window_state answers: UI_WINDOW_* */
	uint32_t access_count; /* accessibility's notifications, and the last */
	uint32_t access_change;
	uint32_t access_view;
	uint32_t access_id;
	uint64_t access_item;
	uint32_t drags; /* drags out begun */
	uint64_t texture_keys[UI_TEST_TEXTURES];
	draw_texture_ref texture_refs[UI_TEST_TEXTURES];
} ui_test_host;

/* Makes the host's text cache, atlas and textures from t's tally. DD_NO_MEMORY, with nothing held, when it refuses. */
dd_status ui_test_host_init(ui_test_host* h, dd_test* t);
void ui_test_host_fini(ui_test_host* h);

/* Puts a picture of width by height pixels, all of colour (0xAARRGGBB), into the host's textures: its ref, or a zero
   ref with the test failed. */
draw_texture_ref ui_test_texture(ui_test_host* h, int32_t width, int32_t height, uint32_t colour);

/* ---- A window ------------------------------------------------------------------------------------------------- */

/* A layer's picture, kept from frame to frame as the platform keeps a layer's target. */
typedef struct ui_test_layer
{
	uint32_t key; /* 0: free */
	uint32_t surface;
	ld_rect bounds;
	float opacity;
	draw_layer_transform transform;
	dd_slice_u8 pixels;
	dd_image_slice image;
} ui_test_layer;

/* A surface's picture: the window's, or a popup's, its layers composited over its ground. */
typedef struct ui_test_surface
{
	uint32_t surface;
	bool used;
	ld_rect bounds;
	dd_slice_u8 pixels;
	dd_image_slice image;
} ui_test_surface;

typedef struct ui_test_window
{
	dd_test* t;
	ui_test_host* host;
	ui_window* w;
	dd_slice_u8 block;
	dd_arena scratch; /* the window's working memory */
	dd_arena frame;   /* a frame's lists, restored at the next frame */
	dd_arena raster;  /* the rasteriser's working memory */
	dd_arena_mark frame_start;
	ui_app_def tables; /* where the test gives none */
	ui_frame last;     /* the last frame, valid until the next */
	bool drew;         /* it drew anything */
	uint64_t frames;
	ld_size size;
	float scale;
	ui_test_layer layers[UI_TEST_LAYERS];
	ui_test_surface surfaces[UI_TEST_SURFACES];
} ui_test_window;

/* A window of size pixels at scale over h, its tables tables (null: none but a name), its own callback fn with app
   (null: none). Its block and arenas come from the test's tally. */
dd_status ui_test_window_open(ui_test_window* tw, ui_test_host* h, const ui_app_def* tables, ld_size size, float scale,
                              ui_window_fn* fn, void* app);
/* Closes every view and gives everything back. */
void ui_test_window_close(ui_test_window* tw);

/* One frame: ui_window_frame into the frame arena; each layer drawn into its own picture by the rasteriser, on one
   thread with the plain kernels; and every surface composited. Whether anything was drawn. The test fails where the
   frame or the rasteriser does. */
bool ui_test_frame(ui_test_window* tw);

/* A surface's picture after the last frame: BGRA8, its ground under its layers; empty for one that is not open. */
dd_image_view ui_test_pixels(const ui_test_window* tw, uint32_t surface);
/* One pixel of it, as 0xAARRGGBB; 0 outside it. */
uint32_t ui_test_pixel(const ui_test_window* tw, uint32_t surface, int32_t x, int32_t y);

/* Moves the clock by seconds and ticks the window, as the platform does when the host's wake comes due. */
void ui_test_advance(ui_test_window* tw, double seconds);

/* Resizes the window, in pixels, at scale. */
void ui_test_resize(ui_test_window* tw, ld_size size, float scale);

/* ---- Input ---------------------------------------------------------------------------------------------------- */

/* One input, its time the clock's. Whether ui took it. */
bool ui_test_input(ui_test_window* tw, const ui_input* in);

/* The pointer, in the pixels of surface 0. */
bool ui_test_move(ui_test_window* tw, float x, float y);
bool ui_test_down(ui_test_window* tw, float x, float y, uint16_t button, uint16_t clicks);
bool ui_test_up(ui_test_window* tw, float x, float y, uint16_t button);
/* A move there, a press and a release. */
bool ui_test_click(ui_test_window* tw, float x, float y);
bool ui_test_double_click(ui_test_window* tw, float x, float y);
bool ui_test_right_click(ui_test_window* tw, float x, float y);
/* A press at from, moves to to in steps, and a release there. */
bool ui_test_drag(ui_test_window* tw, ld_pointf from, ld_pointf to, uint32_t steps);
bool ui_test_wheel(ui_test_window* tw, float x, float y, float dx, float dy);
/* The same on another surface: a popup's. */
bool ui_test_click_on(ui_test_window* tw, uint32_t surface, float x, float y);
bool ui_test_move_on(ui_test_window* tw, uint32_t surface, float x, float y);

/* A key down and up, with modifiers; text typed, as UI_IN_TEXT; a chord written as the agent writes one, "ctrl+O". */
bool ui_test_key(ui_test_window* tw, uint16_t key, uint16_t mods);
bool ui_test_type(ui_test_window* tw, const char* text);
bool ui_test_chord(ui_test_window* tw, const char* chord);

/* The window gains or loses the keyboard. */
void ui_test_activate(ui_test_window* tw, bool active);

/* Where control id of view lies, in its surface's pixels, and its centre; empty for one not shown. */
ld_rectf ui_test_rect(const ui_view* view, uint32_t id);
ld_pointf ui_test_centre(const ui_view* view, uint32_t id);
/* A click, a move and a right click at the centre of control id, on its view's surface. */
bool ui_test_click_control(ui_test_window* tw, const ui_view* view, uint32_t id);
bool ui_test_hover_control(ui_test_window* tw, const ui_view* view, uint32_t id);
bool ui_test_right_click_control(ui_test_window* tw, const ui_view* view, uint32_t id);

/* ---- What a view hears ---------------------------------------------------------------------------------------- */

/* One event heard: its fields, its value or number, and its text copied into the recorder. */
typedef struct ui_test_heard
{
	uint16_t type;
	uint16_t via;
	uint32_t id;
	uint64_t item;
	int64_t value;
	double number;
	dd_string text;
} ui_test_heard;

/* An answer a test gives a query - or a drop, the effect it had - consulted before the recorder's own: UI_ANSWERED, or
   UI_DEFAULT to leave it. */
typedef uint32_t ui_test_answer_fn(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply);

/* Records what a view - or a window - hears, and answers its queries as the test sets. */
typedef struct ui_test_recorder
{
	ui_test_heard heard[UI_TEST_EVENTS];
	uint32_t count;
	uint32_t dropped;
	uint8_t text[UI_TEST_EVENT_TEXT];
	size_t text_used;
	/* Answers */
	ui_test_answer_fn* answer;
	void* answer_ctx;
	uint32_t notify;          /* what it returns for a notification: UI_DEFAULT */
	dd_string tooltip;        /* UI_Q_TOOLTIP's heading; empty: unanswered */
	dd_string why;            /* UI_Q_WHY */
	draw_texture_ref picture; /* UI_Q_PICTURE; generation 0: unanswered */
	ld_size picture_size;
	bool pending;             /* UI_Q_PICTURE answers pending */
	const ui_choice* choices; /* UI_Q_MENU and UI_Q_COMPLETIONS */
	size_t choice_count;
	bool refuse_close; /* UI_Q_CLOSE answers no */
	bool refuse_text;  /* UI_Q_VALIDATE answers no */
} ui_test_recorder;

/* The callbacks: app is the recorder. */
uint32_t ui_test_record(void* app, ui_view* view, const ui_event* e, ui_reply* reply);
uint32_t ui_test_record_window(void* app, ui_window* w, const ui_event* e, ui_reply* reply);

void ui_test_recorder_clear(ui_test_recorder* r);
/* The last event of a type heard (0: any), or null; how many of a type were heard. */
const ui_test_heard* ui_test_last(const ui_test_recorder* r, uint16_t type);
uint32_t ui_test_count(const ui_test_recorder* r, uint16_t type);

/* ---- A fixture: the host, a window and two recorders, in one allocation of the tally -------------------------- */

typedef struct ui_test_fixture
{
	dd_test* t;
	ui_test_host host;
	ui_test_window window;
	ui_test_recorder heard;        /* what views shown with ui_test_show hear */
	ui_test_recorder window_heard; /* what the window's own callback hears */
} ui_test_fixture;

/* A fixture with a window of size pixels at scale; null, with the test failed, where it cannot be made. */
ui_test_fixture* ui_test_begin(dd_test* t, const ui_app_def* tables, ld_size size, float scale);
void ui_test_end(ui_test_fixture* fx);

/* Shows view filling the window - one slot, number 0 - with the fixture's recorder as its callback, and draws a
   frame. */
dd_status ui_test_show(ui_test_fixture* fx, ui_view* view);

/* ---- Pictures ------------------------------------------------------------------------------------------------- */

/* Checks image against its line in golden/ui/ui.digest of the data folder: its name, its size ("640x480"), its format
   ("bgra8") and the 64-bit hash of its pixels that ui_test_image_hash makes, in 16 hex digits. Where the line is
   missing or differs the test fails, saying the picture's line, and the picture is written to the --out folder as
   <name>.pam, to be looked at - and, where it is right, its line recorded by hand. */
bool ui_test_golden(dd_test* t, const char* name, dd_image_view image);

/* Writes a picture as a PAM file (RGB_ALPHA) to the --out folder. */
bool ui_test_write_image(dd_test* t, const char* name, dd_image_view image);

/* A hash of a picture's pixels - FNV-1a, 64 bits, over its rows of four bytes a pixel, the padding left out - for a
   check that two frames are the same, and a golden's digest. */
uint64_t ui_test_image_hash(dd_image_view image);

/* ---- The snapshot --------------------------------------------------------------------------------------------- */

/* The window's snapshot, packed from the test's tally: give it back with dd_block_free(&s->block, t->alloc). Null, with
   the test failed, where it cannot be made. */
const ui_snapshot* ui_test_snapshot(ui_test_window* tw);
/* The first node of a role (0: any) named name, or null. */
const ui_snapshot_node* ui_test_node(const ui_snapshot* s, uint32_t role, const char* name);
/* The first node of view numbered view and control id, or null. */
const ui_snapshot_node* ui_test_node_of(const ui_snapshot* s, uint32_t view, uint32_t id);

/* Room for a C string a test keeps: its array and its size, the terminator's byte included. */
typedef struct ui_test_chars
{
	char* p;
	size_t len;
} ui_test_chars;

/* The snapshot's string at ref, copied into out as a C string, cut to fit; nothing for room of no size. */
void ui_test_keep(const ui_snapshot* s, dd_ref ref, ui_test_chars out);

#endif
