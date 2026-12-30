# Build validation

`wsap_vtcore` builds and validates independently of `wsap_term` with Meson, including cross-compilation, consumer packaging, and libFuzzer checks.

## Prerequisites

Standalone builds require:

- A C11 compiler
- Meson 1.1 or later and Ninja
- pkg-config
- System math library (`libm`)
- POSIX threads

Tests additionally require:

- Python 3.10 or later
- Bash
- Zig (for cross-compilation checks)

## Standalone build

Build and test `wsap_vtcore` without `wsap_term`:

```sh
meson setup build -Dkitty=disabled
meson compile -C build
meson test -C build --print-errorlogs
```

## Validation targets

### Cross-platform test

`term-cross-test` uses Zig to compile every source file, link one test executable per target, and compile the amalgamation for these targets:

- Linux AArch64
- macOS x86-64 and AArch64
- Windows GNU x86-64

The test skips automatically when Zig is absent.

### Package test

`term-package-test` disables tests, installs `wsap_vtcore` to a temporary prefix, and builds and links four consumer programs using only public headers:

- A C shared-library consumer
- A C static-library consumer
- A C++ shared-library consumer
- An amalgamation consumer

### Fuzzing target

Configure with `-Dfuzzing=true` under Clang to add the `fuzz` test suite with libFuzzer targets. Full suite details are documented in [Testing](testing.md).

## Source distribution

Create a standalone source archive with:

```sh
meson dist -C build --no-tests
```

The standalone archive packages public headers, source files, tests, and tools. The test directory includes `tests/extern/kitty/parser.py`, licensed under GPLv3; that file is test-only and excluded from the library.
