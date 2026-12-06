// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the SDL backend's image decoders give: a PNG's alpha kept straight, a BMP's alpha mask, a JPEG within
// what its compression changes and turned upright by its EXIF orientation, CMYK among them; the probes; the reductions
// and limits the options ask for; and the answers for an image that is corrupt, missing or in a format none of them
// reads.

#include "libdesktop/platform.h"
#include "test.h"
#include "platform/test_support.h"

#include <array>
#include <cstdlib>
#include <span>
#include <string>
#include <vector>

using namespace std::literals;

namespace
{
	// 2x2 RGBA: opaque red, green at half alpha; blue at none, white at a quarter.
	constexpr uint8_t rgba_png[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49,
	                                0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06,
	                                0x00, 0x00, 0x00, 0x72, 0xb6, 0x0d, 0x24, 0x00, 0x00, 0x00, 0x15, 0x49, 0x44,
	                                0x41, 0x54, 0x78, 0xda, 0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x08, 0x1b, 0x18,
	                                0xc0, 0xf4, 0xff, 0xff, 0x0e, 0x00, 0x3f, 0x18, 0x07, 0xba, 0x92, 0xa4, 0x5f,
	                                0x25, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

	// 2x1 indexed, with a palette of two colours and a tRNS chunk that makes the first transparent.
	constexpr uint8_t palette_png[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49,
	                                   0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x08, 0x03,
	                                   0x00, 0x00, 0x00, 0xc3, 0xfc, 0x8f, 0xb8, 0x00, 0x00, 0x00, 0x06, 0x50, 0x4c,
	                                   0x54, 0x45, 0x0a, 0x14, 0x1e, 0xc8, 0x64, 0x32, 0x77, 0xa0, 0xb3, 0x9c, 0x00,
	                                   0x00, 0x00, 0x01, 0x74, 0x52, 0x4e, 0x53, 0x00, 0x40, 0xe6, 0xd8, 0x66, 0x00,
	                                   0x00, 0x00, 0x0b, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x60, 0x60, 0x04,
	                                   0x00, 0x00, 0x04, 0x00, 0x02, 0x2c, 0xde, 0x48, 0xad, 0x00, 0x00, 0x00, 0x00,
	                                   0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

	// 16x24, 4:4:4 at quality 95: two 8x8 blocks to a row, three rows, in block_colors' order.
	constexpr uint8_t blocks_jpeg[] =
		{0xff, 0xd8, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x02, 0x01, 0x01, 0x01, 0x02,
	     0x02, 0x02, 0x02, 0x02, 0x04, 0x03, 0x02, 0x02, 0x02, 0x02, 0x05, 0x04, 0x04, 0x03, 0x04, 0x06, 0x05, 0x06,
	     0x06, 0x06, 0x05, 0x06, 0x06, 0x06, 0x07, 0x09, 0x08, 0x06, 0x07, 0x09, 0x07, 0x06, 0x06, 0x08, 0x0b, 0x08,
	     0x09, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x06, 0x08, 0x0b, 0x0c, 0x0b, 0x0a, 0x0c, 0x09, 0x0a, 0x0a, 0x0a, 0xff,
	     0xdb, 0x00, 0x43, 0x01, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x05, 0x03, 0x03, 0x05, 0x0a, 0x07, 0x06, 0x07,
	     0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a,
	     0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a,
	     0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0xff,
	     0xc0, 0x00, 0x11, 0x08, 0x00, 0x18, 0x00, 0x10, 0x03, 0x01, 0x11, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01,
	     0xff, 0xc4, 0x00, 0x16, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	     0x00, 0x00, 0x00, 0x09, 0x08, 0x0a, 0xff, 0xc4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xc4, 0x00, 0x16, 0x01, 0x01, 0x01, 0x01,
	     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0a, 0x08, 0x09, 0xff, 0xc4,
	     0x00, 0x14, 0x11, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	     0x00, 0x00, 0xff, 0xda, 0x00, 0x0c, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3f, 0x00, 0x8b, 0xd2,
	     0x9b, 0x7f, 0x09, 0x42, 0x5b, 0x05, 0x70, 0x36, 0x69, 0x8d, 0x58, 0x6c, 0x50, 0x00, 0xd5, 0x42, 0x43, 0x2a,
	     0xc1, 0xab, 0x1a, 0xea, 0x90, 0xeb, 0x1f, 0xff, 0xd9};

	// 16x8 in CMYK with Adobe's marker, stored inverted as Photoshop stores it: red on the left, blue on the right.
	constexpr uint8_t cmyk_jpeg[] = {0xff, 0xd8, 0xff, 0xee, 0x00, 0x0e, 0x41, 0x64, 0x6f, 0x62, 0x65, 0x00, 0x64, 0x00,
	                                 0x00, 0x00, 0x00, 0x00, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x02, 0x01, 0x01, 0x01, 0x01,
	                                 0x01, 0x02, 0x01, 0x01, 0x01, 0x02, 0x02, 0x02, 0x02, 0x02, 0x04, 0x03, 0x02, 0x02,
	                                 0x02, 0x02, 0x05, 0x04, 0x04, 0x03, 0x04, 0x06, 0x05, 0x06, 0x06, 0x06, 0x05, 0x06,
	                                 0x06, 0x06, 0x07, 0x09, 0x08, 0x06, 0x07, 0x09, 0x07, 0x06, 0x06, 0x08, 0x0b, 0x08,
	                                 0x09, 0x0a, 0x0a, 0x0a, 0x0a, 0x0a, 0x06, 0x08, 0x0b, 0x0c, 0x0b, 0x0a, 0x0c, 0x09,
	                                 0x0a, 0x0a, 0x0a, 0xff, 0xc0, 0x00, 0x14, 0x08, 0x00, 0x08, 0x00, 0x10, 0x04, 0x43,
	                                 0x11, 0x00, 0x4d, 0x11, 0x00, 0x59, 0x11, 0x00, 0x4b, 0x11, 0x00, 0xff, 0xc4, 0x00,
	                                 0x16, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	                                 0x00, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x09, 0xff, 0xc4, 0x00, 0x14, 0x10, 0x01, 0x00,
	                                 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	                                 0x00, 0xff, 0xda, 0x00, 0x0e, 0x04, 0x43, 0x00, 0x4d, 0x00, 0x59, 0x00, 0x4b, 0x00,
	                                 0x00, 0x3f, 0x00, 0xdf, 0xc1, 0xff, 0x00, 0x1f, 0xf6, 0xfe, 0x00, 0x1a, 0x3f, 0xc4,
	                                 0xff, 0xd9};

	// As a surface reads them: red, green, blue, yellow, cyan, magenta.
	constexpr std::array<uint32_t, 6> block_colors{0xffff0000, 0xff00ff00, 0xff0000ff,
	                                               0xffffff00, 0xff00ffff, 0xffff00ff};

	// Which of block_colors each upright block shows, row by row, for EXIF orientations 1 to 8.
	constexpr std::array<std::array<size_t, 6>, 8> upright_blocks{{{0, 1, 2, 3, 4, 5},
	                                                               {1, 0, 3, 2, 5, 4},
	                                                               {5, 4, 3, 2, 1, 0},
	                                                               {4, 5, 2, 3, 0, 1},
	                                                               {0, 2, 4, 1, 3, 5},
	                                                               {4, 2, 0, 5, 3, 1},
	                                                               {5, 3, 1, 4, 2, 0},
	                                                               {1, 3, 5, 0, 2, 4}}};

	// JPEG's compression moves a colour, at this quality, by a few levels a channel.
	constexpr int jpeg_tolerance = 12;

	// A GIF, a format none of the decoders here reads.
	std::vector<uint8_t> gif_bytes()
	{
		constexpr auto gif = "GIF89a\x01\x00\x01\x00\x00\x00\x00;"sv;
		return {gif.begin(), gif.end()};
	}

	// A copy of the PNG whose header names a width past what a bounded load takes.
	std::vector<uint8_t> wide_png()
	{
		std::vector<uint8_t> bytes(std::begin(rgba_png), std::end(rgba_png));
		bytes[17] = 0x01;
		bytes[18] = 0x86;
		bytes[19] = 0xa1;
		return bytes;
	}

	core::file_path file_of(const std::span<const uint8_t> bytes, const std::string_view extension)
	{
		const auto path = temps.next_path(extension);
		write_test_file(path, {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
		return path;
	}

	void put16(std::vector<uint8_t>& bytes, const size_t offset, const uint16_t value)
	{
		bytes[offset] = static_cast<uint8_t>(value);
		bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
	}

	void put32(std::vector<uint8_t>& bytes, const size_t offset, const uint32_t value)
	{
		put16(bytes, offset, static_cast<uint16_t>(value));
		put16(bytes, offset + 2, static_cast<uint16_t>(value >> 16));
	}

	// 2x2 at 32 bits, its V4 header's masks naming an alpha channel, stored top row first.
	constexpr std::array<uint32_t, 4> bmp_pixels{0x80ff0000, 0xff00ff00, 0x000000ff, 0x40ffffff};

	std::vector<uint8_t> bmp_with_alpha()
	{
		constexpr uint32_t pixels_at = 14 + 108;
		std::vector<uint8_t> bytes(pixels_at + bmp_pixels.size() * 4, 0);
		bytes[0] = 'B';
		bytes[1] = 'M';
		put32(bytes, 2, static_cast<uint32_t>(bytes.size()));
		put32(bytes, 10, pixels_at);
		put32(bytes, 14, 108);
		put32(bytes, 18, 2);
		put32(bytes, 22, static_cast<uint32_t>(-2));
		put16(bytes, 26, 1);
		put16(bytes, 28, 32);
		put32(bytes, 30, 3);
		put32(bytes, 34, static_cast<uint32_t>(bmp_pixels.size() * 4));
		put32(bytes, 54, 0x00ff0000);
		put32(bytes, 58, 0x0000ff00);
		put32(bytes, 62, 0x000000ff);
		put32(bytes, 66, 0xff000000);
		for (size_t i = 0; i != bmp_pixels.size(); ++i) put32(bytes, pixels_at + i * 4, bmp_pixels[i]);
		return bytes;
	}

	// The JPEG with an EXIF block after its start naming the orientation, in the byte order asked for.
	std::vector<uint8_t> with_orientation(const std::span<const uint8_t> jpeg, const uint16_t orientation,
	                                      const bool big_endian = false)
	{
		const auto u16 = [big_endian](const uint16_t v) -> std::array<uint8_t, 2>
		{
			return big_endian ? std::array{static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)}
			                  : std::array{static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
		};

		std::vector<uint8_t> block{0xff, 0xe1, 0x00, 34, 'E', 'x', 'i', 'f', 0, 0};
		const auto add = [&block](const std::array<uint8_t, 2> v)
		{
			block.insert(block.end(), v.begin(), v.end());
		};
		block.push_back(big_endian ? 'M' : 'I');
		block.push_back(big_endian ? 'M' : 'I');
		add(u16(42));
		add(big_endian ? u16(0) : u16(8));
		add(big_endian ? u16(8) : u16(0));
		add(u16(1));
		add(u16(0x0112));
		add(u16(3));
		add(big_endian ? u16(0) : u16(1));
		add(big_endian ? u16(1) : u16(0));
		add(u16(orientation));
		add(u16(0));
		block.insert(block.end(), 4, 0);

		std::vector<uint8_t> result(jpeg.begin(), jpeg.begin() + 2);
		result.insert(result.end(), block.begin(), block.end());
		result.insert(result.end(), jpeg.begin() + 2, jpeg.end());
		return result;
	}

	bool near_color(const uint32_t expected, const uint32_t actual, const int tolerance)
	{
		for (auto shift = 0; shift != 32; shift += 8)
		{
			const auto difference = static_cast<int>(expected >> shift & 0xff) -
			                        static_cast<int>(actual >> shift & 0xff);
			if (std::abs(difference) > tolerance) return false;
		}

		return true;
	}

	void assert_color(const uint32_t expected, const uint32_t actual, const int tolerance, const std::string_view name)
	{
		assert_equal(true, near_color(expected, actual, tolerance), name,
		             std::format("expected {:08x}, got {:08x}", expected, actual));
	}

	void assert_size(const core::surface_ptr& image, const int width, const int height, const std::string_view name)
	{
		assert_equal(true, image != nullptr, name, "decoded");
		if (!image) return;
		assert_equal(width, image->dimensions().cx, name, "width");
		assert_equal(height, image->dimensions().cy, name, "height");
	}

	// The centre of each 8x8 block of a picture laid out as blocks_jpeg is, scaled by a divisor.
	void assert_blocks(const core::surface& image, const std::array<size_t, 6>& order, const int blocks_across,
	                   const int block_size, const std::string_view name)
	{
		for (size_t i = 0; i != order.size(); ++i)
		{
			const auto x = static_cast<int>(i) % blocks_across * block_size + block_size / 2;
			const auto y = static_cast<int>(i) / blocks_across * block_size + block_size / 2;
			assert_color(block_colors[order[i]], image.get_pixel(x, y), jpeg_tolerance, name);
		}
	}

	void should_decode_a_png_with_its_alpha_straight()
	{
		const auto loaded = platform::load_image_memory(rgba_png, {});
		assert_equal(true, loaded.success(), "an RGBA PNG", loaded.diagnostic);
		assert_size(loaded.image, 2, 2, "an RGBA PNG");
		if (!loaded.image) return;

		assert_equal(true, loaded.image->format() == core::pixel_format::bgra8, "B, G, R, A in memory");
		assert_equal(2u, loaded.source_width, "its source width");
		assert_equal(2u, loaded.source_height, "its source height");
		assert_equal(static_cast<uint32_t>(1), static_cast<uint32_t>(loaded.stored_orientation), "unturned");
		assert_color(0xffff0000, loaded.image->get_pixel(0, 0), 0, "opaque red");
		assert_color(0x8000ff00, loaded.image->get_pixel(1, 0), 0, "green at half alpha, not darkened");
		assert_color(0x000000ff, loaded.image->get_pixel(0, 1), 0, "blue at none, its colour kept");
		assert_color(0x40ffffff, loaded.image->get_pixel(1, 1), 0, "white at a quarter");

		// SDL marks a palette's one transparent entry as a colour key, which is alpha here too.
		const auto indexed = platform::load_image_memory(palette_png);
		assert_size(indexed, 2, 1, "an indexed PNG");
		if (!indexed) return;
		assert_equal(0u, indexed->get_pixel(0, 0) >> 24, "its transparent entry");
		assert_color(0xffc86432, indexed->get_pixel(1, 0), 0, "its opaque entry");
	}

	void should_decode_a_bmp_with_an_alpha_mask()
	{
		const auto bytes = bmp_with_alpha();
		const auto loaded = platform::load_image_memory(bytes, {});
		assert_equal(true, loaded.success(), "a 32-bit BMP", loaded.diagnostic);
		assert_size(loaded.image, 2, 2, "a 32-bit BMP");
		if (!loaded.image) return;

		for (size_t i = 0; i != bmp_pixels.size(); ++i)
		{
			const auto x = static_cast<int>(i % 2);
			const auto y = static_cast<int>(i / 2);
			assert_color(bmp_pixels[i], loaded.image->get_pixel(x, y), 0, "its pixels, top row first");
		}

		assert_size(platform::load_image_file(file_of(bytes, ".bmp")), 2, 2, "from a file");
	}

	void should_decode_a_jpeg_and_turn_it_upright()
	{
		const auto loaded = platform::load_image_memory(blocks_jpeg, {});
		assert_equal(true, loaded.success(), "a JPEG", loaded.diagnostic);
		assert_size(loaded.image, 16, 24, "a JPEG");
		if (loaded.image) assert_blocks(*loaded.image, upright_blocks[0], 2, 8, "its blocks");

		for (uint16_t orientation = 1; orientation <= 8; ++orientation)
		{
			const auto name = std::format("orientation {}", orientation);
			const auto oriented = with_orientation(blocks_jpeg, orientation);

			const auto stored = platform::load_image_memory(oriented, {});
			assert_size(stored.image, 16, 24, name);
			assert_equal(static_cast<uint32_t>(orientation), static_cast<uint32_t>(stored.stored_orientation), name,
			             "as stored");
			if (stored.image) assert_blocks(*stored.image, upright_blocks[0], 2, 8, name);

			platform::image_load_options upright_options;
			upright_options.apply_orientation = true;
			const auto upright = platform::load_image_memory(oriented, upright_options);
			const auto is_sideways = orientation >= 5;
			assert_size(upright.image, is_sideways ? 24 : 16, is_sideways ? 16 : 24, name);
			assert_equal(static_cast<uint32_t>(1), static_cast<uint32_t>(upright.stored_orientation), name, "upright");
			assert_equal(is_sideways ? 24u : 16u, upright.source_width, name, "source width upright");
			assert_equal(is_sideways ? 16u : 24u, upright.source_height, name, "source height upright");
			if (upright.image)
				assert_blocks(*upright.image, upright_blocks[orientation - 1], is_sideways ? 3 : 2, 8, name);
		}

		platform::image_load_options upright_options;
		upright_options.apply_orientation = true;
		const auto motorola = platform::load_image_memory(with_orientation(blocks_jpeg, 6, true), upright_options);
		assert_size(motorola.image, 24, 16, "big-endian EXIF");
		if (motorola.image) assert_blocks(*motorola.image, upright_blocks[5], 3, 8, "big-endian EXIF");

		const auto cmyk = platform::load_image_memory(cmyk_jpeg, {});
		assert_equal(true, cmyk.success(), "an Adobe CMYK JPEG", cmyk.diagnostic);
		assert_size(cmyk.image, 16, 8, "an Adobe CMYK JPEG");
		if (!cmyk.image) return;
#ifdef __APPLE__
		// ImageIO converts CMYK through Apple's ColorSync Generic CMYK -> sRGB profile rather than naive
		// subtractive RGB, so check dominant red/blue channels rather than pure 0xff0000 / 0x0000ff.
		const auto red = cmyk.image->get_pixel(4, 4);
		const auto blue = cmyk.image->get_pixel(12, 4);
		assert_equal(true, (red >> 24) == 255 && ((red >> 16) & 0xff) > 180 && ((red >> 8) & 0xff) < 60 &&
		                       (red & 0xff) < 60,
		             "its red", std::format("got {:08x}", red));
		assert_equal(true, (blue >> 24) == 255 && (blue & 0xff) > 100 && ((blue >> 16) & 0xff) < 80 &&
		                       ((blue >> 8) & 0xff) < 100,
		             "its blue", std::format("got {:08x}", blue));
#else
		assert_color(0xffff0000, cmyk.image->get_pixel(4, 4), jpeg_tolerance, "its red");
		assert_color(0xff0000ff, cmyk.image->get_pixel(12, 4), jpeg_tolerance, "its blue");
#endif
	}

	void should_probe_an_image_without_decoding_it()
	{
		const auto png = platform::probe_image_memory(rgba_png);
		assert_equal(true, png.has_value(), "a PNG is probed");
		if (png)
		{
			assert_equal(2u, png->width, "its width");
			assert_equal(2u, png->height, "its height");
			assert_equal(1u, png->frame_count, "its frames");
			assert_equal_strict("png", png->container, "its container");
			assert_equal(true, png->has_alpha, "a PNG may have alpha");
		}

		const auto bmp = platform::probe_image_file(file_of(bmp_with_alpha(), ".bmp"));
		assert_equal(true, bmp.has_value(), "a BMP file is probed");
		if (bmp)
		{
			assert_equal(2u, bmp->width, "its width");
			assert_equal(2u, bmp->height, "its height, stored top row first");
			assert_equal_strict("bmp", bmp->container, "its container");
			assert_equal(false, bmp->has_alpha, "a BMP is not said to have alpha, as WIC says");
		}

		const auto turned = with_orientation(blocks_jpeg, 6);

		for (const auto& jpeg :
		     {platform::probe_image_memory(turned), platform::probe_image_file(file_of(turned, ".jpg"))})
		{
			assert_equal(true, jpeg.has_value(), "a JPEG is probed");
			if (!jpeg) continue;
			assert_equal(16u, jpeg->width, "its stored width");
			assert_equal(24u, jpeg->height, "its stored height");
			assert_equal(static_cast<uint32_t>(6), static_cast<uint32_t>(jpeg->orientation), "its orientation");
			assert_equal_strict("jpeg", jpeg->container, "its container");
			assert_equal(false, jpeg->has_alpha, "a JPEG has no alpha");
		}

		// A header naming more than a bounded load takes is not probed either, nor a format no decoder here reads.
		assert_equal(false, platform::probe_image_memory(wide_png()).has_value(), "a side past 100,000");
		assert_equal(false, platform::probe_image_memory(gif_bytes()).has_value(), "a GIF");
		assert_equal(false, platform::probe_image_file(file_of(gif_bytes(), ".gif")).has_value(), "a GIF file");
		assert_equal(false, platform::probe_image_file(temps.folder().combine_file("missing.png")).has_value(),
		             "a missing file");
	}

	void should_reduce_and_bound_an_image_as_asked()
	{
		const std::span<const uint8_t> jpeg(blocks_jpeg);

		// Short of a thumbnail, a picture is reduced by a half or a quarter, as WIC reduces one.
		platform::image_load_options halved;
		halved.target_width = halved.target_height = 8;
		const auto half = platform::load_image_memory(jpeg, halved);
		assert_size(half.image, 8, 12, "a reduction by half");
		assert_equal(16u, half.source_width, "keeps its source width");
		assert_equal(24u, half.source_height, "and height");
		if (half.image) assert_blocks(*half.image, upright_blocks[0], 2, 4, "a reduction by half");

		platform::image_load_options quartered;
		quartered.target_width = quartered.target_height = 4;
		assert_size(platform::load_image_memory(jpeg, quartered).image, 4, 6, "a reduction by a quarter");

		// A thumbnail fits the target, never growing, upright or not.
		platform::image_load_options thumbnail;
		thumbnail.thumbnail = true;
		thumbnail.target_width = thumbnail.target_height = 4;
		std::vector<std::pair<uint64_t, uint64_t>> progress;
		thumbnail.progress = [&](const uint64_t done, const uint64_t total)
		{
			progress.emplace_back(done, total);
		};
		assert_size(platform::load_image_memory(jpeg, thumbnail).image, 2, 4, "a thumbnail");
		assert_equal(2, static_cast<int>(progress.size()), "reports progress twice");
		assert_equal(true,
		             progress.size() == 2 && progress[0] == std::pair<uint64_t, uint64_t>(0, 32) &&
		                 progress[1] == std::pair<uint64_t, uint64_t>(32, 32),
		             "from nothing to its bytes");

		thumbnail.progress = {};
		thumbnail.apply_orientation = true;
		assert_size(platform::load_image_memory(with_orientation(jpeg, 6), thumbnail).image, 4, 2,
		            "a turned thumbnail");

		thumbnail = {};
		thumbnail.thumbnail = true;
		thumbnail.target_width = thumbnail.target_height = 64;
		assert_size(platform::load_image_memory(jpeg, thumbnail).image, 16, 24, "a thumbnail never grows");
		thumbnail.target_width = thumbnail.target_height = 1;
		assert_size(platform::load_image_memory(rgba_png, thumbnail).image, 1, 1, "a PNG thumbnail");

		platform::image_load_options limited;
		limited.max_pixels = 16 * 24 - 1;
		assert_equal(true, platform::load_image_memory(jpeg, limited).error == platform::image_load_error::too_large,
		             "more source pixels than allowed");
		limited.max_pixels = 16 * 24;
		assert_equal(true, platform::load_image_memory(jpeg, limited).success(), "as many as allowed");

		limited = {};
		limited.max_decoded_bytes = 16 * 24 * 4 - 1;
		const auto refused = platform::load_image_memory(jpeg, limited);
		assert_equal(true, refused.error == platform::image_load_error::too_large, "more decoded bytes than allowed");
		assert_equal(true, refused.image == nullptr, "decode nothing");
		assert_equal(16u, refused.source_width, "and still say how large the source is");

		platform::image_load_options cancelled;
		cancelled.cancelled = []
		{
			return true;
		};
		const auto stopped = platform::load_image_memory(jpeg, cancelled);
		assert_equal(true, stopped.error == platform::image_load_error::cancelled, "a cancelled load");
		assert_equal(true, stopped.image == nullptr, "has no picture");

		// A bounded load refuses a side past 100,000 before decoding anything; a thumbnail is not held to it.
		const auto wide = wide_png();
		assert_equal(true, platform::load_image_memory(wide, {}).error == platform::image_load_error::too_large,
		             "a side past 100,000");
		thumbnail = {};
		thumbnail.thumbnail = true;
		thumbnail.target_width = thumbnail.target_height = 16;
		assert_equal(true,
		             platform::load_image_memory(wide, thumbnail).error == platform::image_load_error::invalid_data,
		             "is decoded for a thumbnail, and found to be short of pixels");
	}

	void should_tell_corrupt_unsupported_and_missing_images_apart()
	{
		std::vector<uint8_t> corrupt_png(std::begin(rgba_png), std::end(rgba_png));
		// The first byte of the compressed pixels: no zlib stream begins so.
		corrupt_png[41] = 0;
		std::vector<uint8_t> corrupt_bmp = bmp_with_alpha();
		corrupt_bmp.resize(80);
		const std::array<std::pair<std::string_view, std::vector<uint8_t>>, 3> corrupt{
			{{"a PNG", corrupt_png},
		     {"a JPEG", std::vector<uint8_t>(std::begin(blocks_jpeg), std::begin(blocks_jpeg) + 100)},
		     {"a BMP", corrupt_bmp}}};

		for (const auto& [name, bytes] : corrupt)
		{
			const auto from_memory = platform::load_image_memory(bytes, {});
			assert_equal(true, from_memory.error == platform::image_load_error::invalid_data, name,
			             "corrupt data is invalid");
			assert_equal(false, from_memory.diagnostic.empty(), name, "and says why");

			const auto from_file = platform::load_image_file(file_of(bytes, ".img"), {});
			assert_equal(true, from_file.error == platform::image_load_error::invalid_data, name,
			             "a corrupt file is invalid");
			assert_equal(true, platform::load_image_memory(bytes) == nullptr, name, "and decodes to nothing");
		}

		// A format with no decoder here is answered as WIC answers one it has no codec for, never as unavailable.
		const auto unsupported = gif_bytes();
		const auto data = platform::load_image_memory(unsupported, {});
		assert_equal(true, data.error == platform::image_load_error::invalid_data, "GIF data");
		assert_equal(true, data.diagnostic.find("PNG, JPEG or BMP") != std::string::npos, "says what is decoded",
		             data.diagnostic);
		const auto file = platform::load_image_file(file_of(unsupported, ".gif"), {});
		assert_equal(true, file.error == platform::image_load_error::io_error, "a GIF file cannot be opened as one");
		assert_equal(true, platform::load_image_file(file_of(unsupported, ".gif")) == nullptr, "nor decoded");

		const auto missing = platform::load_image_file(temps.folder().combine_file("missing.png"), {});
		assert_equal(true, missing.error == platform::image_load_error::io_error, "a missing file");
		assert_equal(true, missing.diagnostic.contains("No such file"), "says why", missing.diagnostic);
		assert_equal(true, platform::load_image_file(temps.folder().combine_file("missing.png")) == nullptr,
		             "and decodes to nothing");

		const auto empty = platform::load_image_memory(std::span<const uint8_t>{}, {});
		assert_equal(true, empty.error == platform::image_load_error::invalid_data, "no data at all");

		// A compound document's preview is a Windows metafile, which nothing here draws.
		const std::array<uint8_t, 1> compound{0};
		const auto preview = platform::load_compound_preview(compound, {});
		assert_equal(true, preview.error == platform::image_load_error::unavailable,
		             "a compound document's preview is not available");
		assert_equal(true,
		             platform::load_compound_preview(std::span<const uint8_t>{}, {}).error ==
		                 platform::image_load_error::unavailable,
		             "not even to say it is empty");

		const auto extensions = platform::installed_image_extensions();
		const auto lists = [&extensions](const std::string_view extension)
		{
			return std::ranges::find(extensions, extension) != extensions.end();
		};
		assert_equal(true, lists(".png") && lists(".jpg") && lists(".jpeg") && lists(".bmp"), "the formats decoded");
		assert_equal(false, lists(".gif"), "and no other");
	}
}

void register_sdl_image_tests(test_registry& tests)
{
	tests.add("Should decode a PNG with its alpha straight"s, should_decode_a_png_with_its_alpha_straight);
	tests.add("Should decode a BMP with an alpha mask"s, should_decode_a_bmp_with_an_alpha_mask);
	tests.add("Should decode a JPEG and turn it upright"s, should_decode_a_jpeg_and_turn_it_upright);
	tests.add("Should probe an image without decoding it"s, should_probe_an_image_without_decoding_it);
	tests.add("Should reduce and bound an image as asked"s, should_reduce_and_bound_an_image_as_asked);
	tests.add("Should tell corrupt, unsupported and missing images apart"s,
	          should_tell_corrupt_unsupported_and_missing_images_apart);
}
