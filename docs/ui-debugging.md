# UI debugging and inspection

The UI inspector exposes the widget tree, painted scene operations, and layout-to-paint alignment discrepancies through three front ends sharing one implementation.

| Front end | Purpose | Requirement |
|---|---|---|
| Overlay (`Ctrl+Shift+F12`) | Display bounds, box model, parts, and lint marks on the live window | Any build |
| Socket and `scripts/wsap-debug` | Script inspection, screenshots, and input injection (including headless runs) | `--debug-socket PATH` |
| `scripts/gdb_ui_inspector.py` | Inspect a stopped process or core dump | Build with debug info |

The inspector spans two layers:

- The debug interface in `<wui_tk/audit.h>` (implemented in `src/ui/debug.c` in `wui_tk`) inspects a widget tree and built scene with its scopes, emits JSON, runs alignment lint, and draws the overlay without window or platform dependencies.
- `<wui_tk/host_yasl_inspector.h>` implements the window layer across three files in `wui_tk`'s `src/host/yasl/`: `debug.c` retains each surface's last scene, overlay state, and injected input; `debug_cmd.c` executes protocol commands; and `debug_server.c` serves the socket, completes frame waits, and writes PNG screenshots. Each captured scene owns its buffers, so building the next frame does not mutate what the inspector reports.

Every build compiles in the inspector; it remains idle until the socket starts or the overlay activates.

When `wsap_term` loads a CSS file, it reports unknown properties, invalid values, syntax errors, and unsupported pseudo-classes with file path and location while preserving remaining valid declarations. Use `wui_tk_css_parse_with_diagnostics()` to collect CSS diagnostics in a UI client; the callback receives borrowed strings valid only during the call.

## Quick start

```sh
build/bin/wsap_term --debug-socket build/wsap.sock &
export WSAP_DEBUG_SOCKET=build/wsap.sock
scripts/wsap-debug tree --depth 1
scripts/wsap-debug lint
scripts/wsap-debug overlay on
scripts/wsap-debug screenshot build/window.png
```

`scripts/wsap-debug` prints each reply's `result` as JSON. Chain commands with `;`. Without a command argument, `scripts/wsap-debug` reads one command per line from standard input.

### Headless runs

`scripts/wsap-headless-debug` starts a private Wayland compositor and `wsap_term`, feeds inspector commands from standard input, and stops both processes at EOF:

```sh
scripts/wsap-headless-debug --out-dir build/tab-probe -- --renderer cpu <<'EOF'
frame
shortcut new_tab
frame
screenshot tabs.png
EOF
```

| Option | Behavior |
|---|---|
| `--out-dir DIR` | Creates a directory for logs and screenshots; relative terminal and command paths resolve from `DIR` |
| `--compositor weston\|sway\|wlroots` | Selects the compositor (default: `weston`; use `wlroots` with a custom command) |
| `--weston-renderer pixman\|gl` | Selects the Weston renderer (default: `pixman`) |
| `--wlroots-command COMMAND` | Supplies the compositor and arguments in custom `wlroots` mode, splitting quoted arguments without invoking a shell |
| `--wlroots-renderer pixman\|gles2\|vulkan` | Selects the renderer for Sway or a custom wlroots compositor (default: `pixman`) |
| `--wlroots-socket GLOB` | Selects the Wayland socket inside the private runtime directory (default: `wayland-*`) |
| `--bin PATH` | Selects the terminal executable (default: `build/bin/wsap_term` in the repository root) |
| `-- ARGS` | Passes arguments to `wsap_term` and disables the user's configuration unless `ARGS` select a configuration |

Pass one inspector command per line. The runner ignores blank lines and `#` comments, supports `sleep SECONDS` up to 60 seconds, and forwards all other lines directly to the inspector without shell evaluation. Successful command results print as JSON on standard output. On failure, the runner exits nonzero and retains the compositor log, `app.out`, `app.err`, and `debug.log` in the output directory.

Injected input does not require an input seat, whereas native popups do: without a seat, menus open inline. Use a desktop session to inspect native popups with `-p LEVEL`.

Custom `wlroots` mode configures headless backend, renderer, and input-device environment variables; the compositor must support headless startup and place its socket in the private runtime directory. Pass compositor-specific flags in `--wlroots-command` (for example, Gamescope uses custom startup flags and socket names):

```sh
printf '%s\n' frame 'screenshot window.png' |
  scripts/wsap-headless-debug --out-dir build/gamescope-probe \
    --compositor wlroots --wlroots-command 'gamescope --backend headless --expose-wayland' \
    --wlroots-socket 'gamescope-*' -- --renderer cpu
```

Optional Meson smoke tests run this replay on Weston and Sway to verify opening a second tab and capturing a PNG, skipping when a compositor is unavailable. In a Wayland build, enable and run them with:

```sh
meson configure build -Dintegration_tests=true
meson test -C build headless-debug-test headless-debug-sway-test --print-errorlogs
```

## Window movement trace

Set `WSAP_TRACE_WINDOW_MOVE=1` before starting `wsap_term` so YASL writes `[wsap-move]` trace lines to standard error containing backend, timestamp in milliseconds, and surface ID when available. Tracing is disabled by default.

Cocoa reports window and pointer positions in Cocoa points. X11 reports raw pixel coordinates from configure events. Wayland does not expose global window positions, so Wayland traces report move requests alongside size or scale changes.

On Cocoa, five stages trace a title-bar drag:

| Stage | Meaning |
|---|---|
| `titlebar-drag` | Primary button press in a title bar area starts a window drag |
| `adjust` | AppKit constrains the window to the entered screen, potentially moving the window |
| `adjust-skipped` | YASL preserves the move frame because the primary button remains pressed |
| `screen-change` | Window entered another screen |
| `backing-change` | Window backing scale changed |

An `adjust` line between `titlebar-drag` and button release indicates that the window can detach from the pointer. An `adjust-skipped` line precedes `screen-change` and, across displays with differing scale factors, `backing-change`. Two macOS system checks aid diagnosis:

- Launch `wsap_term` with `-NSScreenLoggingEnabled YES` to log AppKit screen layout decisions.
- Run `log show --last 10m --predicate 'eventMessage CONTAINS "without beginning"'` to find drags that AppKit started without a move start.

## Concepts

### Surfaces

Each window owns one main surface, and each native menu popup level owns a separate surface. Commands target the main surface by default; pass `-p L` to target popup level `L` and `-w N` to target window `N` from `windows`.

### Selectors

Commands that accept a widget target support these selectors:

| Selector | Meaning |
|---|---|
| `/` | Root of the target surface |
| `/1/0` | Child index path from the root |
| `~1/0` | Child index path under overlay `1`, counted bottom-up |
| `tabbar` | First widget in paint order with matching type name |
| `.class`, `#id` | First widget with matching style class or ID |
| `@key` | First widget with matching inspector key (view nodes use their descriptor key) |
| `0x55d0…` | Widget pointer address (accepted only while the widget stays in the tree) |

Type names come from `wui_tk_widget_ops.name`. Paths follow paint order, where the last sibling paints on top. Because an overlay widget is not a child of the root, its path begins with `~<index>`, with overlay `0` at the bottom.

### Window tree

The window root links the content root and inline menu levels as children in paint order. A terminal window has this tree:

```text
/            window-root
/0           app-tabs-root
/0/0         scrollview     (of the active content)
/0/0/0       terminal-view
/0/0/1       scrollbar      (the track; its parts are the track and the thumb)
/0/1         tabbar
/1 …         menu-level     (inline levels only)
```

The window tree also reports floating overlays in an `overlays` array; the surface lays out, paints, and hit-tests overlays over the root. Hidden overlays stay in `overlays` with the `hidden` flag set and remain addressable via `~N`. A terminal window registers two overlays:

```text
overlays[0]  tab-preview    (~0, hidden while no tab is hovered)
overlays[1]  palette        (~1, hidden while the palette is closed)
```

Content paints first, followed by the tab bar, followed by overlays bottom-up.

`wui_tk` paints child widgets in tree order and hit-tests pointer input in reverse order. Root preparation updates content before styling and layout. A window with a UI mount places `wui_tk_yasl_ui_spec.root` at `/0`; a native popup places `menu-popup-root` at `/` and its `menu-level` widget at `/0`.

The UI surface routes key events and committed text (`WUI_TK_EVENT_TEXT`) to the focused widget and paste events through `WUI_TK_EVENT_PASTE`. Unhandled `Tab` moves focus forward and `Shift+Tab` moves focus backward. Pointer input targets the topmost visible widget, and unhandled pointer events and actions bubble up to ancestors.

### Parts

Widgets that lay out subrectangles without child widgets—such as tabs, close buttons, menu items, list rows, and scrollbars—report those rectangles through `wui_tk_widget_ops.debug_parts` in hit-test coordinates. Any part named other than `content` acts as a hit region, so a widget reporting hit regions occupies only those regions for `hit` queries and the overlay (necessary because the tab bar paints across a window-sized canvas).

`content` identifies the box-model content rectangle reported by `wui_tk_box`.

### Scene scopes

Every scene records which widget emitted each draw operation. Each widget paints inside a scope and can subdivide operations into parts such as a single tab or row. `wui_tk` assigns every child widget its own scope, widget paint callbacks draw only their own content, and the inspector never dereferences a scope owner removed from the tree.

Scopes also drive redraw damage: the scene hashes each operation and records its touched pixels. `wui_tk_damage_track()` compares two frames and marks old and new bounds of modified operations inside a scope, so a blinking caret damages only the caret. When the set or order of scopes changes, `wui_tk_damage_track()` damages all pixels of changed scopes.

### Coordinates

Widget bounds and event coordinates use surface space, while each widget paints in local coordinates whose origin sits at the top left of its bounds. Widget APIs operate in local coordinates; convert with `wui_tk_widget_to_local()` and `wui_tk_widget_rect_to_surface()` instead of adding `bounds.pos` manually.

### Damage

`scripts/wsap-damage-probe [OUTDIR]` runs a private `wsap_term` instance on headless Weston and prints the Wayland damage of each commit during idle ticks and tab title changes. An idle frame commits a single pixel or only the cursor row, and a tab title change damages only that tab's title.

### Text boxes

The renderer draws each text operation at the operation rectangle's origin within a cell box of `cells × advance` by `cell_h`, ignoring the remainder of the requested rectangle. The inspector, alignment lint, and overlay all inspect that cell box: in scene dumps, `rect` records the widget's requested rectangle and `box` records the painted cell box.

## Commands

| Command | Result |
|---|---|
| `help` | Command list |
| `windows` | Window index, size, tabs, and menu and palette state for every window |
| `state` | Pointer, hover zone, focused and captured widgets, and tab titles |
| `tree [SEL] [--depth N]` | Widget tree with type, path, bounds, measured size, flags, dirty work, and operation range |
| `widget SEL` | Resolved style, parts, and painted text runs for a single widget |
| `hit X Y` | Visible widget, parts, and topmost operations at `(X, Y)` |
| `scene [SEL]` | All operations from the last frame, or operations for a single subtree, with owners |
| `lint` | Alignment findings in the last frame |
| `overlay ARGS` | Enable, disable, or configure overlay layers |
| `frame` | Reply after the target surface renders its next frame |
| `screenshot PATH.png` | Reply after the next frame and write that frame to `PATH.png` |
| `key CHORD…` | Press and release each chord (such as `ctrl+shift+p`, `escape`, `down`) |
| `type TEXT…` | Emit one key press per character |
| `text TEXT…` | Commit text as an input method |
| `move`, `down`, `up`, `click X Y [BUTTON]` | Emit pointer events (`BUTTON` is `left`, `middle`, or `right`) |
| `scroll X Y LINES` | Emit a wheel scroll in whole lines (positive up) |
| `pan X Y DX DY` | Emit a precise scroll at `(X, Y)` in fractional device pixels (positive right and down) |
| `leave` | Emit pointer leave on the surface |
| `shortcut ACTION` | Execute a keybind action (such as `new_tab` or `command_palette`) |

Every command accepts these options:

- `-w N`: select window `N`
- `-p L`: select popup level `L`
- `-m MODS`: attach input modifiers (such as `shift+ctrl`)

Targeting a closed popup level fails immediately. Inside a `;` command chain, `-w N` applies only to its own command; repeat `-w N` after each `;` to target that window on subsequent commands.

Each request line produces one reply line—`{"ok":true,"result":…}` or `{"ok":false,"error":"…"}`—in request order. `frame` and `screenshot` wait for the next frame, blocking subsequent queued lines until that frame completes or a three-second timeout expires.

Injected input flows through `wui_tk_yasl_window_drain_input()`, matching native input delivery. Key chords consult the active keymap so bound chords trigger their configured shortcuts. The injection queue grows dynamically so a long `type` command does not drop characters. Issue `frame` after input before inspecting state.

## Overlay

`overlay` arguments:

| Argument | Effect |
|---|---|
| `on`, `default` | Enable bounds, box, parts, label, and lint |
| `all` | Enable default layers plus text boxes |
| `off`, `toggle` | Disable or toggle the overlay |
| `bounds`, `box`, `text`, `parts`, `label`, `lint` | Enable only the specified flags (combinable) |
| `+FLAG`, `-FLAG` | Add or remove a single flag |
| `select SEL`, `select none` | Pin box-model inspection to a widget instead of tracking the pointer |

Overlay colors:

| Color | Meaning |
|---|---|
| Blue, orange, green, and violet outlines | Widget bounds by tree depth |
| Orange, green, and blue bands | Margin, padding, and content of the selected widget |
| Yellow outlines | Parts of the selected widget (hovered part drawn thicker) |
| Cyan | Text cell boxes (`text`) |
| Magenta | Requested text rectangle when larger than the painted cell box |
| Red | Lint findings paired with their supporting surface |

The overlay appends operations after UI operations without modifying UI operations; if the scene hits capacity, the overlay stops drawing while keeping the scene valid.

## Alignment lint

Alignment lint inspects text operations from the last frame and locates each text run's supporting surface in priority order:

1. Smallest hit part of the owning widget containing the text start.
2. Nearest preceding fill operation of the owning widget containing the text start.
3. Owning widget bounds.

A surface qualifies only when its height lies between one and three cell heights, excluding panel backgrounds.

| Finding | Meaning |
|---|---|
| `v-center` | Cell box sits more than 1 px off vertical center in its surface (`offset` positive when too low) |
| `overflow` | Cell box extends past its surface by `offset` px |
| `row` | Two text runs in the same widget share a row with vertical centers differing by more than 1 px |

Alignment lint ignores horizontal alignment because left alignment is expected. Run `widget SEL` to compare text `box` values against widget parts.

## GDB

```sh
gdb -ex "source scripts/gdb_ui_inspector.py" build-debug/bin/wsap_term
(gdb) ui-cmd tree --depth 1
(gdb) ui-cmd -p 0 lint
(gdb) ui-tree
(gdb) ui-widget &((struct app_tabs *)w->ui.spec.content)->tabbar.widget
```

Each window embeds its UI state in `w->ui` (`struct wui_tk_yasl_ui`), where `spec.content` stores the pointer returned by `wui_tk_yasl_ui_content()`.

`ui-cmd` evaluates `wui_tk_yasl_debug_eval()` inside the stopped process without starting the socket server; because a stopped process does not render frames, `ui-cmd` rejects input injection, `frame`, and `screenshot`. `ui-tree` and `ui-widget` read memory directly and work on core dumps, starting at the first host in `wui_tk_yasl_host_registry` and walking `first_child` only (omitting surface overlays). Run `ui-cmd tree` or `scripts/wsap-debug tree` to inspect overlays.

Release builds omit debug symbols; configure a separate directory with `--buildtype=debug` or `debugoptimized` for GDB.

## Tests

Use the inspector as the oracle for layout regression tests instead of copying pixel coordinates from implementation code. `tests/ui/widgets/list_test.c` in `wui_tk` builds a list and asserts `wui_tk_debug_lint_scene() == 0`. `tests/app/debug_server_test.c` tests the socket protocol, and `tests/ui/debug_test.c` in `wui_tk` tests selectors, hit testing, operation attribution, alignment lint, and overlay capacity safety.

## Security

Because the inspector socket accepts input injection, a connected client can run commands in terminal shells. The debug server enforces three controls:

- Creates the socket with mode `0600`
- Accepts only peer processes with the same user ID
- Refuses to replace an existing path unless that path is a stale socket owned by the same user

Never place the socket in a directory writable by other users.

## Limits

- Each scene capture retains the last frame of each surface; run `frame` after input injection before inspecting state.
- A scene tracks at most 512 scopes. Exceeding 512 scopes causes `scene` to report `untracked` and forces full-surface redraw damage.
- The command palette and menu levels compose internal input and list widgets, which the inspector exposes as parts rather than child widgets.
- Screenshot and pixel inspection read CPU pixels.

## Other tools

`scripts/gdb_buffer_inspector.py` traces Wayland buffer contents, damage rectangles, and pixel values across frame commits (usage in [`AGENTS.md`](../AGENTS.md)).
