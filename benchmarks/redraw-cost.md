# Redraw cost

Recorded: 2026-12-29, Ryzen 7 9700X, Linux 7.4, GCC, `-O3 -march=native -flto`

These tables compare the CPU time and thread wakes of a visible or hidden
window before and after three changes. The baseline is `wsap_term` `e233b50`
with `wui_tk` `d808d02`.

| Change | Repository | Applies to |
| --- | --- | --- |
| YASL returns CPU buffers that contain the previous frame, so the renderer paints only the damage | `wui_tk` | CPU renderer on Wayland |
| YASL detects hidden Vulkan windows on compositors with `xdg_toplevel` version 5 or lower | `wui_tk` | Vulkan renderer on Wayland |
| The PTY worker sends no output wake until a frame reads the terminal | `wsap_term` | All renderers |

Each window is 1280×800 on a private headless Sway at 60 Hz. CPU time is
user and system time of all threads in milliseconds per second. Wakes are
voluntary context switches per second. Sway time is the CPU time of the
compositor. The values are medians of three interleaved 4 s runs for the CPU
renderer and two interleaved 3 s runs for the Vulkan renderer. The runs did
not measure watts.

## CPU renderer

| Workload | Terminal ms/s | Wakes/s | Sway ms/s |
| --- | ---: | ---: | ---: |
| Idle, steady cursor | 0.00 → 0.00 | 0 → 0 | 0.00 → 0.00 |
| Idle, blinking cursor | 1.00 → 0.22 | 10 → 4 | 0.81 → 0.24 |
| Typing, 10 keys/s | 5.86 → 2.06 | 73 → 42 | 4.63 → 1.52 |
| Spinner, 10 updates/s | 4.84 → 1.25 | 60 → 30 | 3.69 → 0.85 |
| Log, 10 lines/s | 5.16 → 4.45 | 61 → 50 | 3.39 → 2.80 |
| Log, 200 lines/s | 18.35 → 17.56 | 575 → 419 | 9.54 → 9.78 |
| Full-screen redraw, 2/s | 2.50 → 2.68 | 13 → 12 | 0.81 → 0.94 |
| Full-screen redraw, 60/s | 24.83 → 24.50 | 315 → 286 | 10.52 → 10.50 |
| Pointer motion, 125 events/s | 3.35 → 3.66 | 125 → 125 | 2.43 → 4.41 |
| Output flood | 1036 → 1030 | 4096 → 403 | 20.36 → 20.74 |
| Hidden window, log, 200 lines/s | 4.76 → 2.87 | 400 → 200 | 0.00 → 0.00 |
| Hidden window, full-screen redraw, 60/s | 2.50 → 1.75 | 120 → 60 | 0.00 → 0.00 |

## Vulkan renderer

| Workload | Terminal ms/s | Wakes/s |
| --- | ---: | ---: |
| Idle, blinking cursor | 1.05 → 0.83 | 10 → 10 |
| Typing, 10 keys/s | 5.22 → 5.47 | 71 → 68 |
| Spinner, 10 updates/s | 4.40 → 4.25 | 64 → 66 |
| Log, 200 lines/s | 22.54 → 17.29 | 830 → 715 |
| Full-screen redraw, 60/s | 32.66 → 35.75 | 534 → 538 |
| Output flood | 1027 → 1015 | 4176 → 476 |
| Hidden window, log, 200 lines/s | 15.80 → 1.93 | 690 → 202 |
| Hidden window, full-screen redraw, 60/s | 25.55 → 1.46 | 388 → 62 |

Differences below about 1 ms/s are within the run-to-run variation. Vulkan
results vary more: the same binary measured 19.6 and 33.0 ms/s in separate
runs of one workload. While a window is hidden, its loop thread does not wake
for output. The remaining cost is the worker, which still reads and parses.

## Input latency

`input-latency-bench` ran with the Wayland injector and 500 samples per build
and renderer. The CPU runs used the pixman renderer of Sway, and the Vulkan
runs used its GLES 2 renderer. On pixman, `renderer = vulkan` falls back to the
CPU renderer.

| Renderer | Interval | p50 | p99 |
| --- | --- | ---: | ---: |
| CPU | Key injection to commit | 0.345 → 0.221 ms | 0.558 → 0.458 ms |
| CPU | Key injection to presentation report | 0.428 → 0.307 ms | 0.677 → 0.595 ms |
| Vulkan | Key injection to commit | 0.478 → 0.476 ms | 1.525 → 1.588 ms |
| Vulkan | Key injection to presentation report | 0.935 → 0.961 ms | 3.937 → 3.895 ms |

`tests/app/integration/redraw_cost_test.py` checks that a change of a single
cell damages at most 64 pixel rows and that output does not wake a hidden
window.
