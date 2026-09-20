// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the services' suite, as every backend has them: the clipboard in each of its formats, read back as packed
// blocks and as pixels - opt-in with LD_TEST_CLIPBOARD_TAKEOVER, since the clipboard is the person's, whose text is put
// back - and from another process; the taskbar's progress and attention; the tray, opt-in with LD_TEST_TRAY_ICON;
// dragging out; the spell checker, whose user dictionary is written only with LD_TEST_SPELLING_USER_DICTIONARY; a file
// dialog's answer, from a stand-in, waiting out a mailbox that refuses it; keeping the machine awake; and what each
// refuses.

#include "platform_tests.h"

#include "pf_internal.h"

#include <stdio.h>
#include <string.h>

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static const char sample_text[] = "Services \xC3\xA9 \xE2\x9C\x93\r\nsecond line\tend";
static const char sample_html[] = "<b>bold</b> and <i>italic</i>";

/* A 5 by 3 picture whose alpha varies, top-down BGRA8. */
static uint32_t sample_pixels[15];

static dd_image_view sample_picture(void)
{
	for (uint32_t i = 0; i < 15; ++i)
	{
		const uint32_t alpha = 255u - i * 16u;
		sample_pixels[i] = alpha << 24 | (i * 17u) << 16 | (255u - i * 9u) << 8 | (i * 5u);
	}
	dd_image_view v;
	memset(&v, 0, sizeof v);
	v.pixels = (const uint8_t*)sample_pixels;
	v.stride = 5 * 4;
	v.width = 5;
	v.height = 3;
	v.format = DD_PIXEL_BGRA8;
	return v;
}

static pf_clip_data sample_data(void)
{
	pf_clip_data data;
	memset(&data, 0, sizeof data);
	data.text = dd_string_cstr(sample_text);
	data.files = pt_os_sample_files();
	data.move = true;
	data.image = sample_picture();
	data.html = dd_string_cstr(sample_html);
	return data;
}

/* ---- The clipboard ---------------------------------------------------------------------------------------------- */

/* The person's clipboard text, kept while a test borrows the clipboard, and put back after. */
typedef struct kept_clipboard
{
	char text[4096];
	size_t len;
	bool had;
} kept_clipboard;

/* Whether the clipboard may be borrowed: asked for, and holding nothing but text, which is kept. A clipboard that is
   the process's own - SDL's offscreen driver keeps it inside the process - is nobody's, and is borrowed unasked. */
static bool borrow_clipboard(dd_test* t, kept_clipboard* kept)
{
	memset(kept, 0, sizeof *kept);
	const bool private_one = pt_os_clipboard_private();
	if (!private_one && !pt_opted_in("LD_TEST_CLIPBOARD_TAKEOVER"))
	{
		dd_test_skip(t, "the clipboard is the person's: set LD_TEST_CLIPBOARD_TAKEOVER=1 to borrow it");
		return false;
	}
	if (!private_one && pt_os_clipboard_holds_more_than_text())
	{
		dd_test_skip(t, "the clipboard holds more than text, which a test would not put back");
		return false;
	}
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_text_block* block = NULL;
	if (pf_clipboard_text(&pack, &block) == DD_OK && block != NULL)
	{
		const dd_string text = pf_text_string(block);
		kept->len = text.len < sizeof kept->text ? text.len : sizeof kept->text;
		if (kept->len != 0)
		{
			memcpy(kept->text, text.p, kept->len);
		}
		kept->had = true;
		dd_block_free(&block->header, t->alloc);
	}
	return true;
}

static void give_back_clipboard(const kept_clipboard* kept)
{
	if (kept->had)
	{
		pf_clip_data data;
		memset(&data, 0, sizeof data);
		data.text = dd_string_make((const uint8_t*)kept->text, kept->len);
		(void)pf_clipboard_set(&data);
	}
	else
	{
		(void)pf_clipboard_clear();
	}
}

static void test_the_clipboard_carries_text(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	kept_clipboard kept;
	if (!borrow_clipboard(t, &kept))
	{
		(void)pt_end(&f);
		return;
	}
	pf_clip_data data;
	memset(&data, 0, sizeof data);
	data.text = dd_string_cstr("Clipboard \xC3\xA9 \xE2\x9C\x93 \xF0\x9F\x98\x80\r\nsecond line");
	DD_EXPECT_OK(t, pf_clipboard_set(&data));
	DD_EXPECT(t, (pf_clipboard_formats() & PF_CLIP_TEXT) != 0);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_text_block* block = NULL;
	DD_EXPECT_OK(t, pf_clipboard_text(&pack, &block));
	if (DD_EXPECT(t, block != NULL))
	{
		DD_EXPECT_STR(t, "Clipboard \xC3\xA9 \xE2\x9C\x93 \xF0\x9F\x98\x80\r\nsecond line", pf_text_string(block));
		dd_block_free(&block->header, t->alloc);
	}
	/* Into the caller's buffer, and too small for it. */
	union
	{
		uint64_t align;
		uint8_t bytes[16];
	} small;
	dd_pack tight = dd_pack_into(dd_slice_u8_make(small.bytes, sizeof small.bytes));
	const pf_text_block* none = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, pf_clipboard_text(&tight, &none));
	DD_EXPECT(t, none == NULL && tight.needed > sizeof small.bytes);
	DD_EXPECT_OK(t, pf_clipboard_clear());
	DD_EXPECT_EQ_U64(t, 0, pf_clipboard_formats());
	dd_pack again = dd_pack_alloc(t->alloc);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_clipboard_text(&again, &block));
	give_back_clipboard(&kept);
	(void)pt_end(&f);
}

/* Each format read back: the text, the files and whether they were cut, the PNG, the pixels and the HTML. */
static void expect_every_format(dd_test* t)
{
	const uint32_t caps = pf_capabilities();
	const uint32_t formats = pf_clipboard_formats();
	DD_EXPECT(t, (formats & PF_CLIP_TEXT) != 0);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_text_block* text = NULL;
	DD_EXPECT_OK(t, pf_clipboard_text(&pack, &text));
	if (text != NULL)
	{
		DD_EXPECT_STR(t, sample_text, pf_text_string(text));
		dd_block_free(&text->header, t->alloc);
	}
	if ((caps & PF_CAP_CLIPBOARD_FILES) != 0)
	{
		DD_EXPECT(t, (formats & PF_CLIP_FILES) != 0);
		dd_pack files_pack = dd_pack_alloc(t->alloc);
		const pf_paths_block* files = NULL;
		DD_EXPECT_OK(t, pf_clipboard_files(&files_pack, &files));
		if (files != NULL)
		{
			const dd_view_string sample = pt_os_sample_files();
			DD_EXPECT_EQ_U64(t, sample.len, pf_paths_count(files));
			DD_EXPECT(t, sample.len == 2 && dd_string_eq(sample.p[0], pf_paths_at(files, 0)) &&
			                 dd_string_eq(sample.p[1], pf_paths_at(files, 1)));
			DD_EXPECT(t, (files->flags & PF_PATHS_MOVE) != 0);
			dd_block_free(&files->header, t->alloc);
		}
	}
	if ((caps & PF_CAP_CLIPBOARD_IMAGES) != 0)
	{
		DD_EXPECT(t, (formats & PF_CLIP_PNG) != 0 && (formats & PF_CLIP_IMAGE) != 0);
		dd_pack png_pack = dd_pack_alloc(t->alloc);
		const pf_bytes_block* png = NULL;
		DD_EXPECT_OK(t, pf_clipboard_png(&png_pack, &png));
		if (png != NULL)
		{
			const dd_view_u8 bytes = pf_bytes_view(png);
			static const uint8_t signature[8] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
			DD_EXPECT(t, bytes.len > 8 && memcmp(bytes.p, signature, 8) == 0);
			DD_EXPECT(t, pt_bytes_hold(bytes, "IEND"));
			dd_block_free(&png->header, t->alloc);
		}
		ld_size size;
		DD_EXPECT_OK(t, pf_clipboard_image_size(&size));
		DD_EXPECT_EQ_I64(t, 5, size.width);
		DD_EXPECT_EQ_I64(t, 3, size.height);
		uint32_t pixels[15];
		dd_image_slice out;
		memset(&out, 0, sizeof out);
		out.pixels = (uint8_t*)pixels;
		out.stride = 5 * 4;
		out.width = 5;
		out.height = 3;
		out.format = DD_PIXEL_BGRA8;
		DD_EXPECT_OK(t, pf_clipboard_image(out));
		uint32_t wrong = 0;
		for (uint32_t i = 0; i < 15; ++i)
		{
			if (pixels[i] != sample_pixels[i])
			{
				++wrong;
			}
		}
		DD_EXPECT_EQ_U64(t, 0, wrong);
		/* Pixels of another size are told the clipboard's picture changed. */
		out.width = 4;
		DD_EXPECT_STATUS(t, DD_CHANGED, pf_clipboard_image(out));
	}
	if ((caps & PF_CAP_CLIPBOARD_HTML) != 0)
	{
		DD_EXPECT(t, (formats & PF_CLIP_HTML) != 0);
		dd_pack html_pack = dd_pack_alloc(t->alloc);
		const pf_text_block* html = NULL;
		DD_EXPECT_OK(t, pf_clipboard_html(&html_pack, &html));
		if (html != NULL)
		{
			DD_EXPECT_STR(t, sample_html, pf_text_string(html));
			dd_block_free(&html->header, t->alloc);
		}
	}
}

static void test_the_clipboard_carries_every_format(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	kept_clipboard kept;
	if (!borrow_clipboard(t, &kept))
	{
		(void)pt_end(&f);
		return;
	}
	const pf_clip_data data = sample_data();
	DD_EXPECT_OK(t, pf_clipboard_set(&data));
	expect_every_format(t);
	DD_EXPECT_OK(t, pf_clipboard_clear());
	DD_EXPECT_EQ_U64(t, 0, pf_clipboard_formats());
	give_back_clipboard(&kept);
	(void)pt_end(&f);
}

int pt_services_clipboard_child_main(int argc, char** argv)
{
	(void)argc;
	(void)argv;
	pf_app app;
	memset(&app, 0, sizeof app);
	pf_config config;
	memset(&config, 0, sizeof config);
	config.alloc = sys_heap_allocator();
	if (pf_begin(&config, &app) != DD_OK)
	{
		return 2;
	}
	const pf_clip_data data = sample_data();
	const dd_status status = pf_clipboard_set(&data);
	(void)pf_end();
	return status == DD_OK ? 0 : 2;
}

static void test_the_clipboard_is_read_from_another_process(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	kept_clipboard kept;
	if (pt_os_clipboard_private())
	{
		dd_test_skip(t, "the clipboard is the process's own: another process cannot read it");
		(void)pt_end(&f);
		return;
	}
	if (!borrow_clipboard(t, &kept))
	{
		(void)pt_end(&f);
		return;
	}
	DD_EXPECT_OK(t, pf_clipboard_clear());
	uint8_t program_storage[4096];
	const dd_string program = pt_program(dd_slice_u8_make(program_storage, sizeof program_storage));
	dd_string argv[2];
	argv[0] = program;
	argv[1] = dd_string_cstr("--services-clipboard-child");
	sys_process_options options;
	memset(&options, 0, sizeof options);
	options.argv.p = argv;
	options.argv.len = 2;
	options.no_window = true;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 4096);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* capture = NULL;
	DD_EXPECT_OK(t, sys_process_capture(options, dd_view_u8_make(NULL, 0), PT_PATIENCE_MS, &scratch, &pack, &capture,
	                                    NULL));
	dd_arena_free(&scratch);
	if (capture != NULL)
	{
		DD_EXPECT_EQ_U64(t, 0, sys_capture_exit_code(capture));
		dd_block_free(capture, t->alloc);
	}
	expect_every_format(t);
	DD_EXPECT_OK(t, pf_clipboard_clear());
	give_back_clipboard(&kept);
	(void)pt_end(&f);
}

/* What the clipboard refuses, whatever it holds: nothing to set, pixels of a format it does not take. */
static void test_what_the_clipboard_refuses(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_clipboard_set(NULL));
	uint8_t grey[4];
	dd_image_slice out;
	memset(&out, 0, sizeof out);
	out.pixels = grey;
	out.stride = 2;
	out.width = 2;
	out.height = 2;
	out.format = DD_PIXEL_GRAY8;
	DD_EXPECT(t, pf_clipboard_image(out) != DD_OK);
	(void)pt_end(&f);
}

/* ---- The taskbar and the tray ----------------------------------------------------------------------------------- */

static void test_the_taskbar_shows_progress(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	const bool has = (pf_capabilities() & PF_CAP_TASKBAR_PROGRESS) != 0;
	const dd_status ok = has ? DD_OK : DD_UNSUPPORTED;
	DD_EXPECT_STATUS(t, ok, pf_taskbar_progress(PT_MAIN, PF_PROGRESS_NORMAL, 25, 100));
	DD_EXPECT_STATUS(t, ok, pf_taskbar_progress(PT_MAIN, PF_PROGRESS_NORMAL, 250, 100));
	DD_EXPECT_STATUS(t, ok, pf_taskbar_progress(PT_MAIN, PF_PROGRESS_INDETERMINATE, 0, 0));
	DD_EXPECT_STATUS(t, ok, pf_taskbar_progress(PT_MAIN, PF_PROGRESS_ERROR, 50, 100));
	DD_EXPECT_STATUS(t, ok, pf_taskbar_progress(PT_MAIN, PF_PROGRESS_PAUSED, 50, 100));
	DD_EXPECT_STATUS(t, ok, pf_taskbar_progress(PT_MAIN, PF_PROGRESS_NONE, 0, 0));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_taskbar_progress(9, PF_PROGRESS_NORMAL, 1, 2));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_taskbar_progress(PT_MAIN, (pf_progress)42, 1, 2));
	const dd_status attention = pf_window_attention(PT_MAIN, true);
	DD_EXPECT(t, attention == DD_OK || attention == DD_UNSUPPORTED);
	DD_EXPECT_STATUS(t, attention, pf_window_attention(PT_MAIN, false));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_attention(9, true));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_tray(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	/* With no icon there is nothing to say anything beside. */
	DD_EXPECT(t, pf_tray_balloon(dd_string_cstr("Services test"), dd_string_cstr("none"), PF_BALLOON_INFO) != DD_OK);
	if ((pf_capabilities() & PF_CAP_TRAY) == 0)
	{
		dd_test_skip(t, "this platform has no tray");
		(void)pt_end(&f);
		return;
	}
	if (!pt_opted_in("LD_TEST_TRAY_ICON"))
	{
		dd_test_skip(t, "a tray icon is seen on the desktop: set LD_TEST_TRAY_ICON=1 to put one there");
		(void)pt_end(&f);
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	uint32_t icon[16 * 16];
	for (size_t i = 0; i < 16 * 16; ++i)
	{
		icon[i] = 0xFF2060C0u;
	}
	pf_tray_desc tray;
	memset(&tray, 0, sizeof tray);
	tray.icon.pixels = (const uint8_t*)icon;
	tray.icon.stride = 16 * 4;
	tray.icon.width = 16;
	tray.icon.height = 16;
	tray.icon.format = DD_PIXEL_BGRA8;
	tray.tooltip = dd_string_cstr("libdesktop services test");
	tray.view = &v->view;
	tray.token = 4400;
	tray.generation = v->view.generation;
	DD_EXPECT_OK(t, pf_tray_set(&tray));
	tray.tooltip = dd_string_cstr("libdesktop services test, again");
	DD_EXPECT_OK(t, pf_tray_set(&tray));
	DD_EXPECT_OK(t, pf_tray_balloon(dd_string_cstr("Services test"), dd_string_cstr("A balloon from the tests"),
	                                PF_BALLOON_WARNING));
	DD_EXPECT_OK(t, pf_tray_remove());
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 pf_tray_balloon(dd_string_cstr("Services test"), dd_string_cstr("gone"), PF_BALLOON_INFO));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- Dragging out ----------------------------------------------------------------------------------------------- */

static void test_dragging_out(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pf_clip_data empty;
	memset(&empty, 0, sizeof empty);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_drag_start(PT_MAIN, NULL, PF_DROP_COPY));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, pf_drag_start(PT_MAIN, &empty, PF_DROP_COPY));
	pf_clip_data data;
	memset(&data, 0, sizeof data);
	data.text = dd_string_cstr("dragged");
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_drag_start(99, &data, PF_DROP_COPY));
	if ((pf_capabilities() & PF_CAP_DRAG_OUT) == 0)
	{
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED, pf_drag_start(PT_MAIN, &data, PF_DROP_COPY));
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- Spelling --------------------------------------------------------------------------------------------------- */

static void test_the_spell_checker(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	pf_spell spell;
	const dd_status opened = pf_spell_open(dd_string_cstr("en-US"), &spell);
	if ((pf_capabilities() & PF_CAP_SPELLING) == 0)
	{
		DD_EXPECT(t, opened != DD_OK);
		(void)pt_end(&f);
		return;
	}
	if (opened == DD_NOT_FOUND)
	{
		dd_test_skip(t, "the system has no English dictionary");
		(void)pt_end(&f);
		return;
	}
	DD_EXPECT_OK(t, opened);
	pf_spell same;
	DD_EXPECT_OK(t, pf_spell_open(dd_string_cstr("en-US"), &same));
	DD_EXPECT_EQ_U64(t, spell.native, same.native);
	DD_EXPECT(t, pf_spell_check(spell, dd_string_cstr("hello")));
	DD_EXPECT(t, !pf_spell_check(spell, dd_string_cstr("helo")));
	uint8_t storage[512];
	dd_string words[PF_SPELL_SUGGESTIONS];
	dd_slice_string out;
	out.p = words;
	out.len = PF_SPELL_SUGGESTIONS;
	size_t count = 0;
	DD_EXPECT_OK(t, pf_spell_suggest(spell, dd_string_cstr("helo"), dd_slice_u8_make(storage, sizeof storage), out,
	                                 &count));
	bool hello = false;
	for (size_t i = 0; i < count; ++i)
	{
		hello = hello || pt_is(words[i], "hello");
	}
	DD_EXPECT(t, hello);
	/* No room is told so, writing nothing. */
	size_t none = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 pf_spell_suggest(spell, dd_string_cstr("helo"), dd_slice_u8_make(storage, 1), out, &none));
	DD_EXPECT_EQ_U64(t, 0, none);
	/* A handle that is none knows every word. */
	pf_spell nothing;
	nothing.native = 0;
	DD_EXPECT(t, pf_spell_check(nothing, dd_string_cstr("zqxvkw")));
	if (pt_opted_in("LD_TEST_SPELLING_USER_DICTIONARY"))
	{
		char word[32];
		(void)snprintf(word, sizeof word, "zqxvkw%u", (unsigned)sys_process_id());
		DD_EXPECT(t, !pf_spell_check(spell, dd_string_cstr(word)));
		DD_EXPECT_OK(t, pf_spell_add(spell, dd_string_cstr(word)));
		DD_EXPECT(t, pf_spell_check(spell, dd_string_cstr(word)));
	}
	(void)pt_end(&f);
}

/* ---- The file dialogs ------------------------------------------------------------------------------------------- */

/* The run's allocator, with a gate: shut, it refuses what is as large as the mailbox's first arrays or larger - so that
   a full mailbox cannot grow, nor a pass copy what it holds - and passes everything else to the fixture's. */
typedef struct mail_gate
{
	dd_allocator alloc;
	const dd_allocator* inner;
	uint32_t shut;
} mail_gate;

static void* gate_alloc(void* ctx, size_t size)
{
	const mail_gate* g = (const mail_gate*)ctx;
	if (sys_atomic_load_u32(&g->shut) != 0 && size >= (size_t)PF_MAILBOX_FIRST * sizeof(pf_mail))
	{
		return NULL;
	}
	return g->inner->alloc(g->inner->ctx, size);
}

static void gate_free(void* ctx, void* p, size_t size)
{
	const mail_gate* g = (const mail_gate*)ctx;
	g->inner->free(g->inner->ctx, p, size);
}

enum
{
	DIALOG_TOKEN = 7300
};

/* The dialogs' answers a view heard, and the last of them. */
typedef struct dialog_heard
{
	uint32_t answers;
	uint32_t count;
	uint32_t filter;
	bool cancelled;
} dialog_heard;

static uint32_t hear_the_dialog(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)window;
	(void)view;
	(void)reply;
	dialog_heard* h = (dialog_heard*)f->user;
	if (e->type == UI_EV_POSTED && e->in.posted.token == DIALOG_TOKEN)
	{
		const pf_paths_block* paths = pf_paths_check(e->in.posted.payload);
		++h->answers;
		h->count = paths != NULL ? (uint32_t)pf_paths_count(paths) : UINT32_MAX;
		h->filter = paths != NULL ? paths->filter : UINT32_MAX;
		h->cancelled = paths != NULL && (paths->flags & PF_PATHS_CANCELLED) != 0;
	}
	return UI_DEFAULT;
}

static bool dialog_answers_heard(pt_fixture* f, void* ctx)
{
	return ((const dialog_heard*)f->user)->answers >= *(const uint32_t*)ctx;
}

/* Posts until the mailbox refuses: what it holds stays there while the gate is shut. */
static dd_status fill_the_mailbox(ui_view* view, uint32_t* filled)
{
	dd_status status = DD_OK;
	*filled = 0;
	while (status == DD_OK && *filled <= PF_MAILBOX_FIRST)
	{
		status = pf_post(view, 1, view->generation, dd_view_u8_make(NULL, 0));
		if (status == DD_OK)
		{
			++*filled;
		}
	}
	return status;
}

/* A dialog's answer the mailbox refuses for now waits for a later pass, and is handed over once the mailbox takes it;
   one refused pass after pass is dropped, the log saying so, and the next dialog is shown. None is lost unsaid, and
   none leaks. */
static void test_a_dialogs_answer_waits_for_the_mailbox(dd_test* t)
{
	enum
	{
		/* More passes than an answer is offered on. */
		PASSES = 40
	};
	uint8_t name_storage[128];
	const dd_string name = pt_unique_name("Dialog", dd_slice_u8_make(name_storage, sizeof name_storage));
	pt_app_files files;
	pt_app_files_init(&files, name);
	pt_fixture f;
	pt_init(&f, t);
	dialog_heard heard;
	memset(&heard, 0, sizeof heard);
	f.user = &heard;
	f.on_event = hear_the_dialog;
	mail_gate gate;
	memset(&gate, 0, sizeof gate);
	gate.inner = &f.locked.alloc;
	gate.alloc.alloc = gate_alloc;
	gate.alloc.free = gate_free;
	gate.alloc.ctx = &gate;
	pf_config config = pt_config(&f);
	config.name = name;
	config.alloc = &gate.alloc;
	if (!DD_EXPECT_OK(t, pt_begin(&f, &config)))
	{
		return;
	}
	pt_app_files_note(&files);
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(160, 100)));
	pt_settle(&f);
	ui_view* view = &pt_view_of(&f, PT_MAIN)->view;
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = PF_DIALOG_OPEN;
	dialog.flags = PF_DIALOG_MULTIPLE;
	dialog.window = PT_MAIN;
	dialog.view = view;
	dialog.token = DIALOG_TOKEN;
	dialog.generation = view->generation;
	pt_os_dialog_stand_in(true, pt_os_sample_files(), 1);

	/* The mailbox full and kept from growing: the answer waits. */
	sys_atomic_store_u32(&gate.shut, 1);
	uint32_t filled = 0;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, fill_the_mailbox(view, &filled));
	DD_EXPECT_EQ_U64(t, PF_MAILBOX_FIRST, filled);
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	for (uint32_t i = 0; i < 4; ++i)
	{
		pt_pump_for(&f, 0);
		if (i + 1 < 4)
		{
			(void)fill_the_mailbox(view, &filled);
		}
	}
	DD_EXPECT_EQ_U64(t, 0, heard.answers);
	/* The mailbox may grow, and takes it. */
	sys_atomic_store_u32(&gate.shut, 0);
	uint32_t want = 1;
	DD_EXPECT(t, pt_pump_until(&f, dialog_answers_heard, &want, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 1, heard.answers);
	DD_EXPECT_EQ_U64(t, 2, heard.count);
	DD_EXPECT_EQ_U64(t, 1, heard.filter);
	DD_EXPECT(t, !heard.cancelled);

	/* Refused on every pass, the answer is dropped, and the next dialog is not refused for it. */
	sys_atomic_store_u32(&gate.shut, 1);
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, fill_the_mailbox(view, &filled));
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	for (uint32_t i = 0; i < PASSES; ++i)
	{
		pt_pump_for(&f, 0);
		if (i + 1 < PASSES)
		{
			(void)fill_the_mailbox(view, &filled);
		}
	}
	DD_EXPECT_EQ_U64(t, 1, heard.answers);
	sys_atomic_store_u32(&gate.shut, 0);
	pt_os_dialog_stand_in(true, dd_view_string_make(NULL, 0), 0);
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	want = 2;
	DD_EXPECT(t, pt_pump_until(&f, dialog_answers_heard, &want, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 2, heard.answers);
	DD_EXPECT_EQ_U64(t, 0, heard.count);
	DD_EXPECT(t, heard.cancelled);
	pt_os_dialog_stand_in(false, dd_view_string_make(NULL, 0), 0);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
	char line[160];
	const dd_string refused = dd_status_name(DD_NO_MEMORY);
	(void)snprintf(line, sizeof line, "A file dialog's answer could not be handed over, so it is dropped: %.*s",
	               (int)refused.len, (const char*)refused.p);
	DD_EXPECT(t, pt_log_says(files.log, "", line));
	pt_app_files_remove(&files);
}

/* ---- The machine ------------------------------------------------------------------------------------------------ */

static void test_keeping_the_machine_awake(dd_test* t)
{
	pt_fixture f;
	pt_init(&f, t);
	if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
	{
		return;
	}
	const dd_status held = pf_keep_awake(true);
	DD_EXPECT(t, held == DD_OK || held == DD_UNSUPPORTED);
	DD_EXPECT_STATUS(t, held, pf_keep_awake(true));
	DD_EXPECT_STATUS(t, held, pf_keep_awake(false));
	(void)pt_end(&f);
}

/* What a service refuses with no run. */
static void test_the_services_outside_a_run(dd_test* t)
{
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_taskbar_progress(PT_MAIN, PF_PROGRESS_NONE, 0, 0));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_window_attention(PT_MAIN, true));
	pf_clip_data data;
	memset(&data, 0, sizeof data);
	data.text = dd_string_cstr("dragged");
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, pf_drag_start(PT_MAIN, &data, PF_DROP_COPY));
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	DD_EXPECT(t, pf_file_dialog_show(&dialog) != DD_OK);
}

static const dd_test_case cases[] = {
	{"clipboard_text", test_the_clipboard_carries_text},
	{"clipboard_every_format", test_the_clipboard_carries_every_format},
	{"clipboard_another_process", test_the_clipboard_is_read_from_another_process},
	{"clipboard_refuses", test_what_the_clipboard_refuses},
	{"taskbar", test_the_taskbar_shows_progress},
	{"tray", test_the_tray},
	{"drag_out", test_dragging_out},
	{"spelling", test_the_spell_checker},
	{"dialog_answer_waits", test_a_dialogs_answer_waits_for_the_mailbox},
	{"keep_awake", test_keeping_the_machine_awake},
	{"outside_a_run", test_the_services_outside_a_run},
};

const dd_test_suite pt_services_suite = {"platform_services", cases, sizeof cases / sizeof cases[0]};
