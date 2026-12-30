# wsap_term

`wsap_term` is a terminal emulator for Linux and macOS with tabs, configurable fonts and themes, inline graphics, and extended keyboard protocol support.

| Platform | Window system | Rendering |
|---|---|---|
| Linux | Wayland | Vulkan with CPU fallback |
| Linux | X11 | Vulkan with CPU fallback |
| macOS 14 or later | Cocoa | Metal |

## Build and run

```sh
meson setup build --prefix="$HOME/.local" --buildtype=release -Doptimization=3 -Db_lto=true -Disa=native
meson compile -C build
./build/bin/wsap_term
```

Pass `-Denabled_renderers=cpu` for a CPU-only build, and run `meson test -C build --print-errorlogs` for the test suite.

## Documentation

Browse the [documentation index](docs/README.md) for [build and installation](docs/build.md), [usage](docs/usage.md), [settings](docs/settings.md), [inline graphics](docs/graphics.md), [SSH](docs/ssh.md), and [development](docs/development.md).

## License

[MIT](LICENSE)
