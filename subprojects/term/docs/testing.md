# Testing

`wsap_vtcore` uses layered test suites targeting distinct defect classes. Run all applicable suites before release; the [terminal-core CI workflow](../../../.github/workflows/term.yml) selects suites and toolchains per job.

Run the default standalone suites without the optional Kitty suite:

```sh
meson setup build -Dkitty=disabled
meson test -C build --print-errorlogs
```

## Test suites

| Suite | Contents |
|---|---|
| `unit` | Behavior, model, allocation-failure, symbol, header, and Kitty parity tests |
| `kitty` | Kitty terminal screen-state parity suite (also included in `unit`) |
| `isa` | SIMD-sensitive tests repeated at each lower x86-64 level |
| `amalgamation` | Unit suite compiled against the generated single-file amalgamation |
| `portability` | `term-cross-test` cross-compilation checks for AArch64, macOS, and Windows with Zig |
| `packaging` | `term-package-test` building C, C++, static, and amalgamation consumers |
| `fuzz` | `terminal-fuzz-smoke` running 1,000 libFuzzer iterations (requires `-Dfuzzing=true`) |

## Chunking invariance

Input can arrive in arbitrary chunk sizes, and terminal state must match across every split. Three targets enforce this invariant:

- `write-fuzz-test` feeds generated output in large chunks and byte-by-byte, comparing every cell, cursor position, and scrollback history across both runs; the generator exercises numeric parser limits, buffer-boundary strings, and line-feed streams, with seed count set by `write_fuzz_seeds` and repeated across lower x86-64 levels in the `isa` suite.
- `model-test` feeds split input streams and compares state against a reference terminal model.
- `tests/fuzz/terminal_fuzz.c` feeds mutated input to whole and split streams, verifying screen cells, history lines, replies, and host events; inputs beginning with byte `0xff` execute an API sequence covering resize, scroll, selection, snapshots, and key encoding.

## Allocation failure injection

`alloc-failure-test` intercepts `malloc`, `calloc`, `realloc`, and `free` via GNU `ld --wrap` and executes workloads under two failure modes for every allocation index `N`:

1. Fail only allocation `N`.
2. Fail allocation `N` and every subsequent allocation.

Every run must avoid crashes and leaks; once memory is restored, a hard reset (`ESC c`) must restore a clean empty terminal where selections, hyperlinks, and snapshots function normally.

The test runs two workloads reaching nearly every allocation site in `src/` (ensure new allocation sites are exercised by one of them):

- Small workload: common API operations
- Large workload: wide screens (>512 columns, >256 rows), long OSC and DCS strings, dense grapheme clusters, and lines exceeding one history page

Because `alloc-failure-test` requires GNU `ld --wrap`, macOS and Clang coverage builds skip it where linkers or runtimes lack function wrapping.

## Sanitizers and static analysis

CI runs AddressSanitizer and UndefinedBehaviorSanitizer only in the fuzz job; run the `unit` suite under both locally:

```sh
meson setup build-asan -Dkitty=disabled -Db_sanitize=address,undefined -Db_lto=false
meson test -C build-asan --suite unit --setup asan
```

Run MemorySanitizer under Clang to detect uninitialized reads:

```sh
CC=clang meson setup build-msan -Dkitty=disabled \
    -Db_sanitize=memory -Db_lundef=false -Db_lto=false
meson test -C build-msan --suite unit
```

GCC `-fanalyzer` emits known false positives on screen slabs and the aligned allocator; check new analyzer diagnostics against those allocator patterns.

## Fuzzing

Configure a Clang libFuzzer build:

```sh
CC=clang meson setup build-fuzz -Dkitty=disabled -Dfuzzing=true
meson test -C build-fuzz --suite fuzz
python3 tools/fuzz_smoke.py build-fuzz/tests/fuzz/terminal-fuzz assets/fuzz \
    --artifacts build-fuzz/artifacts --seconds 600
```

The fuzz dictionary and seed corpus live in `assets/fuzz/`. `tools/fuzz_smoke.py` copies the corpus before fuzzing so repository files stay untouched. CI fuzzes for ten minutes and uploads crash inputs as build artifacts; add each fixed crash to `tests/fuzz_gen.h` or a unit test to prevent regressions.

## Code coverage

Collect Clang source-based coverage:

```sh
CC=clang meson setup build-cov -Dkitty=disabled --buildtype=debug -Db_lto=false \
    -Dc_args='-fprofile-instr-generate -fcoverage-mapping' \
    -Dc_link_args=-fprofile-instr-generate
LLVM_PROFILE_FILE="$PWD/cov/%p-%m.profraw" \
    meson test -C build-cov --suite unit --no-suite amalgamation
llvm-profdata merge -sparse cov/*.profraw -o cov/all.profdata
llvm-cov report $(for t in build-cov/tests/*-test; do printf -- '-object %s ' "$t"; done) \
    -instr-profile=cov/all.profdata -ignore-filename-regex='(tests/|unicode/)'
```

Use coverage reports to identify untested behaviors and add public-API tests for those behaviors rather than writing tests solely to execute uncovered lines.
