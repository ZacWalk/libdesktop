// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Windows half of the CPU software backend: the GDI present target (BitBlt, and
// UpdateLayeredWindow for layered popups) and the DirectWrite text engine that rasterises glyph alpha
// bitmaps and blends them into the canvas. The draw context itself is portable (software_context.cpp).

#include "libdesktop/render.h"
#include "libdesktop/platform/win32.h"
#include "internal.h"

#include "libdesktop/render/software.h"

//////////////////////////////////////////////////////////////////////////////////////////////
// gdi_present_target - the whole of what the software backend needs Windows for. A DIB section
// is a plain BGRA buffer that GDI is also willing to blit from, which is why the rasterizer can
// write into it directly and the present costs no copy.
//////////////////////////////////////////////////////////////////////////////////////////////

class gdi_present_target final : public render::software_present_target
{
	HWND _hwnd = nullptr;
	bool _layered = false;

	HDC _mem_dc = nullptr;
	HBITMAP _dib = nullptr;
	HGDIOBJ _old_bitmap = nullptr;
	uint8_t* _bits = nullptr;
	core::sizei _extent;

	// The device context held from begin_present to end_present: one GetDC for the frame.
	HDC _present_dc = nullptr;

	// UpdateLayeredWindow needs premultiplied alpha in its own DIB. It is kept across presents so a
	// layered window does not allocate a buffer, a DC and a DIB section on every frame.
	HDC _layered_dc = nullptr;
	HBITMAP _layered_dib = nullptr;
	HGDIOBJ _layered_old_bitmap = nullptr;
	uint8_t* _layered_bits = nullptr;
	core::sizei _layered_size;

public:
	gdi_present_target(const HWND hwnd, const bool layered) : _hwnd(hwnd), _layered(layered) {}

	~gdi_present_target() override { release_buffer(); }

	bool is_layered() const override { return _layered; }

	render::software_buffer acquire_buffer(const core::sizei extent) override
	{
		if (_dib && _extent == extent && _bits)
		{
			return {_bits, _extent, _extent.cx * 4, false};
		}

		release_buffer();

		if (extent.cx < 1 || extent.cy < 1)
		{
			return {};
		}

		BITMAPINFO bmi = {};
		bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bmi.bmiHeader.biWidth = extent.cx;
		bmi.bmiHeader.biHeight = -extent.cy; // top-down
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;

		_mem_dc = CreateCompatibleDC(nullptr);

		if (_mem_dc)
		{
			void* bits = nullptr;
			_dib = CreateDIBSection(_mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);

			if (_dib && bits)
			{
				_old_bitmap = SelectObject(_mem_dc, _dib);
				_bits = static_cast<uint8_t*>(bits);
				_extent = extent;
			}
			else
			{
				release_buffer();
			}
		}

		// A new DIB section starts blank, so what it replaced is gone and the context repaints the client.
		return {_bits, _extent, _extent.cx * 4, _bits != nullptr};
	}

	void release_buffer() override
	{
		if (_mem_dc)
		{
			if (_old_bitmap) SelectObject(_mem_dc, _old_bitmap);
			DeleteDC(_mem_dc);
			_mem_dc = nullptr;
			_old_bitmap = nullptr;
		}

		if (_dib)
		{
			DeleteObject(_dib);
			_dib = nullptr;
		}

		_bits = nullptr;
		_extent = {};

		free_layered_dib();
	}

	bool begin_present() override
	{
		if (!_bits || !_hwnd) return false;

		// A layered window is presented whole by UpdateLayeredWindow against the screen, so it
		// needs no device context of its own.
		if (_layered) return true;

		_present_dc = GetDC(_hwnd);
		return _present_dc != nullptr;
	}

	// The DIB section is the client from its own origin, so a region is the same rectangle in both.
	void present(const core::recti region) override
	{
		if (!_present_dc) return;

		BitBlt(_present_dc, region.left, region.top, region.width(), region.height(), _mem_dc, region.left, region.top,
		       SRCCOPY);
	}

	void end_present(const int layer_alpha) override
	{
		if (_present_dc)
		{
			ReleaseDC(_hwnd, _present_dc);
			_present_dc = nullptr;
			return;
		}

		if (_layered) present_layered(layer_alpha);
	}

private:
	void free_layered_dib()
	{
		if (_layered_dc)
		{
			if (_layered_old_bitmap) SelectObject(_layered_dc, _layered_old_bitmap);
			DeleteDC(_layered_dc);
			_layered_dc = nullptr;
			_layered_old_bitmap = nullptr;
		}

		if (_layered_dib)
		{
			DeleteObject(_layered_dib);
			_layered_dib = nullptr;
		}

		_layered_bits = nullptr;
		_layered_size = {};
	}

	void present_layered(const int layer_alpha)
	{
		if (!_bits || _extent.cx < 1 || _extent.cy < 1)
		{
			return;
		}

		if (!_layered_bits || _layered_size != _extent)
		{
			free_layered_dib();

			BITMAPINFO bmi = {};
			bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			bmi.bmiHeader.biWidth = _extent.cx;
			bmi.bmiHeader.biHeight = -_extent.cy;
			bmi.bmiHeader.biPlanes = 1;
			bmi.bmiHeader.biBitCount = 32;
			bmi.bmiHeader.biCompression = BI_RGB;

			_layered_dc = CreateCompatibleDC(nullptr);

			if (!_layered_dc)
			{
				return;
			}

			void* bits = nullptr;
			_layered_dib = CreateDIBSection(_layered_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);

			if (!_layered_dib || !bits)
			{
				free_layered_dib();
				return;
			}

			_layered_old_bitmap = SelectObject(_layered_dc, _layered_dib);
			_layered_bits = static_cast<uint8_t*>(bits);
			_layered_size = _extent;
		}

		// UpdateLayeredWindow requires premultiplied alpha.
		const auto* src = _bits;
		auto* dst = _layered_bits;

		for (auto i = 0; i < _extent.cx * _extent.cy; ++i, src += 4, dst += 4)
		{
			const auto a = src[3];
			dst[0] = static_cast<uint8_t>(src[0] * a / 255);
			dst[1] = static_cast<uint8_t>(src[1] * a / 255);
			dst[2] = static_cast<uint8_t>(src[2] * a / 255);
			dst[3] = a;
		}

		const auto screen_dc = GetDC(nullptr);

		if (!screen_dc)
		{
			return;
		}

		RECT wr = {};

		if (!GetWindowRect(_hwnd, &wr))
		{
			ReleaseDC(nullptr, screen_dc);
			return;
		}

		POINT pt_dst = {wr.left, wr.top};
		POINT pt_src = {0, 0};
		SIZE size = {_extent.cx, _extent.cy};
		BLENDFUNCTION bf = {AC_SRC_OVER, 0, static_cast<BYTE>(layer_alpha), AC_SRC_ALPHA};

		UpdateLayeredWindow(_hwnd, screen_dc, &pt_dst, &size, _layered_dc, &pt_src, 0, &bf, ULW_ALPHA);

		ReleaseDC(nullptr, screen_dc);
	}
};

//////////////////////////////////////////////////////////////////////////////////////////////
// software_text_renderer - IDWriteTextRenderer that alpha-blends glyphs into the canvas.
//////////////////////////////////////////////////////////////////////////////////////////////

class software_text_renderer final : public core::no_copy, public IDWriteTextRenderer
{
	// What the current draw goes to: bound by the engine before each call, so a renderer kept across
	// frames never holds on to a context or a canvas.
	render::software_canvas* _canvas = nullptr;
	font_renderer_ptr _font;
	int _spacing = 2;
	int _line_height = 0;
	int _base_line_height = 0;

	core::hash_map<uint64_t, render::glyph_bitmap_ptr> _glyph_cache;
	glyph_face_keys _glyph_keys;
	uint64_t _glyph_hits = 0;
	// Where a draw being placed puts its glyphs, in place of the canvas.
	render::placed_glyphs* _placed = nullptr;

	core::color _clr;
	std::vector<render::text_highlight_t> _highlights;

	std::atomic<int> _ref_count = 0;

public:
	explicit software_text_renderer(font_renderer_ptr font) : _font(std::move(font))
	{
		_line_height = _font->calc_line_height();
		_base_line_height = _font->calc_base_line_height();
	}

	~software_text_renderer() = default;

	font_renderer_ptr font() const { return _font; }

	void bind(render::software_canvas& canvas)
	{
		_canvas = &canvas;
		_placed = nullptr;
	}

	// The draws that follow lay their glyphs out into placed rather than blending them.
	void bind(render::placed_glyphs& placed)
	{
		_canvas = nullptr;
		_placed = &placed;
	}

	void publish_glyph_hits()
	{
		if (_glyph_hits) core::bump(render::software_perf.glyph_hits, std::exchange(_glyph_hits, 0));
	}

	void draw_text(const render::text_bg_fn draw_bg, const std::string_view text, const core::recti bounds,
	               const render::text_style style, const core::color c, const core::color bg)
	{
		_clr = c;
		render::clear_text_highlights(_highlights);
		_font->draw(draw_bg, this, text, bounds, style, c, bg);
	}

	void draw_text(const render::text_bg_fn draw_bg, const std::string_view text,
	               const std::span<const render::text_highlight_t> highlights, const core::recti bounds,
	               const render::text_style style, const core::color clr, const core::color bg)
	{
		_clr = clr;
		const auto converted = render::utf8_to_utf16(text, highlights);
		_highlights = converted.highlights;

		_font->draw(draw_bg, this, converted.text, bounds, style, clr, bg, _highlights);
	}

	void draw_layout(const render::text_bg_fn draw_bg, const std::shared_ptr<text_layout_impl>& text,
	                 const core::recti bounds, const core::color clr, const core::color bg)
	{
		_clr = clr;
		render::clear_text_highlights(_highlights);
		font_renderer::draw(draw_bg, this, text->_layout.Get(), bounds, clr, bg);
	}

	render::glyph_bitmap_ptr glyph(const uint16_t index, const DWRITE_GLYPH_RUN* glyph_run)
	{
		// Key by the face the index belongs to and by the run's em size, so a fallback glyph
		// (e.g. Hangul from Malgun Gothic) cannot collide in the cache with a same-indexed glyph
		// of the primary face, and a raster made for one font size is never reused at another.
		const auto key = _glyph_keys.key(glyph_run ? glyph_run->fontFace : nullptr,
		                                 glyph_run ? glyph_run->fontEmSize : 0.0f, index);
		const auto found = _glyph_cache.find(key);
		if (found != _glyph_cache.end())
		{
			++_glyph_hits;
			return found->second;
		}

		core::bump(render::software_perf.glyph_misses);
		auto raster = _font->render_glyph(index, _spacing, glyph_run);
		auto bitmap = std::make_shared<render::glyph_bitmap>();
		bitmap->coverage = std::move(raster.pixels);
		bitmap->extent = {raster.cx, raster.cy};
		_glyph_cache[key] = bitmap;
		return bitmap;
	}

	// IUnknown ------------------------------------------------------------------------------

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
	{
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWritePixelSnapping) ||
		    riid == __uuidof(IDWriteTextRenderer))
		{
			*ppvObject = static_cast<IDWriteTextRenderer*>(this);
			AddRef();
			return S_OK;
		}

		*ppvObject = nullptr;
		return E_NOINTERFACE;
	}

	ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++_ref_count); }

	ULONG STDMETHODCALLTYPE Release() override
	{
		// The renderer is owned by the draw context's map, so Release never destroys it. The count is
		// clamped at zero so an unbalanced Release cannot report a huge ULONG.
		auto n = _ref_count.load(std::memory_order_relaxed);
		while (n > 0 && !_ref_count.compare_exchange_weak(n, n - 1, std::memory_order_relaxed))
		{
		}
		return static_cast<ULONG>(n > 0 ? n - 1 : 0);
	}

	// IDWritePixelSnapping ------------------------------------------------------------------

	HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* isDisabled) override
	{
		*isDisabled = FALSE;
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) override
	{
		*transform = {1, 0, 0, 1, 0, 0};
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* pixelsPerDip) override
	{
		*pixelsPerDip = 1.0f;
		return S_OK;
	}

	// IDWriteTextRenderer -------------------------------------------------------------------

	HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, const FLOAT baselineOriginX, const FLOAT baselineOriginY,
	                                       DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* glyphRun,
	                                       const DWRITE_GLYPH_RUN_DESCRIPTION* glyphRunDescription, IUnknown*) override
	{
		if (!glyphRun) return S_OK;

		const auto text_position = glyphRunDescription ? glyphRunDescription->textPosition : 0u;
		const auto text_length = glyphRunDescription ? glyphRunDescription->stringLength : glyphRun->glyphCount;
		const auto* const cluster_map = glyphRunDescription ? glyphRunDescription->clusterMap : nullptr;
		const auto cluster_spans = _highlights.empty()
		                               ? std::vector<render::text_cluster_span>{}
		                               : render::text_cluster_spans_for_glyph_run(glyphRun->glyphCount, cluster_map,
		                                                                          text_length, text_position);

		const auto ty = std::floor(baselineOriginY + 0.5f);
		const auto is_left_to_right = (glyphRun->bidiLevel & 0x01) == 0;

		auto tx = 0.0f;

		for (auto i = 0u; i < glyphRun->glyphCount; ++i)
		{
			const auto c = glyphRun->glyphIndices[i];
			const auto ax = glyphRun->glyphAdvances[i];
			auto sx = tx;
			auto sy = render::glyph_top_from_baseline(static_cast<float>(ty), _base_line_height, 0.0f);

			if (glyphRun->glyphOffsets)
			{
				sx += glyphRun->glyphOffsets[i].advanceOffset;
				sy = render::glyph_top_from_baseline(static_cast<float>(ty), _base_line_height,
				                                     glyphRun->glyphOffsets[i].ascenderOffset);
			}

			sx = is_left_to_right ? baselineOriginX + sx - _spacing : baselineOriginX - sx - ax - _spacing;

			if (c != 0)
			{
				auto clr = _clr;
				if (!_highlights.empty() && i < cluster_spans.size())
				{
					clr = render::text_cluster_color(_clr, cluster_spans[i], _highlights);
				}

				auto g = glyph(c, glyphRun);
				const core::pointi at(core::round(sx), core::round(sy));
				if (_placed) _placed->push_back({std::move(g), at, clr});
				else if (_canvas) _canvas->blend_glyph(at.x, at.y, g->coverage.data(), g->extent, clr);
			}

			tx += ax;
		}

		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override
	{
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override
	{
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL,
	                                           IUnknown*) override
	{
		return S_OK;
	}
};

//////////////////////////////////////////////////////////////////////////////////////////////
// dwrite_text_engine - the software context's text, through the factories' DirectWrite fonts.
//////////////////////////////////////////////////////////////////////////////////////////////

class dwrite_text_engine final
{
	factories_ptr _f;
	int _base_font_size = render::default_font_size;
	std::map<render::font_face, std::shared_ptr<software_text_renderer>> _renderers;

	font_renderer_ptr font(const render::font_face face) const
	{
		return _f ? _f->font_face(face, _base_font_size) : nullptr;
	}

	software_text_renderer* renderer_for(render::software_canvas& canvas, const render::font_face face)
	{
		auto found = _renderers.find(face);

		if (found == _renderers.end())
		{
			const auto fr = font(face);
			if (!fr) return nullptr;
			found = _renderers.emplace(face, std::make_shared<software_text_renderer>(fr)).first;
		}

		found->second->bind(canvas);
		return found->second.get();
	}

	software_text_renderer* placing_renderer(render::placed_glyphs& placed, const render::font_face face)
	{
		auto found = _renderers.find(face);

		if (found == _renderers.end())
		{
			const auto fr = font(face);
			if (!fr) return nullptr;
			found = _renderers.emplace(face, std::make_shared<software_text_renderer>(fr)).first;
		}

		found->second->bind(placed);
		return found->second.get();
	}

public:
	dwrite_text_engine(factories_ptr f, const int base_font_size) : _f(std::move(f)), _base_font_size(base_font_size) {}

	void base_font_size(const int size)
	{
		if (_base_font_size == size) return;
		_base_font_size = size;
		_renderers.clear();
	}

	core::sizei measure_text(const std::string_view text, const render::font_face face, const render::text_style style,
	                         const int cx, const int cy)
	{
		const auto fr = font(face);
		return fr ? fr->measure(text, style, cx, cy) : core::sizei{};
	}

	int text_line_height(const render::font_face face)
	{
		const auto fr = font(face);
		return fr ? static_cast<int>(fr->calc_line_height()) : 0;
	}

	int text_baseline(const render::font_face face)
	{
		const auto fr = font(face);
		return fr ? static_cast<int>(fr->calc_base_line_height()) : 0;
	}

	render::text_layout_ptr create_text_layout(const render::font_face face)
	{
		const auto fr = font(face);
		return fr ? std::make_shared<text_layout_impl>(fr, face) : nullptr;
	}

	void draw_text(const render::text_bg_fn draw_bg, render::software_canvas& canvas, const std::string_view text,
	               const core::recti bounds, const render::font_face face, const render::text_style style,
	               const core::color c, const core::color bg)
	{
		auto* const tr = renderer_for(canvas, face);
		if (tr) tr->draw_text(draw_bg, text, bounds, style, c, bg);
	}

	void draw_text(const render::text_bg_fn draw_bg, render::software_canvas& canvas, const std::string_view text,
	               const std::span<const render::text_highlight_t> highlights, const core::recti bounds,
	               const render::font_face face, const render::text_style style, const core::color c,
	               const core::color bg)
	{
		auto* const tr = renderer_for(canvas, face);
		if (tr) tr->draw_text(draw_bg, text, highlights, bounds, style, c, bg);
	}

	void draw_text(const render::text_bg_fn draw_bg, render::software_canvas& canvas,
	               const render::text_layout_ptr& layout, const core::recti bounds, const core::color c,
	               const core::color bg)
	{
		const auto t = render::resource_cast<text_layout_impl, render::resource_backend::dwrite>(layout);
		if (!t) return;
		auto* const tr = renderer_for(canvas, t->_font);
		if (tr) tr->draw_layout(draw_bg, t, bounds, c, bg);
	}

	// Laid out where the draw is submitted, on the thread whose fonts these are, so the glyphs blend on any.
	bool place_text(const render::text_bg_fn draw_bg, const std::string_view text,
	                const std::span<const render::text_highlight_t> highlights, const core::recti bounds,
	                const render::font_face face, const render::text_style style, const core::color c,
	                const core::color bg, render::placed_glyphs& glyphs)
	{
		auto* const tr = placing_renderer(glyphs, face);
		if (!tr) return false;
		if (highlights.empty()) tr->draw_text(draw_bg, text, bounds, style, c, bg);
		else tr->draw_text(draw_bg, text, highlights, bounds, style, c, bg);
		tr->publish_glyph_hits();
		return true;
	}

	bool place_text(const render::text_bg_fn draw_bg, const render::text_layout_ptr& layout, const core::recti bounds,
	                const core::color c, const core::color bg, render::placed_glyphs& glyphs)
	{
		const auto t = render::resource_cast<text_layout_impl, render::resource_backend::dwrite>(layout);
		if (!t) return false;
		auto* const tr = placing_renderer(glyphs, t->_font);
		if (!tr) return false;
		tr->draw_layout(draw_bg, t, bounds, c, bg);
		tr->publish_glyph_hits();
		return true;
	}

	// The application's fonts are the UI thread's; a standalone engine's are its own.
	bool any_thread() const { return _f && _f->standalone; }
};

render::draw_context_device_ptr create_software_draw_context(const factories_ptr& f, const HWND hwnd,
                                                             const bool layered, const int base_font_size)
{
	return render::create_software_draw_context(render::make_software_text_engine<dwrite_text_engine>(f,
	                                                                                                  base_font_size),
	                                            std::make_shared<gdi_present_target>(hwnd, layered), base_font_size);
}

render::draw_context_device_ptr create_software_draw_context(const factories_ptr& f,
                                                             std::shared_ptr<render::software_present_target> target,
                                                             const int base_font_size)
{
	return render::create_software_draw_context(render::make_software_text_engine<dwrite_text_engine>(f,
	                                                                                                  base_font_size),
	                                            std::move(target), base_font_size);
}

// A private factories instance, as probe_font_cache makes one: the engine needs DirectWrite alone, so
// this touches neither the application's renderer nor its font cache.
render::software_text_engine_ptr render::create_text_engine(const int base_font_size)
{
	auto f = std::make_shared<factories>();
	f->standalone = true;

	if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
	                               reinterpret_cast<IUnknown**>(f->dwrite.GetAddressOf()))) ||
	    !f->dwrite)
	{
		return nullptr;
	}

	return render::make_software_text_engine<dwrite_text_engine>(std::move(f), base_font_size);
}
