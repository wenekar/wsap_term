# Development notes

`wsap_term` builds on [`wui_tk`](https://github.com/wenekar/wui_tk/blob/main/docs/ui-library-state.md) for UI widgets, scenes, and the YASL window host, and on `wsap_vtcore` (`subprojects/term/`) for headless terminal emulation.

## Native windows

YASL owns native windows, the event loop, input, and frame pacing. `subprojects/yasl/include/yasl/yasl.h` defines the YASL surface and event contracts.

`src/host/yasl/window.c` in `wui_tk` creates a YASL surface for each window and a separate YASL popup surface for each menu popup, tracking each surface's framebuffer history.

`wui_tk_yasl_window_native_draw()` prepares a native surface's render target for the application composer. For a CPU surface, `wui_tk_yasl_window_native_draw()` acquires a borrowed framebuffer with `yasl_cpu_acquire()`. When `yasl_cpu_acquire()` returns `-EAGAIN`, the window schedules a retry on the next frame; when the acquired buffer has invalid dimensions or a row stride that does not match tightly packed 32-bit pixels, `wui_tk_yasl_window_native_draw()` cancels the acquisition with `yasl_cpu_discard()`. Otherwise, `wui_tk_yasl_window_native_draw()` passes the borrowed buffer to the application composer as a fresh `wui_tk_framebuffer` because the acquired display buffer does not retain pixels from prior frames.

The application composer renders the frame and calls `wui_tk_yasl_window_present()` with the frame, damage list, and presentation state. For a GPU target, `wui_tk_yasl_window_present()` records whether the GPU submitted the frame. For a CPU target, `wui_tk_yasl_window_present()` submits the acquired framebuffer with `yasl_cpu_commit()`, passing the damage rectangle list for partial updates or `NULL` and `0` when the full surface changes. On Wayland, the acquired buffer contains the previous frame except after a resize or during continuous full repaints, so the renderer paints only damaged rows (`yasl_cpu_frame.preserved`). If the composer returns without committing an acquired CPU frame, `wui_tk_yasl_window_native_draw()` cancels the active acquisition with `yasl_cpu_discard()`.

## Shortcut input

The keymap matcher is stateless; the caller supplies the keymap to the shortcut router. The matcher ignores Caps Lock and Num Lock, preferring the layout character, then the shifted character, and then the US key position. Equal matches follow binding order, and removing a binding preserves the order of remaining bindings.

Shortcuts start on a key press; only font-size and scroll actions repeat, and a key repeat cannot start a shortcut after an ordinary key press. The shortcut router uses four bits per key to record its route, storing consumption state and the permitted repeat action. A held key cannot change its shortcut action: the router consumes the release even if modifiers change and consumes repeats when the chord no longer matches. A fresh key press clears any stale route for that key.

When the input queue is full, the shortcut router reports a dropped shortcut, the window prints an error, and the key remains consumed so it cannot become ordinary input. On macOS, text suppression applies only to the current key event; committed text outside that event does not inherit shortcut state.

The command palette routes editing shortcuts to the focused UI control. Focused text inputs support copy, paste, and select-all actions; selectable labels support copy and select-all actions.

## Input flow

The window converts YASL input events into `wui_tk_input_event` values in `src/host/yasl/native_input.c` in `wui_tk`. The shortcut router queues shortcut events and leaves ordinary key queueing to its caller. File drops carry `text/uri-list` bytes through `WUI_TK_INPUT_KIND_DROP_FILES`; the backend does not shell-quote paths.

The window core updates held keys and pointer state before the UI receives an event, and the UI client routes each event next. The inspector overlay shortcut runs first and ends routing. The application command hook receives other shortcuts next; if the hook executes a shortcut, routing ends, and otherwise the UI receives the shortcut. Keys, text, and paste go directly to the UI through the key surface (the top menu popup or the main surface). A key routes to the focused widget, or to the default focus when no widget has focus (in a terminal window, the terminal view is the default focus). The terminal root receives paste, file drops, shortcuts, and window focus. A key capture on a root runs before the focused widget, as the Settings window uses on its root. A consumed key does not request a frame on its own; a widget requests a frame through invalidation when widget state changes. A consumed key drops subsequent deferred text unless a key callback preserves that text with `wui_tk_surface_keep_key_text()`.

Each text event records its source. `WUI_TK_INPUT_TEXT_KEY` follows its key press or repeat, all chunks from that key preserve the same source, and a key release does not change its text route. `WUI_TK_INPUT_TEXT_COMMIT` is independent of the key route. The window drops text from a key that executes a command, while a widget that accepts the key receives its text. The router resolves that route during key dispatch so an earlier focus change in the same batch applies. When the shortcut queue is full, the window drops the command and delivers the text as typed input. The keymap reads the key surface's command scope via `wui_tk_surface_command_scope()`, starting at `wui_tk_surface_key_target()` and walking widget parents until finding a command scope. Focus loss clears held keys and the key text route; a tab change does not release held keys.

Terminal content reads the active program's input modes. `wsap_vtcore_input_encode_key()` and `wsap_vtcore_input_encode_mouse()` encode events without writing to the PTY, returning a status that distinguishes unhandled input, consumed input, encoded bytes, and overflow; only `WSAP_VTCORE_INPUT_BYTES` permits reading the returned buffer slice. Mouse encoding takes a cell position separately from the input event. `session_write_bytes()` writes encoded bytes in order, `session_paste()` filters pasted text and applies bracketed-paste mode, and terminal content shell-quotes file paths before pasting those paths.

The input queue owns copied paste and drop payloads, and a successful pop transfers ownership to the caller; call `wui_tk_input_event_release()` after dispatch. `wui_tk_input_queue_push_text()` returns the accepted byte count. Paste and file-drop helpers accept the complete payload or return zero.

## Event loop

`wsap_term` owns a single `yasl_loop` that drives sessions, the signal watch, the inspector socket, host timers, and the YASL display. Each session runs one worker thread that reads its PTY and parses output into `wsap_vtcore`, signaling the loop thread when new content or host events arrive so the loop thread dispatches those events and draws the next frame. Output arriving before that frame reads the terminal does not emit another signal. `app_run()` runs the event loop with `yasl_loop_run()`.

At the first `wui_tk_yasl_window_open()`, the window host passes the loop and an event callback to YASL. Each loop step executes in order:

1. YASL draws due surfaces and arms its display read.
2. The loop waits for a descriptor, timer, or display event.
3. YASL reads the display and passes each event to `wui_tk_yasl_host_dispatch_event()`.
4. Descriptor callbacks run, followed by due timers and signal callbacks.

Work schedules itself. Each dispatched event, `wui_tk_yasl_window_inject_input()`, `wui_tk_yasl_window_close()`, and an unpaced `wui_tk_yasl_window_redraw()` arms the host service timer—a zero-delay timer that reaps closed windows, runs the application service step, drains input, runs the service step again, and draws windows that requested a frame—so the loop does not sleep while work is pending.

The service step is the host's `service` hook, where `wsap_term` applies deferred model mutations outside every frame, such as destroying a closed tab's content after its close animation. The second service step and all frames in the same pass share a single timestamp returned by `wui_tk_yasl_window_frame_time_ms()`.

A paced window that requests a redraw (including during drawing, for the next animation frame) calls `wui_tk_yasl_window_redraw()`, which calls `yasl_surface_request_frame()`. That frame waits until the compositor shows the frame being drawn.

Host timers do not retain window references. A window that requires a future frame calls `wui_tk_yasl_window_wake_at()`; the host maintains a single wake timer across all windows and locates due windows when the timer fires, so closing a window does not require timer cleanup. Cursor blink and visual bell deadlines come from the terminal view tick.

A child process exit reaches its tab after the child's final output. On `SIGCHLD`, `session_reap_exited()` calls `pty_ring_end()`, the worker thread reads remaining bytes from the transports and parses those bytes into `wsap_vtcore` before reporting end-of-stream, and the tab closes after that report.

When the display disconnects permanently, `wsap_term` exits. If a Wayland compositor restarts, windows wait for the compositor to return.

## Unicode tables

`wui_tk`'s Unicode helpers reside in `src/base/unicode/` in `wui_tk`, providing the UTF-8 codec, width and emoji tables, and grapheme helpers. `wui_tk_utf8_printable_span()` replaces `wsap_vtcore_scan_printable_span()` for callers that use `wui_tk`. `subprojects/term/include/wsap_vtcore/unicode/` contains a second copy because `subprojects/term` builds independently without including `wui_tk` headers. `subprojects/term/tools/generate_unicode.py` generates the `term` copy, which is the source of truth. After regenerating `subprojects/term/include/wsap_vtcore/unicode/unicode_data.inc`, apply the same ranges to `src/base/unicode/unicode_data.inc` in `wui_tk`: rename `WSAP_VTCORE_UNICODE_DATA_VERSION` to `UNICODE_DATA_VERSION`, rename `struct wsap_vtcore_unicode_range` to `struct unicode_range`, and prefix each table with `unicode_table_` (such as `unicode_table_zero_width` and `unicode_table_wide`). `unicode-parity-test` compares both copies and fails on any mismatch.

## Tests

`accessibility-atspi-test` verifies the Linux accessibility adapter using a private accessibility bus and a headless compositor. It requires Sway, `dbus-run-session`, `at-spi2-core`, Python GI, and the AT-SPI typelib, skipping when any tool, GI, or typelib is absent. Enable this test with `-Dintegration_tests=true`.

Tests share one link per source library by default while running each test in a separate process; test names and binary paths remain unchanged. Tests that require arguments, stubs, or allocation overrides keep separate binaries. Set `-Dtest_link_groups=false` to link every test as a separate binary (this option preserves LTO). Grouped tests must use `int main(void)` and return an exit status explicitly; tag tests with arguments or symbol overrides as `standalone` in their `tests/meson.build` row.

| Command | Scope |
|---|---|
| `meson test -C build --print-errorlogs` | Regular host tests (Make compatibility: `make test`) |
| `meson setup build-asan -Db_sanitize=address,undefined && meson test -C build-asan --setup=asan --print-errorlogs` | Address, leak, and undefined behavior checks (`make test-asan`) |
| `meson setup build-tsan -Db_sanitize=thread && meson test -C build-tsan --setup=tsan --print-errorlogs` | Thread checks (`make test-tsan`) |
| `CC=clang meson setup build-msan -Db_sanitize=memory -Db_lundef=false && meson test -C build-msan --setup=msan --print-errorlogs` | Memory checks excluding the `extlib` suite, Linux only (`make test-msan`) |
| `meson setup build-fuzz -Dwrite_fuzz_seeds=50000 && meson test -C build-fuzz write-fuzz-test --timeout-multiplier=0 --print-errorlogs` | 50,000 parser fuzz seeds (`make test-fuzz`) |
| `meson test -C build --suite isa --print-errorlogs` | ISA tests |

Linux Wayland tests require Wayland client development files (`wayland-client`), `xkbcommon`, and `wayland-scanner`; protocol XML files for test helpers are vendored under `tests/helpers/`. Configuring with `-Dintegration_tests=true -Dkitty_tests=true` (also enabled by `make test` on Linux) adds Sway integration tests and Kitty parser tests on Linux. Sway integration tests require `sway`, `swaymsg`, and `grim`. Font and render tests require JetBrains Mono, CJK, color emoji, and musical symbol fonts; JetBrains Mono is the reference family, and without it some font checks fail or skip. Render and font tests configure grayscale antialiasing explicitly and also check raster invariants with RGB subpixel antialiasing so host Fontconfig settings do not affect results.

`python3 tools/test-matrix.py` runs sanitizer checks across CPU targets. On x86-64, the default targets are `native`, `x86-64-v2`, `x86-64-v3`, and `znver5`; the CPU and compiler must support each target. Pass `--isas` to run only `native`.

## Benchmarks

Run benchmarks from an optimized build without sanitizers.

Application benchmarks share clocks and sample statistics in `benchmarks/bench.h`. `BENCH_RUN` executes one warmup batch and seven timed batches with an inline workload that does not require a callback or context object. UI microbenchmarks report nanoseconds per operation, running 1,000 layout passes per batch. The frame benchmark keeps its four scenarios and per-scenario limits. Reports select the upper-middle sample for even sample counts.

Terminal core benchmarks use `subprojects/term/benchmarks/bench.h` so `subprojects/term` stays independent of the application and preserves its percentile rules.

`termbench` is a C benchmark built with `meson compile -C build termbench`. It prepares text and 256 changing color frames before timing writes. Each case writes 64 MiB (`small`), 1 GiB (`normal`), or 16 GiB (`large`) with write requests of at most 64 KiB. The timer stops when the final write returns; because the terminal's 1 MiB pipe can still buffer bytes at that point, keep each payload size much larger than the pipe capacity. The report format version is `termbench-v3`; because workloads and byte counts differ from TermMarkV2, record new baselines.

```sh
meson test -C build --benchmark term-write-bench --verbose
meson test -C build --benchmark render-bench --verbose
meson compile -C build term-live-bench
```

Live profiling requires a desktop session and uses `perf` on Linux and `sample` on macOS. Recorded measurements and methods reside in [benchmarks/README.md](../benchmarks/README.md).

| Tool | Purpose |
|---|---|
| `benchmarks/run-termbench.sh [size] [test]` | Run `termbench` inside `wsap_term` |
| `benchmarks/run-termbench-headless.sh` | Run the live benchmark under private headless Sway (`WSAP_BUILD_DIR` overrides `build/`) |
| `python3 tools/dev/with_sway.py -- COMMAND [ARGS]` | Run a command with private Wayland and Sway IPC sockets (`--config PATH` before `--` selects a Sway config) |
| `tools/ab.sh CASE N BIN_A BIN_B` | Alternate benchmark runs and report medians |
| `tools/analyze.sh` | Run static checks |
| `python3 tools/dev/dirgraph.py build` | Validate library include dependencies |
| `python3 tools/loc_per_function.py src` | Count code lines per function |
| `python3 tools/dev/one_liners.py build` | List one-line functions and their call sites |
| `python3 tools/build_macos_icon.py` | Build the macOS icon with `resvg` and `iconutil` |

## Sanitizers

Sanitizer targets use separate build directories and clear `LD_PRELOAD` and `DYLD_INSERT_LIBRARIES` before each run. The preload shim and its exec helper remain unsanitized. The `term` and `yasl` subprojects define matching `asan`, `tsan`, and `msan` setups so `meson test --setup NAME` covers the entire tree. The MSan build uses Clang with `-Db_lundef=false` because Clang links the sanitizer runtime only into executables. MemorySanitizer does not support macOS, so `make test-sanitizers` skips MSan on macOS.

Run MemorySanitizer directly with:

```sh
meson test -C build-msan --setup=msan --print-errorlogs
```

The `msan` test setup excludes the `extlib` suite. Tests that call uninstrumented system libraries, such as Fontconfig, require the `extlib` tag in `tests/meson.build` to avoid false positives under MemorySanitizer.

`tests/tsan.supp` suppresses GLib finalizers, `tests/asan.supp` suppresses the macOS CoreGraphics PDF lexer overread, and `tests/lsan.supp` suppresses Mesa Vulkan one-time allocations across driver unload. Keep suppressions restricted to system libraries.

The regular suite runs `write-fuzz-test` with 1,000 seeds. Set `-Dwrite_fuzz_seeds=50000` and `--timeout-multiplier=0` for the full workload (also wrapped by `make test-fuzz`).
