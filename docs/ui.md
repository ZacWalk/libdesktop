# ui

The views layer, prefix `ui_`: windows' slots and the views in them, the built-in kinds of control, events, bindings and
templates, commands and menus, popups and dialogs, transitions, layers drawn with damage, the semantic snapshot and the
agent's session. It is C17 over base, text and draw ([design.md](design.md#the-layers)) and makes no system call: what
it needs of the system comes through `ui_host`, which platform fills
([platform.md](platform.md#what-each-windows-ui-is-given)) and the tests fill with fakes. Its CMake target is
`libdesktop-ui`, alias `libdesktop::ui`. How an application is made of views is [dd's apps.md](../../dd/docs/apps.md);
this is how the layer does it, and what an application calls.

## A window

Platform gives each native window a block holding its `ui_window` (`ui_window_size`, `ui_window_init`), made from a
`ui_window_config`: the host, the application's tables, the window's callback (`ui_window_fn`, which may be null), a
scratch arena each call restores, the key the agent and the host name it by, its client size in pixels and its scale,
and the budgets its block is planned for - slots, popups, timers, the parts damage remembers and a query's answer - each
with a default where it says 0. What the config points to outlives the window. An application never makes one:
`pf_window_ui` gives the one platform made.

A window's arrangement is a static list of slots, and the application puts a view in each slot and swaps it
([apps.md](../../dd/docs/apps.md#views-in-slots)):

```c
static const ui_slot main_slots[] = {
	{.slot = SLOT_NAV, .dock = UI_TOP},
	{.slot = SLOT_STATUS, .dock = UI_BOTTOM},
	{.slot = SLOT_SIDEBAR, .dock = UI_LEFT, .split = {.initial = 260, .min = 160, .max = 520}},
	{.slot = SLOT_CLIENT, .dock = UI_FILL},
};

ui_window_set_slots(w, (ui_slot_list){main_slots, 4});
ui_window_set_view(w, SLOT_CLIENT, &items.view, items_heard, &app);
```

- **Slots take their edges in the order listed**, each from what those before it left, and `UI_FILL` what remains.
  `ui_window_set_slots` holds the list and reads it at layout: a view whose slot keeps its number stays, one whose slot
  has gone is closed, and more slots than the budget stop the program.
- **`ui_window_set_view` checks the view** ([A view](#a-view)), which hears `UI_EV_OPENED` - after the running callback,
  where one runs - while the view it replaces hears `UI_EV_CLOSED`. A null view empties the slot, a view shown elsewhere
  moves whole, hearing neither, and a slot the list lacks answers `DD_NOT_FOUND`. `ui_window_view` says what a slot
  shows.
- **A splitter** is where a slot names limits (`ui_split`, in dips): `min` (0: the theme's), `max` (0: the room) and
  `max_divisor`, capping it at a fraction of the window's extent. Escape restores the size from before a drag,
  `ui_window_slot_size` and `ui_window_set_slot_size` read and restore it, and a slot without one takes what its view
  measures.
- **A slot may start `hidden`**: `ui_window_show_slot` hides and shows it, `ui_window_slot_shown` says which, and its
  `motion` and `duration` run as it is shown and as its views are swapped.
- **One view has the keyboard**: `ui_window_focus` and `ui_window_set_focus` say and move which, and `ui_window_find`
  finds a view by name, in a slot or a popup, as the agent does.
- **Bars draw a rail**, a slot's and a split's alike: a one-pixel divider and a grip that widens while hot or dragged.

The platform calls `ui_window_input`, `_resize` (laid out at the next frame), `_set_theme` (heard as `UI_EV_THEME`),
`_tick` (timers and transitions) and `_step` (a canvas's fixed step), `_post` and `_timer` (handed to a view only where
it shows in that window, its pointer only compared, so a freed one is safe), `_may_close` (each view, then the window's
callback, asked `UI_Q_CLOSE`), `_hit` (a drawn caption), `_drop_effect`, `_frame` ([Drawing](#drawing)) and `_close`,
after which every view has heard `UI_EV_CLOSED`, every popup is closed and the block is the caller's again.

## A view

A view is a definition and a block ([apps.md](../../dd/docs/apps.md#views-in-slots)). The block begins with its
`ui_view` header: the application writes `def`, `count`, `size` and `name` (empty: its slot's number) and zeroes the
rest, which ui writes while the view shows - its window and callback, bounds and scale, its slot (`UI_NO_SLOT` in a
popup) and `index`, its focus, and `depth`, its callbacks running, which a close waits for. `generation` rises each time
it is shown, and `UI_EV_POSTED` carries the one its work belongs to ([threads.md](../../dd/docs/threads.md#posting)).

- **Rows are in depth-first order** (`ui_def`, `def.h`): a layout kind's `children` direct children follow it, each
  followed by its subtree. `UI_RADIO`, `UI_DROPDOWN` and `UI_TABS` may hold `UI_LABEL` rows as static choices, each
  one's id its value; a tab strip's `hidden` mask (bit n, its nth row, of the first 32) takes a static tab out of its
  layout, keys, letters, snapshot and actions until the application clears the bit and calls `ui_update`. `UI_REPEAT`
  holds one child, laid out for each element of an array in the block: `extra` names the array, `stride` an element's
  bytes, and the child's offsets the first element's.
- **Lengths are in dips**, which the window's scale turns into pixels, and zero is every field's default. A row is flat
  because C++ applications write it too, with designated initialisers in declaration order.
- **A view is checked when it is shown** - offsets and capacities inside its block, ids unique, counts of children
  consistent, states of the size and alignment their kinds take, each kind's check of its row - and a mismatch stops the
  program.
- **`ui_update(view, id)`** follows the application's write - 0, or `ui_update_view`, for the whole view: ui reads the
  state and buffer again, measures that control again and, where it measures as it did, arranges and draws it alone;
  only a control whose size changed lays its view out again. A picture, a video, a framebuffer, a canvas or a viewer
  updated alone is hashed alone, the rest of its view reusing what it drew. An id the view lacks stops the program. It
  only marks, so it may be called at any time on the window's thread, in a callback too.
- **Helpers do the common writes**: `ui_set_text` (`DD_NOT_FOUND`, or `DD_INVALID_ARGUMENT` for no buffer; it cuts at a
  character's boundary), `ui_show` and `ui_enable`, running the control's transition, `ui_focus` and `ui_reveal`;
  `ui_state` and `ui_def_find` find a control's state and row, `ui_view_close` closes a view wherever it shows, and
  `ui_view_shown` says if it does.

## The kinds

Every kind but the layout kinds and `UI_SPACER` needs a state in the block (`controls.h` names each); a layout kind
needs one only where it has an id, draws a ground or a border, clips, moves, or is a caption. A state begins with
`ui_control` - its bounds, what it last drew, its flags and its transition - and grows only by fields appended. What a
view sets at run time is there too, such as a label's `color`, which, nonzero, overrides its style's.

| Family | Kinds | Files |
| --- | --- | --- |
| Layout | `UI_ROW`, `UI_COLUMN`, `UI_GRID`, `UI_DOCK`, `UI_SPLIT`, `UI_SWITCH`, `UI_SCROLL`, `UI_REPEAT` | `core/layout.c` |
| Plain, entry and navigation | `UI_LABEL`, `UI_ICON`, `UI_PICTURE` (image, `UI_PICTURE_VIDEO`, pixels via `ui_bind_pixels`), `UI_SEPARATOR`, `UI_SPACER`, `UI_PROGRESS`; `UI_BUTTON` (push, icon, toggle, split, menu, flat, link), `UI_CHECK` (box, `UI_CHECK_SWITCH`, `UI_CHECK_RADIO`), `UI_RADIO`, `UI_SLIDER`; `UI_EDIT` (single-line, `UI_EDIT_MULTILINE`), `UI_NUMBER`, `UI_DROPDOWN`, `UI_COLOR`; `UI_TABS`, `UI_BREADCRUMB`, `UI_COMMANDS`, `UI_MENU_BAR`; `UI_MENU`, the rows of every popup ui shows | `plain.c`, `buttons.c`, `entry.c`, `navigation.c`, `menu.c` |
| Collections | `UI_LIST` (plain, `UI_LIST_LINKS`, `UI_LIST_TREE`), `UI_TABLE`, `UI_TILES` (`UI_TILES_GRID`, `UI_TILES_JUSTIFIED` for aspect-preserving rows, sections and a minimap), `UI_PROPERTIES` (a table, inline), over one engine of virtualisation, selection, the keyboard, bands, rename in place and drops | `items.c`, `list.c`, `tiles.c`, `templates.c` |
| Documents | `UI_MARKDOWN`, `UI_CODE` (gutters, decorations, a minimap, find, completion), `UI_DIFF`, `UI_HEX` | `markdown.c`, `code.c`, `diff.c`, `hex.c` |
| Pictures, charts, forms and the canvas | `UI_VIEWER` (zoom, pan, compare, panoramas), `UI_CHART` (line, area, bar, candle, pie, histogram, timeline, spectrum; `UI_CHART_HIDE_AXES` gives the plot the axes' space), `UI_FORM`, `UI_CANVAS` | `viewer.c`, `chart.c`, `form.c`, `canvas.c` |

- **Radio buttons**: `UI_RADIO` holds a fixed set of choices and its own value. Where each choice is a row of its own - an
  element of a `UI_REPEAT`, or one with a note under it - each is a `UI_CHECK` of style `UI_CHECK_RADIO`: a press only
  turns it on, and the view turns the others off on `UI_EV_TOGGLE`. Neighbours with the same `group` are one Tab stop.
- **A table's icon**: `UI_USE_ICON` draws before the title, or before the first column where no title is bound.
- **Code links**: `UI_CODE` binds `UI_RANGE_LINK` ranges or, with `UI_DOC_NAVIGATE` and `UI_DOC_QUERY_LINKS`, asks
  `UI_Q_CODE_LINK` for the span holding a UTF-8 byte offset; `UI_EV_CODE_LINK_HOVER` says the pointer entered or left
  one, and a click or Enter on one emits `UI_EV_LINK`.
- **Code keeps what it worked out between edits**: the highlighter's state every 512 lines, so an edit colours again
  only from the checkpoint before it until the state agrees with the one kept; the wrapped rows of each block of lines,
  so wrapping finds a row without walking the document; and the find bar's count of matches until the text or the
  search changes.
- **Code layout**: word wrap breaks between words and indents a continued row as its line is. A reveal
  (`ui_reveal`) of a line that is out of view puts it a third of the way down, and leaves one in view where it is.
- **A document's minimap** gives its room to the text where a `UI_CODE` or `UI_DIFF` is narrower than 576 dips.
- **A viewer**'s `measure_max_height` caps the height it measures. In `UI_COMPARE_SIDE`, a positive `gap` sets
  the space between pictures. With `overlay` enabled this gap shows a three-dot rail and sends `UI_EV_POINTER`
  to the view, with four extra dips of hit area on each side. With `UI_VIEWER_CLICK_ZOOM` a press on a fitted photo
  inspects it under a magnifier, a pixel to a pixel, with the point pressed under the pointer. Panning scales to the
  travel available on each side of the press so the picture's edges come into view before the pointer reaches the
  viewer's edges. A click keeps it, a drag looks around and its release discards it, the wheel scales it,
  Space keeps the view and Escape discards it. The inspect's start and end emit `UI_EV_VIEW`; a view that shows the
  magnified picture in a larger viewer hands the press to it with `ui_viewer_hand_over` as it hears the start. `part`
  and `part_scale` say what of the picture the last paint showed, and `overlay` asks the view to paint over it. `hold`
  is a rectangle of the viewer, in its own dips, that the application keeps for what it paints there, such as a
  navigator: over it the view hears `UI_EV_POINTER` with the viewer's id and its point in the viewer's dips - the hover,
  the first move off it, the pointer leaving the window, and a left press with its drag and release wherever they go
  (or `UI_IN_CAPTURE_LOST`) - and `hold_cursor` names the cursor shown there; the picture takes none of it. With
  `UI_VIEWER_WHEEL_ZOOM` the wheel steps the zoom about the pointer without Control, and a tilt pans; with
  `UI_VIEWER_WHEEL_PASS` the vertical wheel without Control is the view's, magnified or not, unless inspecting;
  otherwise the wheel pans a magnified picture and is declined at Fit, so the view can use it.
- **Form rows** use the `UI_FORM` definition's `gap` in DIPs, or the theme gap when zero. The theme still sets
  the horizontal space between labels and controls.
- **Checks and vertical radio choices** wrap beside the mark. In a form a check uses the whole row, not just
  the value column. Group headings and field labels wrap too. The extra lines belong to the same hit target.
- **Buttons and command bars** check their ink against the fill over the enclosing panel, chrome or window.
  Below 3:1 contrast they use a contrasting shade, muted where disabled.
- **A drawn caption's buttons** use the small icon face when `UI_BUTTON_ICON` takes its icon from `UI_CMD_MINIMISE`,
  `UI_CMD_MAXIMISE` or `UI_CMD_CLOSE`. An explicit button icon keeps the regular size. Set `restore_icon` on the
  maximise button to follow the window's state at the same size.
- **A diff** with `ui_diff_state.minimap` set shows both sides in one overview. Press or drag it to scroll
  without changing the selection. It follows the displayed rows in both unified and side-by-side layouts.
- **A timeline slider** (`UI_SLIDER_TIMELINE`) seeks by the wheel, draws two tracks on one time axis for two positive
  `track_fraction`s, and reports the pointer by `UI_EV_POINTER`; with `UI_TOOLTIP`, its view may answer with the time at
  `pointer_at` and a preview.
- **Link lists** (`UI_LIST_LINKS`) emit `UI_EV_OPEN` for a click, Enter or Space on a row, keeping the application's
  current row marked; an untitled section draws a rule unless it is `UI_SECTION_NO_HEADING`.
- **A table's tree**: a `UI_TABLE` whose records have a `UI_USE_PARENT` or `UI_USE_DEPTH` field shows only what is open,
  as `UI_LIST` with `UI_LIST_TREE` does, its first column indented by depth after a chevron where a record opens. Right, Left, + and -
  open, close and move as in a tree, the chevron opens, the view hears `UI_EV_EXPAND` and `UI_EV_COLLAPSE`, and an agent
  may `UI_DO_EXPAND` and `UI_DO_COLLAPSE`. The binding needs `UI_USE_STATE` for the open bit, and its sections are not
  shown. The headings still sort and size: the view sorts siblings among themselves and binds again.
- **Static table section headings** show `ui_section.icon` before the title when the section has no key and supplies an
  icon. Keyed headings keep their disclosure chevron.
- **Details in justified Tiles** can bind a column band with `ui_section.details`. Each column names its binding field
  and covers consecutive children of the detail template's root row; a picture and the name can share a column.
  Rows and headings use the same widths. A band can pin until the end of its group. Weighted bands show the prefix
  that fits; other bands can leave the remaining room for the name and let dividers resize the columns around it.
  Fit widths measure the labels and bound record text; give columns with query-only text an explicit width where
  needed. Rebind after changing the descriptor, or notify the whole collection when fitted record text changes.
  A sort or completed resize names the section in the event, and the application updates its order or widths and
  rebinds. Right-clicking the band sends `UI_EV_CONTEXT` with the section key and pointer position, without selecting
  a record. Escape cancels a drag; double-click asks to fit. Photo and collapsed groups have no column band.
- **A `UI_LIST` with `UI_LIST_TREE` and `UI_WRAP`** shows a text `UI_USE_COLUMN` beside the title. A text leaf offers expansion
  only if wrapping reveals another line of content. Surrounding whitespace does not count.
  A nonzero `UI_USE_ASPECT` opens a picture; a `UI_USE_BODY` of type `UI_TYPE_U32` counts virtual lines
  (`UI_Q_LINE` with the line index in `item` and the record key in `in.value`).
- **`UI_SCROLL_CONTENT`**, on a list, a tree or a hex dump inside a `UI_SCROLL`, scrolls its rows with the controls
  round it, a list painting only the rows that show and revealing what the keyboard reaches.

A control's flags say how it starts (`types.h`): `UI_HIDDEN` and `UI_DISABLED`, which reach what it holds;
`UI_FOCUSABLE` and `UI_NO_FOCUS`; `UI_CLIP`, `UI_PANEL`, `UI_BORDER`, `UI_CHROME`; `UI_WRAP`, `UI_SELECTABLE`,
`UI_READ_ONLY`, `UI_PASSWORD`, `UI_REQUIRED`; `UI_PRIMARY` and `UI_CANCEL`, the default buttons; `UI_DROP` and
`UI_DRAG`; `UI_CAPTION`, a drawn caption; `UI_TOOLTIP`; and `UI_DECORATIVE`, which the snapshot leaves out. `style`
chooses a kind's variant. Pressing a `UI_NO_FOCUS` control leaves the keyboard where it was.

A **canvas** is the one low-level path, for the application's own content - a game, an emulator's screen, a page. Its
view hears `UI_EV_PAINT` with a draw recorder, the window's text cache and a scratch arena, the raw pointer, keys and
text its `wants` asks for, and `UI_EV_STEP` at the window's fixed rate, and answers `UI_Q_SNAPSHOT` so the agent and
screen readers see it. A decorative canvas with no input requests paints over controls without blocking their pointer
input. With `height_per_width` it measures its height from its width. `pf_text_cache()` gives the cache
outside a paint. The scratch holds the recorder's storage, so a canvas never restores a mark of it: the commands live
until the frame is consumed.

`ui_canvas_part` groups commands by stable, nonzero keys and their pixel bounds. Zero returns to the background.
An update then damages the union of old and new bounds of changed parts, not the whole canvas. Use it only
where command changes describe every visual change. Canvases with textures replaced in place keep the default.

## Layout

Layout runs before every input and every frame, for each view whose state asks for it.

- **Rows and columns** lay their children along their axis, `gap` apart, inside `pad` (`pad_x`, `pad_y`). Each takes its
  `width` and `height`, or what its content asks, within its limits; `grow` shares what is left, and `align` places it
  across the axis - stretched in a column, centred in a row unless it says. `UI_JUSTIFY_*` places the children along the
  axis, and with `UI_WRAP` a row wraps onto lines each justified on its own, `UI_JUSTIFY_BETWEEN` leaving a lone child
  at the start. A growing child with `min_width` and no fixed width fits on a line by its minimum width.
  Growing children share the spare width by weight, then measure their height at that width. This lets
  independent stacks of controls sit side by side or take a full line each on a narrow screen.
- **A grid** lays its children in rows of `columns` cells; **a dock** gives each child the edge its `dock` names, in
  order, and its fill children what is left. A dock's `UI_OVER` child lies over all of its room and takes none of it,
  so showing it moves nothing; it draws over the children before it and the pointer finds it first, so a stateless
  row there places a floating button, say, by its `align` and `UI_JUSTIFY_*`.
- **A split** holds two children and a bar, its position in dips or, with `UI_SPLIT_RATIO`, a fraction of its room. A
  release after a move emits `UI_EV_COMMIT` with the position; Escape or a lost capture restores where the drag began.
  Only the resize rail and the split's child controls take pointer input; empty pane space can pass through to a
  control underneath. With one child hidden, the other takes the room and the bar hides.
- **A switch** shows one child (`ui_switch_state.shown`); **a scroll** holds one child as large as it asks, scrolled by
  the wheel, its bars and `ui_reveal`; **a repeat** lays out its element `ui_repeat_state.count` times, keeping the
  focused one through an update while that position exists.
- **In a vertically scrolled column**, one child marked `UI_SCROLL_FIT` can give up height so its visible siblings fit
  above the fold, keeping up to half the viewport, or its natural height if smaller; siblings marked `UI_SCROLL_DETAIL`
  scroll at their natural height outside that budget.
- **`UI_SCROLL_SPLIT_RAIL`** shares the divider between a scrollbar and a splitter, without shortening the viewport.
  Use it on a vertical `UI_SCROLL`, a `UI_TABLE` or the last `UI_LIST` in a column in a horizontal split's leading
  pane, or on a vertical `UI_SCROLL` or `UI_LIST` at the edge of a resizable left slot. The table may be the first,
  filling child of an unpadded `UI_DOCK` pane, so a `UI_OVER` message can lie over it. The top 40%
  resizes and the bottom 60% scrolls. The 3% gaps at the ends and between the two marks remain active. When the
  content fits, the whole rail resizes. Three dots mark the resize grip on shared and standalone dividers.
  The dots and shared thumb are an odd number of physical pixels wide (at least three), centred on the one-pixel line.
- **A hidden control takes no room**, and what changes size moves where its `motion` says it glides.

## Events

A view hears what its controls mean through its one callback, under the rules of
[apps.md](../../dd/docs/apps.md#one-callback-per-view) and [threads.md](../../dd/docs/threads.md#callbacks). An event
(`ui_event`, `event.h`) carries its `type`, its `via`, an `id` - a control's, a command's, a menu's or a timer's, 0 for
the view - an `item` where there is one (a record's key, a repeat's index, a line, a field), and the member of `in` its
type names.

- **Notifications** - press, command, toggle, change, commit, cancel, select, open, expand and collapse, rename, drop,
  context, range, close, move, sort, link and view, a code link's hover - **a canvas's input** - paint, the pointer,
  keys, text, the step - and **the view's life**: opened, closed, resized, focus, theme, scale, posted work and timers.
- **Queries** (`UI_Q_*`), answered into `reply` with `UI_ANSWERED`: a record's picture (or pending while it loads), a
  tooltip, a menu's dynamic rows, completions, why a command is disabled, a drag's data, whether a drop may land or a
  close go ahead, a virtual line, a canvas's parts, whether an entry's text is acceptable, a cell's text, a code link.
- **A reply is ui's**, in the window's block, written by the `ui_reply_*` writers - text, a detail, a picture, a
  tooltip's anchor, pending, yes or no, a code link, an effect, choices, a path, a canvas's nodes - which copy what they
  are given, `ui_reply_room` saying the room left. Text that does not fit is cut at a character's boundary, the writer
  answering `DD_TOO_SMALL`; rows that do not fit are left out.
- **What comes while a callback runs waits** (`core/events.c`). A query is asked of a view, or a window, whose own
  callback is not running, while no other query is being answered; one that cannot be asked is answered with the
  control's default, but a close asked for and an entry's commit and validation as it loses the keyboard wait until
  the callbacks return, so a veto or a check is never skipped. An event lending the view something for the call - a
  drop, a posted payload, a paint, the pointer, a key - is not told. Others are told in order once it returns, a later
  one of the same view, type and id replacing one waiting. Their text is kept whole, up to the window's `reply_bytes`,
  cut at a character's boundary past that. Past 32 notices waiting, notices are dropped and counted; opened and closed
  are never dropped, and a view closed while its events wait hears only its close.
- **`ui_view_timer(view, timer, interval_ms)`** runs a timer, heard as `UI_EV_TIMER` with the timer in `id`, and 0 stops
  it: `DD_LIMIT` when all the window's timers run, `DD_INVALID_ARGUMENT` for a view not shown.

## Input

- **The pointer** is hit against the views of the surface it came to and then their controls, the deepest that takes it
  first, then those holding it. A control holds its own press, and a point over another of the window's surfaces - an
  open menu, or the window under it - goes to that surface. The wheel goes to what scrolls under the pointer. It comes
  in the surface's pixels, and a control or a canvas hears its point and the wheel's delta in dips.
- **The keyboard** goes to the control with it. The first view shown in a slot while no view has the window's keyboard
  takes it, hearing `UI_EV_FOCUS` with `id` 0, and a press or Tab gives it to a control. Tab and Shift+Tab move between
  the controls that take it, in definition order and on to the next view, and F6 (`UI_CMD_NEXT_VIEW`) between views,
  each remembering its focused control. Keyboard focus reveals a control, and Tab or a label's letter into an edit or a
  number selects its text; `ui_focus` leaves its caret alone. A key no control takes goes in turn to an open
  menu, the view's default buttons (Enter and Escape: `UI_PRIMARY`, `UI_CANCEL`), the menu bar (Alt, F10, Alt and a
  title's letter), mnemonics (Alt and a control's underlined letter in the focused view, then the window), the commands'
  keys and chords, and last the view and the window as `UI_EV_KEY`, releases too. A `UI_NUMBER` commits on Enter and
  then lets it go on this way, keeping it only while what is typed is refused. A kind that takes every key
  (`UI_KIND_ALL_KEYS`: the character-cell grid, a canvas wanting `UI_CANVAS_KEYS`) keeps Tab too, though a key a
  canvas's view leaves can reach the menu bar and command keys; a canvas takes the keyboard only if it wants keys or
  text. A list open from a control without the keyboard, as a breadcrumb's is after a click on its chevron, takes the
  arrows, Page Up, Page Down and Enter, and Escape closes it; any other key closes it and goes on as above.
- **Narrow bars** keep the leading menu titles and put the full menu under More. Alt and a title's letter still open
  that menu directly. Flexible tab strips shrink document titles first, scroll the selected tab into view and offer
  More (Alt+Down when focused) to choose a tab. Fixed-width strips and sets larger than the popup's capacity scroll
  without a chooser.
- **Menu mode** (Alt alone, or F10) lights the menu bar's first title and underlines the letters. The titles have every
  key - Left and Right move, Down, Enter and Space open one, a letter opens its title - until Escape, F10, Alt, a press
  elsewhere or the window losing the keyboard, the control with the keyboard keeping it throughout.
- **Text and the IME** go to the control with the keyboard, the host told where the caret is; an edit turns the IME on
  at the caret as it gains the keyboard, and off as it loses it. A native dialog reports focus on its own
  surface so the focused edit's caret blinks while the dialog is active, even when its owner is inactive.
- **Drags in** reach the control under the pointer, then the nearest holding `UI_DROP`, whose view is asked `UI_Q_DROP`
  and hears `UI_EV_DROP`. Of the source's allowed effects (`ui_input.effects`) one is chosen - a copy before a move
  before a link - and `ui_window_drop_effect` tells the platform what the drag may do there and, after the drop, what it
  did.
- **Drags out** start from a control with `UI_DRAG`, whose view is asked `UI_Q_DRAG` for what it carries; the host's
  `drag_out` runs it, and its end comes back as `UI_IN_DRAG_DONE`.
- **Tooltips** show after the theme's delay over a control with `UI_TOOLTIP`, an icon button or a command bar's command,
  asking the view and falling back to the command's tooltip and keys.

## Commands and menus

The application's tables (`ui_app_def`, `command.h`) are static data every window reads
([apps.md](../../dd/docs/apps.md#commands)): its name, strings by id, commands, menus, the menu bar, and a theme (null:
the dark defaults). A command (`ui_command`) is an id, text with `&` before its letter, the name the agent and tests
call it by, a tooltip, an icon, keys and a chord, flags, the group a command bar shows, the agent's tier and a role. Its
state is a byte in the application's array (`UI_COMMAND_DISABLED`, `_CHECKED`, `_HIDDEN`; null: all 0), and
`ui_commands_changed` follows a write; why one is disabled is asked by `UI_Q_WHY` as it is hovered.

- **A command is one event** wherever it comes from - a menu row, a key, a button, a command bar, the agent:
  `UI_EV_COMMAND` with its id, heard by the focused view and then, unhandled, the window's callback. `ui_command_run`
  runs one as its menu row would.
- **ui's own commands** (`UI_CMD_*`: cut, copy, paste, undo, find, zoom, rename, the context menu, the next view, the
  caption's buttons, close) are run by the control with the keyboard, and the table may list them to word or key them.
  `ui_messages_install` (`messages.h`) installs translated key names and edit labels for the process; null restores
  English.
- **Menus are popups of ui's `UI_MENU` rows**: the menu bar's titles, menu and split buttons, context menus
  (`ui_menu_show`, for `UI_EV_CONTEXT`), submenus, and dynamic sections filled by `UI_Q_MENU`. A dropdown's list and an
  edit's completions are the same rows; a completion a path edit chooses completes on, as a folder does, unless its row
  is `UI_CHOICE_WHOLE`, which commits. Enter takes the completion marked `UI_CHOICE_DEFAULT` where the keyboard has
  chosen no other, and the change and the commit carry the chosen completion's item. Down in an edit asks for its
  completions; where the view does not answer, Down goes on to it as `UI_EV_KEY`, as Up does, so a list the view shows
  under the edit can follow the arrows. An application lists them itself with `UI_DO_EXPAND`. `UI_EDIT_PICK` is a
  palette's edit: each completion commits, and one Escape cancels the edit with its list.
- **An agent's commands are held to its tiers.** `ui_window_set_agent_tiers` grants a window a bit for each
  `ui_agent_tier` - reading always, `UI_AGENT_TIER_REFUSED` never; a window starts with reading alone, and the session
  sets them before each act. A command run via `UI_VIA_AGENT` - by a press, a menu row, a key, a default button or
  `ui_command_run` - without its tier is refused: `ui_window_agent_refused` names it until read, and `ui_window_act` and
  `ui_command_run` answer `DD_ACCESS_DENIED` ([mcp.md](mcp.md)).

## Popups, dialogs and bubbles

A popup is a surface of its window - a menu, a list, a tooltip, a bubble or a dialog - which the host makes a native
window (`popup_open`), placed in the owner's client pixels and kept in the work area: a list below its control, or above
where there is no room, scrolling rather than covering it, a submenu beside its row. It shows ui's own view for menus
and tooltips, the application's for dialogs and bubbles. `ui_dialog_show` shows a view in a dialog over its owner, modal
where it says, so the owner takes no input meanwhile, and answers `DD_LIMIT` when the window's popups are all open;
`ui_bubble_show` points one at a control, closed by a press outside. A dialog's answer is an event and nothing waits: it
closes with `ui_view_close`, and its block may be static, a dialog of a kind being open once. Tooltips and anchored
bubbles point at their anchor from the nearest edge, changing sides when the popup flips to stay in the work area.

Dialogs keep the system caption unless they opt into `UI_DIALOG_DRAWN_CAPTION`. Supply a labelled client close button
that dismisses the view, not the owner window. Mark inert layout areas with `UI_CAPTION` to move the dialog; controls
that take input keep their pointer behavior. Keep the dialog title as its accessible name.

Bubbles measure wrapped content at the final width inside the shadow and arrow, limited by the monitor's work area.
`ui_def.tooltip_delay` overrides the theme's dwell of 500 ms, -1 showing at once. A tooltip can hold a picture and open
beside an anchor in dips. A timeline slider centers its time on one line and places an anchored preview above the
slider, or below if there is no room above. Answer with `ui_reply_pending` while a video frame loads to reserve
the same 160 by 90 dip picture area with a two-dip inset. Time-only replies reserve no frame.
`ui_tooltip_refresh` updates an open tooltip whose data changed under a
still pointer; a canvas calls `ui_tooltip_retarget` as the pointer enters a part needing a dwell of its own; and
`ui_view_set_tooltips_enabled` hides an open view's hover tooltips. In ordinary tooltip detail, separate a label and
one or two values with tabs. Values align right across rows; lines without tabs span the full width.

## Variable data

Variable data is bound, not copied or drawn ([apps.md](../../dd/docs/apps.md#variable-data) shows a binding): a
collection or a chart reads the application's records in place ([memory.md](../../dd/docs/memory.md#references)) through
a static table of their fields (`ui_field`: what a field means, how it is stored, where it lies), lays out only what
shows, and draws each from a template.

- **A record's state is a byte in the record** (`UI_USE_STATE`, `UI_ITEM_*`): selected, focused, expanded, cut, the drop
  target, loaded, and a bit for the control's own moment, so a selection survives a sort. The order and sections are the
  application's arrays; a ring buffer's oldest record is `ring_first`.
- **A binding is checked when it is made** - a key field, fields inside the stride, an order inside the records,
  sections covering the order, templates that check - and held until bound again or unbound. A refused binding leaves
  the control unbound, never holding the one before, which the application may have freed. A packed base carries a
  generation, and ui stops the program if the block's tag ever differs.
- **Tags say when the arrays die.** Each of `tags` names a word the application changes when it frees or moves an array
  - the records, the order, the sections - and the value it holds while they live. A binding whose tag has moved on is
  refused, binding again or unbinding never reads the one it replaces, and ui stops the program if anything reads a
  binding past its tag, rather than read freed memory. Unbind before freeing the word itself.
- **`ui_changed(view, id, key)`** draws one record again - its picture arrived, a field changed - or, with key 0, every
  one, counting the selection again and finding the keys anew. When only the records' selected bits moved,
  `ui_changed_selection(view, id)` recounts the selection and draws it without laying the records out again. Selected
  records the order leaves out are counted apart (`hidden_selected`), and a plain click lets them go with the rest.
- **Collections address records by key**: the focus, anchor and selection are keys, found through a cache of key to
  position, so a key far from the focus is found without walking the order. Cmd acts as Ctrl on macOS in every
  collection, and a table's column widths, hidden columns and sort (`ui_table_column_of`, `sorted_by`) belong to the
  field, not its slot, so they follow a column when the fields are bound again in another order.
- **Every byte of a control's state is named**; what remains reserved is 0. A scroller's offset and content are doubles
  (`ui_scroll_point`, `ui_scroll_size`), so a hex dump or a code document scrolls to a row far past where a float
  loses whole dips.
- **Trend cells** (`UI_FIELD_TREND`) take the theme's chart up or down colour by the sign of the record's `UI_USE_TREND`
  field.
- **A template** is a small definition whose rows name fields (`field`) for block offsets: layout kinds, labels, icons,
  pictures, checks, progress, separators and spacers. Built-in ones draw tiles, detail rows and tree rows, and a field
  may choose one for each record. In a column with `UI_JUSTIFY_CENTRE`, a label whose field is blank takes no line, so
  the rest stay centred.
  A template picture styled `UI_PICTURE_ICON_FALLBACK` can use an icon-font glyph supplied with its `UI_Q_PICTURE`
  reply. A ready texture still wins; no glyph keeps the usual empty or pending placeholder.
  `UI_PICTURE_STACK` takes a `UI_TYPE_U8` or `UI_TYPE_U32` count field and a square side in `height`. Up to three
  rounded pictures overlap by half, with one empty square for zero. Answer `UI_Q_PICTURE` by record key and
  `in.stack.index` (zero first), at `in.stack.pixels`. A `UI_LIST_ROUNDED` list rounds each row's highlight
  and ends single-line labels too wide for the row with an ellipsis.
  With `UI_LIST_DISCLOSURE`, pressing a parent row's icon emits expand or collapse without selecting the row;
  bind `UI_USE_HAS_CHILDREN` and set `UI_ITEM_EXPANDED` on open parents.
- **Tiles**: `UI_TILE_CAPTIONS`, with picture-only templates, lays the title on a photo pointed at, selected or focused,
  and always where a record has no picture dimensions. Headings bind a title link and icon buttons, named and pressed by
  their action keys, which Alt+Down cycles; the press's `in.point` is the action's lower left corner, where a menu it
  opens belongs. A justified section may choose its own template, `UI_TILE_TITLE_HEADINGS`
  gives a padded title without a count, and `UI_TILES_MINIMAP_ADAPTIVE` takes room only while the gallery scrolls,
  `UI_TILES_MINIMAP_FIXED` always. `UI_TILES_STRIP` instead shows one unsectioned row centered on `items.focus`.
  Its tiles grow with the viewport height, limited in width so an adjacent record can still be selected on either side.
  Only whole tiles show; the unused margins on either side have no hit targets.
  Add `UI_TILES_MINIMAP_TOOLTIP` to the style to ask for a tooltip on a keyed section of the overview.
  `UI_USE_COLOR` tints tile captions, titles and the first detail column, darkened on light themes. A justified
  overview uses each section's first tint for compressed rows and each item's tint where cells fit. Gallery
  selections show as accent marks, merging into stripes where rows are too small to distinguish.
  `UI_TOOLTIP_MINIMAP_SECTION` distinguishes that query from item and heading tooltips. The view supplies its own
  text and optional picture; `ui_tooltip_refresh` updates the visible bubble when the picture arrives.
  A section with `UI_SECTION_STATIC_HEADING` keeps its minimap key without adding an expand/collapse affordance to
  the heading. The section still uses its bound collapsed state and keeps any heading actions.
- **Gallery selection** (`gallery_selection`) selects on release, ignores blank clicks and empty bands, and shows
  checkboxes while two or more items are selected. Shift selects the range from the anchor and Ctrl/Cmd+Shift adds it;
  Ctrl/Cmd with the arrows, Home or End moves focus alone and Ctrl/Cmd+Space toggles. A plain press on a selected tile
  drags the selection, and any other press starts a band - Shift adds, Ctrl/Cmd toggles - that emits `UI_EV_SELECT` on
  release over items. Escape cancels a band and otherwise passes to the view when idle.
  `selection_pin_icon` draws a badge whose press emits `UI_EV_PRESS`
  with the pinned key.
- **Documents and the rest bind what they show**: a text buffer and its ranges, gutter marks and annotations
  (`ui_bind_document`), two buffers and their hunks (`ui_bind_diff`), bytes (`ui_bind_bytes`), pixels for a picture or a
  viewer (`ui_bind_pixels`), a struct's fields for a form (`ui_bind_form`), and a long text for a label or Markdown
  (`ui_bind_text`). Huge virtual text comes line by line by `UI_Q_LINE`.

## Drawing

- **Each view draws into its own layer**, kept by the platform between frames ([design.md](design.md#drawing)).
  `ui_window_frame` lays out what needs it, records the changed views' layers into the platform's frame arena, finds the
  damage, and answers whether anything is to be drawn; a frame the arena refuses is left for the next call.
- **A frame** (`ui_frame`) lists the layers back to front - the window's, then each popup's - the surfaces, the
  ground, the damage's union and a serial, valid until the frame arena is restored. The list is whole: a layer it no
  longer lists has gone, for the platform to release. A layer (`ui_layer`) is `UI_LAYER_NEW`, drawn whole, or
  `UI_LAYER_DRAWN`, its list this frame's commands, with its opacity, bounds and damage in pixels, and the transform a
  transition moves it by.
- **Damage is found by comparison.** Each control's commands are hashed against the last frame's, and a collection's
  records and a document's lines are parts of their own (`ui_paint_part`, within the parts budget), so a record that
  changes is all that is drawn again; what went - a hidden control, a record scrolled away - is damage too. A layer
  whose parts outgrow the budget is drawn whole. Where only a control that draws pixels alone changed, its view's
  other controls keep the hashes they had, so only it is hashed again.
- **Transitions are data**: a control's or a slot's `motion` - fade, slide, move, size - with a curve (ease out by
  default; linear, ease in, ease in and out) and a `duration` (0: the theme's), run as it shows or hides, as its view is
  swapped and as its bounds change. A window never ticked has no clock, and takes every transition's end at once. A
  tick visits the controls that animate, which the window lists as they start; past that list, it visits every one.
- **The theme** (`ui_theme`, `theme.h`) is colours and metrics, dark and light: `ui_theme_defaults` gives either,
  `ui_theme_resolve` fills a theme's zeros from them, the tables may name one, and `ui_window_set_theme` draws every
  view again.

## The snapshot and actions

`ui_window_snapshot` packs a window's views and what they hold into one block, in tree order, which is Tab order: each
node's role, name, text and hint, state and actions, bounds in its surface's pixels, view and id, a record's key, the
command it runs. A collection's nodes are the records that show and those about them, with their count; a canvas's are
its answer to `UI_Q_SNAPSHOT`. All is derived from the definitions ([design.md](design.md#accessibility-and-the-agent)):
a kind gives a role, a label a name, a state a value. An edit, a number, a slider, a dropdown, a colour or a code editor
with no label of its own takes the name of the label or check box last before it, among the rows beside it or beside the
layout it is in, where that caption's words are fixed. `ui_snapshot_nodes` and `ui_snapshot_string` read it, and
`ui_role_name` names a role as the tools print it.

`ui_window_act` does what a node names - press, toggle, focus, set the text or the value, select, expand or collapse,
scroll, open, rename, dismiss, the context menu - through the same events as input, with its `via` (`UI_VIA_AGENT`,
`UI_VIA_ACCESS`, `UI_VIA_TEST`). It answers `DD_NOT_FOUND` for no such view, control or record, `DD_ACCESS_DENIED` for
one disabled, hidden or under a modal dialog, `DD_UNSUPPORTED` for an action the kind does not take, and
`DD_INVALID_ARGUMENT` for a value it refuses. Platform answers UI Automation from the snapshot on Windows, and the
agent's session ([mcp.md](mcp.md)) reads and acts through the same two calls.

## Writing a kind

A kind is a table of operations (`ui_kind_ops`, `src/ui/ui_internal.h`) that its family's file returns from a function
(`ui_ops_label`, `ui_ops_split` and the rest), and that `ui_kind_ops_of` in `core/kinds.c` returns for its `ui_kind`, a
switch the compiler holds complete. The table gives its state's size and alignment, its flags - it takes the keyboard,
its children are laid out or are choices, it needs a state or a buffer, it is drawn again as the pointer comes and goes
or presses, it may be a template's row, it takes the wheel, binds, takes typed text, takes every key - its role, and
what each phase calls: check, init, update, measure, arrange, paint, input, command, popup, tick, bind, changed, reveal,
snapshot, act, close, and the paint and input of a popup it draws itself. Each may be null, and is then the core's
default. A check that finds a row wrong answers a static string, which stops the program; tick answers whether the
control still moves; changed takes a record's key, 0 for every one; close lets go of what the control holds, a texture
or a popup.

A kind reaches the core only through the helpers `ui_internal.h` declares: the view's definition and block, text laid
out through the host, the theme's colours and faces, painting, scrolling, the line editor, events and queries, popups,
the keyboard, the pointer's capture, the cursor, the IME, the clipboard, drop effects, tooltips, and the snapshot's
nodes. A family keeps its private helpers beside its files, in `src/ui/controls/`.

## Memory and results

The shapes are [memory.md](../../dd/docs/memory.md)'s, and what each layer allocates is [design.md](design.md#memory)'s.

- **A window is an instance in one block** ([memory.md](../../dd/docs/memory.md#instances-one-block)) of
  `ui_window_size` bytes, aligned to 8, which platform provides. `ui_window_init` answers `DD_INVALID_ARGUMENT` for a
  config with no host, text cache, scratch or tables, or a block too small; a call that would pass a budget answers
  `DD_LIMIT` or stops the program, as it says.
- **Views and bindings are the application's**, read and written where they lie.
- **A call's working memory is the window's scratch** ([memory.md](../../dd/docs/memory.md#arenas-scratch)), restored
  before it returns; a frame's commands live in the platform's frame arena until platform restores it, and a query's
  answer in the window's reply.
- **The snapshot is a packed block** ([memory.md](../../dd/docs/memory.md#packed-blocks)) through the caller's
  `dd_pack`: `DD_TOO_SMALL`, with `needed`, where its buffer is short and it has no allocator, and `DD_NO_MEMORY` where
  the allocator or the scratch refused.
- **The agent's session is an instance too**, in the caller's block (`ui_agent_size`, `ui_agent_init`, aligned to 16) or
  from an allocator (`ui_agent_create`, `ui_agent_destroy`), a line's work done in its scratch and restored after it.
- **Justified tiles keep their rows in a block** from the allocator behind the scratch arena, held in their state and
  given back as they close or outgrow it; with no such allocator, or where it refuses, they lay the rows out in the
  scratch for the call. That block, `ui_agent_create` and a pack's allocator are all that ui allocates.

## Threads

- **A window's thread owns it**: its block, its views' blocks and the records they bind
  ([threads.md](../../dd/docs/threads.md#callbacks)). Every host function is called on it, with strings valid for the
  call, and every callback runs on it.
- **Work from another thread is posted** ([threads.md](../../dd/docs/threads.md#posting)): platform's mailbox carries it
  to the window's thread, which hands it over with `ui_window_post`; it answers whether a view the window shows heard
  it, so the platform can give back what an owned post holds when none did.
- **ui takes no lock and checks no thread.** Platform's entry points check that they run on the window's thread
  ([design.md](design.md#threads)).
- **The agent's session** runs its tools and jobs on the loop's thread, a worker handing its result to the loop; only
  the transport's write may come from any thread, its calls taking turns.

## By system

ui is the same on every system: what differs comes through `ui_host` - text, popups as native windows, drags out, the
clipboard, the IME, spelling.

- **Windows**: UI Automation reads the snapshot, and a file dragged out shows its name, or the count of items, beside
  the pointer.
- **macOS**: the global menu shows the menu bar the tables name.
- **Linux and macOS**: a snapshot handed to platform is given straight back.

## Known gaps

- No accessibility provider reads the snapshot on Linux or macOS.
- No system's reduced-motion setting is read, and a window cannot be told to keep still for a user who asks for less
  motion.

## Tests

`libdesktop_ui_tests` (CTest `libdesktop-ui`, labels `libdesktop-ui;headless`) is one program of every
`tests/ui/**/*.c`, linked with `libdesktop::ui` and reaching into `src/ui` for the kind interface. It runs over the
offscreen ui of `tests/ui/ui_test_support.h`: a fake host over draw's fixed text engine, a clipboard in memory, popups
recorded rather than made, a clock the test moves, input simulated in pixels or at a control, frames drawn by the CPU
rasteriser, a recorder of what a view hears, and the snapshot read back. All is taken from the test's tally and given
back, so a test leaks nothing.

- **The core's suites**, in `tests/ui/core`: `core_window` (slots and views' lives, timers, posts), `core_layout`,
  `core_events` (replies and the callback's rules), `core_commands`, `core_input` (focus, Tab, default buttons,
  mnemonics, drops, tooltips), `core_bind`, `core_paint` (layers and damage), `core_snapshot`, `core_agent` (the session
  and its tiers), `core_diffractor` (Diffractor's window, 100,000 records in tiles) and `core_generic`, which holds
  every kind's table to the interface, and presses, focuses and toggles every node a window's snapshot offers and runs
  every command.
- **The families' suites**, in `tests/ui/controls`, are named for what they cover: `plain_basic`, `plain_buttons`,
  `plain_entry`, `plain_navigation`, `plain_menu`; `collections`, `collections_tiles`, `collections_rows`;
  `documents_markdown`, `documents_text_area`, `documents_code`, `documents_diff`, `documents_hex`, `documents_cells`;
  `pictures_viewer`, `pictures_media`, `pictures_canvas`, `pictures_chart`, `pictures_form`. `ui_tests_main.c` gathers
  them.
- **Goldens** are lines of `tests/data/golden/ui/ui.digest`, found through `--data`: a picture's name, size, format and
  the hash of its pixels, each recorded by hand for a picture looked at and found right
  ([testing.md](../../dd/docs/testing.md#a-test-that-can-fail)). A picture whose line is missing or differs fails its
  test, which prints its line and writes the picture to `--out` as `<name>.pam`; CTest's `--out` is the build's
  `ui-test-output`, and one digest serves every system.
- **`libdesktop-hello`** (labels `libdesktop-ui;headless`) runs the hello example, `libdesktop_hello --offscreen`, which
  ends with 0 once a frame has been presented; platform's tests drive its agent session.

One suite, or one picture written where it can be seen (`--list` names the cases):

```powershell
.\build\debug\libdesktop_ui_tests.exe --data tests\data "core_input.*"
.\build\debug\libdesktop_ui_tests.exe --data tests\data --out build\ui-out "core_paint.*"
```

ui has no intrusive tests, and no environment variable changes what its tests do.

## Where this lives

| Where | What |
| --- | --- |
| `include/libdesktop/ui.h` | The umbrella |
| `include/libdesktop/ui/types.h` | Kinds, docks, flags, alignment, transitions, where an event came from, roles, colours, keys |
| `ui/def.h` | `ui_def`, `ui_view`, `ui_update` and the helpers, `ui_view_close`, `ui_view_timer` |
| `ui/event.h` | `ui_input` from the platform, `ui_event`, the queries and the `ui_reply_*` writers |
| `ui/bind.h` | `ui_field`, `ui_binding`, `ui_bind`, `ui_changed`, sections and templates; documents, diffs, bytes, cells, pixels, forms, texts |
| `ui/command.h` | `ui_command`, menus, `ui_app_def`, `ui_command_run`, `ui_menu_show` |
| `ui/messages.h` | `ui_messages_install`, `ui_messages_text` |
| `ui/theme.h` | `ui_theme`, `ui_theme_defaults`, `ui_theme_resolve` |
| `ui/host.h` | `ui_host` |
| `ui/window.h` | `ui_window_config`, slots, what the platform calls, dialogs, bubbles, tooltips, the agent's tiers, the frame |
| `ui/controls.h` | Each kind's state and styles |
| `ui/snapshot.h` | `ui_window_snapshot`, `ui_window_act` |
| `ui/agent.h` | The agent's session ([mcp.md](mcp.md)) |
| `src/ui/ui_internal.h` | `ui_kind_ops` and the helpers the core gives the kinds |
| `src/ui/core/core.h` | The window's block and what it holds, and the phase contexts |
| `src/ui/core/` | `window.c`, `layout.c`, `input.c`, `events.c` (the callback's rules, tiers), `popups.c`, `paint.c`, `bind.c`, `line.c` (the line editor), `scroll.c`, `kinds.c`, `tables.c`, `text.c`, `theme.c`, `snapshot.c`, `agent.c`, `agent_options.c` |
| `src/ui/controls/` | The kinds, by family ([The kinds](#the-kinds)); `items.h` and `items.c`, the collections' engine |
| `tests/ui/` | `ui_tests_main.c`, `ui_test_support.h`, `core/`, `controls/` |
| `tests/data/golden/ui/ui.digest` | The goldens |
| `cmake/ui.cmake`, `cmake/ui_tests.cmake` | `libdesktop::ui`; its test program and the hello example |
| `examples/hello/hello.c` | The hello example: a window of views over platform |
