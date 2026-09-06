// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS native JPEG probing and decoding via ImageIO (CGImageSource) when LIBDESKTOP_STATIC_JPEG is not
// configured.

#include "libdesktop/platform.h"
#include "../posix/system.h"

#ifndef LIBDESKTOP_STATIC_JPEG

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>

#include <algorithm>
#include <cmath>

namespace
{
	struct cf_release
	{
		CFTypeRef ref = nullptr;
		~cf_release()
		{
			if (ref) ::CFRelease(ref);
		}
	};

	uint32_t read_u32_prop(CFDictionaryRef dict, CFStringRef key)
	{
		if (!dict) return 0;
		const auto* const value = ::CFDictionaryGetValue(dict, key);
		if (!value || ::CFGetTypeID(value) != ::CFNumberGetTypeID()) return 0;
		double number = 0.0;
		return ::CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberFloat64Type, &number) && number > 0.0
		           ? static_cast<uint32_t>(number)
		           : 0;
	}
}

bool platform::sys::native_jpeg_available()
{
	return true;
}

std::optional<platform::sys::jpeg_header_info> platform::sys::probe_native_jpeg(const std::span<const uint8_t> bytes)
{
	if (bytes.empty()) return std::nullopt;

	@autoreleasepool
	{
		CFDataRef data = ::CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, bytes.data(),
		                                               static_cast<CFIndex>(bytes.size()), kCFAllocatorNull);
		if (!data) return std::nullopt;
		const cf_release data_guard{data};

		NSDictionary* hint = @{(__bridge id)kCGImageSourceTypeIdentifierHint : @"public.jpeg"};
		CGImageSourceRef source = ::CGImageSourceCreateWithData(data, (__bridge CFDictionaryRef)hint);
		if (!source) return std::nullopt;
		const cf_release source_guard{source};

		if (::CGImageSourceGetCount(source) == 0) return std::nullopt;
		CFDictionaryRef props = ::CGImageSourceCopyPropertiesAtIndex(source, 0, nullptr);
		if (!props) return std::nullopt;
		const cf_release props_guard{props};

		jpeg_header_info info;
		info.width = read_u32_prop(props, kCGImagePropertyPixelWidth);
		info.height = read_u32_prop(props, kCGImagePropertyPixelHeight);
		const auto orient = read_u32_prop(props, kCGImagePropertyOrientation);
		info.orientation = (orient >= 1 && orient <= 8) ? static_cast<uint16_t>(orient) : 1;
		if (info.width == 0 || info.height == 0) return std::nullopt;
		return info;
	}
}

core::surface_ptr platform::sys::decode_native_jpeg(const std::span<const uint8_t> bytes, const core::sizei target,
                                                    std::string& error)
{
	if (bytes.empty())
	{
		error = "empty JPEG data";
		return nullptr;
	}

	@autoreleasepool
	{
		CFDataRef data = ::CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, bytes.data(),
		                                               static_cast<CFIndex>(bytes.size()), kCFAllocatorNull);
		if (!data)
		{
			error = "failed to wrap JPEG buffer";
			return nullptr;
		}
		const cf_release data_guard{data};

		NSDictionary* hint = @{(__bridge id)kCGImageSourceTypeIdentifierHint : @"public.jpeg"};
		CGImageSourceRef source = ::CGImageSourceCreateWithData(data, (__bridge CFDictionaryRef)hint);
		if (!source || ::CGImageSourceGetCount(source) == 0)
		{
			if (source) ::CFRelease(source);
			error = "failed to open JPEG image source";
			return nullptr;
		}
		const cf_release source_guard{source};

		const auto probed = probe_native_jpeg(bytes);
		const int src_max = probed ? static_cast<int>(std::max(probed->width, probed->height)) : 0;

		CGImageRef image = nullptr;
		const int max_side = std::max(target.cx, target.cy);
		if (max_side > 0 && (src_max == 0 || max_side < src_max))
		{
			// Keep stored orientation (Transform = NO) so sdl/image.cpp's complete() applies orientation consistently.
			NSDictionary* options = @{
				(__bridge id)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
				(__bridge id)kCGImageSourceThumbnailMaxPixelSize : @(max_side),
				(__bridge id)kCGImageSourceCreateThumbnailWithTransform : @NO,
				(__bridge id)kCGImageSourceShouldCacheImmediately : @YES,
			};
			image = ::CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
		}
		if (!image)
		{
			NSDictionary* options = @{(__bridge id)kCGImageSourceShouldCacheImmediately : @YES};
			image = ::CGImageSourceCreateImageAtIndex(source, 0, (__bridge CFDictionaryRef)options);
		}
		if (!image)
		{
			error = "ImageIO could not decode JPEG";
			return nullptr;
		}
		const cf_release image_guard{image};

		const size_t width = ::CGImageGetWidth(image);
		const size_t height = ::CGImageGetHeight(image);
		if (width == 0 || height == 0)
		{
			error = "decoded JPEG has empty dimensions";
			return nullptr;
		}

		auto surface = std::make_shared<core::surface>();
		if (!surface->alloc(width, height, core::pixel_format::bgra8, core::orientation::top_left))
		{
			error = "failed to allocate JPEG surface";
			return nullptr;
		}

		CGColorSpaceRef color_space = ::CGColorSpaceCreateDeviceRGB();
		if (!color_space)
		{
			error = "failed to create RGB color space";
			return nullptr;
		}
		const cf_release cs_guard{color_space};

		const CGBitmapInfo bitmap_info = kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst;
		CGContextRef ctx = ::CGBitmapContextCreate(surface->pixels(), width, height, 8, surface->stride(), color_space,
		                                           bitmap_info);
		if (!ctx)
		{
			error = "failed to create bitmap context";
			return nullptr;
		}
		const cf_release ctx_guard{ctx};

		::CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
		::CGContextDrawImage(ctx, CGRectMake(0.0, 0.0, static_cast<CGFloat>(width), static_cast<CGFloat>(height)),
		                     image);

		// JPEG is opaque; stamp alpha = 255 across the BGRA buffer.
		for (size_t y = 0; y < height; ++y)
		{
			auto* const row = surface->pixels_line(y);
			for (size_t x = 0; x < width; ++x) row[x * 4 + 3] = 255;
		}

		return surface;
	}
}

#endif
