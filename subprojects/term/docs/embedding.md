# Embedding

`wsap_vtcore` is a C11 library requiring `libm` and a threads library. It exposes a single umbrella header for C, C++, and foreign-function hosts and does not include a renderer, font rasterizer, PTY driver, or process runner.

## Headers and initialization

Include `<wsap_vtcore/wsap_vtcore.h>`, which provides the core, input, and type declarations and compiles with both C11 and C++ compilers. The package exports only its own include directory, preventing header shadowing from unrelated libraries.

Zero-initialize `struct wsap_vtcore_options` with `{0}` before setting fields. Ownership, locking, callback, and allocation-failure contracts are defined in the [API guide](api.md).

## Build integration

`wsap_vtcore` requires `libm` and a threads library. On Windows, the internal writer lock uses system `SRWLOCK` primitives and does not require additional link libraries.

### Meson subproject

Use `dependency('wsap_vtcore')` or `subproject('wsap_vtcore').get_variable('wsap_vtcore_dep')`. The Meson dependency adds `libm` and threads automatically.

### Amalgamation

Run `tools/amalgamate.py . OUT` to generate `OUT/wsap_vtcore.c` and `OUT/wsap_vtcore.h`. Compile `wsap_vtcore.c` with a C11 compiler and link `libm` and threads, passing `-pthread` on POSIX systems. In a Rust `build.rs` script, invoke `cc::Build::new().file("wsap_vtcore.c")`.

### Direct sources

Compile `src/*.c` (excluding `gstore.c`) together with `src/graphics/*.c`, `src/osc/*.c`, `src/csi/fast.c`, `src/hist/view.c`, `src/term/state.c`, and `src/text/*.c`. Do not compile `gstore.c`, `hist/hist.c`, or `term/term.c` separately because `src/term/state.c` includes all three files directly. Pass `-Isrc -Iinclude -Iinclude/wsap_vtcore` and link `libm` and threads. `term-cross-test` validates this direct-source build configuration.

## Core interfaces and example

Host integration uses four primary interfaces:

| Interface | Role |
|---|---|
| `wsap_vtcore_new()` | Creates a terminal instance, binding `callbacks.reply` for terminal replies and `name` for XTVERSION and XTGETTCAP reports |
| `wsap_vtcore_feed()` | Feeds terminal output bytes into the parser |
| `wsap_vtcore_input_encode_key()`, `wsap_vtcore_input_encode_mouse()` | Encode key and mouse events into terminal escape sequences |
| `struct wsap_vtcore_snapshot` | Exposes copied screen contents, colors, and cell attributes for drawing |

The [stdin-to-snapshot example](../examples/stdin_snapshot.c) creates an instance, feeds bytes, and reads snapshots, compiling against either the installed Meson dependency or the amalgamation with `-DWSAP_VTCORE_AMALGAMATION`.

## Public API rules

`wsap_vtcore_version()` returns the numeric library version code. Every public symbol uses the `wsap_vtcore_` prefix, internal symbols stay hidden by default, and shared library builds export only symbols marked with `WSAP_VTCORE_API`. `term-symbols-test` verifies symbol naming and visibility.

Public structs are non-opaque for direct field access; struct layouts belong to the current interface version without cross-release ABI guarantees ([Compatibility](compatibility.md)).

Static inline helpers (`wsap_vtcore_color_*`, `wsap_vtcore_view_color`, and `wsap_vtcore_attr_underline`) decode bit layouts. Foreign-function bindings can reimplement these helpers or wrap them as exported C functions.
