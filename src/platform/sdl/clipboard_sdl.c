// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the clipboard over SDL, by MIME type. Text is SDL's own text. A list of files is the desktops' own: GNOME's
// and MATE's copied-files text, the URI list every file manager reads and KDE's mark of a cut, under the MIME types the
// system names. A picture is a PNG, read as it came or as pixels, and is written from pixels where only the pixels are
// given. HTML is text/html. An offer is built as it is set: its bytes are copied into the offer's own arena, from the
// run's allocator, which SDL frees when it lets the offer go, so what SDL asks for is handed back as it was made. What
// is read is a packed result where the caller's pack says, or the caller's own pixels. It is fenced: it calls the
// system.

#include "services_sdl.h"

#include <string.h>

/* ---- Bytes and paths --------------------------------------------------------------------------------------------- */

bool sdl_path_from_native(dd_string path, dd_string* out)
{
	if (path.p == NULL || path.len == 0)
	{
		return false;
	}
	while (path.len > 1 && path.p[path.len - 1] == '/')
	{
		path.len -= 1;
	}
	if (path.p[0] != '/')
	{
		return false;
	}
	for (size_t i = 0; i < path.len; ++i)
	{
		if (path.p[i] == 0 || path.p[i] == '\\')
		{
			return false;
		}
		if (path.p[i] == '/' && i + 1 < path.len && path.p[i + 1] == '/')
		{
			return false;
		}
	}
	*out = path;
	return true;
}

/* A copy of bytes in arena. The pointer is null only where the arena refuses it. */
static dd_view_u8 arena_copy(dd_arena* arena, const dd_view_u8 bytes)
{
	dd_view_u8 copy = {NULL, 0};
	uint8_t* const p = (uint8_t*)dd_arena_alloc_uninit(arena, bytes.len != 0 ? bytes.len : 1, 1);
	if (p == NULL)
	{
		return copy;
	}
	if (bytes.len != 0)
	{
		memcpy(p, bytes.p, bytes.len);
	}
	copy.p = p;
	copy.len = bytes.len;
	return copy;
}

/* The bytes SDL holds for a MIME type, copied into arena: empty where it holds none. */
static dd_status read_type(dd_arena* arena, const char* mime, dd_view_u8* out)
{
	out->p = NULL;
	out->len = 0;
	if (!SDL_HasClipboardData(mime))
	{
		return DD_OK;
	}

	size_t size = 0;
	void* const data = SDL_GetClipboardData(mime, &size);
	if (data == NULL)
	{
		return DD_OK;
	}

	const dd_view_u8 held = {(const uint8_t*)data, size};
	const dd_view_u8 copy = arena_copy(arena, held);
	SDL_free(data);
	if (copy.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	*out = copy;
	return DD_OK;
}

/* The length of the PNG file at the start of bytes, through its IEND chunk; zero where the bytes are not a PNG
   file's. */
static size_t png_file_size(const dd_view_u8 bytes)
{
	static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
	if (bytes.len < sizeof signature || memcmp(bytes.p, signature, sizeof signature) != 0)
	{
		return 0;
	}

	size_t at = sizeof signature;
	while (bytes.len - at >= 12)
	{
		const uint8_t* const chunk = bytes.p + at;
		const uint32_t length = ((uint32_t)chunk[0] << 24) | ((uint32_t)chunk[1] << 16) | ((uint32_t)chunk[2] << 8) |
		                        chunk[3];
		if (length > bytes.len - at - 12)
		{
			return 0;
		}
		const bool is_end = memcmp(chunk + 4, "IEND", 4) == 0;
		at += 12 + (size_t)length;
		if (is_end)
		{
			return at;
		}
	}
	return 0;
}

/* ---- Files as the desktops write them ---------------------------------------------------------------------------- */

static int hex_digit(const uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

static bool starts_with_folded(const dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	if (text.len < n)
	{
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		uint8_t c = text.p[i];
		if (c >= 'A' && c <= 'Z')
		{
			c = (uint8_t)(c - 'A' + 'a');
		}
		if (c != (uint8_t)prefix[i])
		{
			return false;
		}
	}
	return true;
}

/* The absolute path that a file: URI names, its escapes decoded into arena. False for another scheme or host, an escape
   that is not two hex digits or is a NUL, and a path that is not canonical. */
static bool path_from_uri(dd_arena* arena, dd_string uri, dd_string* out)
{
	if (uri.p == NULL || !starts_with_folded(uri, "file:"))
	{
		return false;
	}
	dd_string rest = {uri.p + 5, uri.len - 5};
	if (rest.len >= 2 && rest.p[0] == '/' && rest.p[1] == '/')
	{
		rest.p += 2;
		rest.len -= 2;
		size_t slash = 0;
		while (slash < rest.len && rest.p[slash] != '/')
		{
			++slash;
		}
		if (slash == rest.len)
		{
			return false;
		}
		const dd_string host = {rest.p, slash};
		if (host.len != 0 && !(host.len == 9 && starts_with_folded(host, "localhost")))
		{
			return false;
		}
		rest.p += slash;
		rest.len -= slash;
	}
	if (rest.len == 0 || rest.p[0] != '/')
	{
		return false;
	}

	uint8_t* const decoded = (uint8_t*)dd_arena_alloc_uninit(arena, rest.len, 1);
	if (decoded == NULL)
	{
		return false;
	}
	size_t n = 0;
	for (size_t i = 0; i < rest.len; ++i)
	{
		const uint8_t c = rest.p[i];
		if (c == 0)
		{
			return false;
		}
		if (c != '%')
		{
			decoded[n++] = c;
			continue;
		}
		if (i + 2 >= rest.len)
		{
			return false;
		}
		const int high = hex_digit(rest.p[i + 1]);
		const int low = hex_digit(rest.p[i + 2]);
		if (high < 0 || low < 0)
		{
			return false;
		}
		const uint8_t byte = (uint8_t)(high << 4 | low);
		if (byte == 0)
		{
			return false;
		}
		decoded[n++] = byte;
		i += 2;
	}

	return sdl_path_from_native(dd_string_make(decoded, n), out);
}

/* The non-blank lines of a text: ended by CR, LF or CRLF, and trimmed of the blanks around them. */
typedef struct line_cursor
{
	dd_string text;
	size_t at;
} line_cursor;

static bool next_line(line_cursor* cursor, dd_string* line)
{
	while (cursor->at < cursor->text.len)
	{
		const size_t start = cursor->at;
		size_t end = start;
		while (end < cursor->text.len && cursor->text.p[end] != '\r' && cursor->text.p[end] != '\n')
		{
			++end;
		}
		cursor->at = end < cursor->text.len ? end + 1 : end;

		size_t a = start;
		size_t b = end;
		while (a < b && (cursor->text.p[a] == ' ' || cursor->text.p[a] == '\t'))
		{
			++a;
		}
		while (b > a && (cursor->text.p[b - 1] == ' ' || cursor->text.p[b - 1] == '\t'))
		{
			--b;
		}
		if (b > a)
		{
			*line = dd_string_make(cursor->text.p + a, b - a);
			return true;
		}
	}
	return false;
}

static size_t count_lines(const dd_string text)
{
	line_cursor cursor = {text, 0};
	dd_string line;
	size_t n = 0;
	while (next_line(&cursor, &line))
	{
		++n;
	}
	return n;
}

static dd_string as_text(const dd_view_u8 bytes)
{
	dd_string text;
	text.p = bytes.p;
	text.len = bytes.len;
	return text;
}

/* The paths a text of URIs names, in arena. A first line of copy or cut is passed over where the text is a copied-files
   one. */
static dd_status parse_paths(dd_arena* arena, const dd_string text, bool copied, dd_view_string* paths, bool* cut)
{
	const size_t lines = count_lines(text);
	dd_string* const list = (dd_string*)dd_arena_array(arena, lines != 0 ? lines : 1, sizeof(dd_string),
	                                                   _Alignof(dd_string));
	if (list == NULL)
	{
		return DD_NO_MEMORY;
	}

	size_t n = 0;
	line_cursor cursor = {text, 0};
	dd_string line;
	bool first = true;
	*cut = false;
	while (next_line(&cursor, &line))
	{
		if (copied && first)
		{
			first = false;
			if (dd_string_eq(line, dd_string_cstr("copy")))
			{
				continue;
			}
			if (dd_string_eq(line, dd_string_cstr("cut")))
			{
				*cut = true;
				continue;
			}
		}
		dd_string path;
		if (path_from_uri(arena, line, &path))
		{
			list[n++] = path;
		}
	}

	paths->p = list;
	paths->len = n;
	return DD_OK;
}

/* The files of the clipboard: the copied-files text of GNOME or MATE where it names any, else the URI list, which is
   cut where KDE's mark says so. */
static dd_status clipboard_files(dd_arena* arena, dd_view_string* paths, bool* cut)
{
	size_t count = 0;
	const char* const* const names = sdl_os_copied_file_formats(&count);
	dd_view_u8 gnome = {NULL, 0};
	dd_view_u8 mate = {NULL, 0};
	dd_view_u8 uri = {NULL, 0};
	dd_view_u8 kde = {NULL, 0};
	for (size_t i = 0; i < count; ++i)
	{
		dd_view_u8 held = {NULL, 0};
		const dd_status s = read_type(arena, names[i], &held);
		if (s != DD_OK)
		{
			return s;
		}
		if (strcmp(names[i], "x-special/gnome-copied-files") == 0)
		{
			gnome = held;
		}
		else if (strcmp(names[i], "x-special/mate-copied-files") == 0)
		{
			mate = held;
		}
		else if (strcmp(names[i], "text/uri-list") == 0)
		{
			uri = held;
		}
		else if (strcmp(names[i], "application/x-kde-cutselection") == 0)
		{
			kde = held;
		}
	}

	bool named_cut = false;
	dd_status s = parse_paths(arena, as_text(gnome), true, paths, &named_cut);
	if (s != DD_OK)
	{
		return s;
	}
	if (paths->len == 0)
	{
		s = parse_paths(arena, as_text(mate), true, paths, &named_cut);
		if (s != DD_OK)
		{
			return s;
		}
	}
	if (paths->len != 0)
	{
		*cut = named_cut;
		return DD_OK;
	}

	s = parse_paths(arena, as_text(uri), false, paths, &named_cut);
	if (s != DD_OK)
	{
		return s;
	}
	*cut = paths->len != 0 && kde.len != 0 && kde.p[0] == '1';
	return DD_OK;
}

/* ---- Building what is offered ------------------------------------------------------------------------------------ */

typedef enum text_kind
{
	TEXT_URI_LIST = 1, /* each path as a file: URI on a line of its own, ended CRLF: text/uri-list */
	TEXT_COPIED,       /* copy or cut, then a file: URI for each path: GNOME's and MATE's copied-files text */
	TEXT_PATH_TEXT     /* the paths one to a line, as a text field takes them */
} text_kind;

/* Writes into a text being built, within its room; with no room it only counts what it would write. */
typedef struct text_sink
{
	dd_slice_u8 room;
	size_t len;
} text_sink;

static void sink_bytes(text_sink* sink, const dd_string data)
{
	if (sink->room.p != NULL && data.len != 0)
	{
		LD_CHECK(sink->len <= sink->room.len && data.len <= sink->room.len - sink->len);
		memcpy(sink->room.p + sink->len, data.p, data.len);
	}
	sink->len += data.len;
}

static bool is_absolute(const dd_string path)
{
	return path.len != 0 && path.p[0] == '/';
}

static bool is_uri_plain(const uint8_t c)
{
	if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
	{
		return true;
	}
	return c != 0 && strchr("-._~!$&'()*+,;=:@/", c) != NULL;
}

static void sink_uri(text_sink* sink, const dd_string path)
{
	static const char digits[] = "0123456789ABCDEF";
	sink_bytes(sink, dd_string_cstr("file://"));
	for (size_t i = 0; i < path.len; ++i)
	{
		const uint8_t c = path.p[i];
		if (is_uri_plain(c))
		{
			sink_bytes(sink, dd_string_make(&c, 1));
			continue;
		}
		const uint8_t escaped[3] = {'%', (uint8_t)digits[c >> 4], (uint8_t)digits[c & 0x0F]};
		sink_bytes(sink, dd_string_make(escaped, sizeof escaped));
	}
}

static void put_text(text_sink* sink, const text_kind kind, const bool cut, const dd_view_string paths)
{
	if (kind == TEXT_COPIED)
	{
		sink_bytes(sink, dd_string_cstr(cut ? "cut" : "copy"));
	}
	bool first = true;
	for (size_t i = 0; i < paths.len; ++i)
	{
		const dd_string path = paths.p[i];
		if (!is_absolute(path))
		{
			continue;
		}
		switch (kind)
		{
		case TEXT_URI_LIST:
			sink_uri(sink, path);
			sink_bytes(sink, dd_string_cstr("\r\n"));
			break;
		case TEXT_COPIED:
			sink_bytes(sink, dd_string_cstr("\n"));
			sink_uri(sink, path);
			break;
		case TEXT_PATH_TEXT:
			if (!first)
			{
				sink_bytes(sink, dd_string_cstr("\n"));
			}
			sink_bytes(sink, path);
			break;
		}
		first = false;
	}
}

/* The text of the kind, in arena: sized by a count, then written. Its pointer is null only where the arena refuses
   it. */
static dd_view_u8 make_text(dd_arena* arena, const text_kind kind, const bool cut, const dd_view_string paths)
{
	text_sink count = {{NULL, 0}, 0};
	put_text(&count, kind, cut, paths);

	dd_view_u8 text = {NULL, 0};
	const size_t room = count.len != 0 ? count.len : 1;
	uint8_t* const p = (uint8_t*)dd_arena_alloc_uninit(arena, room, 1);
	if (p == NULL)
	{
		return text;
	}

	text_sink written = {dd_slice_u8_make(p, room), 0};
	put_text(&written, kind, cut, paths);
	text.p = p;
	text.len = written.len;
	return text;
}

/* ---- Offers ------------------------------------------------------------------------------------------------------ */

enum
{
	CLIP_OFFER_MAX = 16 /* the types one offer to the clipboard names */
};

typedef struct clip_entry
{
	const char* mime;
	dd_view_u8 bytes;
} clip_entry;

typedef struct clip_offer
{
	dd_allocator alloc; /* the run's, which the offer and its arena came from: SDL lets it go while the run goes */
	dd_arena arena;
	size_t count;
	clip_entry entries[CLIP_OFFER_MAX];
} clip_offer;

/* Adds an entry whose bytes are already in the offer's arena. */
static dd_status offer_push(clip_offer* offer, const char* mime, const dd_view_u8 bytes)
{
	if (offer->count >= CLIP_OFFER_MAX)
	{
		return DD_LIMIT;
	}
	if (bytes.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	offer->entries[offer->count].mime = mime;
	offer->entries[offer->count].bytes = bytes;
	++offer->count;
	return DD_OK;
}

/* Adds an entry whose bytes are copied into the offer's arena. */
static dd_status offer_add(clip_offer* offer, const char* mime, const dd_view_u8 bytes)
{
	return offer_push(offer, mime, arena_copy(&offer->arena, bytes));
}

static void log_clipboard(const char* message)
{
	sdl_log("clipboard", message);
}

static dd_status offer_build(clip_offer* offer, const pf_clip_data* data)
{
	dd_status s = DD_OK;

	/* Text: the text given, else the paths as text where files are given. */
	bool files = false;
	for (size_t i = 0; i < data->files.len && !files; ++i)
	{
		files = is_absolute(data->files.p[i]);
	}
	dd_view_u8 text = {NULL, 0};
	if (data->text.len != 0)
	{
		text = arena_copy(&offer->arena, dd_string_bytes(data->text));
	}
	else if (files)
	{
		text = make_text(&offer->arena, TEXT_PATH_TEXT, false, data->files);
	}
	if ((data->text.len != 0 || files) && text.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (text.len != 0)
	{
		s = offer_push(offer, "text/plain;charset=utf-8", text);
		if (s == DD_OK)
		{
			s = offer_push(offer, "text/plain", text);
		}
		if (s == DD_OK)
		{
			s = offer_push(offer, "UTF8_STRING", text);
		}
		if (s != DD_OK)
		{
			return s;
		}
	}

	/* Files: each format the system names, in its own words. */
	if (files)
	{
		size_t count = 0;
		const char* const* const names = sdl_os_copied_file_formats(&count);
		for (size_t i = 0; i < count; ++i)
		{
			dd_view_u8 bytes = {NULL, 0};
			if (strcmp(names[i], "x-special/gnome-copied-files") == 0 ||
			    strcmp(names[i], "x-special/mate-copied-files") == 0)
			{
				bytes = make_text(&offer->arena, TEXT_COPIED, data->move, data->files);
			}
			else if (strcmp(names[i], "text/uri-list") == 0)
			{
				bytes = make_text(&offer->arena, TEXT_URI_LIST, false, data->files);
			}
			else if (strcmp(names[i], "application/x-kde-cutselection") == 0)
			{
				bytes = arena_copy(&offer->arena, (dd_view_u8){(const uint8_t*)(data->move ? "1" : "0"), 1});
			}
			else
			{
				continue;
			}
			if (bytes.p == NULL)
			{
				return DD_NO_MEMORY;
			}
			if (bytes.len != 0)
			{
				s = offer_push(offer, names[i], bytes);
				if (s != DD_OK)
				{
					return s;
				}
			}
		}
	}

	/* A picture: its PNG as it is given, else written from its pixels, which the system may be unable to write. */
	if (data->png.len != 0)
	{
		s = offer_add(offer, "image/png", data->png);
	}
	else if (data->image.pixels != NULL)
	{
		dd_view_u8 png = {NULL, 0};
		if (sdl_encode_png(&data->image, &offer->arena, &png) == DD_OK)
		{
			s = offer_push(offer, "image/png", png);
		}
		else
		{
			log_clipboard("A picture could not be written as a PNG, so it is not put on the clipboard");
		}
	}
	if (s != DD_OK)
	{
		return s;
	}

	if (data->html.len != 0)
	{
		s = offer_add(offer, "text/html", dd_string_bytes(data->html));
	}
	return s;
}

static const void* SDLCALL offer_data(void* userdata, const char* mime_type, size_t* size)
{
	const clip_offer* const offer = (const clip_offer*)userdata;
	*size = 0;
	if (mime_type == NULL)
	{
		return NULL;
	}
	for (size_t i = 0; i < offer->count; ++i)
	{
		if (strcmp(offer->entries[i].mime, mime_type) != 0)
		{
			continue;
		}
		*size = offer->entries[i].bytes.len;
		return offer->entries[i].bytes.p;
	}
	return NULL;
}

static void SDLCALL offer_cleanup(void* userdata)
{
	clip_offer* const offer = (clip_offer*)userdata;
	dd_arena_free(&offer->arena);
	const dd_allocator alloc = offer->alloc;
	dd_free(&alloc, offer, sizeof *offer);
}

/* ---- What the clipboard holds ------------------------------------------------------------------------------------ */

uint32_t pf_clipboard_formats(void)
{
	if (!sdl.video)
	{
		return 0;
	}
	uint32_t bits = 0;
	if (SDL_HasClipboardText())
	{
		bits |= PF_CLIP_TEXT;
	}

	size_t count = 0;
	const char* const* const names = sdl_os_copied_file_formats(&count);
	for (size_t i = 0; i < count; ++i)
	{
		if (SDL_HasClipboardData(names[i]))
		{
			bits |= PF_CLIP_FILES;
		}
	}
	if (SDL_HasClipboardData("image/png"))
	{
		bits |= PF_CLIP_PNG | PF_CLIP_IMAGE;
	}
	else if (SDL_HasClipboardData("image/bmp"))
	{
		bits |= PF_CLIP_IMAGE;
	}
	if (SDL_HasClipboardData("text/html"))
	{
		bits |= PF_CLIP_HTML;
	}
	return bits;
}

dd_status pf_clipboard_text(dd_pack* pack, const pf_text_block** out)
{
	if (!sdl.video || !SDL_HasClipboardText())
	{
		return DD_NOT_FOUND;
	}
	char* const text = SDL_GetClipboardText();
	if (text == NULL)
	{
		return DD_IO;
	}
	dd_string held;
	held.p = (const uint8_t*)text;
	held.len = strlen(text);
	dd_status status = held.len == 0 ? DD_NOT_FOUND : pf_text_pack(held, pack, out);
	SDL_free(text);
	return status;
}

dd_status pf_clipboard_set(const pf_clip_data* data)
{
	if (data == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!sdl.video)
	{
		return DD_NOT_FOUND;
	}

	const bool pictured = data->png.len != 0 || data->image.pixels != NULL;
	if (data->files.len == 0 && !pictured && data->html.len == 0)
	{
		/* Text alone is SDL's own text, which every video driver keeps; an empty one leaves the clipboard empty. */
		dd_arena arena;
		sdl_arena(&arena, 4096);
		const dd_string text = dd_arena_string(&arena, data->text);
		if (text.p == NULL && data->text.len != 0)
		{
			dd_arena_free(&arena);
			return DD_NO_MEMORY;
		}
		const bool put = SDL_SetClipboardText(text.p != NULL ? (const char*)text.p : "");
		dd_arena_free(&arena);
		return put ? DD_OK : DD_IO;
	}

	const dd_allocator* alloc = pf_core_alloc();
	if (alloc == NULL)
	{
		return DD_NOT_FOUND;
	}
	clip_offer* const offer = (clip_offer*)dd_alloc(alloc, sizeof *offer);
	if (offer == NULL)
	{
		return DD_NO_MEMORY;
	}
	memset(offer, 0, sizeof *offer);
	offer->alloc = *alloc;
	dd_arena_init_growable(&offer->arena, &offer->alloc, 64 * 1024);
	const dd_status built = offer_build(offer, data);
	if (built != DD_OK || offer->count == 0)
	{
		dd_arena_free(&offer->arena);
		dd_free(alloc, offer, sizeof *offer);
		if (built == DD_OK)
		{
			log_clipboard("There was nothing to put on the clipboard: its files are not absolute");
		}
		return built != DD_OK ? built : DD_INVALID_ARGUMENT;
	}

	const char* mimes[CLIP_OFFER_MAX];
	for (size_t i = 0; i < offer->count; ++i)
	{
		mimes[i] = offer->entries[i].mime;
	}
	/* Where SDL refuses the offer it still holds it, and frees it through offer_cleanup when it lets it go. */
	if (!SDL_SetClipboardData(offer_data, offer_cleanup, offer, mimes, offer->count))
	{
		log_clipboard("SDL could not set the clipboard");
		return DD_IO;
	}
	return DD_OK;
}

dd_status pf_clipboard_clear(void)
{
	if (!sdl.video)
	{
		return DD_NOT_FOUND;
	}
	return SDL_ClearClipboardData() ? DD_OK : DD_IO;
}

dd_status pf_clipboard_files(dd_pack* pack, const pf_paths_block** out)
{
	if (pack == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!sdl.video)
	{
		return DD_NOT_FOUND;
	}

	dd_arena arena;
	sdl_arena(&arena, 4096);
	dd_view_string paths = {NULL, 0};
	bool cut = false;
	dd_status s = clipboard_files(&arena, &paths, &cut);
	if (s == DD_OK && paths.len == 0)
	{
		s = DD_NOT_FOUND;
	}
	if (s == DD_OK)
	{
		s = pf_paths_pack(paths, PF_PATHS_FILES, cut ? (uint32_t)PF_PATHS_MOVE : 0u, 0,
		                  cut ? (uint32_t)PF_DROP_MOVE : (uint32_t)PF_DROP_COPY, pack, out);
	}
	dd_arena_free(&arena);
	return s;
}

/* The PNG the clipboard holds, through its IEND chunk, in arena. */
static dd_status clipboard_png(dd_arena* arena, dd_view_u8* out)
{
	dd_view_u8 held = {NULL, 0};
	const dd_status s = read_type(arena, "image/png", &held);
	if (s != DD_OK)
	{
		return s;
	}
	if (held.len == 0)
	{
		return DD_NOT_FOUND;
	}
	const size_t length = png_file_size(held);
	if (length == 0)
	{
		log_clipboard("The picture on the clipboard is not a PNG file");
		return DD_NOT_FOUND;
	}
	out->p = held.p;
	out->len = length;
	return DD_OK;
}

dd_status pf_clipboard_png(dd_pack* pack, const pf_bytes_block** out)
{
	if (pack == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!sdl.video)
	{
		return DD_NOT_FOUND;
	}
	dd_arena arena;
	sdl_arena(&arena, 64 * 1024);
	dd_view_u8 bytes = {NULL, 0};
	dd_status s = clipboard_png(&arena, &bytes);
	if (s == DD_OK)
	{
		s = pf_bytes_pack(bytes, pack, out);
	}
	dd_arena_free(&arena);
	return s;
}

/* The picture the clipboard holds, decoded by SDL into a BGRA surface of its own: a PNG before a bitmap, as the
   clipboard's own rule has it, and a bitmap opaque. Null where it holds none that reads. */
static SDL_Surface* clipboard_picture(bool* opaque)
{
	*opaque = false;
	dd_arena arena;
	sdl_arena(&arena, 64 * 1024);
	dd_view_u8 png = {NULL, 0};
	dd_view_u8 bmp = {NULL, 0};
	SDL_Surface* decoded = NULL;
	if (read_type(&arena, "image/png", &png) == DD_OK && png.len != 0)
	{
		const size_t length = png_file_size(png);
		if (length == 0)
		{
			log_clipboard("The picture on the clipboard is not a PNG file");
		}
		SDL_IOStream* const io = length != 0 ? SDL_IOFromConstMem(png.p, length) : NULL;
		decoded = io != NULL ? SDL_LoadPNG_IO(io, true) : NULL;
	}
	else if (read_type(&arena, "image/bmp", &bmp) == DD_OK && bmp.len != 0)
	{
		if (bmp.len < 2 || memcmp(bmp.p, "BM", 2) != 0)
		{
			log_clipboard("The picture on the clipboard is not a BMP file");
		}
		else
		{
			SDL_IOStream* const io = SDL_IOFromConstMem(bmp.p, bmp.len);
			decoded = io != NULL ? SDL_LoadBMP_IO(io, true) : NULL;
			*opaque = true; /* a bitmap carries no alpha, so it is opaque however its fourth byte reads */
		}
	}
	dd_arena_free(&arena);
	if (decoded == NULL)
	{
		return NULL;
	}
	SDL_Surface* const bgra = SDL_ConvertSurface(decoded, SDL_PIXELFORMAT_BGRA32);
	SDL_DestroySurface(decoded);
	return bgra;
}

static uint32_t read_be32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t read_le16(const uint8_t* p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool png_header_size(const dd_view_u8 bytes, ld_size* out)
{
	if (bytes.len < 33 || png_file_size(bytes) == 0)
	{
		return false;
	}
	if (read_be32(bytes.p + 8) != 13u || memcmp(bytes.p + 12, "IHDR", 4) != 0)
	{
		return false;
	}
	const uint32_t width = read_be32(bytes.p + 16);
	const uint32_t height = read_be32(bytes.p + 20);
	if (width == 0 || height == 0 || width > INT32_MAX || height > INT32_MAX)
	{
		return false;
	}
	out->width = (int32_t)width;
	out->height = (int32_t)height;
	return true;
}

static bool bmp_header_size(const dd_view_u8 bytes, ld_size* out)
{
	if (bytes.len < 26 || memcmp(bytes.p, "BM", 2) != 0)
	{
		return false;
	}
	const uint32_t info_size = read_le32(bytes.p + 14);
	int64_t width = 0;
	int64_t height = 0;
	uint16_t depth = 0;
	uint32_t compression = 0;
	if (info_size == 12)
	{
		width = read_le16(bytes.p + 18);
		height = read_le16(bytes.p + 20);
		depth = read_le16(bytes.p + 24);
	}
	else if (info_size >= 40 && bytes.len >= 34)
	{
		width = (int32_t)read_le32(bytes.p + 18);
		height = (int32_t)read_le32(bytes.p + 22);
		depth = read_le16(bytes.p + 28);
		compression = read_le32(bytes.p + 30);
	}
	else
	{
		return false;
	}
	if (height < 0)
	{
		height = -height;
	}
	const bool is_depth = depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16 || depth == 24 ||
	                      depth == 32;
	const bool is_compression = compression <= 3u;
	if (width <= 0 || height <= 0 || width > INT32_MAX || height > INT32_MAX || !is_depth || !is_compression)
	{
		return false;
	}
	out->width = (int32_t)width;
	out->height = (int32_t)height;
	return true;
}

dd_status pf_clipboard_image_size(ld_size* out)
{
	if (out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(out, 0, sizeof *out);
	if (!sdl.video)
	{
		return DD_NOT_FOUND;
	}
	if (SDL_HasClipboardData("image/png"))
	{
		size_t size = 0;
		void* const data = SDL_GetClipboardData("image/png", &size);
		if (data != NULL && size != 0)
		{
			const bool ok = png_header_size(dd_view_u8_make((const uint8_t*)data, size), out);
			SDL_free(data);
			if (!ok)
			{
				log_clipboard("The picture on the clipboard is not a PNG file");
			}
			return ok ? DD_OK : DD_NOT_FOUND;
		}
		SDL_free(data);
	}
	if (SDL_HasClipboardData("image/bmp"))
	{
		size_t size = 0;
		void* const data = SDL_GetClipboardData("image/bmp", &size);
		if (data != NULL && size != 0)
		{
			const bool ok = bmp_header_size(dd_view_u8_make((const uint8_t*)data, size), out);
			SDL_free(data);
			if (!ok)
			{
				log_clipboard("The picture on the clipboard is not a BMP file");
			}
			return ok ? DD_OK : DD_NOT_FOUND;
		}
		SDL_free(data);
	}
	return DD_NOT_FOUND;
}

dd_status pf_clipboard_image(dd_image_slice out)
{
	if (out.format != DD_PIXEL_BGRA8 || out.pixels == NULL || out.stride < (ptrdiff_t)out.width * 4)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!sdl.video)
	{
		return DD_NOT_FOUND;
	}
	bool opaque = false;
	SDL_Surface* const picture = clipboard_picture(&opaque);
	if (picture == NULL)
	{
		return DD_NOT_FOUND;
	}
	dd_status s = DD_OK;
	if (picture->w != out.width || picture->h != out.height)
	{
		s = DD_CHANGED;
	}
	else
	{
		for (int32_t y = 0; y < picture->h; ++y)
		{
			uint8_t* const row = out.pixels + (ptrdiff_t)y * out.stride;
			memcpy(row, (const uint8_t*)picture->pixels + (ptrdiff_t)y * picture->pitch, (size_t)picture->w * 4);
			if (opaque)
			{
				for (int32_t x = 0; x < picture->w; ++x)
				{
					row[(size_t)x * 4 + 3] = 0xFF;
				}
			}
		}
	}
	SDL_DestroySurface(picture);
	return s;
}

dd_status pf_clipboard_html(dd_pack* pack, const pf_text_block** out)
{
	if (pack == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!sdl.video)
	{
		return DD_NOT_FOUND;
	}
	dd_arena arena;
	sdl_arena(&arena, 4096);
	dd_view_u8 held = {NULL, 0};
	dd_status s = read_type(&arena, "text/html", &held);
	if (s == DD_OK && held.len == 0)
	{
		s = DD_NOT_FOUND;
	}
	if (s == DD_OK)
	{
		s = pf_text_pack(dd_string_of_bytes(held), pack, out);
	}
	dd_arena_free(&arena);
	return s;
}
/* ---- Capabilities and the change another program makes ----------------------------------------------------------- */

/* A pixel written as a PNG and read back: SDL built without its image code fails one or the other. Probed once. */
bool sdl_png_available(void)
{
	static int known;
	static bool available;
	if (!known)
	{
		static const uint8_t pixel[4] = {0x10, 0x20, 0x30, 0xFF};
		dd_image_view view;
		memset(&view, 0, sizeof view);
		view.pixels = pixel;
		view.stride = (ptrdiff_t)sizeof pixel;
		view.width = 1;
		view.height = 1;
		view.format = DD_PIXEL_BGRA8;

		uint8_t storage[4096];
		dd_arena arena;
		dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
		dd_view_u8 png = {NULL, 0};
		bool ok = sdl_encode_png(&view, &arena, &png) == DD_OK && png.len != 0;
		if (ok)
		{
			SDL_IOStream* const io = SDL_IOFromConstMem(png.p, png.len);
			SDL_Surface* const decoded = io != NULL ? SDL_LoadPNG_IO(io, true) : NULL;
			ok = decoded != NULL;
			SDL_DestroySurface(decoded);
		}
		dd_arena_free(&arena);
		available = ok;
		known = 1;
	}
	return available;
}

uint32_t sdl_clipboard_caps(void)
{
	uint32_t caps = PF_CAP_CLIPBOARD_FILES | PF_CAP_CLIPBOARD_HTML;
	if (sdl_png_available())
	{
		caps |= PF_CAP_CLIPBOARD_IMAGES;
	}
	return caps;
}

void sdl_clipboard_begin(void)
{
}

void sdl_clipboard_end(void)
{
}

/* SDL says the clipboard changed - and whether this application did it, which is no one's news. */
bool sdl_clipboard_event(const SDL_Event* event)
{
	if (event->type != SDL_EVENT_CLIPBOARD_UPDATE)
	{
		return false;
	}
	if (!event->clipboard.owner)
	{
		sdl_report_system(PF_SYS_CLIPBOARD_CHANGED);
	}
	return true;
}
