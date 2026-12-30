# Architecture

`wsap_vtcore` does not depend on a renderer, PTY, font system, or window library. Public headers under `include/wsap_vtcore/` define the entire external interface, while headers under `src/` remain internal.

## Source map

Paths are relative to `src/`; each source directory lists its own build inputs.

| File | Responsibility |
|---|---|
| `internal.h` | Internal header combining subsystem interfaces |
| `term/term.c` | Modes, cursor options, focus events, host reports, and scrollback limits |
| `term/state.c` | Combined grapheme, history, and mode compilation unit |
| `core.c`, `core.h` | Shared write primitives |
| `screen.c`, `screen.h` | Screen ring, editing, resize, and reflow |
| `marks.c`, `marks.h` | Prompt and output marks (OSC 133) and history records |
| `rect.c`, `rect.h` | Rectangle edits (DECFRA, DECERA, DECCRA) and column shifts |
| `hist/hist.c`, `hist/hist.h` | Logical-line storage and page arena |
| `hist/view.c`, `hist/view.h` | Viewport anchors and history lookup |
| `snapshot.c` | Copied views, row keys, and scroll movement |
| `selection.c` | Selection, coordinate mapping, and UTF-8 export |
| `gstore.c`, `gstore.h` | Per-terminal grapheme storage |
| `text/grapheme.c` | Grapheme boundaries and packed width and break properties |
| `text/text.c` | Byte decoding and control dispatch |
| `text/run.c`, `text/run.h` | SIMD UTF-8 text runs |
| `text/charset.c`, `text/charset.h` | ISO 2022 character sets: designations, shifts, and maps |
| `csi/fast.c` | Common CSI fast paths |
| `csi/csi.h` | CSI parser state and structures |
| `input.c` | Key, mouse, and paste encoding |
| `escape.c` | ESC, CSI, DCS, and OSC state machine |
| `isa.c` | CPU feature detection and SIMD level selection |
| `scan.c` | Printable span scanning |
| `palette.c`, `palette.h` | Palette queries and color space conversions |
| `pen.h` | Graphic attributes |
| `style.c`, `style.h` | Style table mapping style IDs to cell hyperlinks and underline colors |
| `osc/dispatch.c` | OSC dispatch and palette queries |
| `osc/link.c` | OSC 8 hyperlinks |
| `osc/clipboard.c` | OSC 52 clipboard requests |
| `osc/misc.c` | Titles, title stack, paths, and notifications |
| `osc/shell.c` | OSC 133 marks, OSC 9;4 progress, OSC 9;9, and OSC 1337 |

Regenerate `src/text/grapheme_data.inc` with `python3 tools/generate_graphemes.py path/to/GraphemeBreakProperty.txt path/to/DerivedCoreProperties.txt src/text/grapheme_data.inc` using the same Unicode release as the width tables.

## Write core

Text parsing and control sequences share write primitives in `core.c` for printing, line feeds, scroll margins, and cursor movement. Fast paths preserve identical visible behavior to the scalar base path (runtime target rules in [src/simd.h](../src/simd.h)).

The `translate` bit is set whenever GL designates a non-ASCII character set or a single shift is pending. Print fast paths test only this bit and fall back to the base path when set so characters map through the designated set. Character set mutations must go through functions in `text/charset.h` or invoke `wsap_vtcore_charset_sync()`.

Writes of 1 KiB or larger containing complete printable ASCII lines enter a bulk line stream accepting LF in newline mode and CRLF in other modes, producing identical screen and history state in both modes. The stream flushes scrolled-off rows to history in one batch while visible rows reference a shared copy of the input text; row accessors materialize cell attributes on demand via `screen_get_row()`.

## Screen and history

The screen is a circular ring of rows; rows scrolling off the top move into the logical-line history store as UTF-8 text and delta-encoded attribute runs. The alternate screen does not store scrollback history.

Each cell stores 16 bits of flags and a 16-bit `pad` field (`cell.h`) encoding blink, conceal, DECSCA protection flags, and a style ID. The style table maps nonzero style IDs to an OSC 8 hyperlink and an underline color; style ID `0` represents plain text without links or custom underline colors, avoiding table lookups. History runs, text rows, and reflow copy `pad` unchanged. When the style table fills, a sweep pass reclaims unused IDs; if every ID stays referenced, `wsap_vtcore_hist_drop_styles()` strips links and underline colors from the oldest closed history lines to free about 1,024 entries, increments the terminal serial so snapshots refresh affected rows, and sweeps again while preserving text, colors, and other attributes. Styles with distinct underline colors can share one URI, freed when the last referencing style releases it; the sweep caches IDs used by immutable history parts and scans only changing ends and both screens.

A viewport anchor stores a logical line index and unwrapped cell offset so terminal output keeps the anchor fixed to the same logical text and resize maps the cell offset to the matching row segment at the new width. History eviction clamps the anchor inside retained bounds; when a line exceeds the history byte budget, eviction trims prefix bytes and adjusts the anchor's cell offset accordingly.

Relative scrolling traverses lines from the viewport anchor, whereas absolute scrolling indexes wrapped row counts with a circular Fenwick tree built lazily on the first history query during snapshot capture rather than on the write path. Width changes recompute exact row counts for lines with wide glyphs or clusters, deriving counts directly from stored cell and glyph counts when unambiguous and scanning the encoded line otherwise. Fixed-width frames reuse cached row counts without scanning any line. The history API, scrollback total, and accessibility node length share these exact row counts, wrapping any wide glyph that cannot fit in the remaining columns onto a new row.

## Snapshot publication

`struct wsap_vtcore_snapshot` owns copied cells, colors, selection spans, and grapheme clusters without borrowing memory from the terminal instance. Multiple threads can read a snapshot concurrently; updating or freeing a snapshot requires exclusive access, and separate snapshot instances isolate independent readers.

Row keys enable incremental presentation by detecting row changes (a zero key indicates non-reusable content), and scroll metadata reports vertical row shifts for pixel blitting and selective repaints. `wsap_vtcore` supplies text attributes and graphemes without shaping or rasterizing glyphs and never skips shaping state or alters layout under write load.

Snapshot capture acquires the terminal writer lock to query internal history state; snapshot getters read copied data without locking. Pointer lifetimes and allocation-failure contracts are defined in the [API guide](api.md).
