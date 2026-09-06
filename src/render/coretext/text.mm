// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Text set by CoreText + CoreGraphics on macOS, the counterpart of the DirectWrite engine on Windows and the
// Pango engine on Linux. CoreText handles font matching, fallback, shaping, wrapping and line metrics; CoreGraphics
// rasterises each glyph into an 8-bit alpha coverage bitmap cached and blended into software_canvas.

#include "libdesktop/render.h"
#include "libdesktop/render/software.h"

#include "../font_families.h"

#import <CoreFoundation/CoreFoundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
	constexpr size_t face_count = 7;
	constexpr size_t max_cached_layouts = 512;

	core::cspan g_icon_font_bytes;
	std::string g_icon_font_installed_family;

	std::recursive_mutex& text_lock()
	{
		static std::recursive_mutex m;
		return m;
	}

	using text_guard = std::lock_guard<std::recursive_mutex>;

	struct cf_release
	{
		CFTypeRef ref = nullptr;
		~cf_release()
		{
			if (ref) ::CFRelease(ref);
		}
	};

	NSString* ns_string(const std::string_view text)
	{
		if (text.empty()) return @"";
		NSString* s = [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
		return s ? s : @"";
	}

	std::string std_string(CFStringRef str)
	{
		if (!str) return {};
		if (const char* ptr = ::CFStringGetCStringPtr(str, kCFStringEncodingUTF8)) return ptr;
		const CFIndex length = ::CFStringGetLength(str);
		const CFIndex max_size = ::CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
		std::string out;
		out.resize_and_overwrite(static_cast<size_t>(max_size), [&](char* const buf, const size_t cap) noexcept
		{
			if (!::CFStringGetCString(str, buf, static_cast<CFIndex>(cap), kCFStringEncodingUTF8)) return 0uz;
			return std::strlen(buf);
		});
		return out;
	}

	// Maps a UTF-8 byte index in text to a UTF-16 code-unit index (as CFString / NSString / CoreText use).
	size_t utf8_to_utf16_offset(const std::string_view text, const size_t utf8_offset)
	{
		const size_t limit = std::min(utf8_offset, text.size());
		size_t utf16 = 0;
		auto it = text.begin();
		const auto end = text.begin() + static_cast<ptrdiff_t>(limit);
		while (it < end)
		{
			const auto start = it;
			const char32_t cp = core::pop_utf8_char(it, end);
			if (it == start) break;
			utf16 += cp > 0xFFFFu ? 2u : 1u;
		}
		return utf16;
	}

	// Maps each UTF-16 code unit index back to its starting UTF-8 byte offset (for highlight spans).
	std::vector<size_t> build_utf16_to_utf8_map(const std::string_view text)
	{
		std::vector<size_t> map;
		map.reserve(text.size() + 1);
		auto it = text.begin();
		const auto end = text.end();
		while (it < end)
		{
			const auto start = it;
			const size_t byte_index = static_cast<size_t>(start - text.begin());
			const char32_t cp = core::pop_utf8_char(it, end);
			if (it == start) break;
			map.push_back(byte_index);
			if (cp > 0xFFFFu) map.push_back(byte_index);
		}
		map.push_back(text.size());
		return map;
	}

	bool is_multiline(const render::text_style style)
	{
		return style == render::text_style::multiline || style == render::text_style::multiline_center;
	}

	int align_offset(const render::text_style style, const int box_w, const int line_w)
	{
		switch (style)
		{
		case render::text_style::single_line_center:
		case render::text_style::multiline_center: return (box_w - line_w) / 2;
		case render::text_style::single_line_far: return box_w - line_w;
		default: return 0;
		}
	}

	core::color glyph_color(const core::color base, const size_t byte_offset,
	                        const std::span<const render::text_highlight_t> highlights)
	{
		for (const auto& h : highlights)
		{
			if (byte_offset >= h.offset && byte_offset < h.offset + h.length) return h.clr;
		}
		return base;
	}

	// Converts a CSS numeric weight (100-900) to CoreText's [-1.0, 1.0] kCTFontWeightTrait scale.
	CGFloat ct_weight_from_css(const int weight)
	{
		if (weight <= 100) return -0.8;
		if (weight <= 200) return -0.6;
		if (weight <= 300) return -0.4;
		if (weight <= 400) return 0.0;
		if (weight <= 500) return 0.23;
		if (weight <= 600) return 0.3;
		if (weight <= 700) return 0.4;
		if (weight <= 800) return 0.56;
		return 0.62;
	}

	struct glyph_raster
	{
		render::glyph_bitmap_ptr bitmap;
		// From pen position right to raster left edge, and from baseline up to raster top.
		int left = 0;
		int top = 0;
	};

	struct font_metrics_px
	{
		int line_height = 16;
		int baseline = 12;
	};

	font_metrics_px metrics_of(CTFontRef font)
	{
		if (!font) return {};
		const CGFloat ascent = ::CTFontGetAscent(font);
		const CGFloat descent = ::CTFontGetDescent(font);
		const CGFloat leading = ::CTFontGetLeading(font);
		const int base = std::max(1, static_cast<int>(std::ceil(ascent + leading * 0.5)));
		const int height = std::max(base + 1, static_cast<int>(std::ceil(ascent + descent + leading)));
		return {height, base};
	}

	CTFontRef create_ct_font(const std::string_view family, const int px, const int weight = 400,
	                         const bool italic = false)
	{
		const CGFloat size = static_cast<CGFloat>(std::max(1, px));
		CTFontRef font = nullptr;

		if (!family.empty())
		{
			CFStringRef name =
				::CFStringCreateWithBytes(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(family.data()),
			                              static_cast<CFIndex>(family.size()), kCFStringEncodingUTF8, false);
			if (name)
			{
				const cf_release name_guard{name};
				if (weight != 400 || italic)
				{
					NSMutableDictionary* traits = [NSMutableDictionary dictionary];
					if (weight != 400) traits[(__bridge id)kCTFontWeightTrait] = @(ct_weight_from_css(weight));
					if (italic)
						traits[(__bridge id)kCTFontSymbolicTrait] = @(static_cast<uint32_t>(kCTFontTraitItalic));
					NSDictionary* attrs = @{
						(__bridge id)kCTFontFamilyNameAttribute : (__bridge NSString*)name,
						(__bridge id)kCTFontTraitsAttribute : traits,
					};
					CTFontDescriptorRef desc = ::CTFontDescriptorCreateWithAttributes((__bridge CFDictionaryRef)attrs);
					if (desc)
					{
						font = ::CTFontCreateWithFontDescriptor(desc, size, nullptr);
						::CFRelease(desc);
					}
				}
				if (!font) font = ::CTFontCreateWithName(name, size, nullptr);
			}
		}

		if (!font) font = ::CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, size, nullptr);
		return font;
	}

	class text_stack final
	{
	public:
		uint64_t glyph_hits = 0;

		static text_stack& get()
		{
			static auto* const instance = new text_stack();
			return *instance;
		}

		const std::string& icon_family()
		{
			if (!g_icon_font_installed_family.empty()) return g_icon_font_installed_family;
			if (!_icon_font_tried && g_icon_font_bytes.size > 0)
			{
				_icon_font_tried = true;
				register_icon_font();
			}
			return _icon_family;
		}

		CTFontRef create_icon_font(const int px)
		{
			const auto& family = icon_family();
			if (g_icon_font_installed_family.empty() && _icon_descriptor)
				return ::CTFontCreateWithFontDescriptor(_icon_descriptor, static_cast<CGFloat>(std::max(1, px)),
				                                        nullptr);
			if (!family.empty()) return create_ct_font(family, px);
			return nullptr;
		}

		const glyph_raster& raster(CTFontRef font, CGGlyph glyph)
		{
			if (!font || glyph == 0) return _empty;
			const glyph_key key{font, glyph};
			if (const auto found = _glyphs.find(key); found != _glyphs.end())
			{
				++glyph_hits;
				return found->second;
			}

			core::bump(render::software_perf.glyph_misses);
			if (_glyphs.size() >= 8192) clear_glyphs();

			if (_held_fonts.insert(font).second) ::CFRetain(font);

			CGRect bbox = CGRectZero;
			::CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationDefault, &glyph, &bbox, 1);

			glyph_raster result;
			if (bbox.size.width > 0.0 && bbox.size.height > 0.0)
			{
				const int min_x = static_cast<int>(std::floor(bbox.origin.x)) - 1;
				const int min_y = static_cast<int>(std::floor(bbox.origin.y)) - 1;
				const int max_x = static_cast<int>(std::ceil(bbox.origin.x + bbox.size.width)) + 1;
				const int max_y = static_cast<int>(std::ceil(bbox.origin.y + bbox.size.height)) + 1;
				const int w = std::clamp(max_x - min_x, 1, 512);
				const int h = std::clamp(max_y - min_y, 1, 512);

				auto bitmap = std::make_shared<render::glyph_bitmap>();
				bitmap->extent = {w, h};
				bitmap->coverage.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);

				CGColorSpaceRef gray = ::CGColorSpaceCreateDeviceGray();
				if (gray)
				{
					const cf_release gray_guard{gray};
					CGContextRef ctx =
						::CGBitmapContextCreate(bitmap->coverage.data(), static_cast<size_t>(w), static_cast<size_t>(h),
					                            8, static_cast<size_t>(w), gray, kCGImageAlphaNone);
					if (ctx)
					{
						const cf_release ctx_guard{ctx};
						::CGContextSetAllowsAntialiasing(ctx, true);
						::CGContextSetShouldAntialias(ctx, true);
						::CGContextSetAllowsFontSmoothing(ctx, false);
						::CGContextSetGrayFillColor(ctx, 1.0, 1.0);
						const CGPoint pos = CGPointMake(-static_cast<CGFloat>(min_x), -static_cast<CGFloat>(min_y));
						::CTFontDrawGlyphs(font, &glyph, &pos, 1, ctx);
					}
				}

				result.bitmap = std::move(bitmap);
				result.left = min_x;
				result.top = max_y;
			}

			auto [it, _] = _glyphs.emplace(key, std::move(result));
			return it->second;
		}

	private:
		struct glyph_key
		{
			CTFontRef font = nullptr;
			CGGlyph glyph = 0;
			bool operator==(const glyph_key&) const = default;
		};

		struct glyph_key_hash
		{
			size_t operator()(const glyph_key& k) const noexcept
			{
				return std::hash<const void*>{}(k.font) ^ (static_cast<size_t>(k.glyph) * 0x9e3779b9u);
			}
		};

		std::unordered_map<glyph_key, glyph_raster, glyph_key_hash> _glyphs;
		std::unordered_set<CTFontRef> _held_fonts;
		std::string _icon_family;
		CTFontDescriptorRef _icon_descriptor = nullptr;
		bool _icon_font_tried = false;
		const glyph_raster _empty;

		void clear_glyphs()
		{
			_glyphs.clear();
			for (CTFontRef f : _held_fonts) ::CFRelease(f);
			_held_fonts.clear();
		}

		void register_icon_font()
		{
			CFDataRef data = ::CFDataCreate(kCFAllocatorDefault, g_icon_font_bytes.data,
			                                static_cast<CFIndex>(g_icon_font_bytes.size));
			if (!data) return;
			const cf_release data_guard{data};

			CFArrayRef descriptors = ::CTFontManagerCreateFontDescriptorsFromData(data);
			if (descriptors && ::CFArrayGetCount(descriptors) > 0)
			{
				const auto* const desc = static_cast<CTFontDescriptorRef>(::CFArrayGetValueAtIndex(descriptors, 0));
				if (_icon_descriptor) ::CFRelease(_icon_descriptor);
				_icon_descriptor = desc;
				::CFRetain(_icon_descriptor);
				if (CFTypeRef family = ::CTFontDescriptorCopyAttribute(desc, kCTFontFamilyNameAttribute))
				{
					if (::CFGetTypeID(family) == ::CFStringGetTypeID())
						_icon_family = std_string(static_cast<CFStringRef>(family));
					::CFRelease(family);
				}
			}
			if (descriptors) ::CFRelease(descriptors);
		}
	};

	struct shaped_glyph
	{
		render::glyph_bitmap_ptr bitmap;
		int x = 0;
		int y = 0;
		size_t byte_offset = 0;
	};

	struct placed_layout
	{
		core::sizei extent;
		std::vector<shaped_glyph> glyphs;
		core::recti text_box;
		bool valid = false;
	};

	struct line_entry
	{
		CTLineRef line = nullptr;
		int width = 0;
		int ascent = 0;
		int descent = 0;
		int height = 0;
		int y = 0;
	};

	std::vector<line_entry> break_lines(NSAttributedString* attr_str, const render::text_style style,
	                                    const int width_limit, const font_metrics_px default_metrics)
	{
		std::vector<line_entry> lines;
		if (!attr_str || attr_str.length == 0) return lines;

		const double wrap_w = is_multiline(style) && width_limit > 0 ? static_cast<double>(width_limit) : 1.0e9;
		CTTypesetterRef typesetter = ::CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)attr_str);
		if (!typesetter) return lines;
		const cf_release ts_guard{typesetter};

		const CFIndex total = static_cast<CFIndex>(attr_str.length);
		CFIndex index = 0;
		int y = 0;

		while (index < total)
		{
			CFIndex count = ::CTTypesetterSuggestLineBreak(typesetter, index, wrap_w);
			if (count <= 0) count = 1;

			CTLineRef line = ::CTTypesetterCreateLine(typesetter, CFRangeMake(index, count));
			if (!line) break;

			CGFloat ascent = 0.0;
			CGFloat descent = 0.0;
			CGFloat leading = 0.0;
			const double width = ::CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
			const int asc = std::max(default_metrics.baseline, static_cast<int>(std::ceil(ascent + leading * 0.5)));
			const int desc = std::max(0, static_cast<int>(std::ceil(descent + leading * 0.5)));
			const int line_h = std::max(default_metrics.line_height, asc + desc);

			lines.push_back({line, static_cast<int>(std::ceil(width)), asc, desc, line_h, y});
			y += line_h;
			index += count;
		}

		return lines;
	}

	void release_lines(std::vector<line_entry>& lines)
	{
		for (auto& l : lines)
		{
			if (l.line) ::CFRelease(l.line);
		}
		lines.clear();
	}

	NSAttributedString* make_attributed(const std::string_view text, CTFontRef font, const bool underline,
	                                    const bool strikeout)
	{
		NSMutableDictionary* attrs = [NSMutableDictionary dictionary];
		if (font) attrs[(__bridge id)kCTFontAttributeName] = (__bridge id)font;
		if (underline) attrs[(__bridge id)kCTUnderlineStyleAttributeName] = @(kCTUnderlineStyleSingle);
		if (strikeout) attrs[@"NSStrikethrough"] = @(1);
		return [[NSAttributedString alloc] initWithString:ns_string(text) attributes:attrs];
	}

	core::sizei measure_string(const std::string_view text, CTFontRef font, const font_metrics_px metrics,
	                           const render::text_style style, const int width_limit)
	{
		if (text.empty()) return {};
		@autoreleasepool
		{
			NSAttributedString* attr = make_attributed(text, font, false, false);
			auto lines = break_lines(attr, style, width_limit, metrics);
			int max_w = 0;
			int total_h = 0;
			for (const auto& l : lines)
			{
				max_w = std::max(max_w, l.width);
				total_h = l.y + l.height;
			}
			release_lines(lines);
			return {max_w, std::max(total_h, metrics.line_height)};
		}
	}

	const placed_layout& place_string(const std::string_view text, CTFontRef font, const font_metrics_px metrics,
	                                  const bool underline, const bool strikeout, const render::text_style style,
	                                  const core::sizei extent, placed_layout& cache)
	{
		if (cache.valid && cache.extent == extent) return cache;
		cache.extent = extent;
		cache.glyphs.clear();
		cache.text_box = {};
		cache.valid = true;
		if (text.empty() || extent.cx <= 0 || extent.cy <= 0) return cache;

		@autoreleasepool
		{
			const auto utf16_to_utf8 = build_utf16_to_utf8_map(text);
			NSAttributedString* attr = make_attributed(text, font, underline, strikeout);
			auto lines = break_lines(attr, style, extent.cx, metrics);
			if (lines.empty()) return cache;

			const int total_h = lines.back().y + lines.back().height;
			const int top_offset = total_h < extent.cy ? (extent.cy - total_h) / 2 : 0;
			const bool overflows = total_h > extent.cy;

			auto& stack = text_stack::get();
			int box_left = INT_MAX;
			int box_right = INT_MIN;

			for (size_t li = 0; li < lines.size(); ++li)
			{
				const auto& l = lines[li];
				if (li > 0 && overflows && l.y + l.height > extent.cy) break;

				const int line_left = align_offset(style, extent.cx, l.width);
				const int baseline_y = top_offset + l.y + l.ascent;
				box_left = std::min(box_left, line_left);
				box_right = std::max(box_right, line_left + l.width);

				CFArrayRef runs = ::CTLineGetGlyphRuns(l.line);
				const CFIndex run_count = runs ? ::CFArrayGetCount(runs) : 0;

				for (CFIndex ri = 0; ri < run_count; ++ri)
				{
					const auto* const run = static_cast<CTRunRef>(::CFArrayGetValueAtIndex(runs, ri));
					const CFIndex glyph_count = ::CTRunGetGlyphCount(run);
					if (glyph_count <= 0) continue;

					CFDictionaryRef run_attrs = ::CTRunGetAttributes(run);
					auto* run_font =
						run_attrs ? static_cast<CTFontRef>(::CFDictionaryGetValue(run_attrs, kCTFontAttributeName))
						          : font;
					if (!run_font) run_font = font;

					std::vector<CGGlyph> glyphs(static_cast<size_t>(glyph_count));
					std::vector<CGPoint> positions(static_cast<size_t>(glyph_count));
					std::vector<CGSize> advances(static_cast<size_t>(glyph_count));
					std::vector<CFIndex> indices(static_cast<size_t>(glyph_count));
					const CFRange all = CFRangeMake(0, glyph_count);
					::CTRunGetGlyphs(run, all, glyphs.data());
					::CTRunGetPositions(run, all, positions.data());
					::CTRunGetAdvances(run, all, advances.data());
					::CTRunGetStringIndices(run, all, indices.data());

					for (CFIndex gi = 0; gi < glyph_count; ++gi)
					{
						const int pen_end = static_cast<int>(std::ceil(positions[gi].x + advances[gi].width));
						if (l.width > extent.cx && pen_end > extent.cx) continue;

						const auto& g = stack.raster(run_font, glyphs[gi]);
						if (!g.bitmap) continue;

						const size_t u16 = static_cast<size_t>(std::max<CFIndex>(0, indices[gi]));
						const size_t byte_off =
							u16 < utf16_to_utf8.size() ? utf16_to_utf8[u16] : text.size();

						cache.glyphs.push_back(
							{g.bitmap, line_left + static_cast<int>(std::lround(positions[gi].x)) + g.left,
						     baseline_y - static_cast<int>(std::lround(positions[gi].y)) - g.top, byte_off});
					}
				}
			}

			if (box_left < box_right) cache.text_box = {box_left, top_offset, box_right, top_offset + total_h};
			release_lines(lines);
		}

		return cache;
	}

	void publish_glyph_hits()
	{
		auto& stack = text_stack::get();
		if (stack.glyph_hits) core::bump(render::software_perf.glyph_hits, std::exchange(stack.glyph_hits, 0));
	}

	class coretext_text_layout final : public render::text_layout
	{
	public:
		CTFontRef _font = nullptr;
		font_metrics_px _metrics;
		bool _underline = false;
		bool _strikeout = false;
		std::string _text;
		render::text_style _style = render::text_style::single_line;
		placed_layout _placed;

		coretext_text_layout(CTFontRef font, const font_metrics_px metrics, const bool underline,
		                     const bool strikeout) :
			text_layout(render::resource_backend::coretext), _font(font), _metrics(metrics), _underline(underline),
			_strikeout(strikeout)
		{
			if (_font) ::CFRetain(_font);
		}

		~coretext_text_layout() override
		{
			if (_font) ::CFRelease(_font);
		}

		void update(const std::string_view text, const render::text_style style) override
		{
			const text_guard guard(text_lock());
			if (_text == text && _style == style) return;
			_text = text;
			_style = style;
			_placed.valid = false;
		}

		core::sizei measure_text(const int cx, const int) override
		{
			const text_guard guard(text_lock());
			return measure_string(_text, _font, _metrics, _style, cx);
		}

		std::vector<int> offset_xs(const std::span<const size_t> utf8_offsets, const int cx, const int) override
		{
			const text_guard guard(text_lock());
			std::vector<int> result;
			result.reserve(utf8_offsets.size());
			if (_text.empty())
			{
				result.assign(utf8_offsets.size(), 0);
				return result;
			}

			@autoreleasepool
			{
				NSAttributedString* attr = make_attributed(_text, _font, _underline, _strikeout);
				auto lines = break_lines(attr, _style, cx, _metrics);
				CTLineRef line = lines.empty() ? nullptr : lines.front().line;
				for (const size_t byte_off : utf8_offsets)
				{
					const CFIndex u16 = static_cast<CFIndex>(utf8_to_utf16_offset(_text, byte_off));
					const CGFloat x = line ? ::CTLineGetOffsetForStringIndex(line, u16, nullptr) : 0.0;
					result.push_back(static_cast<int>(std::lround(x)));
				}
				release_lines(lines);
			}
			return result;
		}
	};

	class coretext_text_engine final
	{
		struct face_font
		{
			CTFontRef font = nullptr;
			font_metrics_px metrics;
			bool underline = false;
			bool strikeout = false;
		};

		struct layout_key
		{
			std::string text;
			render::font_face face{};
			render::text_style style{};
			bool operator==(const layout_key&) const = default;
		};

		struct layout_key_view
		{
			std::string_view text;
			render::font_face face{};
			render::text_style style{};
		};

		struct layout_key_hash
		{
			using is_transparent = void;

			static size_t compute(const std::string_view text, const render::font_face f,
			                      const render::text_style s) noexcept
			{
				auto h = std::hash<std::string_view>{}(text);
				h ^= static_cast<size_t>(f) * 0x9e3779b97f4a7c15ull + 0x9e3779b9u + (h << 6) + (h >> 2);
				h ^= static_cast<size_t>(s) * 0x517cc1b727220a95ull + 0x9e3779b9u + (h << 6) + (h >> 2);
				return h;
			}

			size_t operator()(const layout_key& k) const noexcept { return compute(k.text, k.face, k.style); }
			size_t operator()(const layout_key_view& k) const noexcept { return compute(k.text, k.face, k.style); }
		};

		struct layout_key_eq
		{
			using is_transparent = void;
			bool operator()(const layout_key& a, const layout_key& b) const noexcept { return a == b; }
			bool operator()(const layout_key& a, const layout_key_view& b) const noexcept
			{
				return a.face == b.face && a.style == b.style && a.text == b.text;
			}
			bool operator()(const layout_key_view& a, const layout_key& b) const noexcept
			{
				return a.face == b.face && a.style == b.style && a.text == b.text;
			}
		};

		struct cached_layout
		{
			uint64_t used = 0;
			placed_layout placed;
		};

		int _base_font_size = render::default_font_size;
		std::array<face_font, face_count> _faces{};
		std::unordered_map<int, face_font> _custom_faces;
		bool _faces_built = false;
		std::unordered_map<layout_key, cached_layout, layout_key_hash, layout_key_eq> _layouts;
		uint64_t _clock = 0;

		void free_faces()
		{
			for (auto& f : _faces)
			{
				if (f.font) ::CFRelease(f.font);
				f = {};
			}
			for (auto& [_, f] : _custom_faces)
			{
				if (f.font) ::CFRelease(f.font);
			}
			_custom_faces.clear();
			_layouts.clear();
			_faces_built = false;
		}

		void build_faces()
		{
			free_faces();
			const std::string sans = "Helvetica Neue";
			const std::string mono = "Menlo";
			const auto base = _base_font_size;

			const auto set = [&](const render::font_face face, const std::string_view family, const int px)
			{
				auto& f = _faces[static_cast<size_t>(face)];
				f.font = create_ct_font(family, px);
				f.metrics = metrics_of(f.font);
			};

			set(render::font_face::dialog, sans, base);
			set(render::font_face::code, mono, base * 4 / 5);
			set(render::font_face::title, sans, base * 3 / 2);
			set(render::font_face::mega, sans, base * 9 / 4);
			auto set_icon = [&](const render::font_face face, const int px)
			{
				auto& f = _faces[static_cast<size_t>(face)];
				f.font = text_stack::get().create_icon_font(px);
				if (!f.font) f.font = create_ct_font(sans, px);
				f.metrics = metrics_of(f.font);
			};
			set_icon(render::font_face::icons, core::mul_div(base, 11, 10));
			set_icon(render::font_face::small_icons, core::mul_div(base, 110, 160));
			_faces_built = true;
		}

		const face_font& face(const render::font_face f)
		{
			if (!_faces_built) build_faces();

			render::font_desc custom;
			if (render::detail::custom_font_description(f, custom))
			{
				const int key = static_cast<int>(f);
				auto [it, inserted] = _custom_faces.try_emplace(key);
				if (inserted)
				{
					const auto family = custom.family.empty() ? std::string("Helvetica Neue") : custom.family;
					it->second.font = create_ct_font(family, custom.size, custom.weight, custom.italic);
					it->second.metrics = metrics_of(it->second.font);
					it->second.underline = custom.underline;
					it->second.strikeout = custom.strikeout;
					if (custom.cell_size && it->second.metrics.line_height > 0 &&
					    it->second.metrics.line_height != custom.size)
					{
						const int req = std::max(1, custom.size);
						const int adj = std::max(1, core::round(static_cast<double>(req) * req /
						                                        it->second.metrics.line_height));
						if (it->second.font) ::CFRelease(it->second.font);
						it->second.font = create_ct_font(family, adj, custom.weight, custom.italic);
						it->second.metrics = metrics_of(it->second.font);
					}
				}
				return it->second;
			}

			const auto i = static_cast<size_t>(f);
			return _faces[i < face_count && _faces[i].font ? i : static_cast<size_t>(render::font_face::dialog)];
		}

		void trim_layouts()
		{
			std::vector<uint64_t> stamps;
			stamps.reserve(_layouts.size());
			for (const auto& [_, entry] : _layouts) stamps.push_back(entry.used);
			const auto mid = stamps.begin() + static_cast<ptrdiff_t>(stamps.size() / 2);
			std::ranges::nth_element(stamps, mid);
			const auto cutoff = *mid;
			std::erase_if(_layouts, [cutoff](const auto& kv) { return kv.second.used <= cutoff; });
		}

		cached_layout& layout_for(const render::font_face f, const std::string_view text,
		                          const render::text_style style)
		{
			if (const auto found = _layouts.find(layout_key_view{text, f, style}); found != _layouts.end())
			{
				core::bump(render::software_perf.layout_hits);
				found->second.used = ++_clock;
				return found->second;
			}
			core::bump(render::software_perf.layout_misses);
			if (_layouts.size() >= max_cached_layouts) trim_layouts();
			auto& entry = _layouts[layout_key{std::string(text), f, style}];
			entry.used = ++_clock;
			return entry;
		}

	public:
		explicit coretext_text_engine(const int base_font_size) : _base_font_size(base_font_size) {}

		~coretext_text_engine()
		{
			const text_guard guard(text_lock());
			free_faces();
		}

		void base_font_size(const int size)
		{
			const text_guard guard(text_lock());
			if (_base_font_size == size) return;
			_base_font_size = size;
			free_faces();
		}

		core::sizei measure_text(const std::string_view text, const render::font_face f, const render::text_style style,
		                         const int cx, const int)
		{
			if (text.empty()) return {};
			const text_guard guard(text_lock());
			const auto& ff = face(f);
			return measure_string(text, ff.font, ff.metrics, style, cx);
		}

		int text_line_height(const render::font_face f)
		{
			const text_guard guard(text_lock());
			return face(f).metrics.line_height;
		}

		int text_baseline(const render::font_face f)
		{
			const text_guard guard(text_lock());
			return face(f).metrics.baseline;
		}

		render::text_layout_ptr create_text_layout(const render::font_face f)
		{
			const text_guard guard(text_lock());
			const auto& ff = face(f);
			return std::make_shared<coretext_text_layout>(ff.font, ff.metrics, ff.underline, ff.strikeout);
		}

		void draw_text(const render::text_bg_fn draw_bg, render::software_canvas& canvas, const std::string_view text,
		               const core::recti bounds, const render::font_face f, const render::text_style style,
		               const core::color c, const core::color bg)
		{
			draw_text(draw_bg, canvas, text, {}, bounds, f, style, c, bg);
		}

		void draw_text(const render::text_bg_fn draw_bg, render::software_canvas& canvas, const std::string_view text,
		               const std::span<const render::text_highlight_t> highlights, const core::recti bounds,
		               const render::font_face f, const render::text_style style, const core::color c,
		               const core::color bg)
		{
			if (text.empty()) return;
			const text_guard guard(text_lock());
			const auto& ff = face(f);
			auto& entry = layout_for(f, text, style);
			const auto& placed =
				place_string(text, ff.font, ff.metrics, ff.underline, ff.strikeout, style, bounds.extent(), entry.placed);
			if (bg.a > 0.0f && !placed.text_box.is_empty())
				draw_bg(placed.text_box.offset(bounds.top_left()).inflate(2), bg);
			for (const auto& g : placed.glyphs)
			{
				canvas.blend_glyph(bounds.left + g.x, bounds.top + g.y, g.bitmap->coverage.data(), g.bitmap->extent,
				                   glyph_color(c, g.byte_offset, highlights));
			}
			publish_glyph_hits();
		}

		void draw_text(const render::text_bg_fn draw_bg, render::software_canvas& canvas,
		               const render::text_layout_ptr& layout, const core::recti bounds, const core::color c,
		               const core::color bg)
		{
			auto* const t =
				render::resource_cast<coretext_text_layout, render::resource_backend::coretext>(layout.get());
			if (!t || t->_text.empty()) return;
			const text_guard guard(text_lock());
			const auto& placed = place_string(t->_text, t->_font, t->_metrics, t->_underline, t->_strikeout, t->_style,
			                                  bounds.extent(), t->_placed);
			if (bg.a > 0.0f && !placed.text_box.is_empty())
				draw_bg(placed.text_box.offset(bounds.top_left()).inflate(2), bg);
			for (const auto& g : placed.glyphs)
				canvas.blend_glyph(bounds.left + g.x, bounds.top + g.y, g.bitmap->coverage.data(), g.bitmap->extent, c);
			publish_glyph_hits();
		}

		bool place_text(const render::text_bg_fn draw_bg, const std::string_view text,
		                const std::span<const render::text_highlight_t> highlights, const core::recti bounds,
		                const render::font_face f, const render::text_style style, const core::color c,
		                const core::color bg, render::placed_glyphs& glyphs)
		{
			if (text.empty()) return true;
			const text_guard guard(text_lock());
			const auto& ff = face(f);
			auto& entry = layout_for(f, text, style);
			const auto& placed =
				place_string(text, ff.font, ff.metrics, ff.underline, ff.strikeout, style, bounds.extent(), entry.placed);
			if (bg.a > 0.0f && !placed.text_box.is_empty())
				draw_bg(placed.text_box.offset(bounds.top_left()).inflate(2), bg);
			for (const auto& g : placed.glyphs)
			{
				glyphs.push_back(
					{g.bitmap, {bounds.left + g.x, bounds.top + g.y}, glyph_color(c, g.byte_offset, highlights)});
			}
			publish_glyph_hits();
			return true;
		}

		bool place_text(const render::text_bg_fn draw_bg, const render::text_layout_ptr& layout,
		                const core::recti bounds, const core::color c, const core::color bg,
		                render::placed_glyphs& glyphs)
		{
			auto* const t =
				render::resource_cast<coretext_text_layout, render::resource_backend::coretext>(layout.get());
			if (!t || t->_text.empty()) return true;
			const text_guard guard(text_lock());
			const auto& placed = place_string(t->_text, t->_font, t->_metrics, t->_underline, t->_strikeout, t->_style,
			                                  bounds.extent(), t->_placed);
			if (bg.a > 0.0f && !placed.text_box.is_empty())
				draw_bg(placed.text_box.offset(bounds.top_left()).inflate(2), bg);
			for (const auto& g : placed.glyphs) glyphs.push_back({g.bitmap, {bounds.left + g.x, bounds.top + g.y}, c});
			publish_glyph_hits();
			return true;
		}

		bool any_thread() const { return true; }
	};

	std::vector<uint8_t> dilate(const std::vector<uint8_t>& coverage, const int width, const int height,
	                            const int radius)
	{
		std::vector<uint8_t> across(coverage.size());
		std::vector<uint8_t> result(coverage.size());

		for (int y = 0; y < height; ++y)
		{
			const auto* const row = coverage.data() + static_cast<size_t>(y) * width;
			auto* const out = across.data() + static_cast<size_t>(y) * width;
			for (int x = 0; x < width; ++x)
			{
				uint8_t m = 0;
				for (int dx = std::max(0, x - radius); dx <= std::min(width - 1, x + radius); ++dx)
					m = std::max(m, row[dx]);
				out[x] = m;
			}
		}

		for (int y = 0; y < height; ++y)
		{
			auto* const out = result.data() + static_cast<size_t>(y) * width;
			for (int x = 0; x < width; ++x)
			{
				uint8_t m = 0;
				for (int dy = std::max(0, y - radius); dy <= std::min(height - 1, y + radius); ++dy)
					m = std::max(m, across[static_cast<size_t>(dy) * width + x]);
				out[x] = m;
			}
		}

		return result;
	}
}

void render::set_icon_font(const core::cspan font_bytes)
{
	const text_guard guard(text_lock());
	g_icon_font_bytes = font_bytes;
	g_icon_font_installed_family.clear();
}

void render::set_icon_font_family(const std::string_view family)
{
	const text_guard guard(text_lock());
	g_icon_font_bytes = {};
	g_icon_font_installed_family = family;
}

std::string render::detail::installed_font_family(const std::string_view family)
{
	if (family.empty()) return {};
	const text_guard guard(text_lock());
	@autoreleasepool
	{
		CFArrayRef families = ::CTFontManagerCopyAvailableFontFamilyNames();
		if (!families) return {};
		const cf_release families_guard{families};

		const CFIndex count = ::CFArrayGetCount(families);
		for (CFIndex i = 0; i < count; ++i)
		{
			const auto* const name = static_cast<CFStringRef>(::CFArrayGetValueAtIndex(families, i));
			const std::string candidate = std_string(name);
			if (core::icmp(candidate, family) == 0) return candidate;
		}
		return {};
	}
}

std::string render::detail::generic_font_family(const std::string_view generic)
{
	if (generic == "serif") return "Times New Roman";
	if (generic == "sans-serif" || generic == "system-ui") return "Helvetica Neue";
	if (generic == "monospace") return "Menlo";
	if (generic == "cursive") return "Apple Chancery";
	if (generic == "fantasy") return "Papyrus";
	if (generic == "emoji") return "Apple Color Emoji";
	if (generic == "math") return "STIX Two Math";
	return "Helvetica Neue";
}

render::software_text_engine_ptr render::create_text_engine(const int base_font_size)
{
	return render::make_software_text_engine<coretext_text_engine>(base_font_size);
}

core::const_surface_ptr render::create_icon_surface(const char32_t ch)
{
	const text_guard guard(text_lock());
	static std::unordered_map<char32_t, core::const_surface_ptr> cache;
	if (const auto found = cache.find(ch); found != cache.end()) return found->second;

	auto surface = std::make_shared<core::surface>();
	constexpr int cxy = 160;
	if (!surface->alloc(cxy, cxy, core::pixel_format::bgra8, core::orientation::top_left)) return surface;
	surface->make_blank();

	CTFontRef font = text_stack::get().create_icon_font(core::mul_div(148, 11, 10));
	if (!font) return surface;
	const cf_release font_guard{font};

	std::string utf8;
	core::char32_to_utf8(std::back_inserter(utf8), static_cast<uint32_t>(ch));

	placed_layout placed;
	place_string(utf8, font, metrics_of(font), false, false, render::text_style::single_line_center, {cxy, cxy},
	             placed);
	for (const auto& g : placed.glyphs)
	{
		const auto& bitmap = *g.bitmap;
		for (int y = 0; y < bitmap.extent.cy; ++y)
		{
			const int dy = g.y + y;
			if (dy < 0 || dy >= cxy) continue;
			auto* const dst = surface->pixels_line(dy);
			for (int x = 0; x < bitmap.extent.cx; ++x)
			{
				const int dx = g.x + x;
				if (dx < 0 || dx >= cxy) continue;
				const uint8_t a = bitmap.coverage[static_cast<size_t>(y) * bitmap.extent.cx + x];
				if (a == 0) continue;
				auto* const p = dst + static_cast<ptrdiff_t>(dx) * 4;
				p[0] = 255;
				p[1] = 255;
				p[2] = 255;
				p[3] = std::max(a, p[3]);
			}
		}
	}

	cache[ch] = surface;
	return surface;
}

core::surface_ptr render::render_styled_text(const render::styled_text& spec)
{
	if (!std::isfinite(spec.font_px) || spec.font_px < 1.0f || spec.font_px > 2048.0f) return {};

	std::string full_text;
	struct run_span
	{
		size_t start = 0;
		size_t end = 0;
		const render::text_run* run = nullptr;
	};
	std::vector<run_span> spans;
	for (const auto& r : spec.runs)
	{
		const size_t start = full_text.size();
		full_text += r.text;
		spans.push_back({start, full_text.size(), &r});
	}
	if (full_text.find_first_not_of(" \t\r\n") == std::string::npos) return {};

	const text_guard guard(text_lock());
	@autoreleasepool
	{
		const std::string family = spec.font_family.empty() ? std::string("Arial") : spec.font_family;
		const int px = std::max(1, static_cast<int>(std::lround(spec.font_px)));

		NSMutableAttributedString* attr = [[NSMutableAttributedString alloc] init];
		for (const auto& r : spec.runs)
		{
			if (r.text.empty()) continue;
			CTFontRef f = create_ct_font(family, px, r.bold ? 700 : 400, r.italic);
			const cf_release f_guard{f};
			NSDictionary* d = f ? @{(__bridge id)kCTFontAttributeName : (__bridge id)f} : @{};
			[attr appendAttributedString:[[NSAttributedString alloc] initWithString:ns_string(r.text) attributes:d]];
		}
		if (attr.length == 0) return {};

		CTFontRef base_font = create_ct_font(family, px);
		const cf_release base_guard{base_font};
		const auto base_metrics = metrics_of(base_font);
		const auto style = spec.alignment == 0   ? render::text_style::multiline
		                   : spec.alignment == 2 ? render::text_style::single_line_far
		                                         : render::text_style::multiline_center;

		auto lines = break_lines(attr, render::text_style::multiline, spec.wrap_width, base_metrics);
		if (lines.empty()) return {};

		int box_w = 1;
		int box_h = 1;
		for (const auto& l : lines)
		{
			box_w = std::max(box_w, l.width);
			box_h = std::max(box_h, l.y + l.height);
		}

		const int margin = static_cast<int>(std::ceil(std::max(0.0f, spec.outline_px))) + 2;
		const int width = box_w + margin * 2;
		const int height = box_h + margin * 2;
		if (width <= 0 || height <= 0 || width > 8192 || height > 8192)
		{
			release_lines(lines);
			return {};
		}

		auto surface = std::make_shared<core::surface>();
		if (!surface->alloc(width, height, core::pixel_format::bgra8, core::orientation::top_left))
		{
			release_lines(lines);
			return {};
		}
		surface->make_blank();

		const auto utf16_to_utf8 = build_utf16_to_utf8_map(full_text);
		std::vector<uint8_t> mask(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
		struct colored_glyph
		{
			render::glyph_bitmap_ptr bitmap;
			int x = 0;
			int y = 0;
			core::color color;
		};
		std::vector<colored_glyph> drawn;
		auto& stack = text_stack::get();

		for (const auto& l : lines)
		{
			const int line_left = margin + align_offset(style, box_w, l.width);
			const int baseline_y = margin + l.y + l.ascent;
			CFArrayRef runs = ::CTLineGetGlyphRuns(l.line);
			const CFIndex run_count = runs ? ::CFArrayGetCount(runs) : 0;

			for (CFIndex ri = 0; ri < run_count; ++ri)
			{
				const auto* const run = static_cast<CTRunRef>(::CFArrayGetValueAtIndex(runs, ri));
				const CFIndex glyph_count = ::CTRunGetGlyphCount(run);
				if (glyph_count <= 0) continue;

				CFDictionaryRef run_attrs = ::CTRunGetAttributes(run);
				auto* run_font =
					run_attrs ? static_cast<CTFontRef>(::CFDictionaryGetValue(run_attrs, kCTFontAttributeName))
					          : base_font;
				if (!run_font) run_font = base_font;

				std::vector<CGGlyph> glyphs(static_cast<size_t>(glyph_count));
				std::vector<CGPoint> positions(static_cast<size_t>(glyph_count));
				std::vector<CFIndex> indices(static_cast<size_t>(glyph_count));
				const CFRange all = CFRangeMake(0, glyph_count);
				::CTRunGetGlyphs(run, all, glyphs.data());
				::CTRunGetPositions(run, all, positions.data());
				::CTRunGetStringIndices(run, all, indices.data());

				for (CFIndex gi = 0; gi < glyph_count; ++gi)
				{
					const auto& g = stack.raster(run_font, glyphs[gi]);
					if (!g.bitmap) continue;

					const size_t u16 = static_cast<size_t>(std::max<CFIndex>(0, indices[gi]));
					const size_t byte_off = u16 < utf16_to_utf8.size() ? utf16_to_utf8[u16] : full_text.size();
					uint32_t run_color = 0xFFFFFFFFu;
					for (const auto& s : spans)
					{
						if (byte_off >= s.start && byte_off < s.end)
						{
							run_color = s.run->color;
							break;
						}
					}

					const int gx = line_left + static_cast<int>(std::lround(positions[gi].x)) + g.left;
					const int gy = baseline_y - static_cast<int>(std::lround(positions[gi].y)) - g.top;
					drawn.push_back({g.bitmap, gx, gy, core::color(run_color)});

					for (int y = 0; y < g.bitmap->extent.cy; ++y)
					{
						const int dy = gy + y;
						if (dy < 0 || dy >= height) continue;
						for (int x = 0; x < g.bitmap->extent.cx; ++x)
						{
							const int dx = gx + x;
							if (dx < 0 || dx >= width) continue;
							auto& m = mask[static_cast<size_t>(dy) * width + dx];
							m = std::max(m, g.bitmap->coverage[static_cast<size_t>(y) * g.bitmap->extent.cx + x]);
						}
					}
				}
			}
		}
		release_lines(lines);

		render::software_canvas canvas(*surface);
		const int radius = static_cast<int>(std::lround(std::max(0.0f, spec.outline_px)));
		if (radius > 0)
		{
			const auto outline = dilate(mask, width, height, radius);
			canvas.blend_glyph(0, 0, outline.data(), {width, height}, core::color(spec.outline_color));
		}
		for (const auto& g : drawn)
			canvas.blend_glyph(g.x, g.y, g.bitmap->coverage.data(), g.bitmap->extent, g.color);

		return surface;
	}
}
