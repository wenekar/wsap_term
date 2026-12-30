# API guide

Include `<wsap_vtcore/wsap_vtcore.h>` to use the public `wsap_vtcore` API. The header compiles as C11 and C++ with C linkage.

## Create and free

Zero-initialize `struct wsap_vtcore_options` before setting fields. Passing `NULL` is equivalent to passing a zero-initialized options struct.

| Option | Zero or unset value |
|---|---|
| Width | 80 columns |
| Height | 24 rows |
| `scrollback` | History disabled |
| Theme | Built-in colors |
| Name | `wsap_vtcore` for `NULL` or an empty string |
| Cursor style | Block cursor (`WSAP_VTCORE_CURSOR_BLOCK`) |
| Reserved field | Must be zero-initialized |

The scrollback limit counts logical lines from `0` through `WSAP_VTCORE_SCROLLBACK_MAX`. A logical line can wrap across multiple display rows. Zero releases history storage while preserving the live grid; set `scrollback` explicitly to `WSAP_VTCORE_SCROLLBACK_DEFAULT` to use the predefined capacity.

`wsap_vtcore_new()` allocates a terminal instance and returns `NULL` on invalid options or allocation failure. The core copies configuration values, including callback pointers, without copying the object referenced by `callbacks.ud`; the host must keep that object alive for every callback that reads it. `wsap_vtcore_free()` destroys a terminal instance, and invoking core functions on a freed instance causes undefined behavior.

Internal allocation failures leave terminal state valid. Functions returning `bool` return false on allocation failure; functions without failure return values drop unallocatable output without crashing. A full reset (`ESC c`) restores initial screen state once memory is available, clears scrollback history and all shell marks, resets the palette and dynamic colors to the active theme, and clears the pointer shape. `alloc-failure-test` validates recovery under allocation failures.

## Threads and callbacks

An internal writer lock serializes core operations per terminal instance. `wsap_vtcore_lock()` and `wsap_vtcore_unlock()` expose this lock for batched operations; the lock is recursive on the same thread and requires one matching unlock per lock call. Destroying a terminal instance concurrently with other operations causes undefined behavior. Snapshot objects are independent of terminal instances, so multiple threads can read the same snapshot concurrently while no thread updates or frees it.

Callbacks execute synchronously while the internal writer lock is acquired, and text pointers passed to callbacks reference temporary buffers that expire when the callback returns. Because the recursive lock does not permit parser re-entry, callbacks must not invoke mutating functions (`wsap_vtcore_feed()`, `wsap_vtcore_resize()`, `wsap_vtcore_free()`); defer mutations until the enclosing call returns. The `reply` callback receives terminal response bytes and their byte length and must copy or transmit those bytes before returning.

## Feeding output

`wsap_vtcore_feed()` parses output bytes into the terminal instance. A `NULL` byte pointer is valid only when `len` is zero, and `WSAP_VTCORE_FEED_ONLCR` is the only supported flag. `wsap_vtcore_feed()` returns false for a `NULL` terminal, invalid byte pointer, or unsupported flag, and returns true once the parser accepts the byte span. A true return does not guarantee support for every sequence or success of every internal allocation. The core does not retain input buffers after returning and accepts arbitrary chunk boundaries, including splits inside multibyte UTF-8 sequences or escape sequences.

## Graphics

Install a receiver with `wsap_vtcore_set_graphics()` to consume image commands from the terminal stream; without a receiver, `wsap_vtcore` does not emit graphics events or reply to Kitty graphics queries. Images are excluded from text snapshots. The receiver owns image storage, placement lifetimes, clipping, and rendering, keeping placements synchronized with scrolling, erasure, resize, and screen switches. Copy any command payload that must outlive the callback. Call `wsap_vtcore_graphics_track_rows()` for live rows covered by a placement, then call `wsap_vtcore_graphics_rows()` to resolve those row IDs in the view. Installing a receiver causes `wsap_vtcore` to advertise SIXEL in primary device attributes.

| Protocol | Accepted input |
|---|---|
| [Kitty graphics](https://sw.kovidgoyal.net/kitty/graphics-protocol/) | Direct `t=d` transfers (including chunked uploads); RGB, RGBA, and PNG; query, transmit, transmit-and-place, place, and delete by ID or position |
| [SIXEL](https://vt100.net/docs/vt3xx-gp/chapter14.html) | DCS `q` raster data, raster attributes, repeats, band advances and overstrikes, RGB and HLS color registers, and transparent or opaque backgrounds |

Kitty queries invoke the receiver before `wsap_vtcore` emits a reply so the receiver can reject unsupported formats or quota-exceeding images. The core checks dimensions for uncompressed PNG; the receiver must validate and decode PNG and inflate zlib streams to the exact reported byte count. Kitty file and shared-memory transfers, indexed color formats, frame composition, and virtual or relative placements are unsupported. The receiver numbers frames in arrival order and drives animation playback from the host frame time passed to `wsap_vtcore_snapshot_update()`. The core advances the Kitty cursor right and down by the receiver's reported cell extent, clamping to screen edges without scrolling, and discards an interrupted or truncated APC without replying.

SIXEL initializes its color registers from the terminal palette and resets them for each image, delivering RGBA pixels and the pixel aspect ratio separately to the receiver. SIXEL starts at the cursor; when cell pixel height is known, the core scrolls to make room before delivering the image, and uses the receiver's returned cell extent to advance the cursor. Mode 80 draws from the top left without moving the cursor, and mode 8452 leaves the cursor to the right of the image in scrolling mode. Writing characters over tracked rows emits `WSAP_VTCORE_GRAPHICS_ERASE` with `sixel_only` set so receivers clear overwritten SIXEL cells while preserving Kitty placements.

| Limit | Value |
|---|---|
| Image width or height | 4,096 pixels |
| Kitty encoded payload per chunk | 4,096 bytes |
| Kitty assembled bytes or SIXEL bitmap | 32 MiB |
| SIXEL DCS body (including parameters) | 16 MiB |

## Character sets

`wsap_vtcore` decodes input as UTF-8 and supports DEC ISO 2022 character sets. Character set mapping transforms only printable ASCII codes (`0x21`–`0x7E`); space (`0x20`), DEL (`0x7F`), and non-ASCII code points remain unchanged.

- `ESC ( F`, `ESC ) F`, `ESC * F`, and `ESC + F` designate 94-character sets into G0, G1, G2, or G3.
- `ESC - F`, `ESC . F`, and `ESC / F` designate 96-character sets into G1, G2, or G3.
- SI activates G0 in GL; SO activates G1 in GL.
- `ESC n` (LS2) and `ESC o` (LS3) activate G2 or G3 in GL.
- `ESC N` (SS2) and `ESC O` (SS3) select G2 or G3 for the next character only. UTF-8-encoded C1 controls (`U+0080`–`U+009F`) print nothing and execute no control sequence. Intervening control sequences preserve a pending single shift, and combining marks attach to the previous cell without consuming the single shift.
- `ESC ~`, `ESC }`, and `ESC |` (LS1R, LS2R, LS3R) activate character sets in GR. Because bytes from `0x80` decode as UTF-8, GR mappings do not alter displayed text, though the core retains GR designations for DECSC and DECCIR.

| Final byte | Character set |
|---|---|
| `B` | ASCII |
| `0` | DEC Special Graphics |
| `<` or `% 5` | DEC Supplemental Graphics |
| `>` | DEC Technical |
| `A` (96-character designator) | ISO Latin-1 Supplemental |
| `A` | United Kingdom |
| `4` | Dutch |
| `C` or `5` | Finnish |
| `R` or `f` | French |
| `Q` or `9` | French Canadian |
| `K` | German |
| `Y` | Italian |
| `E`, `6`, or `` ` `` | Norwegian and Danish |
| `% 6` | Portuguese |
| `Z` | Spanish |
| `H` or `7` | Swedish |
| `=` | Swiss |

National Replacement Character Sets (NRCS):

- National sets other than UK require NRCS mode (DECNRCM, `CSI ? 42 h`); without NRCS mode, those designators select ASCII, and disabling NRCS mode preserves existing designations.
- The UK set replaces `#` with `£` only while NRCS mode is enabled.
- NRCS mode does not affect UTF-8 decoding.
- DECRQM reports mode 42 state; full reset (RIS) clears mode 42, and soft reset (DECSTR) preserves mode 42.

Character set mapping rules:

- DEC Supplemental Graphics maps codes to DEC Multinational characters at `code + 0x80`, and ISO Latin-1 Supplemental maps codes to `0x80 + code`; the core maps both sets in GL.
- Unassigned DEC Technical positions (including summation components `0x38`–`0x3B`) map to `U+2426` (reversed question mark).
- The parser consumes and ignores unknown intermediate ESC sequences, including unknown set designators and two-intermediate designators. C0 controls other than CAN (`0x18`) and SUB (`0x1A`) execute inside ESC sequences without ending them; CAN and SUB cancel the sequence, and DEL (`0x7F`) is ignored. VT500 sets (such as `% 2` and `" 4`) are unsupported.
- DECSC saves G0–G3, GL, and GR without saving active single shifts; DECRC restores them while preserving pending single shifts. Normal and alternate screens maintain separate DECSC slots. Mode `1049` saves and restores character sets with cursor state across screen switches, whereas modes `47` and `1047` switch screens without saving or restoring cursor state or character sets.
- DECCIR restore (`DCS 1 $ t`) loads single shifts, GL, GR, and all four designations; bit *n* of the `Scss` field marks a 96-character set in G*n*.
- Soft reset (DECSTR) and full reset (RIS) restore G0–G3 to ASCII, activate G0 in GL and G2 in GR, and cancel pending single shifts.
- REP repeats the previous displayed character without remapping, and DECFRA does not remap its fill character.

## Snapshots and text

`wsap_vtcore_snapshot_new()` creates a snapshot instance, and `wsap_vtcore_snapshot_free()` releases it. `wsap_vtcore_snapshot_update()` captures current terminal state into the snapshot. `wsap_vtcore_snapshot_update_frame()` captures the display view: while synchronized output (mode 2026) is active, it returns the view captured at frame start; otherwise it matches `wsap_vtcore_snapshot_update()`. `wsap_vtcore_sync_frame()` returns the nonzero monotonic counter for the active synchronized output frame (or `0` when no frame is open), and `wsap_vtcore_sync_end()` resets mode 2026 so hosts can enforce a timeout or flush output on child exit. `wsap_vtcore_snapshot_update_live()` captures the live screen at scroll offset zero without modifying the view's scroll offset; use a separate snapshot instance for live captures. Update functions return false on `NULL` arguments or allocation failure. View structs, row buffers, palettes, and selection spans belong to the snapshot, and getter pointers stay valid until the next update call or snapshot destruction. A failed update preserves previous contents but can relocate internal buffers, so re-fetch getter pointers after every update attempt.

Each snapshot owns an independent copy of terminal state and remains valid after freeing its source terminal instance. Getters read snapshot state without acquiring the terminal writer lock, allowing concurrent reads from multiple threads; updating or freeing a snapshot requires exclusive access. A single snapshot instance can capture different terminal instances across successive updates.

Cells with `text & WSAP_VTCORE_TEXT_CLUSTER` store cluster handles rather than scalar code points. `wsap_vtcore_snapshot_cluster()` copies a cluster's code points into a caller buffer and returns the full cluster length even when capacity is smaller (1 for a normal cell, 0 for an invalid handle or `NULL` snapshot). `wsap_vtcore_snapshot_cluster_direct()` returns a borrowed pointer to the cluster code points and writes the length, returning `NULL` when the cell is not a cluster or the handle is invalid. Cluster handles are scoped to the current snapshot version; never retain handles across snapshot updates.

Cell widths define grid column spans:

- Width `0`: continuation cell of a wide character (does not emit text)
- Width `1`: single-column cell (render the code point or cluster once)
- Width `2`: double-column cell (render the code point or cluster once across two columns)

`wsap_vtcore_snapshot_row_size()` returns a view row's line-size attribute (history rows and out-of-range row indices always return `WSAP_VTCORE_LINE_SINGLE`, and line-size changes alter the row key):

- `WSAP_VTCORE_LINE_SINGLE`: standard single-width line
- `WSAP_VTCORE_LINE_DOUBLE_WIDTH`: double-width line (DECDWL); render cells in the first half of columns at double width with remaining columns blank
- `WSAP_VTCORE_LINE_DOUBLE_TOP`: top half of a double-height line (DECDHL); render upper glyph halves at double height and double width
- `WSAP_VTCORE_LINE_DOUBLE_BOTTOM`: bottom half of a double-height line (DECDHL); render lower glyph halves at double height and double width

The view and its palette belong to the snapshot. `wsap_vtcore_view_color()` resolves a `wsap_vtcore_color` value to an ARGB integer using the view palette.

## Reports and host data

`wsap_vtcore` emits report responses through `callbacks.reply`. Two host setters configure report inputs:

- `wsap_vtcore_set_cell_pixels()` configures cell pixel dimensions (`x` width, `y` height) used by `CSI 14 t` (text area in pixels) and `CSI 16 t` (cell size in pixels). Zero or negative values mark dimensions unknown so both reports return zero pixels. Mouse mode 1016 (SGR pixels) ignores this setting and reports coordinates directly from `wsap_vtcore_mouse_event.pixel`.
- `wsap_vtcore_set_color_scheme()` configures the active color scheme for `CSI ? 996 n`, which replies `CSI ? 997 ; 1 n` (dark) or `CSI ? 997 ; 2 n` (light). Under `WSAP_VTCORE_COLOR_SCHEME_UNKNOWN`, the core compares theme foreground and background luminance, reporting light when background luminance exceeds foreground luminance and dark otherwise. Invalid enum values are ignored.

Autonomous report notifications:

- Mode 2031: emits `CSI ? 997` when `wsap_vtcore_set_color_scheme()` or `wsap_vtcore_set_theme()` changes the effective color scheme; dynamic palette updates (OSC 11) do not trigger this report.
- Mode 2048: emits `CSI 48 ; rows ; cols ; height ; width t` on mode enable, after size-changing resizes, and on cell pixel size updates (reporting zero pixel dimensions when unknown).

Reports requiring no host configuration:

- `CSI 18 t`: text area size in characters
- `CSI 19 t`: display screen size in characters
- `CSI ? 6 n` (DECXCPR): cursor position and page 1, respecting origin mode (DECOM)
- `CSI = c` (DA3): unit identification `00000000`

Reports triggered by host API calls execute synchronously while the terminal writer lock is acquired. Soft reset (DECSTR) and full reset (RIS) clear modes 2031 and 2048 without resetting configured host parameters.

## Titles

When `callbacks.title` is set, `wsap_vtcore` records the latest title from OSC 0 or OSC 2 and ignores OSC 1 (icon name). `CSI 22 t` pushes the current title onto an internal title stack, and `CSI 23 t` pops the top title and delivers it through `callbacks.title`. Parameters 0, 1, and 2 select the window title; other parameters and xterm stack indices are ignored.

The title stack stores up to 10 titles, discarding the oldest entry on overflow and doing nothing when popped empty. Before storing or delivering a title, `wsap_vtcore` strips C0 controls, DEL, C1 controls (`U+0080`–`U+009F`), bidirectional controls (`U+202A`–`U+202E` and `U+2066`–`U+2069`), and invalid UTF-8 bytes, truncating at 1,024 bytes without splitting multibyte UTF-8 sequences. A title pushed before setting any title restores as an empty string. Full reset (RIS) clears the title stack while preserving the current title. Without `callbacks.title`, title stack commands are ignored.

## Shell integration

`wsap_vtcore` parses OSC 133 shell integration marks:

- `OSC 133 ; A`: starts a prompt at the cursor row. Any `k` option other than `k=i` marks a secondary prompt, advancing the retained prompt row while a primary prompt is active rather than adding a new mark. Any `redraw` option other than `redraw=1` disables retaining prompt rows across resizes. `wsap_vtcore` retains prompt rows on resize only for shells that close prompts with `OSC 133 ; B`, `C`, or `D`, releasing retained prompt rows if they scroll off screen.
- `OSC 133 ; B`: marks the start of command input.
- `OSC 133 ; C`: marks the start of command output.
- `OSC 133 ; D`: marks command completion with an optional 32-bit decimal exit code (out-of-range or non-decimal codes are ignored).

Each row can store one prompt mark and one output mark, following the row into history, across scrolls, and across grid resizes. The alternate screen does not store marks. Full reset (RIS) clears history and all marks on visible and history rows, ED 3 clears marks on history rows, and erasing an entire line clears marks on that line.

`wsap_vtcore_find_prompt()` and `wsap_vtcore_command_at()` take viewport-relative row indices: `0` is the top viewport row, negative indices address history rows preceding the viewport, and indices at or past viewport height address rows following the viewport. `wsap_vtcore_scroll(t, -row)` scrolls `row` to the top of the viewport. Both query functions return false on the alternate screen or for invalid arguments, and returned command structs stay valid until the next terminal or viewport mutation.

`wsap_vtcore_find_prompt()` locates the nearest prompt row before (`dir < 0`) or after (`dir > 0`) the start row, excluding the start row itself. `wsap_vtcore_command_at()` describes the command containing a given row, starting at a prompt row and ending before the next prompt row: `cmd->finished` is true after `OSC 133 ; D` or a subsequent prompt, `cmd->has_output` is true when `OSC 133 ; C` marked a row before the next prompt, and command output ends at the cursor row.

Additional shell integration sequences:

- `OSC 9 ; 4 ; state ; percent` reports command progress through `callbacks.progress`: `WSAP_VTCORE_PROGRESS_REMOVE` (0, removes progress), `WSAP_VTCORE_PROGRESS_NORMAL` (1, normal progress; missing percentage defaults to 0), `WSAP_VTCORE_PROGRESS_ERROR` (2, error state), `WSAP_VTCORE_PROGRESS_INDETERMINATE` (3, indeterminate), and `WSAP_VTCORE_PROGRESS_PAUSED` (4, paused). `percent` is `-1` when omitted for non-normal states; percentages exceeding 100 clamp to 100; non-decimal percentages or states greater than 4 are ignored. Progress reports do not invoke `callbacks.notify`.
- `OSC 7 ; file://host/path`, `OSC 9 ; 9 ; path`, and `OSC 1337 ; CurrentDir=path` set the working directory returned as a fresh allocation by `wsap_vtcore_cwd()`. Enclosing quotes are stripped for `OSC 9 ; 9` and `OSC 1337 ; CurrentDir`. `wsap_vtcore` stores only absolute paths up to 4,096 bytes without NUL, C0, or DEL bytes, preserving the prior path on invalid input; an empty `OSC 7` clears the path. For `OSC 7`, the core accepts only an empty host, `localhost`, or the local hostname (ASCII case-insensitive, matching a short hostname against an FQDN with the same first label) and ignores foreign hosts.
- `OSC 9 ; text` delivers a desktop notification after `OSC 9 ; 4` and `OSC 9 ; 9` dispatch, ignoring empty payloads and ConEmu payloads beginning with ASCII digits followed by `;`.
- `OSC 1337 ; SetUserVar=name=base64` decodes base64 and invokes `callbacks.user_var` with the decoded byte length and a terminating NUL byte. Names accept up to 255 bytes and decoded values up to 4,096 bytes; oversized inputs and invalid base64 are rejected. Name and value pointers stay valid only during callback execution.

`callbacks.progress` and `callbacks.user_var` overlay the first reserved fields of `struct wsap_vtcore_options` to keep struct size constant across versions.

## Cell styles

The `attrs` field stores SGR attributes in a 16-bit bitfield (`wsap_vtcore_attr`). `WSAP_VTCORE_ATTR_BLINK` represents both SGR 5 and SGR 6 without distinguishing slow and rapid blink. `WSAP_VTCORE_ATTR_CONCEAL` represents SGR 8 while preserving underlying characters. `wsap_vtcore_attr_underline()` extracts the active `wsap_vtcore_underline` value from `attrs`.

`wsap_vtcore_snapshot_row_underline_colors()` returns a per-column array of underline colors (SGR 58) for a view row, where `WSAP_VTCORE_COLOR_NONE` indicates using the cell foreground color. The function returns `NULL` for a `NULL` snapshot, out-of-range row, or row without custom underline colors; returned pointers follow snapshot getter lifetime rules.

DECSCA protection guards cells during selective erases (DECSED, DECSEL, DECSERA), whereas standard erases (ED, EL, ECH) erase protected cells. DECSERA replaces characters with spaces while preserving attributes and colors.

`wsap_vtcore` interns hyperlink and underline color pairs in a style table with capacity for 8,191 concurrent pairs, storing style IDs in cells, history runs, and reflow state. When the table fills, the core sweeps unused entries; if every entry stays referenced, it strips hyperlinks and underline colors from the oldest closed history lines to free about 1,024 entries while preserving text, foreground and background colors, and other attributes.

## Private modes

Reverse wraparound alters Backspace (BS) and Cursor Backward (CUB) when autowrap mode (DECAWM, mode 7) is enabled; moving left past the left margin jumps to the right margin of the preceding row:

- Mode 45 enters the preceding row only when that row wrapped into the current row, stopping at the start of a wrapped line and allowing travel across the top margin.
- Mode 1045 enters any preceding row, wrapping from the top margin to the bottom margin and stopping at the top of the screen when starting outside the top margin.
- After filling a line, the cursor retains pending wrap; the first backward step clears pending wrap without moving the cursor.

Mode 1007 (alternate scroll) defaults to disabled and is reported by `wsap_vtcore_modes.alternate_scroll`. `wsap_vtcore_input_encode_mouse()` converts wheel presses or scroll events into Up and Down cursor keys when mode 1007 is active, the alternate screen is active, and mouse reporting is disabled, emitting `scroll_lines` keys (at least one) as `ESC O A`/`ESC O B` in application cursor mode (DECCKM, mode 1) or `ESC [ A`/`ESC [ B` otherwise.

Private mode save and restore (`CSI ? Pm s` XTSAVE and `CSI ? Pm r` XTRESTORE) store one saved state per DEC private mode, overwriting earlier saved states and ignoring unknown or fixed modes. XTRESTORE modifies a mode only when its current state differs from the saved state and leaves unsaved modes unchanged. Mode 1048 saves and restores cursor state, and mouse modes save individually. `CSI s` and `CSI r` without `?` keep their standard ANSI/DEC meanings (SCOSC or DECSLRM, and DECSTBM).

Keypad mode 66 (DECNKM) mirrors `ESC =` (application keypad) and `ESC >` (numeric keypad).

DECRQM (`CSI ? Pm $ p`) reports status 3 (permanently set) for immutable features and status 2 (reset) for mode 1048:

- Mode 2 (DECANM): ANSI mode is permanent; VT52 mode is unsupported
- Mode 1046: alternate screen switching is permanently available
- Mode 2027: extended grapheme joining under [Unicode 18 UAX #29](https://www.unicode.org/reports/tr29/tr29-49.html#Grapheme_Cluster_Boundary_Rules) is permanently enabled (up to 20 code points per cell; terminal controls, standalone zero-width marks, and display width follow terminal rules)
- ANSI mode 12 (SRM, `CSI 12 $ p`): local echo is permanently disabled

Soft reset (DECSTR) and full reset (RIS) reset modes 45, 1045, and 66 while preserving mode 1007. Soft reset preserves XTSAVE values; full reset clears all XTSAVE values.

## Input encoding and allocated strings

`wsap_vtcore_input_encode_key()`, `wsap_vtcore_input_encode_mouse()`, and `wsap_vtcore_input_encode_paste()` write into caller-supplied byte buffers and return `struct wsap_vtcore_input_result`:

- `WSAP_VTCORE_INPUT_BYTES`: buffer contains `len` valid encoded bytes
- `WSAP_VTCORE_INPUT_CONSUMED`: event consumed without producing terminal bytes (including dropped mouse events)
- `WSAP_VTCORE_INPUT_BUFFER_FULL`: caller buffer capacity insufficient; partial bytes might be written and must be discarded
- `WSAP_VTCORE_INPUT_UNHANDLED`: encoder did not match the event, including invalid event or mode arguments

`struct wsap_vtcore_modes` exposes two xterm key modifier fields shared across normal and alternate screens (only resource `4` is supported; requests for other resources are ignored without a reply, and DECSTR and RIS reset both fields to zero):

- `modify_other_keys`: level `0`, `1`, or `2` set by `CSI > 4 ; Pv m` (values exceeding `2` clamp to `2`), cleared by `CSI > 4 m`, `CSI > m`, or `CSI > 4 n`, and queried by `CSI ? 4 m` (replies `CSI > 4 ; Pv m`); nonzero Kitty keyboard flags take precedence over `modify_other_keys`
- `format_other_keys`: format selector set by `CSI > 4 ; Pv f` (`1` selects `CSI code ; mods u`; any other value selects `CSI 27 ; mods ; code ~`) and queried by `CSI > 4 g` (replies `CSI > 4 ; Pv f`)

`wsap_vtcore_input_encode_paste()` strips bidirectional embedding, override, and isolate controls (`U+202A`–`U+202E` and `U+2066`–`U+2069`) while preserving `U+061C`, `U+200E`, `U+200F`, and `U+FEFF`.

Functions that allocate NUL-terminated strings (`wsap_vtcore_cwd()`, `wsap_vtcore_pointer_shape()`, `wsap_vtcore_selection_text()`, `wsap_vtcore_link_at()`, `wsap_vtcore_history_text()`) follow one ownership contract:

- Return a newly allocated NUL-terminated string released with `wsap_vtcore_text_free()` (never pass returned pointers to standard `free()`).
- Return `NULL` when the terminal has no value for the query (no working directory, pointer shape, selection, or link under the cell), on a `NULL` terminal, or on allocation failure; `wsap_vtcore_history_text()` alone returns an allocated empty string for empty history.

`wsap_vtcore_history_text(t, max_rows)` returns the last `max_rows` history rows preceding the viewport, returning an allocated empty string for zero or negative `max_rows`.

`wsap_vtcore_history_text_range()` returns text for a range of history rows, trimming trailing blanks per logical line; when the last row of the range wraps into a subsequent row outside the range, that row retains its trailing blanks.

`wsap_vtcore_history_epoch()` changes on history clear, line pullback onto the screen, line truncation, rewrap, or screen switch, while appending new lines or evicting the oldest lines preserves the epoch. While the epoch stays unchanged, `wsap_vtcore_history_first_line()` increases by the count of evicted lines and remaining lines preserve their text, enabling incremental history indexes to drop evicted lines and append only new ones.

## Invalid arguments

Functions validate input arguments individually: query functions return zero or `NULL` for `NULL` pointers or out-of-range coordinates, and mutating functions reject invalid arguments without altering terminal state.
