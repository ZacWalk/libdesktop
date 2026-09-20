// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the shared loop's internals: the platform's one static state, the record of a window, and the functions
// between the loop's files. Nothing here is the application's API, and no backend includes it: a backend sees backend.h
// alone. C17.

#ifndef LIBDESKTOP_PLATFORM_INTERNAL_H
#define LIBDESKTOP_PLATFORM_INTERNAL_H

#include "libdesktop/draw.h"
#include "libdesktop/platform.h"
#include "libdesktop/platform/backend.h"
#include "libdesktop/sys.h"
#include "libdesktop/ui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	PF_MAX_WINDOWS = 64,
	/* The posts the mailbox starts with room for, and the bytes of their payloads and texts; and the most bytes it
	   grows to while posts wait (its most posts are PF_MAILBOX_MAX). */
	PF_MAILBOX_FIRST = 1024,
	PF_MAILBOX_BYTES = 256 * 1024,
	PF_MAILBOX_MAX_BYTES = 64 * 1024 * 1024,
	/* The longest text an accessibility request carries. */
	PF_ACCESS_TEXT_MAX = 4096,
	/* Input that arrived while a callback of the application's ran, kept until it returns, and the bytes of its
	   text. */
	PF_DEFERRED_CAP = 64,
	PF_DEFERRED_TEXT = 8192,
	/* How often a window that cannot be seen is asked again whether it can. */
	PF_BLOCKED_POLL_MS = 250,
	/* How soon a frame is offered again whose swapchain had no image free (DD_TIMEOUT from pf_native_present). */
	PF_SWAP_POLL_MS = 2,
	PF_DEFAULT_WIDTH = 960,
	PF_DEFAULT_HEIGHT = 600,
	/* The longest title kept of a window, in bytes: what the agent is told it is. */
	PF_TITLE_MAX = 192,
	/* The most steps a pass runs for a game that fell behind: the rest of the stall is dropped, not caught up. */
	PF_MAX_STEPS = 5,
	/* The application's log: the text at which only the session summaries follow, the longest line written, and the
	   distinct messages a once-only line remembers. */
	PF_LOG_MAX_BYTES = 4 * 1024 * 1024,
	PF_LOG_LINE_BYTES = 4096,
	PF_LOG_ONCE = 128,
	/* The lines other threads wrote that the agent's session has not been told yet, and the most of one it keeps. */
	PF_LOG_QUEUE = 64,
	PF_LOG_QUEUE_LINE = 1024,
	/* The settings: the values and bytes the application's store holds, and what one held in memory alone has. */
	PF_SETTINGS_ENTRIES = 8192,
	PF_SETTINGS_BYTES = 2 * 1024 * 1024,
	PF_SETTINGS_MEMORY_ENTRIES = 512,
	PF_SETTINGS_MEMORY_BYTES = 128 * 1024,
	/* The longest path the data folder or a file in it may have. */
	PF_PATH_MAX = 4096,
	/* The chunks of the run's arenas: what lasts the run, a pass, a frame's lists, ui's scratch and the
	   rasteriser's. */
	PF_RUN_CHUNK = 64 * 1024,
	PF_PASS_CHUNK = 64 * 1024,
	PF_FRAME_CHUNK = 256 * 1024,
	PF_UI_CHUNK = 64 * 1024,
	PF_RASTER_CHUNK = 1024 * 1024,
	PF_RASTER_TASK_CHUNK = 256 * 1024,
	/* The most threads the rasteriser spreads a frame over: half the processors, up to this. */
	PF_RASTER_THREADS = 8,
	/* The textures the windows draw at once: the application's, and each layer's pixels. */
	PF_TEXTURE_SLOTS = 16384,
	/* The textures a window's ui keeps by key (ui_host.texture_put), a framebuffer's. */
	PF_UI_TEXTURES = 64
};

/* ---- The mailbox ------------------------------------------------------------------------------------------------- */

typedef enum pf_mail_kind
{
	PF_MAIL_POST = 1, /* a token and a payload for a view */
	PF_MAIL_BLOCK,    /* a packed block for a view, handed over whole */
	PF_MAIL_ACCESS    /* what assistive technology asks of a node */
} pf_mail_kind;

typedef struct pf_mail
{
	uint32_t kind; /* pf_mail_kind */
	struct ui_view* view;
	const dd_block* block;
	pf_post_discard_fn* discard; /* PF_MAIL_POST: what releases the payload's own when the view does not hear it */
	void* discard_ctx;
	uint64_t window;  /* PF_MAIL_ACCESS: the window's key */
	ui_action action; /* PF_MAIL_ACCESS: its text in the mailbox's bytes */
	uint64_t token;
	uint64_t generation;
	uint32_t off; /* the payload or the text, in the mailbox's bytes */
	uint32_t len;
} pf_mail;

typedef struct pf_mail_buf
{
	pf_mail* items; /* item_cap */
	uint8_t* bytes; /* byte_cap */
	uint32_t item_cap;
	uint32_t byte_cap;
} pf_mail_buf;

/* The mailbox, which any thread may post to. Its lock is sys's, so a worker never waits on more than a copy. Two pairs
   of arrays double-buffer posting and draining so pf_mailbox_drain swaps pointers in O(1) under lock with zero
   allocations; a copy of the run's allocator is held under lock. It is pf_mail.c's own, outside the run's state, so
   that its lock outlives every run: a worker still posting as a run ends is refused under it, never left holding a lock
   the run's end wiped. */
typedef struct pf_mailbox
{
	sys_mutex lock;
	dd_allocator alloc;
	pf_mail_buf active;
	pf_mail_buf spare;
	uint32_t count;
	uint32_t bytes_used;
	uint32_t pending; /* count, read without the lock (atomically) by the loop's wait */
	bool open;        /* a run is going */
} pf_mailbox;

/* ---- Input that waits -------------------------------------------------------------------------------------------- */

/* A report that arrived while a callback of the application's ran, kept until it returns. */
typedef struct pf_deferred
{
	struct pf_window* window;
	uint64_t window_seq;        /* window's seq: a record freed and made again at the same address is not it */
	pf_event event;             /* its text, if any, is in the state's deferred_text */
	const pf_paths_block* drop; /* a drop's items, packed as it arrived */
} pf_deferred;

/* ---- The agent's transport --------------------------------------------------------------------------------------- */

typedef struct pf_agent_state
{
	bool active;
	bool output_only; /* a tool called once: the output is claimed and nothing is read */
	pf_agent agent;
	sys_file in;  /* what the client writes */
	sys_file out; /* what is written back to the client */
	sys_mutex out_lock;
	sys_thread reader;
	bool reader_started;
	uint32_t stopping; /* set atomically to end the reader */
	/* The reader's two lines: it reads into one while the loop has the other. Under lock: ready says a line waits for
	   the loop, ended that the client's input is over. */
	sys_mutex lock;
	sys_event taken; /* set by the loop once it has a line the reader handed over: the reader may hand over the next */
	uint8_t* reading;
	uint8_t* handed;
	size_t handed_len;
	bool ready;
	bool ended;
} pf_agent_state;

/* ---- The log and the settings ------------------------------------------------------------------------------------ */

typedef struct pf_log_line
{
	uint32_t len;
	uint8_t text[PF_LOG_QUEUE_LINE];
} pf_log_line;

typedef struct pf_logging
{
	bool open;   /* begun and not ended */
	sys_app app; /* pf_config.name and its stem; empty: no name */
	uint8_t stem[PF_NAME_MAX + 1];
	/* pf_config.data_place: for a place but the system's, the folder the files are in and the settings file's path,
	   both in the run's arena (empty for the system's, whose folders sys names) */
	uint32_t place;
	dd_string folder;
	dd_string ini;
	bool session; /* an agent's session is served: its settings are kept in memory over the application's */
	sys_log* log;
	dd_slice_u8 log_block;
	sys_settings* settings; /* what pf_settings answers */
	sys_settings* store;    /* the application's own store, which a session's settings lie over */
	dd_slice_u8 store_block;
	dd_slice_u8 settings_block; /* the overlay's, where the settings are not the store itself */
} pf_logging;

/* What a run knows of the GPU's crash guard (pf_guard.c). */
typedef struct pf_guarding
{
	bool kept; /* the marker is the run's to read and write: not an agent session's */
	bool held; /* the settings hold the marker: this run set it, or the run before left it and this one keeps it */
	bool suppressed; /* the run before crashed with the GPU: the CPU draws this one */
	bool confirmed;  /* a frame has presented on the GPU */
	bool failed;     /* the device was lost beyond use: the marker is left set for the next start */
} pf_guarding;

/* ---- A window ---------------------------------------------------------------------------------------------------- */

/* One layer of a window's ui as the platform keeps it between frames: its pixels, drawn by the CPU rasteriser from the
   list ui gives when its view changed, and borrowed by the run's texture table so that every backend composites it as a
   picture. An owner window keeps the layers of all its surfaces - itself and its popups. */
typedef struct pf_layer
{
	uint32_t key;
	uint32_t surface; /* 0: the window; else the popup it is in */
	ld_size size;     /* its pixels' size: its bounds' */
	ld_size held;     /* what its pixels were made for, which size fits in their top left: they grow, with slack */
	uint8_t* pixels;  /* BGRA8, straight alpha, held.width * 4 bytes a row, from the run's allocator */
	size_t bytes;
	draw_texture_ref texture;
	draw_image_op video;
	ld_rect video_clip;
	draw_sampler video_sampler;
	uint64_t overlay_hash;
	ld_rect
		placed; /* where it was composited last, in its surface's pixels: its bounds through its transform, clipped */
	ld_rect bounds; /* its bounds and how it is composited, as the last frame listed it */
	draw_layer_transform transform;
	ld_rect clip;
	float opacity;
	uint32_t order; /* its place in the last frame's list, back to front */
	bool listed;    /* the frame being made lists it */
} pf_layer;

/* A texture a window's ui keeps by key (ui_host.texture_put). */
typedef struct pf_ui_texture
{
	uint64_t key;
	draw_texture_ref ref;
} pf_ui_texture;

/* The loop's record of a window - an application's, a dialog's, a presentation, a popup - at the start of the window's
   block, which the record's own native record and its ui follow. A pointer to one is stable for as long as the window
   is open. A popup is a surface of its owner's ui: it has no ui of its own, its input goes to its owner's with its
   surface's number, and its layers are its owner's. */
typedef struct pf_window
{
	size_t block_size;       /* what the block was asked of the allocator for */
	uint32_t dispatch_depth; /* active native window-procedure frames on the stack: never reaped while > 0 */
	bool closing;            /* closed: destroyed as the pass ends */
	bool shown;              /* its first frame has been presented and the system's window shown */
	bool native_dirty;       /* a command was given, or the system reported a change: read it at the next pass */
	bool maximised_seen;
	bool fullscreen_seen;
	bool minimised;
	bool occluded;
	bool blocked; /* it could not be seen when a frame was offered: offered again when it can */
	uint64_t blocked_until_ns;
	bool needs_frame; /* what its ui shows may differ: its ui is asked for a frame */
	uint64_t key;
	uint64_t seq;  /* the order windows opened in */
	uint32_t kind; /* pf_window_kind */
	uint32_t flags;
	uint32_t popup_flags; /* PF_POPUP_* */
	uint8_t alpha;
	uint8_t title[PF_TITLE_MAX];
	uint16_t title_len;
	struct pf_window* owner; /* a dialog's, a presentation's or a popup's */
	pf_native* native;       /* in the block */

	/* its ui, in the block, and what it asks of the platform: the host table names this record */
	struct ui_window* ui;
	dd_slice_u8 ui_block;
	ui_host host;
	dd_arena ui_scratch;     /* ui's working memory for a call, restored by each */
	uint64_t ui_wake_ns;     /* ui asked to be ticked then (ui_host.wake); 0: not */
	bool ui_moving;          /* ui was animating when last ticked unseen, and is ticked again once it can be seen */
	bool access_dirty;       /* the snapshot is to be handed to the backend again */
	pf_ui_texture* textures; /* PF_UI_TEXTURES, from the run's allocator where it has any */
	uint32_t texture_count;

	/* a popup's: its owner's ui's number for it, what it is, and its place in the owner's client pixels */
	uint32_t popup_id;
	uint32_t popup_kind; /* ui_popup_kind */
	ld_rect bounds_in_owner;
	ld_rect bounds_seen; /* an owner's frame on the screen when its popups were last placed by it */
	bool owner_disabled; /* it holds its owner disabled while it is open: a modal dialog */

	/* where it is */
	ld_size client; /* its client area in pixels, as the system last said */
	double scale;
	ld_size min_logical;

	/* what it draws: an owner's frames are recorded into frame_arena, restored once they are drawn - to just after its
	   first chunk, which it keeps - and its layers kept */
	dd_arena frame_arena;
	dd_arena_mark frame_empty;
	bool frame_ready;
	pf_layer* layers; /* back to front, in the order the last frame listed them */
	uint32_t layer_count;
	uint32_t layer_cap;
	ui_color ground;       /* what its surface is cleared to under its layers */
	bool framed;           /* its owner's ui has given it a frame: its layers can be composited */
	ld_rect damage;        /* what is to be composited and presented, in its client pixels; empty: nothing */
	uint64_t frame_due_ns; /* the next whole-frame retry after refusal, on the platform's clock; 0: none */

	/* what the system was last asked */
	pf_requests requested;
	bool requested_valid;
	bool active;
	bool focused;
	pf_pointer pointer;

	/* what it has done */
	uint64_t frames;
	ld_rect last_damage;
	bool gpu;
	bool access_told; /* the backend has the snapshot it asked for */
} pf_window;

/* ---- The platform's one state ------------------------------------------------------------------------------------ */

/* A run is one at a time, so the platform's state is static, as dd's docs/c.md has an application's state. */
typedef struct pf_state
{
	uint32_t running;   /* 1 while a run is active; read and written atomically */
	uint32_t quit_flag; /* set from any thread by pf_quit; read and written atomically */
	uint32_t exit_code; /* stored as (uint32_t)(int32_t)code; read and written atomically */
	bool in_pass;
	bool stopped;  /* the application's stop has been called */
	uint32_t busy; /* inside a callback of the application's: input waits for its end */
	uint64_t thread;
	pf_app app;
	pf_config config;
	dd_allocator alloc; /* the application's, as the run was given it */
	pf_fonts fonts;     /* what the faces come from: the application's, with the backend's defaults filled in */
	dd_view_string args;
	dd_arena arena;           /* what lasts the run: copied strings */
	dd_arena pass;            /* what lasts a pass */
	dd_arena_mark pass_empty; /* the pass arena as a pass begins */

	pf_window* windows[PF_MAX_WINDOWS];
	uint32_t window_count;
	uint64_t window_seq;
	bool had_window;
	uint64_t step_ns;
	uint64_t next_step_ns;
	bool step_rescheduled; /* the running step set the rate, and so when the next is due */

	pf_deferred deferred[PF_DEFERRED_CAP];
	uint32_t deferred_count;
	uint32_t deferred_system; /* bitmask of deferred pf_system_event values so system events are never dropped */
	uint8_t deferred_text[PF_DEFERRED_TEXT];
	uint32_t deferred_text_used;
	uint32_t deferred_dropped; /* reports that found no room while a callback ran, told in the log at the next flush */
	bool flushing;

	/* text: the system's engine, draw's cache over it and the glyph atlas, each from the run's allocator */
	draw_text_host host;
	bool host_open;
	draw_text_cache* cache;
	draw_atlas* atlas;
	dd_string family_text; /* the families the faces are made from, resolved to ones the system has */
	dd_string family_code;
	dd_string family_icons;

	/* the textures the windows draw: one table for the run, its copies from the run's allocator */
	draw_textures* textures;

	/* the rasteriser: sys's pool behind a dd_dispatch, the frame's scratch, and an arena for each of its workers */
	sys_pool pool;
	bool pool_open;
	dd_dispatch dispatch;
	dd_arena scratch;
	dd_arena task_arenas[PF_RASTER_THREADS];
	uint32_t raster_cpu;
	uint32_t raster_threads;

	/* the ui: the application's tables, the themes that follow the system's appearance, and its spelling */
	const ui_app_def* tables;
	ui_theme theme_dark;
	ui_theme theme_light;
	bool spell_tried;
	pf_spell spell;

	/* the keyboard and the user */
	uint8_t keys[PF_KEY_LIMIT / 8];
	uint16_t mods;
	uint64_t last_input_ns;
	pf_appearance appearance;
	pf_system_fn* system_fn;
	void* system_ctx;

	pf_agent_state agent;
	/* the agent's session (pf_session.c): what the command line asks, its session, and when it next wants a pass */
	ui_agent_command_line command_line;
	bool session_wanted;
	bool session_tool;
	uint32_t session_presence; /* ui_agent_presence */
	uint64_t session_next_ns;
	uintptr_t session; /* ui_agent*, read and written atomically (log_observer reads from any thread) */
	dd_arena session_scratch;
	uint8_t session_title[PF_TITLE_MAX]; /* the titles the session is told, until it next asks */

	/* what the backend gave at begin */
	pf_encode_png_fn encode_png;
	pf_titlebar_insets_fn titlebar_insets;
	pf_global_menu_fn global_menu;
	void (*native_pass)(uint64_t now_ns);
	dd_status (*format_time)(int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len);
	/* the system's menu bar as it was last told: the window by its order of opening, and its menu's version */
	uint64_t menu_window_seq;
	uint64_t menu_version;

	/* the application's name, and its log and settings */
	pf_logging logging;
	/* the GPU's crash guard */
	pf_guarding guard;
	/* the crash reporter was installed by this run (pf_config.crash_reports), and is uninstalled at its end */
	bool crash_installed;

	/* a test's screen: see pf_test_work_area */
	bool work_override_set;
	ld_rect work_override;
} pf_state;

extern pf_state pf;

/* ---- pf_core.c: the run, the clock, the callbacks ---------------------------------------------------------------- */

uint64_t pf_now_ns(void);
uint64_t pf_now_ms(void);
/* Around a callback of the application's or ui's: input that arrives meanwhile waits for its end. */
void pf_busy_enter(void);
void pf_busy_leave(void);
/* The run's allocator: the application's, as pf_begin kept it. */
const dd_allocator* pf_alloc(void);
/* Tells the listener what the session reported, and does what the platform does for it. */
void pf_system_report(pf_system_event event);
/* A line of the platform's own, under a context. */
void pf_note(const char* context, const char* message);

/* ---- pf_mail.c: the mailbox -------------------------------------------------------------------------------------- */

dd_status pf_mailbox_open(void);
/* Frees the blocks still in it, and its arrays. */
void pf_mailbox_close(void);
/* Hands every mail posted so far to the windows' ui. */
void pf_mailbox_drain(void);
bool pf_mailbox_pending(void);

/* ---- pf_window.c: the table and the windows ---------------------------------------------------------------------- */

pf_window* pf_window_find(uint64_t key);
/* The window whose ui is ui, or null. */
pf_window* pf_window_of_ui(const struct ui_window* ui);
void pf_windows_reap(void);
void pf_windows_close_all(void);
void pf_window_mark_closing(pf_window* w);
void pf_window_dispatch_enter(pf_window* w);
void pf_window_dispatch_leave(pf_window* w);
void pf_window_sync_native(pf_window* w);
/* One pass's work for one window: the system's window read again, its ui ticked and a frame drawn where one is owed,
   and what it owes composited and presented. */
void pf_window_run(pf_window* w, uint64_t now_ns);
bool pf_window_wants_pass(const pf_window* w, uint64_t now_ns);
uint64_t pf_window_next_ns(const pf_window* w);
/* What a window asks of the system, kept and asked once for each change. */
void pf_window_ask_cursor(pf_window* w, pf_cursor cursor);
void pf_window_ask_capture(pf_window* w, bool capture);
void pf_window_ask_ime(pf_window* w, bool active, ld_rect caret);
/* The work area of the screen the window is on, in its client pixels: false, and empty, for an offscreen window. */
bool pf_window_work_area(const pf_window* w, ld_rect* out);
/* The windows in the order they opened, popups among them: the index-th of them, or null past the last. */
pf_window* pf_window_at(uint32_t index);
/* Whether every window is drawn and presented, with no frame due. */
bool pf_windows_caught_up(void);

/* A popup surface of owner's ui: opened, moved and closed as the ui asks (ui_host's popups). Its key is the ui's number
   for it, in a namespace of its own that pf_window_find never searches. */
dd_status pf_popup_open(pf_window* owner, uint32_t id, const ui_popup_desc* desc);
pf_window* pf_popup_find(const pf_window* owner, uint32_t id);
void pf_popup_move(pf_window* popup, ld_rect bounds);
void pf_popup_close(pf_window* popup);

/* ---- pf_event.c: what the system reports ------------------------------------------------------------------------- */

void pf_events_flush(void);
/* Gives back what reports still kept hold: the run is ending. */
void pf_events_clear(void);
bool pf_key_state_get(uint16_t key);
void pf_key_state_set(uint16_t key, bool down);
void pf_key_state_clear(void);
/* What an input says of the keyboard and the pointer, kept for what polls them. */
void pf_track_input(pf_window* w, const ui_input* in);

/* ---- pf_present.c: drawing and presenting ------------------------------------------------------------------------ */

dd_status pf_raster_begin(void);
void pf_raster_end(void);
/* Processes a requested frame or a due retry and adds what changed to each surface's damage. */
void pf_window_paint(pf_window* w, uint64_t now_ns);
/* Composites the window's layers over what it owes and presents it. */
void pf_window_present(pf_window* w);
/* Gives back an owner's layers: its ui has closed. */
void pf_layers_free(pf_window* w);
/* Gives back the layers of one surface of an owner: its popup has closed. */
void pf_layers_free_surface(pf_window* owner, uint32_t surface);
/* The window's last frame with its popups over it, drawn by the CPU into target: BGRA8 of the client's size. */
dd_status pf_window_compose_shot(pf_window* w, dd_image_slice target);

/* ---- pf_text.c: the text engine ---------------------------------------------------------------------------------- */

dd_status pf_text_begin(void);
void pf_text_end(void);
/* A face of the windows' at a scale and a zoom (ui_host.font). */
dd_status pf_text_font(uint32_t face, float scale, uint32_t zoom, draw_font* out);

/* ---- pf_log.c: the application's name, its log and its settings -------------------------------------------------- */

/* The first thing a run begins, once pf.config is kept: the application named, its log made and - where it has a name -
   opened, and its settings made. DD_INVALID_ARGUMENT for a name longer than PF_NAME_MAX or a place that is none,
   DD_NO_MEMORY. */
dd_status pf_log_begin(void);
/* The last thing a run ends: the settings and the log given back. Harmless where none was begun. */
void pf_log_end(void);
void pf_log_note(dd_string context, dd_string message);
/* Keeps a line for the agent's session, from any thread. A full queue drops its oldest line. */
void pf_log_queue_put(dd_string line);
/* On the loop's thread: gives the lines kept to fn, oldest first, and forgets them. */
void pf_log_queue_take(void (*fn)(void* ctx, dd_string line), void* ctx);
void pf_log_queue_clear(void);

/* ---- pf_guard.c: the GPU's crash guard --------------------------------------------------------------------------- */

/* After the log, before the system begins: the pf_render the system is begun with - PF_RENDER_SOFTWARE for a recovery
   session. A session leaves the marker alone. */
uint32_t pf_guard_begin(uint32_t render, bool session);
/* The run ends: with clean, the marker is cleared unless the guard failed. */
void pf_guard_end(bool clean);

/* ---- pf_agent.c: the transport ----------------------------------------------------------------------------------- */

/* The line the reader handed over, or the end of the client's input, given to the session at the start of a pass. */
void pf_agent_deliver(void);
bool pf_agent_pending(void);

/* ---- pf_session.c: the agent's session --------------------------------------------------------------------------- */

/* Whether the command line (pf.args) asks for a session or a tool: known before the system begins, since a session is
   no start of the user's. */
bool pf_session_wanted(void);
/* Before the application's start: the session made, where the command line asks for one. */
dd_status pf_session_begin(void);
/* After start: a session reads the client's lines; a tool is called once, and the run ends with its code. */
dd_status pf_session_serve(void);
/* After each pass: what the session waits on is checked, and when it next wants a pass noted. */
void pf_session_tick(void);
/* Before the windows close. */
void pf_session_end(void);
/* Whether the session keeps the windows out of sight. */
bool pf_session_offscreen(void);
/* Whether a session is served: every window is then drawn by the CPU, so that what it captures is what is shown. */
bool pf_session_active(void);

/* ---- pf_ui.c: the window's ui ------------------------------------------------------------------------------------ */

/* The themes that follow the system's appearance, made at begin. */
void pf_ui_begin(void);
/* The bytes a window's ui takes in its block, aligned to 16: none for a popup, whose content is its owner's ui's. */
size_t pf_ui_size(uint32_t kind);
/* Makes the window's ui in its block, its host filled from the platform: the text engine, the clipboard, popups, the
   clock and frames, the cursor, the input method, drags, accessibility, textures, spelling and the drawn caption's
   buttons. */
dd_status pf_ui_open(pf_window* w);
/* The window's views and popups hear that they closed, and what the ui kept of the platform's is given back. */
void pf_ui_close(pf_window* w);
/* One input for the window's ui, in the pixels of the surface it came to - the window, or the popup surface. Whether it
   took it. */
bool pf_ui_input(pf_window* w, const ui_input* in);
/* An input as a backend reported it, for a window or one of its popups: what the window's ui hears. */
bool pf_ui_route(pf_window* w, const pf_input* in);
/* The window's client area or scale changed: its ui is laid out again. */
void pf_ui_resize(pf_window* w);
/* The user asked for the window to close: its views are asked whether it may, and it closes where they agree. A popup's
   is its surface closed. */
void pf_ui_close_requested(pf_window* w);
/* Something was dropped on the window - or on a popup of its - at the point and with the keys PF_EV_DROP says, offering
   effects (PF_DROP_*, which are UI_EFFECT_*): the view under it hears it. The one the window's ui says the drop did, 0
   where nothing took it: what the source is told. */
uint32_t pf_ui_drop(pf_window* w, const pf_event* e, uint32_t effects, const pf_paths_block* paths);
/* A drag from outside entered, moved over or left the window - or a popup of its - as PF_EV_DRAG says, offering
   effects: the one the window's ui says a drop there would do, 0 where it may not land, where the window takes no
   drops, and as it leaves. */
uint32_t pf_ui_drag(pf_window* w, const pf_event* e, uint32_t effects);
/* A drag out of the window ended with effect. */
void pf_ui_drag_done(pf_window* w, uint32_t effect);
/* The system's appearance changed: a window whose tables name no theme is given the one that follows it. */
void pf_ui_appearance(pf_window* w);
/* The system's menu bar chose a command for the window. */
void pf_ui_menu_chosen(pf_window* w, uint32_t command);
/* What assistive technology asked of a node, through ui_window_act. */
void pf_ui_act(pf_window* w, const ui_action* action);
/* A worker's result for view, offered to the windows' ui until one shows it: true when that one heard it, false when no
   window shows the view. */
bool pf_ui_post(struct ui_view* view, uint64_t token, uint64_t generation, dd_view_u8 payload);
/* The game's fixed step, for every window's canvases. */
void pf_ui_step(void);
/* The window's snapshot for its accessibility provider, packed from the run's allocator. */
dd_status pf_ui_snapshot(pf_window* w, const ui_snapshot** out);
/* What a point of a drawn caption is: PF_HIT_CAPTION, PF_HIT_MAXIMISE or PF_HIT_CLIENT. */
pf_hit pf_ui_hit(const pf_window* w, ld_point at);
/* The window's menu bar, for the system's, in arena; empty where its tables have none. */
void pf_ui_menu_bar(pf_window* w, dd_arena* arena, pf_menu_bar* out);
/* A time as the host's format_time writes it. */
dd_status pf_ui_format_time(int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len);

/* ---- pf_menu.c: the system's menu bar ---------------------------------------------------------------------------- */

/* After a pass: tells the backend the menu of the window the system shows - the active application window, or the one
   it is a dialog of, else the first - where that is not the menu it was last told. Nothing where the backend has no
   menu bar. */
void pf_global_menu_update(void);

/* ---- helpers ----------------------------------------------------------------------------------------------------- */

static inline ld_rect pf_rect_of_size(ld_size s)
{
	ld_rect r;
	r.left = 0;
	r.top = 0;
	r.right = s.width;
	r.bottom = s.height;
	return r;
}

static inline ld_rect pf_rect_empty(void)
{
	ld_rect r;
	r.left = 0;
	r.top = 0;
	r.right = 0;
	r.bottom = 0;
	return r;
}

/* The union of two rects where either may be empty. */
static inline ld_rect pf_rect_add(ld_rect a, ld_rect b)
{
	if (ld_rect_is_empty(a))
	{
		return b;
	}
	if (ld_rect_is_empty(b))
	{
		return a;
	}
	return ld_rect_union(a, b);
}

static inline dd_string pf_str(const char* s)
{
	return dd_string_cstr(s);
}

#endif
