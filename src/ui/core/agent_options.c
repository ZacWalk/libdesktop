// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what an agent session is started with - its tiers and presence as -mcp-allow and -mcp-ui say them, the
// command line's switches and a -tool: call's name=value arguments as the JSON its input schema types - and the keys
// a tool names: chords written as ctrl+shift+O, and the key a character is typed with.

#include "core.h"

#include "libdesktop/text/json.h"

#include <stdio.h>

/* ---- Words ---------------------------------------------------------------------------------------------------- */

/* A string's bytes for printf's %.*s, never null. */
static const char* sp(dd_string s)
{
	return s.p != NULL ? (const char*)s.p : "";
}

static uint8_t lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

static bool same(dd_string a, const char* b)
{
	size_t n = strlen(b);
	size_t i;
	if (a.len != n)
	{
		return false;
	}
	for (i = 0; i < n; ++i)
	{
		if (lower(a.p[i]) != lower((uint8_t)b[i]))
		{
			return false;
		}
	}
	return true;
}

static dd_string trim(dd_string s)
{
	while (s.len != 0 && (s.p[0] == ' ' || s.p[0] == '\t'))
	{
		s.p += 1;
		s.len -= 1;
	}
	while (s.len != 0 && (s.p[s.len - 1] == ' ' || s.p[s.len - 1] == '\t'))
	{
		s.len -= 1;
	}
	return s;
}

static bool starts(dd_string s, const char* prefix, dd_string* rest)
{
	size_t n = strlen(prefix);
	size_t i;
	if (s.len < n)
	{
		return false;
	}
	for (i = 0; i < n; ++i)
	{
		if (lower(s.p[i]) != lower((uint8_t)prefix[i]))
		{
			return false;
		}
	}
	*rest = dd_string_make(s.p + n, s.len - n);
	return true;
}

/* ---- Tiers and presence --------------------------------------------------------------------------------------- */

dd_string ui_agent_tier_name(uint32_t tier)
{
	switch (tier)
	{
	case UI_AGENT_TIER_READ: return dd_string_make(NULL, 0);
	case UI_AGENT_TIER_WRITE: return dd_string_cstr("write");
	case UI_AGENT_TIER_CAPTURE: return dd_string_cstr("capture");
	case UI_AGENT_TIER_NETWORK: return dd_string_cstr("network");
	case UI_AGENT_TIER_DEV: return dd_string_cstr("dev");
	case UI_AGENT_TIER_LAUNCH: return dd_string_cstr("launch");
	case UI_AGENT_TIER_REFUSED: return dd_string_cstr("refused");
	default: return dd_string_make(NULL, 0);
	}
}

bool ui_agent_allows(const ui_agent_allow* allow, uint32_t tier)
{
	switch (tier)
	{
	case UI_AGENT_TIER_READ: return true;
	case UI_AGENT_TIER_WRITE: return allow->write;
	case UI_AGENT_TIER_CAPTURE: return allow->capture;
	case UI_AGENT_TIER_NETWORK: return allow->network;
	case UI_AGENT_TIER_DEV: return allow->dev;
	case UI_AGENT_TIER_LAUNCH: return allow->launch;
	default: return false;
	}
}

dd_string ui_agent_options_problem(const ui_agent_options* options, uint32_t index)
{
	if (index >= options->problem_count || index >= UI_AGENT_MAX_PROBLEMS)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(options->problem_text[index], options->problem_len[index]);
}

static void problem(ui_agent_options* out, const char* what, dd_string word)
{
	char text[UI_AGENT_PROBLEM_BYTES];
	int n;
	uint32_t at = out->problem_count;
	if (at >= UI_AGENT_MAX_PROBLEMS)
	{
		return;
	}
	n = snprintf(text, sizeof text, "%s: %.*s", what, (int)(word.len < 100 ? word.len : 100), sp(word));
	if (n < 0)
	{
		return;
	}
	if ((size_t)n >= sizeof text)
	{
		n = (int)sizeof text - 1;
	}
	memcpy(out->problem_text[at], text, (size_t)n);
	out->problem_len[at] = (uint8_t)n;
	out->problem_count += 1;
}

static void allow_tiers(dd_string allow, ui_agent_options* out)
{
	size_t start = 0;
	size_t i;
	if (allow.len == 0)
	{
		return;
	}
	for (i = 0; i <= allow.len; ++i)
	{
		if (i == allow.len || allow.p[i] == ',')
		{
			dd_string word = trim(dd_string_make(allow.p + start, i - start));
			start = i + 1;
			if (word.len == 0)
			{
				continue;
			}
			if (same(word, "write"))
			{
				out->allow.write = true;
			}
			else if (same(word, "capture"))
			{
				out->allow.capture = true;
			}
			else if (same(word, "network"))
			{
				out->allow.network = true;
			}
			else if (same(word, "dev"))
			{
				out->allow.dev = true;
			}
			else if (same(word, "launch"))
			{
				out->allow.launch = true;
			}
			else
			{
				problem(out, "-mcp-allow names no tier", word);
			}
		}
	}
}

void ui_agent_parse_options(dd_string ui, dd_string allow, ui_agent_options* out)
{
	dd_string presence = trim(ui);
	memset(out, 0, sizeof *out);
	if (presence.len == 0 || same(presence, "none") || same(presence, "lazy"))
	{
		out->presence = UI_AGENT_PRESENCE_NONE;
	}
	else if (same(presence, "offscreen") || same(presence, "hidden"))
	{
		out->presence = UI_AGENT_PRESENCE_OFFSCREEN;
	}
	else if (same(presence, "visible") || same(presence, "desktop"))
	{
		out->presence = UI_AGENT_PRESENCE_VISIBLE;
	}
	else
	{
		problem(out, "-mcp-ui is none, offscreen or visible, not", presence);
	}
	allow_tiers(allow, out);
}

/* ---- The command line ----------------------------------------------------------------------------------------- */

/* A switch's name, past its - or -- or /. */
static bool switch_name(dd_string part, dd_string* name)
{
	if (part.len >= 2 && part.p[0] == '-' && part.p[1] == '-')
	{
		*name = dd_string_make(part.p + 2, part.len - 2);
		return true;
	}
	if (part.len >= 1 && (part.p[0] == '-' || part.p[0] == '/'))
	{
		*name = dd_string_make(part.p + 1, part.len - 1);
		return true;
	}
	return false;
}

bool ui_agent_command_line_read(ui_agent_command_line* line, dd_string part)
{
	dd_string name;
	dd_string value;
	if (!switch_name(part, &name))
	{
		/* name=value after -tool: is its argument. */
		if (line->tool.len != 0 && memchr(part.p, '=', part.len) != NULL)
		{
			if (line->tool_argument_count < UI_AGENT_MAX_TOOL_PAIRS)
			{
				line->tool_arguments[line->tool_argument_count] = part;
				line->tool_argument_count += 1;
			}
			else
			{
				line->overflow += 1;
			}
			return true;
		}
		return false;
	}
	if (same(name, "mcp"))
	{
		line->session = true;
		return true;
	}
	if (starts(name, "mcp-ui:", &value) || starts(name, "mcp-ui=", &value))
	{
		line->session = true;
		line->ui = value;
		return true;
	}
	if (starts(name, "mcp-allow:", &value) || starts(name, "mcp-allow=", &value))
	{
		if (line->allow_count < UI_AGENT_MAX_ALLOW_FLAGS)
		{
			line->allow[line->allow_count] = value;
			line->allow_count += 1;
		}
		else
		{
			line->overflow += 1;
		}
		return true;
	}
	if (starts(name, "tool:", &value) || starts(name, "tool=", &value))
	{
		line->tool = value;
		return true;
	}
	return false;
}

void ui_agent_command_line_parse(dd_view_string args, ui_agent_command_line* line)
{
	size_t i;
	memset(line, 0, sizeof *line);
	for (i = 0; i < args.len; ++i)
	{
		(void)ui_agent_command_line_read(line, args.p[i]);
	}
}

bool ui_agent_command_line_wanted(const ui_agent_command_line* line)
{
	return line->session || line->tool.len != 0;
}

void ui_agent_command_line_options(const ui_agent_command_line* line, ui_agent_options* out)
{
	uint32_t i;
	ui_agent_parse_options(line->ui, dd_string_make(NULL, 0), out);
	for (i = 0; i < line->allow_count; ++i)
	{
		allow_tiers(line->allow[i], out);
	}
	if (line->tool.len != 0)
	{
		/* A tool called from the command line may do what it was asked to. */
		out->allow.write = true;
		out->allow.capture = true;
		out->allow.network = true;
		out->allow.dev = true;
		out->allow.launch = true;
		if (out->presence == UI_AGENT_PRESENCE_NONE)
		{
			out->presence = UI_AGENT_PRESENCE_OFFSCREEN;
		}
	}
}

/* ---- A -tool: call's arguments -------------------------------------------------------------------------------- */

static bool typed_ok(dd_string type, dd_string value);

/* The property's schema rule, which a -tool call uses to choose a type for one textual value. */
static txt_json_node property_rule(const txt_json* schema, dd_string name)
{
	txt_json_node root = txt_json_root(schema);
	txt_json_node props;
	if (root == TXT_JSON_NONE || txt_json_kind_of(schema, root) != TXT_JSON_OBJECT)
	{
		return TXT_JSON_NONE;
	}
	props = txt_json_find(schema, root, dd_string_cstr("properties"));
	if (props == TXT_JSON_NONE || txt_json_kind_of(schema, props) != TXT_JSON_OBJECT)
	{
		return TXT_JSON_NONE;
	}
	return txt_json_find(schema, props, name);
}

static dd_string rule_type_for(const txt_json* schema, txt_json_node rule, dd_string value)
{
	const txt_json_node type = txt_json_find(schema, rule, dd_string_cstr("type"));
	dd_string fallback = dd_string_cstr("string");
	if (txt_json_kind_of(schema, type) == TXT_JSON_STRING)
	{
		return txt_json_string(schema, type);
	}
	if (txt_json_kind_of(schema, type) == TXT_JSON_ARRAY)
	{
		for (size_t i = 0; i < txt_json_element_count(schema, type); ++i)
		{
			const txt_json_node option = txt_json_element(schema, type, i);
			if (txt_json_kind_of(schema, option) == TXT_JSON_STRING)
			{
				const dd_string candidate = txt_json_string(schema, option);
				if (i == 0)
				{
					fallback = candidate;
				}
				if (typed_ok(candidate, value))
				{
					return candidate;
				}
			}
		}
	}
	return fallback;
}

static bool number_text(dd_string s, bool integer_only)
{
	size_t i = 0;
	if (i < s.len && (s.p[i] == '-' || s.p[i] == '+'))
	{
		i += 1;
	}
	if (i >= s.len)
	{
		return false;
	}
	if (s.p[i] == '0')
	{
		i += 1;
	}
	else if (s.p[i] >= '1' && s.p[i] <= '9')
	{
		while (i < s.len && s.p[i] >= '0' && s.p[i] <= '9')
		{
			i += 1;
		}
	}
	else
	{
		return false;
	}
	if (integer_only)
	{
		return i == s.len;
	}
	if (i < s.len && s.p[i] == '.')
	{
		i += 1;
		if (i >= s.len || s.p[i] < '0' || s.p[i] > '9')
		{
			return false;
		}
		while (i < s.len && s.p[i] >= '0' && s.p[i] <= '9')
		{
			i += 1;
		}
	}
	if (i < s.len && (s.p[i] == 'e' || s.p[i] == 'E'))
	{
		i += 1;
		if (i < s.len && (s.p[i] == '+' || s.p[i] == '-'))
		{
			i += 1;
		}
		if (i >= s.len || s.p[i] < '0' || s.p[i] > '9')
		{
			return false;
		}
		while (i < s.len && s.p[i] >= '0' && s.p[i] <= '9')
		{
			i += 1;
		}
	}
	return i == s.len;
}

static void write_typed(txt_json_writer* jw, dd_string type, dd_string value)
{
	if (same(type, "number") || same(type, "integer"))
	{
		txt_json_writer_raw(jw,
		                    value.len != 0 && value.p[0] == '+' ? dd_string_make(value.p + 1, value.len - 1) : value);
		return;
	}
	if (same(type, "boolean"))
	{
		txt_json_writer_boolean(jw, same(value, "true") || same(value, "yes") || same(value, "1"));
		return;
	}
	txt_json_writer_text(jw, value);
}

static bool typed_ok(dd_string type, dd_string value)
{
	if (same(type, "integer"))
	{
		return number_text(value, true);
	}
	if (same(type, "number"))
	{
		return number_text(value, false);
	}
	if (same(type, "boolean"))
	{
		return same(value, "true") || same(value, "false") || same(value, "yes") || same(value, "no") ||
		       same(value, "1") || same(value, "0");
	}
	return true;
}

static dd_slice_u8 json_pack_buffer(dd_arena* scratch, size_t size)
{
	return dd_slice_u8_make(dd_arena_alloc(scratch, size, 8), size);
}

dd_status ui_agent_tool_arguments_json(dd_string input_schema, dd_view_string pairs, dd_arena* scratch,
                                       dd_slice_u8 storage, dd_string* json, dd_error* error)
{
	dd_arena_mark mark = dd_arena_save(scratch);
	const txt_json* schema = NULL;
	txt_json_writer* jw;
	dd_status st;
	size_t i;
	jw = (txt_json_writer*)dd_arena_alloc(scratch, sizeof *jw, 8);
	if (jw == NULL)
	{
		dd_arena_restore(scratch, mark);
		return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("no memory for the arguments"));
	}
	if (input_schema.len != 0)
	{
		size_t cap = input_schema.len * 8 + 4096;
		st = DD_TOO_SMALL;
		for (i = 0; i < 2 && st == DD_TOO_SMALL; ++i)
		{
			dd_slice_u8 buf = json_pack_buffer(scratch, cap);
			dd_pack pack = dd_pack_into(buf);
			st = buf.p == NULL ? DD_NO_MEMORY : txt_json_parse(input_schema, scratch, &pack, &schema, NULL);
			cap = pack.needed > cap ? pack.needed : cap;
		}
		if (st != DD_OK || txt_json_kind_of(schema, txt_json_root(schema)) != TXT_JSON_OBJECT)
		{
			dd_arena_restore(scratch, mark);
			return st == DD_NO_MEMORY || st == DD_TOO_SMALL
			           ? dd_fail(error, DD_NO_MEMORY, dd_string_cstr("no memory for the tool's input schema"))
			           : dd_fail(error, DD_INVALID_ARGUMENT,
			                     dd_string_cstr("the tool's input schema could not be read"));
		}
	}
	txt_json_writer_init(jw, storage);
	txt_json_writer_object(jw);
	for (i = 0; i < pairs.len; ++i)
	{
		dd_string pair = pairs.p[i];
		const uint8_t* eq = (const uint8_t*)memchr(pair.p, '=', pair.len);
		dd_string name;
		dd_string value;
		dd_string type = dd_string_cstr("string");
		txt_json_node rule = TXT_JSON_NONE;
		if (eq == NULL || eq == pair.p)
		{
			dd_arena_restore(scratch, mark);
			return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("an argument is name=value"));
		}
		name = dd_string_make(pair.p, (size_t)(eq - pair.p));
		value = dd_string_make(eq + 1, pair.len - name.len - 1);
		if (schema != NULL)
		{
			rule = property_rule(schema, name);
			type = rule_type_for(schema, rule, value);
		}
		txt_json_writer_key(jw, name);
		if (same(type, "array"))
		{
			size_t start = 0;
			size_t k;
			const txt_json_node item_rule = txt_json_find(schema, rule, dd_string_cstr("items"));
			txt_json_writer_array(jw);
			for (k = 0; k <= value.len; ++k)
			{
				if (k == value.len || value.p[k] == ',')
				{
					dd_string part = trim(dd_string_make(value.p + start, k - start));
					start = k + 1;
					if (part.len == 0 && k == value.len && start == 1)
					{
						continue;
					}
					const dd_string item_type = item_rule == TXT_JSON_NONE ? dd_string_cstr("string")
					                                                       : rule_type_for(schema, item_rule, part);
					if (!typed_ok(item_type, part))
					{
						dd_arena_restore(scratch, mark);
						return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("a list's item is not its type"));
					}
					write_typed(jw, item_type, part);
				}
			}
			txt_json_writer_end_array(jw);
		}
		else if (same(type, "object"))
		{
			const txt_json* check = NULL;
			dd_slice_u8 buf = json_pack_buffer(scratch, value.len * 8 + 1024);
			dd_pack pack = dd_pack_into(buf);
			if (buf.p == NULL || txt_json_parse(value, scratch, &pack, &check, NULL) != DD_OK || check == NULL ||
			    txt_json_kind_of(check, txt_json_root(check)) != TXT_JSON_OBJECT)
			{
				dd_arena_restore(scratch, mark);
				return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("an object argument is JSON"));
			}
			txt_json_writer_raw(jw, value);
		}
		else
		{
			if (!typed_ok(type, value))
			{
				char text[200];
				(void)snprintf(text, sizeof text, "%.*s is a %.*s", (int)(name.len < 60 ? name.len : 60), sp(name),
				               (int)(type.len < 20 ? type.len : 20), sp(type));
				dd_arena_restore(scratch, mark);
				return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr(text));
			}
			write_typed(jw, type, value);
		}
	}
	txt_json_writer_end_object(jw);
	st = txt_json_writer_finish(jw, json);
	dd_arena_restore(scratch, mark);
	if (st == DD_TOO_SMALL)
	{
		return dd_fail(error, DD_TOO_SMALL, dd_string_cstr("the arguments do not fit"));
	}
	return st;
}

/* ---- Keys ----------------------------------------------------------------------------------------------------- */

bool ui_agent_key_for_character(uint32_t c, uint16_t* key, bool* shift)
{
	static const char plain[] = "-=[]\\;',./`";
	static const char shifted[] = "_+{}|:\"<>?~";
	static const uint16_t keys[] = {UI_KEY_MINUS,     UI_KEY_EQUALS,    UI_KEY_LEFT_BRACKET, UI_KEY_RIGHT_BRACKET,
	                                UI_KEY_BACKSLASH, UI_KEY_SEMICOLON, UI_KEY_QUOTE,        UI_KEY_COMMA,
	                                UI_KEY_PERIOD,    UI_KEY_SLASH,     UI_KEY_GRAVE};
	static const char digits_shifted[] = ")!@#$%^&*(";
	size_t i;
	*shift = false;
	if (c >= 'a' && c <= 'z')
	{
		*key = (uint16_t)(c - 32);
		return true;
	}
	if (c >= 'A' && c <= 'Z')
	{
		*key = (uint16_t)c;
		*shift = true;
		return true;
	}
	if (c >= '0' && c <= '9')
	{
		*key = (uint16_t)c;
		return true;
	}
	switch (c)
	{
	case ' ': *key = UI_KEY_SPACE; return true;
	case '\n':
	case '\r': *key = UI_KEY_ENTER; return true;
	case '\t': *key = UI_KEY_TAB; return true;
	default: break;
	}
	for (i = 0; i < 10; ++i)
	{
		if ((uint32_t)(uint8_t)digits_shifted[i] == c)
		{
			*key = (uint16_t)('0' + i);
			*shift = true;
			return true;
		}
	}
	/* The 11 punctuation keys, the marks of each. Words such as 'shifted' here are the characters Shift makes. */
	for (i = 0; i < 11; ++i)
	{
		if ((uint32_t)(uint8_t)plain[i] == c)
		{
			*key = keys[i];
			return true;
		}
		if ((uint32_t)(uint8_t)shifted[i] == c)
		{
			*key = keys[i];
			*shift = true;
			return true;
		}
	}
	return false;
}

/* A key by its name: ui's own names (ui_key_text's), and the agent's other words for them. */
static bool key_named(dd_string name, uint16_t* key)
{
	static const struct
	{
		const char* name;
		uint16_t key;
	} aliases[] = {
		{"return", UI_KEY_ENTER},
		{"esc", UI_KEY_ESCAPE},
		{"del", UI_KEY_DELETE},
		{"ins", UI_KEY_INSERT},
		{"pageup", UI_KEY_PAGE_UP},
		{"pagedown", UI_KEY_PAGE_DOWN},
		{"page_up", UI_KEY_PAGE_UP},
		{"page_down", UI_KEY_PAGE_DOWN},
		{"pgup", UI_KEY_PAGE_UP},
		{"pgdn", UI_KEY_PAGE_DOWN},
		{"menu", UI_KEY_APPS},
		{"control", UI_KEY_CONTROL},
		{"capslock", UI_KEY_CAPS_LOCK},
		{"numlock", UI_KEY_NUM_LOCK},
		{"scrolllock", UI_KEY_SCROLL_LOCK},
		{"left_bracket", UI_KEY_LEFT_BRACKET},
		{"right_bracket", UI_KEY_RIGHT_BRACKET},
	};
	size_t i;
	if (ui_core_key_from_name(name, key))
	{
		return true;
	}
	for (i = 0; i < sizeof aliases / sizeof aliases[0]; ++i)
	{
		if (same(name, aliases[i].name))
		{
			*key = aliases[i].key;
			return true;
		}
	}
	return false;
}

bool ui_agent_parse_key_chord(dd_string chord, uint16_t* key, uint16_t* mods)
{
	dd_string rest = trim(chord);
	uint16_t m = 0;
	for (;;)
	{
		const uint8_t* plus = rest.len > 1 ? (const uint8_t*)memchr(rest.p, '+', rest.len - 1) : NULL;
		dd_string word;
		if (plus == NULL)
		{
			break;
		}
		word = trim(dd_string_make(rest.p, (size_t)(plus - rest.p)));
		if (same(word, "ctrl") || same(word, "control"))
		{
			m |= UI_MOD_CTRL;
		}
		else if (same(word, "shift"))
		{
			m |= UI_MOD_SHIFT;
		}
		else if (same(word, "alt") || same(word, "option"))
		{
			m |= UI_MOD_ALT;
		}
		else if (same(word, "cmd") || same(word, "meta") || same(word, "win") || same(word, "super"))
		{
			m |= UI_MOD_META;
		}
		else
		{
			return false;
		}
		rest = dd_string_make(plus + 1, rest.len - (size_t)(plus + 1 - rest.p));
	}
	rest = trim(rest);
	if (rest.len == 0)
	{
		return false;
	}
	if (rest.len == 1)
	{
		uint16_t k;
		bool shift;
		if (!ui_agent_key_for_character(rest.p[0], &k, &shift))
		{
			return false;
		}
		*key = k;
		*mods = (uint16_t)(*mods | m | (shift && !(rest.p[0] >= 'A' && rest.p[0] <= 'Z') ? UI_MOD_SHIFT : 0));
		return true;
	}
	if (!key_named(rest, key))
	{
		return false;
	}
	*mods = (uint16_t)(*mods | m);
	return true;
}
