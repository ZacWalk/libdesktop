// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux-specific desktop integration services and honest unavailable stand-ins, kept in src/platform/linux
// (rather than shared src/platform/posix) so another Unix such as macOS can provide native implementations
// (NSStatusItem, NSSpellChecker, open -R / NSWorkspace, NSSharingService, NSOpenPanel, NSDraggingSession) without
// symbol collisions.

#include "libdesktop/platform.h"
#include "../posix/system.h"

///////////////////////////////////////////////////////////////////////////////////////////////////
// Tray, spell checker and file drag stand-ins
///////////////////////////////////////////////////////////////////////////////////////////////////

struct platform::tray_service::impl
{
};

platform::tray_service::tray_service(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}
platform::tray_service::~tray_service() = default;
bool platform::tray_service::available() const
{
	return false;
}
std::string platform::tray_service::diagnostics() const
{
	return {};
}
bool platform::tray_service::set_icon(tray_icon_image)
{
	return false;
}
bool platform::tray_service::set_tooltip(std::string_view)
{
	return false;
}
bool platform::tray_service::show()
{
	return false;
}
bool platform::tray_service::hide()
{
	return false;
}
bool platform::tray_service::show_balloon(std::string_view, std::string_view, tray_balloon_kind)
{
	return false;
}

// NOLINTBEGIN(performance-unnecessary-value-param): the Windows backend keeps what it is given
platform::tray_service_ptr platform::create_tray_service(platform::tray_icon_image, std::string_view,
                                                         platform::tray_callbacks)
{
	return nullptr;
}
// NOLINTEND(performance-unnecessary-value-param)

void platform::test_set_tray_publication_failure(bool)
{
}

struct platform::spell_checker::impl
{
};

platform::spell_checker::spell_checker(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}
platform::spell_checker::~spell_checker() = default;
bool platform::spell_checker::available() const
{
	return false;
}
std::string platform::spell_checker::diagnostics() const
{
	return {};
}
bool platform::spell_checker::check_word(std::string_view)
{
	return true;
}
std::vector<std::string> platform::spell_checker::suggest(std::string_view)
{
	return {};
}
void platform::spell_checker::add_word(std::string_view)
{
}

std::shared_ptr<platform::spell_checker> platform::create_spell_checker(std::string_view)
{
	return nullptr;
}

bool platform::begin_file_drag(platform::window*, std::span<const core::file_path>)
{
	return false;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Shell verbs, printing, ejecting, mail, sharing and installers
///////////////////////////////////////////////////////////////////////////////////////////////////

bool platform::can_print()
{
	return false;
}

void platform::print(const std::vector<core::file_path>&, const std::vector<core::folder_path>&)
{
}

bool platform::can_show_file_properties()
{
	return false;
}

void platform::show_file_properties(const std::vector<core::file_path>&, const std::vector<core::folder_path>&)
{
}

// Selecting the item in the file manager is org.freedesktop.FileManager1's, which nothing here calls; opening its
// folder in the desktop's handler for folders shows the file manager there, which open logs when it cannot.
void platform::show_in_file_browser(const core::file_path path)
{
	(void)platform::open(path.folder().text());
}

void platform::show_in_file_browser(const core::folder_path path)
{
	(void)platform::open(path.text());
}

std::vector<platform::open_with_entry> platform::assoc_handlers(std::string_view)
{
	return {};
}

bool platform::can_eject()
{
	return false;
}

bool platform::eject(core::folder_path)
{
	return false;
}

platform::file_op_result platform::install(core::file_path, core::folder_path, std::string_view, bool, bool)
{
	return {file_op_result_code::failed, "install is not available in this build"};
}

platform::mail_result platform::send_mail(std::string_view, std::string_view, std::string_view, const attachments_t&)
{
	return mail_result::failed;
}

bool platform::can_send_mail()
{
	return false;
}

bool platform::can_share_files()
{
	return false;
}

bool platform::share_files(const std::vector<core::file_path>&, std::string_view)
{
	return false;
}

bool platform::sys::configure_native_drawn_caption(void*, titlebar_insets& insets)
{
	insets = {};
	return false;
}

void platform::sys::refresh_native_titlebar_insets(void*, titlebar_insets& insets)
{
	insets = {};
}

void platform::sys::set_native_dark_caption(void*, bool)
{
}

void platform::sys::install_dock_reopen_handler(core::move_only_function<void()>)
{
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Native file picker seams: Linux has no built-in picker here, so ui's drawn pickers answer instead.
///////////////////////////////////////////////////////////////////////////////////////////////////

std::optional<bool> platform::sys::native_browse_for_folder(window*, core::folder_path&, std::string_view)
{
	return std::nullopt;
}

std::optional<bool> platform::sys::native_open_paths(window*, std::vector<core::file_path>&,
                                                     std::span<const file_dialog_filter>, bool, std::string_view)
{
	return std::nullopt;
}

std::optional<bool> platform::sys::native_save_path(window*, core::file_path&, std::span<const file_dialog_filter>,
                                                    std::string_view)
{
	return std::nullopt;
}
