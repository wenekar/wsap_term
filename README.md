# wsap_term

wsap_term is a terminal emulator for Linux and macOS. It supports tabs and lets you change fonts, colors, and themes from the Settings window.

| Platform | Window system | Rendering |
|---|---|---|
| Linux | Wayland | Vulkan with CPU fallback |
| Linux | X11 | Vulkan with CPU fallback |
| macOS 14 or later | Cocoa | Metal |

## Build and run

Install the prerequisites for your platform from the [build guide](docs/build.md), then configure and build with Meson from the repository root:

```sh
meson setup build --prefix="$HOME/.local" --buildtype=release -Doptimization=3 -Db_lto=true -Disa=native
meson compile -C build
./build/bin/wsap_term
```

**Local installation.** Set the Meson prefix to `~/.local` for a per-user installation. Follow the [build and installation guide](docs/build.md).

## Using the terminal

| Task | Shortcut or guide |
|---|---|
| Open Settings | Linux: `Ctrl+Shift+,`; macOS: `Cmd+,` |
| Change fonts, colors, or themes | [Settings guide](docs/settings.md) |
| Select text beyond the visible lines | Drag the selection above or below the terminal. The text scrolls faster as the pointer moves farther away. |
| Select the scrollback and the screen | Select All in the context menu or command palette |
| Use the macOS menu bar | The menus show the shortcuts of the active keymap |
| Display inline images | [SIXEL and Kitty graphics](docs/graphics.md) |
| List command-line options | `wsap_term --help` |
| Set up terminal capabilities on a remote host | [SSH guide](docs/ssh.md) |

## Development

**Test suite.** Run `meson test -C build --print-errorlogs`.

Start with the [development guide](docs/development.md) for the source layout and test workflow. The [documentation index](docs/README.md) links to the architecture notes, debugging tools, and CI setup.

## License

[MIT](LICENSE)
