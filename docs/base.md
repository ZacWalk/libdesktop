# base

base is libdesktop's bottom layer, in C17 under the prefix `ld_`: what every layer, and every application on
libdesktop, uses beside [dd.h](../../dd/docs/dd-h.md) - the trap behind `LD_CHECK`, checked accessors of dd.h's views
and slices, text built into the caller's storage, and points, sizes and rectangles. It stands on dd.h alone
([the layers](design.md#the-layers)) and links nothing: `libdesktop-base`, alias `libdesktop::base`.
`libdesktop/base.h` includes `dd.h` and base's three headers.

## Checks

base is libdesktop's public [library base](../../dd/docs/c.md#a-librarys-base): `LD_CHECK` calls `ld_trap` on a broken
invariant - a bug, never malformed input, which is a `dd_status` - and the trap prints `ld: check failed:` with the
condition, the file and the line to standard error, then aborts. First it tells the one hook that `ld_trap_set_hook`
sets (null clears it), on the thread that trapped, so the hook must not trap, allocate or take a lock, and is set before
the threads that may trap start. Its one user is sys's crash reporter, which sets it while it is installed so that the
report names what broke ([crash capture](sys.md#crash-capture)).

## Views and text

`base/view.h` holds checked accessors of dd.h's views and slices for the element types the layers use - `u8`, `u16`,
`u32`, `i32`, `f32` and `dd_string`. A view is made, cut and indexed (`_make`, `_sub`, `_from`, `_at`); a slice is made,
cut, viewed, copied into and filled (`_make`, `_sub`, `_view`, `_copy`, `_fill`); `ld_string_make` and `ld_string_sub`
do the same for text. Each traps on an index or a length out of range, and on a view that claims elements through a null
pointer (`{NULL, n}`).

`ld_string_buf` builds text in the caller's storage (`ld_string_buf_make`, `_add`, `_add_u64`, `_text`): the text is
always followed by a zero byte, what does not fit is cut, and `truncated` says so.

## Geometry

`base/geometry.h` holds points, sizes and rectangles, and their operations:

- **Integers hold edges.** `ld_rect {left, top, right, bottom}`, in `int32_t`: its width is `right - left`, it is empty
  when `left >= right` or `top >= bottom`, and it contains a point on any of its edges. It offsets, inflates,
  intersects, unions, and tests containment and overlap, with `ld_point` and `ld_size`.
- **Floats hold an origin and an extent.** `ld_rectf {x, y, width, height}`, its right edge `x + width`: it contains a
  point on its left and top edges but not on its right and bottom ones. It offsets, inflates, intersects, and tests
  containment of a point or a rectangle and overlap, with `ld_pointf` and `ld_sizef`; there is no float union.
  `ld_rectf_is_empty` counts an extent within `FLT_EPSILON` of zero as empty; `ld_sizef_is_empty` is exact.

## Memory

base allocates nothing and keeps no state but the hook. Everything but the trap and its hook is `static inline` in the
public headers, which compile as C and as C++ under the [public headers](../../dd/docs/c.md#public-headers) rules.

## Tests

`libdesktop_base_tests` (CTest `libdesktop-base`, labels `libdesktop-base` and `headless`) links base alone, which
proves that base and dd.h stand alone as C17; its suites cover dd.h's inline definitions as libdesktop uses them, and
base's own:

| Suite | Covers |
| --- | --- |
| `base.values` | checked sizes, literals in tables, status names, errors cut at a character, readers and writers |
| `base.views` | typed and byte views and slices, views of an object's bytes, and `ld_string_buf` |
| `base.arena` | fixed and growable arenas, marks, sticky refusals, growth in place, work in order without a dispatch |
| `base.pack` | a result packed into the caller's buffer, too small or allocated; a copy read back only when whole |
| `base.files` | files in memory over a view, a fixed buffer or an arena; pictures' layouts and orientations |
| `base.geometry` | the integer rectangles with their edges included, the float ones with their far edges excluded |

Run one suite with `.\build\debug\libdesktop_base_tests.exe "base.views.*"`, or the layer's tests with
`ctest --preset debug -L libdesktop-base`. That label also holds `dd-h`, which fails when `include/dd.h` or
`tests/dd_test.h` differs from the `dd` checkout beside the repository, and `alloc-sites`, which finds no allocation in
`src` or `include` outside sys's heap (`src/sys/heap.c`). `libdesktop-headers` compiles each public header alone as C
and as C++.

## Where this lives

- `include/dd.h`, the workspace's copy; `include/libdesktop/base.h`, with `base/check.h`, `base/view.h` and
  `base/geometry.h`.
- `src/base/ld_base.c`: `ld_trap` and `ld_trap_set_hook`.
- `cmake/base.cmake`; `cmake/base_tests.cmake` and `tests/base/`; `cmake/dd-h.cmake`.
