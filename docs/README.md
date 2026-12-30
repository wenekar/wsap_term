# Documentation

This index links to the user and developer guides for `wsap_term` and its libraries.

| Guide | Contents |
|---|---|
| [Build](build.md) | Prerequisites, targets, options, and installation |
| [Usage](usage.md) | Shortcuts, scrolling, selection, and modified keys in Vim, Emacs, and tmux |
| [macOS updates](macos-updates.md) | Local signing and release updater requirements |
| [Settings](settings.md) | Controls, validation, and saved values |
| [SSH](ssh.md) | Remote terminfo and color setup |
| [Development](development.md) | Architecture, tests, and benchmarks |
| [CI](ci.md) | Runner setup and workflow controls |
| [Tab ownership](tab-ownership.md) | Tab model, content lifecycle, and window transfers |
| [UI library](https://github.com/wenekar/wui_tk/blob/main/docs/ui-library-state.md) (`wui_tk`) | Widgets, actions, layout, and ownership |
| [Build a window screen](https://github.com/wenekar/wui_tk/blob/main/docs/ui-screen-guide.md) (`wui_tk`) | Screen creation, mounting, styling, and debugging |
| [UI inspector](ui-debugging.md) | Layout checks, screenshots, and input injection |
| [Font API](https://github.com/wenekar/wui_tk/blob/main/docs/font-api.md) (`wui_tk`) | Glyph ownership, caches, and thread rules |
| [Data layout](data-layout.md) | Cell layout and cache line constraints |
| [Fast PTY](fastpty.md) | Transport, stream order, and backpressure |
| [High-refresh displays](high-refresh.md) | Frame stages, pacing, and presentation feedback |
| [Inline graphics](graphics.md) | SIXEL and Kitty graphics in the terminal grid |
| [Editor document model](editor-model.md) (historical) | Superseded design record retained after removing the editor from `wsap_term` |
| [Terminal core](../subprojects/term/README.md) | Standalone builds, embedding, and core documentation |
| [VT core audit](vtcore-audit.md) | December 21, 2026 measurements, conformance findings, and regression checks |

The [benchmarks](../benchmarks/README.md) directory contains performance reports.

## Repository layout

| Path | Contents |
|---|---|
| `src/` | Application code and libraries |
| `assets/` | Runtime assets: scripts, themes, stylesheets, fonts, icons, and terminfo |
| `tests/` | Tests grouped by source subsystem |
| `subprojects/term/` | Standalone terminal core and core tests |
| `subprojects/wui_tk/` | [`wui_tk`](https://github.com/wenekar/wui_tk) UI toolkit, renderer, and window host fetched by Meson from `subprojects/wui_tk.wrap` |
| `subprojects/yasl/` | Symlink to the native platform library vendored inside `wui_tk` |
| `benchmarks/` | Benchmark programs and measurement reports |
| `scripts/` | Inspector and debug clients |
| `tools/` | Build, install, package, and maintenance tools |
