# draw

`draw` is libdesktop's 2D layer: colours and paints, pixel surfaces, the draw list, the CPU rasteriser and its kernels,
colour grading, panoramas, textures, and text over the text seam with its glyph atlas. Its prefix is `draw_`. It stands
on `base` alone ([the layers](design.md#the-layers)), makes no system call and allocates only through the allocators
and arenas its callers pass. Its target is `libdesktop-draw`, alias `libdesktop::draw`; the system text engines are a
target of their own, `libdesktop-draw-native` (`libdesktop::draw_native`), which links draw and which platform links.
Pictures are dd.h's ([what it holds](../../dd/docs/dd-h.md#what-it-holds)): read through a `dd_image_view`, written
through a `dd_image_slice`.

## The headers

`libdesktop/draw.h` includes each of these but the system engines'.

| Header | Holds |
|---|---|
| `color.h`, `paint.h` | `draw_color`, straight-alpha RGBA in floats, packed as 0xAABBGGRR; `draw_paint` - solid, linear or radial - and `draw_polygon_style` |
| `surface.h` | Pixel sizes, `draw_surface_layout` and `_make`, and the operations from a view into a slice: copy, turn, premultiply, clear, compare, reduce, resize, convert, tone-map |
| `grade.h` | `draw_transform`, the tone curve, perspective, saturation, vibrance and gains a texture is drawn through; `draw_grade`, the controls it is made from |
| `list.h`, `raster.h`, `textures.h` | The draw list and its recorder; `draw_raster` and its `draw_frame`; the texture table a list's images name |
| `replay.h` | What a backend that draws a list itself needs to match the rasteriser: `draw_layers_plan`, `draw_yuv_params_of`, a raised bar's shadow, `draw_panorama_camera_valid` |
| `panorama.h` | A picture's reduced levels, made once, and `draw_panorama_render` |
| `text_host.h`, `test_host.h` | The text seam, and `draw_test_host()`, the fixed engine for tests |
| `text.h`, `atlas.h` | The text cache, its layouts, carets, hit tests and glyph quads; the glyph atlas |
| `text_dwrite.h`, `text_pango.h`, `text_coretext.h` | The system engines, in draw_native: `draw_*_host_create(alloc, host)` and `_destroy` |

## The draw list

A list is plain data, recorded into an arena the caller passes - a window's frame arena, reset every frame - and
replayed later. Colours, points, highlights, styles, quads and transforms are copied in; textures are named by ref;
text layouts go into the list's own table, so a layout must live as long as the list.

- A command is a fixed-size `draw_cmd`: its op, sampler, owner (the 64-bit id of its node, zero for none), first and
  count, and its op's payload. A backend reads the side arrays through `draw_list_points`, `_highlights`,
  `_polygon_style`, `_quad`, `_transform`, `_panorama_params` and `_layout`, each of which traps for a command of
  another op. A panorama's camera is a side array too, so it does not size every command.
- Each array grows in place while it is the arena's newest allocation, so a recording that allocates nothing else
  between appends copies none. `draw_list_begin` reads nothing of the list but its text table's generation.
- `draw_list_owner` stamps the commands that follow and opens a span. `draw_list_span_equal` compares two spans command
  by command - side arrays by content, texts by `draw_text_layouts_equal`, owners not at all - so a node's commands are
  compared with the last frame's to find what changed.
- A `CLIP_PUSH`'s or `LAYER_PUSH`'s count is the index of its pop, so a band a push's rect misses passes over its whole
  group. Clips nest to `DRAW_CLIP_DEPTH` (64) and layers to `DRAW_LAYER_DEPTH` (8); a deeper push fails the list with
  `DD_LIMIT`, and its pop is refused with it.
- `draw_list_end` gives the first failure - `DD_NO_MEMORY` for a refused append, `DD_LIMIT` for a nesting past its
  depth or an array past `UINT32_MAX` - and the rasteriser refuses such a list. A clip or layer left open, a pop with no
  push, or a clip that crosses a layer's edge is a bug in the caller, and traps.

| Command | Draws |
|---|---|
| `CLEAR` | The rect written with the colour, its alpha too |
| `FILL_RECT`, `FILL_ROUNDED_RECT`, `FILL_RECT_GRADIENT` | The colour blended over the rect, with corners of a radius; a gradient from the centre colour to the corners' |
| `FILL_BORDER`, `STROKE_ROUNDED_RECT` | The ring between an inside and an outside rect, inner colour to outer (`draw_list_stroke_rect` records one); the ring of a width inside a rounded rect |
| `FILL_SHADOW` | A soft black shadow in a width inside the rect, at an alpha |
| `FILL_ELLIPSE`, `ELLIPSE`, `FILL_TRIANGLE`, `LINE`, `POLYLINE`, `POLYGON` | The shapes, strokes of a width, and a polygon in its style |
| `TEXT` | A layout of the list's table at an origin, its highlights recolouring the glyphs they cover |
| `IMAGE`, `IMAGE_QUAD`, `IMAGE_GRADED` | A texture into a rect, onto a quad, or onto a quad through a `draw_transform`, cropped and sampled |
| `PANORAMA` | An equirectangular texture as the sphere its camera sees |
| `CLIP_PUSH`, `CLIP_POP`; `LAYER_PUSH`, `LAYER_POP` | A rect that clips what follows to its pop; what lies between, drawn apart and composited ([layers](#layers)) |
| `BAR_SHADOW`, `BAR_FACE` | A raised bar's shadow - glass on a GPU, soft in software - and its face; `draw_list_bars` records the shadows of bars at least two rows tall, then every face |

## The rasteriser

`draw_raster(frame, scratch, stats)` replays a list into the frame's `target`: BGRA8, blended with its straight alpha,
or BGRX8, treated as opaque, its fourth byte written 255. No pixel outside the `damage` is written.

1. On the calling thread, each text the damage reaches is resolved into the atlas and placed as glyph quads; in a list
   with layers, whose transforms the damage does not bound, every text is. A glyph the atlas cannot fit in this frame is
   left out and counted in `draw_stats.glyphs_left_out`; platform then begins the atlas's next frame at once and, where
   that retires a generation, draws the layer's damage again. A glyph it will never hold - past its largest glyph side,
   colour with no colour pages, or one the host fails - is remembered, drawn as nothing and not asked for again while
   the atlas keeps it. A text is first held to the damage by its pens and lines, grown by twice its tallest line, so one
   clear of the damage is not resolved; a text near it is culled glyph by glyph once its glyphs are resident.
2. Each layer's content is a group of commands, rendered innermost first into a buffer of the scratch over the part the
   frame needs; the frame is the last group.
3. A group's rows are cut into bands, each replaying the commands whose reach meets it. The bands are tasks of the
   frame's `dispatch`, each worker on its own arena of `workers`, when the dispatch is wider than one, there are at
   least two arenas, the group covers at least `shared_pixels` (512 by 512 when zero) and there is more than one band;
   else they run in order on the calling thread, from the first arena or the scratch. With fewer arenas than the
   dispatch is wide, the bands are spread over as many lanes as there are arenas, each lane a task taking every
   lanes-th band on its own arena. `band_rows` sets a band's height; zero takes about a megabyte of the target on one
   worker, and about four bands a worker, of 16 rows or more, when spread. The commands are binned by the bands they
   reach, a bin covering more bands where there are more than 4096, so a band looks at its bin's commands alone;
   `draw_stats.commands_scanned` counts what the bands looked at.

A pixel's value depends only on the commands that reach it, in order, so a frame is the same pixels on any dispatch, in
any order of its tasks, with any band height and on any kernel level. The scratch and each worker's arena are restored
before the call returns and keep their chunks. While a frame runs, each growable arena's chunks are counted; one whose
frame outgrew the room its mark left reserves, once the frame is given back, a region the whole frame fits in
(`dd_arena_reserve`, an eighth over), so the next frame like it takes nothing from the allocator. A refused reservation
fails nothing.

### The kernels

The bands spend their time in sixteen row kernels - blends, filters, the NV12 and P010 rows, an interpolation, the
blends of a colour, an image and filtered pixels over a translucent canvas, as `draw_blend_over` works them, and the
tone map's cube - a table, `draw_kernels`, in `src/draw/kernels.h`. `draw_kernels_select` takes the best set the build
has that the frame's `cpu` bits allow - AVX2, then SSE2, then NEON, else the plain set - and zero bits select plain.
The bits are `DRAW_CPU_SSE2`, `_AVX2` and `_NEON`, from sys's CPU features; a `kernels` level forces one set, falling
back to plain where it is missing. Work outside a frame - `draw_tone_map_apply` and `draw_surface_tone_map` - takes
`draw_kernels_baseline`, the set every processor of the build has: SSE2 on x64, NEON on arm64. The tone map steps 4
pixels in every set, AVX2's being SSE2's, since each pixel gathers its own corners of the cube.

- **Every SIMD set is held bit for bit to the plain set**, `kernels_plain.c`, its twin. Each lane does the plain set's
  arithmetic - a blend takes each channel in 64ths of a level and rounds once; a filter or colour conversion takes
  each pixel through the same float operations wherever it lies in its row - and a remainder shorter than a step is
  the plain set's (the SSE2 set's under AVX2). `draw.kernels` holds every set to it, and `draw.raster`'s
  `kernels_do_not_change_a_pixel` whole frames. The blends over a translucent canvas work each lane in floats, in the
  order `draw_blend_over` does, and the plain one is held to it pixel by pixel.
- **No multiply and add fuse**: `cmake/draw.cmake` and `cmake/draw_tests.cmake` build with `-ffp-contract=off` on GCC
  and Clang, so a product and the sum it joins round apart in every set, as MSVC's `/fp:precise` keeps them.
- **Each SIMD set is a fenced file** ([c.md](../../dd/docs/c.md#the-operating-system-and-fenced-files)) in
  `src/draw/kernels/`, built for its processor alone, with a file of null getters in its place elsewhere:

| Set | File | A step | Built |
|---|---|---|---|
| plain | `kernels_plain.c` | a pixel | always, beside `kernels.c`, which selects |
| SSE2 | `kernels_sse2.c` | 4 pixels | on x64, its baseline; `kernels_no_x64.c` elsewhere |
| AVX2 | `kernels_avx2.c` | 8 pixels | on x64, alone with `/arch:AVX2` or `-mavx2`, and run where the processor has AVX2 |
| NEON | `kernels_neon.c` | 4 pixels, 8 for the YUV rows | on arm64, its baseline; `kernels_no_neon.c` elsewhere |

## Layers

What lies between a `LAYER_PUSH` and its pop is drawn as a group of its own, transparent to start, then composited
into what lies beneath at the layer's opacity times each pixel's alpha, so the group fades as one; opacity is held to 0
to 1, and a NaN is 0. The transform scales the content about the origin, then moves it. An upright one lands on whole
pixels, the edges of its bounds rounding to the nearest, halves up, and copies them whole where it does not scale; a
scaled group is resampled by the layer's sampler. A scale that is not positive and finite draws nothing, as does a
layer none of whose pixels the frame needs. A clip outside a layer clips its composite; one inside clips its content.
`draw_layers_plan` gives a backend each layer's placement as the rasteriser places it.

A picture on a quad that is not an upright rectangle is sampled pixel by pixel through its inverse map, each row walked
only across the columns the quad can reach there; on a translucent canvas each run of samples is blended by the
kernels.

## Surfaces and textures

A surface is laid out by `draw_surface_layout`, its rows padded to 16 bytes, in memory the caller owns;
`draw_surface_make` lays a `dd_image_slice` over it. A surface holds BGRX8, BGRA8, RGBX16, RGBA16 or GRAY8 pixels, and
never the planar NV12 or P010, which a texture may be. The operations read one picture and write another the caller
passes, sized for the result; those that need working memory take a scratch arena and give it back.

`draw_textures_set_frame` borrows a frame and takes one reference on success. The table releases that reference
when the frame is replaced or removed, including when the table is cleared or destroyed.
Use `draw_textures_info` for dimensions or existence. `draw_textures_get` requests CPU pixels and can cause
a readback for a [device picture](platform.md).

`draw_textures` is an instance of a fixed number of slots. A texture is a copy of the caller's pixels, one allocation
from the allocator the table's configuration names, planar chroma rows after the luma, or the caller's pixels borrowed
until it is removed; a table with no allocator only borrows. A ref is a slot and the generation it held, so a removed
or cleared texture's ref names nothing. A borrowed texture's pixels are read only while a frame that names it draws, on
the table's thread; the caller keeps them unchanged until `draw_textures_remove`, `_clear` or `_destroy` returns, or,
for pixels a replacement supersedes, until `draw_textures_replace` or `_replace_rect` returns. `draw_textures_replace` puts a video's next frame in place and raises the
texture's version, so a backend that keeps an upload sends it again. In software a planar texture is converted once a
frame into packed pixels in the scratch, in bands of rows over the frame's `dispatch`: each band interpolates its
chroma rows once, as floats, and the NV12 or P010 row kernel converts them with the luma; `draw_yuv_params_of` gives its matrix, range and siting to a shader. A
panorama's reduced levels are made once and kept with its texture, from the table's allocator, given back when the
texture is removed or replaced; a table with no allocator makes them in each frame's scratch.

## Text

The seam is `draw_text_host` ([the host tables](design.md#the-host-tables)): functions over a `ctx` that open faces and
give their metrics, lay a request out, list a text's break opportunities, rasterise a glyph, name installed and generic
families and register an icon font, writing every answer into storage the caller passes. Its calls come from one thread
at a time, and none may throw.

The cache (`text.h`) is an instance in one block whose budget - fonts, entries and arena bytes per generation, the most
glyphs and lines a layout holds - is fixed when it is made. It keeps measured and laid-out text in two generations and
copies each layout it builds into the caller's arena, so a layout depends on nothing the cache may drop. The atlas
(`atlas.h`) is an instance with two generations, one page each per format: in the caller's block its pages are held
whole at their largest side, and from an allocator each is a block of the side it has reached, moved as it doubles. The
older generation is retired whole by `draw_atlas_frame_begin` when the newer fills. A generation that filled in the
frame it began, with that frame's glyphs left out, is held for a number of frames that doubles each time it happens
again (to 64), rather than retired and refilled every frame; until a generation has room, a glyph of the older one is
drawn from where it lies.

| Engine | Where | Particular to it |
|---|---|---|
| DirectWrite | Windows: `src/draw/win/text_dwrite.cpp`, the one C++ adapter, which catches every exception at its edge | A monospaced face whose `i`, `M`, `W` and `0` advance alike is set at the size where each advances a whole pixel, so a run stays on its grid; `exact_size` keeps the size asked |
| Pango, FreeType, fontconfig | Linux: `src/draw/pango/text_pango.c` | Lines placed as the Windows engine places them: centred in their box, trimmed at its trailing edge, nothing ellipsised |
| CoreText | macOS: `src/draw/coretext/text_coretext.c` | CoreFoundation names the families |
| The test engine | any: `src/draw/text_test_host.c` | Fixed advances, breaks at spaces and a fixed raster; `Test Sans` and `Test Mono`, a fallback face from U+3000 up, no icon font |

On Linux an embedded icon family belongs to the text host that registers it. Ordinary family lookup and shaping
keep the process's Fontconfig rules and fonts. When a span names a registered icon family, Pango tries that font
first and uses the ordinary font set for glyphs it lacks. A failed registration leaves the host's previous fonts
and the text cache unchanged.

## Memory and results

The shapes are [memory.md](../../dd/docs/memory.md)'s.

| What | Where it lives |
|---|---|
| A draw list; a text layout | The arena passed to `draw_list_begin`; to `draw_text_layout_build` or `_build_runs` |
| A frame's working storage | The scratch passed to `draw_raster`, and the `workers` arenas ([arenas](../../dd/docs/memory.md#arenas-scratch)) |
| The texture table, the text cache, the atlas, a panorama source | [One block](../../dd/docs/memory.md#instances-one-block) each, from `_create` or in the caller's block through `_init`, sized when made; each texture copy, and each page of an atlas from `_create`, one allocation of its own |
| A system text engine | One block from the allocator `draw_*_host_create` is given; the system's own objects are the system's |

`draw_surface_make`, `draw_text_glyph_quads` and the host's calls answer `DD_TOO_SMALL`, writing nothing, when the
caller's storage is short, and the caller grows it and asks again. `draw_raster` answers `DD_INVALID_ARGUMENT` for a
frame with no list, a target not BGRA8 or BGRX8, or text with no atlas, and `DD_NO_MEMORY` for a list whose recording
failed or when an arena refuses, the damage then part drawn. `draw_text_resolve` answers `DD_LIMIT` for a glyph the
atlas cannot fit. The system engines answer `DD_UNSUPPORTED` where the system's text cannot start.

## Threads

draw makes no thread; the rules are [threads.md](../../dd/docs/threads.md#the-rules)'s, and where a window's frame runs
is [design.md](design.md#threads)'s.

- **`draw_raster` returns when every band has run**, each on its worker's own arena, and nothing they borrow is in use
  once it returns.
- **The atlas is written on one thread**: `draw_atlas_resolve`, which `draw_text_resolve` calls in a frame's first
  pass, the rasteriser's on the calling thread. `draw_atlas_find` and `draw_text_glyph_quads` only read, so any thread
  may call them while no resolve runs.

## Tests

The suites are C on the dd runner ([testing.md](../../dd/docs/testing.md#the-runner)), in `tests/draw/`, registered by
`cmake/draw_tests.cmake` with the CTest labels `libdesktop-draw` and `headless`.

| Program | CTest test | Runs |
|---|---|---|
| `libdesktop_draw_tests` | `libdesktop-draw` | `"draw.*"`, linking `libdesktop::draw` alone |
| `libdesktop_draw_tests` | `libdesktop-draw-golden` | `"golden.*" --data tests/data`: [the goldens](#the-goldens) |
| `libdesktop_draw_text_native_tests` | `libdesktop-draw-text-native` | `draw.text_native`, linking `libdesktop::draw_native` |

| Suite | Holds |
|---|---|
| `draw.kernels` | every SIMD set to the plain set bit for bit: each count from 0 to 67, at four misalignments, in nine trials from fixed seeds; a set the build or processor lacks skips |
| `draw.surface`, `draw.grade`, `draw.canvas` | the operations and the primitives by hand |
| `draw.list`, `draw.textures` | what each command records, spans, nesting and its limits; the table's copies, borrows, replacements and generations |
| `draw.raster` | the same pixels on dispatches 1, 2, 3 and 8 wide, in any band order and height; damage, text, images, layers, bad frames, a steady frame allocating nothing |
| `draw.text`, `draw.bench` | the text layer on the test engine and the atlas; the benchmark's scenes as a smoke test |
| `draw.text_native` | the system engine by what any system's fonts must do, and a teardown that gives back all it took |
| `golden.draw.kernels`, `.surface`, `.grade`, `.canvas`, `.raster` | the same inputs held to the goldens |

```powershell
.\build\debug\libdesktop_draw_tests.exe "draw.raster.*"
.\build\debug\libdesktop_draw_tests.exe "golden.*" --data tests\data --out <an existing folder>
.\build\debug\libdesktop_draw_text_native_tests.exe
```

On Linux, `libdesktop-draw-text-native` runs with LeakSanitizer's suppressions in `tests/draw/text_lsan.supp`, for the
process-wide state fontconfig and Pango never release.

### The goldens

The golden suites hold draw to `tests/data/golden/draw/`: what an earlier implementation drew of the same inputs - the
same generators, seeds and calls - kept as a fixed reference
([a test that can fail](../../dd/docs/testing.md#a-test-that-can-fail)).

| File | Holds |
|---|---|
| `kernels.digest` | `plain.<kernel>`, `opaque.sse2.<kernel>` and `opaque.avx2.<kernel>` for the twelve the earlier implementation had, `to_alpha` and `make_solid` |
| `surface.digest`, `surface/*.bgra` | `scale_dimensions` and `calc_scale_down_factor`; premultiplied, converted, reduced, resized and tone-mapped pictures |
| `grade.digest`, `grade/*.bgra` | the identity's tone curve and transform, each setting's transform, darkened and lightened colours; graded pictures |
| `grade-ucrt.digest`, `grade-glibc.digest` | each setting's tone curve and graded pixels, which pass through the C library's `tanh`, `exp`, `exp2` and `atan2`: the Universal C Runtime's, and glibc's |
| `canvas.digest` | each primitive's canvas, `test-<case>-<n>`, and each polygon outline, `geometry.outline<n>` |
| `raster/*.bgra` | each scene and primitive drawn from a list |

A picture is `DRG1`, its width, height and `dd_pixel_format` as four bytes each, little-endian, then its rows packed,
named by the slug of its label. A digest file has a line a case: its name and 16 hex digits of 64-bit FNV-1a, a
picture's taken over its width, height, format and rows. A test reads `golden/draw/<area>/<slug>.bgra` or
`golden/draw/<file>` through `dd_test_fixture` from the `--data` folder, and fails without it. A picture that differs
fails, and `draw_test_expect_golden` writes what draw drew to the `--out` folder as `<area>-<slug>.bgra`.
`draw_test_libm_digest()`, in `tests/draw/draw_test_libm_<backend>.c`, names the C library's file; macOS has none, so
those cases skip.

## Where this lives

- **Headers**: `include/libdesktop/draw.h` and `include/libdesktop/draw/`.
- **The list and its replay**: `src/draw/list.c`, `raster.c` (`draw_raster`, `draw_layers_plan`), and the primitives a
  band paints, `canvas.c` and `canvas.h`, with polygons in `polygon.c`.
- **The kernels**: `src/draw/kernels.h` and `src/draw/kernels/`.
- **Pictures**: `surface.c`, `color.c`, `grade.c`, `textures.c`, `yuv.c` and `panorama.c` in `src/draw/`.
- **Text**: `src/draw/text.c`, `text_atlas.c` and `text_test_host.c`; the engines in `src/draw/win/`, `pango/` and
  `coretext/`.
- **Build and tests**: `cmake/draw.cmake`, `cmake/draw_tests.cmake`, `tests/draw/`, `tests/data/golden/draw/`.
