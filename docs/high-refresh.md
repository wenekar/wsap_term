# High-refresh displays

This guide explains how the window layer paces frames and reports presentation. The display refresh rate sets the frame interval; it does not guarantee that each input appears within one interval.

## Frame stages

The frame pipeline has four distinct stages.
Do not mix these stages in debug reports, tests, or benchmarks.

| Stage | Meaning |
| --- | --- |
| Draw | The loop builds and encodes a frame |
| Submission | The GPU or surface accepts the frame; the frame is not on screen |
| GPU completion | The GPU finishes the frame and frees the frame slot |
| Presentation | The display shows the frame, or the window system schedules an estimated presentation report |

The `--stats-ms` option prints one line for each interval:

    [stats   7.52s] frames=752 drop=2 submit=750 present=748 fps=99.8 dt(ms) ...

- `frames` counts draw passes, including passes that could not start drawing. Those passes do not count as submitted or dropped.
- `submit` counts passes accepted by the GPU or the surface.
- `drop` counts passes that did not submit. A busy GPU or a missing drawable causes a drop, and the window requests the next frame.
- `present` counts non-discarded presentation reports delivered by the window host or renderer. On Linux, this counter includes Wayland CPU (`wp_presentation`), Wayland Vulkan (`VK_EXT_present_timing`), X11 CPU (`PresentPixmap`), and X11 Vulkan (`VK_EXT_present_timing`) reports; on macOS, this counter includes Metal drawable reports. The counter stays zero when no presentation source is available (for example, Vulkan without `VK_EXT_present_timing` or Wayland without `wp_presentation`). The counter updates when read, even when the window draws nothing, because reports do not wait for a draw pass.

The display presents a submitted frame one or more refreshes later, and discarded frames do not increment `present`.

## Pacing

A window uses one of two pacing modes:

- With `vsync = true`, the window host paces continuous output (such as streaming terminal output or animations) separately from on-demand input. On Linux, when recent presentation reports establish a refresh phase (Wayland CPU, Wayland Vulkan, X11 CPU, or X11 Vulkan), the YASL window host schedules continuous frames with a one-shot frame timer so each frame starts just in time for the next achievable refresh. Vulkan swapchains also attach `VkPresentTimingInfoEXT.targetTime` and switch per present between `MAILBOX` for untargeted on-demand bursts and `FIFO` for targeted continuous frames (or use `FIFO_LATEST_READY` when offered). Keyboard echo, clicks, and other on-demand updates after idle start immediately instead of waiting for the next refresh callback. Under Vulkan, pointer motion and scrolling are paced like continuous output, because a mouse can report 1,000 times per second and the display shows only one frame per refresh. Without a refresh phase, drawing waits for the next display callback (or a Cocoa fallback timer when no display tick arrives). On X11, the YASL window host configures fixed-refresh pacing only and derives the refresh grid from estimated Present timestamps. On Wayland, Vulkan (`refreshInterval == UINT64_MAX`) and `wp_presentation` v3 reports detect variable refresh rate and pace at the shortest refresh interval.
- With `vsync = false`, drawing starts immediately without display pacing or presentation target times. Screen tearing can occur, and acquisition can block or fail when no drawable is free, depending on the backend.

The display link of a macOS window measures its own refresh period.
On a ProMotion display, this period varies with the system refresh rate.
A frame request uses this period for its fallback timer.

## Cocoa pacing by refresh rate

The table describes Cocoa behavior. The tick intervals are nominal, not measured frame times.

| Case | 60 Hz fixed | 120 Hz fixed | 240 Hz fixed | 120 Hz variable (ProMotion) |
| --- | --- | --- | --- | --- |
| vsync on | One frame per 16.7 ms tick. | One frame per 8.3 ms tick. | One frame per 4.2 ms tick. | One frame per tick. The tick matches the active system rate. |
| vsync off | Draws immediately. Screen tearing is possible. | Draws immediately. Screen tearing is possible. | Draws immediately. Screen tearing is possible. | Draws immediately. Screen tearing is possible. |
| Monitor move | The link tracks the new display and measures its period. | Same. | Same. | The link measures the new refresh rate after the move. |
| Scale change | `drawableSize` changes to points × scale. A frame with a mismatched drawable size drops and redraws. | Same. | Same. | Same. |
| Live resize | The frame draws immediately and presents in the Core Animation transaction without waiting for a tick. | Same. | Same. | Same. |
| Idle, then wake | The link pauses after 8 idle frames. A wake event triggers an immediate draw. | Same. | Same. | Same. |
| Occluded | The window suspends drawing while occluded. It resumes drawing when visible. | Same. | Same. | Same. |

Metal has three frame slots. When all are busy, the renderer drops the frame and the window requests another. In `wsap_term`, a separate worker parses PTY output. Snapshot capture can wait for that worker to release the terminal writer lock.

## Presentation feedback on Linux

On Linux, `wui_tk` delivers presentation reports through the same `wui_tk_host_observer` interface used on macOS. All report timestamps use `CLOCK_MONOTONIC` nanoseconds (`wui_tk_time_now_ns()`). The `begin_present` callback runs on the UI thread before the host or renderer queues a tracked frame; `on_presented` runs on the UI thread for YASL CPU and OpenGL frames and on the Vulkan presentation feedback thread (or UI thread) for Vulkan frames.

**Status:** as of 2026-12-06. The table lists the Linux presentation sources provided by `wui_tk` and vendored YASL.

| Source | Platform | Timestamp origin | Flags and notes |
| --- | --- | --- | --- |
| YASL CPU | Wayland | `wp_presentation` (up to v3), converted to `CLOCK_MONOTONIC` | `VSYNC`, `HW_CLOCK`, `HW_COMPLETION`, `ZERO_COPY`, and rate flags come from compositor presentation kind bits (headless Weston and sway do not set any kind bits); reports `UNTRACKED` when `wp_presentation` is absent or the display disconnects |
| Vulkan | Wayland | `VK_EXT_present_timing` (rev 3+) with `VK_KHR_present_id2` and `VK_KHR_calibrated_timestamps` | `VSYNC` follows the swapchain present mode (`FIFO`, `FIFO_LATEST_READY`, or `MAILBOX` with a display stage; clear for `IMMEDIATE`, `FIFO_RELAXED`, and `ESTIMATED`); detects variable refresh rate from `refreshInterval == UINT64_MAX`; untracked when required extensions are absent |
| YASL CPU | X11 | X11 Present (`PresentPixmap` with two MIT-SHM shared pixmaps) | Marked `ESTIMATED` (`VSYNC`, `HW_CLOCK`, and `HW_COMPLETION` clear); `Skip` reports discarded; reports `UNTRACKED` when Present, shared pixmaps, or a 32-bit TrueColor direct format is unavailable |
| Vulkan | X11 and Xwayland | `VK_EXT_present_timing` (Present UST on Xorg; `REQUEST_DEQUEUED` on Xwayland) | YASL window host marks shown reports `ESTIMATED` and `FIXED_RATE` with `VSYNC`, `HW_CLOCK`, and `HW_COMPLETION` clear; untracked when required extensions are absent |
| YASL OpenGL (`yasl_gl_present()`) | Wayland and X11 | `wp_presentation` on Wayland; X11 Present completions with Mesa DRI3 | Synced Xorg flips set `VSYNC`, `HW_CLOCK`, `HW_COMPLETION`, and `ZERO_COPY`; Xorg copies and Xwayland presents set `ESTIMATED`; zink and other drivers report `UNTRACKED` |

As of 2026-12-06, `wsap_term` uses CPU or Vulkan rendering on Linux rather than OpenGL. In `wsap_term`, `probe_on_presented` (`src/app/app.c`) translates `WUI_TK_HOST_PRESENT_VSYNC`, `WUI_TK_HOST_PRESENT_HW_CLOCK`, `WUI_TK_HOST_PRESENT_HW_COMPLETION`, `WUI_TK_HOST_PRESENT_ZERO_COPY`, and `WUI_TK_HOST_PRESENT_ESTIMATED` into the shared-memory latency probe bitmask through `wsap_latency_probe_flags_from_host()`. When `WUI_TK_HOST_PRESENT_ESTIMATED` is set, the translation keeps display-timing bits (`VSYNC`, `HW_CLOCK`, and `HW_COMPLETION`) clear because the timestamp records platform scheduling or copy completion rather than display scanout. Discarded reports (including `WUI_TK_HOST_PRESENT_UNTRACKED`) pass `presented_ns = 0` so the probe records a discard without setting `presentation_supported`.

## Presentation feedback on macOS

The Metal backend attaches a presentation handler to the drawable of each frame.
The handler reads `presentedTime` and the execution timestamp.
It writes both timestamps to the latency probe.
The frame carries the request identity into the handler.
Out-of-order feedback cannot complete a different sample.

- `presentedTime` is zero when the display does not show the frame.
  In this case, the probe records a discard instead of a presentation.
- A valid presentation sets the supported flag of the probe.
  This includes startup frames without a request sample.
  The benchmark reads this flag before start.
  The benchmark does not depend on a finished sample.
- The system publishes one record per sample.
  Only the first presentation of a sample counts.
  A duplicate report cannot modify an existing record.
  A delayed report for an old sample cannot complete a newer sample.
  The probe checks the request identity under the record lock.
  This lock protects record fields only.
  No renderer work or callback runs while holding the lock.
- A frame retains its sample until presentation occurs or until the next sample begins.
  Frame submission is independent of sample retirement.
  A discarded frame does not retire the sample.
  A later frame for the same request carries the sample and can publish it.
- The probe sets the vsync flag only for paced frames.
  Frames drawn with `vsync = false` omit the vsync flag.
  Frames presented during live resize Core Animation transactions omit the vsync flag.
- The handler executes on a display thread.
  It retains only a reference to the presentation count.
  It does not read window, surface, or layer pointers.
  Closing a window causes no memory leak.
- `presentedTime` uses the Mach host clock.
  The Mach host clock stops during system sleep.
  The probe uses the monotonic loop clock.
  The loop clock continues counting during sleep.
  The handler computes the clock offset and maps `presentedTime` to the loop clock.

## Measurement

- `wsap_term --stats-ms 1000` prints the four frame counters.
- `WSAP_LATENCY_PROBE` with `benchmarks/input-latency-bench` measures input-to-presentation latency.
  This benchmark requires a physical display that presents output.
  See [input latency](../benchmarks/input-latency-bench.md).
- `render-bench` measures the CPU render path only.
  It reports no presentation data.

## Diagnose intermittent artifacts on macOS

Check that `vsync = true`, then open a new window: the setting applies at window creation. Repeat the same workload with `WSAP_RENDER_GPU=0` to compare CPU presentation against Metal. Note whether the artifact crosses the window or affects only the cursor, and whether it coincides with scrolling, live resize, or a move between displays. Record the display's refresh rate and `wsap_term --stats-ms 1000` output. The counters can identify dropped frames but cannot confirm scanout tearing.

## Limitations

- The project measured 120 Hz on physical macOS hardware and 180 Hz on physical Linux Wayland hardware; no 240 Hz test hardware was available, so the project does not claim 240 Hz performance.
- A session or backend without a presentation source (a Wayland compositor without `wp_presentation`, a Vulkan driver without `VK_EXT_present_timing` such as lavapipe, an X11 server without the Present extension, or a remote or occluded session that does not present output) reports submissions only.
- X11 CPU, X11 Vulkan, and Xwayland Vulkan reports carry `WUI_TK_HOST_PRESENT_ESTIMATED` because the window system reports scheduling or copy timestamps rather than confirmed scanout times.
- Presentation timestamps (`presentedTime` on Metal, `wp_presentation` on Wayland, and `VK_EXT_present_timing` on Vulkan) record display commit or first-pixel-out times, not physical panel scanout or pixel response time.

## References

- [Apple: MTLDrawable.addPresentedHandler](https://developer.apple.com/documentation/metal/mtldrawable/addpresentedhandler(_:))
- [Apple: MTLDrawable.presentedTime](https://developer.apple.com/documentation/metal/mtldrawable/presentedtime)
