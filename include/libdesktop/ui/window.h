// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a window's ui. Platform gives each native window a block holding its ui_window, feeds it input, the clock
// and its size, and presents the layers each frame lists. A window's arrangement is static data - slots docked to its
// edges, with splitters - and the application puts a view in each slot and swaps it. Popups - menus, lists, tooltips,
// bubbles and dialogs - are surfaces of the same window, each a native window the host makes, each showing a view.
// Nothing here allocates: a window is one block, and its views are the application's. C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_WINDOW_H
#define LIBDESKTOP_UI_WINDOW_H

#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/host.h"
#include "libdesktop/ui/theme.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Slots ---------------------------------------------------------------------------------------------------- */

/* A slot's splitter: the slot's size along its dock's axis, in dips, held between min and max (0: none) as the user
   drags its bar. A slot with none takes the size its view asks. */
typedef struct ui_split
{
	int16_t initial;
	int16_t min;
	int16_t max;
	int16_t max_divisor; /* positive: also cap at the full window's extent divided by this */
} ui_split;

/* A slot of a window's arrangement: static data. Slots take their edges in the order they are listed, each from what
   those before it left. */
typedef struct ui_slot
{
	uint32_t slot; /* the application's number for it */
	uint16_t dock; /* ui_dock */
	ui_split split;
	uint16_t hidden;   /* 1: it starts hidden (ui_window_show_slot) */
	uint16_t motion;   /* UI_MOTION_* | UI_CURVE_*: as it is shown or hidden, and as its view is swapped */
	uint16_t duration; /* ms; 0: the theme's */
} ui_slot;

/* ---- The window ----------------------------------------------------------------------------------------------- */

/* What a window is made from. Zero is the default of every field it can be. Everything it points to outlives it. */
typedef struct ui_window_config
{
	const ui_host* host;
	const ui_app_def* tables; /* the application's strings, commands, menus and theme */
	ui_window_fn* fn;         /* the window's own callback, and what it is called with; may be null */
	void* app;
	dd_arena* scratch;    /* where a call takes its working memory: text laid out to hit a point, a paste; each
	                         call restores it. The platform's, growable */
	uint64_t key;         /* the platform's key for the window: what ui_agent and the host name it by */
	ld_size size;         /* its client area, in pixels */
	float scale;          /* pixels per dip; 0: 1 */
	uint32_t slots;       /* the most slots it arranges; 0: 16 */
	uint32_t popups;      /* the most popups open at once - a menu and its submenus, a tooltip, dialogs; 0: 8 */
	uint32_t timers;      /* the most timers its views run at once; 0: 32 */
	uint32_t parts;       /* the parts whose last commands it remembers for damage: tiles, rows; 0: 4096 */
	uint32_t reply_bytes; /* the text a query's answer takes; 0: 16 KiB */
	uint32_t reply_rows;  /* the rows a query's answer takes - a menu's, completions; 0: 256 */
	uint32_t reserved;
} ui_window_config;

/* The block a window made from config needs, in bytes; 0 for a config that cannot be made (no host). */
size_t ui_window_size(const ui_window_config* config);

/* A window in block, which is at least ui_window_size bytes, aligned to 8, and the caller's, which must outlive it.
   DD_INVALID_ARGUMENT for a config with no host, no text cache, no scratch or no tables, or a block too small. */
dd_status ui_window_init(dd_slice_u8 block, const ui_window_config* config, ui_window** out);

/* Closes every view - each hears UI_EV_CLOSED - and every popup, through the host. The block is the caller's again. */
void ui_window_close(ui_window* w);

/* The configuration's key and tables. */
uint64_t ui_window_key(const ui_window* w);
const ui_app_def* ui_window_tables(const ui_window* w);

/* ---- Slots and views ------------------------------------------------------------------------------------------ */

/* A window's arrangement: the application's array of slots, in the order they take their edges. */
typedef struct ui_slot_list
{
	const ui_slot* p;
	size_t len;
} ui_slot_list;

/* The window's arrangement: static data it holds, read when it lays out. Views already in slots that keep their
   number stay; a view whose slot is gone is closed. More slots than the config's stop the program. */
void ui_window_set_slots(ui_window* w, ui_slot_list slots);

/* Puts view in slot, checked first - every offset and capacity inside its block, every id unique, every count of
   children consistent, every state the size its kind takes - which stops the program on any mismatch. The view hears
   UI_EV_OPENED (after the callback running, where one is), and the view it replaces hears UI_EV_CLOSED, after which
   its block is the application's again. A null view empties the slot. A view shown elsewhere moves here whole, hearing
   neither. DD_NOT_FOUND for no such slot. */
dd_status ui_window_set_view(ui_window* w, uint32_t slot, ui_view* view, ui_view_fn* fn, void* app);

/* The view in slot, or null. */
ui_view* ui_window_view(const ui_window* w, uint32_t slot);

/* Shows or hides slot - its transition running where its ui_slot names one - and whether it shows. Hiding the slot with
   the keyboard gives the keyboard to the first view still shown. */
void ui_window_show_slot(ui_window* w, uint32_t slot, bool shown);
bool ui_window_slot_shown(const ui_window* w, uint32_t slot);

/* A splitter's place: the slot's size in dips, which the user drags and the application saves and restores. */
float ui_window_slot_size(const ui_window* w, uint32_t slot);
void ui_window_set_slot_size(ui_window* w, uint32_t slot, float size);

/* The view with the window's keyboard, or null; and gives it the keyboard, at its focused control. */
ui_view* ui_window_focus(const ui_window* w);
void ui_window_set_focus(ui_window* w, ui_view* view);

/* The view named name, in a slot or a popup, or null: what the agent finds views by. */
ui_view* ui_window_find(const ui_window* w, dd_string name);

/* ---- Dialogs and bubbles -------------------------------------------------------------------------------------- */

/* ui_dialog_desc.flags */
enum
{
	UI_DIALOG_MODAL = 0x0001, /* the owner takes no input while it shows */
	UI_DIALOG_RESIZABLE = 0x0002,
	/* No system caption. The view supplies its own close control and marks inert move areas with UI_CAPTION. */
	UI_DIALOG_DRAWN_CAPTION = 0x0004
};

typedef struct ui_dialog_desc
{
	dd_string title; /* its name and, unless drawn, its system caption; valid for the call */
	ld_sizef size;   /* in dips; 0: what its view asks, as wide as the theme's dialog_width */
	uint32_t flags;  /* UI_DIALOG_* */
	uint32_t reserved;
} ui_dialog_desc;

/* Shows view in a dialog: a window of its own over the owner window w, centred on it, which the host makes. The view
   is checked as ui_window_set_view checks it, and hears UI_EV_OPENED. Its answer is an event, and nothing waits:
   it closes with ui_view_close, hearing UI_EV_CLOSED. Its block may be static, since a dialog of a kind is open once.
   DD_LIMIT when the window's popups are all open; the host's status where it could not make the window. */
dd_status ui_dialog_show(ui_window* w, ui_view* view, ui_view_fn* fn, void* app, const ui_dialog_desc* desc);

/* Shows view in a bubble pointing at control id of anchor, as ui_dialog_show shows a dialog; a press outside it closes
   it. */
dd_status ui_bubble_show(ui_view* anchor, uint32_t id, ui_view* view, ui_view_fn* fn, void* app);

/* Re-asks the hovered control's tooltip after its subject or data changes, without reopening a visible tooltip. */
void ui_tooltip_refresh(ui_view* view, uint32_t id);

/* Starts a new tooltip dwell for a part of the hovered control. Delay uses ui_def.tooltip_delay's units. */
void ui_tooltip_retarget(ui_view* view, uint32_t id, int16_t delay);

/* Enables or disables hover tooltips for an open view, including command tips. */
void ui_view_set_tooltips_enabled(ui_view* view, bool enabled);

/* ---- What the platform calls ---------------------------------------------------------------------------------- */

/* One input. Pointers are hit against the surface's views and controls, keys go to the control with the keyboard and
   then, unhandled, to its view, the commands' keys and the window; what a control means is heard by its view. Whether
   anything took it, so that the platform does its own default otherwise. */
bool ui_window_input(ui_window* w, const ui_input* in);

/* The client area's new size, in pixels, and its pixels per dip: laid out again at the next frame. */
void ui_window_resize(ui_window* w, ld_size size, float scale);

/* Changes what the kinds draw in; zero colours and metrics take their defaults. The views hear UI_EV_THEME. */
void ui_window_set_theme(ui_window* w, const ui_theme* theme);

/* Timers, transitions, the tooltip's wait and the caret's blink, at the host's clock's now. */
void ui_window_tick(ui_window* w, double now);

/* The window's fixed step: each canvas that wants it hears UI_EV_STEP, and is drawn again. */
void ui_window_step(ui_window* w, double now);

/* A worker's result, handed over on the window's thread: view hears UI_EV_POSTED with token, payload and the
   generation the work was asked for, by which it drops stale work, unless it is no longer shown in w - then the post is
   dropped. view is only compared until it is found to be shown: a pointer to a block since freed is safe to pass.
   payload is valid for the call. True when view heard it; false when it was dropped. */
bool ui_window_post(ui_window* w, ui_view* view, uint64_t token, dd_view_u8 payload, uint64_t generation);

/* A platform timer of view fired: it hears UI_EV_TIMER with item token and in.value count, unless it is no longer shown
   in w. view is only compared, as ui_window_post compares it. */
void ui_window_timer(ui_window* w, ui_view* view, uint64_t token, uint64_t count);

/* What the drag from outside that the last UI_IN_DRAG_ENTER or _OVER brought may do where it is, and after UI_IN_DROP
   what the drop did - the control's word (ui_input_drop_effect) or the view's answer to UI_EV_DROP, else what the last
   drag-over agreed: one UI_EFFECT_* of those the source allows (ui_input.effects), 0 where it may not land or nothing
   took it - what the platform tells the system. The drop's answer holds until the next UI_IN_DRAG_ENTER. */
uint32_t ui_window_drop_effect(const ui_window* w);

/* The tiers an agent's session grants, a bit each (1u << ui_agent_tier, agent.h): a command run via UI_VIA_AGENT whose
   table's tier is not among them is refused and not run, by whichever path it comes - a control's press, a menu's
   row, a key, a default button, ui_command_run. Reading is always granted and UI_AGENT_TIER_REFUSED never. A window
   starts with reading alone; the agent sets it before each act. */
void ui_window_set_agent_tiers(ui_window* w, uint32_t tiers);

/* The command refused so since the last call, which this clears; 0 for none. ui_window_act and ui_command_run answer
   DD_ACCESS_DENIED for an act that ran into one. */
uint32_t ui_window_agent_refused(ui_window* w);

/* Whether the window may close: each view, and then its ui_window_fn, is asked UI_Q_CLOSE. */
bool ui_window_may_close(ui_window* w);

/* What a drawn caption's hit test asks at a pixel of the window: client, the caption (UI_CAPTION), or one of its
   buttons (a UI_BUTTON running UI_CMD_MINIMISE, UI_CMD_MAXIMISE or UI_CMD_CLOSE). */
typedef enum ui_hit
{
	UI_HIT_CLIENT = 0,
	UI_HIT_CAPTION,
	UI_HIT_MINIMISE,
	UI_HIT_MAXIMISE,
	UI_HIT_CLOSE
} ui_hit;

ui_hit ui_window_hit(const ui_window* w, ld_point pixel);

/* Frames painted by this window since it was created. */
uint64_t ui_window_paints(const ui_window* w);

/* ---- The frame ------------------------------------------------------------------------------------------------ */

/* ui_layer.flags */
enum
{
	UI_LAYER_NEW = 0x0001,  /* first listed since its view was shown, or its size changed: drawn whole */
	UI_LAYER_DRAWN = 0x0002 /* list holds its commands for this frame: damage is to be drawn from it */
};

/* One view's layer: its own target, kept by the platform between frames, which is drawn from list over damage when
   its view changed and composited, at opacity and through transform, where bounds says. */
typedef struct ui_layer
{
	uint32_t key;                   /* the layer's, stable while its view is shown: what the platform keeps it by */
	uint32_t surface;               /* 0: the window; else the popup it is in */
	uint32_t flags;                 /* UI_LAYER_* */
	float opacity;                  /* from 0 to 1 */
	ld_rect bounds;                 /* where it lies in its surface, in pixels: its target's size */
	ld_rect damage;                 /* the pixels of the layer to draw again from list; empty: as it was */
	const draw_list* list;          /* its commands in the layer's pixels, in the frame's arena; null where not drawn */
	draw_layer_transform transform; /* where a transition moves it from its bounds */
	ld_rect clip;                   /* the part of its surface it may cover */
} ui_layer;

/* A popup surface as the frame sees it: the host opened it, and these are its bounds now. */
typedef struct ui_frame_surface
{
	uint32_t surface;
	uint32_t kind;   /* ui_popup_kind */
	ld_rect bounds;  /* in the owner window's client pixels */
	ui_color ground; /* what its target is cleared to under its layers */
	uint32_t reserved;
} ui_frame_surface;

/* What a frame draws: every layer, back to front, those of the window and then each popup's, and the window's ground.
   The list is whole: a layer it no longer lists has gone with its view, for the platform to release. Valid until the
   frame's arena is restored. */
typedef struct ui_frame
{
	const ui_layer* layers;
	size_t layer_count;
	const ui_frame_surface* surfaces;
	size_t surface_count;
	ui_color ground; /* the window's ground, under its layers */
	uint32_t reserved;
	ld_rect damage;  /* the window's pixels that change: the union of its layers' damage where they lie */
	uint64_t serial; /* the frame's number */
} ui_frame;

/* Lays out what needs it, then records each dirty view's layer into frame - the platform's arena, which it restores
   once the frame is presented - and finds its damage by comparing each control's commands with the last frame's.
   Writes *out; whether anything is to be drawn or composited. A frame refused by the arena is left for the next call,
   its views still dirty. */
bool ui_window_frame(ui_window* w, dd_arena* frame, ui_frame* out);

#ifdef __cplusplus
}
#endif

#endif
