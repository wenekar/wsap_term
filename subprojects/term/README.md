# wsap_vtcore

`wsap_vtcore` is a headless C11 terminal core that parses terminal output and maintains screen, scrollback, input-mode, and snapshot state. The library requires `libm` and a threads library and does not include a renderer, font rasterizer, PTY driver, or process runner.

| Path | Contents |
|---|---|
| `include/wsap_vtcore/` | Public C headers and Unicode headers |
| `src/` | Private implementation |
| `tests/` | Unit, model, fuzz, portability, and Kitty parser tests |
| `benchmarks/` | Write, resize, and history benchmarks |
| `tools/` | Amalgamation and Unicode generators |
| `examples/` | Stdin-to-snapshot embedding example |

## Build and test

```sh
meson setup build && meson test -C build
```

## Documentation

[docs/README.md](docs/README.md) indexes the core reference guides: [embedding](docs/embedding.md), [SIMD dispatch](docs/simd.md), [API](docs/api.md), [architecture](docs/architecture.md), [security](docs/security.md), [testing](docs/testing.md), [build validation](docs/build-validation.md), and [compatibility](docs/compatibility.md).
