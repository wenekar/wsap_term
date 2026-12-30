# Using the terminal

## Controls and guides

| Task | Shortcut, command, or guide |
|---|---|
| Open Settings | Linux: `Ctrl+Shift+,`; macOS: `Cmd+,` |
| Change fonts, colors, or themes | [Settings](settings.md) |
| Select scrollback and screen | "Select All" in the context menu or command palette |
| Display inline images | [Inline graphics](graphics.md) (SIXEL and Kitty graphics) |
| List command-line options | `wsap_term --help` |
| Configure remote terminal capabilities | [SSH setup](ssh.md) |

## Scrolling, selection, and menus

Each mouse wheel notch scrolls history by three rows. Touchpad scroll distances accumulate until they reach a full row before advancing the viewport. Horizontal scroll motion routes to programs that request mouse reporting and does not scroll terminal history.

Drag the pointer past the top or bottom viewport edge to extend a selection beyond visible lines. Autoscroll speed increases with pointer distance from the edge.

On macOS, menu bar items display the keyboard shortcuts bound in the active keymap.

## Modified keys in Vim, Emacs, and tmux

`wsap_term` supports the Kitty keyboard protocol and xterm `modifyOtherKeys`. With the default `TERM=xterm-wsap-256color`, Vim enables `modifyOtherKeys` and Emacs loads `term/xterm.el` automatically.

| Application | Setting | Purpose |
|---|---|---|
| Vim | `set keyprotocol^=wsap:kitty` | Selects the Kitty keyboard protocol |
| Emacs | `(add-to-list 'term-file-aliases '("wsap_term" . "xterm"))` | Loads `term/xterm.el` when `TERM` starts with `wsap_term` |
| tmux | `set -s extended-keys on` | Enables extended-key forwarding inside tmux |

Use `^=` rather than `+=` in Vim because Vim applies the first matching entry in `keyprotocol`, and `xterm:mok2` otherwise matches `xterm-wsap-256color` first. Emacs requires the alias only when `TERM` uses a `wsap_term*` name rather than `xterm-wsap-256color`.
