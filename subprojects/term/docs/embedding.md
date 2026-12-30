# Embedding

This guide covers compiling and integrating `wsap_vtcore` into C, C++, or foreign-function hosts.

## Headers and initialization

Include `<wsap_vtcore/wsap_vtcore.h>`, which provides the core, input, and type definitions and compiles with both C11 and C++ compilers. The package exports only its include directory, preventing header shadowing from other libraries.

Zero-initialize `struct wsap_vtcore_options` with `{0}` before setting fields. See the [API guide](api.md) for ownership, locking, callback, and failure rules.

## Build integration

`wsap_vtcore` uses C11 and requires `libm` and a threads library. On Windows, the internal writer lock uses system `SRWLOCK` primitives and does not require additional link libraries.

### Meson subproject

Use `dependency('wsap_vtcore')` or `subproject('wsap_vtcore').get_variable('wsap_vtcore_dep')`. The Meson dependency adds `libm` and threads automatically.

### Amalgamation

Run `tools/amalgamate.py . OUT` to write `OUT/wsap_vtcore.c` and `OUT/wsap_vtcore.h`. Compile `wsap_vtcore.c` with a C11 compiler and link `libm` and threads, adding `-pthread` on POSIX systems. In a Rust `build.rs` script, call `cc::Build::new().file("wsap_vtcore.c")`.

### Direct sources

Compile `src/*.c` (excluding `gstore.c`) together with `src/graphics/*.c`, `src/osc/*.c`, `src/csi/fast.c`, `src/hist/view.c`, `src/term/state.c`, and `src/text/*.c`. Do not compile `gstore.c`, `hist/hist.c`, or `term/term.c` separately because `src/term/state.c` includes all three files directly. Add `-Isrc -Iinclude -Iinclude/wsap_vtcore` to the include path and link `libm` and threads. The `term-cross-test` target validates this direct-source build configuration.

## Core interfaces and example

Host integration centers on four interfaces:

| Interface | Role |
|---|---|
| `wsap_vtcore_new()` | Creates a terminal instance, binding `callbacks.reply` for terminal replies and `name` for XTVERSION and XTGETTCAP reports |
| `wsap_vtcore_feed()` | Feeds terminal output bytes into the parser |
| `wsap_vtcore_input_encode_key()`, `wsap_vtcore_input_encode_mouse()` | Encode key and mouse events into terminal escape sequences |
| `struct wsap_vtcore_snapshot` | Exposes screen contents, colors, and cell attributes for drawing |

The [stdin-to-snapshot example](../examples/stdin_snapshot.c) demonstrates creating an instance, feeding bytes, and reading snapshots. The example compiles against the installed Meson dependency or against the amalgamation with `-DWSAP_VTCORE_AMALGAMATION`.

## Public API rules

`wsap_vtcore_version()` returns the numeric library version code. Every public symbol starts with `wsap_vtcore_`, internal symbols remain hidden by default, and shared library builds export only symbols marked with `WSAP_VTCORE_API`. The `term-symbols-test` target verifies both naming and symbol visibility.

Public structs are non-opaque for direct field access. Struct layouts belong to the current interface version without ABI stability guarantees across releases; see [compatibility](compatibility.md) for version matching rules.

Static inline helpers (`wsap_vtcore_color_*`, `wsap_vtcore_view_color`, and `wsap_vtcore_attr_underline`) decode bit layouts. Foreign-function bindings can reimplement these helpers or use static wrapper functions.

`wsap_vtcore` does not include a renderer, font rasterizer, PTY driver, or process runner.
