# Development notes

This guide covers application architecture, input and frame flow, and development checks.

For the UI API and a screen example, see [UI library](https://github.com/wenekar/wui_tk/blob/main/docs/ui-library-state.md) in `wui_tk`.

## Native windows

yasl owns native windows, the event loop, input, and frame pacing. `subprojects/yasl/include/yasl/yasl.h` defines its surface and event contracts.

`src/host/yasl/window.c` in `wui_tk` creates one yasl surface for each window and a separate yasl popup surface for each menu popup. The window tracks the framebuffer history of each surface.

`wui_tk_yasl_window_native_draw()` prepares the render target of a native surface for the app composer. For a CPU surface, `wui_tk_yasl_window_native_draw()` acquires a borrowed framebuffer with `yasl_cpu_acquire()`. When `yasl_cpu_acquire()` returns `-EAGAIN`, the window schedules a retry on the next frame; when the acquired buffer has invalid dimensions or a row stride that does not match tightly packed 32-bit pixels, `wui_tk_yasl_window_native_draw()` cancels the acquisition with `yasl_cpu_discard()`. Otherwise, `wui_tk_yasl_window_native_draw()` passes the borrowed buffer to the app composer as a fresh `wui_tk_framebuffer` because the acquired display buffer does not retain pixels from prior frames.

The app composer renders the frame and calls `wui_tk_yasl_window_present()` with the frame, the damage list, and the presentation state. For a GPU target, `wui_tk_yasl_window_present()` records whether the GPU submitted the frame. For a CPU target, `wui_tk_yasl_window_present()` submits the acquired framebuffer with `yasl_cpu_commit()`, passing the damage rectangle list for partial updates or `NULL` and `0` when the full surface changes. On Wayland, the acquired buffer contains the previous frame, except after a resize or during continuous full repaints, so the renderer paints only the damaged rows (`yasl_cpu_frame.preserved`). If the composer returns without committing an acquired CPU frame, `wui_tk_yasl_window_native_draw()` cancels the active acquisition with `yasl_cpu_discard()`.

## Shortcut input

The keymap matcher has no event state.
The caller supplies the keymap to the shortcut router.
The matcher ignores Caps Lock and Num Lock.
It prefers the layout character, then the shifted character, then the US key position.
Equal matches use binding order.
Removing a binding preserves the order of the other bindings.

Shortcuts start on a key press.
Only font size and scroll actions repeat.
A repeat cannot start a shortcut after an ordinary key press.
The router uses four bits per key to record its route.
A route records consumption and the allowed repeat action.
A held key cannot change its shortcut action.
It consumes the release even if the modifiers change.
It also consumes repeats when the chord no longer matches.
A fresh press clears a stale route for that key.

The router reports a dropped shortcut when the input queue is full.
The window prints an error for this result.
The key stays consumed so it cannot become ordinary input.
On macOS, text suppression applies only to the current key event.
Committed text outside that event does not inherit shortcut state.

The command palette sends editing shortcuts to the focused UI control.
Copy, paste, and select-all actions work in focused text inputs.
Selectable labels support copy and select-all actions.

## Input flow

The window converts yasl input events into `wui_tk_input_event` values in `src/host/yasl/native_input.c` in `wui_tk`. The shortcut router queues shortcut events and leaves ordinary key queueing to its caller. File drops carry `text/uri-list` bytes through `WUI_TK_INPUT_KIND_DROP_FILES`. The backend does not quote paths for a shell.

The window core updates held keys and the pointer before the UI receives an event, and the UI client routes each event next. The inspector overlay shortcut runs first and ends routing. The app command hook receives other shortcuts next; if the hook runs a shortcut, routing ends, and otherwise the UI receives the shortcut. Keys, text, and paste go straight to the UI through the key surface, which is the top menu popup or the main surface. A key goes to the focused widget, or to the default focus when no widget has focus; in a terminal window, the terminal view is the default focus. The terminal root receives paste, file drops, shortcuts, and window focus. A key capture on a root runs before the focused widget, as Settings uses on its root. A handled key does not request a frame on its own; a widget requests a frame through invalidation when widget state changes. A handled key drops following text when the key defers its text, unless a key handler preserves that text with `wui_tk_surface_keep_key_text()`.

Each text event records its source. `WUI_TK_INPUT_TEXT_KEY` follows its key press or repeat, all chunks from that key preserve the same source, and a key release does not change its text route. `WUI_TK_INPUT_TEXT_COMMIT` is independent of the key route. The window drops the text of a key that runs a command, while a widget that accepts the key receives its text. The router decides that route when the key is dispatched, so a focus change earlier in the batch applies. When the shortcut queue is full, the command is dropped and the text is typed. The keymap reads the command scope of the key surface via `wui_tk_surface_command_scope()`, starting at `wui_tk_surface_key_target()` and walking widget parents until the walk finds a command scope. Focus loss clears held keys and the key text route; a tab change does not release held keys.

Terminal content reads the input modes of the active program. `wsap_vtcore_input_encode_key()` and `wsap_vtcore_input_encode_mouse()` encode events without writing to the PTY, returning a status that distinguishes unhandled input, consumed input, encoded bytes, and overflow; only `WSAP_VTCORE_INPUT_BYTES` permits reading the returned buffer slice. Mouse encoding takes a cell position separately from the input event. `session_write_bytes()` writes encoded bytes in order, `session_paste()` filters pasted text and applies bracketed-paste mode, and terminal content quotes file paths before pasting those paths.

The input queue owns copied paste and drop payloads, and a successful pop transfers that ownership to the caller. Call `wui_tk_input_event_release()` after dispatch. `wui_tk_input_queue_push_text()` returns the accepted byte count. Paste and file-drop helpers accept the complete payload or return zero.

## Event loop

The app owns a single `yasl_loop` that runs the sessions, the signal watch, the inspector socket, the host timers, and the yasl display. Each session runs one worker thread that reads its PTY and parses the output into the terminal, signaling the loop thread when the terminal has new content or host events so the loop thread dispatches those events and draws the next frame. Output that arrives before that frame reads the terminal causes no further signal. `app_run()` runs the loop with `yasl_loop_run()`.

At the first `wui_tk_yasl_window_open()`, the window host gives yasl the loop and an event callback. Each loop step then runs in this order:

1. yasl draws the surfaces that are due and arms its display read.
2. The loop waits for a descriptor, a timer, or the display.
3. yasl reads the display and passes each event to `wui_tk_yasl_host_dispatch_event()`.
4. Descriptor callbacks run, followed by due timers and signal callbacks.

Work schedules itself. Each dispatched event, `wui_tk_yasl_window_inject_input()`, `wui_tk_yasl_window_close()`, and an unpaced `wui_tk_yasl_window_redraw()` arms the host service timer, a zero-delay timer that reaps closed windows, runs the app service step, drains input, runs the service step again, and draws windows that requested a frame. Thus the loop does not wait while work is pending.

The service step is the `service` hook of the host, where the app applies deferred model changes outside every frame, such as destroying the content of a closed tab after the close animation. The second service step and the frames of the same pass share one timestamp, which `wui_tk_yasl_window_frame_time_ms()` returns during the pass.

A paced window that requests a redraw (including while drawing, for the next frame of an animation) calls `wui_tk_yasl_window_redraw()`, which calls `yasl_surface_request_frame()`. That frame waits until the compositor shows the frame being drawn.

No timer retains a window reference. A window that requires a future frame calls `wui_tk_yasl_window_wake_at()`, and the host maintains one wake timer across all windows and locates due windows when the timer fires, so a closed window requires no timer cleanup. The cursor blink and the visual bell are deadlines that the terminal view tick returns.

A child process exit reaches its tab after the child's final output. On SIGCHLD, `session_reap_exited()` calls `pty_ring_end()`, the worker thread reads remaining bytes from the transports and parses those bytes into the terminal before reporting end-of-stream, and the tab closes after that report.

When the display is lost and cannot reconnect, the app exits. If a Wayland compositor restarts, windows wait for the compositor to return.

## Unicode tables

The `wui_tk` copy of the Unicode helpers lives in `src/base/unicode/` in `wui_tk`, providing the UTF-8 codec, the width and emoji tables, and the grapheme helpers. `wui_tk_utf8_printable_span()` replaces `wsap_vtcore_scan_printable_span()` for code that uses `wui_tk`. `subprojects/term/include/wsap_vtcore/unicode/` contains a second copy because the `term` subproject builds independently and does not include `wui_tk` headers. `subprojects/term/tools/generate_unicode.py` generates the `term` copy, which is the source of truth. After regenerating `subprojects/term/include/wsap_vtcore/unicode/unicode_data.inc`, apply the same ranges to `src/base/unicode/unicode_data.inc` in `wui_tk`: rename `WSAP_VTCORE_UNICODE_DATA_VERSION` to `UNICODE_DATA_VERSION`, rename `struct wsap_vtcore_unicode_range` to `struct unicode_range`, and give each table the `unicode_table_` prefix (for example, `unicode_table_zero_width` and `unicode_table_wide`). `unicode-parity-test` compares both copies and fails when they disagree.

## Tests

`accessibility-atspi-test` checks the Linux accessibility adapter.
It needs Sway, `dbus-run-session`, at-spi2-core, Python GI, and the AT-SPI typelib.
It skips if the tools, GI, or typelib are absent.
It uses a private accessibility bus and a headless compositor.
Enable it with `-Dintegration_tests=true`.

Tests share one link per source library by default.
Each test starts in a separate process.
Test names and binary paths stay the same.
Tests with arguments, stubs, or allocation overrides keep separate binaries.
Set `-Dtest_link_groups=false` to link all tests as separate binaries.
This option keeps LTO enabled.

Grouped tests must use `int main(void)` and return a status explicitly.
Give a test with arguments or symbol overrides the `standalone` tag in its
`tests/meson.build` row.

| Command | Scope |
|---|---|
| `meson test -C build --print-errorlogs` | Regular host tests (Make compatibility: `make test`) |
| `meson setup build-asan -Db_sanitize=address,undefined && meson test -C build-asan --setup=asan --print-errorlogs` | Address, leak, and undefined behavior checks (`make test-asan`) |
| `meson setup build-tsan -Db_sanitize=thread && meson test -C build-tsan --setup=tsan --print-errorlogs` | Thread checks (`make test-tsan`) |
| `CC=clang meson setup build-msan -Db_sanitize=memory -Db_lundef=false && meson test -C build-msan --setup=msan --print-errorlogs` | Memory checks without the `extlib` suite, Linux only (`make test-msan`) |
| `meson setup build-fuzz -Dwrite_fuzz_seeds=50000 && meson test -C build-fuzz write-fuzz-test --timeout-multiplier=0 --print-errorlogs` | 50,000 parser fuzz seeds (`make test-fuzz`) |
| `meson test -C build --suite isa --print-errorlogs` | ISA tests |

Linux Wayland tests require Wayland client development files (`wayland-client`), `xkbcommon`, and `wayland-scanner`; protocol XML files for test helpers are vendored under `tests/helpers/`. Configuring with `-Dintegration_tests=true -Dkitty_tests=true` (also enabled by `make test` on Linux) adds the Sway integration tests and Kitty parser tests on Linux. The Sway integration tests require `sway`, `swaymsg`, and `grim`. Font and render tests require JetBrains Mono, CJK, color emoji, and musical symbol fonts; JetBrains Mono is the reference family, and without it some font checks fail or skip. The render and font tests set grayscale antialiasing explicitly and also check raster invariants with RGB subpixel antialiasing, so host Fontconfig settings do not change the results.

`python3 tools/test-matrix.py` runs sanitizer checks across CPU targets.
On x86-64, the default targets are native, x86-64-v2, x86-64-v3, and znver5.
The CPU and compiler must support each target.
Use `--isas` for native only.

## Benchmarks

Run benchmarks from an optimized build without sanitizers.

The app benchmarks share clocks and sample statistics in `benchmarks/bench.h`.
`BENCH_RUN` runs one warmup batch and seven timed batches.
The workload stays inline. It needs no callback or context object.
The UI microbenchmarks report nanoseconds per operation.
Their layout case runs 1,000 passes per batch.
The frame benchmark keeps its four scenarios and per-scenario limits.
Reports use the upper middle sample for even sample counts.

The term benchmarks use `subprojects/term/benchmarks/bench.h`.
This keeps the term project independent of the app.
The term benchmarks keep their existing percentile rules.

`termbench` is a C program. Build it with `meson compile -C build termbench`.
It prepares text and 256 changing color frames before it times the writes.
Each case writes 64 MiB for `small`, 1 GiB for `normal`, or 16 GiB for `large`.
Each write request is at most 64 KiB.
The timer stops when the last write returns.
The terminal's 1 MiB pipe can still hold data at that time.
Keep each size much larger than that pipe.
The report version is `termbench-v3`.
The workloads and byte counts differ from TermMarkV2. Record new baselines.

```sh
meson test -C build --benchmark term-write-bench --verbose
meson test -C build --benchmark render-bench --verbose
meson compile -C build term-live-bench
```

The live profile needs a desktop session.
It uses `perf` on Linux and `sample` on macOS.
Reports go in `benchmarks/`.

| Tool | Purpose |
| --- | --- |
| `benchmarks/run-termbench.sh [size] [test]` | Run termbench in the terminal. |
| `benchmarks/run-termbench-headless.sh` | Run the live benchmark under private headless Sway. Set `WSAP_BUILD_DIR` to select a build directory other than `build/`. |
| `python3 tools/dev/with_sway.py -- COMMAND [ARGS]` | Run a command with private Wayland and Sway IPC sockets. Pass `--config PATH` before `--` to use a custom Sway configuration. |
| `tools/ab.sh CASE N BIN_A BIN_B` | Alternate benchmark runs and report medians. |
| `tools/analyze.sh` | Run static checks. |
| `python3 tools/dev/dirgraph.py build` | Check library dependencies. |
| `python3 tools/loc_per_function.py src` | Count code lines per function. |
| `python3 tools/dev/one_liners.py build` | List one-line functions and how code uses them. |
| `python3 tools/build_macos_icon.py` | Build the macOS icon with resvg and iconutil. |

See [performance reports](../benchmarks/) for results and methods.

## Sanitizers

Sanitizer targets use separate build directories and clear `LD_PRELOAD` and `DYLD_INSERT_LIBRARIES` before each run. The preload shim and its exec helper remain unsanitized. The `term` and `yasl` subprojects define the same `asan`, `tsan`, and `msan` setups, so `meson test --setup NAME` runs the whole tree. The MSan build uses Clang with `-Db_lundef=false` because Clang links the sanitizer runtime only into executables. MemorySanitizer does not support macOS, so `make test-sanitizers` skips it there.

For a direct MemorySanitizer run:

```sh
meson test -C build-msan --setup=msan --print-errorlogs
```

The `msan` test setup excludes the `extlib` suite. Tests that call uninstrumented system libraries, such as Fontconfig, need the `extlib` tag in `tests/meson.build` so MemorySanitizer runs avoid false positives from uninstrumented libraries.

`tests/tsan.supp` suppresses GLib finalizers.
`tests/asan.supp` suppresses the macOS CoreGraphics PDF lexer overread.
`tests/lsan.supp` suppresses Mesa Vulkan one-time allocations across driver unload.
Keep suppressions limited to system code.

The regular suite runs `write-fuzz-test` with 1,000 seeds.
Set `-Dwrite_fuzz_seeds=50000` and `--timeout-multiplier=0` for the full workload (also wrapped by `make test-fuzz`).
