// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: family 4's form suite, the checks every write of a form passes: a value is written inside its field and
// nowhere else - not into the bytes round it, nor the padding between fields - and only once it passes: a number in its
// range, a text that fits with its zero and is UTF-8, a choice offered, a colour, and the view's answer to
// UI_Q_VALIDATE. Typed text is written as it passes and shown refused when it does not; checks, choices and sliders are
// worked by the pointer and the keyboard; the snapshot lists the fields, and the agent sets them by key.

#include "ui_tests.h"

#include <stddef.h>
#include <string.h>

extern const dd_test_suite ui_pictures_form_suite;

enum
{
	ID_FORM = 1,
	STR_ADVANCED = 1
};

/* The struct a form is bound to: every kind of field, and bytes round and between them no write may touch. Its
   layout is explicit: no padding the compiler adds. */
typedef struct settings
{
	uint8_t before[4];
	uint8_t show_hidden;
	uint8_t gap0[3];
	int32_t volume;
	uint32_t count;
	char name[16];
	float ratio;
	uint8_t gap1[4];
	int64_t offset;
	int32_t mode;
	uint16_t small_mode;
	uint8_t gap2[2];
	uint32_t color;
	uint8_t gap3[4];
	double level;
	uint8_t locked;
	uint8_t after[7];
} settings;

static const ui_form_choice modes[] = {
	{.value = 10, .text = DD_STR("Fast")},
	{.value = 20, .text = DD_STR("Normal")},
	{.value = 30, .text = DD_STR("Slow")},
};

static const ui_form_field settings_fields[] = {
	{.text = DD_STR("Show &hidden files"),
     .name = DD_STR("show_hidden"),
     .type = UI_TYPE_BOOL,
     .at = offsetof(settings, show_hidden),
     .size = 1},
	{.text = DD_STR("&Volume"),
     .name = DD_STR("volume"),
     .type = UI_TYPE_I32,
     .at = offsetof(settings, volume),
     .size = 4,
     .min = 0.0,
     .max = 100.0},
	{.text = DD_STR("&Count"),
     .name = DD_STR("count"),
     .type = UI_TYPE_U32,
     .at = offsetof(settings, count),
     .size = 4},
	{.text = DD_STR("&Name"),
     .name = DD_STR("name"),
     .cue = DD_STR("A name"),
     .type = UI_TYPE_CHARS,
     .at = offsetof(settings, name),
     .size = 16},
	{.group = STR_ADVANCED,
     .text = DD_STR("&Ratio"),
     .name = DD_STR("ratio"),
     .type = UI_TYPE_F32,
     .at = offsetof(settings, ratio),
     .size = 4,
     .min = 0.25,
     .max = 4.0},
	{.text = DD_STR("O&ffset"),
     .name = DD_STR("offset"),
     .type = UI_TYPE_I64,
     .at = offsetof(settings, offset),
     .size = 8},
	{.text = DD_STR("&Mode"),
     .name = DD_STR("mode"),
     .type = UI_TYPE_I32,
     .at = offsetof(settings, mode),
     .size = 4,
     .choice_count = 3,
     .choices = modes},
	{.text = DD_STR("Small mode"),
     .name = DD_STR("small_mode"),
     .type = UI_TYPE_U16,
     .at = offsetof(settings, small_mode),
     .size = 2,
     .choice_count = 3,
     .choices = modes},
	{.text = DD_STR("Co&lour"),
     .name = DD_STR("colour"),
     .type = UI_TYPE_COLOR,
     .at = offsetof(settings, color),
     .size = 4},
	{.text = DD_STR("L&evel"),
     .name = DD_STR("level"),
     .type = UI_TYPE_F64,
     .flags = UI_FORM_SLIDER,
     .at = offsetof(settings, level),
     .size = 8,
     .min = 0.0,
     .max = 1.0,
     .step = 0.25},
	{.text = DD_STR("Locked"),
     .name = DD_STR("locked"),
     .type = UI_TYPE_BOOL,
     .flags = UI_FORM_DISABLED,
     .at = offsetof(settings, locked),
     .size = 1},
};

enum
{
	SETTINGS_FIELDS = sizeof settings_fields / sizeof settings_fields[0]
};

static const dd_string form_strings[] = {DD_STR(""), DD_STR("Advanced")};

typedef struct form_view
{
	ui_view view;
	ui_form_state form;
	char edit[64];
	char undo[256];
} form_view;

static const ui_def form_def[] = {
	{.kind = UI_FORM,
     .id = ID_FORM,
     .state = offsetof(form_view, form),
     .buffer = offsetof(form_view, edit),
     .capacity = sizeof(((form_view*)0)->edit),
     .extra = offsetof(form_view, undo),
     .extra_capacity = sizeof(((form_view*)0)->undo)},
};

static void settings_init(settings* s)
{
	memset(s, 0, sizeof *s);
	memset(s->before, 0xAB, sizeof s->before);
	memset(s->gap0, 0x11, sizeof s->gap0);
	memset(s->gap1, 0x22, sizeof s->gap1);
	memset(s->gap2, 0x33, sizeof s->gap2);
	memset(s->gap3, 0x44, sizeof s->gap3);
	memset(s->after, 0xCD, sizeof s->after);
	s->volume = 30;
	s->count = 7;
	memcpy(s->name, "photo", sizeof "photo");
	s->ratio = 1.5f;
	s->offset = -12;
	s->mode = 20;
	s->small_mode = 30;
	s->color = 0xFF0080FFu;
	s->level = 0.25;
}

static bool bytes_are(dd_view_u8 bytes, uint8_t value)
{
	size_t i;
	for (i = 0; i < bytes.len; ++i)
	{
		if (bytes.p[i] != value)
		{
			return false;
		}
	}
	return true;
}

/* Whether the bytes round and between the fields are as settings_init left them. */
static bool settings_untouched(const settings* s)
{
	return bytes_are(dd_view_u8_make(s->before, sizeof s->before), 0xAB) &&
	       bytes_are(dd_view_u8_make(s->gap0, sizeof s->gap0), 0x11) &&
	       bytes_are(dd_view_u8_make(s->gap1, sizeof s->gap1), 0x22) &&
	       bytes_are(dd_view_u8_make(s->gap2, sizeof s->gap2), 0x33) &&
	       bytes_are(dd_view_u8_make(s->gap3, sizeof s->gap3), 0x44) &&
	       bytes_are(dd_view_u8_make(s->after, sizeof s->after), 0xCD);
}

static ui_form settings_form(settings* s)
{
	ui_form f;
	memset(&f, 0, sizeof f);
	f.fields = settings_fields;
	f.field_count = (uint32_t)SETTINGS_FIELDS;
	f.generation = 1;
	f.data = dd_slice_of(s, sizeof *s);
	return f;
}

/* A window showing the form bound to s; null with the test failed. */
static ui_test_fixture* form_begin_def(dd_test* t, form_view* v, settings* s, ui_app_def* tables, const ui_def* def)
{
	ld_size size = {640, 480};
	ui_test_fixture* fx;
	memset(tables, 0, sizeof *tables);
	tables->name = dd_string_cstr("pictures");
	tables->strings = form_strings;
	tables->string_count = (uint32_t)(sizeof form_strings / sizeof form_strings[0]);
	memset(v, 0, sizeof *v);
	v->view.def = def;
	v->view.count = 1;
	v->view.size = sizeof *v;
	settings_init(s);
	fx = ui_test_begin(t, tables, size, 1.0f);
	if (fx == NULL)
	{
		return NULL;
	}
	ui_test_activate(&fx->window, true);
	if (!DD_EXPECT_OK(t, ui_test_show(fx, &v->view)) ||
	    !DD_EXPECT_OK(t, ui_bind_form(&v->view, ID_FORM, settings_form(s))))
	{
		ui_test_end(fx);
		return NULL;
	}
	(void)ui_test_frame(&fx->window);
	return fx;
}

static ui_test_fixture* form_begin(dd_test* t, form_view* v, settings* s, ui_app_def* tables)
{
	return form_begin_def(t, v, s, tables, form_def);
}

static dd_status form_do(ui_test_fixture* fx, const ui_view* view, uint32_t kind, uint64_t key, double number,
                         const char* text)
{
	ui_action a;
	memset(&a, 0, sizeof a);
	a.kind = kind;
	a.via = (uint32_t)UI_VIA_TEST;
	a.view = view->index;
	a.id = ID_FORM;
	a.key = key;
	a.number = number;
	a.text = dd_string_cstr(text);
	return ui_window_act(fx->window.w, &a);
}

/* A field's node, its strings copied. */
typedef struct form_node
{
	bool found;
	ui_snapshot_node node;
	char name[96];
	char text[128];
	char hint[64];
} form_node;

static form_node form_field_node(ui_test_fixture* fx, const ui_view* view, uint64_t key)
{
	form_node out;
	const ui_snapshot* s = ui_test_snapshot(&fx->window);
	ui_snapshot_node_list nodes;
	const ui_snapshot_node* control;
	memset(&out, 0, sizeof out);
	if (s == NULL)
	{
		return out;
	}
	nodes = ui_snapshot_nodes(s);
	control = ui_test_node_of(s, view->index, ID_FORM);
	if (control != NULL && nodes.p != NULL)
	{
		const size_t at = (size_t)(control - nodes.p);
		size_t i;
		for (i = at + 1; i < nodes.len && i <= at + control->children; ++i)
		{
			if ((size_t)nodes.p[i].parent == at && nodes.p[i].key == key)
			{
				out.found = true;
				out.node = nodes.p[i];
				ui_test_keep(s, nodes.p[i].name, (ui_test_chars){out.name, sizeof out.name});
				ui_test_keep(s, nodes.p[i].text, (ui_test_chars){out.text, sizeof out.text});
				ui_test_keep(s, nodes.p[i].hint, (ui_test_chars){out.hint, sizeof out.hint});
				break;
			}
		}
	}
	dd_block_free(&s->block, fx->t->alloc);
	return out;
}

/* ---- Writes --------------------------------------------------------------------------------------------------- */

/* Each kind of field written by the agent: inside its bytes, and only where it passes. */
static void form_writes_inside_fields(dd_test* t)
{
	form_view v;
	settings s;
	ui_app_def tables;
	ui_test_fixture* fx = form_begin(t, &v, &s, &tables);
	const ui_test_heard* heard;
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_TOGGLE, 1, -1.0, NULL));
	DD_EXPECT_EQ_U64(t, 1, s.show_hidden);
	heard = ui_test_last(&fx->heard, UI_EV_CHANGE);
	if (DD_EXPECT(t, heard != NULL))
	{
		DD_EXPECT_EQ_U64(t, 0, heard->item);
		DD_EXPECT_EQ_U64(t, ID_FORM, heard->id);
	}
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_TOGGLE, 1, 0.0, NULL));
	DD_EXPECT_EQ_U64(t, 0, s.show_hidden);

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 2, 0.0, "80"));
	DD_EXPECT_EQ_I64(t, 80, s.volume);
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 2, 0.0, " 100 "));
	DD_EXPECT_EQ_I64(t, 100, s.volume);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 2, 0.0, "101"));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 2, 0.0, "-1"));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 2, 0.0, "12x"));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 2, 0.0, ""));
	DD_EXPECT_EQ_I64(t, 100, s.volume);
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_VALUE, 2, 55.4, NULL));
	DD_EXPECT_EQ_I64(t, 55, s.volume);

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 3, 0.0, "4000000000"));
	DD_EXPECT_EQ_U64(t, 4000000000u, s.count);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 3, 0.0, "5000000000"));

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 4, 0.0, "holiday"));
	DD_EXPECT_STR(t, "holiday", dd_string_cstr(s.name));
	DD_EXPECT_EQ_U64(t, 0, (uint8_t)s.name[7]);
	DD_EXPECT_EQ_U64(t, 0, (uint8_t)s.name[15]);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 4, 0.0, "0123456789abcdef"));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 4, 0.0, "\xff"));
	DD_EXPECT_STR(t, "holiday", dd_string_cstr(s.name));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, form_do(fx, &v.view, UI_DO_SET_VALUE, 4, 1.0, NULL));

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 5, 0.0, "2.5"));
	DD_EXPECT_NEAR(t, 2.5, (double)s.ratio, 0.0);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 5, 0.0, "5"));

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 6, 0.0, "-9000000000"));
	DD_EXPECT_EQ_I64(t, -9000000000, s.offset);

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SELECT, 7, 30.0, NULL));
	DD_EXPECT_EQ_I64(t, 30, s.mode);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SELECT, 7, 25.0, NULL));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, form_do(fx, &v.view, UI_DO_SELECT, 2, 30.0, NULL));
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 8, 0.0, "fast"));
	DD_EXPECT_EQ_U64(t, 10, s.small_mode);

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 9, 0.0, "#FF8000"));
	DD_EXPECT_EQ_U64(t, 0xFF0080FFu, s.color);
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 9, 0.0, "#11223344"));
	DD_EXPECT_EQ_U64(t, 0x44332211u, s.color);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 9, 0.0, "#12345"));

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_VALUE, 10, 0.6, NULL));
	DD_EXPECT_NEAR(t, 0.5, s.level, 0.0);
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_VALUE, 10, 7.0, NULL));
	DD_EXPECT_NEAR(t, 1.0, s.level, 0.0);

	DD_EXPECT_STATUS(t, DD_ACCESS_DENIED, form_do(fx, &v.view, UI_DO_TOGGLE, 11, 1.0, NULL));
	DD_EXPECT_EQ_U64(t, 0, s.locked);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, form_do(fx, &v.view, UI_DO_SET_TEXT, 12, 0.0, "1"));
	DD_EXPECT(t, settings_untouched(&s));
	ui_test_end(fx);
}

/* A value the view refuses (UI_Q_VALIDATE) is not written. */
static void form_view_refuses(dd_test* t)
{
	form_view v;
	settings s;
	ui_app_def tables;
	ui_test_fixture* fx = form_begin(t, &v, &s, &tables);
	if (fx == NULL)
	{
		return;
	}
	fx->heard.refuse_text = true;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, form_do(fx, &v.view, UI_DO_SET_TEXT, 4, 0.0, "x"));
	DD_EXPECT_STR(t, "photo", dd_string_cstr(s.name));
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_Q_VALIDATE) >= 1);
	fx->heard.refuse_text = false;
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_SET_TEXT, 4, 0.0, "x"));
	DD_EXPECT_STR(t, "x", dd_string_cstr(s.name));
	ui_test_end(fx);
}

/* Typed text is written as it passes; past the range it shows refused and the struct keeps the last that passed. */
static void form_typing(dd_test* t)
{
	form_view v;
	settings s;
	ui_app_def tables;
	ui_test_fixture* fx = form_begin(t, &v, &s, &tables);
	form_node node;
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_FOCUS, 2, 0.0, NULL));
	DD_EXPECT_EQ_U64(t, 2, v.form.focus);
	DD_EXPECT_EQ_U64(t, 2, v.form.editing);
	(void)ui_test_type(&fx->window, "42");
	DD_EXPECT_EQ_I64(t, 42, s.volume);
	DD_EXPECT(t, ui_test_count(&fx->heard, UI_EV_CHANGE) >= 1);
	(void)ui_test_type(&fx->window, "0");
	DD_EXPECT_EQ_I64(t, 42, s.volume);
	DD_EXPECT_EQ_U64(t, 2, v.form.invalid);
	node = form_field_node(fx, &v.view, 2);
	DD_EXPECT(t, node.found && (node.node.state & UI_STATE_INVALID) != 0);
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_UP, 0);
	DD_EXPECT_EQ_I64(t, 43, s.volume);
	DD_EXPECT_STR(t, "43", dd_string_cstr(v.edit));
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_ESCAPE, 0);
	DD_EXPECT_EQ_U64(t, 0, v.form.editing);
	DD_EXPECT_EQ_U64(t, 0, v.form.invalid);
	node = form_field_node(fx, &v.view, 2);
	DD_EXPECT_STR(t, "43", dd_string_cstr(node.text));

	/* The application writes the field itself: the text being typed shows it. */
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_FOCUS, 4, 0.0, NULL));
	memcpy(s.name, "beach", sizeof "beach");
	ui_changed(&v.view, ID_FORM, 4);
	DD_EXPECT_STR(t, "beach", dd_string_cstr(v.edit));
	DD_EXPECT(t, settings_untouched(&s));
	ui_test_end(fx);
}

/* A check toggled by a click, a choice from its list by the keys that work it, a slider pressed and dragged along its
   track. */
static void form_pointer(dd_test* t)
{
	form_view v;
	settings s;
	ui_app_def tables;
	ui_test_fixture* fx = form_begin(t, &v, &s, &tables);
	form_node node;
	uint32_t opens;
	if (fx == NULL)
	{
		return;
	}
	node = form_field_node(fx, &v.view, 1);
	if (DD_EXPECT(t, node.found))
	{
		(void)ui_test_click(&fx->window, (float)node.node.x + 8.0f,
		                    (float)node.node.y + (float)node.node.height * 0.5f);
		DD_EXPECT_EQ_U64(t, 1, s.show_hidden);
		DD_EXPECT_EQ_U64(t, 1, v.form.focus);
	}

	/* The list opens on the choice that holds, Normal: Down and Enter choose the next. */
	opens = fx->host.popup_opens;
	node = form_field_node(fx, &v.view, 7);
	if (DD_EXPECT(t, node.found))
	{
		(void)ui_test_click(&fx->window, (float)node.node.x + (float)node.node.width * 0.5f,
		                    (float)node.node.y + (float)node.node.height * 0.5f);
		DD_EXPECT_EQ_U64(t, 7, v.form.open);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT(t, fx->host.popup_opens > opens);
		(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_DOWN, 0);
		(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_ENTER, 0);
		(void)ui_test_frame(&fx->window);
		DD_EXPECT_EQ_I64(t, 30, s.mode);
		DD_EXPECT_EQ_U64(t, 0, v.form.open);
	}

	node = form_field_node(fx, &v.view, 10);
	if (DD_EXPECT(t, node.found))
	{
		/* The track is the control less the value's 56 dips at its right. */
		const float track = (float)node.node.width - 56.0f;
		const float y = (float)node.node.y + (float)node.node.height * 0.5f;
		ld_pointf from = {(float)node.node.x + track * 0.5f, y};
		ld_pointf to = {(float)node.node.x + track + 20.0f, y};
		(void)ui_test_click(&fx->window, from.x, from.y);
		DD_EXPECT_NEAR(t, 0.5, s.level, 0.0);
		(void)ui_test_drag(&fx->window, from, to, 4);
		DD_EXPECT_NEAR(t, 1.0, s.level, 0.0);

		/* The value at the right is an editable number, separate from the track. */
		(void)ui_test_click(&fx->window, (float)node.node.x + (float)node.node.width - 28.0f, y);
		DD_EXPECT_EQ_U64(t, 10, v.form.editing);
		(void)ui_test_key(&fx->window, (uint16_t)'A', (uint16_t)UI_MOD_CTRL);
		(void)ui_test_type(&fx->window, "0.25");
		DD_EXPECT_NEAR(t, 0.25, s.level, 0.0);
		(void)ui_test_click(&fx->window, (float)node.node.x + track * 0.5f, y);
		DD_EXPECT_EQ_U64(t, 0, v.form.editing);
		DD_EXPECT_NEAR(t, 0.5, s.level, 0.0);
	}
	DD_EXPECT(t, settings_untouched(&s));
	ui_test_end(fx);
}

/* Space toggles a check, Tab moves through the fields and typing begins in one typed into, Alt and a label's letter
   reach its field, the arrows step a slider, and Tab past the last field that is enabled leaves the form. */
static void form_keyboard(dd_test* t)
{
	form_view v;
	settings s;
	ui_app_def tables;
	ui_test_fixture* fx = form_begin(t, &v, &s, &tables);
	if (fx == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_FOCUS, 1, 0.0, NULL));
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_SPACE, 0));
	DD_EXPECT_EQ_U64(t, 1, s.show_hidden);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_TAB, 0));
	DD_EXPECT_EQ_U64(t, 2, v.form.focus);
	DD_EXPECT_EQ_U64(t, 2, v.form.editing);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_TAB, (uint16_t)UI_MOD_SHIFT));
	DD_EXPECT_EQ_U64(t, 1, v.form.focus);
	DD_EXPECT_EQ_U64(t, 0, v.form.editing);

	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)'L', (uint16_t)UI_MOD_ALT));
	DD_EXPECT_EQ_U64(t, 9, v.form.focus);
	DD_EXPECT_STR(t, "#FF8000", dd_string_cstr(v.edit));
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)'V', (uint16_t)UI_MOD_ALT));
	DD_EXPECT_EQ_U64(t, 2, v.form.focus);
	DD_EXPECT_EQ_U64(t, 2, v.form.editing);
	DD_EXPECT_STR(t, "30", dd_string_cstr(v.edit));

	DD_EXPECT_OK(t, form_do(fx, &v.view, UI_DO_FOCUS, 10, 0.0, NULL));
	DD_EXPECT_EQ_U64(t, 0, v.form.editing);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_RIGHT, 0));
	DD_EXPECT_NEAR(t, 0.5, s.level, 0.0);
	DD_EXPECT(t, ui_test_key(&fx->window, (uint16_t)UI_KEY_END, 0));
	DD_EXPECT_NEAR(t, 1.0, s.level, 0.0);
	/* The field after the slider is disabled: the keyboard never stops at it. */
	(void)ui_test_key(&fx->window, (uint16_t)UI_KEY_TAB, 0);
	DD_EXPECT_EQ_U64(t, 10, v.form.focus);
	DD_EXPECT_EQ_U64(t, 0, s.locked);
	DD_EXPECT(t, settings_untouched(&s));
	ui_test_end(fx);
}

/* ---- Binding and the snapshot --------------------------------------------------------------------------------- */

/* A table must fit the struct: each field inside it, the size its type takes, choices only on integers, finite
   numbers, a type a form shows. */
static void form_bind_rules(dd_test* t)
{
	form_view v;
	settings s;
	ui_app_def tables;
	ui_test_fixture* fx = form_begin(t, &v, &s, &tables);
	ui_form_field bad[1];
	ui_form form;
	if (fx == NULL)
	{
		return;
	}
	memset(&form, 0, sizeof form);
	form.fields = bad;
	form.field_count = 1;
	form.data = dd_slice_of(&s, sizeof s);

	bad[0] = settings_fields[1];
	bad[0].at = (uint32_t)sizeof s - 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_form(&v.view, ID_FORM, form));
	bad[0] = settings_fields[1];
	bad[0].size = 2;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_form(&v.view, ID_FORM, form));
	bad[0] = settings_fields[3];
	bad[0].choice_count = 3;
	bad[0].choices = modes;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_form(&v.view, ID_FORM, form));
	bad[0] = settings_fields[1];
	bad[0].type = UI_TYPE_REF;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_form(&v.view, ID_FORM, form));
	bad[0] = settings_fields[1];
	bad[0].step = -1.0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, ui_bind_form(&v.view, ID_FORM, form));
	bad[0] = settings_fields[1];
	DD_EXPECT_OK(t, ui_bind_form(&v.view, ID_FORM, form));
	DD_EXPECT_EQ_U64(t, 1, v.form.form.field_count);
	ui_unbind(&v.view, ID_FORM);
	DD_EXPECT_EQ_U64(t, 0, v.form.form.field_count);
	ui_test_end(fx);
}

/* Each field a node: its role, its label with its mnemonic taken out, its agent's name, its value and range, its
   state, and what may be done to it. */
static void form_snapshot_fields(dd_test* t)
{
	form_view v;
	settings s;
	ui_app_def tables;
	ui_test_fixture* fx = form_begin(t, &v, &s, &tables);
	form_node node;
	if (fx == NULL)
	{
		return;
	}
	node = form_field_node(fx, &v.view, 1);
	if (DD_EXPECT(t, node.found))
	{
		DD_EXPECT_EQ_U64(t, UI_ROLE_CHECK_BOX, node.node.role);
		DD_EXPECT_STR(t, "Show hidden files", dd_string_cstr(node.name));
		DD_EXPECT_STR(t, "show_hidden", dd_string_cstr(node.hint));
		DD_EXPECT(t, (node.node.state & UI_STATE_CHECKABLE) != 0 && (node.node.state & UI_STATE_CHECKED) == 0);
		DD_EXPECT(t, (node.node.actions & UI_CAN_TOGGLE) != 0);
	}
	node = form_field_node(fx, &v.view, 2);
	if (DD_EXPECT(t, node.found))
	{
		DD_EXPECT_EQ_U64(t, UI_ROLE_SPIN_BOX, node.node.role);
		DD_EXPECT_NEAR(t, 30.0, node.node.value, 0.0);
		DD_EXPECT_NEAR(t, 0.0, node.node.min, 0.0);
		DD_EXPECT_NEAR(t, 100.0, node.node.max, 0.0);
		DD_EXPECT_STR(t, "30", dd_string_cstr(node.text));
	}
	node = form_field_node(fx, &v.view, 4);
	DD_EXPECT(t, node.found && node.node.role == (uint32_t)UI_ROLE_EDIT);
	DD_EXPECT_STR(t, "photo", dd_string_cstr(node.text));
	node = form_field_node(fx, &v.view, 5);
	DD_EXPECT_STR(t, "1.5", dd_string_cstr(node.text));
	node = form_field_node(fx, &v.view, 7);
	DD_EXPECT(t, node.found && node.node.role == (uint32_t)UI_ROLE_COMBO_BOX);
	DD_EXPECT_STR(t, "Normal", dd_string_cstr(node.text));
	DD_EXPECT(t, (node.node.actions & UI_CAN_SELECT) != 0);
	node = form_field_node(fx, &v.view, 9);
	DD_EXPECT(t, node.found && node.node.role == (uint32_t)UI_ROLE_COLOR_WELL);
	DD_EXPECT_STR(t, "#FF8000", dd_string_cstr(node.text));
	node = form_field_node(fx, &v.view, 10);
	DD_EXPECT(t, node.found && node.node.role == (uint32_t)UI_ROLE_SLIDER);
	DD_EXPECT_NEAR(t, 1.0, node.node.max, 0.0);
	node = form_field_node(fx, &v.view, 11);
	DD_EXPECT(t, node.found && (node.node.state & UI_STATE_DISABLED) != 0);
	DD_EXPECT(t, (node.node.actions & UI_CAN_TOGGLE) == 0);
	ui_test_end(fx);
}

static void form_wrapped_check(dd_test* t)
{
	form_view v;
	settings s;
	ui_app_def tables;
	ui_form_field fields[] = {settings_fields[0], settings_fields[1]};
	ui_def def = form_def[0];
	def.gap = 8;
	ui_test_fixture* fx = form_begin_def(t, &v, &s, &tables, &def);
	if (fx == NULL)
	{
		return;
	}
	ui_form form = settings_form(&s);
	fields[0].text = dd_string_cstr("Keep the original\nwhen replacing a file\nwith an edited copy");
	form.fields = fields;
	form.field_count = 2;
	DD_EXPECT_OK(t, ui_bind_form(&v.view, ID_FORM, form));
	(void)ui_test_frame(&fx->window);
	const form_node check = form_field_node(fx, &v.view, 1);
	const form_node number = form_field_node(fx, &v.view, 2);
	DD_EXPECT(t, check.found && number.found && check.node.height > number.node.height);
	DD_EXPECT(t, number.node.y == check.node.y + check.node.height + def.gap);
	(void)ui_test_click(&fx->window, (float)check.node.x + 6.0f, (float)(check.node.y + check.node.height) - 3.0f);
	DD_EXPECT_EQ_U64(t, 1, s.show_hidden);
	const float scales[] = {1.25f, 1.5f, 2.0f};
	for (size_t i = 0; i < sizeof scales / sizeof scales[0]; ++i)
	{
		ui_test_resize(&fx->window, (ld_size){640, 480}, scales[i]);
		(void)ui_test_frame(&fx->window);
		const form_node first = form_field_node(fx, &v.view, 1);
		const form_node second = form_field_node(fx, &v.view, 2);
		DD_EXPECT(t, first.found && second.found);
		DD_EXPECT(t, second.node.y - first.node.y - first.node.height == (int32_t)(def.gap * scales[i]));
	}
	ui_test_end(fx);
}

static const dd_test_case form_cases[] = {
	{"wrapped_check", form_wrapped_check},
	{"writes_inside_fields", form_writes_inside_fields},
	{"view_refuses", form_view_refuses},
	{"typing", form_typing},
	{"pointer", form_pointer},
	{"keyboard", form_keyboard},
	{"bind_rules", form_bind_rules},
	{"snapshot_fields", form_snapshot_fields},
};

const dd_test_suite ui_pictures_form_suite = {"pictures_form", form_cases, sizeof form_cases / sizeof form_cases[0]};
