// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the freedesktop file managers exchange for files on a clipboard - the file: URIs, the list of them and
// the text that carries cut or copy - which the clipboard seams of posix/system.h offer and read on Linux.

#pragma once

#include "libdesktop/platform.h"
#include "../posix/system.h"

namespace platform::linux_detail
{
	// The formats files travel in. GNOME's file managers, Thunar and PCManFM read the first; Caja has a twin of it of
	// its own; Dolphin takes the list as text/uri-list and learns of a cut from the last.
	inline constexpr std::string_view mime_gnome_copied_files = "x-special/gnome-copied-files";
	inline constexpr std::string_view mime_mate_copied_files = "x-special/mate-copied-files";
	inline constexpr std::string_view mime_uri_list = "text/uri-list";
	inline constexpr std::string_view mime_kde_cut_selection = "application/x-kde-cutselection";

	// The file: URI of an absolute path. What RFC 3986 does not allow in a path - and the characters GLib escapes -
	// is written %XX, so a space, '%', '#', '?' and every byte of a name outside ASCII survive the trip.
	std::string file_uri_from_path(std::string_view path);

	// The absolute path a file: URI names - file:///p, file://localhost/p or file:/p - with its escapes decoded and no
	// trailing separator but a root's. None for another scheme or host, an escape that is not two hex digits, a NUL,
	// and a path that is not absolute. A '?' or '#' belongs to the name, as GLib reads it; a name that has one is
	// written escaped.
	std::optional<std::string> path_from_file_uri(std::string_view uri);

	// A text/uri-list: the file: URI of each path on a line of its own, each ended CRLF.
	std::string build_uri_list(std::span<const std::string> paths);

	// The paths of the file: URIs a text/uri-list holds, in order. Comment lines, blank lines and URIs of another
	// scheme or host are passed over; a line ended CRLF, LF or CR is read alike.
	std::vector<std::string> parse_uri_list(std::string_view text);

	// The text of x-special/gnome-copied-files: the word copy or cut, then the file: URI of each path, each on a line
	// ended LF but the last, as Nautilus writes it.
	std::string build_copied_files(bool cut, std::span<const std::string> paths);

	// What a copied-files text names. The first line says copy or cut; a text that has neither is a list of URIs to
	// copy. Blank lines and URIs of another scheme or host are passed over.
	sys::copied_files parse_copied_files(std::string_view text);

	// The text of each format a clipboard offers files in, empty where it offers none.
	struct file_formats
	{
		std::string gnome_copied;
		std::string mate_copied;
		std::string uri_list;
		std::string kde_cut;

		bool operator==(const file_formats&) const = default;
	};

	// The files those formats name and whether they are cut: the copied-files text, GNOME's or Caja's, where it names
	// any, else the URI list - cut where Dolphin's marker says so.
	sys::copied_files files_in(const file_formats& formats);
}
