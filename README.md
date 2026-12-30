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

Pass `-Denabled_renderers=cpu` for a CPU-only build. Run `meson test -C build --print-errorlogs` to execute the test suite.

## Documentation

[docs/README.md](docs/README.md) indexes the full reference set, including [build and install](docs/build.md), [usage](docs/usage.md), [settings](docs/settings.md), [inline graphics](docs/graphics.md), [SSH](docs/ssh.md), and [development](docs/development.md).

## License

[MIT](LICENSE)
