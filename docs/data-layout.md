# Data layout

Terminal cells, PTY reader state, and terminal storage use fixed memory layouts for cache locality and SIMD access.

## Inspect a type

Compile debug binaries and inspect structure layouts with `pahole`:

```sh
meson configure build -Ddebug=true
meson compile -C build
pahole -C cell build/bin/wsap_term
pahole -C pty_ring build/bin/wsap_term
```

## Cells

`struct cell` is private to `wsap_vtcore` in `subprojects/term/src/cell.h`; the public snapshot type is `struct wsap_vtcore_cell`.

| Field | Type | Byte offset |
|---|---|---:|
| `c` | `uint32_t` | 0 |
| `fg` | `uint32_t` | 4 |
| `bg` | `uint32_t` | 8 |
| `flags` | `uint16_t` | 12 |
| `pad` | `uint16_t` | 14 |

**Cell size:** 16 bytes; four cells fit in a 512-bit SIMD register.

Update the SIMD kernels whenever a change alters `struct cell`. Color fields store ARGB values or palette indices directly without conversion; the renderer resolves palette indices during frame painting, and a palette change triggers a full canvas repaint.

## PTY ring

`src/pty/ring.h` defines `struct pty_ring`. The worker thread reads PTY output into `buf` and parses bytes directly without storing a duplicate copy. The worker thread sets `wake_pending` before writing to `event_wr`, and the event loop thread reads `event_fd` and clears `wake_pending`. The event loop thread sets `output_held` when a frame is due and clears `output_held` before that frame reads the terminal; the worker does not send an output wake while `output_held` is set. The atomic flags `end_requested` and `end_published` synchronize stream termination between threads. These atomic fields do not require separate cache-line alignment because event signaling occurs infrequently relative to PTY parsing.

## Terminal storage

| Storage | Role |
|---|---|
| `scr`, `alt_scr` | Screen row rings, cell slabs, and text slabs |
| `spare`, `resize` | Reusable resize storage |
| `struct srow` | Row data, identity, version, length, kind, and flags |
| `struct hist` | Logical lines stored in 16-byte parts on 64 KiB pages |

Resizing the primary screen reflows logical lines; resizing the alternate screen preserves the saved primary screen. Every storage structure must remain valid when zero-initialized.

Benchmark storage changes with `term-write-bench` (commands in [Development](development.md#benchmarks)).
