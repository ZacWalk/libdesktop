# libdesktop::ui

The interface an application is built from, the same on every platform. ui is
written over `platform::window` and render's devices alone, so `src/ui` has no
operating-system folder; it builds wherever the layers below do.

## Using it

Link `libdesktop::ui` and include `libdesktop/ui.h`: render and the vocabulary -
`ui/fwd.h`, `ui/style.h`, `ui/command.h`, `ui/frame.h` and `ui/app.h`. Include
the other headers below where used; `ui/views.h` brings in the text models and
views.

## Headers

Each header's comments are its reference.

| Header | What it holds |
|---|---|
| `ui/fwd.h` | The application's `icon_index`, forward declarations, pointer aliases |
| `ui/style.h` | The palette (`style::colors`), the tones a row's text reads in, and the animation helpers |
| `ui/command.h` | `command` and `run_command`, the one way a command runs; the keys a command shows; the styles of edits and toolbars, the spelling dictionary an edit is given, the chrome's glyphs and which caption button a command is |
| `ui/events.h` | Typed event structs, unified `gesture_event`, `control_event`, `controller_event` and `frame_event` `std::variant`s, and compile-time checked `ui::dispatch` / `ui::dispatch_or` |
| `ui/frame.h` | `frame_host` (with single virtual `on_event(const frame_event&)`), `frame_style`, `frame`, `window_frame`, `dialog_frame`, `create_app_frame`, the bubble, `null_frame`, saving and restoring the focus, and input given from outside |
| `ui/app.h` | `ui::app`, the UI's part of the application |
| `ui/elements.h` | Elements, flex layout, hit testing and controllers, `element_host`, the scroller and the named bands and marks on its bar, frame elements, the looks entries' states are drawn in, and text, link, icon, divider and padding elements |
| `ui/selectable_text.h` | `selectable_text`, text to read - wrapped, selected as a text field's is, its web and mail addresses links - and `selectable_texts`, the one selection a panel's texts share |
| `ui/table_element.h` | Element tables: ordinary tree-owned cells, shared column sizing, optional headings that sort the rows and resize the columns, and optional scrolling |
| `ui/table_headings.h` | The band of headings any table draws over its rows: its look, the sort a click leaves, row sort keys, and the heading and divider controllers |
| `ui/list_selection.h` | `list_selection`: which of a list's entries are selected, the keyboard's cursor and the anchor a range starts from, by the rules every list that selects follows; `is_drag` and `edge_scroll`: when a press becomes a drag and how fast a drag held at an end carries the list |
| `ui/controls.h` | `control` and core drawn controls - buttons, edits, sliders, toolbars, date fields, drop-down lists and progress bars - mnemonic parsing, `walk_tree` and `on_control_used` |
| `ui/edit_model.h` | Window-free control models tested without a window: `text_edit_model`, `date_edit_model`, slider track coordinate mapping and spelling word ranges |
| `ui/menu.h` | The drawn menu: `menu_host`, `menu_session`, `menu_row_state`, `menu_level_state`, `open_menu_session` and `track_drawn_menu` |
| `ui/bubble.h` | The drawn bubble: `bubble_ops`, `bubble_placement`, `place_bubble` and `create_drawn_bubble` |
| `ui/tab_view.h` | `tab_strip` (`make_tab_strip`), `tab_view`, `tab_styles`, `tab_events` and `tab_page` |
| `ui/input_manager.h` | Per-frame control input and focus management: `control_host`, `caption_button_tracker`, `is_tab_stop` and `input_manager` |
| `ui/compose.h` | Composing an interface: `column`, `row` and `stack` of what they hold, `grow` and `item`, `spacer`, `divider` and `scroll`; `label`, `heading`, `text`, `link` and `icon`; and the controls, made here alone, with what they show and tell - `push_button`, `command_link`, `checkbox`, `radio_button`, `radio_group`, `text_input`, `text_area`, `slider`, `date_input`, `tabs`, `dropdown` and `progress` |
| `ui/app_bars.h` | The toolbar areas an application draws round its content: `title_bar`, `status_bar`, `arrange_bar`, `arrange_title_bar`, the caption buttons, `command_tooltips` and `pointer_dwell` |
| `ui/completion.h` | What a box with completions shows and where it comes from: `completion_item` and `completion_results`, the `completion_provider` that ranks items off the UI thread, and the `completion_router` that chooses a provider by a prefix |
| `ui/completion_box.h` | The box: `completion_session`, its editing state; `completion_list`, the results as an element; `completion_popup`, the window they show in; and `completion_box`, the edit that ties them together |
| `ui/breadcrumbs.h` | `breadcrumbs`: where something is, as an address box shows it while nobody types in it |
| `ui/dialogs.h` | The drawn form, message box and choice, shown over a frame on every platform, and `shown_dialogs`, the dialogs showing now |
| `ui/media_controls.h` | A media player's controls: `media_transport` - play and pause, the scrubber, mute and the volume, the streams menu - and `media_previews`, the pictures the scrubber's bubble shows |
| `ui/menu_bar.h` | `make_menu_bar`; the `command_set` an application's keys run commands through, with its two-key chords (`key_chords`); and `menu_bar_titles`, where a menu bar shows each title |
| `ui/agent.h` | The agent mode: `agent_host`, the session's options and tiers, jobs, the tools any window answers, and the `agent_app` hooks an application answers ([mcp.md](mcp.md)) |
| `ui/shell.h` | `shell`, the simple application, its `shell_options`, `key_input` and `step_pacer`; `canvas_element`, `surface_element` and `render_to_surface`; its agent mode, `serve_agent`; and `run`, which names an application and runs it |
| `ui/text_types.h`, `ui/syntax.h` | Text locations, selections and styles, and the syntax highlighters: standard C++ alone |
| `ui/text/*.h` | `text_buffer` and `text_line`, `view_host`, the Markdown model, table layout, spelling and the clipboard seam |
| `ui/views/*.h`, `ui/views.h` | The text, document, list, CSV, hex and Markdown views, the flex document panel, the scroll bar, the splitter, `view_theme` and `view_context` |
| `ui/test_support.h` | Headless fakes, in `ui::test`: a fixed-grid measure context, a draw context that records - and one whose textures record what reaches them - a view host, a control host, a window that lays a tree out and gives its controls input, and a clipboard |

## The application

A `ui::app` is a `platform::app` with what a frame asks of it: `wants_gpu()`,
`key_down`, `text_input`, `focus_mode()` and `track_menu`, which shows a menu a
frame raised - usually `parent->track_menu(bounds, commands)`. It is made
before `platform::run`, and its constructor installs the palette, with the
colours the running system theme decides; an application with its own palette
installs it on the UI thread with `style::set_palette`. Controls read the
palette as they draw, so one installed later - light to dark - reaches those
already made; an edit's field is `edit_background` until `edit::set_background`
pins a colour of the application's. The installed palette takes its fields from
the system, as Diffractor shows them; ImageWalker's dark look and Potato make
theirs dark with white text, `style::dark_edit_background` and
`dark_edit_text`. In `init` the application makes its window with
`ui::create_app_frame(app, store, host, style)`, which starts the renderer,
restores the window's saved place from the store and titles it with the
application's name; the application saves the place itself, with
`window_frame::save_placement`. Closing the window asks `can_exit()`, and quits
if it agrees. The [README](../README.md#using-it) has a whole program.

The application supplies:

- its values of `icon_index`, the code points of its icon font; a
  value-initialized one is none. `ui::mirrored(icon)` marks one drawn turned
  round left to right - an arrow to a screen on the left from a font whose
  glyph points right - which every icon drawn by `draw_icon`, a toolbar's
  button or a menu's row, honours: no backend's text turns a glyph, so it is
  drawn by the software renderer at the window's size and colour, turned, and
  kept;
- the chrome's glyphs, `ui::set_chrome_icons(...)`, where it has them - a
  menu's check, check boxes, radio buttons and the caption buttons - from the
  icon font render was given. Each left none is drawn as a shape - a stroked
  check, a box outlined or filled and ticked, a ring with its middle filled, the
  caption buttons' lines and squares - so a new application's show with no icon
  font at all;
- render's hooks, where it uses what they serve
  ([render.md](render.md#hooks-the-application-sets)).

## The shell

`ui::shell` (`ui/shell.h`) is the simple application: one window - opened where
it was last time, or else centred in the screen's work area at its size, no
larger than the work area - with the menu bar its menus make over the content it
makes, and keys offered to its commands before the application. The menus and
content are made just after the window, before anyone sees it, so they can read
its scale; a window that cannot be made ends the application with exit code 1.

It answers everything a `ui::app` and an `element_host` must, so an application
overrides `make_content`, and `make_menus`, `start`, `key` and `stop` where it
uses them; one that needs more - several frames - is a `ui::app` with hosts of
its own. A key goes to its commands (`commands()`, a `command_set` over its
menus, to which the application adds its own) and then to `key`; the shell's
`key_down` is final, so no application's own can take the keys from them.
`shell_options::drawn_caption` has the application draw the window's caption: a
`title_bar` at the top of its content, as Potato's is, answering
`frame_host::is_caption_area`. A toolbar button's command shows its tooltip once
the pointer rests on it (`command_hover` and `tick`, through
`command_tooltips`); an application that overrides `command_hover` shows its
own. The wheel goes to the element under the pointer that scrolls, and the
pointer moving over or leaving content with nothing to answer it paints nothing
again. A lost graphics device frees the content's textures, which it makes again
at its next paint. `initial_options()` lets an application settle its options
from its command line or settings before the window is made - an offscreen test
run, say. `serve_agent` turns on its agent mode from the command line, its
commands named by their ids - its menus' rows without one by their rows - and
its content listed as a whole, which a game's scene needs ([mcp.md](mcp.md)).

A realtime application - a game, an emulator - sets
`shell_options::steps_per_second`, and the shell owns the loop: it calls `step`
at that fixed rate, at most five steps at once, so a stall is dropped rather
than caught up, then `present`, which paints the content again unless the
application presents another way. An application that writes each step's sound
to an `audio_stream` hands it to `pace_by`, and its steps keep the sound card's
time instead: one whenever the stream has room for another block, so the sound
neither runs dry nor overflows as the wall clock drifts from it.
`pace_by(nullptr)` - after the stream refused a write, say - goes back to the
clock, and `paced_by()` says which paces it now. `ui::step_pacer` is that rule
alone, for an application that steps on its own thread: its `wait()` is how long
that thread waits before asking again.

Minimized, the application stands still and hears `minimized()`, where a
looping sound stops, unless `run_minimized` keeps it stepping, as an emulator
playing a tune does; `pause` stands it still too, and neither catches the time
up after. `step_rate` changes the rate from the next step, as a game's speed
setting does, and `quit(code)` ends the application with that exit code once the
current step is done. `run_steps(count, script)` runs steps back to back as fast
as they go, pumping events and presenting the content between them, for a
capture or a test that must land on the same steps however long each takes to
draw: the script, called before each step with its number, holds the keys it
reads and queues input, and ends the run early by answering false.

The steps read `keys()`: what is held, and what was pressed or released since
the step before, so a tap shorter than a step is kept. A held key repeats to
`key`, but never repeats a menu command it invoked. Losing the keyboard lets go
of every key, as does letting a key go while the menu bar or an open menu has
the keyboard. `ui::app::key_up` is how the shell hears a release, which a frame
offers the application outside a dialog.

`canvas_element` draws what its callback draws, clipped to its bounds.
`surface_element` shows a picture the application makes - an emulator's screen,
a frame its own renderer drew - fitted, by whole multiples where it can, and
centred, or wherever `place` puts it - a zoom of it, clipped to the element. A
new picture of the same size updates its texture in place and
re-presents the window's scene over the picture alone (`frame::redraw(bounds)`),
so nothing is painted again. A picture in the application's own memory - an
emulator's frame buffer - is presented as a view (`core::packed_view`), which
the element copies into a surface it keeps and writes over in place while
nothing else holds it. `render_to_surface` draws an element with no window, for
a headless capture.

## Composing an interface

`ui/compose.h` builds an interface from what the library draws, so an
application says what it shows rather than how to draw it, as
[examples/hello](../examples/hello/main.cpp) does. Each function returns a
uniquely owned `std::unique_ptr` of its concrete type to move into the tree;
`ui::bind(raw_ptr, factory_call)` captures a non-owning pointer to a child while
moving ownership into its parent container in one expression. Every composed
element is laid out, drawn and given input as any element is.

- `column` and `row` hold what they are given - elements, controls, vectors of
  them, and nulls, which are left out, so what shows only sometimes is written
  in place - in a flex container. `flex_options` gives the justification; how
  what they hold sits across the line - stretched across a column and centred
  in a row unless it says otherwise; whether a row wraps; the gap; the padding;
  and whether the container itself grows. `stack` lays what it holds over one
  another, the first at the back: each fills it or, aligned, is as large as it
  asks at that end or in the middle, and the pointer goes to the one in front.
- `grow` gives an element what its line leaves, by weight, and `item` any flex
  item layout besides; `spacer` is room, what the line leaves or a fixed length;
  `divider` and `vertical_divider` are lines across a column and down a row; and
  `scroll` holds content taller than its room, scrolled by the wheel and the bar
  it shows, shrinking to what its line leaves.
- `label` is a line of text, `heading` one in the title face, `text` text
  wrapped to its width, `link` text that runs a function and `icon` a glyph of
  the icon font. A text element given other text is measured again at the next
  layout, which the application asks its host for.
- The controls are made here and nowhere else, each with what it shows and
  tells, every style left as it is unless asked: `push_button`, with an icon or
  without, which the primary role makes the default button and whose label stays
  centred where it is laid out shorter than its text; `command_link`, a large
  button with an icon, a title and a line of details; `checkbox`;
  `radio_button`, of a group the application numbers itself, and
  `radio_group`, buttons in a group of their own; `text_input` and
  `text_area`, which start from a size of their own, since an edit is as large
  as its owner makes it, as does `slider` - whose `on_change` hears each value,
  tracking while a drag goes on, not once it settles; `date_input`; `tabs`;
  `dropdown`; and `progress`. Each is a control of `ui/controls.h` (or `ui/tab_view.h` for `tabs`), which an
  application that lays its controls out itself places as it likes. Their
  accessors share names: `text()` is what a button, an edit, a date field or a
  drop-down list shows, `checked()` whether a button is, `value()` where a
  slider, a date field or a progress bar is, and `selected()` and `select`
  which of a drop-down list's items or a tab view's pages is chosen; each setter
  takes the same name, and what code sets is not reported.

`ui::run<App>(name, argc, argv, args...)` is what such an application's `main`
returns: it names the application - its log, settings and folders are named from
it - then makes it with `args` and runs it.

A tab view (`tabs`) shows the chosen tab's page under a tab strip, one page at a
time, and is as tall as its tallest page, so choosing another moves nothing
round it. A press on a tab chooses it. While the strip has the keyboard, Left and
Right, and Ctrl+Tab, Ctrl+Page Down, Ctrl+Shift+Tab and Ctrl+Page Up, choose the
next tab and the one before, wrapping round, and Home and End the first and the
last; the Ctrl keys reach the view from any control on its page that leaves
them. The keyboard on a page put away goes to the strip, and the window lays the
page shown out again. Pages added, removed or renamed by code, and a page it
shows, are not reported.

A tab strip (`make_tab_strip`) is that row of tabs alone, over what the
application shows of the chosen tab itself - a document's view. `tab_styles` say
how it looks and what it offers: each tab an entry of the strip - the chosen one
in `selection_fill`, the one under the pointer in `hover_fill`, and the
keyboard's ring round the chosen one - or the chosen tab raised into its page
with a line of the accent along its top, as a document's tabs are drawn, in the
application's colours and fonts where it gives them; tabs as wide as their
titles, sharing the strip alike, or no wider than a most; a button that closes
each tab, as a middle click on it does, and one after the last that asks for
another; and whether the strip takes the keyboard, by a press and by Tab, or
leaves it with the document, whose application steps through the tabs. The strip
tells its owner what the user chose or asks for; the owner closes and adds tabs,
and gives the strip its tabs again.

A drop-down list (`dropdown`) shows the chosen one of a list on a button that
drops the list down in a drawn menu, the chosen one checked, and is as wide as
its widest label. The arrows, Home, End, Page Up and Page Down choose another in
place, as the wheel does while it has the keyboard, and Space, F4, Alt with an
arrow and a press drop the list down. The form dialog's choices are drop-down
lists. A radio group (`radio_group`) is radio buttons in a group of their own,
one checked, down a column or along a row; the arrows move along it, wrapping
round, checking the button they land on. A progress bar (`progress`) is the
status bar's pill along the whole control, filled as far as the work has got or,
while how much is unknown, with a third of it sliding along, redrawn each tick;
it takes no input.

## Frames

A `ui::frame` draws what its `frame_host` draws: the host lays out and paints,
and hears the pointer, keys, ticks, drops and focus. The application's window, a
dialog, a pane, a popup and a bubble are all frames, the same on every
platform, and any of them makes frames of its own. One with its own window on
the desktop is a `ui::window_frame` - the application's, which
`create_app_frame` makes - with its title, placement, caption, the system's
commands and closing; a dialog's is a `ui::dialog_frame`, which `create_dlg`
makes, adding its modal wait, its answer and its place over its owner. A pane
(`ui::pane`, `ui/pane.h`) is a region of a window drawn by a host of its own - a
view, a panel, a strip beside the content: an element of its parent's tree,
which owns it, whose frame is composed into its window's surface, sharing the
renderer with no native window or device of its own, on every platform. Every
pane is a `ui::pane_of<Host>`, which owns its host: `Host`, a `frame_host` or an
`element_host`, is made after the pane, from the pane and whatever else its
constructor takes, and may keep the pane by reference, since the pane outlasts
it. Whatever holds the pane reaches the host through `host()`. The pane goes as
the element it is, with the tree that owns it: its host lets go of its gesture
and hears nothing more, then goes, before the pane does. Popups stay separate
windows, and a dialog or popup of a window
made `frame_style::offscreen` is offscreen too. `frame_style::presentation` makes a frame a presentation
window ([platform](platform.md#windows-and-input)) - what the application shows
on another screen, placed with `window_bounds` at a monitor's bounds - drawn in
its monitor's scale rather than its owner's, as a popup is, given no keyboard
however it is pressed, and offscreen where its owner is. `ui::no_frame()` stands
in for a frame of any kind that does not exist, and `ui::null_frame`, which it
is, is what a test's frame derives from.

A frame belongs to whoever made it - a window's to the host it draws, as a
member, and a pane's to the pane - and refers to that owner by reference: nothing
shares a frame. An owner may destroy its window's frame and what the frame serves
in either order: a control or a pane destroyed while it holds the keyboard or the
pointer lets them go quietly - nothing it held is told, since it is going - and
the frame left with the keyboard hears so once the event loop next runs, found
again by id, so nothing of the owner's is called while its parts are destroyed. A
window's frame must still go before the renderer shuts down - `ui::shell` lets it
go in `final_exit`, and an application that is its own window's host does the
same. What else must reach a frame later - a command that outlasts its window, a
tooltip, a dialog's record, an agent's target - keeps its id (`frame::id()`) and
finds it again with `ui::find_frame`, which answers null once the frame has gone;
`frame::listener()` is the host it draws. A frame deleted while an event is
dispatched lasts until the event returns
([platform](platform.md#the-application)), but is found by id no more.

Hover bubbles measure against the work area of the display holding their
anchor, padding and shadow included. If neither side fits, they try the other
axis. Long text can use extra width before the popup clips content too large for
that display.

- The application's window lays its host out as it is made, so the first paint
  after `platform::run` shows a laid-out tree. A dialog and a popup are laid out
  once placed (`window_bounds`, `position`) or asked (`layout()`), never before
  the call that makes them returns, so a host may keep its frame in a member and
  use it while it lays out. A pane is placed by its window's next layout, which
  finds it in the tree as it finds controls, and is laid out once placed.
- A window ticks `render::default_ticks_per_second` (five) times a second,
  whatever `frame_style::timer` says, which drives panes alone; faster frames
  come from `platform::set_frame_delay` and `frame_tick`, or one at a time from
  `platform::request_frame` ([Time](platform.md#time)). A pane's controls tick
  with its timer or, in a pane with none, with the window or dialog holding it,
  so a control waiting on work it polls for hears of it wherever it is.
- `redraw(bounds)` presents what a frame last painted again, without asking its
  host to paint, when a texture or vertices it draws changed in place - a video
  frame, a visualisation - repainting only `bounds` where the renderer can; a
  composed pane's is its region of its owner's surface.
- A pane's context menu is asked of the root host, `frame_host::menu(screen)`,
  which decides by the screen point, and shown through the application's
  `track_menu`.
- `client_to_screen` maps a frame's physical client pixels to the desktop,
  through native parents or composed regions, and `screen_to_client` maps them
  back. Native child-window bounds are parent-relative, not a screen origin for
  tooltips or popups. `client_extent` is the frame's client area in its own
  pixels. A custom-caption window paints to the edge, its status controls clear
  of the resize corner and its scrollbar wide enough to grab inside the native
  resize band. `placement` is where its window returns when restored, in screen
  coordinates, and whether it is maximized - none for a pane.
- `capture_pointer(true)` gives the frame the pointer wherever it goes, until
  `capture_pointer(false)` or the system takes it away, which ends the drag as
  `cancel_mode`; `dark_caption` draws the system's title bar dark or light to
  match the frame, where the system draws one.
- `ui::native_window(frame)` is the platform window a frame draws in - its own,
  or a pane's parent's - to own what a platform call shows over it:
  `platform::show_choice` and `message_box` are modal to it and placed over it.
- A pane follows a native child window's rules for input. Hidden, disabled or
  destroyed, it gives the keyboard to the nearest pane above it that can take it,
  or to its window. Disabled, it passes the pointer to its parent and ends any
  drag it holds. Once destroyed or disabled, it refuses `focus()`.

## The element tree

What a frame shows is built from `ui::element`s, each measured, laid out, drawn
and hit tested. The tree is owned from the top down: an application owns its
window's frame and host, a host its elements, and each element what it holds,
by `std::unique_ptr` (`ui::element_ptr`, `ui::control_ptr`,
`ui::controller_ptr`) or as members; nothing in it is shared. A child refers up
to what owns it by reference. What refers sideways, or may outlast what it
refers to, keeps an id - `element::id()`, never reused, `frame::id()`, an input
manager's - and finds it again when it needs it; traversal and focus pass
references and pointers that last the call (`ui::element&`, `ui::control*`).
The title and status bars show controls their owner keeps, which owns the bar
too; a bar borrows them (`platform::borrowed`), so one its owner lets go of
first is left out rather than reached. A container, `ui::elements`, lays its children out as a flexbox does - wrapping,
growing, shrinking and aligning them within their minimums and maximums - in
logical units its measure context scales once. Text, links, icons, dividers,
padding and the drawn controls are the library's elements; an application adds
its own.

Deleting an element, a controller, a frame or a host while an event is
dispatched leaves it in place until the outermost event has returned
([platform](platform.md#the-application)), so a handler may let go of the
subtree it is running in - a button that closes its dialog, a callback that
replaces its own content. A container walking its children - handing them an
event, a hover, a tooltip, or a visit - walks those there as it began, passing
over any taken away meanwhile, and none of them goes until the walk ends, so a
child may clear or add to the list it is in. `~element()` stops any animation keyed on the element,
and a host going stops the fades aimed at it. A control and its `input_manager`
know each other by id, so focus, hover and capture never point at a control that
has gone, whichever goes first. What an object queues for later, or hands out
as a callback, goes through a guard, so it runs only while the object is there:
an element's, controller's, frame's or host's own `guard(f)`, or a
`platform::ui_scope` it owns ([platform](platform.md#tasks)).

Layout is stored as compact values, not virtual policy objects: dimensions and
limits as full-width integers, flags and enum values compactly. The flex solver
keeps contiguous line ranges and only the item values it needs. Single-line
leaves declare a fixed measurement height, so resolving their width needs no
second virtual measurement; containers and wrapped text still reflow. Background
targets live with active animations, not in every element; a fade refers to its
element and its host, and either going ends it, so a dialog closed mid-fade goes
at once.

`panel_element` gives a group the common background, clipping and inner inset,
with no extra per-instance fields or outside margins; its parent owns the gap
between panels. `document_panel` uses the same chrome for all document views,
its background visible whatever the media overlay's opacity. Element padding is
an outside porch, flex-container padding an inside inset.

The entries of every list, grid and strip draw their states in the same looks:
`selection_fill`, full while the pane holding the entry has the keyboard and
muted otherwise, so a selection never reads as a hover; `hover_fill`;
`marquee_fill` for the band a drag from between entries draws; and
`draw_keyboard_ring` round what the keyboard is on, as a focused control shows
it. An element drawing a state of its own passes its colour to
`render_background`, which keeps the corners and repaint margin. An area with
nothing to show says so with `draw_empty_message`: faint, centred and wrapped.

Text that is read rather than edited - a description, a comment - is a
`selectable_text`: wrapped to its width, and selected by a drag, a double click
(a word) or a Shift press, as a text field's is. The web and mail addresses in
it (`core::url_ranges`) are links: a click opens one and a drag from one
selects. A panel's texts share one selection, `selectable_texts`, which each
text finds again by its name as the panel is rebuilt: a press on a text moves
the selection and the keyboard to it. The panel's owner takes the keyboard back
on a press elsewhere (`release`, leaving the selection shown dimmed), answers
Copy and Select all from it while it has the keyboard, and drops it on Escape. A
`property_tree_element` shows the prose of its rows as selectable texts named by
their ids, sharing its state's `texts`. A screen reader reads the text and reaches
each link, which it can open, and an agent reads the text and lists each link as
one that needs launch ([mcp.md](mcp.md)).

A scroll bar marks where things its content holds lie - what is selected, what
is pointed at - with `scroller::marks`, each where the thumb's centre is while
that thing is in the middle of the view, so a mark is under the thumb just while
what it marks shows; `scroll_mark_bounds` places them, so a strip that draws its
own bar marks it alike. It names its list's runs - groups, years, the sections
under a list's headings - in bands with `scroller::sections_from_runs`: runs
named alike are one band, and a run too short to see or aim at folds into the
band that follows, which the run filling most of it names. A name of several
words wraps at its words where its band has the height for every line, so a bar
need be no wider than its widest word (`table_layout::widest_word`); a name that
cannot wrap ends in an ellipsis, and a name keeps to its own band. A row's text
reads in `style::tone_text`'s colours by what it does - muted, accent, caution,
succeeded or failed - which are the palette's own.

A hit test walks the tree and hands the pointer to a `ui::controller`, which the
`element_host` keeps while the pointer stays inside the region the test says the
answer holds for: `hit_test_context` cuts out of it everything tested first and
passed over, so reaching that tests again. A controller's own bounds are never
narrowed by what covers it, and Escape cancels a press a controller holds, so
the release performs nothing. An element asks its host for work rather than
doing it - a redraw, a layout, a fresh hit test, a tooltip, an animation tick
(`host_invalid`) - which the host may merge with its own.

A controller refers to what it acts on by reference, and is let go of before any
of it goes. One made for an element names it (`controller(host, target,
bounds)`): deleting that element, or anything that holds it, lets the controller
go first. Letting go is in two steps: `released()` runs as the host lets go,
while the host, the target and what holds them are all still there, and is where
a controller undoes what it did - an Escape taking a drag back, a highlight
cleared; its destructor may run later, once the event that let it go has
returned, and reaches none of them. A host lets its controller go before it
tears down: a deleted one - a pane among them - as it is released, and one
destroyed in place, on the stack or as a member, by calling `reset_controller()`
first, as `ui::shell` does. A controller with no target refers only to what
outlives its host. The host's and the input manager's handlers each open a
dispatch scope of their own, so a test calling them directly sees what a handler
deletes go as an event's does.

One tree serves everything. A frame finds what it serves - the controls it gives
the pointer and the keyboard, in Tab order, and the panes whose frames it places
- by walking the elements its host offers (`visit_elements`) and what each names
in `visit_children`. So an element names everything it holds there,
and one that draws anything of its own draws what it holds too
(`render_children`): a control left out is neither drawn nor reached. A hidden
element hides what it holds, and a disabled one disables it. A pane, an element
with a frame of its own, is placed by its window where it was laid out after each
layout, and drawn over what holds it.

## The pointer

The pointer is one event at every layer: `platform::pointer_event` - where, the
button, the keys, and whether a press holds the pointer (`captured`) - in the
receiver's own pixels. A frame's host, the controller an `element_host` hit
tests to, and a drawn control each hear it through the same handlers:
`on_pointer_move`, `on_pointer_down`, `on_pointer_up`, `on_double_click` and
`on_pointer_leave`. Every button reaches each, so a receiver that answers one
checks `e.button`; a host's context menu comes from `frame_host::menu`, which
the platform raises apart from the right button. The wheel is a
`platform::wheel_event` - where, how far and along which axis - and `on_wheel`
answers whether it took it; a control hears the vertical one.
`ui::send_pointer` gives a frame a `platform::pointer_action` as its window's
own events would, and `ui::post_pointer` queues it on the window as the system
queues a person's ([Working the window from outside](#working-the-window-from-outside)).

## Animations

What moves - a background fading to its hover colour, an overlay fading out, a
logo drifting - is a step `ui::animate(owner, step)` runs once a frame until it
answers false. The owner keys it: animating the same owner again replaces the
step, and `stop_animation(owner)` ends it, as an owner going away must. While
any runs, the library asks the platform for each frame
([`request_frame`](platform.md#time)), so animations run in every application,
whatever it does with its own frame ticks. A step may start, replace or stop any
animation, its own included. Frames come at the display's refresh rate, whether
or not the window is seen, so an animation is a transition that ends; what moves
as long as it is shown - a spinner - moves on a frame tick.

A frame lasts the real time since the last, held between 1/240 and 1/15 of a
second so a stall cannot snap a fade to its end. `animation_step()` is the
fraction of the remaining distance a fade closes in it, so a fade takes as long
at any refresh rate; `animate_alpha` and `step_color_alpha` use it, and
`animation_step(seconds)` is the same for a frame of another length, for a fade
an application steps on its own clock - `animate_alpha::step(part)` closes
whatever part it is given. Where the renderer cannot afford fades
(`render::animations_enabled()`, false for the CPU renderer) each takes its end
at once. A test steps the animations itself with `step_animations(seconds)`, a
frame of known length, and clears them with `stop_animations()`.

## Controls

The controls - those `ui/compose.h` makes, the chrome `make_toolbar` and
`make_tab_strip` make, and the views - are drawn by the library and belong to no
frame: whatever tree holds one is where it shows. A control is laid out by flex
like the rest of the tree, measuring and arranging itself with the context its
layout is given, never through a frame, because it is laid out before a frame
finds it.

Measurement, drawing and ordinary input are virtual, so applications can add
controls. Optional system-key, caption-button and tick handlers are bound at
compile time by `control_with_features` and called only on controls that supply
them; the input manager still finds those controls through the same tree.
Checking and clicking a button are operations on `ui::button`, not on every
control.

Each frame's `ui::input_manager` knows which control has the keyboard, which the
pointer is over and which holds it, finding them in the tree as needed. Controls
have no child windows: one window holds the keyboard, and the manager says which
control has it, telling the host (`focus_changed`). A control that takes focus
while its window lacks the keyboard keeps that selection until the window gains
it. A control holding the pointer since a press that loses it before the
release - to a message box, another window, the system - hears
`on_capture_lost` and ends what the press began: a slider settles where it was
dragged, a button presses nothing. A control hears the presses it takes
(`control::takes`), the left button's unless it says otherwise
([The pointer](#the-pointer)) - a tab strip takes a middle click on a tab, which
closes it - and its frame's host then never hears them; one whose change alters
what the tree shows - a tab view's page - asks its window to lay the tree out
again (`control::invalidate_layout`).

The controls do what Diffractor uses. An edit holds UTF-8 text with `\n` line
breaks, `select` takes byte offsets, and it reports typing, not text the
application sets. It underlines the words the application's
`spelling_dictionary` rejects, and drops down completions or folders, eight rows
at a time, scrolled by the keys, the wheel and a scrollbar; it lists a typed
path's folders on a worker, once for each folder typed in, so a slow drive never
holds up typing. Given `edit_styles::complete_word`, an edit of one line or many
completes the word before its caret instead: its owner answers where the word
starts and what may replace it, the list drops down under the caret's line, and
the one chosen replaces that word alone, so a list of tags is completed one tag
at a time; moving the caret elsewhere closes it. Its context menu holds, over a
misspelled word, up to eight suggestions and adding the word to the dictionary
first; then Cut, Copy, Paste
and Delete, Undo where there is something to undo, and Select All. An edit's
owner can take Escape, Tab, Return and the arrows up and down before the
application (`edit_styles::claims_key`), and have the keys the edit has no use
for offered to the application after it (`edit_styles::forwards_unhandled_keys`),
so an application's shortcuts work while an address or a search is typed. A
multi-line edit scrolls with the wheel and with the scrollbar it shows when its
text is taller than it, and stays where it was scrolled until its caret moves;
text it is given while another control has the focus reads from its first line.

A label's `&` marks its mnemonic by the application's rule
(`ui::set_mnemonic_rule`), and `&&` is one ampersand. Windows' rule,
`anywhere`, the default, marks the character after it wherever it is - `E&xit`,
`Cu&t` - so a name or an address shown in a menu goes through
`ui::escape_mnemonic`, which doubles its ampersands, as libdesktop's own menus
pass the names, words and labels they show - a folder's name, a spelling
suggestion, a file type, a month. An application whose menus show such text as
it is reads its labels by `word_start`, where a marker comes only before a word -
`&OK`, `As &JPEG` - so `R&B`, `Fitness & Workout` and an address keep their
ampersands untouched. One before a space or at the end is shown under either
rule.

A toolbar's maximize button answers as the frame's caption button, so Windows 11
offers snap layouts over it. A toolbar lights the button its keys act on only
while it has the keyboard, and lights the same one again when the keyboard comes
back. `toolbar::open_menu(command)` drops a button's menu down from the button
as a press does, for a key that opens it - Alt+F, a browser's - and answers false
where no button shown can.

## Keys

Key codes are libdesktop's strong `enum class platform::key : uint16_t` in
`platform/input.h`, to which each backend maps its system's keys, carried
through applications, frame hosts, controls, controllers, edit callbacks and
menus. Typed text is separate UTF-8 input (`ui::text_event`), and uncommitted
IME / dead-key composition text arrives as `ui::text_editing_event` so edits
and editable document views draw preedit inline before commit. A frame offers a
key down to:

1. a control in system mode - the menu bar - in the focused frame or a parent;
2. for a system key (Alt, F10) when no typing control has the keyboard and no
   dialog is open, the application's `key_down`, then the menu bar;
3. a control that takes typing, which leaves Escape, Tab, Return and the arrows
   up and down to the application first, unless it claims them
   (`control::claims_key`), as an edit with its list of suggestions open does,
   and a box with completions;
4. otherwise the application, the controls, then the host; in a dialog the
   application is not asked, and Escape closes it.

A typing control whose traits forward unhandled keys
(`control_traits::forwards_unhandled_keys`) - a text view, an edit whose styles
say so - offers the application, outside a dialog, a key it did not use, so a
shortcut works while it has the keyboard and the keys it uses stay its own.

A key the control with the keyboard leaves goes to the elements that hold it,
innermost first (`element::key_from_within`), before Tab moves the keyboard on:
a tab view takes Ctrl+Tab there, from whichever control on its page has the
keyboard.

Windows reports AltGr as Ctrl+Alt, so a key-down says whether the layout types a
character with it (`key_state::alt_graph`). Such a key is text to a typing
control, neither a system key nor the application's shortcut, and a menu bar
answers no Ctrl+Alt at all, as a native one does not.

The application answers false for every key it does not use, or Alt+F4 and the
menus stop working. Typed text goes to the typing control that has the
keyboard, or to the application's `text_input` when its `focus_mode()` is
`text_edit`.

## Commands, menus and the menu bar

A `ui::command` is something the user can run, wherever it shows: a menu's row,
a toolbar's button, a link, a key, an agent's `command_run`. It is an aggregate,
made by naming what it sets - `ui::command{.id = "file_open", .text =
"&Open...", .accelerators = {{U'O', ctrl}}, .invoke = open}`. Its `id` names it
where its text does not - an agent, a test, a key binding - the same in every
language. Its keys are `accelerators` and, for a two-key chord, `chord`; its
`accelerator_text` names keys a menu and a bubble show in their place -
"Ctrl+Wheel". Its state is `enable`, `checked`, `visible`, its text and
`disabled_reason`: an owner keeps them up to date itself, or gives the command
an `update`, which brings them up to date just before a menu shows the command,
a toolbar draws it, a key runs it or an agent reads it.

Every way a command runs goes through `ui::run_command`: brought up to date,
then - where enabled - invoked while `ui::is_command_active()` answers true. Its
result tells whether the action ran, did not run, or failed with a logged
exception; a key can still be handled when its action fails.
`ui::on_command_start` tells the application just before each is invoked - for a
log line that says what was running should it never return - and
`ui::on_command_run` after each, so it can bring what it shows up to date once a
command has changed it.

Menus are drawn (`ui::track_drawn_menu`) in popups the frame makes, the menu
handling the keyboard, submenus and the work area's limits. A row is a command -
its check, its keys and its submenu - a separator, a row of buttons
(`command::buttons`, as cut, copy and paste are along the top of a context
menu), or an element shown and not chosen (`command::content`). `&` marks a
row's mnemonic: underlined, and its letter chooses it. A dimmed command is only
dimmed: once the pointer rests on it, a bubble beside the menu says why - its
`disabled_reason`. A row's button shows its tooltip the same way, as a toolbar's
does: its tooltip or name, its keys and why it is dimmed. Rows and tooltips show
a command's first key binding (`ui::primary_accelerator_text`);
`ui::accelerator_text` lists them all, for a keyboard reference. While a menu is
open, `ui::is_command_active()` answers true, as it does while a command runs,
and so does `ui::is_menu_active()`; the chosen command runs once the menu has
gone, with only the first true. An application that makes its commands
unavailable while one runs asks `ui::is_command_running()`, which counts the
open menus out, or the menu's own rows would dim under it - and which a menu
opened from a running command's dialog leaves true. One that tracks a menu of
its own marks it open with a `ui::menu_scope`, and a command of its own running
with a `ui::command_scope`. A press outside the menu closes it and goes no
further; the release that follows reaches the window under it as it is, so a
release with no press of its own is no click. A key let go of while the menu is
open reaches no window, and the application hears it through `ui::app::key_up`,
so a key it held is never left down.

`ui::make_menu_bar(commands)` is a control: put it first in the window's tree,
stretched across it. A tap of Alt or F10 enters menu mode (where
`platform::alt_activates_menu_bar` is true; off on macOS), Alt and a marked
letter opens a menu, and a title click leaves the keyboard where it was. On
platforms with a system global menu bar (`platform::has_global_menu_bar()`,
true on macOS), `ui::shell` publishes its menus with `ui::publish_app_menu_bar`
instead of inserting a drawn menu bar control, and custom-chrome applications
publish their `...` menu with `ui::publish_app_menu_bar(menu)`. Setting
`command::role` (`platform::app_menu_role::about`, `settings`, `quit`) hoists
standard entries into the macOS Application menu regardless of localised text;
when left `none`, `ui::build_app_menu_items` falls back to English id and title
heuristics.

A `ui::command_set` holds the commands an application's keys run. A command
added to it (`add`) is found by its id and runs by its own keys while enabled,
whether or not a menu or a toolbar shows it; a menu added to it (`add_menus`) is
searched as it stands when a key arrives - its rows, their submenus and rows of
buttons - so a menu made afresh as it opens is searched as it is now. Shortcuts
and chords do not enter hidden or disabled branches. `key`, called from the
application's `key_down`, runs the first command - added, then in the menus -
whose accelerator the key is, the keypad's digits answering for the top row's; a
caller that allows only some commands now passes which.

A command can be reached by two keys pressed one after the other, as VS Code's
`Ctrl+K Ctrl+O`: `command::chord` is the first, and its accelerator the second,
which alone is not the command's. The set offers each key to its chords before
the accelerators: the first key is taken and waits for the second, and the
chords' `waiting` hook (`command_set::chords()`) tells the application, so it
can say so, and again once the chord is over. The second key runs the command
its chord names, or ends the chord as no command, which the `unknown` hook
hears. A visible but disabled command's own chord is consumed without running
the command. A modifier pressed alone, or the first key held down, is neither
key; Escape ends a chord quietly, as does the keyboard going to another window
(`cancel`); and the second key held down after a chord repeats nothing.
`ui::shell` keeps a set over its menus (`commands()`), to which an application
adds its own commands. `ui::format_chord` names a chord's keys as a menu shows
them, `ui::pressed_key` a key as an accelerator names it, and
`ui::accelerator_matches` whether one names a key pressed.

## The title and status bars

`ui/app_bars.h` holds the toolbar areas Diffractor, ImageWalker and Potato draw
round their content in place of the platform's. `ui::make_title_bar(frame,
parts, icon, name, address, global_menu)` builds a `title_bar` wired to
`frame.native_titlebar_insets()` (reserving macOS full-size-content traffic
lights when present and omitting duplicate caption buttons), its icon, name,
application logo (`platform::load_app_icon()`), optional address control and
global menu bar publication. A `title_bar` holds the
application's name - its logo or an icon, and text - and the parts
`arrange_title_bar` places round an address box centred in the window: the
history before it, what follows it including the main menu's button
(`title_bar_parts::menu`), and the caption buttons at the end. The logo is the
application's artwork, `platform::load_app_icon()`'s, drawn as Diffractor draws
its own: a line of the title face and its padding square, reduced to the size it
is shown at with its colours weighted by their alpha. A host that frees its
graphics on a lost device passes `free_graphics_resources` on to the bar, which
holds the logo's texture. As the window narrows, the compact toolbars stand in -
the history down to Back, what follows down to the main menu - and the address
moves off centre into the room left. The address box holds whatever control the
application gives it: an edit, breadcrumbs. The parts and the address box's
control stay the application's, which the bar borrows: one the application lets
go of first is left out of what the bar shows, draws and walks, even between its
layout and its drawing. With navigation hidden, the task's
own toolbar sits just before the caption buttons, with the main menu and
compact toolbar to its left. A press on the bar's own ground drags the window:
the host answers `frame_host::is_caption_area` with
`title_bar::is_caption_area`. `make_caption_commands` makes minimize, maximize
or restore, and close for a frame that draws its caption, with the chrome's
glyphs; `update_caption_commands`, called as the window is laid out, shows
whichever of maximize and restore applies.

A `status_bar` holds what the application starts it with, the status - a line of
text after a pill that fills as work goes, or slides while how much is
unknown - and the parts it ends with, kept clear of the corner the window is
resized by. As it narrows its parts give way as `arrange_bar` gives slots up: an
optional part first, then the leading ones. Both bars, their toolbars too, draw
on the palette's toolbar background and lay themselves out at the heights
`title_bar_height` and `status_bar_height` give. `command_tooltips` shows a
bar's command's bubble once the pointer has rested on it for
`command_tooltips::delay`: its tooltip or name, its keys and why it is dimmed,
from what `frame_host::command_hover` tells the host and the host's `tick`. A
host that shows the bubbles its elements describe waits the `active_delay` an
element's `hover_bubble` asks, with a `pointer_dwell`, which starts again when
the pointer moves.

## Media controls

`ui/media_controls.h` holds what a media player is worked with, drawn as the
other controls are and knowing nothing of what plays.
`make_media_transport(icons, events, text)` makes a row of them: play or pause,
an icon that turns as playback does; the scrubber, taking what the row leaves;
mute and the volume; and the streams a file offers as a menu (`streams_menu`),
each kind with a choice under its heading and the subtitles with Off. As the row
narrows it gives up the volume first, then the streams. The owner places it like
any element and offers it among its elements, tells it where playback is with
`update` - while playing, only the scrubber is redrawn for the position - and
hears what was asked through `media_transport_events`: play or pause, a seek,
the volume, mute, a stream chosen. A stream's name is the file's, shown as it
is, its ampersands no mnemonics.

The scrubber (`media_scrubber`) shows the time played and the length either side
of its track, or under it where it is too narrow (`arrange_scrubber`), as m:ss or
h:mm:ss (`format_media_time`). The pointer resting on it shows the time there in
a bubble from the frame `tooltip_frame` names, with the picture there where the
owner gives one (`media_transport_events::preview`). A press seeks there and a
drag scrubs: each seek on the way says it is scrubbing, so the owner shows
frames as fast as they come and plays no sound, and letting go asks for exactly
where it let go. With the keyboard, Left and Right step five seconds, one with
Ctrl, and so do , and . - the keys under < and > - pressed alone; Page Up and
Page Down go a tenth of the timeline and at least ten seconds, and Home and End
to the ends (`scrubber_key_seek`); Space plays or pauses. The wheel turned over
the scrubber steps too, on away from the user and back towards
(`scrubber_wheel_seek`), and leaves the wheel alone where it cannot seek. The
owner sets the step with `seek_step`, and names the keys it steps with wherever
the keyboard is in `media_text::seek_keys`, which the bubble shows under the
time.

`media_previews` makes the bubble's pictures on its own thread as the pointer
moves: the time asked for last is made next and those passed over are given up,
each picture made is kept by the step of the timeline it is in - the last 64 -
and the last made stands in for the one asked for until it comes, when its
`ready` - the transport's `preview_ready` - shows it. An owner makes one for
each file it plays and answers `media_transport_events::preview` with `at`.

## Boxes with completions

A box with completions is an edit with a list of results under it that follows
what is typed: a quick open, a command palette, an address, a search.
`ui/completion.h` holds what the results are and where they come from,
`ui/completion_box.h` the box.

A `completion_provider` answers what was typed. On the UI thread, for each
keystroke, `prepare` takes what matching needs - a snapshot of the names it
ranks - and returns a job; the box runs the job on a worker and shows its answer
on the UI thread, unless a newer keystroke has overtaken it. Each query carries a
generation, which a long job checks (`completion_query::overtaken`) to give up
early, and an answer that comes late is dropped, so typing never waits. A job
that needs no work - a fixed list, a line number - returns it. A
`platform::executor` says where jobs and answers run: `platform::run_async` and
`platform::run_ui`, or a test's own.

A `completion_item` shows an icon, its text, a dimmed description after it and
a detail at the end - a key, a count. A change of `section` from the item before
draws a rule and the section's name. The runs that matched in the text and the
description (`core::fuzzy::span`, [core.md](core.md#text)) are drawn in the
palette's `match_text`. `edit_text` is what previewing the item and accepting it
put in the box. Choosing an item runs its `action`, or else the provider's
`commit`, once the box has closed; Enter with no item commits the text. An item
that is `accept_on_enter` - a prefix in a list of prefixes, a folder to go
into - is accepted by Enter, as by Tab, rather than chosen.

A `completion_router` is a provider made of others: the longest prefix the text
starts with - `>`, `@`, `:` - chooses one, and is taken off before it is asked;
text with none goes to the default route. Its help prefix, `?` unless set, lists
the prefixes, each putting itself in the box when chosen. An application with
one kind of answer gives a box one provider, one with several modes a router.

`completion_box::make` makes the box, and the application lays its `edit()` out
where it goes: a title bar's address, a dialog's field. `begin` starts a session
with a provider and the text to show. A box with a `default_provider` begins one
itself as the keyboard arrives (`focus_changed`), as text is typed, and for
Enter, Escape or an arrow. The keys work the session (`completion_session`):

- typing sets the draft, and the provider is asked again;
- Up and Down select a result and, unless `preview_on_arrow` is off, show its
  `edit_text` in the box without changing the draft; Page Up and Page Down move
  a page;
- Tab accepts the selected result into the draft and asks again;
- Enter chooses the selected result, or else what the box says;
- Escape goes back to the draft while a result is previewed, and otherwise to
  the text the session began with, closing the list;
- the keyboard leaving puts the draft back over a preview and ends the session.

With `auto_select_first` new results select their first row, so Enter chooses
it; without it Enter takes the text until the arrows choose. `ended` tells the
application the session is over - committed, cancelled or the keyboard gone -
before the chosen item's action runs. During a session the box claims Escape,
Return, Tab and the arrows up and down before the application; outside one, a
box with a default provider claims all but Tab. It passes on the keys it has no
use for, so the application's shortcuts work while it is typed in. The window
tells the box when the edit gains or loses the keyboard and when it has been
laid out (`layout_changed`), so the list follows it.

The results show in a `completion_popup`, a window of its own under the edit
that takes no keyboard: at least `min_popup_width` pixels at 100% wide, never
narrower than the edit, centred on it, and over it where the screen has no room
below. Its `completion_list` is an element any frame can draw: `rows_shown` rows
at a time, scrolled by the keys and the wheel, the row under the pointer lit and
a click choosing it; its `no_results_message` when nothing matches - with none,
no list shows then - and its `busy_message` while the first results are found. A
frame that makes no popups, such as a test's, shows none;
`completion_box::draw_results` draws the list onto a picture of the frame where
the popup would show it, so a screenshot has it.

`breadcrumbs` is a control that shows where something is while nobody types in
its box: a part for each step of the way - a folder, the folders in it, a file -
separated by the chrome's `chevron` glyph and led by its `search` glyph. A press
on a part is handed to the application with where the part is on screen, to drop
a pick of what is there under it; a press beside the parts asks for the box to
be typed in. As it narrows, the hint at its end - the key that opens the box -
gives way first, then the parts nearest the root, behind a part drawn with the
`more` glyph whose menu lists them. Where the chrome has no glyphs, characters
stand in.

## The file picker

Where the system has no file or folder picker, ui draws one. platform's
`browse_for_folder`, `prompt_for_open_paths` and `prompt_for_save_path` hand the
choice to the hook `platform::set_file_pickers` holds, which
`ui::create_app_frame` installs the first time it makes an application window,
so an application asks platform as always and makes nothing. Windows keeps its
own pickers and never asks the hook; a process that has made no application
window has none, so its prompts answer false. The dialog is
`src/ui/file_picker.*`, internal to ui, over a window-free `picker_model`.

It is a modal dialog made with `frame::create_dlg` and run with
`wait_for_close`, over the application window the prompt names or, where it
names none, the frame holding the keyboard - a menu's or a completion list's
popup standing for the window under it - or the latest application window. It
lays out a title; the path, which can be typed or pasted into, with its way up;
the places - home, desktop, documents, downloads, pictures, videos and music
where they exist, then the drives `platform::scan_drives` lists; a filter box
over the folder's rows - folders first, then the files the chosen type takes,
each with its size and date, sorted by the heading clicked; the type, for an
open or a save, as a drawn menu; a name, for a save; and Cancel beside the
default button. Hidden entries, those whose names start with a dot on Linux,
are not shown. Every control is in the tree `visit_children` names, so the
keyboard, an agent and a test reach each.

Text typed over the rows goes to the filter box, which narrows them to the names
holding every word typed, in any case, and chooses the first. From the box Up,
Down, Page Up and Page Down move the choice, and Backspace on an empty box goes
up; Enter or a double-click opens the folder chosen or commits the file;
Backspace and Alt+Up go to the parent folder, which is then chosen; Ctrl+L goes
to the path, F5 reads the folder again, and Escape cancels. A path entered in the
path field is gone to when it names a folder, and chosen when it names a file
where a file is asked for; `~` is the user's own folder. Where several files may
be chosen, Shift with the arrows or a click chooses a run of rows, and Ctrl+A
all.

A folder is read on a worker (`platform::run_async`), its rows arriving through
`run_ui`. Each visit is counted, so the answer to a visit a newer one has
replaced is dropped, and a slow folder never holds up the window. A save of a
name already taken asks first, in a second dialog whose default answer is
Cancel; a name with no extension takes the chosen type's. A picker starts in the
folder of the path it is given, else in the folder that kind of picker was last
used in during the session, else in the pictures folder or home. Its words are
`platform::messages`' `picker_*` strings, which an application translates as it
does the rest; the model reads the system through a `picker_io` and asks its
question through a `picker_services`, so a test supplies its own.

## The form dialog

Where the system has no form dialog of its own, ui draws
`platform::show_modal_dialog`'s too: platform hands the call to the hook
`platform::set_modal_dialog` holds, which `ui::create_app_frame` installs beside
the pickers, so Windows keeps its own and a process with no application window
answers nullopt. The dialog is `src/ui/modal_dialog.*`, internal to ui, shown as
the pickers are - made with `frame::create_dlg` over the same window, the window
under it taking no input while the call waits in `wait_for_close` - at the same
scale and in the same colours, and as tall as what it holds.

It lays out its title, by which it is moved; the message, which wraps and,
where the screen is too short for the whole dialog, scrolls - by the wheel, its
bar, and Page Up and Page Down where the control with the keyboard has no use
for them - rather than push the rest off it; the previews, opaque, as large as
their pixels at the window's scale and no larger than the dialog's width and 96
units high; each field, a label beside a text's edit, a choice or a search list,
or a check box or an action's button named by its label; and Cancel beside the
default button, with no Cancel where its name is empty. A label's `&` marks a
mnemonic, as a dialog's labels' do, and is not shown; a choice's and a search
list's are the application's text. A disabled field is dimmed, passed over by
Tab and keeps its value. Every control is in the tree its host offers, and the
search box's cue is the picker's filter box's, `picker_filter_cue`.

Enter accepts and Escape cancels wherever the keyboard is, except that Enter
presses a button that has it; Tab and Shift+Tab move through the fields and the
buttons. A choice shows the one chosen on a button whose menu holds the rest;
the arrows, Home, End, Page Up and Page Down choose another in place, and Space,
F4 and Alt with an arrow drop the menu down. A search list is a box over its
rows: typing in the box narrows them to those whose labels hold every word
typed, in any case, and chooses the first; the arrows and Page Up and Page Down
in the box move the choice, text typed over the rows goes to the box, and a
double-click on a row accepts it. An action's button runs its callback and
leaves the dialog open; one with `fill` is then given every field's value, and
the dialog shows what it changed, as a Browse button fills in its folder. A text
starts with all of it selected, or with the range its `selection` names - a
rename's name without its extension - and one with `folder_completion` drops
down the folders a typed path names. Accepting asks the validator, whose message
keeps the dialog open and shows under the fields, the dialog growing to hold
it; otherwise the dialog closes with each field's value by id: a text's string,
a check box's bool, the value of the choice a choice or a search list has
chosen - none where nothing is, as when a search matches nothing - and nothing
for an action.

`ui/dialogs.h` shows the drawn form, message box and choice over a frame
directly - `ui::show_modal_dialog`, `show_message_box` and `show_choice` - on
every platform, Windows included, in the palette's colours: an application whose
dialogs follow its own theme, or that an agent works, calls these rather than
platform's. `ui::shown_dialogs()` lists the drawn dialogs showing now, the one
in front last, each with its window, title, message and host, whose elements
hold its controls in Tab order.

## The message box

Where the system's message boxes are missing or foreign, ui draws
`platform::message_box` and `platform::show_choice` as well: platform hands each
call to the hook `platform::set_message_boxes` holds, which
`ui::create_app_frame` installs beside the pickers and the form dialog, so
Windows keeps its own and a process that has made no application window has
SDL's. The dialog is `src/ui/question.*`, internal to ui, shown as the form
dialog is - over the same window, which takes no input while the call waits, at
the same scale and in the same colours, and as tall as what it holds - and the
file picker asks with it before it replaces a file too.

It lays out its icon - information or a question in the accent colour, a
warning's triangle, an error's disc - beside its heading, which is a choice's
heading or else the title, and by which it is moved; under the heading the
message, which wraps and scrolls as the form dialog's does; and the buttons. A
message box has the system's buttons in the system's order - OK, Cancel, Yes, No
and Retry, named by `platform::messages`' `message_box_*` strings - the first the
default. A choice has its own buttons in its own order, the default the one it
names or else the first, and the information icon, or the warning's. Every
button is in the tree its host offers, so the keyboard, an agent and a test
reach each.

The keyboard starts on the default button. Enter and Space press the button that
has it; the arrows move it along the buttons, wrapping round, as Tab and
Shift+Tab do; and the key a button's label marks presses that button, with Alt
or alone. Escape and closing the dialog answer a message box's last button -
Cancel, or else OK or No, where Windows' own Yes and No box ignores Escape - and
a choice 0. A message box answers `none` and a choice 0 where there is no window
to show the dialog over, or the call is made off the UI thread, and the call is
logged.

## Working the window from outside

An agent or a test works a window as a user does, from what it shows.
`toolbar::buttons()` gives each button's command, name, state and place in its
frame; the menu open now, `ui::open_menu_session()`, gives its `levels()`: each
row's text, keys, state and why it is dimmed, a row of buttons cell by cell, and
where its popup shows it. `ui::send_pointer`, `send_wheel`, `send_context_menu`,
`send_key` and `send_text` give a frame input that takes real input's path - hit
testing, the controls' focus and capture, then the host - and a modal loop the
input opens runs inside the call. Each call is an event of its own, as real
input is: what it deletes lasts until it returns, whoever calls it. An open
menu's loop has the input first, as it has the platform's. A press gives its
window the keyboard as activating it would, an offscreen window included, which
the platform never gives one; a window a dialog holds takes nothing.
`send_key_down` and `send_key_up` hold a key down and let it go, as a game reads
a held key, without repeating: the release reaches the window holding the
keyboard, or an open menu's loop, even while a dialog holds the window, so no
key is left held. The input is the user's activity, as real input is, so what
fades once the user goes idle stays while an agent works.
`ui::on_control_used` tells the application of each control used - a button
pressed, a toolbar's command run, typing, a slider let go, a date chosen - so it
can count what has been exercised. The agent host ([mcp.md](mcp.md)) works a
window this way for an agent over MCP.

Where a test or a capture must take the native path - the event loop, between
steps, as a person's input arrives - `ui::post_key`, `post_pointer` and
`post_focus` queue input on the frame's window as the system queues it, through
`platform::window`'s own, and `ui::is_hidden_from_desktop` says the system keeps
an offscreen window from the desktop as it paints.

## Text and views

The text model is window-free: `text_buffer` holds UTF-8 lines, selections and
grouped undo, and tells its `view_host` what changed. The syntax highlighters
compare extensions and keywords ignoring ASCII case. `ui::md` parses Markdown and
reduces HTML to it, and `table_layout` parses and sizes the tables the Markdown
and CSV views draw. A view never opens a file, knows a path or names an
application: loading and saving stay the application's.

`table_layout`'s column sizing and cancellable resize gesture also serve list
controls and element tables: earlier columns stay put, the last makes room,
Escape restores the widths and a double-click fits content. Widths survive
relayout, and a user-sized pixel column follows changes of DPI. Element tables
keep them through empty row refreshes and can hand their logical size snapshot
to a replacement table before its first layout. An element table with headings
draws them in a band pinned over its rows: a click on one sorts the rows by the
key each row gives for its column - first the column's own way, then the other,
rows without a key last - a third click restores the order the rows were added
in, and the divider after one resizes its column, the filled last column giving
back what filling gave it. A table without headings has neither, so its first
row never reads as a heading. `on_user_change` tells an owner that rebuilds its
table, so the replacement gets the same sizes and order. The band is
`table_headings.h`'s - how it is drawn, the sort a click leaves
(`next_table_sort`), the sort keys and the controllers a heading and a divider
answer with - and an application's own row list draws and answers through it
too, placing the cells over rows it keeps itself, so every headed table looks
and sorts alike. `table_layout::fit_text` ends a cell's line too wide for it in
an ellipsis rather than clipping it, `wrap_words` breaks a name into the lines
its words fit, and `draw_row_stripe` shades every other row.

A list whose entries are selected keeps them in a `list_selection`, by one set
of rules: a click selects one alone, Ctrl toggles one, Shift takes the range
from the anchor and Ctrl with Shift adds it; the keys move the cursor and select
what it reaches, Shift extending the range, Ctrl moving the cursor alone and
Ctrl+Space toggling the entry it is on. Entries taken together - those a rubber
band touches, those under a heading - replace, join or toggle the selection
through `choose`, and `rename` carries an entry known by a new key.
`step_list_cursor` is where those keys take the cursor along a list laid out in
a line: a step for its arrows, a page for Page Up and Page Down, either end for
Home and End. A press is a drag - a rubber band, a move - once `is_drag` says it
has gone `drag_distance` pixels either way, the same everywhere, and
`edge_scroll` carries a list along while a drag is held near either end: from
nothing at the inner edge of a zone 48 pixels deep at 100% scale up to half the
list's length a second at its very end, timed rather than counted.

The views are controls: `view_base` → `doc_view`, then
`edit_doc_view` and `read_only_doc_view`, with `csv_view`, `hex_view` and
`markdown_view` over the read-only one; and `list_view`, a virtualised list with
weighted, resizable columns, whose text too wide for its column ends in an
ellipsis (`table_layout::fit_text`). A `doc_view` shows its context's status
text in a message bar across its top, centred, a message too long for it ending
in an ellipsis; its horizontal scroll bar spans the virtual `line_chars()` - the
widest line, or the columns a view that lays its lines out its own way draws -
so `hex_view` scrolls its columns sideways when narrower than them, by the
scroll bar, a sideways wheel or Shift with the wheel. A list row without columns
can end in `list_item::trailing` cells - a count, a status, each in its own
colour - which line up in columns at the rows' end, each as wide as its widest
cell among the rows in view and right-aligned in it; a column no row in view
fills takes no room, and a narrow row gives up the columns furthest from its end
first, its text keeping a quarter of it. `document_panel` gives any of these
contents the same inset, clipped background and flex placement, exposing them to
the normal element tree rather than making another window.

Beside them, `split_element` holds two panes, borrowed from what owns them so a
pane let go of first is left out, and a divider that captures the
pointer while dragged without taking keyboard focus. `scrollbar` is the scroll
bar the views draw. A window that draws its own caption keeps the outer 9 pixels
of each edge, at 100% scale, for resizing, and the pointer there never reaches a
view, so a bar along a window's edge is never narrower than
`scrollbar::min_edge_width`, 28 pixels: the views' own bars take a press 32
pixels in from the edge, however thin they draw, and the minimap is wider still.
`bar_scrolls_first` makes a vertical divider the first pane's scrollbar too, as
Diffractor's lists have it: one column of `view_base::scroll_column` width,
whose upper half drags the divider and whose lower half is the pane's track -
pressed, dragged and wheeled over as the pane's own - with a mark in
`focus_handle` blue where each of `scroll_marks` is, a list view's selected
rows; while nothing scrolls, the whole column drags the divider. A first pane
that holds its list under a header of its own, as a sidebar holds one under its
tabs, names the list with `scrolled_view`: the column still runs the split's
whole height, the pane drawing its background beside the header, and drags the
divider from the top down to where the list's track begins.

`doc_view::show_minimap` reserves a wider scroll track for a text editor or
Markdown preview, its width following the view's: the share that shows as many
columns as the text beside it, as VS Code's minimap takes, so a narrow view has a
narrow map - never under 48 pixels at 100% scale, over 104, or more than a third
of the view. It maps character cells in their syntax colours, muted towards the
background by `view_theme::map_color` - plain text grey, the rest dimmed - so the
map does not draw the eye from the text, sampling visual rows when the track is
shorter than the document, and paints the focus row separately from its cached
pixels. `doc_view::reveal` brings a place out of sight into the middle of the
view, as a jump to a match or a definition wants, and leaves one in sight where
it is; `scroll_to_pixel` puts the view back at a `scroll_offset` it had, as an
editor does after reading a changed file again. The wheel scrolls a document
`wheel_lines_per_detent`, three lines, a detent, a touchpad's smaller deltas
adding up to as much rather than rounding away.

`doc_view::set_annotations` shows rows that are no part of the text over lines
of it - a `line_annotation` each, a message about its line in colours of its own
with a bar of an accent down its left edge, drawn in the lists' face from the
line's indentation across the whole view. They take rows of their own, which
the scroll extent, hit testing, the caret's place and `reveal` count - `reveal`
bringing a line's rows into sight with it - and the caret never enters; a press
on one goes to `on_annotation_click` rather than placing the caret. They move
with their lines as lines are inserted or removed above, go with a line removed,
and are dropped when another buffer is shown.

`scroll_map` also lets list owners plot thumbnail positions under section labels
without drawing or uploading a texture for each item, or draw a list as a
minimap: each entry a grey `block` where it lies, in `entry_ink` - a step from
the bar's backdrop towards the list's text - with the pixel left of it and the
one below it left empty, so no entry runs into the next. A scroller marked
`minimap` draws that map as a guide to the list rather than a picture of it, at
one scale: its track ends where the list does, drawn to the bar's width, so an
entry is never taller for its width on the map than in the list, and a short
list's map stops short of the bar's foot. `scroller::minimap_width` sizes such a
bar at a twentieth of the list, from room for a band's name to 48 points, and
wider only to give each thumbnail abreast its two pixels. `draw_scroll` draws
the map whole, on one backdrop, crossed by a line where each run given to
`sections_from_runs` starts - fainter where no band starts with it, left out
where it would crowd another - with each band's name centred on a faint dark
band across the map where the band starts, and a framed window over the part of
the list on screen in place of the thumb, as an editor's minimap has. A host
that drives a scroller itself rather than through a `scroll_controller` tells it
where the pointer is with `scroller::pointer_state`, so its thumb or window
lights as a controller's would.

Each view draws over the source text, so selection works on what is on screen.
`doc_view` owns selection, scrolling and the clipboard *with its shortcuts*, so
a view with no menu behind it can still be copied from. A view copies to and
pastes from the `text_clipboard` it was given - a test's
`ui::test::fake_clipboard` - or else the system's, `text_clipboard::system()`,
which an application reaches itself through `platform::set_clipboard` and
`platform::clipboard_text`. It asks the `view_context` it was given for its
status text, Escape, zoom and a document's menu, or else `view_context::none()`,
which leaves a document its own menu. The context, the clipboard and the
`view_theme` outlive the view, which holds them by reference and refuses a
temporary theme.
`read_only_doc_view` answers `at_bottom` and `scroll_to_end`, so a growing
transcript follows its end only when the reader was there. `view_theme` holds
the fonts, spacing and palette a view draws with: metrics are data, and
`style_color` is virtual so an application can recolour without touching a
highlighter. A list's rows - under the pointer, selected, and selected while the
list has the keyboard - take `row_hover`, `row_selected` and
`row_selected_focus`, and the band behind a focused document's caret line
`current_line`, each falling back to the handle colours and the darkened tool
background it shares with the scrollbars where zero, so an application can set
the rows apart from the bars. Its palette is VS Code's Dark+: the highlighters
name control flow (`code_control`) apart from other keywords, and types,
functions, other names, constants and string escapes each by a style of their
own, worked out from where a word is - after `class` or `struct`, before `(` or
`::`, in a declaration, in `ALL_CAPS` or `CamelCase` - since no highlighter
parses.

## Tests

`libdesktop_ui_tests`, in `tests/ui/`, under the CTest label `libdesktop-ui`,
links ui and holds the resource lock `libdesktop-clipboard`. Layout and hit
testing need no window, since `measure_context` is an interface
`ui/test_support.h` fakes. It covers:

- the controls, menus and the menu bar, the title and status bars, boxes with
  completions - their sessions, routes, lists and keys, worked without a
  window, the popup's place and the list drawn onto a picture - breadcrumbs,
  bubbles, the element tree, the text model, Markdown and table layout, the
  syntax highlighters, every view and animation, and the shell's keys, step
  pacer and elements;
- the file picker - its model over folder trees it makes, and its dialog worked
  with the input a user gives, in a frame that stands in for a window - the form
  dialog, each kind of field worked in that frame, with its validator, previews
  and a message too long for it, and the message box - each style's buttons and
  the keys that answer them, each icon, a choice, and the picker's question
  before it replaces a file;
- what `ui/compose.h` composes, worked in `ui::test::fake_window` - columns,
  rows, stacks and scrolled regions laid out as their options say, tab views and
  strips worked by the pointer and the keys, the drop-down list, a radio group's
  arrows, the progress bar, and the chrome drawn as shapes without glyphs and as
  glyphs with them;
- panes in a headless window (`ui::test::make_headless_window`): the frame
  layer's own application window over a stand-in for the platform's, which
  measures with `fake_measure_context`, draws nothing, records what it is asked -
  invalidations, focus, timers - for `ui::test::record`, and delivers queued
  input at once. Panes are placed where their holder puts them, given the
  pointer and the keys, ticked by their own timers (`ui::test::fire_timers`),
  draw their own region again, and go with their tree, even inside their own
  event. An application tests its own panes and hosts the same way, on both
  systems.

`tests/ui/win/` adds what needs a Windows frame: the caption button, layered
bubbles, textures recycled and video frames presented. On Windows
`libdesktop-ui-frame-creation`, under the same label, makes real frames over an
offscreen application window, none visible on the desktop. It also checks that
panes create no native windows, paint through their owner, translate input, retain capture and focus, give the keyboard up when hidden, disabled or
destroyed, pass clicks through when disabled and receive their own timers; that
the application hears a key let go, even in a menu's modal loop, and the
shortcuts an edit that forwards keys passes on, but not the keys it uses or
claims; and that input sent from outside takes real input's path there too -
presses, keys and text, and a context menu worked inside its loop.
`libdesktop-ui-shell`, on both systems - Linux's over SDL's offscreen driver -
runs a shell application over an offscreen window, queueing it the keys a
keyboard would: its menu bar and content, its geometry and placement, its
scripted and fixed steps, the keys they read and its menus' accelerators.
`libdesktop-hello`, on both systems, runs examples/hello over an offscreen
window: it composes its content, starts and ends. The agent mode's tests are
[mcp.md](mcp.md#tests)'s.

## Known gaps

- A text view gives every code point one cell: a wide character - CJK, most
  emoji - is drawn one cell wide and the next overprints its right half, and the
  caret and hit testing follow the same grid, which is why
  `view_theme::text_font` is a fixed-pitch face.
- A CSV record is one line: `csv_view` splits each physical line, so a quoted
  field with a line break in it draws its second half as a new record.
- The drawn controls and text elements expose a semantic accessibility tree
  (`ui::accessibility_tree`, `platform::accessibility_provider`) backed by
  Windows UI Automation (`WM_GETOBJECT`) on Windows; AT-SPI on Linux and
  `NSAccessibility` on macOS are not yet wired.
- A mnemonic is pressed by its key code, so only a marked ASCII letter or digit
  answers; a Cyrillic one is shown but has no key.
- The file picker chooses a run of rows, never separate ones: `list_view` has no
  Ctrl+click toggling, so several files are a Shift range, or all with Ctrl+A.
  Its filter box shows its cue only while it lacks the keyboard, as every edit
  does, so an open picker, which starts in the box, shows none.
- In the form dialog the key a field's label marks does nothing, as only a
  button's mnemonic is pressed.
- Tabs too many for their strip share it ever narrower, rather than scroll.
