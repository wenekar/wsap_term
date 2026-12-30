# Tab ownership architecture

`wsap_term` separates application tab management (`src/app/tabs/`) from terminal content (`src/terminal/`) so each terminal handle stays independent of tab bars, windows, and transfer state.

## Subsystems

| Subsystem | Responsibility |
|---|---|
| `src/app/tabs/` | Tab model (`model.c`, owning terminal handles and native drag state) and per-window tab views (tab order, selection, close state, tab bar, previews, and command palette) |
| `src/terminal/` | Single session and its terminal widgets, snapshot, font, zoom, selection, scroll state, and terminal input |
| `src/ui/widgets/tabbar/` in `wui_tk` | Tab bar styling, geometry, scene drawing, interaction state, and action delivery to the application |
| `src/host/yasl/` in `wui_tk` | Native windows, surfaces, input routing, scale, frame scheduling, and host service-step invocation (without tab policy) |
| `src/session/` | `wsap_vtcore` instance, PTY, input queue, and PTY size notifications |
| `src/app/app.c` | Window creation, main frame composition, tab model ownership, and host service-step dispatch |

A terminal handle does not contain a tab array, active-tab index, tab-bar state, palette, preview, or window-transfer state. The application includes public terminal headers, while the terminal library includes zero application headers; `tools/dev/dirgraph.py` enforces this boundary.

The tab bar belongs to `wui_tk`, with public declarations in `<wui_tk/widgets.h>` and private declarations in `src/ui/widgets/tabbar/internal.h` in `wui_tk`. Only the tab bar implementation can include that private header.

## Terminal-content interface

`src/terminal/terminal.h` declares the opaque terminal handle `struct terminal`. Public functions operate directly on that handle without window lookups, storing terminal configuration and frame-source data and providing the theme-picker host interface for the terminal menu.

```c
struct terminal *terminal_create(wui_tk_yasl_window *window,
                                 const struct terminal_spec *spec);
void terminal_destroy(struct terminal *terminal);
struct wui_tk_widget *terminal_widget(struct terminal *terminal);
void terminal_set_window(struct terminal *terminal, wui_tk_yasl_window *window);
struct session *terminal_session(struct terminal *terminal);
const char *terminal_title(const struct terminal *terminal);
void terminal_commit_geometry(struct terminal *terminal);
void terminal_prepare(struct terminal *terminal, uint64_t now_ms);
bool terminal_frame_source(struct terminal *terminal, uint64_t now_ms,
                           struct terminal_frame_source *out);
```

`struct terminal_spec` supplies initial content dimensions, font size, session configuration, theme, current working directory, and host callbacks. Nonzero initial content dimensions start the PTY at the target cell grid; zero content dimensions use a default size until native configure. The terminal library does not subtract tab-bar height.

The application binds the host callback table once at creation with the tab model as user data. Host callbacks report title changes and process exit using the terminal handle, and the model locates the tab by identity rather than array index. Each tab entry records its current window; an unbound tab does not receive reports. Terminal commands request application actions through host callbacks without exposing application tabs to terminal content.

A terminal handle borrows its `wui_tk_yasl_window` pointer for native services such as clipboard access and redraw scheduling. A `NULL` window pointer is valid while content is in transfer. Binding a window does not transfer ownership of the terminal handle; binding updates display scale and native service targets before input resumes.

`terminal_session()` and `terminal_widget()` return borrowed pointers that stay valid while the application keeps the terminal handle alive. A `struct terminal_frame_source` stays valid until the next `terminal_prepare()` call or terminal destruction.

## App tab interface

`src/app/tabs/tabs.h` declares the application tab interface, `src/app/tabs/model.h` declares the tab model, and `src/app/tabs/internal.h` defines window view state. `src/app/tabs/` has its own `meson.build` included by `src/app/meson.build` via `subdir('tabs')`.

Operations in the `app_tabs_` interface:

- Mount a tabbed root widget in a window (`app_tabs_mount`)
- Create, close, select, and reorder tabs (`app_tabs_new`, `app_tabs_close`, `app_tabs_select`, `app_tabs_reorder`)
- Return the active terminal handle (`app_tabs_active`)
- Return the live tab count and active tab index (`app_tabs_count`, `app_tabs_active_index`)
- Move a tab to another window (`app_tabs_move`)
- Detach a tab into a new window (`app_tabs_detach`)
- Process tab-bar actions, preview requests, and tab shortcuts (`app_tabs_shortcut`)
- Retire closing tabs during the service step (`app_tabs_service`)

The terminal interface contains zero tab-ownership functions. The application root owns the window UI mount, while Settings windows maintain a separate mount.

## Tab model

`struct app` owns one tab model (`struct app_tab_model`). `src/app/tabs/model.c` owns every terminal handle for its entire lifetime, storing tab entries in a flat array sorted by tab ID. Each tab entry records its ID, terminal content, close label, retirement timestamp, and owning window. The application passes the model to each window tab view in `app_tabs_spec`.

Window views store tab IDs in tab-bar order, track the active index, and borrow content widgets; a window never destroys a terminal handle. The model destroys terminal content through the content adapter in `src/app/tabs/terminal_content.c`. When a window closes, its destroy hook returns its tab IDs to the model for destruction. The window host reaps closed windows at the start of each host pass when zero terminal callbacks are on the call stack.

The model destroys a terminal handle only in four sites:

- The host pass service step
- The window reap pass
- Drag completion or failed transfer outside terminal callbacks
- Application teardown

Callbacks and hooks can mark a tab as closing, select a tab, or reorder tabs, and never destroy a terminal handle directly.

`app_tabs_move()` transfers tabs between windows using internal bind and unbind helpers. Unbinding leaves the tab in the model with no window until the caller binds the tab to a destination window or destroys it. Binding and window opening take the tab only on success; on failure, the caller retains responsibility for restoring the source window or destroying the tab. Binding rejects closing tabs and exited terminal processes, ensuring no code path leaves a tab bound to two windows simultaneously.

The model owns native drag state in `model->flight`, where a zero value indicates no active drag. The flight structure tracks the dragged tab, which stays owned by the model throughout the drag (either bound to a carry window or unbound). If a window closes mid-drag, the model retains the dragged tab. Every window's drag target sets the model as its user data pointer. A canceled drag behaves like a drop onto the desktop. `app_destroy()` destroys the model after the window host reaps all windows.

## Tab state and close

The application is the sole authority for live tabs. Each tab has a stable tab ID across reorders and transfers; zero indicates no tab, and the model never reuses an ID.

Closing a tab transitions its logical state before the next frame and selects the next live tab in the same operation. The application does not select, route input to, preview, or transfer a closing tab. The live tab count excludes closing tabs, and closing the last live tab closes the window.

The application can retain an owned label as a closing display entry for a close animation, which is not a live terminal tab. The host pass service step retires session content outside every frame, input event, and content callback so content is never freed while one of its callbacks is on the stack. An application presentation deadline—not widget animation completion—retires each display entry: the service step removes expired entries from the window, updates the tab bar and labels, invalidates layout, requests a frame, and then destroys the terminal content. A closed window awaiting the reap pass retains its tabs until the reap pass runs. The root tick returns the retirement deadline so a frame or wake fires even when the widget is idle. The service step and all frames in a pass share one timestamp, so no frame observes an expired deadline unprocessed by the service step. `app_destroy()` destroys all remaining content after the window host reaps every window.

The application publishes label and selection changes immediately after each model mutation rather than deferring updates to root preparation. Widget array capacity and label count are not application state, and the view updates labels immediately when widgets are removed.

## Geometry commit

The laid-out content widget is the sole source of terminal geometry. The application derives the content rectangle from native window bounds, CSS, and tab presentation, passing complete `wui_tk_rect2i` and `wui_tk_vec2i` values across interfaces.

The view reserves full CSS tab-bar height while two or more tab entries exist, including closing display entries until their presentation ends. Logical close and tab selection take effect immediately; the view releases the tab-bar reservation only after retiring the last closing entry, committing the grid change once after UI layout. The content origin follows visible tab-bar height so content slides up as the bar collapses while preserving the reserved content size until close presentation ends, expanding once at the final origin. Drag previews can display as overlays. Animation progress can move the content origin, never content size or the cell grid. `wui_tk_tabbar_steady_height()` returns the full CSS height independently of animation progress or widget tab count.

Tab mutations, configure events, restyles, scale changes, and zoom changes invalidate layout without resizing the session directly. After UI layout, `terminal_commit_geometry()` computes the cell grid from the content widget and font metrics; this function is the sole session-resize site in the terminal layer, and terminal creation uses the same calculation for initial session size. An unchanged grid performs zero work, and the terminal layer does not cache tab-bar height to suppress geometry commits.

Inactive content retains its last grid until selected. Before a newly selected tab renders or receives input, the application applies current geometry so the tab does not retain a stale pending grid from another window or font. The session throttles PTY size notifications, retaining the latest pending size and sending the final notification.

## Frame order

Each host pass executes five stages in order:

1. Reap closed windows, returning their tabs to the model.
2. Run the application service step.
3. Drain input events for each window.
4. Run the application service step again with the pass frame timestamp.
5. Draw due windows.

The tab model mutates during input events, content reports, and the service step, never during frame drawing. For the main surface, the application executes five stages in order:

1. Tick and lay out the UI.
2. Commit active terminal geometry.
3. Capture the active terminal snapshot.
4. Build the UI scene and compose the frame.
5. Present the surface and schedule the next frame.

A frame never closes a window or modifies a tab, and reads the active terminal handle once. The tab service step never opens or closes a window.

During macOS live resize, AppKit blocks the main loop and suppresses normal host passes; the display refresh callback executes a modal service step before drawing. Because macOS prohibits surface creation or destruction during live resize, a modal service step never opens or closes a window.

A frame never renders a snapshot captured before a geometry change in that same frame. If scene preparation changes content bounds, the application skips the frame and retries. Capturing the snapshot after layout preserves text-blink scheduling accuracy, performing one snapshot capture per frame in the established sequence.

## Behavioral guarantees and verification

Tab architecture invariants:

- Tab creation inherits current working directory and zoom level
- Tab reorder, native drag, detach, and move operations preserve terminal sessions
- Child process exit closes the owning tab after draining its final output
- The application renderer and native windows preserve their established ownership boundaries

Automated test coverage:

- Opening and closing a second tab restores original shell rows
- Closing multiple tabs during animations keeps the cell grid size stable
- Content origin slides with the tab bar during collapse animations
- A single geometry resize runs after close presentation completes
- Closing and reopening tabs during animations maintains tab-bar height reservation
- Selecting an inactive tab after resize or zoom fits its grid to current content bounds
- Transferring a tab between windows fits its grid to the destination window

Architecture verification tools:

- Run `python3 tools/dev/dirgraph.py build` to confirm zero include-graph violations and zero cycles
- Run the UI inspector `lint` command on every affected screen and resolve all findings
- Verify both shell row counts and view bounds in live resize tests because screenshots alone do not confirm PTY grid correctness
