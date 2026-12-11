# UI frame budget

> **Historical benchmark record:** Measured at an undated snapshot predating the CSS index (commit `aaddde3`). Superseded — code paths, symbols, and numbers in this document are not current as of 2026-12-11. Kept as a dated record; see benchmarks/README.md.

This file holds the baseline for `ui-frame-bench`. The target is 540 Hz,
which gives 1.85 ms per frame.

## What the bench measures

Each timed frame runs these steps, in order:

1. `ui_surface_tick`
2. A full scene build, with `ui_scene_init` and `ui_surface_build_scene`
3. `ui_damage_track`
4. A CPU paint of the whole buffer

Input between frames runs untimed.

The bench does not measure the whole window frame. It skips the content
draw, the accessibility publish, the cursor update, the menu sync, the
timer re-arm, the debug hooks, and the band bookkeeping. The paint is an
upper bound for the paint step only. The app paints only the damaged
bands, and it can use the GPU path.

Scenarios:

- `idle`: a 12-tab bar with no input.
- `hover`: the same bar. The pointer moves to the next tab before each frame.
- `tab-open`: 50 settled tabs. The 51st tab opens and animates for 200 frames.
  No labels are drawn at that width.
- `menu-20`: a list of 20 rows, repainted each frame.

## Baseline

Build: `debugoptimized`, with no LTO. Pinned to one core with
`taskset -c 4`. Each value is the median of one run of 5000 frames, after
50 warm-up frames.

| Scenario | Baseline median (us) | Repeat run median (us) |
| --- | --- | --- |
| idle | 60.96 | 63.45 |
| hover | 60.73 | 63.52 |
| tab-open | 44.78 | 46.24 |
| menu-20 | 148.83 | 148.94 |

The two runs differ by 2% to 4% on the tab bar. The menu scenario showed
one slow run of 162.95 us. The spread is noise, so a gate needs margin.

The repo default build (`release`, LTO) is about 11% faster on idle and
hover than this baseline. The baseline uses `debugoptimized` by decision.

### After the CSS index (Phase 1, commit aaddde3)

The indexed matcher cut the menu-20 median from about 148 us to about
86 us. The other scenarios did not change. The baseline table above is
the pre-index record. These are the current medians, with the same build
and method:

| Scenario | Median (us) |
| --- | --- |
| idle | about 60.5 to 60.9 |
| hover | about 60.6 to 60.8 |
| tab-open | about 44.6 to 44.8 |
| menu-20 | about 86.1 to 86.8 |

At commit 974473e, no production code called the part-handle cache, so these
numbers did not change. Widgets and `src/terminal/view.c` now call
`ui_widget_part()`, which caches sub-part styles by widget and context
generation.

### After the damage key index

`ui_damage_track` now finds a record by key through an open-addressed
table. A cheap positional hint stays first. The four scenario medians did
not move, because the hint hits in these scenes. The table removes the
quadratic cost when a scene shifts the order of its scopes.

A harness of 1024 scopes that shifts the scope order by one each frame
measures the lookup alone. The records have empty ink, so no pixel work
counts. Each value is the median of three runs:

| Scopes | Linear scan (us) | Key index (us) |
| --- | --- | --- |
| 64 | 1.8 | 1.1 |
| 256 | 14.6 | 4.4 |
| 512 | 48.0 | 8.9 |
| 1024 | 168 | 18.5 |

An unchanged scene stays flat in both cases, at about 14 us for 1024
scopes.

## Running the gate

```sh
build/benchmarks/ui-frame-bench \
    --limit idle=67 --limit hover=67 --limit tab-open=49 --limit menu-20=164
```

The environment works too. Arguments win over the environment:

```sh
UI_FRAME_BENCH_LIMIT_IDLE_US=67 UI_FRAME_BENCH_LIMIT_HOVER_US=67 \
UI_FRAME_BENCH_LIMIT_TAB_OPEN_US=49 UI_FRAME_BENCH_LIMIT_MENU_20_US=164 \
    build/benchmarks/ui-frame-bench
```

Exit codes: 0 when every limited scenario passes or none has a limit, 1
when a median is above its limit, and 2 for bad input or a failed frame.

## Limits

The first limits sit about 10% above the baseline. They are a starting
point. Phase 1 onward lowers them as the code gets faster. They are not
the 540 Hz target. Only a real session shows whether the full frame fits
1.85 ms.

| Scenario | Limit (us) |
| --- | --- |
| idle | 67 |
| hover | 67 |
| tab-open | 49 |
| menu-20 | 164 |

## Not measured yet

- Palette typing, the settings tree, and input dispatch
- Tab drag and tab close
- The content draw, accessibility publish, and cursor update
- The damage-limited paint, and the GPU path
- Presentation on a real Wayland session

Cursor blink causes about two idle frames per second. The bench does not
count those frames.

## Phase 1 gate (commit eafb4d3)

Three serialized runs, one core, load below 2.0 at each run. Each value is
the median of the three per-run medians:

| Scenario | Median (us) | Limit (us) | Margin (us) |
| --- | --- | --- | --- |
| idle | 61.03 | 67 | 5.97 |
| hover | 60.77 | 67 | 6.23 |
| tab-open | 45.02 | 49 | 3.98 |
| menu-20 | 79.48 | 164 | 84.52 |

The menu-20 median is about 69 µs lower than the pre-index baseline and about 7 µs lower than the earlier indexed runs. The
other scenarios match the earlier numbers. All four limits pass in all
three runs.

### After the sorted rule table

A sheet now sorts its rule table once, when parsing ends. The sort order is
tier, then class rank, then source order. That pass walked the table and
applied each match. Commit 2024af3 added an index over the sorted table
again; the section below describes it.

Per-lookup cost went up in that pass, because a lookup scanned every rule.
Both `ui_style_context` and `ui_widget_part()` cache resolved styles by
widget and context generation, so unchanged frames did not scan again. When a
rule matches, `apply_rule_props()` copies each property from the property table
by its offset, size, and presence flag. The four scenario medians did not
move outside noise, and the `render-bench` sum over all cases improved by
0.7%:

| Case | Before (ms) | After (ms) |
| --- | --- | --- |
| flood-bytes | 0.2960 | 0.2880 |
| flood-printable | 0.2800 | 0.2640 |
| flood-color | 0.4930 | 0.4880 |
| flood-truecolor | 0.3300 | 0.3310 |
| random | 0.4570 | 0.4630 |
| sum of all cases | 2.1739 | 2.1583 |

Every `pixels=` hash was identical before and after. A differential dump of
`struct css_style` over 60 generated sheets and the default sheet, 11 200
queries in all, matched byte for byte.

### After the selector index and the app sheet (wave 1)

Commit 2024af3 parses each selector into compound parts when the sheet is
built. It indexes each rule by the key of the last compound. A lookup finds
the range of each key of the element and merges the ranges into apply order.
The part slot cache stays.

`css/resolve` in `ui-bench` fell from 711 ns/op to 65 ns/op. The probe
classes are app classes, and the app rules add 43 rules to the 39 core
rules, so the benchmark builds both sheets and reads the same 82 rules on
both sides. Medians of five interleaved runs.

Commit bd2b6f7 moved the app rules to `assets/ui/app.css`. The shared
default sheet no longer holds them, and the app gives each window the sheet
of its theme store. `ui-frame-bench` now builds that sheet, the core rules
and the app rules, once per process, and installs it in `setup`. A surface
without a sheet painted a tab bar with no CSS, which is not a scene of the
app. `ui-bench` builds the same sheet in `bench_css`; before that change its
context resolved the 39 core rules only.

Release build, base `ddd85e0` and the branch interleaved, medians of eight
runs of 2000 frames:

| Scenario | Base (us) | Branch (us) | Delta |
| --- | --- | --- | --- |
| idle | 23.36 | 23.22 | -0.6% |
| hover | 27.57 | 27.41 | -0.6% |
| tab-open | 41.85 | 42.07 | +0.5% |
| menu-20 | 109.19 | 109.56 | +0.3% |

A phase timing of one idle frame separates the two steps. The scene build
costs 1.53 us with the core sheet and 1.58 us with the app sheet, so the
style and layout code did not get slower. The paint step moved, because the
two sheets give the tab bar a different size.
