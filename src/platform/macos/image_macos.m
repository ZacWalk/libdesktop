// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: JPEG probing and decoding through ImageIO (CGImageSource) for the SDL backend on macOS, where the system
// ships no libjpeg. PNG and BMP are SDL's on every platform. A build that names a static libjpeg keeps it, and this
// file is left out of the library then. It is fenced: it calls the system.

#if !defined(LIBDESKTOP_STATIC_JPEG)

#include "pf_image_internal.h"

#include "libdesktop/draw/surface.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>

#include <limits.h>

static uint32_t number_property(CFDictionaryRef dict, CFStringRef key)
{
	if (dict == NULL)
	{
		return 0;
	}
	const void* value = CFDictionaryGetValue(dict, key);
	if (value == NULL || CFGetTypeID(value) != CFNumberGetTypeID())
	{
		return 0;
	}
	double number = 0.0;
	return CFNumberGetValue((CFNumberRef)value, kCFNumberFloat64Type, &number) && number > 0.0 && number <= UINT32_MAX
	           ? (uint32_t)number
	           : 0;
}

static CGImageSourceRef imageio_jpeg_source(CFDataRef data)
{
	NSDictionary* hint = @{(__bridge id)kCGImageSourceTypeIdentifierHint : @"public.jpeg"};
	return CGImageSourceCreateWithData(data, (__bridge CFDictionaryRef)hint);
}

bool macos_jpeg_available(void)
{
	return true;
}

static bool probe_jpeg_source(CGImageSourceRef source, uint32_t* width, uint32_t* height, uint16_t* orientation)
{
	if (source == NULL || CGImageSourceGetCount(source) == 0)
	{
		return false;
	}
	CFDictionaryRef props = CGImageSourceCopyPropertiesAtIndex(source, 0, NULL);
	if (props == NULL)
	{
		return false;
	}
	const uint32_t w = number_property(props, kCGImagePropertyPixelWidth);
	const uint32_t h = number_property(props, kCGImagePropertyPixelHeight);
	const uint32_t turned = number_property(props, kCGImagePropertyOrientation);
	CFRelease(props);
	if (w == 0 || h == 0)
	{
		return false;
	}
	*width = w;
	*height = h;
	*orientation = turned >= 1 && turned <= 8 ? (uint16_t)turned : 1;
	return true;
}

bool macos_jpeg_probe(dd_view_u8 bytes, uint32_t* width, uint32_t* height, uint16_t* orientation)
{
	if (bytes.len == 0 || bytes.len > (size_t)LONG_MAX)
	{
		return false;
	}
	bool probed = false;

	@autoreleasepool
	{
		CFDataRef data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, bytes.p, (CFIndex)bytes.len,
		                                             kCFAllocatorNull);
		CGImageSourceRef source = data != NULL ? imageio_jpeg_source(data) : NULL;
		probed = probe_jpeg_source(source, width, height, orientation);
		if (source != NULL)
		{
			CFRelease(source);
		}
		if (data != NULL)
		{
			CFRelease(data);
		}
	}
	return probed;
}

dd_status macos_jpeg_probe_file(dd_string path, uint32_t* width, uint32_t* height, uint16_t* orientation)
{
	dd_status status = DD_IO;
	@autoreleasepool
	{
		CFURLRef url = CFURLCreateFromFileSystemRepresentation(kCFAllocatorDefault, path.p, (CFIndex)path.len, false);
		if (url != NULL)
		{
			CGImageSourceRef source = CGImageSourceCreateWithURL(url, NULL);
			if (source != NULL)
			{
				status = probe_jpeg_source(source, width, height, orientation) ? DD_OK : DD_INVALID_ARGUMENT;
				CFRelease(source);
			}
			CFRelease(url);
		}
	}
	return status;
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

dd_status macos_jpeg_decode(dd_view_u8 bytes, ld_size target, dd_arena* scratch, dd_image_slice* out,
                            const char** error)
{
	*error = NULL;
	if (bytes.len == 0)
	{
		*error = "empty JPEG data";
		return DD_INVALID_ARGUMENT;
	}
	if (bytes.len > (size_t)LONG_MAX)
	{
		*error = "JPEG data is too large";
		return DD_LIMIT;
	}

	dd_status status = DD_INVALID_ARGUMENT;
	@autoreleasepool
	{
		CFDataRef data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, bytes.p, (CFIndex)bytes.len,
		                                             kCFAllocatorNull);
		if (data == NULL)
		{
			*error = "failed to wrap JPEG buffer";
		}
		else
		{
			CGImageSourceRef source = imageio_jpeg_source(data);
			if (source == NULL || CGImageSourceGetCount(source) == 0)
			{
				if (source != NULL)
				{
					CFRelease(source);
				}
				*error = "failed to open JPEG image source";
			}
			else
			{
				uint32_t source_width = 0;
				uint32_t source_height = 0;
				uint16_t source_orientation = 1;
				const bool probed = macos_jpeg_probe(bytes, &source_width, &source_height, &source_orientation);
				const uint32_t source_side = source_width > source_height ? source_width : source_height;
				const int64_t source_max = probed ? (int64_t)source_side : 0;
				const int64_t max_side = target.width > target.height ? target.width : target.height;

				CGImageRef image = NULL;
				if (max_side > 0 && (source_max == 0 || max_side < source_max))
				{
					/* The stored orientation is kept, so the caller turns the picture by it. */
					NSDictionary* options = @{
						(__bridge id)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
						(__bridge id)kCGImageSourceThumbnailMaxPixelSize : @(max_side),
						(__bridge id)kCGImageSourceCreateThumbnailWithTransform : @NO,
						(__bridge id)kCGImageSourceShouldCacheImmediately : @YES,
					};
					image = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
				}
				if (image == NULL)
				{
					NSDictionary* options = @{(__bridge id)kCGImageSourceShouldCacheImmediately : @YES};
					image = CGImageSourceCreateImageAtIndex(source, 0, (__bridge CFDictionaryRef)options);
				}

				if (image == NULL)
				{
					*error = "ImageIO could not decode JPEG";
				}
				else
				{
					const size_t width = CGImageGetWidth(image);
					const size_t height = CGImageGetHeight(image);
					if (width == 0 || height == 0 || width > INT32_MAX || height > INT32_MAX)
					{
						*error = "decoded JPEG dimensions are out of range";
					}
					else if (picture_alloc(scratch, (int32_t)width, (int32_t)height, out) != DD_OK)
					{
						*error = "failed to allocate JPEG surface";
						status = DD_NO_MEMORY;
					}
					else
					{
						CGColorSpaceRef color_space = CGColorSpaceCreateDeviceRGB();
						if (color_space == NULL)
						{
							*error = "failed to create RGB color space";
						}
						else
						{
							const CGBitmapInfo bitmap_info = kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst;
							CGContextRef context = CGBitmapContextCreate(out->pixels, width, height, 8,
							                                             (size_t)out->stride, color_space, bitmap_info);
							if (context == NULL)
							{
								*error = "failed to create bitmap context";
							}
							else
							{
								CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
								CGContextDrawImage(context, CGRectMake(0.0, 0.0, (CGFloat)width, (CGFloat)height),
								                   image);
								/* JPEG is opaque: alpha is stamped across the BGRA buffer. */
								for (size_t y = 0; y < height; ++y)
								{
									uint8_t* row = out->pixels + (ptrdiff_t)y * out->stride;
									for (size_t x = 0; x < width; ++x)
									{
										row[x * 4 + 3] = 255;
									}
								}
								CGContextRelease(context);
								status = DD_OK;
							}
							CGColorSpaceRelease(color_space);
						}
					}
					CGImageRelease(image);
				}
				CFRelease(source);
			}
			CFRelease(data);
		}
	}
	return status;
}

#endif
