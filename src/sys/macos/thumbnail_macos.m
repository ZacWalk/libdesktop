// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: thumbnails on macOS without a window. A picture ImageIO reads is decoded and scaled to fit its box, upright.
// Any other file is asked of QuickLook: its generator is an Objective-C interface (QLThumbnailCreate is deprecated), so
// this fenced file is Objective-C, built with ARC as the other fenced files are. Both write BGRA8 with straight alpha
// into the caller's pixels. The source pixel limit applies to pictures ImageIO reads, since QuickLook reads the file
// itself. macOS has no compound document thumbnails in sys, which answer DD_UNSUPPORTED as they do on Linux.

#include "sys_posix.h"

#include "../files/files_internal.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <QuickLookThumbnailing/QuickLookThumbnailing.h>

#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

// QuickLook is waited for in slices, so a cancel is seen within one. It is waited for this long in all; after a cancel
// it is told to stop and given this long to answer.
enum
{
	SYS_THUMB_SLICE_MS = 100,
	SYS_THUMB_PREVIEW_MS = 30000,
	SYS_THUMB_STOP_MS = 5000
};

// The size of a uw by uh source in a bw by bh box: scaled down to fit, never up, and at least one pixel each way.
static void sys_thumb_fit(uint32_t uw, uint32_t uh, uint32_t bw, uint32_t bh, uint32_t* tw, uint32_t* th)
{
	const double sx = (double)bw / (double)uw;
	const double sy = (double)bh / (double)uh;
	double scale = sx < sy ? sx : sy;
	if (scale > 1.0)
	{
		scale = 1.0;
	}
	*tw = (uint32_t)((double)uw * scale);
	*th = (uint32_t)((double)uh * scale);
	if (*tw < 1)
	{
		*tw = 1;
	}
	if (*th < 1)
	{
		*th = 1;
	}
}

// A cancel leaves nothing made: the description is cleared, and the status is DD_OK.
static dd_status sys_thumb_cancelled(sys_thumbnail_info* info)
{
	memset(info, 0, sizeof *info);
	info->cancelled = true;
	return DD_OK;
}

static bool sys_thumb_has_alpha(CGImageRef image)
{
	const CGImageAlphaInfo alpha = CGImageGetAlphaInfo(image);
	return alpha != kCGImageAlphaNone && alpha != kCGImageAlphaNoneSkipFirst && alpha != kCGImageAlphaNoneSkipLast;
}

// Draws image into tw by th pixels as premultiplied BGRA, the order a little-endian bitmap context gives, and then takes
// the premultiplication out.
static bool sys_thumb_draw(CGImageRef image, uint32_t tw, uint32_t th, dd_slice_u8 pixels)
{
	const size_t bytes = (size_t)tw * (size_t)th * 4;
	CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
	if (space == NULL)
	{
		return false;
	}
	CGContextRef context = CGBitmapContextCreate(pixels.p, (size_t)tw, (size_t)th, 8, (size_t)tw * 4, space,
	                                             kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
	CGColorSpaceRelease(space);
	if (context == NULL)
	{
		return false;
	}
	memset(pixels.p, 0, bytes);
	CGContextDrawImage(context, CGRectMake(0, 0, (CGFloat)tw, (CGFloat)th), image);
	CGContextRelease(context);
	for (size_t i = 0; i < bytes; i += 4)
	{
		uint8_t* px = pixels.p + i;
		const uint32_t a = px[3];
		if (a == 255)
		{
			continue;
		}
		for (size_t c = 0; c < 3; ++c)
		{
			const uint32_t v = a == 0 ? 0 : (uint32_t)px[c] * 255u / a;
			px[c] = (uint8_t)(v > 255 ? 255 : v);
		}
	}
	return true;
}

// Describes an upright image of uw by uh pixels, and writes it into the caller's pixels scaled to the box. The caller
// keeps its reference to image.
static dd_status sys_thumb_finish(CGImageRef image, uint32_t uw, uint32_t uh, uint32_t orientation,
                                  sys_thumbnail_source source, const sys_thumbnail_options* options,
                                  const sys_cancel* cancel, dd_slice_u8 pixels, sys_thumbnail_info* info,
                                  dd_error* error)
{
	uint32_t tw, th;
	sys_thumb_fit(uw, uh, options->max_width, options->max_height, &tw, &th);
	info->width = tw;
	info->height = th;
	info->source_width = uw;
	info->source_height = uh;
	info->orientation = orientation;
	info->source = source;
	info->has_alpha = sys_thumb_has_alpha(image);
	if ((uint64_t)tw * th > pixels.len / 4)
	{
		(void)dd_fail(error, DD_TOO_SMALL, dd_string_cstr("The thumbnail's pixels do not fit the storage."));
		return DD_TOO_SMALL;
	}
	if (sys_cancel_requested(cancel))
	{
		return sys_thumb_cancelled(info);
	}
	if (!sys_thumb_draw(image, tw, th, pixels))
	{
		memset(info, 0, sizeof *info);
		(void)dd_fail(error, DD_IO, dd_string_cstr("The thumbnail's pixels could not be drawn."));
		return DD_IO;
	}
	return DD_OK;
}

// Reads a positive integer from an image's properties; false when it is absent.
static bool sys_thumb_property(CFDictionaryRef properties, CFStringRef key, uint32_t* out)
{
	const CFNumberRef number = (CFNumberRef)CFDictionaryGetValue(properties, key);
	SInt64 value = 0;
	if (number == NULL || CFGetTypeID(number) != CFNumberGetTypeID() ||
	    !CFNumberGetValue(number, kCFNumberSInt64Type, &value) || value < 1 || value > UINT32_MAX)
	{
		return false;
	}
	*out = (uint32_t)value;
	return true;
}

// ImageIO's thumbnail of a picture it reads. *done is set once ImageIO decides the file; a file it cannot size or make a
// thumbnail of is left to QuickLook.
static dd_status sys_thumb_picture(NSURL* url, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                   dd_slice_u8 pixels, sys_thumbnail_info* info, bool* done, dd_error* error)
{
	CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL);
	CFDictionaryRef properties = NULL;
	uint32_t w = 0, h = 0, stored = 1, orientation = 1, uw, uh, tw, th;
	bool sized;
	CGImageRef image;
	dd_status status;

	if (source == NULL)
	{
		return DD_OK;
	}
	if (CGImageSourceGetCount(source) > 0)
	{
		properties = CGImageSourceCopyPropertiesAtIndex(source, 0, NULL);
	}
	if (properties == NULL)
	{
		CFRelease(source);
		return DD_OK;
	}
	sized = sys_thumb_property(properties, kCGImagePropertyPixelWidth, &w) &&
	        sys_thumb_property(properties, kCGImagePropertyPixelHeight, &h);
	if (sys_thumb_property(properties, kCGImagePropertyOrientation, &stored) && stored <= 8)
	{
		orientation = stored;
	}
	CFRelease(properties);
	if (!sized)
	{
		CFRelease(source);
		return DD_OK;
	}
	*done = true;
	if (options->max_source_pixels != 0 && (uint64_t)w * h > options->max_source_pixels)
	{
		CFRelease(source);
		(void)dd_fail(error, DD_LIMIT, dd_string_cstr("The picture has more pixels than the limit allows."));
		return DD_LIMIT;
	}
	if (sys_cancel_requested(cancel))
	{
		CFRelease(source);
		return sys_thumb_cancelled(info);
	}
	uw = orientation >= 5 ? h : w;
	uh = orientation >= 5 ? w : h;
	sys_thumb_fit(uw, uh, options->max_width, options->max_height, &tw, &th);
	NSDictionary* thumbnail_options = @{
		(__bridge NSString*)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
		(__bridge NSString*)kCGImageSourceCreateThumbnailWithTransform : @YES,
		(__bridge NSString*)kCGImageSourceThumbnailMaxPixelSize : @(tw > th ? tw : th),
	};
	image = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)thumbnail_options);
	CFRelease(source);
	if (image == NULL)
	{
		*done = false;
		return DD_OK;
	}
	status = sys_thumb_finish(image, uw, uh, orientation, SYS_THUMBNAIL_IMAGE, options, cancel, pixels, info, error);
	CGImageRelease(image);
	return status;
}

// QuickLook's thumbnail of a file, waited for in slices so that a cancel is seen. *done is set once QuickLook answers
// with an image, or the call is cancelled. The completion stores its answer in a block variable, which the block keeps
// alive, so a late answer after this call has returned is released with the block.
static dd_status sys_thumb_preview(NSURL* url, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                   dd_slice_u8 pixels, sys_thumbnail_info* info, bool* done, dd_error* error)
{
	__block QLThumbnailRepresentation* answer = nil;
	dispatch_semaphore_t finished = dispatch_semaphore_create(0);
	QLThumbnailGenerator* generator = [QLThumbnailGenerator sharedGenerator];
	QLThumbnailGenerationRequest* request = [[QLThumbnailGenerationRequest alloc]
	    initWithFileAtURL:url
	                 size:CGSizeMake((CGFloat)options->max_width, (CGFloat)options->max_height)
	                scale:1.0
	   representationTypes:QLThumbnailGenerationRequestRepresentationTypeThumbnail];
	bool arrived = false;
	CGImageRef image = NULL;
	dd_status status = DD_OK;

	[generator generateBestRepresentationForRequest:request
	                              completionHandler:^(QLThumbnailRepresentation* representation, NSError* failure) {
	                                (void)failure;
	                                answer = representation;
	                                dispatch_semaphore_signal(finished);
	                              }];
	for (int waited = 0; !arrived && waited < SYS_THUMB_PREVIEW_MS && !sys_cancel_requested(cancel);
	     waited += SYS_THUMB_SLICE_MS)
	{
		arrived = dispatch_semaphore_wait(
		              finished, dispatch_time(DISPATCH_TIME_NOW, (int64_t)SYS_THUMB_SLICE_MS * (int64_t)NSEC_PER_MSEC)) == 0;
	}
	if (!arrived)
	{
		[generator cancelRequest:request];
		arrived = dispatch_semaphore_wait(
		              finished, dispatch_time(DISPATCH_TIME_NOW, (int64_t)SYS_THUMB_STOP_MS * (int64_t)NSEC_PER_MSEC)) == 0;
	}
	if (!arrived && !sys_cancel_requested(cancel))
	{
		(void)dd_fail(error, DD_IO, dd_string_cstr("The preview did not finish in time."));
		return DD_IO;
	}
	if (arrived && answer != nil && answer.CGImage != NULL)
	{
		image = CGImageRetain(answer.CGImage);
	}
	if (sys_cancel_requested(cancel))
	{
		if (image != NULL)
		{
			CGImageRelease(image);
		}
		*done = true;
		return sys_thumb_cancelled(info);
	}
	const size_t width = image != NULL ? CGImageGetWidth(image) : 0;
	const size_t height = image != NULL ? CGImageGetHeight(image) : 0;
	if (width == 0 || height == 0 || width > UINT32_MAX || height > UINT32_MAX)
	{
		if (image != NULL)
		{
			CGImageRelease(image);
		}
		return DD_OK;
	}
	*done = true;
	status = sys_thumb_finish(image, (uint32_t)width, (uint32_t)height, 1, SYS_THUMBNAIL_QUICKLOOK, options, cancel,
	                          pixels, info, error);
	CGImageRelease(image);
	return status;
}

dd_status sys_native_thumbnail_file(dd_string path, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                    dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error)
{
	sys_posix_path buf;
	dd_error serr;
	struct stat st;
	dd_status status = DD_OK;
	bool done = false;

	if (sys_posix_path_make(path, &buf, &serr) != DD_OK)
	{
		sys_error_copy(error, &serr);
		return serr.status;
	}
	if (stat(buf.text, &st) != 0)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The file is not there."));
		return DD_NOT_FOUND;
	}
	@autoreleasepool
	{
		NSString* text = [NSString stringWithUTF8String:buf.text];
		if (text == nil)
		{
			(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("The path is not valid UTF-8."));
			return DD_INVALID_ARGUMENT;
		}
		NSURL* url = [NSURL fileURLWithPath:text];
		status = sys_thumb_picture(url, options, cancel, pixels, info, &done, error);
		if (status == DD_OK && !done)
		{
			status = sys_thumb_preview(url, options, cancel, pixels, info, &done, error);
		}
	}
	if (status == DD_OK && !done)
	{
		(void)dd_fail(error, DD_UNSUPPORTED, dd_string_cstr("No thumbnail provider makes a thumbnail of this file."));
		return DD_UNSUPPORTED;
	}
	return status;
}

dd_status sys_native_thumbnail_compound(dd_view_u8 data, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                        dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error)
{
	(void)data;
	(void)options;
	(void)cancel;
	(void)pixels;
	(void)info;
	(void)dd_fail(error, DD_UNSUPPORTED, dd_string_cstr("macOS has no compound document thumbnails in sys."));
	return DD_UNSUPPORTED;
}
