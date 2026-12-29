# UI debugging and inspection

The UI inspector shows the widget tree.
It shows the painted operations.
It shows differences between the painted result and the widget layout.
Three front ends share one implementation:

| Front end | Use it to | Needs |
| --- | --- | --- |
| Overlay (`Ctrl+Shift+F12`) | See bounds, box model, parts, and lint marks on the live window | Any build |
| Socket and `scripts/wsap-debug` | Script inspection, screenshots, and input, also headless | `--debug-socket PATH` |
| `scripts/gdb_ui_inspector.py` | Inspect a stopped process or a core file | A build with debug info |

The code has two layers:

- The debug section of `<wui_tk/audit.h>`, implemented in `src/ui/debug.c` in `wui_tk`, is part of the UI library. It reads a widget tree and
  a built scene with its scopes. It writes JSON. It runs the alignment
  lint. It draws the overlay. It has no window or platform dependencies.
- `<wui_tk/host_yasl_inspector.h>` is the window layer with three components in `wui_tk`'s `src/host/yasl/`:
  `debug.c` stores the last scene of each window surface, the overlay,
  and injected input. `debug_cmd.c` runs protocol commands.
  `debug_server.c` serves the socket, answers frame waits, and creates
  PNG screenshots. A captured scene owns its buffers. Building the next
  frame does not change what the inspector reports.

The build always includes the inspector.
The inspector stays idle until you start the socket or activate the overlay.

When the app loads a CSS file, it reports an unknown property, invalid value, invalid syntax, or unsupported pseudo-class with the file path and location. The parser preserves the remaining valid declarations. Use `wui_tk_css_parse_with_diagnostics()` to collect these messages in a UI client; the callback receives borrowed strings during the call.

## Quick start

```sh
build/bin/wsap_term --debug-socket /tmp/wsap.sock &
export WSAP_DEBUG_SOCKET=/tmp/wsap.sock
scripts/wsap-debug tree --depth 1
scripts/wsap-debug lint
scripts/wsap-debug overlay on
scripts/wsap-debug screenshot /tmp/window.png
```

`scripts/wsap-debug` prints the `result` of each reply as JSON.
Chain commands with `;`.
Without a command argument, the script reads commands from standard input.
Enter one command per line.

### Headless runs

`scripts/wsap-headless-debug` starts a private Wayland compositor and terminal, reads inspector commands from standard input, and stops both processes when the input ends. Run it after building `wsap_term`:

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
| `--out-dir DIR` | Creates a new directory for logs and screenshots. Relative paths in terminal arguments and inspector commands resolve from this directory. |
| `--compositor weston\|sway\|wlroots` | Selects the compositor. Defaults to Weston. Use `wlroots` with a custom command. |
| `--weston-renderer pixman\|gl` | Selects the Weston renderer. Defaults to Pixman. |
| `--wlroots-command COMMAND` | Supplies the compositor and its arguments in custom `wlroots` mode. The runner splits quoted arguments without invoking a shell. |
| `--wlroots-renderer pixman\|gles2\|vulkan` | Selects the renderer for Sway or a custom wlroots compositor. Defaults to Pixman. |
| `--wlroots-socket GLOB` | Selects the Wayland socket inside the private runtime directory. Defaults to `wayland-*`. |
| `--bin PATH` | Selects the terminal executable. Defaults to `build/bin/wsap_term` in this checkout. |
| `-- ARGS` | Passes arguments to the terminal. The runner disables the user's terminal configuration unless the arguments select a configuration. |

Pass one inspector command per line. The runner ignores blank lines and `#` comments. `sleep SECONDS` pauses replay for up to 60 seconds. Other lines go directly to the inspector, without shell evaluation. Successful command results appear as JSON on standard output. If a command fails, the runner exits nonzero and leaves the compositor log, `app.out`, `app.err`, and `debug.log` in the output directory.

Injected input does not require an input seat. Native popups do: without a seat, menus open inline. Use a desktop session to inspect native popups with `-p LEVEL`.

Custom wlroots mode supplies the headless backend, renderer, and input-device environment settings. The compositor must support headless startup and create its socket in the private runtime directory. Supply any compositor-specific startup flags or configuration in `--wlroots-command`. For example, Gamescope uses different startup flags and a different socket name:

```sh
printf '%s\n' frame 'screenshot window.png' |
  scripts/wsap-headless-debug --out-dir build/gamescope-probe \
    --compositor wlroots --wlroots-command 'gamescope --backend headless --expose-wayland' \
    --wlroots-socket 'gamescope-*' -- --renderer cpu
```

The optional Meson smoke tests use the same replay to check that the inspector can open a second tab and capture a PNG on Weston and Sway. Each test skips when its compositor is unavailable. In an existing Wayland build, enable and run them with:

```sh
meson configure build -Dintegration_tests=true
meson test -C build headless-debug-test headless-debug-sway-test --print-errorlogs
```

## Window movement trace

Set `WSAP_TRACE_WINDOW_MOVE=1` before starting the app.
YASL writes lines that start with `[wsap-move]` to standard error.
The lines include the backend, time in milliseconds, and surface ID when available.
Trace output is off by default.

Cocoa reports window and pointer positions in Cocoa points.
X11 reports the raw pixel coordinates of its configure events.
Wayland does not expose global window positions.
Its trace reports move requests and changes in size or scale.

On Cocoa, these stages trace a drag from a title bar area:

| Stage | Meaning |
|---|---|
| `titlebar-drag` | A primary press in a title bar area starts a window drag |
| `adjust` | AppKit fits the window to the screen that it entered, which can move it |
| `adjust-skipped` | YASL keeps the frame of the move, because the primary button is still down |
| `screen-change` | The window entered another screen |
| `backing-change` | The scale of the window changed |

An `adjust` line between `titlebar-drag` and the release means that the window can leave the pointer.
An `adjust-skipped` line is followed by `screen-change` and, between displays of different scale, by `backing-change`.
Two system checks help with such a drag:

- Start the app with the arguments `-NSScreenLoggingEnabled YES` to log the AppKit screen layout decisions.
- Run `log show --last 10m --predicate 'eventMessage CONTAINS "without beginning"'` to find drags that AppKit started without a move start.

## Concepts

### Surfaces

Each window has one main surface.
Each native menu popup level has its own surface.
Commands target the main surface by default.
Add `-p L` to target popup level `L`.
Add `-w N` to target window `N` from `windows`.

### Selectors

Commands that take a widget accept these selectors:

| Selector | Meaning |
| --- | --- |
| `/` | The root of the surface |
| `/1/0` | The path of child indexes from the root |
| `~1/0` | The path below overlay `1`, counted from the bottom up |
| `tabbar` | The first widget, in paint order, with this type name |
| `.class`, `#id` | The first widget with this style class or id |
| `@key` | The first widget with this inspector key. View nodes use their descriptor key. |
| `0x55d0…` | A widget address. The inspector accepts it only when the widget is in the tree. |

Type names come from `wui_tk_widget_ops.name`. Paths follow paint order, and among sibling widgets the last child paints on top. An overlay widget is not a child of the root, so its path starts with `~<index>`, with overlay 0 at the bottom.

### The window tree

The window root links the content root and inline menu levels as children.
The links follow paint order.
This tree shows a terminal window:

```text
/            window-root
/0           app-tabs-root
/0/0         scrollview     (of the active content)
/0/0/0       terminal-view
/0/0/1       scrollbar      (the track; its parts are the track and the thumb)
/0/1         tabbar
/1 …         menu-level     (inline levels only)
```

The tree of the window also lists the overlays, in an `overlays` array.
An overlay floats above the root, and the surface places, paints, and
hit-tests it there.
An overlay stays listed while it is hidden: a hidden overlay shows the
`hidden` flag, and `~N` still names it. It is visible while its widget is not
hidden.
This window has two overlays:

```text
overlays[0]  tab-preview    (~0, hidden while no tab is hovered)
overlays[1]  palette        (~1, hidden while the palette is closed)
```

The content paints first.
The tab bar paints after the content.
The overlays paint after the tree, from the bottom up.

`wui_tk` paints child widgets in tree order.
It targets pointer input in reverse order.
Root preparation updates content before style and layout.
A window with a UI mount places the mounted root (`wui_tk_yasl_ui_spec.root`) at `/0`.
A native popup places `menu-popup-root` at `/`.
The menu-level widget of the popup is `/0`.

The UI surface sends key events and committed text to the focused widget. Committed text uses `WUI_TK_EVENT_TEXT`, and paste uses `WUI_TK_EVENT_PASTE`. An unhandled Tab key moves focus forward, and Shift+Tab moves focus backward. Pointer input targets the topmost visible widget, and unhandled pointer events and actions bubble to widget ancestors.

### Parts

Some widgets lay out sub-rectangles without child widgets, such as tabs, close buttons, menu items, list rows, and the scroll bar. These widgets report sub-rectangles through `wui_tk_widget_ops.debug_parts` in the coordinate space used for hit testing. A part with a name other than `content` is a hit region, and a widget with hit regions occupies only those regions for `hit` and for the overlay because the tab bar paints into a canvas of window size.

`content` is the box-model content rectangle, which `wui_tk_box` reports.

### Scene scopes

Every scene records which widget emitted each operation. Each widget paints inside a scope and can split operations into parts, such as a single tab or a single row. `wui_tk` assigns each child widget its own scope, widget paint callbacks draw only their own content, and the inspector does not dereference a scope owner removed from the tree.

Scopes also control redraw damage. The scene hashes each operation and records the pixels that it touches. `wui_tk_damage_track()` compares two frames and damages the old and new pixels of the operations that changed inside a scope, so a blinking caret damages only the caret. When the set or order of scopes changes, it damages all pixels of the scopes that changed.

### Coordinates

Widget bounds and event positions use surface space, while a widget paints in its local frame with the local origin at the top left of the widget bounds. Widget APIs use this local frame. Use `wui_tk_widget_to_local()` to convert a position to the local frame and `wui_tk_widget_rect_to_surface()` to convert a rectangle to surface space; do not add `bounds.pos` manually.

### Damage

`scripts/wsap-damage-probe [OUTDIR]` runs a private instance on headless Weston.
It prints the Wayland damage of each commit during an idle period and during tab title changes.
An idle frame commits a single pixel or only the cursor row.
A tab title change damages only the title of its own tab.

### Text boxes

The renderer draws a text operation at the origin of the operation rectangle.
It draws the text in a cell box of size `cells × advance` by `cell_h`.
It ignores the remaining area of the rectangle.
The inspector, lint check, and overlay use that cell box.
In scene dumps, the `rect` field shows the rectangle requested by the widget.
The `box` field shows the area that the renderer paints.

## Commands

| Command | Result |
| --- | --- |
| `help` | The command list |
| `windows` | Each window: index, size, tabs, and menu and palette state |
| `state` | Pointer, hover zone, focused and captured widgets, tab titles |
| `tree [SEL] [--depth N]` | The widget tree: type, path, bounds, measured size, flags, dirty work, op range |
| `widget SEL` | One widget: resolved style, parts, and the text runs it painted |
| `hit X Y` | The visible widget and parts at a point, and the topmost ops there |
| `scene [SEL]` | All ops of the last frame, or the ops of one subtree, each with its owner |
| `lint` | Alignment findings in the last frame |
| `overlay ARGS` | Turn the overlay on or off, or change it |
| `frame` | Reply after the next frame of the surface |
| `screenshot PATH.png` | Reply after the next frame, with the frame written as PNG |
| `key CHORD…` | Press and release each chord, for example `ctrl+shift+p`, `escape`, `down` |
| `type TEXT…` | One key press per character |
| `text TEXT…` | Text as an input method commits it |
| `move`, `down`, `up`, `click X Y [BUTTON]` | Pointer events. `BUTTON` is `left`, `middle`, or `right`. |
| `scroll X Y LINES` | A wheel event in whole lines (positive up) |
| `pan X Y DX DY` | A precise scroll at `(X, Y)` by fractional device pixels (positive right and down) |
| `leave` | The pointer leaves the surface |
| `shortcut ACTION` | A keybind action, for example `new_tab` or `command_palette` |

Any command accepts these options:
- `-w N`: select window `N`.
- `-p L`: select popup level `L`.
- `-m MODS`: input modifiers, for example `shift+ctrl`.

A command fails immediately if the targeted popup level is not open.

In a `;` chain, `-w N` applies only to its own command.
Repeat `-w N` after each `;` to target that window in subsequent commands.

Each request line produces one reply line:
`{"ok":true,"result":…}` or `{"ok":false,"error":"…"}`.
Replies arrive in request order.
A `frame` or `screenshot` command waits for the next frame.
Subsequent lines wait for that frame as well.
A wait times out after three seconds.

Injected input passes through `wui_tk_yasl_window_drain_input()`, which is the same path used by native input. Key chords use the active keymap, so a bound chord executes its configured shortcut. The injection queue expands as needed so a long `type` command loses no input characters. Run `frame` after input before inspecting the result.

## The overlay

The `overlay` command accepts these arguments:

| Argument | Effect |
| --- | --- |
| `on`, `default` | Bounds, box, parts, label, and lint |
| `all` | Also text boxes |
| `off`, `toggle` | Turn it off, or switch it |
| `bounds`, `box`, `text`, `parts`, `label`, `lint` | Set only these flags (several are allowed) |
| `+FLAG`, `-FLAG` | Add or remove one flag |
| `select SEL`, `select none` | Show the box model for a fixed widget instead of the widget under the pointer |

Colors:

| Color | Meaning |
| --- | --- |
| Blue, orange, green, and violet outlines | Widget bounds, by tree depth |
| Orange, green, and blue bands | Margin, padding, and content of the focus widget |
| Yellow outlines | Parts of the focus widget. The part under the pointer is thicker. |
| Cyan | Text cell boxes (`text`) |
| Magenta | A text op's requested rect, when it is larger than the cell box |
| Red | Lint findings, with the surface that the text sits on |

The overlay appends operations after the UI operations.
It does not modify UI operations.
If the scene reaches capacity, the overlay stops.
The scene remains valid.

## The alignment lint

The lint examines text operations from the last frame.
For each text run, it locates the supporting surface in this order:

1. The smallest hit part of the owner that contains the text start.
2. The nearest earlier fill operation of the owner that contains the text start.
3. The bounds of the owner.

A surface qualifies only when its height is between one and three cell heights.
The lint never treats a panel background as a row.

| Finding | Meaning |
| --- | --- |
| `v-center` | The cell box is more than 1 px off vertical center in its surface. `offset` is positive when the text is too low. |
| `overflow` | The cell box extends past its surface by `offset` px |
| `row` | Two text runs of one widget share a row, but their centers differ by more than 1 px |

The lint does not check horizontal alignment.
Left alignment is normal and correct.
Use `widget SEL` to compare the text `box` with widget parts.

## gdb

```sh
gdb -ex "source scripts/gdb_ui_inspector.py" build-debug/bin/wsap_term
(gdb) ui-cmd tree --depth 1
(gdb) ui-cmd -p 0 lint
(gdb) ui-tree
(gdb) ui-widget &((struct app_tabs *)w->ui.spec.content)->tabbar.widget
```

A window embeds its UI state in `w->ui` as a `struct wui_tk_yasl_ui`. The field `spec.content` contains the pointer returned by `wui_tk_yasl_ui_content()`.

`ui-cmd` invokes `wui_tk_yasl_debug_eval()` inside the stopped process without requiring the socket server to run. Because a stopped process does not render frames, the server rejects input injection, `frame`, and `screenshot`. `ui-tree` and `ui-widget` read memory only and also work on core dump files, starting from the first host in `wui_tk_yasl_host_registry` and walking `first_child` only, so they omit surface overlays. Use `ui-cmd tree` or `scripts/wsap-debug tree` to inspect the overlay list.

A release build lacks debug information.
Configure a separate build directory with `--buildtype=debug` or `debugoptimized` for GDB.

## Tests

Use the inspector as the oracle for layout regression tests.
Do not copy pixel positions from the implementation into tests.
`tests/ui/widgets/list_test.c` in `wui_tk` builds a list and asserts `wui_tk_debug_lint_scene() == 0`.
`tests/app/debug_server_test.c` covers the protocol.
`tests/ui/debug_test.c` in `wui_tk` covers selectors, hit testing, operation attribution, the lint, and overlay safety.

## Security

The socket accepts input injection.
A client can execute commands in terminal shells.
The server enforces these security protections:

- It creates the socket with file mode `0600`.
- It accepts only peer processes with the same user ID.
- It refuses to replace a file path unless that path is a stale socket owned by the same user.

Do not place the socket in a directory where other users have write access.

## Limits

- A scene capture holds the last frame of each surface.
  After input injection, run `frame` before you inspect.
- A scene records up to 512 scopes.
  The `scene` command reports `untracked` when a frame exceeds this limit.
  A frame with more than 512 scopes damages the whole surface.
- The palette and menu levels compose input and list structures internally.
  The inspector displays them as parts, not as child widgets.
- The inspector reads CPU pixels.

## Other tools

`scripts/gdb_buffer_inspector.py` traces Wayland buffer contents, damage rectangles, and pixel values across frame commits.
See `AGENTS.md` for usage instructions.
