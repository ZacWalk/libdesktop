# libdesktop::render

render draws. It binds a device to a `platform::window` and hands whoever paints
it a non-virtual draw context backed by a flat `render::draw_list` - Direct3D 11
or software on Windows, and the CPU rasteriser presented through an `SDL_GPU`
swapchain (Metal on macOS, Vulkan on Linux) or SDL's window surface on Unix -
and draws into a CPU surface with no window at all. Layout and input are `ui`'s,
built on it; an application that draws for itself, such as a game, links render
and implements `platform::window_events`.

## Using it

Link `libdesktop::render` and include `libdesktop/render.h`: platform and every
render header but `render/software.h` and `render/win32.h`, which are included
where used. On Windows the build needs the Windows SDK's `fxc` to compile the
shaders, which are embedded in the library; configuration fails without it. On
Linux it needs Pango (`pangoft2`), fontconfig and FreeType, through pkg-config,
and SDL3 (`SDL_GPU` enabled). On macOS it uses CoreText/CoreGraphics and SDL3
(`SDL_GPU` Metal).

## Headers

Each header's comments are its reference.

| Header | What it holds |
|---|---|
| `render/color_adjust.h` | Colour grading (`grade_color`), tone curves (`color_adjust`) and GPU/CPU `texture_transform` |
| `render/paint.h` | Shape fills (`solid_paint`, `linear_gradient`, `radial_gradient`, `paint`) and `polygon_style` |
| `render/text_highlights.h` | Highlight spans (`text_highlight_t`), UTF-8 to UTF-16 offset translation and glyph-cluster colour helpers |
| `render/device.h` | Choosing the renderer (`startup`), the base font size, and `window_device`, which presents what is drawn to a window |
| `render/context.h` | `measure_context`, `draw_list` and `draw_context`, textures and samplers, text layouts, video frames, vertices, `draw_surface`, `scoped_clip`, and the hooks an application sets |
| `render/text.h` | Font faces and descriptors, metrics, the icon font, styled text rasterised for subtitles |
| `render/software.h` | The CPU rasterizer: canvas, present targets, the text engine seam, `create_surface_context` |
| `render/counters.h` | GPU identity and budgets, and what painting, Direct3D and the software renderer cost this session (`ui_perf`, `gpu_perf`, `software_perf`), read out as a performance table's rows, as log lines or as JSON |
| `render/probes.h` | Glyph fallback, font cache and software present probes, for tests |
| `render/win32.h` | Windows Direct3D hardware-decoder interop (`<windows.h>`, `<d3d11_1.h>`, `<dxgi1_3.h>`): the render device and adapter published for a hardware decoder |

## Drawing on a window

`render::startup(gpu)` chooses the renderer once, before the first device:
Direct3D 11 on Windows where asked for and working, otherwise software; on Linux
and macOS, asking for the GPU creates an `SDL_GPU` device (Vulkan on Linux,
Metal on macOS) to present the CPU rasteriser's retained BGRA buffer through a
vsync swapchain blit, falling back to SDL's window surface when unavailable.
`ui::create_app_frame` calls it for a `ui` application, asking for the GPU when
`ui::app::wants_gpu()` does and the `gpu_render` crash guard has not turned it
off. `create_window_device(window, options)` binds a device to a window: its
`paint(damage)` calls `device->paint(damage, draw)`, and its size, scale and
timer events go to the device too. Damage is a hint a backend may exceed, so a
scene draws the same pixels whatever the damage. `redraw(changed)` presents the
last scene again without recording it, when only its textures or vertices have
changed: the software renderer replays just `changed`, a band at a time,
skipping every command whose bounds miss the band; Direct3D clips the clear and
draws to the union of the last two frames' damage rects and presents that region
with `IDXGISwapChain1::Present1` whenever it is smaller than three quarters of
the window, and upgrades minified static RGB textures to hardware mipmaps
sampled by a fast plain-RGB shader.

The software renderer draws into one buffer as large as the window - the client
rounded up to 64 pixels, kept until the client outgrows it or falls under half
of it - which keeps its pixels between frames. A frame replays the scene a band
of rows at a time, each band clipped to the damage and about a megabyte, which a
core keeps in its cache across the scene's commands (a large frame shares its
bands between threads: [the software renderer](#the-software-renderer)), and
presents the damage once every band is drawn, so the window never shows half a
frame. A buffer its target has replaced is repainted whole.

`set_base_font_size(px)` sets the text size everything is scaled from, in pixels
at 96 DPI; until set it is `render::default_font_size`, 16.

When the Direct3D device is lost, recovery waits until the call that found it has
unwound. The application's `system_event` hears `graphics_device_lost` first,
synchronously on the UI thread, to release what it holds on the GPU; then
libdesktop attempts up to two spaced GPU device rebuilds before falling back to
the software renderer for the rest of the session.

## Contexts

A `measure_context` measures text, gives a face's line height and baseline and
makes text layouts; its `scale_factor` and metrics - padding, icon and handle
sizes, scroll bar width - follow the window's scale, and `scale_metrics(scale)`
sets them all for one. A `draw_context` adds what is drawn: fills, rounded
rectangles, polygons, lines, ellipses, text (plain, with highlights, or a
layout), borders, textures (to a rectangle, a quad, through a
`texture_transform`), panoramas where the backend projects them, vertices, and a
clip (`scoped_clip`).

`draw_rounded_rect` is the UI's highlight shape, alike on both backends: its
colour pulled 10% toward mid-grey (`core::color::emphasize()`) and its soft edge
a little outside its bounds, so beside a flat rect of the same colour it reads as
a slightly different shade. Draw boxes that must match - text boxes side by
side - with the same call, or as flat rects; a shape that must be exactly its
bounds and colour is a `draw_polygon`. `draw_surface(dc, surface, dst)` uploads a
CPU surface for one draw. A picture with a look of its own - a bubble's shadow,
body and arrow, an application's chart - is rasterised by a `software_canvas`
over a surface and drawn that way, so it is the same on every backend;
`fill_shadow` is the canvas's soft shadow.

## Polygons

`draw_polygon(outline, style)` draws a polygon - convex or concave, not crossing
itself, closed from its last point to its first - as its `polygon_style` says.
Its `paint` is one colour or a gradient between two: linear, along the line from
`start` to `end`, or radial, out from `start` to `radius`. A gradient holds its
end colours beyond its ends, one with no length is its end colour throughout,
and colours mix premultiplied, so one fading to transparent keeps its hue. The
border, `border_width` wide, is centred on the outline and drawn over the fill,
mitred at its corners and bevelled where a mitre would reach past four half
widths. Edges are smooth (anti-aliased) or crisp: a crisp polygon fills exactly
the pixels whose centres are inside it, so polygons sharing an edge meet with
neither gap nor overlap, as a mesh of them - a 3D scene drawn flat - needs. An
outline that encloses nothing draws nothing.

Direct3D cuts a polygon into triangles - ear clipping, around every corner that
turns in - adds a pixel-wide fringe at a smooth edge, and draws a gradient with
`polygon_ps.hlsl`, which mixes as `paint::at` does; solid polygons batch with
the scene's other solid fills. The software renderer scans the outline
(`software_canvas::fill_contours`): sixteen lines a row, each exactly across,
for a smooth edge, and the centre line for a crisp one. Both draw the border
from the same mitred band (`src/render/polygon.h`), and a crisp polygon is the
same pixels on both.

`render::create_surface_context(surface)` draws with the software renderer into
a `core::surface`: one already of the drawing's size, packed and top-down, is
drawn on in place, keeping what was there; only a fresh allocation starts blank.
The pixels are there once `render()` returns. Its text engine is its own, so
whichever thread made the context may draw on it, text included - a worker
rendering a video frame by frame as well as the UI thread - while textures and
text layouts stay the UI thread's. `create_memory_present_target` is the rest of
the seam a port needs before it has a window.

## Text and fonts

Text is named by `font_face`: the built-in faces (`dialog`, `code`, `title`,
`mega`, `icons`, `small_icons`), sized from the base font size, or one made from
a `font_desc` with `render::make_font(desc)`. `font_desc::size` is in the
context's pixels, like a GDI `lfHeight` - the character height, or the cell
height with `cell_size` - and render never scales it, so an application scales
it by the frame's `scale_factor()`.

A monospaced face advances a whole pixel a character, so text measured a character at a time lines up with the same
text drawn as one run, as a text view's grid needs. Where its advance at that size is a fraction of a pixel,
DirectWrite sets the face at the nearest size where it is whole; Pango rounds glyph positions to whole pixels itself.

`render::metrics(mc, face)` builds on the context: `ascent` is the backend's own
baseline (DirectWrite and Pango measure it exactly), `descent` the rest of the
line, `avg_char_width` the width of `0`. Measured text includes the whitespace
that ends it on every backend, so `"word "` is wider than `"word"`; a wrapping
style keeps that whitespace within the width it is given, hanging past a line's
break.

`font_family_installed(name)` says whether the system has a family, ignoring
case, and `resolve_font_family(list)` reads a comma-separated list as a browser
reads a CSS `font-family`: the first family installed wins, else the platform's
sans-serif. A name may be quoted; unquoted, the generic families `serif`,
`sans-serif`, `monospace`, `cursive`, `fantasy`, `system-ui`, `emoji` and `math`
stand for the platform's face of each kind. `make_font(list, desc)` is
`make_font` in the family a list resolves to. Both answers are kept for the
process's life, for any thread, so a family installed while it runs is not
seen.

The icon font is the application's: `set_icon_font(bytes)` registers a bundled
one and `set_icon_font_family(name)` names an installed one; the later call
wins. `render_styled_text` sets a block - a subtitle - of runs in their own
weight, slant and colour into a straight-alpha surface, on any thread.

## Textures, video and vertices

A `texture` is updated from a surface, raw pixels or a `video_frame`, and drawn
point-sampled, bilinear or bicubic. A video frame is a picture its decode thread
prepared, or a hardware picture with the texture it is in and the lock its
decode device takes around it; render never sees a decoder's types. On Windows
the Direct3D device is made with video support where the driver allows and
published with its adapter (`render/win32.h`), so the application can decode on
it: a picture decoded on the render device is copied once into the texture the
scene draws, and one from another device crosses through a keyed-mutex texture
the two share. A released plain texture is kept for the next of its size and
format, once nothing will draw it again.

Direct3D textures are made empty and then filled, never given their pixels at
creation: older Intel drivers crash that way and newer ones are unreliable, so
Chromium and Firefox avoid it and SDL never does it. A packed picture is
written with `UpdateSubresource`. A planar one (NV12, P010) is written into a
staging texture at the driver's own row pitch and copied on the GPU, as SDL
fills every texture and Chromium fills planar ones on the old Intel drivers
whose `UpdateSubresource` crashes on them; a texture taking a video's frames
keeps its staging texture between frames. An upload whose buffer is shorter
than its rows is refused rather than read past. A driver fault in a planar
upload closes the YUV gates (`on_yuv_fault`), and the device's driver version
is logged when the device is made, since driver bugs are known by it.

A texture drawn at less than half its size is averaged over each pixel's
footprint - a grid of bilinear taps over the texels the pixel covers - rather
than read at its centre, which skips texels and shimmers as the picture moves; a
bicubic draw is averaged likewise past two texels a side, where Catmull-Rom's
taps no longer reach. A planar picture says where its chroma lies
(`chroma_siting`, on the surface and on the `video_picture`): with the left luma
column, as MPEG-2, H.264 and HEVC site 4:2:0, centred as JPEG does, or as the
stream otherwise states. Direct3D reads the chroma there, and a renderer that
converts with the application's scaler hands the scaler the siting. Drawn into
an eight-bit target, a colour between its levels - blended between texels,
graded, converted from YUV or read at sixteen bits - is dithered by less than a
level so gradients do not band, and one the target holds exactly, an eight-bit
texel at one to one, is drawn as it is. The software renderer does not dither.

A texture drawn through a `texture_transform` is colour adjusted by one function,
`grade_color`, which the Direct3D shader mirrors line for line and the software
renderer and `color_adjust::apply` call, at a byte or sixteen bits a channel:
white balance first, as gains on red and blue that keep a grey's luma; then the
tone curve, on BT.709 luma, the colour scaled alongside so a tone change keeps
its saturation; then saturation, and vibrance, which lifts the least saturated
colours most and spares skin. A colour pushed past the cube is desaturated
towards its luma rather than clipped. The curve is monotone and stays inside its
range whatever the controls: darks, midtones and lights move a Fritsch-Carlson
spline through five points, contrast is an S-curve about mid grey whose slope
there is 2 to the power of the contrast, and brightness a bias that moves the
middle and keeps black and white.

Geometry that moves every frame while the rest of the scene stands still - a
visualizer's bars, a meter, a shape made of polygons - goes in `vertices`, which
the scene draws by reference: the application updates it (`update_bars`,
`update_rects` or `update_polygons`) and calls `redraw(changed)`. Its points are
the client pixels of the update, so an application updates it again after the
window is resized. Bars are set off the wall by their shadows. The software
renderer, and so Linux, draws the classic bars, raised over a soft shadow and
brightening toward their centres. Direct3D draws each as a rounded block of
coloured glass (`audio_vis_ps.hlsl`), a little narrower than its rect so
neighbours stand apart: a flat, glossy face with a sheen down its left side,
deepening toward its ends; edges bevelled to catch light from the upper left;
and a soft shadow, tinted with its colour, down and to the right. One shader
draws every bar and its shadow in a single draw, the shadows first so each bar
stands over its neighbours'. The glass is the one look the backends
deliberately do not share.

## Hooks the application sets

render defines these in `src/render/device.cpp`, so an application that links
render without ui needs nothing more; `render/context.h` has their contracts.

- `make_surface_scaler`: the scaler a texture converts video frames and planar
  surfaces with (FFmpeg's, in Diffractor); without one a renderer converts what
  it can and refuses the rest.
- `yuv_textures_allowed` and `on_yuv_fault`: the application's latch on planar
  textures, which a driver fault clears for it to keep.

## The software renderer

The software renderer draws every window on Linux, and on Windows dialogs,
bubbles, windows with no screen, and every window once the Direct3D device is
lost (`software_context.cpp`, `software_canvas.cpp`, `polygon.cpp`).

Its pixels go through row kernels (`src/render/raster.h`): a colour blended over
a span, through a glyph's coverage or a row of alphas (fills, rounded
rectangles, polygons, ellipses, lines); straight BGRA blended or copied
(pictures at one to one); the two passes of a separable filter (scaled
pictures); and NV12 or P010 converted to BGRA. `raster::best()` chooses a set
once: AVX2 where the processor has it (`raster_avx2.cpp`, built for AVX2 alone
and reached only through the set), SSE2 on other x64 processors, NEON on arm64,
plain C++ elsewhere; `software_kernels()` names the set in use. A blend takes
eight pixels at a time with AVX2 and four with SSE2 or NEON, in fixed point -
six fractional bits a channel and a fifteen-bit alpha - so every set writes the
bytes the plain one does, and a pixel a draw does not reach is left exactly as
it was. Filters and colour conversion are floating point, within a level of the
plain set, and take every pixel through the same steps wherever a row is cut, so
neither bands nor threads show in a picture. A shape decides what it can for a
whole run of pixels - inside an ellipse, a line's core, a span of a rounded
rectangle - and works out coverage only where an edge passes.

A frame of at least 512 by 512 pixels replays its bands on several threads: the
rendering thread and a pool kept for the process, half the processor's threads
up to eight in all, or as many as `LIBDESKTOP_RENDER_THREADS` says. Its bands
are then a few a thread - at least 16 rows, at most the megabyte - so a slow one
does not hold the rest up; since each band is clipped to itself and the bands
tile the region, the frame is the same pixels on any number of threads. A large
texture update - a copy, or a YUV frame render converts itself - is shared out by
rows the same way. A frame that finds the pool busy with another window's
replays on its own thread.

Text is laid out where it is recorded: the text engine - Pango on Linux,
DirectWrite on Windows - shapes it, from a cache of layouts that on Linux keeps
where each glyph goes too, and hands back every glyph's raster from its glyph
cache with its place and colour; replay only blends them, on any thread. Text
the damage misses is not laid out, but left for the engine to draw should a
redraw reach it; a frame that does so with an engine whose fonts are the UI
thread's alone - DirectWrite's, for an application's window - replays on one
thread.

## What rendering costs

`render/counters.h` holds what drawing has cost this session, in relaxed atomics
any thread may read: `ui_perf` - painting, building scenes, the idle loop -
`gpu_perf` - Direct3D's submits and presents, draws, binds and textures, and
video memory - and `software_perf`, the software renderer's. Times are in
microseconds.

| `software_perf` | What it counts |
|---|---|
| `frames`, `render_us`, `render_max_us`, `render_latency` | Frames rendered; their replay and present, in all and at the longest; and how many took over 16, 50 and 100 ms |
| `raster_us` | Replaying the bands, as the frame waited for them |
| `text_us`, `text_draws`, `image_us`, `image_draws` | Text and texture draws replayed: their time summed over the threads, which may exceed `raster_us` |
| `layout_us` | Text laid out as it was recorded, before its frame rendered |
| `present_us` | Handing the region to the window: SDL's surface update, GDI's BitBlt |
| `upload_us`, `uploads`, `upload_pixels` | Texture updates: copies, and YUV frames converted |
| `pixels`, `bands` | Pixels repainted, and the bands they were replayed in |
| `commands`, `commands_replayed` | Commands recorded, and run - once for each band a command reaches |
| `threads_peak` | The most threads one frame's bands were replayed on |
| `glyph_hits`, `glyph_misses`, `layout_hits`, `layout_misses` | The text engine's glyph and layout caches |

`render::write_counters` writes them all as one JSON object, for a diagnostics
tool building its answer with `core::json::writer` (`core/json_writer.h`), as
the agent session's `diagnostics` does ([mcp.md](mcp.md#the-tools)):
`renderer` (`direct3d` or `software`), `software_kernels`, and objects `ui`,
`gpu` and `software` of the counters by name, each latency as three counts,
`<name>_over_16ms`, `_over_50ms` and `_over_100ms`.

`render::counter_rows()` gives them as a performance table's rows, each an area
and an operation with its runs, their time in all and the longest, and a detail
of what the columns do not hold - latencies, ratios, the counts beside the runs -
as `name=value` pairs. A part is there only where it was counted: a row of events
has runs and no times, one of gauges neither.

| Area | Rows |
|---|---|
| `UI`, `UI queue` | The idle loop's drains and its tasks' wait to start; the frames asked for - invalidated, redrawn, skipped while hidden - and the animations that asked |
| `Rendering` | Paints, with their scene build and the backend's half, each with its latencies |
| `GPU` | Direct3D's submits and presents, its batching and state changes a frame, and the views, targets, textures and buffers it made, with video memory |
| `Software` | Frames, with the kernels, latencies and pixels; where a frame's time went - raster, text, images, present and text layout, a frame at a time; uploads; and the text caches' hits |

A renderer that drew nothing has no rows, and there are none at all while the UI
ran no tasks and nothing was drawn. `counters_summary()` puts the rows in lines,
one a row, which go to the log under `perf render` as an application that has
drawn ends - unless it calls `report_counters_at_exit(false)`, as one that
writes the rows into a report of its own does, so the log says each fact once.
With `LIBDESKTOP_PERF_LOG` set - to 1 for every five seconds, or to a number of
seconds - a window device logs a line under `render` of what the last period's
paints and frames cost.

## Backends

On Windows (`src/render/win/`): Direct3D 11 (`d3d11.cpp`) chooses the device -
the Microsoft Basic Render Driver counts as software - and holds the shaders,
the texture pool and the video paths; the software renderer draws into one DIB
section as large as the window and presents through GDI, one BitBlt of the
changed region a frame (`software_present.cpp`), or as a layered window for a
bubble; DirectWrite sets the text (`font.cpp`), and `text_surfaces.cpp`
rasterises icon glyphs and styled text. A family is installed when DirectWrite's
system collection has it; the generic families are the faces Windows installs
and browsers on Windows choose - Times New Roman, Arial, Consolas, Comic Sans
MS, Impact, the system's message font for `system-ui`, Segoe UI Emoji and
Cambria Math - each with a stand-in where it is missing.

On Linux and macOS render builds `src/render/sdl/` beside each system's native
text engine. In `src/render/sdl/window_device.cpp` the software renderer draws
into a retained BGRA buffer presented either through an `SDL_GPU` swapchain
blit (Vulkan on Linux, Metal on macOS) or straight into the SDL window's
surface where that is BGRA and the window is not layered, converting otherwise;
either way the changed region goes to the window in one update. On Linux
`src/render/pango/text.cpp` lays text out - shaping with HarfBuzz, fallback
through fontconfig, glyphs from FreeType - by the DirectWrite engine's rules:
six text styles, text centred vertically in its box, and characters that do not
fit trimmed rather than ellipsised. A family the system lacks is handed to
fontconfig as named, whose configuration finishes it - Consolas with a
monospace face, Times New Roman with a serif one - and ends every list with
sans-serif. `font_family_installed` asks fontconfig the same way, counting a
family installed only when the face it matches is one the configuration binds
to the family as the same - itself, or a metric-compatible face such as
Liberation Sans for Arial - never a weakly bound substitute; a generic family
is the face fontconfig matches for its name. The application's icon font is
registered with fontconfig. On macOS `src/render/coretext/text.mm` lays text
out with CoreText and rasterises 8-bit glyph alpha bitmaps with CoreGraphics,
caching layouts and glyphs under the same metrics and six-style rules and
registering the bundled icon font through CoreText font descriptors.

## Tests

`libdesktop_render_tests`, in `tests/render/`, under the CTest label
`libdesktop-render`, links render alone. It covers the software renderer, its
shadows, text measured and drawn by one set of rules, colour adjustment,
polygons - fills, gradients, borders, smooth and crisp edges, a clipped canvas
drawing what the whole does - vertices, the window-sized buffer with its bands
and its one present, a frame the same in one band, in many and on several
threads, text laid out as recorded drawn as the engine draws it, re-presenting
part of a scene, the counters - as JSON, as a table's rows, and the lines at the
end an application can turn off - and fonts, among them which families are
installed and how a list of them resolves. `render_raster_tests.cpp` holds every
kernel set the processor has to the plain one on random rows, cut anywhere, and
the blends to `blend_over` within a level. `tests/render/win/` adds the Windows
backends': GPU text, device-loss classification, the Basic Render Driver,
planar textures, texture recycling, glyph fallback, the font caches, and
Direct3D's polygons held against the software renderer's
(`render::test_draw_d3d11` draws on a WARP device and reads the pixels back).

`libdesktop_render_bench` (`tests/render/render_bench.cpp`) times the software
renderer with no window. Eight scenes - an application's chrome, a scrolling
table, a document, scaled pictures, charts, translucent overlays, a 4:2:0 video
frame converted and drawn, and a hover's small repaint - are recorded and
rendered into memory at 1920x1080 and 3840x2160. Each is reported as its median,
95th percentile and least milliseconds a frame, then, from the counters, the
mean a frame spent recording (laying text out and updating textures among it),
rastering and presenting, and the threads it used. CTest runs it whole only when
asked for its configuration, and under `headless` draws each scene once, small:

```powershell
ctest --preset release -C bench -L libdesktop-render-bench -V
.\build\release\libdesktop_render_bench.exe --scene document --size 3840x2160
```

It also takes `--frames N` and `--budget SECONDS` (40 frames, or four seconds, a
scene and size), `--csv`, `--band-rows N`, and `--dump FOLDER`, which writes
each scene's thousandth frame as a BMP for comparing two builds' pictures.

## Known gaps

- `metrics()` gives the line height as `x_height`: no backend measures ink.
- CoreText advances a monospaced face a fraction of a pixel, so on macOS a text view's runs can drift from its grid
  as DirectWrite's did.
- Linux and macOS rasterise scenes on the CPU (presented through `SDL_GPU`
  Vulkan/Metal or SDL surfaces), without GPU shaders or fades
  (`render::animations_enabled()` is false).
