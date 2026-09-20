# text

text is the text and data no window needs, in C17 under the prefix `txt_`: UTF-8 and UTF-16, case, comparison,
wildcards and fuzzy matching, dates, Base64, JSON, numbers and strings, highlighting, Markdown, the text buffer, wrapped
lines and table layout. It stands on base alone ([the layers](design.md#the-layers)): it makes no system call, reads no
clock and no locale, and allocates only through the allocator or arena its caller passes. Its target is
`libdesktop-text`, alias `libdesktop::text`, and `libdesktop/text.h` includes every header.

## The headers

| Header | Holds |
|---|---|
| `utf.h` | UTF-8 and UTF-16: stepping through text by code point, counting and truncating, validating, and converting between the two forms. Malformed text has fixed rules: a stray byte decodes as `?`, a truncated sequence as 0, a lone surrogate as U+FFFD |
| `case.h` | The simple case mapping of a code point, as the host's C runtime maps it, and the lower- and upper-case forms of a text |
| `compare.h` | The case-insensitive comparison, the natural order (runs of digits compare by value), and the case-insensitive FNV-1a hash |
| `wildcard.h` | Wildcard matching, normalisation for comparison, case-insensitive search, and a selector's text (its root, wildcard and recursion) |
| `fuzzy.h` | Fuzzy matching of a typed query against a label and a description, with the positions and spans it matched |
| `date.h` | Dates as 100-nanosecond intervals since 1601: calendar conversion, the arithmetic, validity, the readers of the EXIF, XML and free-form forms, and the XMP form |
| `base64.h` | Base64 encoding and decoding, measured and written into slices |
| `json.h` | JSON read from untrusted text: a streamed reader that answers a token a call, and a parser that keeps a tree as one packed block |
| `json_write.h` | Writing JSON into the caller's storage, with the escapes and number forms of RapidJSON's writer |
| `number.h` | Numbers as text and from text, rounding, sizes rounded for display, and CRC-32C |
| `strings.h` | Trimming, prefixes and suffixes, splitting, joining, replacing, quoting, hexadecimal, counts, durations, month names, URLs in text, and percent-encoding |
| `syntax.h` | The highlighters: a line into styled runs, the cookie the next line starts from, and the language a file extension names |
| `markdown.h` | A source line analysed for display, a document parsed into a packed result, escaping, and HTML mail reduced to Markdown |
| `buffer.h` | The text buffer: a document's lines, caret and selection, movement, grouped undo and redo, and the log of what edits changed |
| `measure.h` | The measuring host the layouts take widths from ([the host tables](design.md#the-host-tables)) |
| `lines.h` | Wrapped lines: a paragraph shaped and wrapped to a width, and the lookups a caret and a click need |
| `table.h` | Table layout: column widths and the drag that changes them, the cells of a pipe row or a CSV line, alignment, fitting and word breaks |

## Memory and results

text keeps to its row of [the memory table](design.md#memory), in the shapes of [memory.md](../../dd/docs/memory.md):

- **Text into the caller's slice.** A call that makes text takes `(..., dd_slice_u8 out, size_t* len)`: an `out` too
  short answers `DD_TOO_SMALL`, writes nothing, and `*len` is the length it needs, so an empty `out` measures. The case
  forms, the `txt_str_*` builders, `txt_date_to_xmp`, `txt_json_token_text`, `txt_md_escape`, `txt_html_to_markdown`
  and the buffer's `txt_buffer_text`, `txt_buffer_copy` and `txt_buffer_document` are of this shape.
- **Lists into the caller's slice.** `txt_str_split`, `txt_str_url_ranges`, `txt_fuzzy_score`'s positions and
  `txt_fuzzy_to_spans` answer `DD_TOO_SMALL`, writing nothing, with `*count` the number needed. Markdown spans and a
  row's cells need the room their line's length sets (`txt_md_spans_for_line`; the length plus one), else
  `DD_TOO_SMALL`. `txt_highlight_line` writes the runs that fit, and `txt_blocks_for_line` always suffices.
- **Streamed.** `txt_json_reader` is a cursor the caller owns, a token a call, allocating nothing; the JSON writer
  writes into the caller's storage as the document is built.
- **Packed.** `txt_json_parse` and `txt_md_parse` lay their result out as one [packed
  block](../../dd/docs/memory.md#packed-blocks), checked when read back by `TXT_JSON_MAGIC` and `TXT_MD_MAGIC`.
- **An instance.** A `txt_buffer` is [one block](../../dd/docs/memory.md#instances-one-block) of `txt_buffer_size`
  bytes, the caller's (`txt_buffer_init`, `_fini`) or an allocator's (`txt_buffer_create`, `_destroy`). Its document
  grows through its `txt_buffer_config`'s allocator in a few large pieces - the line index and bytes in one block, an
  undo arena compacted by copying - never per line or per edit. `txt_buffer_events` answers the edits' log as a
  `txt_event_list` (`p`, `len`, `overflow`).
- **Scratch.** A call that drafts - fuzzy scoring's matrix, a Markdown parse, the HTML reducer - takes a `dd_arena*`
  and restores it before it returns. A prepared query (`txt_fuzzy_query_size`) and a table's columns
  (`txt_columns_bytes`, `txt_table_bytes`) live in storage the caller passes, sized by the function beside them.

text starts no thread and keeps no state between calls. A buffer is used by one thread at a time, a parsed Markdown
document may be read from any number, and a measuring host is called on the thread that holds its layout.

## Conventions

- Text is `dd_string`: UTF-8 bytes with a length, never a terminator.
- Malformed input is a status, never a trap: `DD_INVALID_ARGUMENT`, with the detail in the caller's `dd_error` where one
  is passed. `DD_LIMIT` marks a fixed bound the input passed, such as JSON nesting; `DD_NO_MEMORY` an allocator that
  refused. A broken invariant, such as a position past the end of a text that the caller computed, is `LD_CHECK`.
- The words month names and booleans are written with are a `txt_words` the caller passes; `txt_words_english()` is
  the English set. Paths, files, string interning and printing are not text's: they are the system's, global or
  variadic.

## Behaviour worth knowing

- **Case mapping.** `txt_to_lower` and `txt_to_upper` answer as the host's C runtime does: ASCII by rule, the Basic
  Multilingual Plane by the Unicode 18.0.0 simple mappings less the code points the runtime keeps unchanged, and
  anything above U+FFFF unchanged. A fenced data file per host lists the kept code points: 212 lower-case and 229
  upper-case on Windows (the UCRT), among them the Cherokee, Georgian Mtavruli and Turkish pairs, and 12 and 12 on
  Linux (glibc 2.39, Unicode 15.1). macOS lists none, and the Unicode table answers alone.
- **JSON reading.** The reader accepts and refuses what RapidJSON's reader does with its default flags, and says why
  in the same words at the same offset (`<message> at offset <n>`): malformed text is `DD_INVALID_ARGUMENT`, and nesting
  deeper than `TXT_JSON_MAX_DEPTH` (512) is `DD_LIMIT`. Once a reader has failed, every read answers the failure.
- **JSON writing.** The writer writes the bytes RapidJSON's Writer does and never grows its storage. Its document
  finishes with `DD_LIMIT` past `TXT_JSON_WRITER_MAX_DEPTH` (128) levels, else `DD_INVALID_ARGUMENT` for raw JSON
  holding a NUL, else `DD_TOO_SMALL` for storage too short, with `txt_json_writer_length` the bytes it needs. A call
  out of order, such as a key outside an object, is a bug and stops the program.
- **Dates.** Zero is no date. A count of 2^63 intervals or more is the zero date on every system, as Windows reads it,
  and calendar fields name the years 1601 to 30827. Text that holds no date is not an error: a reader answers false.
- **Numbers.** `txt_to_double` reads leniently, accumulating its digits as doubles and scaling by repeated
  multiplication, so its answer is not always the nearest double; `txt_number_parse_double` is correctly rounded.

## Tests

`libdesktop_text_tests` (CTest `libdesktop-text`, labels `libdesktop-text` and `headless`) links `libdesktop::text`
alone, which proves the layer stands on base by itself. Its suites are named for the headers they cover, `text.utf` to
`text.lines` (`text.case` covers `compare.h` too), and the buffer, fuzzy, JSON, Markdown and strings suites refuse
each allocation in turn ([`dd_test_refuse_each`](../../dd/docs/testing.md#allocation)).

The corpora too large to write by hand are [goldens](../../dd/docs/testing.md#a-test-that-can-fail), recorded from an
earlier implementation, in `tests/data/golden/`: `text_*.txt`, `text_case_<backend>.txt` for the host the test runs on,
and in `text_syntax/` the sources the highlighters and the Markdown model read. A test finds them under the folder
`--data` names, which CTest gives as `tests/data`. The date, fuzzy and UTF corpora are kept as digests (`*.digest`):
the suite makes each corpus again and holds every hundred records of a section to their FNV-1a 64 hash, and when one
differs and `--out` names a folder, it writes the corpus's records there as `<name>.txt` to compare.

Run one suite from the repository with `.\build\debug\libdesktop_text_tests.exe --data tests\data "text.json.*"`.
`libdesktop-text-bench`, under the same labels, runs the buffer's and the highlighter's benchmark small, with
`--smoke`; without it, the program prints its timings.

## Where this lives

- `include/libdesktop/text.h` and `include/libdesktop/text/`; `src/text/`, a `txt_<header>.c` per header but
  `measure.h`, with `txt_internal.h` (the two-pass build of a bounded result), `txt_case_table.c` (made by
  `tools/text/gen_case_table.py`), the kept code points in `txt_case_kept_<backend>.c`, and `txt_json_dtoa.c`.
- `cmake/text.cmake`; `cmake/text_tests.cmake`, `tests/text/` (`text_case_host_<backend>.c` names the host's case
  golden, `text_bench.c` is the benchmark) and `tests/data/golden/text_*`.
