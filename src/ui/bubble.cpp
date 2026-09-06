// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn bubble: content its owner measures and draws, shown beside what it points at, with
// its arrow and shadow, in a layered popup the window layer makes - which fades it in and out where
// animations run. Placing it inside the work area and drawing it are the same on every platform.

#include "libdesktop/ui.h"
#include "libdesktop/render/software.h"
#include "libdesktop/ui/bubble.h"
#include "libdesktop/ui/elements.h"
#include "frame_internal.h"

namespace
{
	constexpr int shadow_padding = 16;
	constexpr int vert_padding = shadow_padding + 6;
	constexpr int horz_padding = shadow_padding + 10;
	constexpr int corner_radius = 8;

	class drawn_bubble final : public ui::frame_host, public ui::bubble_frame
	{
		// Either the frame that made it (by id, so the bubble can outlast it) or explicit test hooks.
		std::variant<ui::frame_id, ui::bubble_ops> _source;
		ui::frame_ptr _popup;
		ui::element_ptr _content;
		core::recti _bounds;
		core::recti _content_bounds;
		core::pointi _focus;

	public:
		explicit drawn_bubble(const ui::frame_id owner) : _source(owner) {}
		explicit drawn_bubble(ui::bubble_ops ops) : _source(std::move(ops)) {}

		~drawn_bubble() override
		{
			if (_popup) _popup->destroy();
		}

		drawn_bubble(const drawn_bubble&) = delete;
		drawn_bubble& operator=(const drawn_bubble&) = delete;

		void show(ui::element_ptr content, const core::recti anchor, const int x_focus, const int preferred_size,
		          const bool horizontal) override
		{
			if (!content) return;

			render::measure_context* mc = nullptr;
			core::recti work;

			if (const auto* const owner = std::get_if<ui::frame_id>(&_source))
			{
				auto* const host = ui::frame_detail::find(*owner);
				if (!host) return;
				if (!_popup) _popup = host->create_bubble_popup(*this);
				if (!_popup) return;
				mc = host->bubble_measure(*_popup);
				work = host->bubble_work_area(anchor);
			}
			else
			{
				const auto& ops = std::get<ui::bubble_ops>(_source);
				if (!_popup && ops.create_popup) _popup = ops.create_popup(*this);
				if (!_popup) return;
				if (ops.measure) mc = ops.measure(*_popup);
				if (ops.work_area) work = ops.work_area(anchor);
			}

			if (!mc) return;
			const core::sizei limit{work.width() - 2 * horz_padding, work.height() - 2 * vert_padding};
			if (limit.cx <= 0 || limit.cy <= 0)
			{
				hide();
				return;
			}
			const auto width = std::clamp(core::round(preferred_size * _popup->scale_factor()), 1, limit.cx);
			auto extent = content->measure(*mc, width);
			if (extent.cy > limit.cy && width < limit.cx)
			{
				const auto wider = content->measure(*mc, limit.cx);
				if (wider.cy < extent.cy) extent = wider;
			}
			extent.cx = std::clamp(extent.cx, 0, limit.cx);
			extent.cy = std::clamp(extent.cy, 0, limit.cy);
			const auto placement = ui::place_bubble(extent, anchor, x_focus, horizontal, work);
			_bounds = placement.bounds;
			_focus = placement.focus;
			_content = std::move(content);

			_content_bounds = core::center_rect(extent, _bounds.extent());
			_content->layout(*mc, _content_bounds);

			_popup->invalidate();
			_popup->window_bounds(_bounds, true);
		}

		void hide() override
		{
			if (_popup) _popup->show(false);
		}

		bool is_visible() const override { return _popup && _popup->is_visible(); }

		void on_window_layout(render::measure_context&, core::sizei, bool) override {}

		void on_window_paint(render::draw_context& dc) override
		{
			// A layered popup's draw context is local to the popup; _bounds and _focus remain screen
			// coordinates because placement and hit testing use them.
			dc.clear(core::color(0.0f, 0.0f, 0.0f, 0.0f));
			render::draw_surface(dc, background(core::color(dc.colors.background, 1.0f)),
			                     {0, 0, _bounds.width(), _bounds.height()}, 1.0f, render::texture_sampler::point);

			if (_content)
			{
				render::scoped_clip clip(dc, _content_bounds);
				_content->render(dc, {});
			}
		}

		// The shadow, the body and the arrow pointing at the focus, rasterised on the CPU as an application draws a
		// chart of its own: the bubble is the same picture whichever backend presents it.
		core::surface_ptr background(const core::color clr) const
		{
			auto art = std::make_shared<core::surface>();
			if (!art->alloc(_bounds.extent(), core::pixel_format::bgra8)) return {};
			art->make_blank();

			const render::software_canvas canvas(*art);
			canvas.fill_shadow({0, 0, _bounds.width(), _bounds.height()}, shadow_padding * 2, 0.7f);

			const auto l = static_cast<float>(shadow_padding);
			const auto t = static_cast<float>(shadow_padding);
			const auto r = static_cast<float>(_bounds.width() - shadow_padding);
			const auto b = static_cast<float>(_bounds.height() - shadow_padding);
			canvas.fill_rounded_rect(core::recti(shadow_padding, shadow_padding, _bounds.width() - shadow_padding,
			                                     _bounds.height() - shadow_padding),
			                         clr, corner_radius);

			const auto p = static_cast<float>(shadow_padding);
			std::array<core::pointd, 3> pointer;

			if (_focus.y <= _bounds.top)
			{
				const auto inset = std::min(24.0f, (r - l) / 2);
				const auto center = std::clamp(static_cast<float>(_focus.x - _bounds.left), l + inset, r - inset);
				pointer = {{{center - p, t}, {center, t - p}, {center + p, t}}};
			}
			else if (_focus.x >= _bounds.right)
			{
				const auto inset = std::min(24.0f, (b - t) / 2);
				const auto center = std::clamp(static_cast<float>(_focus.y - _bounds.top), t + inset, b - inset);
				pointer = {{{r, center - p}, {r + p, center}, {r, center + p}}};
			}
			else if (_focus.y >= _bounds.bottom)
			{
				const auto inset = std::min(24.0f, (r - l) / 2);
				const auto center = std::clamp(static_cast<float>(_focus.x - _bounds.left), l + inset, r - inset);
				pointer = {{{center + p, b}, {center, b + p}, {center - p, b}}};
			}
			else
			{
				const auto inset = std::min(24.0f, (b - t) / 2);
				const auto center = std::clamp(static_cast<float>(_focus.y - _bounds.top), t + inset, b - inset);
				pointer = {{{l, center + p}, {l - p, center}, {l, center - p}}};
			}

			canvas.fill_triangle(pointer[0], pointer[1], pointer[2], clr);
			return art;
		}
	};
}

ui::bubble_placement ui::place_bubble(const core::sizei content_extent, const core::recti anchor, const int x_focus,
                                      const bool horizontal, const core::recti work)
{
	if (work.is_empty()) return {};
	const auto cx = std::min(work.width(), std::max(80, content_extent.cx) + horz_padding * 2);
	const auto cy = std::min(work.height(), std::max(36, content_extent.cy) + vert_padding * 2);

	const auto anchor_x = x_focus == -1 ? anchor.center().x : anchor.left + x_focus;
	const auto x_centered = anchor_x - cx / 2;
	const auto y_centered = (anchor.top + anchor.bottom - cy) / 2;

	const auto left = anchor.left - work.left;
	const auto right = work.right - anchor.right;
	const auto above = anchor.top - work.top;
	const auto below = work.bottom - anchor.bottom;
	// Try the other axis before overlapping the very thing whose hover opened the bubble.
	const auto beside = horizontal ? std::max(left, right) >= cx || std::max(above, below) < cy
	                               : std::max(above, below) < cy && std::max(left, right) >= cx;
	auto x = beside ? anchor.left - cx : x_centered;
	auto y = beside ? y_centered : anchor.top - cy;
	core::pointi focus{anchor_x, anchor.center().y};

	if (beside)
	{
		if (left < cx && right > left)
		{
			x = anchor.right;
			focus.x = anchor.right - 5;
		}
		else
		{
			focus.x = anchor.left + 5;
		}
	}
	else
	{
		if (above < cy && below > above)
		{
			y = anchor.bottom;
			focus.y = anchor.bottom - 5;
		}
		else
		{
			focus.y = anchor.top + 5;
		}
	}

	return {core::recti(x, y, x + cx, y + cy).clamp(work), focus};
}

ui::bubble_window_ptr ui::create_drawn_bubble(const frame_id owner)
{
	return std::make_unique<drawn_bubble>(owner);
}

ui::bubble_window_ptr ui::create_drawn_bubble(bubble_ops ops)
{
	return std::make_unique<drawn_bubble>(std::move(ops));
}

ui::bubble_window_ptr ui::detail::make_null_bubble()
{
	class null_bubble final : public bubble_frame
	{
	public:
		void show(element_ptr, core::recti, int, int, bool) override {}
		void hide() override {}
		bool is_visible() const override { return false; }
	};

	return std::make_unique<null_bubble>();
}
