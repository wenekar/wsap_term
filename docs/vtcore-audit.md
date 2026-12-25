# VT core audit, December 21, 2026

The audit covered [wsap_vtcore](../subprojects/term/README.md) in `wsap_term` at commit `2ba7bad`. Independent probes measured parsing, snapshots, keyboard and mouse encoding, history, and heap use through the public API. The application call sites establish when the work reaches the frame or input path. Timings exclude rendering, the window event loop, and display presentation.

[Hyperlinks](#hyperlink-throughput) · [Memory](#memory-and-reflow) · [Latency](#latency) · [Throughput](#write-and-snapshot-throughput) · [Conformance](#protocol-and-text-conformance) · [Verification](#verification-and-reproduction)

## Implementation follow-up

The remaining sections record the baseline at `2ba7bad`. The follow-up kept the public limit of 8,191 live link and underline color pairs. New links can still lose their attributes when every identifier is in use. The sweep now reclaims unused styles without repacking the full URI table.

| Core workload | Baseline | Follow-up |
|---|---:|---:|
| Unique links through record 8,704, last 512 records, median | 48.08 ms | 127 µs |
| Unique links through record 12,800 with eviction, last 512 records, median | 24.38 ms | 285 µs |
| First resize of a 4 MiB open line from 120 × 40 to 121 × 40, median | 23.71 ms | 27.35 µs |
| Requested live heap after that resize | 199.46 MiB | 5.58 MiB |
| First snapshot after resizing 10,000 Japanese lines, median | 9.11 ms | 38.72 µs |
| Requested live heap after reducing one million lines to 10,000 | 109.57 MiB | 2.54 MiB |
| Conservative Unicode snapshot cases | 192 of 220 | 220 of 220 |
| Positive-width Unicode snapshot cases | 258 of 335 | 335 of 335 |

The paired probes measured each change on the audit host. The hyperlink comparison isolated style reclamation. The resize probe retained the compressed history prefix and checked the resulting row counts. Requested heap excludes allocator overhead, and an allocator can keep freed pages resident. The snapshot timings exclude the compositor and display.

The boundary function also matched all 1,355 internal boundaries across 853 [Unicode 18 test vectors](https://www.unicode.org/Public/18.0.0/ucd/auxiliary/GraphemeBreakTest.txt). The two snapshot subsets exclude inputs whose terminal interpretation makes their boundaries difficult to observe. Regression tests cover split UTF-8, right-margin accents, wide word selection, mode restoration, SGR replay, alternate screens, and indexed and direct terminfo entries. The default `TERM` is now `xterm-wsap-256color`, exported with a private `TERMINFO` directory.

## Priorities

| # | Observed behavior | Recommended change | Regression check |
|---|---|---|---|
| 1 | A replay of 9,000 hyperlinked file names took 81.6 ms with the application's default history. Recent names lost their links. | Avoid rescanning history and repacking the URI table per file. Track when styles become reclaimable. | Check old, new, and reused URLs before saturation, during eviction, and after clearing history. |
| 2 | A one-column resize with a 4 MiB line crossing the history boundary left 199.5 MiB of live allocations. | Preserve compressed prefixes and bound the temporary storage retained after reflow. | Compare an open line with the same line fully in history. Check width and height changes, text, cursor, and allocation failures. |
| 3 | After a width change, the first snapshot of 10,000 wrapped Japanese lines took 9.11 ms at the median. Output arriving during the capture waited for the same lock. | Compute exact row counts from metadata when possible and reuse them across queries. | Time resize through the first snapshot and check the resulting rows at odd and even widths. |
| 4 | Origin mode produced negative columns. The default terminfo entry advertised direct colors that its own sequences could not set. | Correct cursor homing and align the installed entry with the core's color parser. | Assert both reply bytes and printed positions. Feed `tput` output into a real core. |
| 5 | Grapheme grouping differed on 28 of 220 selected Unicode cases. At the right edge an accent could move to the preceding letter. | Implement the missing boundary rules and track the last printed grapheme at the margin. | Compare clusters after whole, bytewise, and resized input. Test both wrap modes. |

The order weighs the cost of a single event, the default configuration, and the consequences for visible output. Measurements for ordinary input provide a useful baseline. With a warm 120 × 40 terminal, an ASCII echo and snapshot took 0.23 µs at the median and 0.25 µs at p99. A full 40-row ANSI repaint and snapshot took 3.17 µs and 3.26 µs, respectively.

## Hyperlink throughput

The [application default](../src/app/config/config.c#L174) is 10,000 logical lines. The [write benchmark](../subprojects/term/benchmarks/term_write_bench.c#L18) uses 4,096. That difference changes the behavior of a file listing with a unique OSC 8 hyperlink on every line.

GNU `ls` 9.12 produced a single-column listing of 9,000 empty files named `entry-00000` through `entry-08999` with `--hyperlink=always --color=never`. The probe converted LF to CRLF, then replayed the same 1,134,000 bytes in fixed pieces. Each result is the median of nine trials. The total sums the durations of `wsap_vtcore_feed()` calls. The slowest call is the median of the nine per-trial maxima. File creation, `ls`, transport, and URL lookups ran outside the timer.

| History limit | Feed cap | Total | Slowest call | Oldest retained URL | Last URL |
|---:|---:|---:|---:|---|---|
| 4,096 | 4,095 B | 2.29 ms | 0.142 ms | Correct | Correct |
| 10,000 | 4,095 B | 81.56 ms | 3.25 ms | Correct | Missing |
| 4,096 | 32 KiB | 2.27 ms | 0.194 ms | Correct | Correct |
| 10,000 | 32 KiB | 81.40 ms | 25.48 ms | Correct | Missing |

After ED 3 cleared history, a new URL worked in every trial. A second test fed groups of 512 fixed-length records, each group totaling 27,648 bytes. The probe looked up all 39 nonempty visible rows after each call and verified each returned URL. Medians cover 11 trials.

| Records processed | History limit | URI pattern | Last feed | Correct visible URLs |
|---:|---:|---|---:|---:|
| 7,680 | 10,000 | Unique | 69.35 µs | 39/39 |
| 8,192 | 10,000 | Unique | 123.74 µs | 38/39 |
| 8,704 | 10,000 | Unique | 48,077.74 µs | 0/39 |
| 8,704 | 4,096 | Unique | 124.73 µs | 39/39 |
| 8,704 | 10,000 | Cycle through 64 | 78.49 µs | 39/39 |

The [URI table](../subprojects/term/docs/security.md#L35) permits 8,192 entries. A cell references its link through a [13-bit extended style ID](../subprojects/term/src/cell.h#L30). Zero has a separate meaning, leaving 8,191 usable IDs shared with underline colors. On exhaustion, [style allocation](../subprojects/term/src/style.c#L71) walks the screens and [history](../subprojects/term/src/hist/hist.c#L3184) and rebuilds the style index. If allocation still fails, `wsap_vtcore_style_update()` clears the current link. The [URI collector](../subprojects/term/src/osc/link.c#L114) can run the style sweep again, compact URI storage, and rebuild its own index. On the fixed-length workload, `perf` attributed 66.34% of sampled user cycles to `wsap_vtcore_style_gc` and 24.96% to `links_gc`. The implementation documents refusal at capacity. Repeated work while the table is full accounts for the delay.

A scratch experiment remembered when history alone referenced every usable style. It still looked up existing URLs and reconsidered the cached result after history eviction or mutation. In a separate comparison with 4,095-byte feeds, the 9,000-file replay fell from 82.18 to 6.10 ms. Both builds returned the same checked URLs, including the missing newest link. All 43 native unit tests passed on the experimental build.

Longer output exposed the remaining cost. Through record 9,216, a 512-record feed fell from 48.22 ms to 61 µs. Once eviction freed roughly one old style per new file, the block ending at record 12,800 still took 24.38 ms on the original and 24.51 ms on the experiment. A complete fix needs efficient reclamation during eviction as well as a cheap unsuccessful lookup. Test that a recycled ID never changes the destination of an older visible link. The existing [OSC test](../subprojects/term/tests/osc_test.c#L349) overwrites a cell and exercises a different lifetime.

## Memory and reflow

A logical line can wrap across many display rows. The [API guide](../subprojects/term/docs/api.md#L23) describes the scrollback limit in rows, but [eviction](../subprojects/term/src/hist/hist.c#L674) counts logical lines. With an 8 × 2 grid and a limit of one, 1,024 consecutive ASCII bytes produced 126 history rows. The same printable bytes with a hard break after every eight characters produced one history row. Document the distinction and the separate storage budget. A call to `wsap_vtcore_new(NULL)` disables history, so embedding benchmarks must set the limit explicitly to reproduce the application configuration.

### Long lines crossing the viewport

The probe fed a single ASCII line in 16 KiB pieces on a 120 × 40 grid with a history limit of 10,000, then grew the width to 121. GNU linker wrappers measured live requested heap bytes. Separate processes without wrappers supplied median resize times and anonymous resident memory from `/proc/self/smaps_rollup`. Resident memory includes the allocator and probe. Reserved capacity can exceed the number of pages touched.

| Printable input and shape | Live heap before → after | Anonymous resident memory before → after | First resize, median |
|---|---:|---:|---:|
| 256 KiB spanning history and screen | 0.74 → 13.08 MiB | 0.63 → 8.84 MiB | 1.40 ms |
| 1 MiB spanning history and screen | 2.24 → 50.96 MiB | 1.41 → 33.85 MiB | 5.70 ms |
| 4 MiB spanning history and screen | 5.24 → 199.46 MiB | 4.51 → 133.76 MiB | 23.70 ms |
| 1 MiB fully in history after 41 CRLF pairs | 2.24 → 2.59 MiB | 1.41 → 1.58 MiB | 0.023 ms |
| 1 MiB split into 112-character hard lines | 2.55 → 2.90 MiB | 1.70 → 1.79 MiB | 0.023 ms |

The [resize code](../subprojects/term/src/screen.c#L1532) decodes the entire history prefix of a line that continues on screen. It also [stages the reflowed rows](../subprojects/term/src/screen.c#L1358). The 1 MiB case reserved 16 MiB and 32 MiB for these two arrays. Growing the height by one row at the original width also [decodes the prefix](../subprojects/term/src/screen.c#L1609) and reached 18.52 MiB live. Setting the history limit to one still produced 53,433,864 live bytes after the 1 MiB resize. Starting with history disabled reduced that figure to 601,104 bytes because the prefix had already been discarded. A second width run at the default limit measured 6.01 ms for the open 1 MiB line, compared with 0.023 ms once the line had moved fully into history. Repeated width changes on the open line still took 4.04 ms at p50 and 8.04 ms at p99.

Keep the compressed prefix intact and decode the portion that can cross the viewport boundary. Release oversized scratch buffers after exceptional resizes. Preserve the old view on allocation failure and check text, wrap flags, selection, and cursor placement when a two-column glyph straddles the new edge.

### Storage lifetime

The probe filled history twice, captured a scrolled view, freed the snapshot, disabled history, sent ED 3 and RIS, and created and freed another snapshot. The history row count returned to zero. The [history clear path](../subprojects/term/src/hist/hist.c#L3531) and [limit setter](../subprojects/term/src/term/term.c#L177) retain allocations for reuse.

| History limit and content per line | Live bytes at creation | After fill | After disable, clear, reset, and refresh |
|---|---:|---:|---:|
| 0, 80 ASCII characters | 236,416 | 236,416 | 236,416 |
| 10,000, 80 ASCII characters | 244,424 | 1,621,676 | 1,621,676 |
| 10,000, 40 wide characters | 244,424 | 2,634,360 | 2,634,360 |
| 10,000, 80 decomposed accents | 244,424 | 4,735,752 | 4,735,752 |
| 10,000, 80 ASCII characters with per-character foreground colors | 244,424 | 6,828,952 | 6,828,952 |
| 1,000,000, 80 ASCII characters | 558,478 | 102,309,730 | 102,309,730 |

The open 1 MiB case still had 53,435,912 live bytes after that cleanup sequence. All tracked cases returned to zero at destruction. Three independent Heaptrack runs also reported zero leaked bytes. Reuse is useful during steady output. Explicit disable and large limit reductions are good points to release excess pages, descriptors, and oversized reflow buffers. Verify the cost of refilling after each policy change.

### Snapshots and text export

| Operation | Measurement | Proposed change |
|---|---|---|
| First 120 × 40 snapshot | A plain grid added 80,144 requested bytes. One `e` with U+0301 raised the request to 604,432 bytes. Both touched about 80 KiB of anonymous memory. | Estimate space by affected rows and retain the atomic update guarantee. |
| First 320 × 100 snapshot | An accent added 4 MiB of requested capacity over the plain grid. | Test sparse clusters and a dense repaint separately. |
| Read 10,000 ASCII lines individually | 30,000 allocation requests, 3.17 ms | Size the decode buffer to the request and batch contiguous accessibility reads. |
| Read the same lines in groups of 64 | 627 requests, 0.66 ms | Preserve the existing output and hard line endings. |
| Read all 10,000 lines in one call | 11 requests, 0.84 ms, 1,620,000 peak extra bytes for 810,000 output bytes | Preserve the export buffer's real capacity when appending the final newline. |

The [snapshot allocator](../subprojects/term/src/snapshot.c#L740) budgets up to 21 words per staged cell for clusters when a grapheme has been interned or a history anchor is active. The [history reader](../subprojects/term/src/selection.c#L691) requests 64 rows of cell storage even for a single row. The [newline append](../subprojects/term/src/selection.c#L866) reconstructs capacity from string length and can trigger a doubling allocation. The [accessibility provider](../src/terminal/view.c#L1272) requests logical lines individually. The read timings include result checks and frees after warming the history index. They exclude accessibility service overhead.

## Latency

### First frame after a width change

The [shipped resize benchmark](../subprojects/term/benchmarks/term_resize_bench.c#L92) passed its 0.5 ms budget for every supplied case. Its native wide drag with 10,000 history lines had a 6 µs median and a 61 µs maximum. The timer stops after `wsap_vtcore_resize()`. In the application, [geometry commit precedes preparation](../src/app/app.c#L129), and [frame capture](../src/terminal/terminal.c#L442) updates the snapshot with the terminal locked.

A second probe filled a fresh 120 × 40 terminal with the history limit plus 512 CRLF-terminated lines, captured a snapshot, and reduced the width one column at a time down to 80. Each 40-step pass started with a fresh terminal. The test timed resize, the first snapshot, and a second unchanged snapshot separately. All durations in the table use microseconds.

| Content per line | History limit | Samples | Resize p50 | First snapshot p50 | First snapshot p99 | Repeat p50 |
|---|---:|---:|---:|---:|---:|---:|
| 360 ASCII cells | 10,000 | 320 | 2.71 | 43.68 | 47.58 | 0.15 |
| `日本語` × 10, 60 cells | 10,000 | 320 | 4.15 | 62.30 | 70.52 | 0.14 |
| `日本語` × 60, 360 cells | 100 | 320 | 6.51 | 91.50 | 106.69 | 0.15 |
| Same wrapped Japanese text | 2,000 | 320 | 6.80 | 1,761.79 | 1,801.08 | 0.15 |
| Same wrapped Japanese text | 10,000 | 320 | 12.36 | 9,110.65 | 11,909.31 | 0.26 |
| `e` plus U+0301 × 180 | 10,000 | 160 | 9.71 | 9,833.01 | 12,123.04 | 0.27 |

A [width change](../subprojects/term/src/hist/hist.c#L3303) invalidates the row total. The [next capture](../subprojects/term/src/snapshot.c#L631) prepares all completed lines. Lines with wide glyphs or clusters can require an [exact walk](../subprojects/term/src/hist/hist.c#L3323) because a two-column glyph can leave the last column unused. The wide profile attributed 69.01% of sampled user cycles to `narrow_run_avx512` and 24.56% to `wsap_vtcore_hist_line_rows`. Two explicit scrollback queries before capture repeated the [uncached estimate](../subprojects/term/src/hist/hist.c#L3386) and increased the median resize-through-capture interval to 27.37 ms in 160 samples. That probe deliberately added the queries.

In a concurrent test, a second thread requested a 1 ms sleep before each 43-byte status update. All 320 feeds that began during a wide-history snapshot and completed after it took longer than 5.56 ms. Their median was 8.44 ms and p99 was 8.88 ms. The other 1,281 feeds took 0.20 µs at the median and 1.08 µs at p99. The 5.56 ms reference is the frame interval at 180 Hz. These timings do not measure missed frames.

For single-part lines containing only two-column glyphs, each row can fit `floor(columns / 2)` glyphs at widths above one column. A scratch variant used this fact, counted one-column glyphs directly, and skipped empty narrow scans. For mixed lines it used the lower row bound only when allowing a one-column loss per row still produced the same count. Ambiguous widths retained the full walk. The experiment below used four passes per workload, with 160 samples per cell.

| Content, 10,000 lines | Baseline p50 | Experimental p50 | Experimental p99 |
|---|---:|---:|---:|
| `日本語` × 60 | 8,997 µs | 74 µs | 83 µs |
| Decomposed accents | 9,680 µs | 70 µs | 75 µs |
| `日本語` × 59 plus six ASCII cells | 8,803 µs | 78 µs | 1,527 µs |
| `a界` × 120 | 6,567 µs | 77 µs | 5,807 µs |

Under concurrent status updates, median capture time fell from 8.63 ms to 94.54 µs. The alternating text still required a full walk at 90 columns. Across three scratch variants, each passed 15 targeted tests, matched 960 row totals and viewport signatures, and matched 1,440 more cases per instruction set. Verify multipart lines, one-column grids, tab expansion, reflow, selection, and allocation failures before adopting any shortcut.

### Input during continuous output

The [session worker](../src/session/session.c#L45) divides reads into pieces of at most 32 KiB. The [key path](../src/terminal/input.c#L107) reads input modes and encodes the key. The [send path](../src/terminal/input.c#L15) then reads the cursor, selection state, and scrollback offset. On a live view with no selection, these calls acquire the same lock four times. The comparison wrapped the same core calls for the Up key in one public outer lock. It checked the encoded bytes and state on every sample.

| Source under continuous load | Content | Median feed size | Separate locks, p99 | One outer lock, p99 |
|---|---|---:|---:|---:|
| Linux raw PTY | ANSI | 4,095 B | 9.57 µs | 9.59 µs |
| Linux raw PTY | Decomposed accents | 4,095 B | 43.04 µs | 43.01 µs |
| 64 KiB pipe | ANSI | 32 KiB | 121.97 µs | 60.83 µs |
| 64 KiB pipe | Decomposed accents | 32 KiB | 680.53 µs | 339.01 µs |
| In-memory writer | Decomposed accents | 4 KiB | 179.14 µs | 44.12 µs |
| In-memory writer | Decomposed accents | 32 KiB | 1,400.07 µs | 347.41 µs |

Each case measured 1,500 operations on a separate reader thread. The private PTY and pipe used real kernel transfers and synthetic output. The in-memory writer saturated a parser core. Three further runs with CPU accounting measured 1.407–1.415 ms p99 with separate locks and 0.350–0.351 ms batched at 32 KiB. A separate repeat under variable load reached 29.02 ms p99 while throughput fell from 88.9 to 40.8 MiB/s. The timings include scheduler delays. They cover core calls only, excluding delivery of the key to the application, input writes, and display latency.

Batch brief core operations where large reads justify it. Release the lock before UI operations, callbacks, or writes. Reuse the captured cursor, size, and offset for [IME placement](../src/terminal/draw.c#L40) where the viewport semantics agree. Check offscreen cursor behavior. A smaller global feed limit needs separate throughput evaluation because ASCII benefits substantially from larger pieces.

### Scrolled views

An unchanged live view has a short path. When the viewport is anchored in history, [row keys and wrap flags](../subprojects/term/src/screen.c#L282) each call a [position lookup](../subprojects/term/src/hist/view.c#L326) that starts at the anchor. On single-row lines, resolving every viewport row requires work proportional to the square of the viewport height. The two largest profile entries were `wsap_vtcore_hist_line_rows` at 51.74% and `wsap_vtcore_screen_view_row_keys` at 35.55% of sampled cycles.

| Visible rows at 120 columns | Live, unchanged | History, unchanged | History, alternate ±1 row |
|---:|---:|---:|---:|
| 20 | 0.071 µs | 0.919 µs | 1.855 µs |
| 40 | 0.109 µs | 3.089 µs | 5.250 µs |
| 80 | 0.189 µs | 10.884 µs | 16.676 µs |
| 160 | 0.347 µs | 40.305 µs | 57.590 µs |
| 320 | 0.651 µs | 153.620 µs | 212.211 µs |

The native probe used 10,000 short lines and an offset of 2,000. Each figure is the median of nine pass averages after a warmup. The moving case includes the scroll call. A forward iterator could compute the keys, flags, and positions together. The absolute cost at 40 rows puts this work behind the post-resize recount.

## Write and snapshot throughput

The [write workloads](../subprojects/term/benchmarks/term_write_bench.c#L31) replay a warm in-memory buffer. The numbers describe bytes consumed by the core. Repeated ASCII, ordinary UTF-8, mixed glyphs, and colors exercise different code paths. The first two rate columns use a native build. The last three use a baseline x86-64 build and select the instruction set at runtime. All rates are in MiB/s.

| Workload | Native, 4 KiB | Native, 32 KiB | Base, 4 KiB | AVX2, 4 KiB | AVX-512, 4 KiB |
|---|---:|---:|---:|---:|---:|
| ASCII with CRLF | 11,111 | 22,587 | 2,099 | 8,933 | 10,845 |
| CJK with CRLF | 1,530 | 1,600 | 861 | 862 | 1,529 |
| UTF-8 with varied widths and accents (`utf8var`) | 180 | 184 | 168 | 171 | 157 |
| Indexed and RGB foreground (`colors`) | 591 | 601 | 545 | 552 | 544 |
| Combining marks and emoji sequences (`clusters`) | 75.1 | 75.9 | 73.3 | 73.4 | 70.1 |

The ordinary `utf8` case reached 706 and 721 MiB/s with 4 KiB and 32 KiB native feeds. The fastest ASCII paths depend strongly on chunk size and SIMD. Larger feeds barely changed cluster throughput. `perf` measured self cycles on the native 32 KiB workloads with user-space sampling at 999 Hz. Compiler inlining affects attribution.

| Workload | Highest-cost operations | Implication |
|---|---|---|
| ASCII | `scan_ascii_crlf` 48.54%, `wsap_vtcore_hist_push_ascii_lf` 15.69% | Retain the bulk scanner and measure both read sizes when changing batching. |
| CJK | `try_text_run` 60.85%, `wsap_vtcore_hist_push_text` 21.53% | Preserve the uniform-width fast path. |
| Mixed UTF-8 | `try_text_run` 22.85%, `encode_cells` 18.80%, `wsap_vtcore_hist_text_decode` 10.09% | Measure conversion between text rows and materialized cells when changing the mixed path. |
| Clusters | `wsap_vtcore_sc_print_glyph` 21.18%, `emit_decoded` 15.36%, grapheme intern and lookup 11.62% combined | After fixing segmentation, test completing a cluster within a run before interning and rewriting its cell. Preserve bytewise input equivalence. |

The [cluster extension path](../subprojects/term/src/core.c#L204) can replace the same cell repeatedly as marks arrive. Any delayed materialization must still make the current cluster visible at the end of each feed. The [history benchmark](../subprojects/term/benchmarks/hist_bench.c) measured 4.18 ns per bulk ASCII line, 10.49 ns per 55-cell ASCII row, 39.90 ns per 46-cell CJK row, and 298.72 ns per 120-cell row with frequent foreground changes. These cases differ in length and formatting.

The [snapshot benchmark](../subprojects/term/benchmarks/snapshot_bench.c#L107) times the update after editing the terminal. Each result is the median of seven 5,000-update averages. Idle, scroll, scroll with clusters, repaint, and alternating source terminals took 125, 286, 360, 2,155, and 2,557 ns per update, respectively.

## Protocol and text conformance

The probes inspected reply bytes, text, widths, styles, and cursor positions through the public API. Coordinates in this section start at one. `ESC` denotes byte `1B`, `CSI` denotes `ESC [`, `DCS` denotes `ESC P`, and `ST` denotes `ESC \`. The spaces separating control names, parameters, and printable text in the examples are for readability.

### Cursor, reset, and input

| Case and reproducer | Observed behavior | Expected behavior and proposed change |
|---|---|---|
| Origin mode on an 8 × 3 grid. Send `CSI ?69h CSI 3;6s CSI ?6h CSI 6n CSI ?6n X`. | Replies contain `CSI 1;-1R` and `CSI ?1;-1;1R`. X lands at physical column 1. An explicit `CSI H` before the reports gives relative column 1 and physical column 3. | [DECOM](https://vt100.net/dec/ek-vt520-rm.pdf#page=231) homes inside the margins. Use the same left and top calculations for [mode changes](../subprojects/term/src/escape.c#L638) and [reports](../subprojects/term/src/escape.c#L708). Test the printed cell as well as the reply. |
| Save, change margins, restore. Send `CSI ?6h ESC 7 CSI 2;3r ESC 8 CSI 6n X`. | The reply reports row 0 and X appears above the active margins. | Apply origin bounds when [restoring the cursor](../subprojects/term/src/core.h#L144). Clamping the reply alone would leave text misplaced. |
| Screen alignment. Send `CSI 2;3r CSI ?6h ESC # 8 CSI 6n`. | The screen fills with E, margins remain 2–3, and the report gives row 0. | [DECALN](https://vt100.net/dec/ek-vt520-rm.pdf#page=171) restores full-page margins. Reset them before [homing](../subprojects/term/src/core.c#L768). |
| Soft reset. Send `CSI 2;3H ESC 7 CSI !p ESC 8 X`. | X appears at row 2, column 3. Without the restore it appears at home. | [DECSTR](https://vt100.net/dec/ek-vt520-rm.pdf#page=304) resets the saved cursor to home. Initialize the saved state in the [soft reset path](../subprojects/term/src/escape.c#L436). |
| Line feed/new line mode. Send `CSI 20h CSI 20$p`, then encode Return and numeric keypad Enter. | Mode 20 reports set and an incoming LF returns to column 1. Both keys still produce only `0D`. | [LNM](https://vt100.net/dec/ek-vt520-rm.pdf#page=340) sends `0D 0A` for both keys in this state. Expose the ANSI mode in the [mode snapshot](../subprojects/term/src/term/term.c#L43) and use it in the [legacy encoder](../subprojects/term/src/input.c#L514). Keep transport ONLCR separate and check the public structure's ABI. |
| Legacy X10 mouse. Send `CSI ?9h` and encode a Ctrl-primary press at column 3, row 2. | The report after `CSI M` is `30 23 22` in hex. Without Ctrl it is `20 23 22`. | [X10](https://invisible-island.net/xterm/ctlseqs/ctlseqs.html) encodes the button without modifier bits. Gate [modifier encoding](../subprojects/term/src/input.c#L641) by mouse mode. Preserve Ctrl for mode 1000. |

### Grapheme boundaries and selection

The [API guide](../subprojects/term/docs/api.md#L324) describes mode 2027 as permanent UAX #29 joining. `CSI ?2027$p` returned `CSI ?2027;3$y`. The core reported Unicode 18.0.0. The audit compared the ordered code points in each snapshot cluster against [Unicode 18 GraphemeBreakTest.txt](https://www.unicode.org/Public/18.0.0/ucd/auxiliary/GraphemeBreakTest.txt). Continuation cells were skipped. The comparison measures observable cluster boundaries, independently of the font or glyph appearance.

| Filter or result | Count |
|---|---:|
| Published test rows | 853 |
| Excluded in order using Python Unicode 16 categories for filtering | 223 containing controls, 66 containing unassigned code points, 264 with a cluster starting outside letter, number, punctuation, or symbol categories, and 80 starting a cluster with zero-width Hangul Jamo |
| Conservative subset | 192 matched and 28 differed out of 220 |
| Differing source rows by boundary context | 4 Hangul GB6, 23 with an Indic linker boundary under GB9c, and 1 over-join after a zero-width joiner |
| Independent C probe using the core's positive-width filter | 77 differences out of 335, including the same 28 |
| Whole input compared with bytewise input on each of three instruction sets | Zero differences in either subset |

These subsets omit cases where terminal controls or standalone marks complicate observation. The numbers are counts of selected test vectors, including repeated examples. They cannot estimate an error rate in user text. The [Unicode boundary rules](https://www.unicode.org/reports/tr29/tr29-49.html#Grapheme_Cluster_Boundary_Rules) define grouping. They do not specify terminal cell widths.

| Example | Snapshot or selection result | Proposed change |
|---|---|---|
| `U+0915 U+094D U+0937` (क्ष) | Two clusters, with the last consonant separate | Add the linker and consonant context required by GB9c to the [joining logic](../subprojects/term/src/text/run.h#L48). |
| `U+1100 U+1100` | Two clusters | Apply Hangul syllable rules, including GB6. |
| `a U+200D U+1F600` | One cluster | Check the extended pictographic prefix required by GB11 before joining across a ZWJ. |
| `A U+0600 U+0661` | U+0600 attaches to A | Apply the GB9b prepend rule to the following digit. |
| `CSI ?7l` then `1234567e` and U+0301 on an eight-column grid | The accent attaches to 7. With autowrap enabled it attaches to e. | [Previous-cell lookup](../subprojects/term/src/core.c#L177) relies on pending wrap. Preserve the last printed position when printing at a nonwrapping right edge. |
| Word selection in `ab中cd` | Column 3 selects `ab中` and column 4 selects `中`. Both positions occupy the same character. | Normalize to the lead cell and advance by glyph width in the [word scan](../subprojects/term/src/selection.c#L409). This is a selection consistency issue. |

### Color, rendition, and alternate screens

| Case | Evidence | Proposed change |
|---|---|---|
| Installed terminfo | At commit `2ba7bad`, the [PTY plan](../src/pty/plan.c) selected `wsap_term-256color` (now `xterm-wsap-256color`), whose [entry](../assets/terminfo/wsap_term.terminfo) advertised `RGB` and 16,777,216 colors. `tput setaf 16711680` emitted `CSI 38;5;16711680m`. The [palette parser](../subprojects/term/src/pen.h#L95) ignored that index. The default entry successfully set index 196. The direct entry correctly set red and green for the RGB probes. | Advertise 256 indexed colors for `xterm-wsap-256color` and explicitly retain direct-color capability in `wsap_term-direct`. Test both entries together with the [XTGETTCAP replies](../subprojects/term/src/escape.c#L105). The [ncurses RGB contract](https://invisible-island.net/ncurses/man/user_caps.5.html) applies to `setaf` and `setab`. |
| SGR state replay | Set bold, italic, underline, and three RGB colors with separate SGR commands. Request `DCS $qm ST`, reset with `CSI m`, then replay the returned payload with CSI. The next character is unstyled. The [serializer](../subprojects/term/src/escape.c#L30) emitted 19 fields. The [parser](../subprojects/term/src/csi/csi.h#L8) counts colon subparameters against its 16-field limit and discarded the command. | Make the core accept every SGR report it produces. Update the parameter bound, subparameter bitmap, and [pen decoding](../subprojects/term/src/pen.h#L113) together. [DECRPSS](https://vt100.net/dec/ek-vt520-rm.pdf#page=256) documents the restore use case. RGB is an extension. |
| Alternate-screen retention | `CSI ?47h ALT CSI ?47l CSI ?47h` loses the marker. [Mode dispatch](../subprojects/term/src/escape.c#L647) routes 47, 1047, and 1049 to the same [clear-on-entry path](../subprojects/term/src/screen.c#L1087). | For [xterm compatibility](https://invisible-island.net/xterm/ctlseqs/ctlseqs.html), distinguish the [buffer transitions](https://github.com/ThomasDickey/xterm-snapshots/blob/master/charproc.c#L7359-L7401). Mode 47 preserves the buffer, 1047 clears on exit, and 1049 saves the cursor and clears on entry. |

## Verification and reproduction

| Check | Result and scope |
|---|---|
| Host | Linux 7.3.9 x86-64, AMD Ryzen 7 9700X, GCC 16.2.1, Clang 23.1.7, Meson 1.12.1, Zig 0.17.1 |
| Standalone release | 65/65 Meson tests passed, including model, allocation-failure, amalgamation, packaging, Kitty integration, and portability tests. Zig compiled and linked for Linux arm64, macOS x86-64 and arm64, and Windows x86-64 GNU. Those targets did not run. |
| Native instruction target | 43/43 selected unit tests passed with `-Darch_flag=-march=native`. The [parent project](../meson.build#L57) uses the native target for local builds by default. On this host the native build has an AVX-512 floor. Forced base and AVX2 measurements used the portable build. |
| Clang instrumentation | 62/62 selected unit tests passed with AddressSanitizer and UndefinedBehaviorSanitizer, LTO and Kitty disabled. LeakSanitizer failed during process inspection in this environment. The successful run disabled leak detection. Allocation tracking and Heaptrack provide separate evidence for the measured cases. The instrumented build reproduced the focused controls, 64,800 feed comparisons, OSC 8 results, history limits, and input encodings. |
| Compiler diagnostics | GCC LTO emitted `-Wstringop-overread` warnings for inlined copies in [kernels.h](../subprojects/term/src/kernels.h#L186) while linking tests. The instrumented suite did not produce a corresponding runtime diagnostic. The warnings remain unresolved. |
| Feed equivalence | [write-fuzz-test](../subprojects/term/tests/write_fuzz_test.c#L100) passed seeds 1–50,000 on each of base, AVX2, and AVX-512. A separate matrix matched 21,600 whole-versus-segmented cases per instruction set, 64,800 comparisons in total. |
| Matrix scope | 20 initial states × 30 fragments × 3 repeat counts × 3 newline conventions × 4 widths. Each case used one recurring chunk size from 1, 3, 7, or 16 bytes and one suffix. Checks included replies, cursor, attributes, clusters, and history before and after resize. |
| Coverage limits | Feed equivalence can reproduce the same incorrect interpretation in both runs. The [Kitty harness](../subprojects/term/tests/extern/kitty/kitty_parser.py#L643) feeds the core and also parses events in Python. Passing that suite does not establish full protocol compatibility. No graphical session, live application benchmark, display measurement, or exhaustive graphics protocol audit ran. |

The write benchmark used a 120 × 40 grid, 4,096 history lines, seed 42, 16 warmup replays, and seven samples of 512 replays. Performance probes ran on CPU 4. The latency reader ran on CPU 2 and its writer on CPU 3. Memory probes ran on CPU 1, with three tracked processes per case and 11 uninstrumented processes for resize and read timings. The memory and latency probes used the portable release archive. The memory logs use `native` to identify the unwrapped executable. CPU affinity leaves frequency scaling and scheduling effects in the measurements.

Run the standalone checks from the `wsap_term` root on an x86-64 host that supports the three instruction sets. The benchmark targets require an explicit build.

```sh
mkdir -p ../.scratch
audit=$(mktemp -d "$PWD/../.scratch/vtcore-check-XXXXXXXX")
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

The local workspace retains the public-API probes, raw measurements, verification scripts, and experimental diffs under `.scratch/vtcore-audit-20261221/`. Its `README.md` maps each result to its inputs and commands. The experiments used separate source copies. No experimental change is part of the measured production core.
