// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS desktop integration services behind libdesktop's platform seams: Finder trash (NSFileManager),
// native file clipboard (NSPasteboard NSURLs), NSOpenPanel/NSSavePanel file pickers, Finder reveal & volume eject
// (NSWorkspace), Open With handlers, NSSpellChecker, NSStatusItem tray icon, and NSSharingService.

#include "libdesktop/platform.h"
#include "../agent.h"
#include "../posix/system.h"

#include <SDL3/SDL.h>

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <sys/mount.h>
#include <sys/param.h>

#include <atomic>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	std::atomic<bool> g_force_tray_failure{false};

	NSString* ns_string(const std::string_view text)
	{
		if (text.empty()) return @"";
		return [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
	}

	std::string std_string(NSString* const str)
	{
		if (!str) return {};
		const char* const utf8 = [str UTF8String];
		return utf8 ? std::string(utf8) : std::string{};
	}

	NSURL* file_url_for(const std::string_view path)
	{
		NSString* const ns_path = ns_string(path);
		return ns_path.length > 0 ? [NSURL fileURLWithPath:ns_path] : nil;
	}

	// Parses semicolon-separated filter patterns ("*.png;*.jpg") into UTType objects for NSOpenPanel / NSSavePanel.
	NSArray<UTType*>* allowed_types_from(const std::span<const platform::file_dialog_filter> filters)
	{
		NSMutableArray<UTType*>* types = [NSMutableArray array];
		for (const auto& filter : filters)
		{
			size_t pos = 0;
			const std::string_view exts = filter.extensions;
			while (pos < exts.size())
			{
				const size_t sep = exts.find(';', pos);
				auto token = sep == std::string_view::npos ? exts.substr(pos) : exts.substr(pos, sep - pos);
				pos = sep == std::string_view::npos ? exts.size() : sep + 1;

				while (!token.empty() && token.front() == ' ') token.remove_prefix(1);
				while (!token.empty() && token.back() == ' ') token.remove_suffix(1);
				if (token == "*.*" || token == "*") return nil; // allow all file types
				if (token.starts_with("*.")) token.remove_prefix(2);
				else if (token.starts_with('.')) token.remove_prefix(1);
				if (token.empty()) continue;

				UTType* const type = [UTType typeWithFilenameExtension:ns_string(token)];
				if (type && ![types containsObject:type]) [types addObject:type];
			}
		}
		return types.count > 0 ? types : nil;
	}

	NSImage* ns_image_from_bgra(const platform::tray_icon_image image)
	{
		if (image.extent.cx <= 0 || image.extent.cy <= 0) return nil;
		const size_t expected = static_cast<size_t>(image.extent.cx) * static_cast<size_t>(image.extent.cy);
		if (image.bgra_pixels.size() < expected) return nil;

		NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
		                                                                pixelsWide:image.extent.cx
		                                                                pixelsHigh:image.extent.cy
		                                                             bitsPerSample:8
		                                                           samplesPerPixel:4
		                                                                  hasAlpha:YES
		                                                                  isPlanar:NO
		                                                            colorSpaceName:NSDeviceRGBColorSpace
		                                                              bitmapFormat:0
		                                                               bytesPerRow:image.extent.cx * 4
		                                                              bitsPerPixel:32];
		if (!rep) return nil;
		uint8_t* dst = [rep bitmapData];
		for (size_t i = 0; i < expected; ++i)
		{
			const uint32_t bgra = image.bgra_pixels[i];
			const uint8_t b = static_cast<uint8_t>(bgra & 0xFFu);
			const uint8_t g = static_cast<uint8_t>((bgra >> 8) & 0xFFu);
			const uint8_t r = static_cast<uint8_t>((bgra >> 16) & 0xFFu);
			const uint8_t a = static_cast<uint8_t>((bgra >> 24) & 0xFFu);
			// NSBitmapImageRep uses premultiplied RGBA when bitmapFormat == 0.
			dst[i * 4 + 0] = static_cast<uint8_t>((static_cast<unsigned>(r) * a + 127u) / 255u);
			dst[i * 4 + 1] = static_cast<uint8_t>((static_cast<unsigned>(g) * a + 127u) / 255u);
			dst[i * 4 + 2] = static_cast<uint8_t>((static_cast<unsigned>(b) * a + 127u) / 255u);
			dst[i * 4 + 3] = a;
		}
		NSImage* result = [[NSImage alloc] initWithSize:NSMakeSize(18.0, 18.0)];
		[result addRepresentation:rep];
		return result;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Finder Trash (wastebasket seam)
///////////////////////////////////////////////////////////////////////////////////////////////////

std::function<std::optional<platform::file_op_result>(std::string_view)>
platform::sys::wastebasket(const delete_mode mode)
{
	if (mode == delete_mode::permanent) return [](std::string_view) -> std::optional<file_op_result> { return std::nullopt; };

	return [mode](const std::string_view path) -> std::optional<file_op_result>
	{
		@autoreleasepool
		{
			NSURL* const url = file_url_for(path);
			if (!url) return file_op_result{file_op_result_code::failed, "invalid path"};

			NSError* error = nil;
			const BOOL trashed = [[NSFileManager defaultManager] trashItemAtURL:url
			                                                   resultingItemURL:nil
			                                                              error:&error];
			if (trashed) return file_op_result{file_op_result_code::ok};

			if (mode == delete_mode::recycle_where_possible) return std::nullopt;
			const auto message = error ? std_string([error localizedDescription]) : std::string("could not move to Trash");
			return file_op_result{file_op_result_code::failed, message};
		}
	};
}

bool platform::can_recycle(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)
{
	const auto is_local = [](const std::string& path)
	{
		if (path.empty()) return false;
		struct statfs fs = {};
		if (statfs(path.c_str(), &fs) != 0) return false;
		return (fs.f_flags & MNT_LOCAL) != 0;
	};
	for (const auto& f : files)
	{
		if (!is_local(f.str())) return false;
	}
	for (const auto& d : folders)
	{
		if (!is_local(std::string(d.text()))) return false;
	}
	return true;
}

std::string_view platform::wastebasket_name()
{
	return "Trash";
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Native Finder file clipboard (NSPasteboard NSURL objects)
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	bool sdl_clipboard_in_process()
	{
		const char* const driver = SDL_GetCurrentVideoDriver();
		return driver && (std::strcmp(driver, "offscreen") == 0 || std::strcmp(driver, "dummy") == 0);
	}

	constexpr std::array<std::string_view, 1> macos_file_mime_formats{"application/x-libdesktop-files"};
}

std::optional<bool> platform::sys::set_native_clipboard_files(const bool /*cut*/,
                                                              const std::span<const std::string> paths)
{
	if (sdl_clipboard_in_process()) return std::nullopt;
	@autoreleasepool
	{
		NSMutableArray<NSURL*>* urls = [NSMutableArray arrayWithCapacity:paths.size()];
		for (const auto& path : paths)
		{
			if (NSURL* const url = file_url_for(path)) [urls addObject:url];
		}
		if (urls.count == 0) return false;

		NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
		[pasteboard clearContents];
		return [pasteboard writeObjects:urls] == YES;
	}
}

std::optional<platform::sys::copied_files> platform::sys::get_native_clipboard_files()
{
	if (sdl_clipboard_in_process()) return std::nullopt;
	@autoreleasepool
	{
		NSPasteboard* const pasteboard = [NSPasteboard generalPasteboard];
		NSDictionary* const options = @{NSPasteboardURLReadingFileURLsOnlyKey : @YES};
		NSArray* const objects = [pasteboard readObjectsForClasses:@[ [NSURL class] ] options:options];
		if (!objects || objects.count == 0) return copied_files{};

		copied_files result;
		result.paths.reserve(objects.count);
		for (id obj in objects)
		{
			if ([obj isKindOfClass:[NSURL class]])
			{
				NSURL* const url = static_cast<NSURL*>(obj);
				if (url.isFileURL && url.path.length > 0) result.paths.push_back(std_string(url.path));
			}
		}
		return result;
	}
}

std::span<const std::string_view> platform::sys::file_formats()
{
	return macos_file_mime_formats;
}

std::string platform::sys::file_format_data(const std::string_view format, const bool cut,
                                            const std::span<const std::string> paths)
{
	if (format != macos_file_mime_formats[0] || paths.empty()) return {};
	std::string out = cut ? "cut\n" : "copy\n";
	for (const auto& path : paths)
	{
		out += path;
		out += '\n';
	}
	return out;
}

platform::sys::copied_files platform::sys::files_named(const std::span<const std::string> held)
{
	copied_files result;
	if (held.empty() || held[0].empty()) return result;

	const std::string_view data(held[0]);
	const size_t first_nl = data.find('\n');
	if (first_nl == std::string_view::npos) return result;
	const std::string_view verb = data.substr(0, first_nl);
	if (verb == "cut") result.cut = true;
	else if (verb != "copy") return result;

	size_t pos = first_nl + 1;
	while (pos < data.size())
	{
		const size_t nl = data.find('\n', pos);
		const auto line = nl == std::string_view::npos ? data.substr(pos) : data.substr(pos, nl - pos);
		if (!line.empty()) result.paths.emplace_back(line);
		if (nl == std::string_view::npos) break;
		pos = nl + 1;
	}
	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Native file & folder pickers (NSOpenPanel / NSSavePanel)
///////////////////////////////////////////////////////////////////////////////////////////////////

std::optional<bool> platform::sys::native_browse_for_folder(window*, core::folder_path& path,
                                                            const std::string_view title)
{
	@autoreleasepool
	{
		if (!NSApp) return std::nullopt;
		NSOpenPanel* const panel = [NSOpenPanel openPanel];
		panel.canChooseFiles = NO;
		panel.canChooseDirectories = YES;
		panel.allowsMultipleSelection = NO;
		panel.canCreateDirectories = YES;
		if (!title.empty()) panel.title = ns_string(title);
		if (path.is_qualified()) panel.directoryURL = file_url_for(to_file_system_path(path));

		if ([panel runModal] != NSModalResponseOK) return false;
		NSURL* const chosen = panel.URL;
		if (!chosen || !chosen.isFileURL || chosen.path.length == 0) return false;
		path = core::folder_path(std_string(chosen.path));
		return true;
	}
}

std::optional<bool> platform::sys::native_open_paths(window*, std::vector<core::file_path>& paths,
                                                     const std::span<const file_dialog_filter> filters,
                                                     const bool allow_multiple, const std::string_view title)
{
	@autoreleasepool
	{
		if (!NSApp) return std::nullopt;
		NSOpenPanel* const panel = [NSOpenPanel openPanel];
		panel.canChooseFiles = YES;
		panel.canChooseDirectories = NO;
		panel.allowsMultipleSelection = allow_multiple ? YES : NO;
		if (!title.empty()) panel.title = ns_string(title);
		if (NSArray<UTType*>* const allowed = allowed_types_from(filters)) panel.allowedContentTypes = allowed;

		if ([panel runModal] != NSModalResponseOK) return false;
		paths.clear();
		for (NSURL* url in panel.URLs)
		{
			if (url.isFileURL && url.path.length > 0) paths.emplace_back(std_string(url.path));
		}
		return !paths.empty();
	}
}

std::optional<bool> platform::sys::native_save_path(window*, core::file_path& path,
                                                    const std::span<const file_dialog_filter> filters,
                                                    const std::string_view title)
{
	@autoreleasepool
	{
		if (!NSApp) return std::nullopt;
		NSSavePanel* const panel = [NSSavePanel savePanel];
		panel.canCreateDirectories = YES;
		if (!title.empty()) panel.title = ns_string(title);
		if (!path.is_empty())
		{
			const auto folder = path.folder();
			if (folder.is_qualified()) panel.directoryURL = file_url_for(to_file_system_path(folder));
			const auto name = path.name().sv();
			if (!name.empty()) panel.nameFieldStringValue = ns_string(name);
		}
		if (NSArray<UTType*>* const allowed = allowed_types_from(filters)) panel.allowedContentTypes = allowed;

		if ([panel runModal] != NSModalResponseOK) return false;
		NSURL* const chosen = panel.URL;
		if (!chosen || !chosen.isFileURL || chosen.path.length == 0) return false;
		path = core::file_path(std_string(chosen.path));
		return true;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Tray service (NSStatusItem)
///////////////////////////////////////////////////////////////////////////////////////////////////

@interface LDTrayTarget : NSObject
@property (nonatomic, assign) platform::tray_callbacks* callbacks;
@end

@implementation LDTrayTarget
- (void)statusItemClicked:(id)sender
{
	if (!self.callbacks) return;
	NSEvent* const event = [NSApp currentEvent];
	const bool right_click =
		event && (event.type == NSEventTypeRightMouseUp || event.type == NSEventTypeRightMouseDown ||
	              (event.modifierFlags & NSEventModifierFlagControl) != 0);
	if (right_click)
	{
		if (self.callbacks->on_context_menu)
		{
			self.callbacks->on_context_menu(platform::cursor_position(), false);
		}
	}
	else if (self.callbacks->on_activate)
	{
		self.callbacks->on_activate();
	}
}
@end

struct platform::tray_service::impl
{
	NSStatusItem* item = nil;
	LDTrayTarget* target = nil;
	tray_callbacks callbacks;
	std::string diag;
	bool visible = false;

	~impl()
	{
		@autoreleasepool
		{
			if (item)
			{
				[[NSStatusBar systemStatusBar] removeStatusItem:item];
				item = nil;
			}
			if (target)
			{
				target.callbacks = nullptr;
				target = nil;
			}
		}
	}
};

platform::tray_service::tray_service(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::tray_service::~tray_service() = default;

bool platform::tray_service::available() const
{
	return _impl && _impl->item != nil;
}

std::string platform::tray_service::diagnostics() const
{
	return _impl ? _impl->diag : std::string{};
}

bool platform::tray_service::set_icon(const tray_icon_image image)
{
	if (!_impl || !_impl->item) return false;
	@autoreleasepool
	{
		NSImage* const icon = ns_image_from_bgra(image);
		if (!icon) return false;
		_impl->item.button.image = icon;
		return true;
	}
}

bool platform::tray_service::set_tooltip(const std::string_view tooltip)
{
	if (!_impl || !_impl->item) return false;
	@autoreleasepool
	{
		_impl->item.button.toolTip = ns_string(tooltip);
		return true;
	}
}

bool platform::tray_service::show()
{
	if (!_impl || !_impl->item) return false;
	@autoreleasepool
	{
		_impl->item.visible = YES;
		_impl->visible = true;
		return true;
	}
}

bool platform::tray_service::hide()
{
	if (!_impl || !_impl->item) return false;
	@autoreleasepool
	{
		_impl->item.visible = NO;
		_impl->visible = false;
		return true;
	}
}

bool platform::tray_service::show_balloon(std::string_view, std::string_view, tray_balloon_kind)
{
	return false;
}

platform::tray_service_ptr platform::create_tray_service(const tray_icon_image icon, const std::string_view tooltip,
                                                         tray_callbacks callbacks)
{
	if (g_force_tray_failure.load(std::memory_order_relaxed)) return nullptr;

	@autoreleasepool
	{
		if (!NSApp) return nullptr;
		auto state = std::make_unique<tray_service::impl>();
		state->callbacks = std::move(callbacks);
		state->item = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
		if (!state->item) return nullptr;

		state->target = [[LDTrayTarget alloc] init];
		state->target.callbacks = &state->callbacks;
		if (NSStatusBarButton* const button = state->item.button)
		{
			button.target = state->target;
			button.action = @selector(statusItemClicked:);
			[button sendActionOn:(NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp)];
			if (NSImage* const ns_icon = ns_image_from_bgra(icon)) button.image = ns_icon;
			if (!tooltip.empty()) button.toolTip = ns_string(tooltip);
		}
		state->visible = true;
		return std::unique_ptr<tray_service>(new tray_service(std::move(state)));
	}
}

void platform::test_set_tray_publication_failure(const bool fail)
{
	g_force_tray_failure.store(fail, std::memory_order_relaxed);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Spell checker (NSSpellChecker)
///////////////////////////////////////////////////////////////////////////////////////////////////

struct platform::spell_checker::impl
{
	NSInteger tag = 0;
	NSString* language = nil;

	~impl()
	{
		@autoreleasepool
		{
			if (tag != 0) [[NSSpellChecker sharedSpellChecker] closeSpellDocumentWithTag:tag];
		}
	}
};

platform::spell_checker::spell_checker(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}

platform::spell_checker::~spell_checker() = default;

bool platform::spell_checker::available() const
{
	return _impl != nullptr;
}

std::string platform::spell_checker::diagnostics() const
{
	return {};
}

bool platform::spell_checker::check_word(const std::string_view word)
{
	if (!_impl || word.empty()) return true;
	@autoreleasepool
	{
		NSString* const str = ns_string(word);
		if (str.length == 0) return true;
		const NSRange misspelled = [[NSSpellChecker sharedSpellChecker] checkSpellingOfString:str
		                                                                           startingAt:0
		                                                                             language:_impl->language
		                                                                                 wrap:NO
		                                                               inSpellDocumentWithTag:_impl->tag
		                                                                            wordCount:nullptr];
		return misspelled.location == NSNotFound;
	}
}

std::vector<std::string> platform::spell_checker::suggest(const std::string_view word)
{
	std::vector<std::string> results;
	if (!_impl || word.empty()) return results;
	@autoreleasepool
	{
		NSString* const str = ns_string(word);
		if (str.length == 0) return results;
		NSArray<NSString*>* const guesses =
			[[NSSpellChecker sharedSpellChecker] guessesForWordRange:NSMakeRange(0, str.length)
			                                                inString:str
			                                                language:_impl->language
			                                  inSpellDocumentWithTag:_impl->tag];
		results.reserve(guesses.count);
		for (NSString* guess in guesses) results.push_back(std_string(guess));
	}
	return results;
}

void platform::spell_checker::add_word(const std::string_view word)
{
	if (!_impl || word.empty()) return;
	@autoreleasepool
	{
		[[NSSpellChecker sharedSpellChecker] learnWord:ns_string(word)];
	}
}

std::shared_ptr<platform::spell_checker> platform::create_spell_checker(const std::string_view language_tag)
{
	@autoreleasepool
	{
		auto state = std::make_unique<spell_checker::impl>();
		state->tag = [NSSpellChecker uniqueSpellDocumentTag];
		if (!language_tag.empty()) state->language = ns_string(language_tag);
		return std::shared_ptr<spell_checker>(new spell_checker(std::move(state)));
	}
}

bool platform::begin_file_drag(platform::window*, std::span<const core::file_path>)
{
	return false;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Shell verbs, Finder reveal, eject, Open With, sharing, printing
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

void platform::show_in_file_browser(const core::file_path path)
{
	if (platform::detail::agent_skips_opening("show_in_file_browser")) return;
	@autoreleasepool
	{
		if (NSURL* const url = file_url_for(to_file_system_path(path)))
			[[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ url ]];
	}
}

void platform::show_in_file_browser(const core::folder_path path)
{
	if (platform::detail::agent_skips_opening("show_in_file_browser")) return;
	@autoreleasepool
	{
		if (NSURL* const url = file_url_for(to_file_system_path(path)))
			[[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ url ]];
	}
}

std::vector<platform::open_with_entry> platform::assoc_handlers(const std::string_view ext)
{
	std::vector<open_with_entry> result;
	@autoreleasepool
	{
		std::string_view clean = ext;
		if (clean.starts_with('.')) clean.remove_prefix(1);
		if (clean.empty()) return result;

		UTType* const type = [UTType typeWithFilenameExtension:ns_string(clean)];
		if (!type) return result;

		NSArray<NSURL*>* const apps = [[NSWorkspace sharedWorkspace] URLsForApplicationsToOpenContentType:type];
		for (NSURL* app_url in apps)
		{
			if (!app_url.isFileURL || app_url.path.length == 0) continue;
			NSString* const display_name = [[NSFileManager defaultManager] displayNameAtPath:app_url.path];
			const std::string app_path = std_string(app_url.path);

			open_with_entry entry;
			entry.name = display_name ? std_string(display_name) : app_path;
			entry.invoke = [app_path](const std::vector<core::file_path>& files,
			                          const std::vector<core::folder_path>& folders) -> bool
			{
				if (platform::detail::agent_skips_opening("open_with")) return false;
				@autoreleasepool
				{
					NSMutableArray<NSURL*>* urls = [NSMutableArray array];
					for (const auto& f : files)
						if (NSURL* u = file_url_for(to_file_system_path(f))) [urls addObject:u];
					for (const auto& d : folders)
						if (NSURL* u = file_url_for(to_file_system_path(d))) [urls addObject:u];
					NSURL* const target_app = file_url_for(app_path);
					if (!target_app || urls.count == 0) return false;

					NSWorkspaceOpenConfiguration* const cfg = [NSWorkspaceOpenConfiguration configuration];
					[[NSWorkspace sharedWorkspace] openURLs:urls
					                   withApplicationAtURL:target_app
					                          configuration:cfg
					                      completionHandler:nil];
					return true;
				}
			};
			result.push_back(std::move(entry));
		}
	}
	return result;
}

bool platform::can_eject()
{
	return true;
}

bool platform::eject(const core::folder_path path)
{
	@autoreleasepool
	{
		NSURL* const url = file_url_for(to_file_system_path(path));
		if (!url) return false;
		NSError* error = nil;
		return [[NSWorkspace sharedWorkspace] unmountAndEjectDeviceAtURL:url error:&error] == YES;
	}
}

platform::file_op_result platform::install(core::file_path, core::folder_path, std::string_view, bool, bool)
{
	return {file_op_result_code::failed, "install is not available on macOS"};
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
	return true;
}

bool platform::share_files(const std::vector<core::file_path>& files, const std::string_view)
{
	if (platform::detail::agent_skips_opening("share_files")) return false;
	@autoreleasepool
	{
		if (!NSApp || files.empty()) return false;
		NSMutableArray<NSURL*>* urls = [NSMutableArray arrayWithCapacity:files.size()];
		for (const auto& file : files)
			if (NSURL* u = file_url_for(to_file_system_path(file))) [urls addObject:u];
		if (urls.count == 0) return false;

		NSWindow* const key_window = [NSApp keyWindow] ? [NSApp keyWindow] : [NSApp mainWindow];
		NSView* const content = key_window ? key_window.contentView : nil;
		if (!content) return false;

		NSSharingServicePicker* const picker = [[NSSharingServicePicker alloc] initWithItems:urls];
		const NSRect anchor = NSMakeRect(content.bounds.size.width * 0.5, content.bounds.size.height * 0.5, 1.0, 1.0);
		[picker showRelativeToRect:anchor ofView:content preferredEdge:NSRectEdgeMinY];
		return true;
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Global NSMenu bar with live NSMenuDelegate::menuNeedsUpdate:, standard App menu, and activation
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	struct menu_node
	{
		platform::app_menu_item spec;
		std::vector<std::shared_ptr<menu_node>> children;
	};

	NSString* key_equivalent_for(const platform::key key)
	{
		if (platform::is_letter(key))
		{
			const char ch = static_cast<char>('a' + (std::to_underlying(key) - std::to_underlying(platform::key::a)));
			return [[NSString alloc] initWithBytes:&ch length:1 encoding:NSASCIIStringEncoding];
		}
		if (platform::is_digit(key))
		{
			const char ch = static_cast<char>('0' + (std::to_underlying(key) - std::to_underlying(platform::key::d0)));
			return [[NSString alloc] initWithBytes:&ch length:1 encoding:NSASCIIStringEncoding];
		}
		switch (key)
		{
		case platform::key::enter: return @"\r";
		case platform::key::tab: return @"\t";
		case platform::key::space: return @" ";
		case platform::key::backspace: return @"\b";
		case platform::key::escape: return @"\x1b";
		case platform::key::del:
		{
			const unichar ch = NSDeleteCharacter;
			return [NSString stringWithCharacters:&ch length:1];
		}
		case platform::key::left:
		{
			const unichar ch = NSLeftArrowFunctionKey;
			return [NSString stringWithCharacters:&ch length:1];
		}
		case platform::key::right:
		{
			const unichar ch = NSRightArrowFunctionKey;
			return [NSString stringWithCharacters:&ch length:1];
		}
		case platform::key::up:
		{
			const unichar ch = NSUpArrowFunctionKey;
			return [NSString stringWithCharacters:&ch length:1];
		}
		case platform::key::down:
		{
			const unichar ch = NSDownArrowFunctionKey;
			return [NSString stringWithCharacters:&ch length:1];
		}
		case platform::key::comma: return @",";
		case platform::key::period: return @".";
		case platform::key::minus: return @"-";
		case platform::key::equal: return @"=";
		case platform::key::left_bracket: return @"[";
		case platform::key::right_bracket: return @"]";
		case platform::key::semicolon: return @";";
		case platform::key::slash: return @"/";
		default: break;
		}
		if (key >= platform::key::f1 && key <= platform::key::f12)
		{
			const unichar ch = static_cast<unichar>(NSF1FunctionKey + (std::to_underlying(key) -
			                                                           std::to_underlying(platform::key::f1)));
			return [NSString stringWithCharacters:&ch length:1];
		}
		return @"";
	}

	NSEventModifierFlags modifier_mask_for(const uint32_t state)
	{
		NSEventModifierFlags mask = 0;
		if (state & platform::keyboard_accelerator_t::meta) mask |= NSEventModifierFlagCommand;
		if (state & platform::keyboard_accelerator_t::control) mask |= NSEventModifierFlagControl;
		if (state & platform::keyboard_accelerator_t::alt) mask |= NSEventModifierFlagOption;
		if (state & platform::keyboard_accelerator_t::shift) mask |= NSEventModifierFlagShift;
		return mask;
	}
}

@interface LDMenuItemBox : NSObject
- (std::shared_ptr<menu_node>)node;
- (void)setNode:(std::shared_ptr<menu_node>)node;
@end

@implementation LDMenuItemBox
{
	std::shared_ptr<menu_node> _node;
}

- (std::shared_ptr<menu_node>)node
{
	return _node;
}

- (void)setNode:(std::shared_ptr<menu_node>)node
{
	_node = std::move(node);
}
@end

@interface LDMenuController : NSObject <NSMenuDelegate>
- (void)invokeItem:(NSMenuItem*)sender;
- (void)quitApplication:(id)sender;
@end

namespace
{
	NSMenuItem* build_ns_item(const std::shared_ptr<menu_node>& node, LDMenuController* controller);

	void populate_ns_menu(NSMenu* menu, const std::vector<std::shared_ptr<menu_node>>& nodes,
	                      LDMenuController* controller)
	{
		[menu removeAllItems];
		bool prev_sep = true;
		for (const auto& child : nodes)
		{
			if (!child) continue;
			if (child->spec.separator)
			{
				if (!prev_sep) [menu addItem:[NSMenuItem separatorItem]];
				prev_sep = true;
				continue;
			}
			prev_sep = false;
			if (NSMenuItem* item = build_ns_item(child, controller)) [menu addItem:item];
		}
		while (menu.numberOfItems > 0 && [menu itemAtIndex:menu.numberOfItems - 1].isSeparatorItem)
			[menu removeItemAtIndex:menu.numberOfItems - 1];
	}

	void apply_item_state(NSMenuItem* item, const platform::app_menu_item& spec)
	{
		item.title = ns_string(spec.title);
		item.enabled = spec.enabled ? YES : NO;
		item.state = spec.checked ? NSControlStateValueOn : NSControlStateValueOff;
		if (spec.accelerator)
		{
			item.keyEquivalent = key_equivalent_for(spec.accelerator->key);
			item.keyEquivalentModifierMask = modifier_mask_for(spec.accelerator->key_state);
		}
		else
		{
			item.keyEquivalent = @"";
			item.keyEquivalentModifierMask = 0;
		}
	}

	std::shared_ptr<menu_node> make_menu_node(const platform::app_menu_item& item)
	{
		auto node = std::make_shared<menu_node>();
		node->spec = item;
		node->children.reserve(item.children.size());
		for (const auto& child : item.children) node->children.push_back(make_menu_node(child));
		return node;
	}

	NSMenuItem* build_ns_item(const std::shared_ptr<menu_node>& node, LDMenuController* controller)
	{
		const bool is_submenu = !node->children.empty() || static_cast<bool>(node->spec.on_open);
		LDMenuItemBox* box = [[LDMenuItemBox alloc] init];
		box.node = node;

		NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:ns_string(node->spec.title)
		                                              action:is_submenu ? nil : @selector(invokeItem:)
		                                       keyEquivalent:@""];
		item.representedObject = box;
		if (is_submenu)
		{
			NSMenu* sub = [[NSMenu alloc] initWithTitle:ns_string(node->spec.title)];
			sub.autoenablesItems = NO;
			sub.delegate = controller;
			populate_ns_menu(sub, node->children, controller);
			item.submenu = sub;
		}
		else
		{
			item.target = controller;
		}
		apply_item_state(item, node->spec);
		return item;
	}

	LDMenuController* g_menu_controller = nil;
	std::vector<std::shared_ptr<menu_node>> g_top_menus;

	// Hoists About, Settings, and Quit into the macOS Application menu, returning copies for the app menu.
	void extract_role_items(std::vector<std::shared_ptr<menu_node>>& nodes, std::shared_ptr<menu_node>& about_item,
	                        std::shared_ptr<menu_node>& settings_item, std::shared_ptr<menu_node>& quit_item)
	{
		std::erase_if(nodes, [&](const std::shared_ptr<menu_node>& node)
		{
			if (!node) return true;
			if (node->spec.role == platform::app_menu_role::about && !about_item)
			{
				about_item = node;
				return true;
			}
			if (node->spec.role == platform::app_menu_role::settings && !settings_item)
			{
				settings_item = node;
				return true;
			}
			if (node->spec.role == platform::app_menu_role::quit && !quit_item)
			{
				quit_item = node;
				return true;
			}
			if (!node->children.empty()) extract_role_items(node->children, about_item, settings_item, quit_item);
			return false;
		});
	}
}

@implementation LDMenuController
- (void)invokeItem:(NSMenuItem*)sender
{
	LDMenuItemBox* box = [sender.representedObject isKindOfClass:[LDMenuItemBox class]]
	                         ? static_cast<LDMenuItemBox*>(sender.representedObject)
	                         : nil;
	if (!box || !box.node || !box.node->spec.invoke) return;
	const platform::dispatch_scope dispatching;
	box.node->spec.invoke();
}

- (void)quitApplication:(id)sender
{
	(void)sender;
	const platform::dispatch_scope dispatching;
	platform::quit(0);
}

- (void)menuNeedsUpdate:(NSMenu*)menu
{
	// Locate the parent NSMenuItem whose submenu is `menu` to support on_open dynamic submenus.
	NSMenu* supermenu = menu.supermenu;
	if (supermenu)
	{
		const NSInteger idx = [supermenu indexOfItemWithSubmenu:menu];
		if (idx >= 0)
		{
			NSMenuItem* parent_item = [supermenu itemAtIndex:idx];
			LDMenuItemBox* box = [parent_item.representedObject isKindOfClass:[LDMenuItemBox class]]
			                         ? static_cast<LDMenuItemBox*>(parent_item.representedObject)
			                         : nil;
			if (box && box.node && box.node->spec.on_open)
			{
				const platform::dispatch_scope dispatching;
				auto fresh = box.node->spec.on_open();
				box.node->children.clear();
				box.node->children.reserve(fresh.size());
				for (const auto& child : fresh) box.node->children.push_back(make_menu_node(child));
				// Strip items hoisted into the macOS Application menu so dynamic rebuilds never re-duplicate them.
				std::shared_ptr<menu_node> ignored_about;
				std::shared_ptr<menu_node> ignored_settings;
				std::shared_ptr<menu_node> ignored_quit;
				extract_role_items(box.node->children, ignored_about, ignored_settings, ignored_quit);
				populate_ns_menu(menu, box.node->children, self);
			}
		}
	}

	for (NSMenuItem* item in menu.itemArray)
	{
		LDMenuItemBox* box = [item.representedObject isKindOfClass:[LDMenuItemBox class]]
		                         ? static_cast<LDMenuItemBox*>(item.representedObject)
		                         : nil;
		if (!box || !box.node) continue;
		if (box.node->spec.on_update)
		{
			const platform::dispatch_scope dispatching;
			box.node->spec.on_update(box.node->spec);
		}
		if (!box.node->spec.accelerator)
		{
			if (box.node->spec.role == platform::app_menu_role::settings)
				box.node->spec.accelerator =
					platform::keyboard_accelerator_t{platform::key::comma, platform::keyboard_accelerator_t::meta};
			else if (box.node->spec.role == platform::app_menu_role::quit)
				box.node->spec.accelerator =
					platform::keyboard_accelerator_t{platform::key::q, platform::keyboard_accelerator_t::meta};
		}
		apply_item_state(item, box.node->spec);
	}
}
@end

void platform::set_app_menu_bar(const std::span<const app_menu_item> menus)
{
	@autoreleasepool
	{
		if (!NSApp) return;
		if (!g_menu_controller) g_menu_controller = [[LDMenuController alloc] init];

		g_top_menus.clear();
		g_top_menus.reserve(menus.size());
		for (const auto& top : menus) g_top_menus.push_back(make_menu_node(top));

		std::shared_ptr<menu_node> about_item;
		std::shared_ptr<menu_node> settings_item;
		std::shared_ptr<menu_node> quit_item;
		extract_role_items(g_top_menus, about_item, settings_item, quit_item);

		NSMenu* main_menu = [[NSMenu alloc] initWithTitle:@"MainMenu"];
		NSString* app_name = ns_string(core::app_name().empty() ? std::string_view("Application") : core::app_name());

		// Standard macOS Application menu.
		NSMenuItem* app_top = [[NSMenuItem alloc] initWithTitle:app_name action:nil keyEquivalent:@""];
		NSMenu* app_menu = [[NSMenu alloc] initWithTitle:app_name];
		app_menu.autoenablesItems = NO;
		app_menu.delegate = g_menu_controller;

		if (about_item)
		{
			if (about_item->spec.title.empty()) about_item->spec.title = std::string("About ") + std_string(app_name);
			[app_menu addItem:build_ns_item(about_item, g_menu_controller)];
		}
		else
		{
			NSMenuItem* def_about =
				[[NSMenuItem alloc] initWithTitle:[NSString stringWithFormat:@"About %@", app_name]
			                               action:@selector(orderFrontStandardAboutPanel:)
			                        keyEquivalent:@""];
			def_about.target = NSApp;
			[app_menu addItem:def_about];
		}

		[app_menu addItem:[NSMenuItem separatorItem]];

		if (settings_item)
		{
			if (!settings_item->spec.accelerator)
				settings_item->spec.accelerator =
					keyboard_accelerator_t{key::comma, keyboard_accelerator_t::meta};
			[app_menu addItem:build_ns_item(settings_item, g_menu_controller)];
			[app_menu addItem:[NSMenuItem separatorItem]];
		}

		NSMenu* services_menu = [[NSMenu alloc] initWithTitle:@"Services"];
		NSMenuItem* services_item = [[NSMenuItem alloc] initWithTitle:@"Services" action:nil keyEquivalent:@""];
		services_item.submenu = services_menu;
		[app_menu addItem:services_item];
		[NSApp setServicesMenu:services_menu];

		[app_menu addItem:[NSMenuItem separatorItem]];

		NSMenuItem* hide_item = [[NSMenuItem alloc] initWithTitle:[NSString stringWithFormat:@"Hide %@", app_name]
		                                                   action:@selector(hide:)
		                                            keyEquivalent:@"h"];
		hide_item.target = NSApp;
		[app_menu addItem:hide_item];

		NSMenuItem* hide_others = [[NSMenuItem alloc] initWithTitle:@"Hide Others"
		                                                     action:@selector(hideOtherApplications:)
		                                              keyEquivalent:@"h"];
		hide_others.keyEquivalentModifierMask = NSEventModifierFlagOption | NSEventModifierFlagCommand;
		hide_others.target = NSApp;
		[app_menu addItem:hide_others];

		NSMenuItem* show_all = [[NSMenuItem alloc] initWithTitle:@"Show All"
		                                                  action:@selector(unhideAllApplications:)
		                                           keyEquivalent:@""];
		show_all.target = NSApp;
		[app_menu addItem:show_all];

		[app_menu addItem:[NSMenuItem separatorItem]];

		if (quit_item)
		{
			if (!quit_item->spec.accelerator)
				quit_item->spec.accelerator = keyboard_accelerator_t{key::q, keyboard_accelerator_t::meta};
			[app_menu addItem:build_ns_item(quit_item, g_menu_controller)];
		}
		else
		{
			NSMenuItem* def_quit = [[NSMenuItem alloc] initWithTitle:[NSString stringWithFormat:@"Quit %@", app_name]
			                                                  action:@selector(quitApplication:)
			                                           keyEquivalent:@"q"];
			def_quit.target = g_menu_controller;
			[app_menu addItem:def_quit];
		}

		app_top.submenu = app_menu;
		[main_menu addItem:app_top];

		for (const auto& top : g_top_menus)
		{
			if (!top || top->spec.separator) continue;
			NSMenuItem* top_item = build_ns_item(top, g_menu_controller);
			if (top_item) [main_menu addItem:top_item];
		}

		[NSApp setMainMenu:main_menu];
	}
}

void platform::set_app_activation_policy(const app_activation_policy policy)
{
	@autoreleasepool
	{
		if (!NSApp) return;
		const NSApplicationActivationPolicy ns_policy = policy == app_activation_policy::accessory
		                                                    ? NSApplicationActivationPolicyAccessory
		                                                    : NSApplicationActivationPolicyRegular;
		[NSApp setActivationPolicy:ns_policy];
		if (policy == app_activation_policy::regular) [NSApp activateIgnoringOtherApps:YES];
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Native full-size-content titlebar insets & Dock reopen handling
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	NSWindow* ns_window_from_sdl(void* const sdl_ptr)
	{
		if (!sdl_ptr) return nil;
		auto* const sdl_window = static_cast<SDL_Window*>(sdl_ptr);
		const SDL_PropertiesID props = SDL_GetWindowProperties(sdl_window);
		if (!props) return nil;
		void* const raw = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
		return raw ? (__bridge NSWindow*)raw : nil;
	}

	void compute_titlebar_insets(NSWindow* window, platform::titlebar_insets& insets)
	{
		insets = {};
		if (!window) return;
		if ((window.styleMask & NSWindowStyleMaskFullScreen) != 0)
		{
			insets.native_buttons = false;
			return;
		}

		const CGFloat scale = std::max<CGFloat>(1.0, window.backingScaleFactor);
		NSButton* const zoom = [window standardWindowButton:NSWindowZoomButton];
		NSButton* const close = [window standardWindowButton:NSWindowCloseButton];
		if (zoom && zoom.superview)
		{
			const NSRect zoom_frame = zoom.frame;
			const CGFloat right_pt = zoom_frame.origin.x + zoom_frame.size.width + 12.0;
			const CGFloat height_pt = std::max<CGFloat>(28.0, zoom_frame.size.height + 14.0);
			insets.left = static_cast<int>(std::lround(right_pt * scale));
			insets.height = static_cast<int>(std::lround(height_pt * scale));
			insets.native_buttons = true;
		}
		else if (close)
		{
			insets.left = static_cast<int>(std::lround(76.0 * scale));
			insets.height = static_cast<int>(std::lround(28.0 * scale));
			insets.native_buttons = true;
		}
	}

	core::move_only_function<void()> g_dock_reopen_handler;
	id g_dock_observer = nil;
}

bool platform::sys::configure_native_drawn_caption(void* const sdl_window, titlebar_insets& insets)
{
	@autoreleasepool
	{
		NSWindow* window = ns_window_from_sdl(sdl_window);
		if (!window)
		{
			insets = {};
			return false;
		}
		window.styleMask |= NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
		                    NSWindowStyleMaskFullSizeContentView;
		window.titlebarAppearsTransparent = YES;
		window.titleVisibility = NSWindowTitleHidden;
		compute_titlebar_insets(window, insets);
		return insets.native_buttons;
	}
}

void platform::sys::refresh_native_titlebar_insets(void* const sdl_window, titlebar_insets& insets)
{
	@autoreleasepool
	{
		compute_titlebar_insets(ns_window_from_sdl(sdl_window), insets);
	}
}

void platform::sys::set_native_dark_caption(void* const sdl_window, const bool dark)
{
	@autoreleasepool
	{
		NSWindow* const window = ns_window_from_sdl(sdl_window);
		if (!window) return;
		window.appearance = [NSAppearance appearanceNamed:(dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua)];
	}
}

void platform::sys::install_dock_reopen_handler(core::move_only_function<void()> on_reopen)
{
	@autoreleasepool
	{
		if (g_dock_observer)
		{
			[[NSNotificationCenter defaultCenter] removeObserver:g_dock_observer];
			g_dock_observer = nil;
		}
		g_dock_reopen_handler = std::move(on_reopen);
		if (!g_dock_reopen_handler) return;

		g_dock_observer = [[NSNotificationCenter defaultCenter]
			addObserverForName:NSApplicationDidBecomeActiveNotification
			            object:NSApp
			             queue:[NSOperationQueue mainQueue]
			        usingBlock:^(NSNotification*)
		{
			bool any_visible = false;
			for (NSWindow* w in NSApp.windows)
			{
				if (w.isVisible && !w.isMiniaturized)
				{
					any_visible = true;
					break;
				}
			}
			if (!any_visible && g_dock_reopen_handler)
			{
				const platform::dispatch_scope dispatching;
				g_dock_reopen_handler();
			}
		}];
	}
}
