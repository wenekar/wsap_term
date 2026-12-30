# GitHub Actions CI

| Item | Value |
|---|---|
| Main workflow | [`.github/workflows/ci.yml`](../.github/workflows/ci.yml) |
| Main triggers | Pushes to `main`, pull requests, and manual runs |
| Terminal core workflow | [`.github/workflows/term.yml`](../.github/workflows/term.yml) |
| Terminal core triggers | Pushes and pull requests touching `subprojects/term/**`, and manual runs |
| Rerun workflow | [`.github/workflows/rerun.yml`](../.github/workflows/rerun.yml) |
| Rerun trigger | First failed attempt of a CI or Terminal core run |
| Manual run | "Actions" → "CI" → "Run workflow" |
| Runners | GitHub-hosted |
| Checkout credentials | Not retained |

Add a path to `paths-ignore` only when neither the build nor regular tests read that path.

Each CI job runs `bash tools/ci/build.sh`, which configures a release build in `build/ci` using the compiler default CPU target and disabling LTO so test binaries avoid whole-program links. On macOS, `tools/ci/build.sh` first builds the application with LTO in `build/ci-app`. The script validates the include graph, compiles the application, and runs regular tests (including Kitty parser tests on Linux).

CI does not run benchmarks or display integration tests, but the Linux job runs `bash tools/ci/matrix.sh` after `tools/ci/build.sh` to compile a `benchmarks=true` build in `build/ci-bench`, an X11 build in `build/ci-x11`, and a CPU-only build in `build/ci-cpu` (the latter two with `-Denabled_renderers=cpu`). Both scripts source compiler selection and the shared `ci_build` function from `tools/ci/toolchain.sh`. A compile error does not halt remaining compile steps, so a single run reports every compile error. Each job uploads Meson logs with seven-day retention, and the macOS job also uploads crash reports.

`.github/workflows/term.yml` builds and tests the standalone terminal core in `subprojects/term` on Linux and macOS runners and executes a ten-minute `libFuzzer` run on Linux.

## Jobs without a runner

GitHub fails a workflow run if GitHub does not acquire a runner within 15 minutes; the job runs zero steps and records the annotation `"The job was not acquired by Runner of type hosted"`. `.github/workflows/rerun.yml` invokes `tools/ci/rerun-unassigned.sh`, which reruns an unassigned job up to three times. The script skips jobs that started and stops if a newer run exists for the same branch.

## macOS runner

The macOS job runs on `macos-26` (Apple Silicon) and installs these Homebrew packages:

```sh
brew install llvm meson ninja pkgconf harfbuzz libpng rust
```

The macOS job compiles the Meson `install-targets` target with LTO before running regular tests; both builds use Homebrew LLVM and its archive tools. Metal tests run on the runner's Apple Silicon GPU. The signing test uses temporary Keychains to verify that modified builds preserve the certificate-bound identity and that a different signer fails the identity requirement without altering certificate trust or the privacy database.

## Linux runner

The Linux job runs on `ubuntu-24.04` and installs GCC 14, Wayland libraries, HarfBuzz, FreeType, `libvulkan-dev`, `glslc`, and fonts (JetBrains Mono, DejaVu, Noto, Noto CJK, and Noto Color Emoji). The job uses the runner image's CMake and Ninja tools, installs Meson via `pip`, builds Vulkan headers from source, and updates the stable Rust toolchain for the AccessKit source fallback. Both Linux and macOS jobs build the pinned AccessKit C library with Meson. The Linux runner preserves the image's default Fontconfig settings (RGB subpixel antialiasing), while font and render tests configure their own rendering mode explicitly. Regular tests do not require a display server.
