# Correctness audit

The 2026-10-15 audit uncovered three defects missed by earlier test runs, when 41 unit tests passed under AddressSanitizer and UndefinedBehaviorSanitizer because the resize allocation-failure test skipped sanitized builds. A custom probe injected allocation failures into a sanitized build through GNU linker wrappers; the main test suite later adopted those wrappers under sanitizers.

## Audit reproducer

Run the audit reproducer with Meson, a C compiler, and GNU `ld`:

```sh
meson setup build-audit --buildtype=debug -Db_lto=false \
  -Db_sanitize=address,undefined -Dkitty=disabled
meson compile -C build-audit -j 4
cc -std=c11 -g -UNDEBUG -fsanitize=address,undefined \
  -Iinclude/wsap_vtcore -Isrc tests/correctness_probe.c \
  build-audit/src/libwsap_vtcore.a \
  -Wl,--wrap=realloc -Wl,--wrap=calloc -lm -o build-audit/correctness-probe
ASAN_OPTIONS=detect_leaks=0 build-audit/correctness-probe
```

`tests/correctness_probe.c` includes `src/snapshot.c` to inspect private arena counters and exits nonzero if any finding reproduces.

The audit sandbox disabled LeakSanitizer while keeping address and undefined-behavior checks active. Run the unit suite in that configuration with:

```sh
ASAN_OPTIONS=detect_leaks=0 meson test -C build-audit --suite unit \
  --num-processes 4 --print-errorlogs
```

## Primary findings and fixes

### Combining mark loss on snapshot allocation failure

- **Fault:** `arena_add()` in `src/snapshot.c` returned only the base code point when `realloc` failed, reporting success and caching the row key so later updates never restored missing combining marks.
- **Observed:** Feeding `e` followed by `U+0301` and failing the next `realloc` caused two successive snapshot captures to report a cluster length of 1 instead of 2.
- **Fix:** Snapshot allocation failures return false and preserve the previous snapshot by allocating before mutating internal fields; subsequent retries run a normal incremental update.

### Snapshot arena record leak during scrolling

- **Fault:** Viewport scrolling moved `row_clusters` pointers without adding discarded row records to `arena_dead`, preventing compaction from reclaiming discarded records.
- **Observed:** On an 8 × 24 terminal with history capped at 5 lines, feeding `e` + `U+0301` + CRLF produced unbounded arena growth:

```text
after 1000 lines: arena_words=3000 dead_words=0 history_rows=5
after 10000 lines: arena_words=30000 dead_words=0 history_rows=5
```

- **Fix:** Viewport scrolling marks discarded cluster records dead so compaction reclaims them, bounding snapshot memory by viewport dimensions and the compaction threshold.

### State corruption on failed height shrink

- **Fault:** `wsap_vtcore_resize_internal()` in `src/screen.c` scrolled content and moved the cursor before allocating replacement screen buffers, returning false after mutating active screen state.
- **Observed:** Shrinking an 8 × 4 terminal containing rows `A`–`D` to 2 rows with a failing screen-buffer allocation left mutated state:

```text
before failed height shrink: top=A cursor_y=3 history=0
after failed height shrink: resize=0 height=4 top=C cursor_y=1 history=2
```

- **Fix:** Height shrink allocates replacement screen buffers before moving rows or updating the cursor; allocation failure returns false with terminal state unchanged.

### Audit validation summary

Dedicated regression tests verify all three fixes:

- Prolonged scrolling keeps snapshot memory bounded
- Snapshot allocation failures preserve state and recover on retry
- Failed height shrinks preserve terminal state on normal and alternate screens

All 43 unit tests and the standalone probe passed in debug and sanitized (ASan and UBSan) builds.

## Follow-up audit: 2026-10-28

Fuzzing and systematic allocation-failure tests uncovered six additional faults:

| Fault | Root cause and fix | Regression check |
|---|---|---|
| Fast CSI parser read only six digits, corrupting truecolor values ≥1,000,000 | Route large color parameters to the base parser | `write-fuzz-test` (large numbers) |
| 255-byte OSC or 256-byte DCS strings dropped data when the terminator arrived in a later write | Mark control strings truncated only when bytes are discarded | `write-fuzz-test` (buffer edge strings) |
| `wsap_vtcore_scan_printable_span()` diverged across SIMD levels for `hi <= 0x20` | Return `0` for `hi <= 0x20` across all SIMD levels | `public-helpers-test` (all SIMD levels) |
| Erase display (ED 2) read stale cells from an ASCII row and dropped history rows | Read current text from ASCII rows during ED 2 | `write-fuzz-test` (plain text lines) |
| Line streaming on a single-row screen passed `NULL` to `memcpy` | Copy tail data only when the tail buffer is nonempty | `model-test` (sanitized runs) |
| Insert mode with margins expanded rows past the right margin and exposed erased cells | Cap row length expansion at the right margin | `term-test` (margin insert) |

## Follow-up audit: 2026-11-07 (Fast paths)

Integrating fast paths from `wsap_term-ng` uncovered six faults:

| Fault | Root cause and fix | Regression check |
|---|---|---|
| Fast `CSI H`, `CSI 1;1H`, and short SGR forms (`CSI H m`, `CSI 1 H m`, `CSI d m`) ignored origin-mode offsets | Route origin-mode sequences to the base parser; guard the general fast branch by mode | `spec-test` (origin mode), `term-test` (fast CSI) |
| `CSI 1;1H` read one byte past the write buffer when a chunk ended in `1;1` | Verify four available bytes before reading | `term-test` (split color writes) |
| Trailing semicolons in compound SGR (`CSI 48;5;2;4m`) leaked `4m` as screen text | Require final byte `m` on chained color sequences | `term-test` (fast CSI), `model-test` |
| Fast paths mutated pen state before validating complete sequences, leaving corrupt state after cancel bytes | Validate complete sequences before mutating pen state | `term-test` (cancel bytes), `write-fuzz-test` |
| Staged snapshot updates reset arena lengths to zero and corrupted cluster text | Read arena lengths from the update plan in both staged and direct paths | `snapshot-failure-test` |
| Direct snapshot paths reserved arena capacity per unique cluster rather than per cell, exhausting space on repeated clusters | Reserve direct snapshot arena space per cell in new rows | `snapshot-failure-test` |

Modes 1, 7, 12, 25, 1004, 2004, and 2026 produce identical state in fast and base parsers, mode 7 clears pending line wraps in both parsers, and SGR shortcuts without measurable speedups were removed.

## Follow-up audit: 2026-11-07 (Left and right margins)

Testing left and right margins (DECLRMM and DECSLRM) against xterm uncovered nine faults:

| Fault | Root cause and fix | Regression check |
|---|---|---|
| Wide characters at the right margin wrapped to full row width and exposed erased cells | Limit row length to the margin pad cell | `term-test` (wide character wrap), `write-fuzz-test` |
| IL, DL, SU, SD, bottom-margin LF, and top-margin RI shifted full screen rows | Restrict scrolling to cells within active margins; ignore IL/DL outside margins; stop LF/RI at margin edges | `term-test` (margin scrolling) |
| Burst line feeds in one write scrolled margin regions by `N` rows at once, breaking row lengths and reflow | Scroll margin regions one row at a time | `term-test` (burst line feeds), `write-fuzz-test` |
| Margin scrolling preserved row wrap flags, joining blank scrolled rows during reflow | Clear wrap flags on rows modified by margin scrolling | `write-fuzz-test` |
| Cursor motion commands (CR, BS, CUF, CUB, HPR, HT, NEL, CNL) ignored margins | Clamp motion at margins when starting inside margins | `term-test` (margin motion) |
| Text written past the right margin wrapped in some paths | Extend text past the right margin to the rightmost column | `term-test` (margin motion) |
| Under DECLRMM, `CSI s` saved cursor, ICH/DCH edited cells outside margins, and DECSTBM homed to column 0 in origin mode | Treat `CSI s` as DECSLRM under DECLRMM, ignore ICH/DCH outside margins, and home DECSTBM to the left margin | `term-test` (margin commands) |
| DECSED and DECSEL (`CSI ? J`, `CSI ? K`) performed no action | Execute standard ED and EL erasures when no protected cells exist | `term-test` |
| DECRQM reported mode 1048 as unknown | Report mode 1048 as reset | `term-test` |
