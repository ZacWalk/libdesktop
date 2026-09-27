# text

text is the text and data no window needs, in C17 under the prefix `txt_`: UTF-8 and UTF-16, case, comparison, wildcards
and fuzzy matching, dates, Base64, JSON, numbers and strings, source code, highlighting, Markdown, the text buffer and
table layout. It stands on base alone ([the layers](design.md#the-layers)): it makes no system call, reads no clock and
no locale, and allocates only through the allocator or arena its caller passes. Its target is `libdesktop-text`, alias
`libdesktop::text`, and `libdesktop/text.h` includes every header.

## The headers

| Header | Holds |
|---|---|
| `utf.h` | UTF-8 and UTF-16: stepping through text by code point, counting and truncating, validating, and converting between the two forms. Decoding is strict: each well-formed sequence is its code point, and each byte that starts none (an overlong form, a surrogate, a value past U+10FFFF, a stray or truncated sequence) is U+FFFD and one byte long. A position inside a sequence snaps to its start (`txt_utf8_floor`) |
| `case.h` | The simple case mapping of a code point, by the Unicode table on every host, and the lower- and upper-case forms of a text |
| `compare.h` | The case-insensitive comparison, the natural order (runs of digits compare by value, ties broken by the bytes) and its sort key, and the case-insensitive FNV-1a hash |
| `wildcard.h` | Wildcard matching, normalisation for comparison, case-insensitive search, and a selector's text (its root, wildcard and recursion) |
| `fuzzy.h` | Fuzzy matching of a typed query against a label and a description, with the positions and spans it matched |
| `date.h` | Dates as 100-nanosecond intervals since 1601: calendar conversion, the arithmetic, validity, the readers of the EXIF, XML and free-form forms, and the XMP form |
| `base64.h` | Base64 encoding and decoding, measured and written into slices |
| `json.h` | JSON read from untrusted text: a streamed reader that answers a token a call, and a parser that keeps a tree as one packed block |
| `json_write.h` | Writing JSON into the caller's storage, with the escapes and number forms of RapidJSON's writer |
| `number.h` | Numbers as text and from text, rounding, sizes rounded for display, and CRC-32C |
| `strings.h` | Trimming, prefixes and suffixes, splitting, joining, replacing, quoting, hexadecimal, counts, durations, month names, URLs in text, and percent-encoding |
| `lex.h` | The tokens of source text in every language the library knows, and the language a file's extension or name gives |
| `syntax.h` | The highlighter: a line into styled runs, and the cookie the next line starts from |
| `markdown.h` | A source line analysed for display and inline Markdown spans |
| `buffer.h` | The text buffer: a document's lines, caret and selection, movement, grouped undo and redo, and the log of what edits changed |
| `measure.h` | The measuring host the layouts take widths from ([the host tables](design.md#the-host-tables)) |
| `table.h` | Cell splitting for pipe rows and CSV lines, and measured text fitting with ellipsis |

## The lexer

`txt_lexer` reads source text into tokens. The highlighter reads a line at a time, from the state the line before it
left; a symbol parser reads a whole file. Both see the same tokens, so a comment, a string or a regular expression is
the same thing to each. A lexer allocates nothing.

- **Languages.** C, C++, Rust, C#, TypeScript, JavaScript with JSX, Python, PowerShell, Go, JSON, CMake, TOML, YAML,
  XML, HTML with its scripts and styles, CSS, shell and SQL. A `.h` file is read as C++. Plain text and Markdown have
  no lexer.
- **Tokens** are offsets into the text and never cross a line: a comment of three lines is three tokens, `continued` on
  the second and the third.
- **State.** What a line hands the next is 64 bits, which holds a string with code inside it, such as a template
  literal's `${...}`, to a fixed depth: 4 levels in C# and shell, 5 in Python, 7 in JavaScript and TypeScript, 8 in
  PowerShell. Code nested deeper than that is coloured wrongly until the outermost string ends.
- **Where it reads less than the language.** A DOCTYPE's internal subset, a script of another `type` in HTML, and a
  nested SCSS selector that looks like a property.

## Memory and results

text keeps to its row of [the memory table](design.md#memory), in the shapes of [memory.md](../../dd/docs/memory.md):

- **Text into the caller's slice.** A call that makes text takes `(..., dd_slice_u8 out, size_t* len)`: an `out` too
  short answers `DD_TOO_SMALL`, writes nothing, and `*len` is the length it needs, so an empty `out` measures. The
  `txt_str_*` builders and `txt_natural_key` build in one pass instead of measuring first, so their callbacks run once:
  after `DD_TOO_SMALL` the bytes of `out` they wrote are cleared to zeros. The case forms, the `txt_str_*` builders, `txt_date_to_xmp`, `txt_json_token_text`,
  and the buffer's `txt_buffer_text`, `txt_buffer_copy` and `txt_buffer_document` are of this shape.
- **Lists into the caller's slice.** `txt_str_split`, `txt_str_url_ranges`, `txt_fuzzy_score`'s positions and
  `txt_fuzzy_to_spans` answer `DD_TOO_SMALL`, writing nothing, with `*count` the number needed. Markdown spans and a
  row's cells need the room their line's length sets (`txt_md_spans_for_line`; the length plus one), else
  `DD_TOO_SMALL`. `txt_highlight_line` writes the runs that fit, and `txt_blocks_for_line` always suffices.
- **Streamed.** `txt_json_reader` is a cursor the caller owns, a token a call, allocating nothing; the JSON writer
  writes into the caller's storage as the document is built.
- **Packed.** `txt_json_parse` lays its result out as one [packed
  block](../../dd/docs/memory.md#packed-blocks), checked when read back by `TXT_JSON_MAGIC`.
- **An instance.** A `txt_buffer` is [one block](../../dd/docs/memory.md#instances-one-block) of `txt_buffer_size`
  bytes, the caller's (`txt_buffer_init`, `_fini`) or an allocator's (`txt_buffer_create`, `_destroy`). Its document
  grows through its `txt_buffer_config`'s allocator in a few large pieces - the line index and bytes in one block, an
  undo arena compacted by copying - never per line or per edit. Each line's bytes are contiguous, because
  `txt_buffer_line` answers a `dd_string`: an edit copies the line to the end of the block, except that the line
  already there grows and shrinks in place, so typing into one long line copies it once rather than at every
  keystroke. Undo and redo reserve what their steps append, not each step's window. `undo_limit` caps the history in
  bytes: the oldest groups are dropped past it, never the newest; 0 keeps everything. `txt_buffer_mark_saved`
  records the saved undo position. Undo and redo only return to clean on that branch. `txt_buffer_events` answers the
  edits' log as a `txt_event_list` (`p`, `len`, `overflow`).
- **Scratch.** A call that drafts - such as fuzzy scoring's matrix - takes a `dd_arena*`
  and restores it before it returns. A prepared query (`txt_fuzzy_query_size`) lives in storage the caller passes, sized
  by the function beside it.

text starts no thread and keeps no state between calls. A buffer is used by one thread at a time, a parsed JSON tree
may be read from any number, and a measuring host is called on the thread that holds its layout.

## Conventions

- Text is `dd_string`: UTF-8 bytes with a length, never a terminator.
- Malformed input is a status, never a trap: `DD_INVALID_ARGUMENT`, with the detail in the caller's `dd_error` where one
  is passed. `DD_LIMIT` marks a fixed bound the input passed, such as JSON nesting; `DD_NO_MEMORY` an allocator that
  refused. A broken invariant, such as a position past the end of a text that the caller computed, is `LD_CHECK`.
- The words month names and booleans are written with are a `txt_words` the caller passes; `txt_words_english()` is
  the English set. Paths, files, string interning and printing are not text's: they are the system's, global or
  variadic.

## Behaviour worth knowing

- **Case mapping.** `txt_to_lower` and `txt_to_upper` answer alike on every host: ASCII by rule, the Basic
  Multilingual Plane by the Unicode 18.0.0 simple mappings, and anything above U+FFFF unchanged. A sort or a search
  that folds case therefore orders and matches the same names on Windows, Linux and macOS.
- **Natural order.** `txt_natural_cmp` compares runs of digits by value and the rest case-insensitively, then breaks
  a tie by the bytes, so only equal texts compare equal and a sort is stable across runs. `txt_natural_key` writes a
  byte string whose `memcmp` order is that order, for sorting many names by comparing keys made once.
- **JSON reading.** The reader accepts and refuses what RapidJSON's reader does with its default flags, and says why
  in the same words at the same offset (`<message> at offset <n>`): malformed text is `DD_INVALID_ARGUMENT`, and nesting
  deeper than `TXT_JSON_MAX_DEPTH` (512) is `DD_LIMIT`. Once a reader has failed, every read answers the failure.
- **JSON trees.** A parsed tree's accessors take any of its values or `TXT_JSON_NONE`, and answer an empty string, 0,
  false or `TXT_JSON_NONE` for a value of another kind, since the document decides the kinds: `{"name": 5}` from an
  agent reads as an empty name, never a trap. `txt_json_get_string` and `txt_json_get_bool` also say whether the kind
  was the one asked for. The draft is sized by a first read of the document, and an object of eight members or more
  carries an index of its keys, so `txt_json_find` is a binary search.
- **JSON writing.** The writer writes the bytes RapidJSON's Writer does and never grows its storage. Its document
  finishes with `DD_LIMIT` past `TXT_JSON_WRITER_MAX_DEPTH` (128) levels, else `DD_INVALID_ARGUMENT` for raw JSON
  holding a NUL, else `DD_TOO_SMALL` for storage too short, with `txt_json_writer_length` the bytes it needs. A call
  out of order, such as a key outside an object, is a bug and stops the program.
- **Wildcards.** `*` matches any run of code points and `?` one, in `txt_wildcard_icmp`, `txt_is_wildcard` and a
  selector's pattern alike. There is no escape: a backslash is a Windows path's separator and matches itself.
- **Dates.** Zero is no date. A count of 2^63 intervals or more is the zero date on every system, as Windows reads it,
  and calendar fields name the years 1601 to 30827. A field outside its range, however large or negative, names no
  date; nothing wraps. Text that holds no date is not an error: a reader answers false. The XML reader keeps the clock
  time as written and reports the time zone beside it, minutes east of UTC or `TXT_DATE_NO_ZONE`.
- **Markdown images.** An image shows as its description, and a link or an image's title is left out.
- **Numbers.** `txt_parse_int64` and `txt_parse_uint64` read an integer only when it is the whole text, and say when
  it is not; `txt_to_int`, `txt_to_int64` and `txt_to_uint` are lenient, never fail, and answer 0 for text with no
  number. `txt_to_double` reads leniently, accumulating its digits as doubles and scaling by repeated
  multiplication, so its answer is not always the nearest double; `txt_number_parse_double` is correctly rounded.

## Tests

`libdesktop_text_tests` (CTest `libdesktop-text`, labels `libdesktop-text` and `headless`) links `libdesktop::text`
alone, which proves the layer stands on base by itself. Its suites are named for the headers they cover, `text.utf` to
`text.table` (`text.case` covers `compare.h` too), and the buffer, fuzzy, JSON and strings suites refuse
each allocation in turn ([`dd_test_refuse_each`](../../dd/docs/testing.md#allocation)).

The corpora too large to write by hand are [goldens](../../dd/docs/testing.md#a-test-that-can-fail), recorded from an
earlier implementation, in `tests/data/golden/`: `text_*.txt`, `text_case.txt` (the mappings every host answers),
and in `text_syntax/` the sources the highlighter and the lexer read. A test finds them under the folder
`--data` names, which CTest gives as `tests/data`. The date, fuzzy and UTF corpora are kept as digests (`*.digest`):
the suite makes each corpus again and holds every hundred records of a section to their FNV-1a 64 hash, and when one
differs and `--out` names a folder, it writes the corpus's records there as `<name>.txt` to compare. The answers on
malformed text changed when the decoder became strict; `tools/text/ref_text.py`, a reference written apart from
`src/text`, answers those records of the comparison, strings, table and wildcard goldens, and agrees with the earlier
implementation on the well-formed ones.

Run one suite from the repository with `.\build\debug\libdesktop_text_tests.exe --data tests\data "text.json.*"`.
`libdesktop-text-bench`, under the same labels, runs the buffer's and the highlighter's benchmark small, with
`--smoke`; without it, the program prints its timings.

## Where this lives

- `include/libdesktop/text.h` and `include/libdesktop/text/`; `src/text/`, a `txt_<header>.c` per header but
  `measure.h`, with `txt_internal.h` (the two-pass build of a bounded result), `txt_case_table.c` (made by
  `tools/text/gen_case_table.py`), and `txt_json_dtoa.c`.
- `cmake/text.cmake`; `cmake/text_tests.cmake`, `tests/text/` (`text_bench.c` is the benchmark) and
  `tests/data/golden/text_*`.
