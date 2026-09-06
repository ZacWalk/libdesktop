// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application policy a view consults, kept outside the document model.

#pragma once

#include "libdesktop/ui/fwd.h"

#include <string_view>
#include <vector>

namespace ui
{
	class doc_view;

	// Status text, Escape and zoom, and a context menu supplied by the owning pane. It outlives the views it is
	// given to.
	class view_context
	{
	public:
		virtual ~view_context() = default;

		// The context of a view given none: no status text, Escape and zoom do nothing, and a document's menu is its
		// own default one.
		[[nodiscard]] static view_context& none();

		[[nodiscard]] virtual std::string_view status_text() const { return {}; }
		virtual void on_escape() {}
		virtual void on_zoom(int delta) { (void)delta; }
		virtual std::vector<command_ptr> popup_menu_items(doc_view& view, const core::pointi& at)
		{
			(void)view;
			(void)at;
			return {};
		}
	};
}
