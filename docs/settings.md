# Settings window

The "Settings" window edits and saves configuration options for `wsap_term` in a dedicated window.

| Entry point | Action |
|---|---|
| Command palette or terminal context menu | Choose "Settings" |
| Linux shortcut | `Ctrl+Shift+,` |
| macOS shortcut | `Cmd+,` |

Opening "Settings" while the window is open focuses the existing window. The settings window remains in windowed mode even when terminal windows start fullscreen. Terminal font size changes do not affect the settings window text size.

## Controls

The form displays all public configuration options. Category buttons select an option group. The search field matches option names, configuration keys, help text, categories, and current values; press `Ctrl+F` or `Cmd+F` to focus search.

Theme and font controls combine a text field and a dropdown menu. The font dropdown lists installed monospace families, the theme dropdown lists the theme catalog, and the text field accepts a custom font pattern or CSS file path. Other dropdown controls list all valid values for their option.

Each dropdown provides a search field and a scroll track. Press Up, Down, and Enter to choose a value, or press Escape or click outside the dropdown to close it; focus returns to the input control on close, and Tab stays inside an open dropdown. The main form also provides a scroll track: Tab scrolls the next field into view, and Page Up or Page Down scrolls the form.

Color palette fields accept `#rrggbb`, `#rgb`, and `rgb:rr/gg/bb`. Select the default theme to apply palette settings from the configuration file; a named theme supplies its own palette colors.

Click "Config file" to open the active configuration file in the system file handler. Click "Font help" or "Color help" to open the corresponding documentation in the default browser.

## Save and cancel

Edits remain in the draft form until saved. Invalid fields display an error and disable "Save". Choosing "Save" updates modified keys in the configuration file loaded at startup, updating duplicate keys and option aliases while preserving comments, unknown keys, and unchanged settings. `wsap_term` writes a temporary file and atomically renames that file over the configuration file. A write failure leaves the existing configuration file and runtime settings intact, displays the error, and retains the draft.

Press `Ctrl+S` or `Cmd+S` to save a valid draft. Click "Reset all" to load default values into the draft. Click "Cancel" or press Escape to close the settings window and discard unsaved edits. Closing the settings window leaves terminal windows open.

Theme, palette, font, and cursor changes apply to open terminals immediately, and font size changes preserve each tab's zoom offset. Shell command and history changes apply to new tabs. Window size, fullscreen, and vertical sync changes apply to new windows. Environment variables and command-line arguments override configuration file values at startup.
