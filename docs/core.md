# libdesktop::core

The vocabulary the other three libraries and their applications are written
in. It opens no window and touches no file, so a model, a parser or a codec
adapter can link it alone, and its suite runs wherever a C++23 compiler does.

## Using it

Link `libdesktop::core` and include `libdesktop/core.h`: the compiler dialect,
the standard library the code is written against, and the core headers in
dependency order. `core/base64.h`, `core/cpu_features.h`, `core/fuzzy.h`,
`core/mcp.h` and `core/simd.h` are included where
used. Each of the four namespaces has `std::literals` in it.
`libdesktop/version.h`, which the build writes from the version
`CMakeLists.txt`'s `project()` gives, is on the same include path.

RapidJSON, header-only, is fetched at the pin in `cmake/dd-dependencies.json`;
a consumer carrying the same revision points `FETCHCONTENT_SOURCE_DIR_RAPIDJSON`
at its copy, so a program holds one. On Linux core links threads. MSVC consumers
are compiled with `/utf-8`.

## Headers

Each header's comments are its reference.

| Header | What it holds |
|---|---|
| **Foundation** | |
| `core.h` | The umbrella |
| `version.h` | The version built: `LIBDESKTOP_VERSION_MAJOR`, `LIBDESKTOP_VERSION_MINOR` and `LIBDESKTOP_VERSION_PATCH`, numbers the preprocessor compares, and `LIBDESKTOP_VERSION_STRING` |
| `core/dialect.h` | What differs between MSVC and GCC or Clang, wrapped in neutral `core::` helpers (`aligned_alloc`, `aligned_realloc`, `aligned_free`, `local_time`, `to_lower_wide`, `to_upper_wide`) alongside SAL annotations compiled away on GCC/Clang |
| `core/util.h` | The application's name and ID, the log, `blob`, `cspan`, `file_size`, `scope_exit`, `no_copy`, `cancel_token`, translatable `text_t`, clocks and performance timers |
| `core/primitives.h` | Locks (`mutex`, `shared_lock`, `exclusive_lock`, `try_exclusive_lock`), `thread_event`, tick counts, UTC time, secure random bytes and the CPU feature flags |
| `core/cpu_features.h` | Run-time SSE2 and AVX2 queries |
| **Text and data** | |
| `core/strings.h` | UTF-8, UTF-16 and UTF-32 conversion, code-point stepping and truncation, case folding, comparison, natural ordering, wildcards, splitting, trimming, number formatting, and interned strings (`cached`) |
| `core/base64.h` | Base64 encoding and decoding |
| `core/fuzzy.h` | Fuzzy matching of typed terms against names, as a quick open ranks files: scores, and the runs of bytes that matched |
| `core/json.h` | RapidJSON documents, `core::json::parse` returning `core::expected<json_doc, std::string>`, and readers that check a value's type before taking it |
| `core/json_writer.h` | `core::json::writer`, which builds a JSON value as it goes; not in `core.h` |
| `core/mcp.h` | A Model Context Protocol server: the tools an application offers an agent, their schemas, calls and results |
| **Paths, dates and collections** | |
| `core/path.h` | `file_path` and `folder_path`, their comparison and hashing, and `is_server` |
| `core/selector.h` | `item_selector`: files chosen by path pattern, with or without subfolders |
| `core/date.h` | `date_t`, a point in time, and `day_t`, a calendar date and time of day |
| `core/map.h` | Hash maps and sets keyed by paths and by case-folded text |
| **Geometry and pixels** | |
| `core/geometry.h` | Points, sizes, rectangles, affine transforms and quads, in integers and doubles |
| `core/pixels.h` | Colours (`color32`, `color`), pixel formats, orientation, colour space and chroma siting, `surface` and its `surface_view`, views of another library's shape (`view_as`, `view_of`, `packed_view`), blending, resizing and tone mapping |
| `core/simd.h` | CRC-32C through the SSE4.2 or ARM CRC instructions, with a portable fallback |

## The application's name

The application calls `core::set_app_name(name)` before anything else: the
platform names its log, settings, app-data folder, temporary files and locks
from it ([platform.md](platform.md#names-made-from-the-applications-name)).
`core::app_file_stem()`, the name in lower case, is those files' stem.

`core::set_app_id(id)` gives the desktop another name for the application, in
the reverse-DNS form a Flatpak and an AppStream component carry
(`org.example.MyApp`): Linux's window manager groups the application's windows
by it, and its launcher's file name, less `.desktop`, must be the same.
`core::app_id()` answers it: `core::app_file_stem()` until one is set, and again
after an empty one is set; renaming the application leaves a set ID alone. Like
the name, the ID is set once at startup, and what is returned is valid until it
is next set. The Windows backend does not read it.

`core::log(context, message)` writes a line through the sink the platform
installs at startup (`platform::start_log`); with no sink the line goes nowhere,
and a Debug build also sends it to the debugger. `core::log_once` keeps a
message repeated for every item of a batch to one line. `core::trace` is for the
debugger alone and does nothing in Release. `core::set_log_observer` is told each
line as it is written, beside the sink - what an agent session keeps for its
client to read; it must be quick and must not log.

## Serving an agent

`core::mcp::server` serves an application's tools to an agent over the Model
Context Protocol: newline-delimited JSON-RPC, a line in and a message out, over
a transport the caller supplies. On Windows, Linux and macOS `platform::run`
serves it on stdin and stdout ([platform.md](platform.md#the-application)). It
speaks both
revisions in use - 2026-07-28, whose requests carry their revision and the
client's capabilities in `_meta` and which `server/discover` describes, and the
`initialize` handshake of the three before it - and offers tools only.

A `core::mcp::tool` has a name, a description for the model, JSON Schemas for
its input and output, hints - read-only, destructive, idempotent, reaching the
network - and a handler. The handler runs on whatever thread the server is
connected to post to - the UI thread, from `platform::run` - and must not block.
It holds the `core::mcp::call`, which carries the arguments, hears cancellation,
reports progress, and is finished once, from any thread, with a text or image
result and, where the tool has structure, the same as JSON. Arguments are first
checked against the input schema - types, properties, required, enumerations,
bounds, `anyOf` and `oneOf` - and one the schema refuses is answered as the
tool's error, which the model can correct. A message over 4 MiB, more than 32
calls at once, a malformed request, or an unknown method or tool is a protocol
error. A cancelled call, and every call running when the input closes, is
answered with nothing. `core::json::writer` (`core/json_writer.h`) builds a
structured result, and `structured_result` pairs it with its text.

The host an application serves its tools through - the switches, what a session
may do, its jobs and the tools any window answers - is ui's
([mcp.md](mcp.md)).

## Text

Text is UTF-8 everywhere; UTF-16 appears only where an OS asks for it, and the
conversions are core's. A conversion never fails: an invalid sequence or a lone
surrogate becomes U+FFFD, while a surrogate pair encoded as two UTF-8 sequences
is kept as the character it pairs to. The code-point helpers (`utf8_next`,
`utf8_prev`, `utf8_truncate`, `utf8_codepoint_count`) step whole code points, so
a cut never lands inside one.

`icmp` and the other case-insensitive comparisons fold case beyond ASCII;
natural ordering compares runs of digits by value. `core::cached` is an interned
string: a 32-bit handle into an arena reserved once, so a record never moves and
equal handles are equal text.

`core::fuzzy` matches what was typed against names as a quick open does. A query
splits into terms at spaces, and every term's characters must appear in a
candidate in order; a match scores more at the start of a word, on a camelCase
hump, after a path separator, and for each character that runs on from the one
before. `score_item` scores a name and its folder together, the name first: a
term matched in the name, best at its start, outranks one found only across the
folder, so `app` ranks `src/app.cpp` over `src/myapp.cpp` and both over
`app/index.h`, and `libdesktop readme` finds the README in `libdesktop`. Case
folds by `core::to_lower`, character by character, so `ärger` matches `Ärger`;
an ASCII term over ASCII text is checked byte by byte before scoring. The bytes
that matched come back as runs (`span`s) for a list to highlight, asked for only
for the candidates shown. A `scratch` holds the buffers one thread reuses across
candidates, so ranking thousands allocates once.

## Paths

`file_path` and `folder_path` are UTF-8, typed so a file cannot be passed where
a folder is meant, and built from interned components. Either separator is
accepted; the preferred one is written. Whether two spellings differing only in
case are one path is the file system's rule, fixed at compile time:
case-insensitive on Windows and macOS, case-sensitive on Linux. Case-folded
comparison
stays right on both for file types, tags and other vocabulary, but not for a
container keyed by path: key it with the path types' own comparison and hash, as
the maps in `core/map.h` do. Turning a path into the form an OS call takes is
[platform's](platform.md#files-and-settings).

Text from outside the program - settings, a command line, what someone typed -
may name no path, another system's or a relative one. A path made from it, or
from parts, answers so through `is_valid()` rather than stopping the program,
and so does an `item_selector` rooted in it; `folder_path::parse` and
`file_path::parse` answer the path the text names, or none, for a boundary that
turns such text away.

## Dates

`date_t` counts 100-nanosecond intervals since 1601-01-01 UTC, Windows' FILETIME
unit, on every platform, so stored dates mean the same everywhere. A calendar
date out of range is no date on either backend, rather than rolled into another
day: the year must be 1601 to 30827, the day one the month has and the time of
day before 24:00:00; a month or day of 0 reads as 1. Local time and formatting
ask the OS, so they are platform's (`platform::utc_to_local`,
`platform::format_date`), as are the `std::formatter`s for `date_t` and
`file_size`.

## Colours and pixels

A planar surface view carries its YCbCr matrix, range and chroma siting when
copied into another surface. Converting to the sibling codec's or detector's
BT.601 view refuses other matrices; luma-only callers can pass the luma plane.

Two packings meet in every drawing:

- `core::color32` keeps red in the low byte: memory order R, G, B, A.
  `core::rgba(r, g, b, a)` builds one, alpha 255 unless given;
  `core::rgb(r, g, b)` leaves alpha at 0, which draws nothing once it becomes a
  `core::color`, the same colour as four floats.
- A `core::surface` holds rows top first, B, G, R, A in memory: a pixel read as
  a `uint32_t` is 0xAARRGGBB. Its alpha is straight, not premultiplied.

Writing a `color32` into a surface, or reading one out, swaps red and blue
unless it goes through `core::bgr` or `core::abgr`. A pixel of a `bgra8` surface
with alpha 0 is invisible once the surface is drawn as a texture.

`core::pixel_format` names how pixels lie in memory - `bgrx8`, `bgra8`, `nv12`,
`p010`, `rgbx16`, `rgba16` and `none` - numbered as libfiles and libmug number
their pixel formats, so a format crosses between the three with a cast. A wide
surface, `rgbx16` or `rgba16`, holds four 16-bit channels, red first, the fourth
65535 or straight alpha: Direct3D's R16G16B16A16, as which a texture uploads it.
`get_pixel` and `set_pixel` convert to and from a packed pixel's B, G, R, A;
`to_8_bit` rounds a wide surface to a byte a channel, and `to_16_bit` widens a
packed one exactly.

An NV12 or P010 surface is planar: luma rows, then a row of interleaved chroma
for every two of them. It has no pixel to address, so `get_pixel`, `set_pixel`,
`clear`, `draw` and `swap_rb` leave it alone, and `pixel_difference` compares
each plane as stored. Its `chroma_siting` says where each chroma sample lies
among the luma it covers - with the left column, as MPEG-2, H.264 and HEVC site
4:2:0, centred as JPEG does, or as a stream states - so whatever converts it
reads the chroma there.

`surface::view()` hands a surface's memory to a reader that does not know
`core::surface` - a codec, a face detector - as a `surface_view`, which borrows
it: its rows and their stride, its size, format and orientation, and for NV12 or
P010 the chroma plane after the luma rows and whether the colour space codes
video's limited range. Its members are, in order and by name, those of the
`image_view` libfiles and libmug share, their formats and orientations numbered
alike, so `core::view_as<View>(view)` makes one of theirs - `libfiles::image_view`
for an encoder, `libmug::image_view` for the detector - and
`core::view_of(theirs)` makes one of theirs a `surface_view`, without core naming
either library. A format the other does not read keeps its number, which that
library refuses as not `valid()`.

The other way, `surface::assign(view)` copies a picture another holds into a
surface allocated to its size and format: rows libfiles decoded, a codec's
frame, or packed 32-bit pixels described by `core::packed_view` - an emulator's
frame, a chart's raster. It refuses, leaving the surface as it was, a view with
no pixels, rows shorter than the picture, a planar picture of odd size, a format
no surface holds, or the surface's own pixels.

`blend_constant_bgra` and `interpolate_bgra` run scalar, SSE2 or AVX2, chosen at
run time; the AVX2 code is compiled in a translation unit of its own, with
`/arch:AVX2` or `-mavx2`, and entered only after `core::has_avx2()`.
`area_downscale` reduces a packed, wide or NV12 surface by averaging areas,
`bilinear_resize` enlarges, `surface::transform` turns and mirrors, and
`tone_map_lut` shows an HDR picture as SDR with the same arithmetic on the CPU as
the Direct3D shaders.

## Beneath the headers

No core header includes an OS header. What a process-local primitive needs from
the system - the locks (an SRWLOCK on Windows), thread events, UTC time and its
calendar conversion, secure random bytes, the arena interned strings live in,
debug output and thread names - is implemented in `src/core/win` on Windows, and
on Linux and macOS in `src/core/posix` over the seams `src/core/posix/system.h`
declares: a thread's id and name, random bytes, and memory cleared where the
compiler cannot drop the clearing. `src/core/linux/system.cpp` answers them with
`gettid`, `getrandom`, the two-argument `pthread_setname_np` and
`explicit_bzero`; `src/core/macos/system.cpp` answers them with
`pthread_threadid_np`, `arc4random_buf`, the single-argument
`pthread_setname_np` and `memset_s`. The rest of core is standard C++, the one
clock among it ([Time](platform.md#time)).

## Tests

`libdesktop_core_tests`, in `tests/core/`, under the CTest label
`libdesktop-core`, links core alone. It covers text, paths, dates, k-d tree
queries and the surface operations, every SIMD blend checked against the scalar
one, and the MCP server's handshakes, tool calls, schema checks, progress and
cancellation.

## Known gaps

- A few names are global: `M_PI` (where the C library has none) and `M_PIF`,
  `log_func` and the `core_assert_*` macros.
