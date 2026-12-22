// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the image service over SDL, answering as the Windows backend's WIC decoding answers: PNG and BMP through
// SDL3, JPEG through the system's libjpeg-turbo - loaded at run time, or linked where the build names a static one -
// and, on macOS, JPEG through ImageIO (image_macos.m). Each picture is a top-down BGRA8 surface of straight alpha,
// under the same limits, reductions and EXIF orientation as WIC. A format no decoder here has is one WIC answers as it
// answers a codec it lacks. Compound-document previews are Windows'. A surface is encoded as PNG through SDL3
// (sdl_png.c). It is fenced: it calls the system.

/* dlopen's flags and the POSIX names are the system's, hidden under -std=c17 unless asked, as sdl's Linux file asks. */
#if defined(__APPLE__)
#if !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#else
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#endif

#if defined(LIBDESKTOP_STATIC_JPEG) || !defined(__APPLE__)
#define IMAGE_LIBJPEG 1
#else
#define IMAGE_LIBJPEG 0
#endif

#include "pf_image_internal.h"
#include "sdl_internal.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/sync.h"

#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#if IMAGE_LIBJPEG
/* jpeglib.h needs FILE and size_t declared before it. */
#include <jpeglib.h>
#if !defined(LIBDESKTOP_STATIC_JPEG)
#include <dlfcn.h>
#endif
#endif

#if !IMAGE_LIBJPEG
bool macos_jpeg_available(void);
bool macos_jpeg_probe(dd_view_u8 bytes, uint32_t* width, uint32_t* height, uint16_t* orientation);
dd_status macos_jpeg_probe_file(dd_string path, uint32_t* width, uint32_t* height, uint16_t* orientation);
dd_status macos_jpeg_decode(dd_view_u8 bytes, ld_size target, dd_arena* scratch, dd_image_slice* out,
                            const char** error);
#endif

enum
{
	IMAGE_CHUNK = 8192 /* what a file is read by for libjpeg; with libjpeg's own state, inside a frame's 16 KB */
};

typedef enum image_kind
{
	IMAGE_KIND_UNKNOWN,
	IMAGE_KIND_PNG,
	IMAGE_KIND_JPEG,
	IMAGE_KIND_BMP
} image_kind;

/* What a picture's container says of it before a pixel is decoded. */
typedef struct image_header
{
	image_kind kind;
	uint32_t width;
	uint32_t height;
	uint16_t orientation;
} image_header;

static const pf_image_texts sdl_texts = {
	DD_STR("No decoder for the image is available."),
	DD_STR("The image data could not be decoded."),
	DD_STR("The image exceeds the configured source or decoded-memory limit."),
	DD_STR("The image file could not be read."),
	DD_STR("Image decoding was cancelled."),
};

static const char* name_of(image_kind kind)
{
	switch (kind)
	{
	case IMAGE_KIND_PNG: return "PNG";
	case IMAGE_KIND_JPEG: return "JPEG";
	case IMAGE_KIND_BMP: return "BMP";
	case IMAGE_KIND_UNKNOWN: return "image";
	}
	return "image";
}

/* Whether the bytes hold the signature at offset: a C string, its terminator not among them. */
static bool has_at(dd_view_u8 bytes, size_t offset, const char* signature)
{
	const size_t n = strlen(signature);
	return bytes.len >= offset && bytes.len - offset >= n && memcmp(bytes.p + offset, signature, n) == 0;
}

static uint16_t read_u16(const uint8_t* p, bool little)
{
	return (uint16_t)(little ? p[0] | p[1] << 8 : p[0] << 8 | p[1]);
}

static uint32_t read_u32(const uint8_t* p, bool little)
{
	const uint32_t b0 = p[0];
	const uint32_t b1 = p[1];
	const uint32_t b2 = p[2];
	const uint32_t b3 = p[3];
	return little ? b0 | b1 << 8 | b2 << 16 | b3 << 24 : b0 << 24 | b1 << 16 | b2 << 8 | b3;
}

static image_kind kind_of(dd_view_u8 bytes)
{
	if (has_at(bytes, 0, "\x89PNG\r\n\x1a\n"))
	{
		return IMAGE_KIND_PNG;
	}
	if (has_at(bytes, 0, "\xff\xd8\xff"))
	{
		return IMAGE_KIND_JPEG;
	}
	if (has_at(bytes, 0, "BM"))
	{
		return IMAGE_KIND_BMP;
	}
	return IMAGE_KIND_UNKNOWN;
}

/* The size IHDR gives, the chunk a PNG must have first. */
static bool png_header(dd_view_u8 bytes, image_header* out)
{
	if (bytes.len < 33 || read_u32(bytes.p + 8, false) != 13 || !has_at(bytes, 12, "IHDR"))
	{
		return false;
	}
	const uint32_t width = read_u32(bytes.p + 16, false);
	const uint32_t height = read_u32(bytes.p + 20, false);
	if (width == 0 || height == 0 || width > INT32_MAX || height > INT32_MAX)
	{
		return false;
	}
	out->kind = IMAGE_KIND_PNG;
	out->width = width;
	out->height = height;
	out->orientation = 1;
	return true;
}

/* The size the info header gives, for the headers, depths and compressions SDL decodes. */
static bool bmp_header(dd_view_u8 bytes, image_header* out)
{
	enum
	{
		BMP_UNCOMPRESSED = 0,
		BMP_RLE8 = 1,
		BMP_RLE4 = 2,
		BMP_BITFIELDS = 3
	};
	if (bytes.len < 26)
	{
		return false;
	}

	const uint32_t info_size = read_u32(bytes.p + 14, true);
	int64_t width = 0;
	int64_t height = 0;
	uint16_t depth = 0;
	uint32_t compression = BMP_UNCOMPRESSED;

	if (info_size == 12)
	{
		width = read_u16(bytes.p + 18, true);
		height = read_u16(bytes.p + 20, true);
		depth = read_u16(bytes.p + 24, true);
	}
	else if (info_size >= 40 && bytes.len >= 34)
	{
		width = (int32_t)read_u32(bytes.p + 18, true);
		height = (int32_t)read_u32(bytes.p + 22, true);
		depth = read_u16(bytes.p + 28, true);
		compression = read_u32(bytes.p + 30, true);
	}
	else
	{
		return false;
	}

	/* A negative height is a picture stored top row first. */
	if (height < 0)
	{
		height = -height;
	}

	const bool is_depth = depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16 || depth == 24 ||
	                      depth == 32;
	const bool is_compression = compression == BMP_UNCOMPRESSED || compression == BMP_RLE8 || compression == BMP_RLE4 ||
	                            compression == BMP_BITFIELDS;
	if (width <= 0 || height <= 0 || height > INT32_MAX || !is_depth || !is_compression)
	{
		return false;
	}
	out->kind = IMAGE_KIND_BMP;
	out->width = (uint32_t)width;
	out->height = (uint32_t)height;
	out->orientation = 1;
	return true;
}

#if IMAGE_LIBJPEG
/* The orientation the EXIF in an APP1 block gives in its first IFD, or 1 where it gives none. */
static uint16_t exif_orientation(dd_view_u8 block)
{
	static const char exif_name[] = "Exif\0\0";
	if (block.len < sizeof exif_name - 1 + 8 || memcmp(block.p, exif_name, sizeof exif_name - 1) != 0)
	{
		return 1;
	}

	const uint8_t* tiff = block.p + (sizeof exif_name - 1);
	const size_t tiff_len = block.len - (sizeof exif_name - 1);
	const bool little = tiff[0] == 'I' && tiff[1] == 'I';
	if ((!little && (tiff[0] != 'M' || tiff[1] != 'M')) || read_u16(tiff + 2, little) != 42)
	{
		return 1;
	}

	const size_t ifd = read_u32(tiff + 4, little);
	if (ifd > tiff_len - 2)
	{
		return 1;
	}
	const size_t count = read_u16(tiff + ifd, little);

	for (size_t i = 0; i != count; ++i)
	{
		const size_t entry = ifd + 2 + i * 12;
		if (entry + 12 > tiff_len)
		{
			break;
		}

		/* A SHORT keeps its value in the first two bytes of the entry's last four. */
		if (read_u16(tiff + entry, little) == 0x0112 && read_u16(tiff + entry + 2, little) == 3)
		{
			const uint16_t value = read_u16(tiff + entry + 8, little);
			return value >= 1 && value <= 8 ? value : 1;
		}
	}

	return 1;
}
#endif

/* Words for a failure that the system's decoder gave, as every backend says them. */
static void fail_with(pf_image_load* ld, pf_image_error error, const char* text)
{
	pf_image_load_fail(ld, error, dd_string_cstr(text));
}

static void fail_could_not_decode(pf_image_load* ld, image_kind kind, const char* why)
{
	char text[1024];
	if (why == NULL || why[0] == '\0')
	{
		(void)snprintf(text, sizeof text, "The %s could not be decoded.", name_of(kind));
	}
	else
	{
		(void)snprintf(text, sizeof text, "The %s could not be decoded: %s", name_of(kind), why);
	}
	fail_with(ld, PF_IMAGE_INVALID_DATA, text);
}

/* A picture of width by height BGRA8 pixels in arena. */
static dd_status picture_alloc(dd_arena* arena, int32_t width, int32_t height, dd_image_slice* out)
{
	size_t stride = 0;
	size_t size = 0;
	if (!draw_surface_layout(DD_PIXEL_BGRA8, width, height, &stride, &size))
	{
		return DD_INVALID_ARGUMENT;
	}
	uint8_t* memory = (uint8_t*)dd_arena_alloc_uninit(arena, size, 16);
	if (memory == NULL)
	{
		return DD_NO_MEMORY;
	}
	return draw_surface_make(dd_slice_u8_make(memory, size), DD_PIXEL_BGRA8, width, height, out);
}

/* The decoded picture, brought to the planned size and turned upright where the options ask, into the result's block.
   The checks come in the order every backend makes them: the reduction and the turn, cancellation, progress,
   cancellation again. */
static void complete_picture(pf_image_load* ld, const dd_image_slice* picture, uint16_t orientation, ld_size target,
                             uint64_t decoded_bytes)
{
	dd_image_view image = dd_image_slice_view(*picture);

	if (picture->width != target.width || picture->height != target.height)
	{
		dd_image_slice reduced;
		if (picture_alloc(ld->scratch, target.width, target.height, &reduced) != DD_OK ||
		    draw_surface_area_downscale(image, ld->scratch, reduced) != DD_OK)
		{
			fail_with(ld, PF_IMAGE_INVALID_DATA, NULL);
			return;
		}
		image = dd_image_slice_view(reduced);
	}

	if (ld->options->apply_orientation && orientation != 1)
	{
		const draw_simple_transform turn = draw_orientation_transform((dd_orientation)orientation);
		if (turn != DRAW_SIMPLE_NONE)
		{
			const bool swaps = draw_simple_transform_swaps(turn);
			dd_image_slice upright;
			if (picture_alloc(ld->scratch, swaps ? image.height : image.width, swaps ? image.width : image.height,
			                  &upright) != DD_OK ||
			    draw_surface_transform(image, turn, upright) != DD_OK)
			{
				fail_with(ld, PF_IMAGE_TOO_LARGE, NULL);
				return;
			}
			image = dd_image_slice_view(upright);
		}
	}

	if (pf_image_cancelled(ld))
	{
		fail_with(ld, PF_IMAGE_CANCELLED, NULL);
		return;
	}
	pf_image_progress(ld, (uint64_t)image.width * (uint64_t)image.height * 4, decoded_bytes);
	if (pf_image_cancelled(ld))
	{
		fail_with(ld, PF_IMAGE_CANCELLED, NULL);
		return;
	}

	if (pf_image_begin(ld, (uint32_t)image.width, (uint32_t)image.height) != DD_OK)
	{
		fail_with(ld, PF_IMAGE_TOO_LARGE, NULL);
		return;
	}
	pf_image_store(ld, &image);
}
#if IMAGE_LIBJPEG

/* The libjpeg entry points, bound at run time from the library the ABI jpeglib.h describes, or taken from the static
   target the build names. A caller's own libjpeg is not touched: RTLD_LOCAL keeps its symbols from the program's. */
typedef struct image_jpeg_api
{
	struct jpeg_error_mgr* (*std_error)(struct jpeg_error_mgr* err);
	void (*create_decompress)(j_decompress_ptr cinfo, int version, size_t structsize);
	void (*destroy_decompress)(j_decompress_ptr cinfo);
	void (*save_markers)(j_decompress_ptr cinfo, int marker_code, unsigned int length_limit);
	int (*read_header)(j_decompress_ptr cinfo, boolean require_image);
	/* The length is libjpeg's unsigned long, which this file spells as the interface does. */
	void (*mem_src)(j_decompress_ptr cinfo, const JOCTET* inbuffer, unsigned long insize);
	boolean (*start_decompress)(j_decompress_ptr cinfo);
	JDIMENSION (*read_scanlines)(j_decompress_ptr cinfo, JSAMPARRAY scanlines, JDIMENSION max_lines);
	boolean (*finish_decompress)(j_decompress_ptr cinfo);
	boolean (*resync_to_restart)(j_decompress_ptr cinfo, int desired);
} image_jpeg_api;

static sys_mutex image_jpeg_lock;
static image_jpeg_api image_jpeg_entries;
static int image_jpeg_state; /* 0: not yet tried, 1: loaded, 2: unavailable */

#if !defined(LIBDESKTOP_STATIC_JPEG)
static const char* image_jpeg_soname(void)
{
#if JPEG_LIB_VERSION >= 80
	return "libjpeg.so.8";
#elif JPEG_LIB_VERSION >= 70
	return "libjpeg.so.7";
#else
	return "libjpeg.so.62";
#endif
}

static bool bind_symbol(void* handle, const char* name, void* destination)
{
	void* symbol = dlsym(handle, name);
	if (symbol == NULL)
	{
		return false;
	}
	memcpy(destination, &symbol, sizeof symbol);
	return true;
}

static bool image_jpeg_load_library(void)
{
	const char* soname = image_jpeg_soname();
	void* handle = dlopen(soname, RTLD_NOW | RTLD_LOCAL);
	if (handle == NULL)
	{
		const char* why = dlerror();
		char text[512];
		(void)snprintf(text, sizeof text, "JPEG decoding is unavailable: %s", why != NULL ? why : "unknown");
		sdl_log("image", text);
		return false;
	}

	const bool bound = bind_symbol(handle, "jpeg_std_error", &image_jpeg_entries.std_error) &&
	                   bind_symbol(handle, "jpeg_CreateDecompress", &image_jpeg_entries.create_decompress) &&
	                   bind_symbol(handle, "jpeg_destroy_decompress", &image_jpeg_entries.destroy_decompress) &&
	                   bind_symbol(handle, "jpeg_save_markers", &image_jpeg_entries.save_markers) &&
	                   bind_symbol(handle, "jpeg_read_header", &image_jpeg_entries.read_header) &&
	                   bind_symbol(handle, "jpeg_mem_src", &image_jpeg_entries.mem_src) &&
	                   bind_symbol(handle, "jpeg_start_decompress", &image_jpeg_entries.start_decompress) &&
	                   bind_symbol(handle, "jpeg_read_scanlines", &image_jpeg_entries.read_scanlines) &&
	                   bind_symbol(handle, "jpeg_finish_decompress", &image_jpeg_entries.finish_decompress) &&
	                   bind_symbol(handle, "jpeg_resync_to_restart", &image_jpeg_entries.resync_to_restart);
	if (!bound)
	{
		char text[512];
		(void)snprintf(text, sizeof text, "JPEG decoding is unavailable: %s lacks an entry point", soname);
		sdl_log("image", text);
	}
	return bound;
}
#else
static bool image_jpeg_load_library(void)
{
	image_jpeg_entries.std_error = jpeg_std_error;
	image_jpeg_entries.create_decompress = jpeg_CreateDecompress;
	image_jpeg_entries.destroy_decompress = jpeg_destroy_decompress;
	image_jpeg_entries.save_markers = jpeg_save_markers;
	image_jpeg_entries.read_header = jpeg_read_header;
	image_jpeg_entries.mem_src = jpeg_mem_src;
	image_jpeg_entries.start_decompress = jpeg_start_decompress;
	image_jpeg_entries.read_scanlines = jpeg_read_scanlines;
	image_jpeg_entries.finish_decompress = jpeg_finish_decompress;
	image_jpeg_entries.resync_to_restart = jpeg_resync_to_restart;
	return true;
}
#endif

/* The bound entry points, or null where libjpeg is unavailable; the library is tried once, and then kept. */
static const image_jpeg_api* image_jpeg_entries_get(void)
{
	sys_mutex_lock_exclusive(&image_jpeg_lock);
	if (image_jpeg_state == 0)
	{
		image_jpeg_state = image_jpeg_load_library() ? 1 : 2;
	}
	const bool loaded = image_jpeg_state == 1;
	sys_mutex_unlock_exclusive(&image_jpeg_lock);
	return loaded ? &image_jpeg_entries : NULL;
}

/* libjpeg reports an error by calling error_exit, which must not return: the error jumps back to the call guarding it
   instead, with the words for the error. */
typedef struct image_jpeg
{
	const image_jpeg_api* api;
	struct jpeg_error_mgr manager;
	jmp_buf jump;
	char message[JMSG_LENGTH_MAX];
	struct jpeg_decompress_struct info;
	bool created;
} image_jpeg;

static void image_jpeg_error_exit(j_common_ptr info)
{
	image_jpeg* j = info->client_data;
	(*info->err->format_message)(info, j->message);
	longjmp(j->jump, 1);
}

/* A warning - data that ends early, a stray byte between markers - is libjpeg's to recover from, and is not printed. */
static void image_jpeg_quiet(j_common_ptr info)
{
	(void)info;
}

static bool image_jpeg_create(image_jpeg* j, const image_jpeg_api* api)
{
	memset(j, 0, sizeof *j);
	j->api = api;
	j->info.err = api->std_error(&j->manager);
	j->manager.error_exit = image_jpeg_error_exit;
	j->manager.output_message = image_jpeg_quiet;
	j->info.client_data = j;
	if (setjmp(j->jump) != 0)
	{
		return false;
	}
	api->create_decompress(&j->info, JPEG_LIB_VERSION, sizeof j->info);
	j->created = true;
	return true;
}

static void image_jpeg_destroy(image_jpeg* j)
{
	if (j->created)
	{
		j->api->destroy_decompress(&j->info);
	}
	j->created = false;
}

static bool image_jpeg_read_header_memory(image_jpeg* j, dd_view_u8 bytes)
{
	if (!j->created)
	{
		return false;
	}
	if (setjmp(j->jump) != 0)
	{
		return false;
	}
	j->api->mem_src(&j->info, bytes.p, (unsigned long)bytes.len);
	j->api->save_markers(&j->info, JPEG_APP0 + 1, 0xffff);
	(void)j->api->read_header(&j->info, TRUE);
	return true;
}

/* A JPEG read from a file as libjpeg asks for it, a chunk at a time, so a probe reads the header and no more. */
typedef struct image_jpeg_source
{
	struct jpeg_source_mgr pub; /* first, as libjpeg's source manager is */
	const image_jpeg_api* api;
	sys_file file;
	uint64_t offset;
	JOCTET chunk[IMAGE_CHUNK];
} image_jpeg_source;

static void source_init(j_decompress_ptr info)
{
	(void)info;
}

static boolean source_fill(j_decompress_ptr info)
{
	image_jpeg_source* s = (image_jpeg_source*)(void*)info->src;
	size_t got = 0;
	const dd_slice_u8 out = {s->chunk, sizeof s->chunk};
	if (sys_file_read_at(&s->file, s->offset, out, &got, NULL) != DD_OK)
	{
		got = 0;
	}
	if (got == 0)
	{
		/* The end of the data, as libjpeg's own file source says it: an end-of-image marker. */
		s->chunk[0] = 0xff;
		s->chunk[1] = JPEG_EOI;
		got = 2;
	}
	else
	{
		s->offset += got;
	}
	s->pub.next_input_byte = s->chunk;
	s->pub.bytes_in_buffer = got;
	return TRUE;
}

static void source_skip(j_decompress_ptr info, long num_bytes)
{
	image_jpeg_source* s = (image_jpeg_source*)(void*)info->src;
	if (num_bytes <= 0)
	{
		return;
	}
	while (num_bytes > (long)s->pub.bytes_in_buffer)
	{
		num_bytes -= (long)s->pub.bytes_in_buffer;
		(void)source_fill(info);
	}
	s->pub.next_input_byte += (size_t)num_bytes;
	s->pub.bytes_in_buffer -= (size_t)num_bytes;
}

static boolean source_resync(j_decompress_ptr info, int desired)
{
	image_jpeg_source* s = (image_jpeg_source*)(void*)info->src;
	return s->api->resync_to_restart(info, desired);
}

static void source_term(j_decompress_ptr info)
{
	(void)info;
}

static bool image_jpeg_read_header_stream(image_jpeg* j, image_jpeg_source* s)
{
	if (!j->created)
	{
		return false;
	}
	if (setjmp(j->jump) != 0)
	{
		return false;
	}
	j->info.src = &s->pub;
	j->api->save_markers(&j->info, JPEG_APP0 + 1, 0xffff);
	(void)j->api->read_header(&j->info, TRUE);
	return true;
}

static void source_setup(image_jpeg_source* s, const image_jpeg_api* api, sys_file file)
{
	memset(s, 0, sizeof *s);
	s->api = api;
	s->file = file;
	s->pub.init_source = source_init;
	s->pub.fill_input_buffer = source_fill;
	s->pub.skip_input_data = source_skip;
	s->pub.resync_to_restart = source_resync;
	s->pub.term_source = source_term;
}

static image_header image_jpeg_header_of(const image_jpeg* j)
{
	image_header header;
	header.kind = IMAGE_KIND_JPEG;
	header.width = j->info.image_width;
	header.height = j->info.image_height;
	header.orientation = 1;
	for (jpeg_saved_marker_ptr marker = j->info.marker_list; marker != NULL && header.orientation == 1;
	     marker = marker->next)
	{
		if (marker->marker == JPEG_APP0 + 1)
		{
			header.orientation = exif_orientation((dd_view_u8){marker->data, marker->data_length});
		}
	}
	return header;
}

/* What libjpeg gives CMYK as it is stored: Adobe's applications store it inverted, 255 for no ink, and mark it so. */
static uint32_t ink_left(const JSAMPLE* cmyk, int ink, bool inverted)
{
	return inverted ? cmyk[ink] : 255u - cmyk[ink];
}

static void cmyk_to_bgra(const JSAMPLE* cmyk, uint8_t* bgra, JDIMENSION width, bool inverted)
{
	for (JDIMENSION x = 0; x != width; ++x, cmyk += 4, bgra += 4)
	{
		const uint32_t black = ink_left(cmyk, 3, inverted);
		bgra[0] = (uint8_t)((ink_left(cmyk, 2, inverted) * black + 127) / 255);
		bgra[1] = (uint8_t)((ink_left(cmyk, 1, inverted) * black + 127) / 255);
		bgra[2] = (uint8_t)((ink_left(cmyk, 0, inverted) * black + 127) / 255);
		bgra[3] = 255;
	}
}

/* The largest of libjpeg's reductions - an eighth, a quarter, a half - that still leaves the target's size, so a large
   photograph is not decoded whole to make a small picture of it. */
static uint32_t image_jpeg_denominator(image_header header, ld_size target)
{
	for (uint32_t denominator = 8; denominator > 1; denominator /= 2)
	{
		if ((header.width + denominator - 1) / denominator >= (uint32_t)target.width &&
		    (header.height + denominator - 1) / denominator >= (uint32_t)target.height)
		{
			return denominator;
		}
	}
	return 1;
}

static bool image_jpeg_start(image_jpeg* j, uint32_t denominator, bool* is_cmyk)
{
	*is_cmyk = j->info.jpeg_color_space == JCS_CMYK || j->info.jpeg_color_space == JCS_YCCK;
	j->info.out_color_space = *is_cmyk ? JCS_CMYK : JCS_EXT_BGRA;
	j->info.scale_num = 1;
	j->info.scale_denom = denominator;
	if (setjmp(j->jump) != 0)
	{
		return false;
	}
	(void)j->api->start_decompress(&j->info);
	return true;
}

static dd_status image_jpeg_scan_rows(pf_image_load* ld, image_jpeg* j, dd_image_slice* picture, JSAMPLE* cmyk,
                                      bool is_cmyk, bool inverted)
{
	if (setjmp(j->jump) != 0)
	{
		return DD_IO;
	}
	while (j->info.output_scanline < j->info.output_height)
	{
		if ((j->info.output_scanline & 15u) == 0 && pf_image_cancelled(ld))
		{
			return DD_CANCELLED;
		}
		uint8_t* const line = picture->pixels + (ptrdiff_t)j->info.output_scanline * picture->stride;
		JSAMPROW row = is_cmyk ? cmyk : line;
		if (j->api->read_scanlines(&j->info, &row, 1) != 1)
		{
			break;
		}
		if (is_cmyk)
		{
			cmyk_to_bgra(cmyk, line, j->info.output_width, inverted);
		}
	}
	(void)j->api->finish_decompress(&j->info);
	return DD_OK;
}

/* The picture at 1/denominator of its size, as BGRA8 in the load's scratch. DD_IO where libjpeg failed - its words are
   in j->message - DD_CANCELLED when cancelled mid-scan, and DD_NO_MEMORY where the scratch refuses the picture. */
static dd_status image_jpeg_decode(pf_image_load* ld, image_jpeg* j, uint32_t denominator, dd_image_slice* picture)
{
	bool is_cmyk = false;
	if (!image_jpeg_start(j, denominator, &is_cmyk))
	{
		return DD_IO;
	}
	const bool inverted = j->info.saw_Adobe_marker != 0;
	if (picture_alloc(ld->scratch, (int32_t)j->info.output_width, (int32_t)j->info.output_height, picture) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	JSAMPLE* cmyk = NULL;
	if (is_cmyk)
	{
		const dd_slice_u8 row = dd_arena_bytes(ld->scratch, (size_t)j->info.output_width * 4);
		if (row.p == NULL)
		{
			return DD_NO_MEMORY;
		}
		cmyk = row.p;
	}
	return image_jpeg_scan_rows(ld, j, picture, cmyk, is_cmyk, inverted);
}

static bool image_jpeg_available(void)
{
	return image_jpeg_entries_get() != NULL;
}

/* The header of a JPEG in memory, or the status why there is none. */
static dd_status image_jpeg_header_bytes(dd_view_u8 bytes, image_header* header)
{
	const image_jpeg_api* api = image_jpeg_entries_get();
	if (api == NULL)
	{
		return DD_UNSUPPORTED;
	}
	image_jpeg j;
	const bool read = image_jpeg_create(&j, api) && image_jpeg_read_header_memory(&j, bytes);
	if (read)
	{
		*header = image_jpeg_header_of(&j);
	}
	image_jpeg_destroy(&j);
	return read ? DD_OK : DD_INVALID_ARGUMENT;
}

static void decode_jpeg_bytes(pf_image_load* ld, dd_view_u8 bytes)
{
	image_jpeg j;
	if (!image_jpeg_create(&j, image_jpeg_entries_get()) || !image_jpeg_read_header_memory(&j, bytes))
	{
		fail_could_not_decode(ld, IMAGE_KIND_JPEG, j.message);
		image_jpeg_destroy(&j);
		return;
	}

	const image_header header = image_jpeg_header_of(&j);
	ld_size target = {0, 0};
	uint64_t decoded_bytes = 0;
	if (!pf_image_plan(ld, header.width, header.height, header.orientation, &target, &decoded_bytes))
	{
		image_jpeg_destroy(&j);
		return;
	}
	if (decoded_bytes > UINT32_MAX)
	{
		fail_with(ld, PF_IMAGE_TOO_LARGE, NULL);
		image_jpeg_destroy(&j);
		return;
	}

	dd_image_slice picture;
	const dd_status scanned = image_jpeg_decode(ld, &j, image_jpeg_denominator(header, target), &picture);
	if (scanned == DD_CANCELLED)
	{
		fail_with(ld, PF_IMAGE_CANCELLED, NULL);
	}
	else if (scanned == DD_IO)
	{
		fail_could_not_decode(ld, IMAGE_KIND_JPEG, j.message);
	}
	else if (scanned != DD_OK)
	{
		fail_with(ld, PF_IMAGE_TOO_LARGE, NULL);
	}
	else
	{
		complete_picture(ld, &picture, header.orientation, target, decoded_bytes);
	}
	image_jpeg_destroy(&j);
}

#else /* !IMAGE_LIBJPEG: macOS's ImageIO, image_macos.m */

static bool image_jpeg_available(void)
{
	return macos_jpeg_available();
}

static dd_status image_jpeg_header_bytes(dd_view_u8 bytes, image_header* header)
{
	if (!macos_jpeg_probe(bytes, &header->width, &header->height, &header->orientation))
	{
		return DD_INVALID_ARGUMENT;
	}
	header->kind = IMAGE_KIND_JPEG;
	return DD_OK;
}

static void decode_jpeg_bytes(pf_image_load* ld, dd_view_u8 bytes)
{
	image_header header;
	if (image_jpeg_header_bytes(bytes, &header) != DD_OK)
	{
		fail_could_not_decode(ld, IMAGE_KIND_JPEG, NULL);
		return;
	}

	ld_size target = {0, 0};
	uint64_t decoded_bytes = 0;
	if (!pf_image_plan(ld, header.width, header.height, header.orientation, &target, &decoded_bytes))
	{
		return;
	}
	if (decoded_bytes > UINT32_MAX)
	{
		fail_with(ld, PF_IMAGE_TOO_LARGE, NULL);
		return;
	}

	dd_image_slice picture;
	const char* error = NULL;
	if (macos_jpeg_decode(bytes, target, ld->scratch, &picture, &error) != DD_OK)
	{
		fail_could_not_decode(ld, IMAGE_KIND_JPEG, error);
		return;
	}
	complete_picture(ld, &picture, header.orientation, target, decoded_bytes);
}

#endif

static sys_mutex png_lock;
static int png_state; /* 0: not yet tried, 1: decodes, 2: has no PNG decoder */

/* Whether this SDL has its PNG decoder, which one built without its image code lacks: a PNG is then a picture no
   decoder here reads, rather than a corrupt one. */
static bool png_decodes(void)
{
	static const uint8_t pixel[68] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
	                                  0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
	                                  0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00,
	                                  0x0b, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x60, 0x00, 0x02, 0x00,
	                                  0x00, 0x05, 0x00, 0x01, 0xe9, 0xfa, 0xdc, 0xd8, 0x00, 0x00, 0x00, 0x00,
	                                  0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

	sys_mutex_lock_exclusive(&png_lock);
	if (png_state == 0)
	{
		SDL_IOStream* const stream = SDL_IOFromConstMem(pixel, sizeof pixel);
		SDL_Surface* const surface = stream != NULL ? SDL_LoadPNG_IO(stream, true) : NULL;
		png_state = surface != NULL ? 1 : 2;
		if (surface != NULL)
		{
			SDL_DestroySurface(surface);
		}
	}
	const bool decodes = png_state == 1;
	sys_mutex_unlock_exclusive(&png_lock);
	return decodes;
}

/* A PNG or BMP as SDL decodes it, through the shared checks around it: the size its header gives, the budgets, and
   SDL's own failure words where it fails. */
static void decode_png_or_bmp(pf_image_load* ld, dd_view_u8 bytes, image_kind kind)
{
	image_header header;
	header.kind = kind;
	header.width = 0;
	header.height = 0;
	header.orientation = 1;
	const bool read = kind == IMAGE_KIND_PNG ? png_header(bytes, &header) : bmp_header(bytes, &header);
	if (!read)
	{
		char text[128];
		(void)snprintf(text, sizeof text, "The %s header could not be read.", name_of(kind));
		fail_with(ld, PF_IMAGE_INVALID_DATA, text);
		return;
	}

	ld_size target = {0, 0};
	uint64_t decoded_bytes = 0;
	if (!pf_image_plan(ld, header.width, header.height, header.orientation, &target, &decoded_bytes))
	{
		return;
	}
	if (decoded_bytes > UINT32_MAX)
	{
		fail_with(ld, PF_IMAGE_TOO_LARGE, NULL);
		return;
	}
	/* SDL decodes the whole picture into one buffer, which it addresses in int. */
	if ((uint64_t)header.width * header.height * 4 > INT_MAX)
	{
		char text[128];
		(void)snprintf(text, sizeof text, "The %s is larger than SDL decodes.", name_of(kind));
		fail_with(ld, PF_IMAGE_TOO_LARGE, text);
		return;
	}

	SDL_IOStream* const stream = SDL_IOFromConstMem(bytes.p, bytes.len);
	SDL_Surface* const loaded = stream == NULL           ? NULL
	                            : kind == IMAGE_KIND_PNG ? SDL_LoadPNG_IO(stream, true)
	                                                     : SDL_LoadBMP_IO(stream, true);
	if (loaded == NULL)
	{
		fail_could_not_decode(ld, kind, SDL_GetError());
		return;
	}

	/* SDL brings a palette, a colour key and every packing it reads to the one form. */
	SDL_Surface* const converted = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_BGRA32);
	SDL_DestroySurface(loaded);
	if (converted == NULL)
	{
		fail_could_not_decode(ld, kind, SDL_GetError());
		return;
	}

	if (converted->w != (int)header.width || converted->h != (int)header.height)
	{
		char text[128];
		(void)snprintf(text, sizeof text, "The %s is not the size its header gives.", name_of(kind));
		fail_with(ld, PF_IMAGE_INVALID_DATA, text);
	}
	else
	{
		dd_image_slice picture;
		memset(&picture, 0, sizeof picture);
		picture.pixels = (uint8_t*)converted->pixels;
		picture.stride = (ptrdiff_t)converted->pitch;
		picture.width = converted->w;
		picture.height = converted->h;
		picture.format = DD_PIXEL_BGRA8;
		complete_picture(ld, &picture, header.orientation, target, decoded_bytes);
	}
	SDL_DestroySurface(converted);
}

/* The bytes of a picture, by their kind. Data in a format no decoder here has is answered with unknown, as WIC answers
   a file it has no codec for: io_error for a file and invalid_data for memory. Never unavailable, which says a decoder
   is missing. */
static void decode_bytes(pf_image_load* ld, dd_view_u8 bytes, pf_image_error unknown)
{
	const image_kind kind = kind_of(bytes);
	if (kind == IMAGE_KIND_UNKNOWN)
	{
		fail_with(ld, unknown, "Not an image this platform decodes: PNG, JPEG or BMP.");
		return;
	}
	if (kind == IMAGE_KIND_PNG && !png_decodes())
	{
		fail_with(ld, PF_IMAGE_UNAVAILABLE, "This SDL was built without its PNG decoder.");
		return;
	}
	if (kind == IMAGE_KIND_JPEG && !image_jpeg_available())
	{
		fail_with(ld, PF_IMAGE_UNAVAILABLE, "JPEG decoding is unavailable on this platform.");
		return;
	}
	if (kind == IMAGE_KIND_JPEG)
	{
		decode_jpeg_bytes(ld, bytes);
	}
	else
	{
		decode_png_or_bmp(ld, bytes, kind);
	}
}

static void copy_why(const sdl_chars why, const char* text)
{
	(void)snprintf(why.p, why.len, "%s", text);
}

/* The whole of the file at path, read into scratch; or the failure, with why saying what the file's words are. */
static pf_image_error read_image_file(dd_arena* scratch, dd_string path, dd_view_u8* bytes, const sdl_chars why)
{
	sys_file file = {0};
	dd_error error;
	memset(&error, 0, sizeof error);
	const sys_open_mode mode = {.access = SYS_ACCESS_READ,
	                            .disposition = SYS_OPEN_EXISTING,
	                            .share = SYS_SHARE_ALL,
	                            .sequential = true};
	const dd_status opened = sys_file_open((dd_string){path.p, path.len}, mode, &file, &error);
	if (opened == DD_IS_DIRECTORY)
	{
		copy_why(why, strerror(EISDIR));
		return PF_IMAGE_IO_ERROR;
	}
	if (opened != DD_OK)
	{
		copy_why(why, error.text);
		return PF_IMAGE_IO_ERROR;
	}

	sys_file_info info;
	memset(&info, 0, sizeof info);
	pf_image_error result = PF_IMAGE_NONE;
	if (sys_file_get_info(&file, &info, &error) != DD_OK)
	{
		copy_why(why, error.text);
		result = PF_IMAGE_IO_ERROR;
	}
	else if (info.kind == SYS_KIND_DIRECTORY)
	{
		copy_why(why, strerror(EISDIR));
		result = PF_IMAGE_IO_ERROR;
	}
	else if (info.size > UINT32_MAX)
	{
		copy_why(why, "The file is larger than an image decoded here may be.");
		result = PF_IMAGE_TOO_LARGE;
	}
	else
	{
		const dd_slice_u8 storage = dd_arena_bytes(scratch, (size_t)info.size);
		if (storage.p == NULL && info.size != 0)
		{
			copy_why(why, "The file is larger than an image decoded here may be.");
			result = PF_IMAGE_TOO_LARGE;
		}
		else
		{
			size_t done = 0;
			while (done < storage.len)
			{
				size_t got = 0;
				const dd_slice_u8 chunk = {storage.p + done, storage.len - done};
				if (sys_file_read_at(&file, done, chunk, &got, &error) != DD_OK)
				{
					copy_why(why, error.text);
					result = PF_IMAGE_IO_ERROR;
					break;
				}
				if (got == 0)
				{
					break;
				}
				done += got;
			}
			if (result == PF_IMAGE_NONE)
			{
				bytes->p = storage.p;
				bytes->len = done;
			}
		}
	}

	sys_file_close(&file);
	return result;
}

void pf_image_backend_decode_file(pf_image_load* ld, dd_string path)
{
	char why[512];
	dd_view_u8 bytes = {NULL, 0};
	const pf_image_error read = read_image_file(ld->scratch, path, &bytes, sdl_chars_make(why, sizeof why));
	if (read == PF_IMAGE_IO_ERROR)
	{
		char text[600];
		(void)snprintf(text, sizeof text, "The image file could not be read: %s", why);
		fail_with(ld, read, text);
		return;
	}
	if (read == PF_IMAGE_TOO_LARGE)
	{
		fail_with(ld, read, why);
		return;
	}
	decode_bytes(ld, bytes, PF_IMAGE_IO_ERROR);
}

void pf_image_backend_decode_memory(pf_image_load* ld, dd_view_u8 data)
{
	if (data.len == 0)
	{
		fail_with(ld, PF_IMAGE_INVALID_DATA, NULL);
		return;
	}
	if (data.len > UINT32_MAX)
	{
		fail_with(ld, PF_IMAGE_TOO_LARGE, NULL);
		return;
	}
	decode_bytes(ld, data, PF_IMAGE_INVALID_DATA);
}

/* SDL has no compound-document reader: the Windows metafile preview is Windows' alone. */
void pf_image_backend_compound(pf_image_load* ld, dd_view_u8 data)
{
	(void)data;
	fail_with(ld, PF_IMAGE_UNAVAILABLE, "Compound-document previews are not available on this platform.");
}

static dd_status probe_fill(const image_header* header, pf_image_probe* out)
{
	if (header->width > PF_IMAGE_MAX_SIDE || header->height > PF_IMAGE_MAX_SIDE)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (header->kind == IMAGE_KIND_PNG && !png_decodes())
	{
		return DD_UNSUPPORTED;
	}
	memset(out, 0, sizeof *out);
	out->width = header->width;
	out->height = header->height;
	out->frame_count = 1;
	out->orientation = header->orientation;
	/* WIC's answer: any PNG may have alpha, and neither a JPEG nor a BMP is said to. */
	out->has_alpha = header->kind == IMAGE_KIND_PNG;
	pf_image_probe_container(out, header->kind == IMAGE_KIND_PNG    ? "png"
	                              : header->kind == IMAGE_KIND_JPEG ? "jpeg"
	                                                                : "bmp");
	return DD_OK;
}

static dd_status header_of_bytes(dd_view_u8 bytes, image_header* header)
{
	switch (kind_of(bytes))
	{
	case IMAGE_KIND_PNG: return png_header(bytes, header) ? DD_OK : DD_INVALID_ARGUMENT;
	case IMAGE_KIND_BMP: return bmp_header(bytes, header) ? DD_OK : DD_INVALID_ARGUMENT;
	case IMAGE_KIND_JPEG: return image_jpeg_header_bytes(bytes, header);
	case IMAGE_KIND_UNKNOWN: return DD_INVALID_ARGUMENT;
	}
	return DD_INVALID_ARGUMENT;
}

/* A JPEG file's probe opens the container without decoding its pixels. */
static dd_status probe_jpeg_file(dd_string path, sys_file file, pf_image_probe* out)
{
#if IMAGE_LIBJPEG
	(void)path;
	const image_jpeg_api* api = image_jpeg_entries_get();
	if (api == NULL)
	{
		return DD_UNSUPPORTED;
	}
	image_jpeg_source source;
	source_setup(&source, api, file);
	image_jpeg j;
	dd_status status = DD_INVALID_ARGUMENT;
	if (image_jpeg_create(&j, api) && image_jpeg_read_header_stream(&j, &source))
	{
		const image_header header = image_jpeg_header_of(&j);
		status = probe_fill(&header, out);
	}
	image_jpeg_destroy(&j);
	return status;
#else
	(void)file;
	image_header header = {.kind = IMAGE_KIND_JPEG};
	const dd_status status = macos_jpeg_probe_file(path, &header.width, &header.height, &header.orientation);
	return status == DD_OK ? probe_fill(&header, out) : status;
#endif
}

dd_status pf_image_backend_probe_file(dd_string path, pf_image_probe* out)
{
	sys_file file = {0};
	dd_error error;
	memset(&error, 0, sizeof error);
	const sys_open_mode mode = {.access = SYS_ACCESS_READ,
	                            .disposition = SYS_OPEN_EXISTING,
	                            .share = SYS_SHARE_ALL,
	                            .sequential = true};
	if (sys_file_open((dd_string){path.p, path.len}, mode, &file, &error) != DD_OK)
	{
		return DD_IO;
	}

	uint8_t start[256];
	size_t got = 0;
	dd_status status = DD_OK;
	if (sys_file_read_at(&file, 0, (dd_slice_u8){start, sizeof start}, &got, &error) != DD_OK)
	{
		status = DD_IO;
	}
	else
	{
		const dd_view_u8 head = {start, got};
		if (kind_of(head) == IMAGE_KIND_JPEG)
		{
			status = probe_jpeg_file(path, file, out);
		}
		else
		{
			image_header header;
			status = header_of_bytes(head, &header);
			if (status == DD_OK)
			{
				status = probe_fill(&header, out);
			}
		}
	}
	sys_file_close(&file);
	return status;
}

dd_status pf_image_backend_probe_memory(dd_view_u8 data, pf_image_probe* out)
{
	if (data.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (data.len > UINT32_MAX)
	{
		return DD_LIMIT;
	}
	image_header header;
	const dd_status status = header_of_bytes(data, &header);
	if (status != DD_OK)
	{
		return status;
	}
	return probe_fill(&header, out);
}

static bool string_less(dd_string a, dd_string b)
{
	const size_t common = a.len < b.len ? a.len : b.len;
	const int order = common == 0 ? 0 : memcmp(a.p, b.p, common);
	return order < 0 || (order == 0 && a.len < b.len);
}

/* The extensions WIC gives the same three decoders, so an application offers the files it would on Windows, with PNG
   where SDL has its decoder. Sorted. */
dd_status pf_image_backend_extensions(dd_arena* arena, dd_view_string* out)
{
	static const char* const fixed[] = {".bmp", ".dib", ".exif", ".jfif", ".jpe", ".jpeg", ".jpg", ".rle"};
	enum
	{
		FIXED_COUNT = sizeof fixed / sizeof fixed[0]
	};
	const bool png = png_decodes();
	const size_t count = FIXED_COUNT + (png ? 1 : 0);
	dd_string* const list = dd_arena_array(arena, count, sizeof *list, _Alignof(dd_string));
	if (list == NULL)
	{
		return DD_NO_MEMORY;
	}

	size_t n = 0;
	for (size_t i = 0; i != FIXED_COUNT + (png ? 1 : 0); ++i)
	{
		const char* const text = i < FIXED_COUNT ? fixed[i] : ".png";
		list[n] = dd_arena_string(arena, dd_string_cstr(text));
		if (list[n].p == NULL)
		{
			return DD_NO_MEMORY;
		}
		++n;
	}

	for (size_t i = 1; i < n; ++i)
	{
		const dd_string item = list[i];
		size_t j = i;
		while (j > 0 && string_less(item, list[j - 1]))
		{
			list[j] = list[j - 1];
			--j;
		}
		list[j] = item;
	}

	out->p = list;
	out->len = n;
	return DD_OK;
}

dd_status pf_image_backend_encode(const dd_image_view* image, dd_arena* arena, dd_view_u8* out)
{
	const dd_status status = sdl_encode_png(image, arena, out);
	if (status != DD_OK)
	{
		char text[512];
		(void)snprintf(text, sizeof text, "SDL could not encode the PNG: %s", SDL_GetError());
		sdl_log("encode_png", text);
	}
	return status;
}

const pf_image_texts* pf_image_backend_texts(void)
{
	return &sdl_texts;
}
