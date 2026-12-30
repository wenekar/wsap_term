# VT core audit, December 21, 2026

Audit of [wsap_vtcore](../subprojects/term/README.md) in `wsap_term` at commit `2ba7bad`. Independent probes measured parsing, snapshots, keyboard and mouse encoding, history, and heap allocation through the public API. Application call sites establish when each operation reaches the frame or input path. Timings exclude rendering, the window event loop, and display presentation.

[Hyperlinks](#hyperlink-throughput) · [Memory](#memory-and-reflow) · [Latency](#latency) · [Throughput](#write-and-snapshot-throughput) · [Conformance](#protocol-and-text-conformance) · [Verification](#verification-and-reproduction)

## Implementation follow-up

Sections after this summary record the `2ba7bad` baseline. Follow-up changes kept the public limit of 8,191 live link and underline color pairs (new links can still lose attributes while every ID is in use), while style reclamation sweeps unused styles without repacking the full URI table.

| Core workload | Baseline | Follow-up |
|---|---:|---:|
| Unique links through record 8,704, last 512 records, median | 48.08 ms | 127 µs |
| Unique links through record 12,800 with eviction, last 512 records, median | 24.38 ms | 285 µs |
| First resize of a 4 MiB open line from 120 × 40 to 121 × 40, median | 23.71 ms | 27.35 µs |
| Requested live heap after that resize | 199.46 MiB | 5.58 MiB |
| First snapshot after resizing 10,000 Japanese lines, median | 9.11 ms | 38.72 µs |
| Requested live heap after reducing 1,000,000 lines to 10,000 | 109.57 MiB | 2.54 MiB |
| Conservative Unicode snapshot cases | 192 of 220 | 220 of 220 |
| Positive-width Unicode snapshot cases | 258 of 335 | 335 of 335 |

Paired probes measured each change on the audit host. The hyperlink comparison isolated style reclamation, and the resize probe retained the compressed history prefix while verifying row counts. Requested heap excludes allocator overhead, and an allocator can keep freed pages resident. Snapshot timings exclude the compositor and display.

The boundary function matched all 1,355 internal boundaries across 853 [Unicode 18 test vectors](https://www.unicode.org/Public/18.0.0/ucd/auxiliary/GraphemeBreakTest.txt). The two snapshot subsets exclude inputs whose terminal interpretation obscures boundaries. Regression tests cover split UTF-8, right-margin accents, wide word selection, mode restoration, SGR replay, alternate screens, and indexed and direct terminfo entries. Default `TERM` changed to `xterm-wsap-256color`, exported with a private `TERMINFO` directory.

## Priorities

| # | Observed behavior | Recommended change | Regression check |
|---|---|---|---|
| 1 | Replaying 9,000 hyperlinked file names took 81.6 ms at the default history limit, and recent names lost their links | Track reclaimable styles instead of rescanning history and repacking the URI table per file | Verify old, new, and reused URLs before saturation, during eviction, and after clearing history |
| 2 | A one-column resize with a 4 MiB line crossing the history boundary left 199.5 MiB of live heap allocations | Preserve compressed prefixes and bound temporary reflow storage | Compare an open line against the same line fully in history; test width and height changes, text, cursor, and allocation failures |
| 3 | After a width change, the first snapshot of 10,000 wrapped Japanese lines took 9.11 ms at the median while output waited on the writer lock | Compute exact row counts from metadata where possible and reuse them across queries | Time resize through first snapshot and verify rows at odd and even widths |
| 4 | Origin mode produced negative columns, and the default terminfo entry advertised direct colors that its own sequences could not set | Fix cursor homing and align the installed terminfo entry with the core color parser | Assert reply bytes and printed positions; feed `tput` output into a core instance |
| 5 | Grapheme grouping differed on 28 of 220 selected Unicode cases, and a right-margin accent could attach to the preceding letter | Implement missing boundary rules and track the last printed grapheme at the margin | Compare clusters after whole, bytewise, and resized input under both wrap modes |

Priority order weighs single-event cost, default configuration, and visible impact. Ordinary input provides a baseline: on a warm 120 × 40 terminal, an ASCII echo and snapshot took 0.23 µs at the median and 0.25 µs at p99, while a full 40-row ANSI repaint and snapshot took 3.17 µs and 3.26 µs.

## Hyperlink throughput

The [application default](../src/app/config/config.c#L174) sets history to 10,000 logical lines, whereas the [write benchmark](../subprojects/term/benchmarks/term_write_bench.c#L18) uses 4,096. That difference alters behavior for a file listing containing a unique OSC 8 hyperlink on every line.

GNU `ls` 9.12 generated a single-column listing of 9,000 empty files named `entry-00000` through `entry-08999` with `--hyperlink=always --color=never`. The probe converted LF to CRLF and replayed the 1,134,000 bytes in fixed chunks. Each figure is the median of nine trials; total time sums `wsap_vtcore_feed()` durations, and slowest call is the median of the nine per-trial maxima. File creation, `ls`, transport, and URL lookups ran outside the timer.

| History limit | Feed cap | Total | Slowest call | Oldest retained URL | Last URL |
|---:|---:|---:|---:|---|---|
| 4,096 | 4,095 B | 2.29 ms | 0.142 ms | Correct | Correct |
| 10,000 | 4,095 B | 81.56 ms | 3.25 ms | Correct | Missing |
| 4,096 | 32 KiB | 2.27 ms | 0.194 ms | Correct | Correct |
| 10,000 | 32 KiB | 81.40 ms | 25.48 ms | Correct | Missing |

After ED 3 cleared history, a new URL worked in every trial. A second probe fed groups of 512 fixed-length records (27,648 bytes per group) and verified all 39 nonempty visible rows after each feed. Medians span 11 trials.

| Records processed | History limit | URI pattern | Last feed | Correct visible URLs |
|---:|---:|---|---:|---:|
| 7,680 | 10,000 | Unique | 69.35 µs | 39/39 |
| 8,192 | 10,000 | Unique | 123.74 µs | 38/39 |
| 8,704 | 10,000 | Unique | 48,077.74 µs | 0/39 |
| 8,704 | 4,096 | Unique | 124.73 µs | 39/39 |
| 8,704 | 10,000 | Cycle through 64 | 78.49 µs | 39/39 |

The [URI table](../subprojects/term/docs/security.md#resource-limits) permits 8,192 entries, and each cell references its link through a [13-bit extended style ID](../subprojects/term/src/cell.h#L30); reserving zero leaves 8,191 usable IDs shared with underline colors. On exhaustion, [style allocation](../subprojects/term/src/style.c#L71) walks both screens and [history](../subprojects/term/src/hist/hist.c#L3184) to rebuild the style index. If allocation still fails, `wsap_vtcore_style_update()` clears the active link. The [URI collector](../subprojects/term/src/osc/link.c#L114) can run the style sweep again, compact URI storage, and rebuild its index. On the fixed-length workload, `perf` attributed 66.34% of sampled user cycles to `wsap_vtcore_style_gc` and 24.96% to `links_gc`. Refusal at capacity is documented; repeated full sweeps while saturated caused the delay.

An experimental variant remembered when history alone referenced every usable style while still looking up existing URLs and rechecking after history eviction or mutation. With 4,095-byte feeds, the 9,000-file replay dropped from 82.18 ms to 6.10 ms while returning identical checked URLs (including the missing newest link), and all 43 native unit tests passed.

Longer output exposed the remaining cost. Through record 9,216, a 512-record feed fell from 48.22 ms to 61 µs; once eviction began freeing roughly one old style per new file, the block ending at record 12,800 still took 24.38 ms on the baseline and 24.51 ms on the experiment. A complete fix requires efficient reclamation during eviction alongside cheap failed lookups, verified so recycled IDs never change older visible link targets. The existing [OSC test](../subprojects/term/tests/osc_test.c#L349) overwrites a cell and tests a different lifetime.

## Memory and reflow

A logical line can wrap across many display rows. At commit `2ba7bad`, the [API guide](../subprojects/term/docs/api.md#create-and-free) described the scrollback limit in rows while [eviction](../subprojects/term/src/hist/hist.c#L674) counted logical lines. On an 8 × 2 grid with a limit of 1, 1,024 consecutive ASCII bytes produced 126 history rows, whereas the same printable bytes broken every 8 characters produced 1 history row. Document both the logical-line limit and the separate storage budget. Because `wsap_vtcore_new(NULL)` disables history, embedding benchmarks must set `scrollback` explicitly to match `wsap_term`'s configuration.

### Long lines crossing the viewport

The probe fed a single ASCII line in 16 KiB chunks on a 120 × 40 grid with a 10,000-line history limit, then widened the grid to 121 columns. GNU linker wrappers measured requested live heap bytes; separate unwrapped processes supplied median resize durations and anonymous resident memory from `/proc/self/smaps_rollup` (which includes allocator and probe memory, while reserved capacity can exceed touched pages).

| Printable input and shape | Live heap before → after | Anonymous resident memory before → after | First resize, median |
|---|---:|---:|---:|
| 256 KiB spanning history and screen | 0.74 → 13.08 MiB | 0.63 → 8.84 MiB | 1.40 ms |
| 1 MiB spanning history and screen | 2.24 → 50.96 MiB | 1.41 → 33.85 MiB | 5.70 ms |
| 4 MiB spanning history and screen | 5.24 → 199.46 MiB | 4.51 → 133.76 MiB | 23.70 ms |
| 1 MiB fully in history after 41 CRLF pairs | 2.24 → 2.59 MiB | 1.41 → 1.58 MiB | 0.023 ms |
| 1 MiB split into 112-character hard lines | 2.55 → 2.90 MiB | 1.70 → 1.79 MiB | 0.023 ms |

The [resize path](../subprojects/term/src/screen.c#L1532) decoded the entire history prefix of any line continuing onto the screen and [staged the reflowed rows](../subprojects/term/src/screen.c#L1358), reserving 16 MiB and 32 MiB for those two arrays in the 1 MiB case. Growing height by one row at the original width also [decoded the prefix](../subprojects/term/src/screen.c#L1609), reaching 18.52 MiB live. Setting the history limit to 1 still left 53,433,864 live bytes after the 1 MiB resize; disabling history from startup reduced live bytes to 601,104 because the prefix was already discarded. A second width run at the default limit measured 6.01 ms for the open 1 MiB line versus 0.023 ms once the line moved fully into history, and repeated width changes on the open line took 4.04 ms at p50 and 8.04 ms at p99.

Keep the compressed prefix intact, decode only the span that can cross the viewport boundary, and release oversized scratch buffers after exceptional resizes. Preserve the previous view on allocation failure and verify text, wrap flags, selection, and cursor placement when a two-column glyph straddles the new right edge.

### Storage lifetime

The probe filled history twice, captured a scrolled view, freed the snapshot, disabled history, sent ED 3 and RIS, and captured and freed another snapshot. Although history row count returned to zero, the [history clear path](../subprojects/term/src/hist/hist.c#L3531) and [limit setter](../subprojects/term/src/term/term.c#L177) retained prior allocations for reuse.

| History limit and content per line | Live bytes at creation | After fill | After disable, clear, reset, and refresh |
|---|---:|---:|---:|
| 0, 80 ASCII characters | 236,416 | 236,416 | 236,416 |
| 10,000, 80 ASCII characters | 244,424 | 1,621,676 | 1,621,676 |
| 10,000, 40 wide characters | 244,424 | 2,634,360 | 2,634,360 |
| 10,000, 80 decomposed accents | 244,424 | 4,735,752 | 4,735,752 |
| 10,000, 80 ASCII characters with per-character foreground colors | 244,424 | 6,828,952 | 6,828,952 |
| 1,000,000, 80 ASCII characters | 558,478 | 102,309,730 | 102,309,730 |

The open 1 MiB case retained 53,435,912 live bytes after that cleanup sequence. Every tracked case returned to zero live bytes at destruction, and three independent Heaptrack runs reported zero leaked bytes. Retaining buffers aids steady output, while explicit disable and large limit reductions are appropriate points to release excess pages, descriptors, and oversized reflow buffers; measure refill cost after each policy change.

### Snapshots and text export

| Operation | Measurement | Proposed change |
|---|---|---|
| First 120 × 40 snapshot | Plain grid added 80,144 requested bytes; one `e` with `U+0301` raised the request to 604,432 bytes (both touched ~80 KiB anonymous memory) | Estimate capacity from affected rows while retaining atomic update guarantees |
| First 320 × 100 snapshot | Single accent added 4 MiB of requested capacity over the plain grid | Test sparse clusters and dense repaints separately |
| Read 10,000 ASCII lines individually | 30,000 allocation requests, 3.17 ms | Size the decode buffer to the request and batch contiguous accessibility reads |
| Read the same lines in groups of 64 | 627 requests, 0.66 ms | Preserve existing output and hard line endings |
| Read all 10,000 lines in one call | 11 requests, 0.84 ms, 1,620,000 peak extra bytes for 810,000 output bytes | Preserve export buffer capacity when appending the trailing newline |

The [snapshot allocator](../subprojects/term/src/snapshot.c#L740) budgeted up to 21 words per staged cell for clusters whenever a grapheme had been interned or a history anchor was active. The [history reader](../subprojects/term/src/selection.c#L691) allocated 64 rows of cell storage even for a single row. The [newline append](../subprojects/term/src/selection.c#L866) reconstructed capacity from string length, triggering doubling reallocations. The [accessibility provider](../src/terminal/view.c#L1272) requested logical lines individually. Read timings include result checks and frees after warming the history index and exclude accessibility service overhead.

## Latency

### First frame after a width change

The [shipped resize benchmark](../subprojects/term/benchmarks/term_resize_bench.c#L92) met its 0.5 ms budget across all supplied cases (6 µs median, 61 µs max on a native wide drag with 10,000 history lines), stopping its timer after `wsap_vtcore_resize()`. In `wsap_term`, [geometry commit precedes preparation](../src/app/app.c#L129), and [frame capture](../src/terminal/terminal.c#L442) updates the snapshot while locking the terminal.

A second probe filled a fresh 120 × 40 terminal with the history limit plus 512 CRLF-terminated lines, captured a snapshot, and narrowed the width one column at a time down to 80 (starting each 40-step pass with a fresh terminal), timing resize, first snapshot, and an unchanged repeat snapshot separately in microseconds.

| Content per line | History limit | Samples | Resize p50 | First snapshot p50 | First snapshot p99 | Repeat p50 |
|---|---:|---:|---:|---:|---:|---:|
| 360 ASCII cells | 10,000 | 320 | 2.71 | 43.68 | 47.58 | 0.15 |
| `日本語` × 10, 60 cells | 10,000 | 320 | 4.15 | 62.30 | 70.52 | 0.14 |
| `日本語` × 60, 360 cells | 100 | 320 | 6.51 | 91.50 | 106.69 | 0.15 |
| Same wrapped Japanese text | 2,000 | 320 | 6.80 | 1,761.79 | 1,801.08 | 0.15 |
| Same wrapped Japanese text | 10,000 | 320 | 12.36 | 9,110.65 | 11,909.31 | 0.26 |
| `e` plus `U+0301` × 180 | 10,000 | 160 | 9.71 | 9,833.01 | 12,123.04 | 0.27 |

A [width change](../subprojects/term/src/hist/hist.c#L3303) invalidated the row total, causing the [next capture](../subprojects/term/src/snapshot.c#L631) to prepare every completed line. Lines containing wide glyphs or clusters could trigger an [exact walk](../subprojects/term/src/hist/hist.c#L3323) because a two-column glyph can leave the last column unused. The wide profile attributed 69.01% of sampled user cycles to `narrow_run_avx512` and 24.56% to `wsap_vtcore_hist_line_rows`. Adding two explicit scrollback queries before capture repeated the [uncached estimate](../subprojects/term/src/hist/hist.c#L3386) and raised median resize-through-capture time to 27.37 ms across 160 samples.

In a concurrent test, a second thread slept 1 ms before each 43-byte status update. All 320 feeds starting during a wide-history snapshot and completing afterward exceeded 5.56 ms (median 8.44 ms, p99 8.88 ms), whereas the other 1,281 feeds took 0.20 µs at the median and 1.08 µs at p99. The 5.56 ms threshold matches one 180 Hz frame interval; these timings do not measure missed display frames.

For single-part lines containing only two-column glyphs, each row fits `floor(columns / 2)` glyphs at widths greater than one column. An experimental variant applied that formula, counted one-column glyphs directly, skipped empty narrow scans, and used the lower row bound for mixed lines whenever permitting one unused column per row yielded the same count (retaining the full walk for ambiguous widths). Each cell in the following experiment summarizes four passes (160 samples):

| Content, 10,000 lines | Baseline p50 | Experimental p50 | Experimental p99 |
|---|---:|---:|---:|
| `日本語` × 60 | 8,997 µs | 74 µs | 83 µs |
| Decomposed accents | 9,680 µs | 70 µs | 75 µs |
| `日本語` × 59 plus six ASCII cells | 8,803 µs | 78 µs | 1,527 µs |
| `a界` × 120 | 6,567 µs | 77 µs | 5,807 µs |

Under concurrent status updates, median capture fell from 8.63 ms to 94.54 µs; alternating text still required a full walk at 90 columns. Across three experimental variants, each passed 15 targeted tests and matched 960 row totals, viewport signatures, and 1,440 additional cases per instruction set. Verify multipart lines, one-column grids, tab expansion, reflow, selection, and allocation failures before adopting any row-count shortcut.

### Input during continuous output

The [session worker](../src/session/session.c#L45) splits reads into chunks of at most 32 KiB. The [key path](../src/terminal/input.c#L107) reads input modes and encodes the key, and the [send path](../src/terminal/input.c#L15) reads cursor, selection state, and scrollback offset, acquiring the same lock four times on a live view with no selection. A comparison wrapped those core calls for the Up key in a single public outer lock while checking encoded bytes and state on every sample.

| Source under continuous load | Content | Median feed size | Separate locks, p99 | One outer lock, p99 |
|---|---|---:|---:|---:|
| Linux raw PTY | ANSI | 4,095 B | 9.57 µs | 9.59 µs |
| Linux raw PTY | Decomposed accents | 4,095 B | 43.04 µs | 43.01 µs |
| 64 KiB pipe | ANSI | 32 KiB | 121.97 µs | 60.83 µs |
| 64 KiB pipe | Decomposed accents | 32 KiB | 680.53 µs | 339.01 µs |
| In-memory writer | Decomposed accents | 4 KiB | 179.14 µs | 44.12 µs |
| In-memory writer | Decomposed accents | 32 KiB | 1,400.07 µs | 347.41 µs |

Each case measured 1,500 operations on a separate reader thread. The private PTY and pipe used kernel transfers with synthetic output, while the in-memory writer saturated a parser core. Three additional runs with CPU accounting measured 1.407–1.415 ms p99 with separate locks versus 0.350–0.351 ms batched at 32 KiB; a repeat under variable load reached 29.02 ms p99 as throughput dropped from 88.9 to 40.8 MiB/s. Timings include scheduler delays and cover core calls only, excluding key delivery to the application, input writes, and display latency.

Batch brief core calls where large reads justify it, releasing the lock before UI work, callbacks, or writes. Reuse captured cursor, size, and offset for [IME placement](../src/terminal/draw.c#L40) where viewport semantics match, and verify offscreen cursor behavior. Reducing the global feed limit requires separate throughput evaluation because ASCII bulk paths gain substantially from larger chunks.

### Scrolled views

An unchanged live view takes a fast path. When anchored in history, [row keys and wrap flags](../subprojects/term/src/screen.c#L282) each called a [position lookup](../subprojects/term/src/hist/view.c#L326) starting from the anchor, causing quadratic work in viewport height on single-row lines. `wsap_vtcore_hist_line_rows` (51.74%) and `wsap_vtcore_screen_view_row_keys` (35.55%) dominated sampled cycles.

| Visible rows at 120 columns | Live, unchanged | History, unchanged | History, alternate ±1 row |
|---:|---:|---:|---:|
| 20 | 0.071 µs | 0.919 µs | 1.855 µs |
| 40 | 0.109 µs | 3.089 µs | 5.250 µs |
| 80 | 0.189 µs | 10.884 µs | 16.676 µs |
| 160 | 0.347 µs | 40.305 µs | 57.590 µs |
| 320 | 0.651 µs | 153.620 µs | 212.211 µs |

The native probe used 10,000 short lines at offset 2,000; each value is the median of nine pass averages after warmup, with the moving case including the scroll call. A forward iterator can compute keys, flags, and positions together, though at 40 rows the absolute cost ranks behind the post-resize recount.

## Write and snapshot throughput

The [write workloads](../subprojects/term/benchmarks/term_write_bench.c#L31) replay a warm in-memory buffer and measure bytes consumed by `wsap_vtcore` across repeated ASCII, ordinary UTF-8, mixed glyphs, and colors. The first two rate columns use a native build; the last three use a baseline x86-64 build selecting instruction sets at runtime. All rates are in MiB/s.

| Workload | Native, 4 KiB | Native, 32 KiB | Base, 4 KiB | AVX2, 4 KiB | AVX-512, 4 KiB |
|---|---:|---:|---:|---:|---:|
| ASCII with CRLF | 11,111 | 22,587 | 2,099 | 8,933 | 10,845 |
| CJK with CRLF | 1,530 | 1,600 | 861 | 862 | 1,529 |
| UTF-8 with varied widths and accents (`utf8var`) | 180 | 184 | 168 | 171 | 157 |
| Indexed and RGB foreground (`colors`) | 591 | 601 | 545 | 552 | 544 |
| Combining marks and emoji sequences (`clusters`) | 75.1 | 75.9 | 73.3 | 73.4 | 70.1 |

Ordinary `utf8` reached 706 and 721 MiB/s with 4 KiB and 32 KiB native feeds. Fastest ASCII paths depend heavily on chunk size and SIMD, whereas larger feeds barely shifted cluster throughput. `perf` sampled self cycles on native 32 KiB workloads at 999 Hz in user space (inlining affects attribution).

| Workload | Highest-cost operations | Implication |
|---|---|---|
| ASCII | `scan_ascii_crlf` 48.54%, `wsap_vtcore_hist_push_ascii_lf` 15.69% | Retain the bulk scanner and measure both read sizes when changing batching |
| CJK | `try_text_run` 60.85%, `wsap_vtcore_hist_push_text` 21.53% | Preserve the uniform-width fast path |
| Mixed UTF-8 | `try_text_run` 22.85%, `encode_cells` 18.80%, `wsap_vtcore_hist_text_decode` 10.09% | Measure conversion between text rows and materialized cells when changing the mixed path |
| Clusters | `wsap_vtcore_sc_print_glyph` 21.18%, `emit_decoded` 15.36%, grapheme intern and lookup 11.62% combined | After fixing segmentation, evaluate completing a cluster within a run before interning and rewriting its cell while preserving bytewise equivalence |

The [cluster extension path](../subprojects/term/src/core.c#L204) could rewrite the same cell repeatedly as marks arrived; any delayed materialization must still expose the active cluster at the end of every feed. The [history benchmark](../subprojects/term/benchmarks/hist_bench.c) measured 4.18 ns per bulk ASCII line, 10.49 ns per 55-cell ASCII row, 39.90 ns per 46-cell CJK row, and 298.72 ns per 120-cell row with frequent foreground changes.

The [snapshot benchmark](../subprojects/term/benchmarks/snapshot_bench.c#L107) timed updates after terminal edits (median of seven 5,000-update averages): idle, scroll, scroll with clusters, repaint, and alternating source terminals took 125, 286, 360, 2,155, and 2,557 ns per update.

## Protocol and text conformance

Probes inspected reply bytes, text, widths, styles, and cursor positions through the public API using 1-based coordinates. `ESC` denotes byte `1B`, `CSI` denotes `ESC [`, `DCS` denotes `ESC P`, and `ST` denotes `ESC \`. Spaces separating control names, parameters, and printable characters in reproducers are for readability.

### Cursor, reset, and input

| Case and reproducer | Observed behavior | Expected behavior and proposed change |
|---|---|---|
| Origin mode on 8 × 3 grid: `CSI ?69h CSI 3;6s CSI ?6h CSI 6n CSI ?6n X` | Replies report `CSI 1;-1R` and `CSI ?1;-1;1R`; `X` lands at physical column 1 (explicit `CSI H` reports relative column 1 and physical column 3) | [DECOM](https://vt100.net/dec/ek-vt520-rm.pdf#page=231) homes inside margins; share left/top math between [mode changes](../subprojects/term/src/escape.c#L638) and [reports](../subprojects/term/src/escape.c#L708) and test both printed cell and reply |
| Save, change margins, restore: `CSI ?6h ESC 7 CSI 2;3r ESC 8 CSI 6n X` | Reply reports row 0 and `X` prints outside the active margins | Apply origin bounds when [restoring the cursor](../subprojects/term/src/core.h#L144) so neither replies nor text misplace |
| Screen alignment: `CSI 2;3r CSI ?6h ESC # 8 CSI 6n` | Screen fills with `E`, margins stay 2–3, and reply reports row 0 | [DECALN](https://vt100.net/dec/ek-vt520-rm.pdf#page=171) restores full-page margins; reset margins before [homing](../subprojects/term/src/core.c#L768) |
| Soft reset: `CSI 2;3H ESC 7 CSI !p ESC 8 X` | `X` prints at row 2, column 3 (at home without restore) | [DECSTR](https://vt100.net/dec/ek-vt520-rm.pdf#page=304) resets the saved cursor to home; initialize saved state in the [soft reset path](../subprojects/term/src/escape.c#L436) |
| Line feed/new line mode: `CSI 20h CSI 20$p`, then encode Return and keypad Enter | Mode 20 reports set and incoming LF returns to column 1, while both keys still emit only `0D` | [LNM](https://vt100.net/dec/ek-vt520-rm.pdf#page=340) emits `0D 0A` for both keys; expose ANSI mode 20 in the [mode snapshot](../subprojects/term/src/term/term.c#L43) and [legacy encoder](../subprojects/term/src/input.c#L514), keeping transport `ONLCR` separate and checking struct ABI |
| Legacy X10 mouse: `CSI ?9h` with Ctrl-primary press at column 3, row 2 | Report after `CSI M` is hex `30 23 22` (`20 23 22` without Ctrl) | [X10](https://invisible-island.net/xterm/ctlseqs/ctlseqs.html) omits modifier bits; gate [modifier encoding](../subprojects/term/src/input.c#L641) by mouse mode while preserving Ctrl for mode 1000 |

### Grapheme boundaries and selection

The [API guide](../subprojects/term/docs/api.md#private-modes) specifies mode 2027 as permanent UAX #29 joining (`CSI ?2027$p` returned `CSI ?2027;3$y`), and the core reported Unicode 18.0.0. The audit compared ordered code points in each snapshot cluster (skipping continuation cells) against [Unicode 18 GraphemeBreakTest.txt](https://www.unicode.org/Public/18.0.0/ucd/auxiliary/GraphemeBreakTest.txt), measuring observable cluster boundaries independently of fonts or glyphs.

| Filter or result | Count |
|---|---:|
| Published test rows | 853 |
| Excluded in order using Python Unicode 16 categories | 223 with controls, 66 with unassigned code points, 264 starting outside letter/number/punctuation/symbol categories, and 80 starting with zero-width Hangul Jamo |
| Conservative subset | 192 matched, 28 differed out of 220 |
| Differing source rows by boundary context | 4 Hangul GB6, 23 Indic linker GB9c, 1 over-join after ZWJ |
| Independent C probe using the core positive-width filter | 77 differences out of 335 (including the same 28) |
| Whole input versus bytewise input across three instruction sets | Zero differences in either subset |

These subsets omit cases where terminal controls or standalone marks complicate observation; the counts cover selected test vectors (including repeated examples) and do not estimate user-text error rates. [Unicode boundary rules](https://www.unicode.org/reports/tr29/tr29-49.html#Grapheme_Cluster_Boundary_Rules) govern grouping rather than terminal cell widths.

| Example | Snapshot or selection result | Proposed change |
|---|---|---|
| `U+0915 U+094D U+0937` (क्ष) | Two clusters, isolating the final consonant | Add GB9c linker and consonant context to the [joining logic](../subprojects/term/src/text/run.h#L48) |
| `U+1100 U+1100` | Two clusters | Apply Hangul syllable rules including GB6 |
| `a U+200D U+1F600` | Single cluster | Check the GB11 extended pictographic prefix before joining across ZWJ |
| `A U+0600 U+0661` | `U+0600` attaches to `A` | Apply GB9b prepend joining to the following digit |
| `CSI ?7l` then `1234567e` and `U+0301` on an 8-column grid | Accent attaches to `7` (attaches to `e` with autowrap on) | Preserve the last printed position at a nonwrapping right edge instead of relying on pending wrap in [previous-cell lookup](../subprojects/term/src/core.c#L177) |
| Word selection in `ab中cd` | Column 3 selects `ab中` and column 4 selects `中` despite occupying the same character | Normalize to the lead cell and advance by glyph width in the [word scan](../subprojects/term/src/selection.c#L409) |

### Color, rendition, and alternate screens

| Case | Evidence | Proposed change |
|---|---|---|
| Installed terminfo | At commit `2ba7bad`, the [PTY plan](../src/pty/plan.c) selected `wsap_term-256color` (later `xterm-wsap-256color`), whose [entry](../assets/terminfo/wsap_term.terminfo) advertised `RGB` and 16,777,216 colors; `tput setaf 16711680` emitted `CSI 38;5;16711680m`, ignored by the [palette parser](../subprojects/term/src/pen.h#L95) (index 196 worked, and `wsap_term-direct` set red and green correctly) | Advertise 256 indexed colors for `xterm-wsap-256color`, retain direct color in `wsap_term-direct`, and test both entries alongside [XTGETTCAP replies](../subprojects/term/src/escape.c#L105) per the [ncurses RGB contract](https://invisible-island.net/ncurses/man/user_caps.5.html) |
| SGR state replay | Setting bold, italic, underline, and three RGB colors, querying `DCS $qm ST`, resetting with `CSI m`, and replaying left the next character unstyled because the [serializer](../subprojects/term/src/escape.c#L30) emitted 19 fields while the [parser](../subprojects/term/src/csi/csi.h#L8) counted colon subparameters against its 16-field cap | Accept every SGR report the core emits by updating the parameter cap, subparameter bitmap, and [pen decoding](../subprojects/term/src/pen.h#L113) together ([DECRPSS](https://vt100.net/dec/ek-vt520-rm.pdf#page=256)) |
| Alternate-screen retention | `CSI ?47h ALT CSI ?47l CSI ?47h` lost the marker because [mode dispatch](../subprojects/term/src/escape.c#L647) routed 47, 1047, and 1049 to the same [clear-on-entry path](../subprojects/term/src/screen.c#L1087) | Match [xterm buffer transitions](https://github.com/ThomasDickey/xterm-snapshots/blob/master/charproc.c#L7359-L7401) ([ctlseqs](https://invisible-island.net/xterm/ctlseqs/ctlseqs.html)): mode 47 preserves the buffer, 1047 clears on exit, and 1049 saves the cursor and clears on entry |

## Verification and reproduction

| Check | Result and scope |
|---|---|
| Audit host | Linux 7.3.9 x86-64, AMD Ryzen 7 9700X, GCC 16.2.1, Clang 23.1.7, Meson 1.12.1, Zig 0.17.1 |
| Standalone release | 65/65 Meson tests passed (model, allocation-failure, amalgamation, packaging, Kitty integration, and portability); Zig compiled and linked Linux arm64, macOS x86-64 and arm64, and Windows x86-64 GNU targets (not executed) |
| Native instruction target | 43/43 unit tests passed with `-Darch_flag=-march=native` (matching the [parent project](../meson.build#L57) local default, which sets an AVX-512 floor on the audit host); forced base and AVX2 measurements used the portable build |
| Clang instrumentation | 62/62 unit tests passed under ASan and UBSan (LTO and Kitty disabled; LeakSanitizer failed during process inspection in the audit environment and was disabled, while allocation tracking and Heaptrack covered measured cases); reproduced focused controls, 64,800 feed comparisons, OSC 8 results, history limits, and input encodings |
| Compiler diagnostics | GCC LTO emitted `-Wstringop-overread` warnings for inlined copies in [kernels.h](../subprojects/term/src/kernels.h#L186) during test linking with no corresponding runtime sanitizer diagnostic (unresolved at `2ba7bad`) |
| Feed equivalence | [write-fuzz-test](../subprojects/term/tests/write_fuzz_test.c#L100) passed seeds 1–50,000 on base, AVX2, and AVX-512; a separate matrix matched 21,600 whole-versus-segmented cases per ISA (64,800 total) |
| Matrix scope | 20 initial states × 30 fragments × 3 repeat counts × 3 newline conventions × 4 widths, with recurring chunk sizes of 1, 3, 7, or 16 bytes and one suffix, checking replies, cursor, attributes, clusters, and history before and after resize |
| Coverage limits | Feed equivalence reproduces any shared misinterpretation identically; the [Kitty harness](../subprojects/term/tests/extern/kitty/kitty_parser.py#L643) parses events in Python and does not establish full protocol compatibility; no graphical session, live application benchmark, display measurement, or exhaustive graphics protocol audit ran |

The write benchmark used a 120 × 40 grid, 4,096 history lines, seed 42, 16 warmup replays, and 7 samples of 512 replays. Performance probes ran on CPU 4; latency reader and writer ran on CPUs 2 and 3; memory probes ran on CPU 1 with 3 tracked processes per case and 11 uninstrumented processes for resize and read timings using the portable release archive (memory logs label the unwrapped executable `native`). CPU affinity leaves frequency scaling and scheduling effects in the measurements.

Run the standalone audit checks from the `wsap_term` repository root on an x86-64 host supporting base, AVX2, and AVX-512 (benchmarks require explicit compilation):

```sh
audit="$PWD/build-vtcore-check"
mkdir -p "$audit/tmp"
export TMPDIR="$audit/tmp" TEMP="$audit/tmp" TMP="$audit/tmp"
export XDG_CACHE_HOME="$audit/tmp/cache" ZIG_GLOBAL_CACHE_DIR="$audit/tmp/zig"
export ZIG_LOCAL_CACHE_DIR="$audit/tmp/zig-local" CCACHE_DISABLE=1
CC=gcc meson setup "$audit/release" subprojects/term --buildtype=release --wrap-mode=nodownload
CC=gcc meson setup "$audit/native" subprojects/term --buildtype=release --wrap-mode=nodownload -Darch_flag=-march=native
meson test -C "$audit/release" --print-errorlogs
meson test -C "$audit/native" --suite unit --print-errorlogs
for build in release native; do
    meson compile -C "$audit/$build" term-write-bench term-snapshot-bench term-resize-bench hist-bench
done
for isa in base avx2 avx512; do
    WSAP_VTCORE_ISA="$isa" "$audit/release/tests/write-fuzz-test" 50000
done
bench="$audit/native/benchmarks"
"$bench/term-write-bench" all 42 0 512 7
"$bench/term-write-bench" all 42 32768 512 7
"$bench/term-snapshot-bench" all 5000 7
"$bench/term-resize-bench" all 0.5
"$bench/hist-bench"
```

Experimental comparisons ran on separate source copies; no experimental patch was included in the measured production core.
