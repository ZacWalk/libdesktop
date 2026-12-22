// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the SDL backend asks of macOS that only AppKit answers, in the platform's fenced Objective-C.
// The caption's appearance, accent colour and high contrast; the title bar's insets; dragging out of a window; the
// file dialogs' availability; the system's spell checker; and the global menu bar, whose enabled shortcuts are withheld
// from ui (sdl_os_menu_takes_key) and whose choices are reported as PF_EV_MENU.

#import <AppKit/AppKit.h>

#include "sdl_internal.h"

#include <math.h>
#include <string.h>

/* The NSWindow SDL made for the window. */
static NSWindow* ns_window_of(SDL_Window* window)
{
	if (window == NULL)
	{
		return nil;
	}
	const SDL_PropertiesID props = SDL_GetWindowProperties(window);
	if (props == 0)
	{
		return nil;
	}
	void* raw = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
	return raw != NULL ? (__bridge NSWindow*)raw : nil;
}

/* The caption's appearance: a window keeps its own while the application follows the system's. */
bool sdl_os_set_dark_caption(SDL_Window* window, bool dark)
{
	@autoreleasepool
	{
		NSWindow* ns_window = ns_window_of(window);
		if (ns_window == nil)
		{
			return false;
		}
		ns_window.appearance = [NSAppearance appearanceNamed:(dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua)];
		return true;
	}
}

/* The accent colour the user chose in System Settings, as 0xAABBGGRR. */
uint32_t sdl_os_accent(void)
{
	@autoreleasepool
	{
		NSColor* accent = [[NSColor controlAccentColor] colorUsingColorSpace:[NSColorSpace sRGBColorSpace]];
		if (accent == nil)
		{
			return 0;
		}
		CGFloat red = 0;
		CGFloat green = 0;
		CGFloat blue = 0;
		CGFloat alpha = 0;
		[accent getRed:&red green:&green blue:&blue alpha:&alpha];
		return UINT32_C(0xFF000000) | ((uint32_t)lround(blue * 255.0) << 16) | ((uint32_t)lround(green * 255.0) << 8) |
		       (uint32_t)lround(red * 255.0);
	}
}

/* What macOS adds to pf_capabilities: the dark caption, dragging out of a window from a press (sdl_os_drag_start), and
   the global menu bar (sdl_os_global_menu), which the SDL core sets as pf_native_begin.global_menu. */
uint32_t sdl_os_caps(void)
{
	return PF_CAP_DARK_CAPTION | PF_CAP_DRAG_OUT | PF_CAP_GLOBAL_MENU;
}

/* The user asked for high contrast in the system's accessibility settings. */
bool sdl_os_high_contrast(void)
{
	@autoreleasepool
	{
		return [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldIncreaseContrast];
	}
}

/* The file dialogs are SDL's Cocoa ones, NSOpenPanel and NSSavePanel, which every macOS has. */
bool sdl_os_file_dialogs_available(void)
{
	return true;
}

/* The title bar's insets over a drawn caption: the traffic lights lie at the left,
   their zoom button's right edge and 12 points past it, and a window in full screen has none. Points are scaled to the
   window's pixels. */
void sdl_appkit_titlebar_insets(const pf_native* native, pf_titlebar_insets* out)
{
	memset(out, 0, sizeof *out);
	@autoreleasepool
	{
		NSWindow* const window = native != NULL ? ns_window_of(native->handle) : nil;
		if (window == nil || (window.styleMask & NSWindowStyleMaskFullScreen) != 0)
		{
			return;
		}

		const CGFloat scale = fmax(1.0, window.backingScaleFactor);
		NSButton* const zoom = [window standardWindowButton:NSWindowZoomButton];
		NSButton* const close = [window standardWindowButton:NSWindowCloseButton];
		if (zoom != nil && zoom.superview != nil)
		{
			const NSRect frame = zoom.frame;
			out->left = (int32_t)lround((frame.origin.x + frame.size.width + 12.0) * scale);
			out->height = (int32_t)lround(fmax(28.0, frame.size.height + 14.0) * scale);
			out->native_buttons = true;
		}
		else if (close != nil)
		{
			out->left = (int32_t)lround(76.0 * scale);
			out->height = (int32_t)lround(28.0 * scale);
			out->native_buttons = true;
		}
	}
}

/* The window's drag source. The session's end is reported to the window it started in as PF_EV_DRAG_DONE, with the
   effect performed. AppKit tells it inside SDL's event pump, on the loop's thread. */
@interface sdl_drag_source : NSObject <NSDraggingSource>
@property(nonatomic, assign) SDL_WindowID window;
@property(nonatomic, assign) uint32_t effects;
@end

static sdl_drag_source* active_drag = nil;

@implementation sdl_drag_source

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
	sourceOperationMaskForDraggingContext:(NSDraggingContext)context
{
	(void)session;
	(void)context;
	const uint32_t effects = self.effects != 0 ? self.effects : PF_DROP_COPY;
	NSDragOperation mask = 0;
	if ((effects & PF_DROP_COPY) != 0)
	{
		mask |= NSDragOperationCopy;
	}
	if ((effects & PF_DROP_MOVE) != 0)
	{
		mask |= NSDragOperationMove;
	}
	if ((effects & PF_DROP_LINK) != 0)
	{
		mask |= NSDragOperationLink;
	}
	return mask;
}

- (void)draggingSession:(NSDraggingSession*)session endedAtPoint:(NSPoint)point operation:(NSDragOperation)operation
{
	(void)session;
	(void)point;
	uint32_t performed = 0;
	if ((operation & NSDragOperationMove) != 0)
	{
		performed = PF_DROP_MOVE;
	}
	else if ((operation & NSDragOperationCopy) != 0)
	{
		performed = PF_DROP_COPY;
	}
	else if ((operation & NSDragOperationLink) != 0)
	{
		performed = PF_DROP_LINK;
	}
	if (active_drag == self)
	{
		active_drag = nil;
	}
	pf_native* const native = sdl_native_of(self.window);
	if (native != NULL)
	{
		pf_event event;
		memset(&event, 0, sizeof event);
		event.kind = PF_EV_DRAG_DONE;
		event.effect = performed;
		(void)sdl_report(native, &event);
	}
}

@end
static NSString* ns_string_of(const dd_string text)
{
	NSString* const str = [[NSString alloc] initWithBytes:text.p length:text.len encoding:NSUTF8StringEncoding];
	return str != nil ? str : @"";
}

static void drag_add(NSMutableArray<NSDraggingItem*>* items, id<NSPasteboardWriting> writer, NSImage* icon)
{
	NSDraggingItem* const item = [[NSDraggingItem alloc] initWithPasteboardWriter:writer];
	[item setDraggingFrame:NSMakeRect(0, 0, 64, 64) contents:icon];
	[items addObject:item];
}

/* Starts a drag of data's files, text, HTML, PNG or pixels from the press that is down in window: a mouse-down or a
   drag of the left button, which AppKit's dragging session needs as its event. Without one the drag is unsupported;
   DD_EXISTS while another runs. */
dd_status sdl_os_drag_start(SDL_Window* window, const pf_clip_data* data, uint32_t effects)
{
	@autoreleasepool
	{
		NSWindow* const ns_window = ns_window_of(window);
		NSEvent* const event = NSApp.currentEvent;
		if (active_drag != nil)
		{
			return DD_EXISTS;
		}
		if (ns_window == nil || event == nil)
		{
			return DD_UNSUPPORTED;
		}
		if (event.type != NSEventTypeLeftMouseDown && event.type != NSEventTypeLeftMouseDragged)
		{
			return DD_UNSUPPORTED;
		}

		NSMutableArray<NSDraggingItem*>* const items = [NSMutableArray array];

		for (size_t i = 0; i < data->files.len; ++i)
		{
			NSString* const path = ns_string_of(data->files.p[i]);
			if (path.length != 0)
			{
				drag_add(items, [NSURL fileURLWithPath:path], [[NSWorkspace sharedWorkspace] iconForFile:path]);
			}
		}

		if (data->text.len != 0)
		{
			drag_add(items, ns_string_of(data->text), nil);
		}

		if (data->html.len != 0 || data->png.len != 0 || data->image.pixels != NULL)
		{
			NSPasteboardItem* const item = [[NSPasteboardItem alloc] init];
			if (data->html.len != 0)
			{
				[item setString:ns_string_of(data->html) forType:NSPasteboardTypeHTML];
			}

			dd_arena arena;
			sdl_arena(&arena, 4096);
			dd_view_u8 png = data->png;
			if (png.len == 0 && data->image.pixels != NULL && sdl_encode_png(&data->image, &arena, &png) != DD_OK)
			{
				png.len = 0;
			}
			if (png.len != 0)
			{
				[item setData:[NSData dataWithBytes:png.p length:png.len] forType:NSPasteboardTypePNG];
			}
			dd_arena_free(&arena);

			if (item.types.count != 0)
			{
				drag_add(items, item, nil);
			}
		}

		if (items.count == 0)
		{
			return DD_INVALID_ARGUMENT;
		}

		sdl_drag_source* const source = [[sdl_drag_source alloc] init];
		source.window = SDL_GetWindowID(window);
		source.effects = effects;
		active_drag = source;
		NSDraggingSession* const session = [ns_window.contentView beginDraggingSessionWithItems:items
		                                                                                  event:event
		                                                                                 source:source];
		if (session == nil)
		{
			if (active_drag == source)
			{
				active_drag = nil;
			}
			return DD_IO;
		}
		return DD_OK;
	}
}
/* The system's spell checker, one document tag for each language asked for, kept until the process ends: a handle is
   its index plus one, and the one for the user's own language has no language named. */
@interface sdl_spell_host : NSObject
@property(nonatomic, assign) NSInteger tag;
@property(nonatomic, copy) NSString* language;
@end

@implementation sdl_spell_host
@end

enum
{
	SPELL_LANGUAGES = 4
};

static NSMutableArray<sdl_spell_host*>* spell_hosts;
static NSMutableArray<NSString*>* spell_tags;

static sdl_spell_host* spell_host_of(uintptr_t handle)
{
	if (spell_hosts == nil || handle == 0 || handle > spell_hosts.count)
	{
		return nil;
	}
	return spell_hosts[handle - 1];
}

bool sdl_os_spell_available(void)
{
	@autoreleasepool
	{
		return [NSSpellChecker sharedSpellChecker] != nil;
	}
}

dd_status sdl_os_spell_open(dd_string language, uintptr_t* handle)
{
	*handle = 0;
	@autoreleasepool
	{
		NSString* const tag = ns_string_of(language);
		if (spell_hosts == nil)
		{
			spell_hosts = [NSMutableArray array];
			spell_tags = [NSMutableArray array];
		}
		for (NSUInteger i = 0; i < spell_hosts.count; ++i)
		{
			if ([spell_tags[i] isEqualToString:tag])
			{
				*handle = (uintptr_t)i + 1;
				return DD_OK;
			}
		}
		if (spell_hosts.count == SPELL_LANGUAGES)
		{
			return DD_LIMIT;
		}

		NSString* chosen = nil;
		if (tag.length != 0)
		{
			for (NSString* const available in [NSSpellChecker sharedSpellChecker].availableLanguages)
			{
				NSString* dashed = [available stringByReplacingOccurrencesOfString:@"_" withString:@"-"];
				if ([available caseInsensitiveCompare:tag] == NSOrderedSame ||
				    [dashed caseInsensitiveCompare:tag] == NSOrderedSame)
				{
					chosen = available;
					break;
				}
			}
			if (chosen == nil)
			{
				return DD_NOT_FOUND;
			}
		}

		sdl_spell_host* const host = [[sdl_spell_host alloc] init];
		host.tag = [NSSpellChecker uniqueSpellDocumentTag];
		host.language = chosen;
		[spell_hosts addObject:host];
		[spell_tags addObject:tag];
		*handle = (uintptr_t)spell_hosts.count;
		return DD_OK;
	}
}

bool sdl_os_spell_check(uintptr_t handle, dd_string word)
{
	@autoreleasepool
	{
		sdl_spell_host* const host = spell_host_of(handle);
		NSString* const str = ns_string_of(word);
		if (host == nil || str.length == 0)
		{
			return true;
		}
		const NSRange misspelled = [[NSSpellChecker sharedSpellChecker] checkSpellingOfString:str
		                                                                           startingAt:0
		                                                                             language:host.language
		                                                                                 wrap:NO
		                                                               inSpellDocumentWithTag:host.tag
		                                                                            wordCount:NULL];
		return misspelled.location == NSNotFound;
	}
}

/* The guesses, best first, their UTF-8 laid end to end in storage. Nothing is written unless all of them fit. */
dd_status sdl_os_spell_suggest(uintptr_t handle, dd_string word, dd_slice_u8 storage, dd_slice_string out,
                               size_t* count)
{
	*count = 0;
	@autoreleasepool
	{
		sdl_spell_host* const host = spell_host_of(handle);
		NSString* const str = ns_string_of(word);
		if (host == nil || str.length == 0)
		{
			return DD_OK;
		}
		NSArray<NSString*>* const guesses = [[NSSpellChecker sharedSpellChecker]
		       guessesForWordRange:NSMakeRange(0, str.length)
		                  inString:str
		                  language:host.language
		    inSpellDocumentWithTag:host.tag];
		const NSUInteger n = MIN(guesses.count, (NSUInteger)PF_SPELL_SUGGESTIONS);
		size_t bytes = 0;
		for (NSUInteger i = 0; i < n; ++i)
		{
			bytes += strlen([guesses[i] UTF8String]);
		}
		if (n > out.len || bytes > storage.len)
		{
			return DD_TOO_SMALL;
		}
		size_t at = 0;
		for (NSUInteger i = 0; i < n; ++i)
		{
			const char* const utf8 = [guesses[i] UTF8String];
			const size_t len = strlen(utf8);
			if (len != 0)
			{
				memcpy(storage.p + at, utf8, len);
			}
			out.p[i] = dd_string_make(storage.p + at, len);
			at += len;
		}
		*count = n;
		return DD_OK;
	}
}

dd_status sdl_os_spell_add(uintptr_t handle, dd_string word)
{
	@autoreleasepool
	{
		if (spell_host_of(handle) == nil)
		{
			return DD_NOT_FOUND;
		}
		NSString* const str = ns_string_of(word);
		if (str.length == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		[[NSSpellChecker sharedSpellChecker] learnWord:str];
		return DD_OK;
	}
}

void sdl_os_shell_end(void)
{
	@autoreleasepool
	{
		if (spell_hosts != nil)
		{
			NSSpellChecker* const checker = [NSSpellChecker sharedSpellChecker];
			for (sdl_spell_host* const host in spell_hosts)
			{
				[checker closeSpellDocumentWithTag:host.tag];
			}
			spell_hosts = nil;
		}
		spell_tags = nil;
		active_drag = nil;
	}
}
/* ---- The global menu bar ---- */

/* The shortcut modifiers a key equivalent takes: the PF_MOD_* bits of a shortcut, not REPEAT or ALTGR. */
enum
{
	MENU_SHORTCUT_MODS = PF_MOD_SHIFT | PF_MOD_CTRL | PF_MOD_ALT | PF_MOD_META
};

/* A shortcut as one number: its key, and its shortcut modifiers above it. */
static uint32_t chord_of(const uint16_t key, const uint16_t mods)
{
	return (uint32_t)(key & 0xFF) | ((uint32_t)(mods & MENU_SHORTCUT_MODS) << 8);
}

/* The key equivalent AppKit matches for a key, or nil where it has none: letters, digits, the function keys, and the
   keys a US keyboard puts on the punctuation. A letter is upper case where Shift is part of the shortcut. */
static NSString* key_equivalent_of(const uint16_t key, const uint16_t mods)
{
	if (key >= 'A' && key <= 'Z')
	{
		const char letter = (char)((mods & PF_MOD_SHIFT) != 0 ? key : key - 'A' + 'a');
		return [NSString stringWithFormat:@"%c", letter];
	}
	if (key >= '0' && key <= '9')
	{
		return [NSString stringWithFormat:@"%c", (char)key];
	}
	if (key >= PF_KEY_F1 && key < PF_KEY_F1 + 12)
	{
		return [NSString stringWithFormat:@"%C", (unichar)(NSF1FunctionKey + (key - PF_KEY_F1))];
	}
	switch (key)
	{
	case 0x09: return @"\t";
	case 0x0D: return @"\r";
	case 0x1B: return @"\x1b";
	case 0x20: return @" ";
	case 0x21: return [NSString stringWithFormat:@"%C", (unichar)NSPageUpFunctionKey];
	case 0x22: return [NSString stringWithFormat:@"%C", (unichar)NSPageDownFunctionKey];
	case 0x23: return [NSString stringWithFormat:@"%C", (unichar)NSEndFunctionKey];
	case PF_KEY_HOME: return [NSString stringWithFormat:@"%C", (unichar)NSHomeFunctionKey];
	case PF_KEY_LEFT: return [NSString stringWithFormat:@"%C", (unichar)NSLeftArrowFunctionKey];
	case PF_KEY_UP: return [NSString stringWithFormat:@"%C", (unichar)NSUpArrowFunctionKey];
	case PF_KEY_RIGHT: return [NSString stringWithFormat:@"%C", (unichar)NSRightArrowFunctionKey];
	case PF_KEY_DOWN: return [NSString stringWithFormat:@"%C", (unichar)NSDownArrowFunctionKey];
	case 0xBA: return @";";
	case 0xBB: return @"=";
	case 0xBC: return @",";
	case 0xBD: return @"-";
	case 0xBE: return @".";
	case 0xBF: return @"/";
	case 0xC0: return @"`";
	case 0xDB: return @"[";
	case 0xDC: return @"\\";
	case 0xDD: return @"]";
	case 0xDE: return @"'";
	default: return nil;
	}
}

static NSEventModifierFlags shortcut_mask(const uint16_t mods)
{
	NSEventModifierFlags flags = 0;
	if ((mods & PF_MOD_SHIFT) != 0)
	{
		flags |= NSEventModifierFlagShift;
	}
	if ((mods & PF_MOD_CTRL) != 0)
	{
		flags |= NSEventModifierFlagControl;
	}
	if ((mods & PF_MOD_ALT) != 0)
	{
		flags |= NSEventModifierFlagOption;
	}
	if ((mods & PF_MOD_META) != 0)
	{
		flags |= NSEventModifierFlagCommand;
	}
	return flags;
}

@interface sdl_menu_choice : NSObject
@property(nonatomic, assign) uint32_t action;
@property(nonatomic, assign) SDL_WindowID window;
@property(nonatomic, assign) BOOL noRepeat;
@end

@implementation sdl_menu_choice
@end

@interface sdl_menu_target : NSObject
- (void)choose:(NSMenuItem*)item;
@end

@implementation sdl_menu_target

/* Reports the choice as PF_EV_MENU to the window whose menu it is: the loop runs the command through that window's ui,
   as its own menu bar's row would. AppKit calls this inside SDL's event pump, on the loop's thread. An entry that does
   not repeat is not run again by a key held down. */
- (void)choose:(NSMenuItem*)item
{
	sdl_menu_choice* const choice = item.representedObject;
	if (choice == nil)
	{
		return;
	}
	if (choice.noRepeat && [NSApp currentEvent].isARepeat)
	{
		return;
	}
	pf_native* const native = sdl_native_of(choice.window);
	if (native == NULL)
	{
		return;
	}

	pf_event event;
	memset(&event, 0, sizeof event);
	event.kind = PF_EV_MENU;
	event.value = choice.action;
	(void)sdl_report(native, &event);
}

@end

static sdl_menu_target* menu_target;
static NSMutableSet<NSNumber*>* menu_chords;
static SDL_WindowID menu_window;

static NSMenu* menu_named(NSString* title)
{
	NSMenu* const menu = [[NSMenu alloc] initWithTitle:title];
	menu.autoenablesItems = NO;
	return menu;
}

static NSMenuItem* item_of(NSString* title, id target, SEL action, NSString* key, NSEventModifierFlags mask)
{
	NSMenuItem* const item = [[NSMenuItem alloc] initWithTitle:title
														action:action
												 keyEquivalent:(key != nil ? key : @"")];
	if (key != nil)
	{
		item.keyEquivalentModifierMask = mask;
	}
	item.target = target;
	return item;
}

/* A standard item keeps its shortcut unless a published entry has it. The shortcut is recorded for
   sdl_os_menu_takes_key, so ui does not run the command as well. */
static NSMenuItem* standard_item(NSString* title, SEL action, const uint16_t vk, const uint16_t mods,
                                 NSMutableSet<NSNumber*>* chords)
{
	NSString* shortcut = nil;
	const uint32_t chord = chord_of(vk, mods);
	if (vk != 0 && ![chords containsObject:@(chord)])
	{
		shortcut = key_equivalent_of(vk, mods);
		if (shortcut != nil)
		{
			[chords addObject:@(chord)];
		}
	}
	return item_of(title, nil, action, shortcut, shortcut_mask(mods));
}

/* An enabled entry's shortcut is recorded in chords, so the key-down is withheld from ui: the menu runs the command. */
static NSMenuItem* entry_item(const pf_menu_entry* entry, const uint16_t key, const uint16_t mods,
                              const SDL_WindowID window, const bool held, NSMutableSet<NSNumber*>* chords)
{
	NSString* const shortcut = key != 0 ? key_equivalent_of(key, mods) : nil;
	NSMenuItem* const item =
		item_of(ns_string_of(entry->text), menu_target, @selector(choose:), shortcut, shortcut_mask(mods));

	sdl_menu_choice* const choice = [[sdl_menu_choice alloc] init];
	choice.action = entry->command;
	choice.window = window;
	choice.noRepeat = (entry->flags & PF_MENU_NO_REPEAT) != 0;
	item.representedObject = choice;
	item.state = (entry->flags & PF_MENU_CHECKED) != 0 ? NSControlStateValueOn : NSControlStateValueOff;
	item.enabled = !held && (entry->flags & PF_MENU_DISABLED) == 0 && entry->command != 0;
	if (shortcut != nil && item.enabled)
	{
		[chords addObject:@(chord_of(key, mods))];
	}
	return item;
}

/* The entries of the bar from at up to the end of the menu they are in - the next title, the PF_MENU_END of their
   submenu, or the bar's end - into menu, in order: a separator is one, never two together nor first; a submenu opens
   its own, and is left out where it has none; an item with a role is the application menu's, so it is left out here.
   Returns where it stopped. */
static size_t add_entries(NSMenu* menu, const pf_menu_bar* bar, size_t at, const SDL_WindowID window, const bool held,
                          const uint32_t depth, NSMutableSet<NSNumber*>* chords)
{
	while (at < bar->len)
	{
		const pf_menu_entry* const entry = &bar->p[at];
		switch ((pf_menu_entry_kind)entry->kind)
		{
		case PF_MENU_TITLE: return at;
		case PF_MENU_END: return at + 1;
		case PF_MENU_SEPARATOR:
			if (menu.numberOfItems != 0 && !menu.itemArray.lastObject.isSeparatorItem)
			{
				[menu addItem:[NSMenuItem separatorItem]];
			}
			++at;
			break;
		case PF_MENU_SUBMENU:
		{
			NSMenu* const sub = menu_named(ns_string_of(entry->text));
			at = add_entries(sub, bar, at + 1, window, held, depth + 1, chords);
			if (sub.numberOfItems != 0 && depth < 8)
			{
				NSMenuItem* const item = item_of(ns_string_of(entry->text), nil, nil, nil, 0);
				item.submenu = sub;
				item.enabled = !held && (entry->flags & PF_MENU_DISABLED) == 0;
				[menu addItem:item];
			}
			break;
		}
		case PF_MENU_ITEM:
			if (entry->role == UI_COMMAND_ROLE_NONE)
			{
				[menu addItem:entry_item(entry, entry->key, entry->mods, window, held, chords)];
			}
			++at;
			break;
		}
	}
	return at;
}

typedef struct
{
	const pf_menu_entry* about;
	const pf_menu_entry* settings;
	const pf_menu_entry* quit;
} menu_roles;

static void find_roles(const pf_menu_bar* bar, menu_roles* roles)
{
	for (size_t i = 0; i < bar->len; ++i)
	{
		const pf_menu_entry* const entry = &bar->p[i];
		if (entry->kind != PF_MENU_ITEM)
		{
			continue;
		}
		if (entry->role == UI_COMMAND_ROLE_ABOUT && roles->about == NULL)
		{
			roles->about = entry;
		}
		if (entry->role == UI_COMMAND_ROLE_SETTINGS && roles->settings == NULL)
		{
			roles->settings = entry;
		}
		if (entry->role == UI_COMMAND_ROLE_QUIT && roles->quit == NULL)
		{
			roles->quit = entry;
		}
	}
}

/* A role's entry where its command has a key, else the standard accelerators for Settings and Quit. */
static NSMenuItem* role_item(const pf_menu_entry* entry, const uint16_t key, const uint16_t mods,
                             const SDL_WindowID window, const bool held, NSMutableSet<NSNumber*>* chords)
{
	return entry->key != 0 ? entry_item(entry, entry->key, entry->mods, window, held, chords)
	                       : entry_item(entry, key, mods, window, held, chords);
}

/* Shows the bar: the application menu, then the bar's menus. A role's entry takes its place in the application menu
   where the bar has one, else the standard item does. held dims the bar's menus and the role entries, which the window
   refuses while a modal dialog holds it; the standard items stay. The bar is copied. */
void sdl_os_global_menu(pf_native* native, const pf_menu_bar* bar)
{
	@autoreleasepool
	{
		if (native == NULL || native->handle == NULL || NSApp == nil)
		{
			return;
		}
		if (menu_target == nil)
		{
			menu_target = [[sdl_menu_target alloc] init];
		}

		const pf_menu_bar none = {NULL, 0, 0, false};
		const pf_menu_bar* const menus = bar != NULL ? bar : &none;
		const bool held = menus->held;
		const SDL_WindowID window = SDL_GetWindowID(native->handle);
		NSMutableSet<NSNumber*>* const chords = [NSMutableSet set];
		NSString* const name = [NSProcessInfo processInfo].processName;

		menu_roles roles;
		memset(&roles, 0, sizeof roles);
		find_roles(menus, &roles);

		/* The bar's menus first: the standard items skip the shortcuts they take. */
		NSMenu* const main = menu_named(@"");
		size_t at = 0;
		while (at < menus->len)
		{
			const pf_menu_entry* const title = &menus->p[at];
			if (title->kind != PF_MENU_TITLE)
			{
				++at;
				continue;
			}
			NSMenu* const menu = menu_named(ns_string_of(title->text));
			at = add_entries(menu, menus, at + 1, window, held, 0, chords);
			if (menu.numberOfItems != 0)
			{
				NSMenuItem* const item = item_of(ns_string_of(title->text), nil, nil, nil, 0);
				item.submenu = menu;
				item.enabled = !held;
				[main addItem:item];
			}
		}

		NSMenu* const app = menu_named(name);
		if (roles.about != NULL)
		{
			[app addItem:entry_item(roles.about, roles.about->key, roles.about->mods, window, held, chords)];
		}
		else
		{
			[app addItem:item_of([@"About " stringByAppendingString:name], nil,
			                     @selector(orderFrontStandardAboutPanel:), nil, 0)];
		}
		[app addItem:[NSMenuItem separatorItem]];
		if (roles.settings != NULL)
		{
			[app addItem:role_item(roles.settings, 0xBC, PF_MOD_META, window, held, chords)];
			[app addItem:[NSMenuItem separatorItem]];
		}
		NSMenu* const services = menu_named(@"");
		NSMenuItem* const services_item = item_of(@"Services", nil, nil, nil, 0);
		services_item.submenu = services;
		[app addItem:services_item];
		NSApp.servicesMenu = services;
		[app addItem:[NSMenuItem separatorItem]];
		[app addItem:standard_item([@"Hide " stringByAppendingString:name], @selector(hide:), 'H', PF_MOD_META,
		                           chords)];
		[app addItem:standard_item(@"Hide Others", @selector(hideOtherApplications:), 'H', PF_MOD_META | PF_MOD_ALT,
		                           chords)];
		[app addItem:standard_item(@"Show All", @selector(unhideAllApplications:), 0, 0, chords)];
		[app addItem:[NSMenuItem separatorItem]];
		if (roles.quit != NULL)
		{
			[app addItem:role_item(roles.quit, 'Q', PF_MOD_META, window, held, chords)];
		}
		else
		{
			[app addItem:standard_item([@"Quit " stringByAppendingString:name], @selector(terminate:), 'Q', PF_MOD_META,
			                           chords)];
		}

		NSMenuItem* const app_item = item_of(name, nil, nil, nil, 0);
		app_item.submenu = app;
		[main insertItem:app_item atIndex:0];

		NSApp.mainMenu = main;
		menu_chords = chords;
		menu_window = window;
	}
}

bool sdl_os_menu_takes_key(const pf_native* native, const uint16_t key, const uint16_t mods)
{
	if (native == NULL || native->handle == NULL || menu_chords == nil)
	{
		return false;
	}
	if (SDL_GetWindowID(native->handle) != menu_window)
	{
		return false;
	}
	return [menu_chords containsObject:@(chord_of(key, mods))];
}

void sdl_os_menu_end(void)
{
	@autoreleasepool
	{
		if (NSApp != nil && menu_chords != nil)
		{
			NSApp.mainMenu = nil;
		}
		menu_chords = nil;
		menu_window = 0;
		menu_target = nil;
	}
}
