# GitHub Actions CI

This guide describes the GitHub Actions workflows that build and test `wsap_term` and the standalone terminal core.

| Item | Value |
|---|---|
| Workflow | [`.github/workflows/ci.yml`](../.github/workflows/ci.yml) |
| Triggers | Pushes to `main`, pull requests, and manual runs |
| Terminal core workflow | [`.github/workflows/term.yml`](../.github/workflows/term.yml) |
| Terminal core triggers | Pushes and pull requests that change `subprojects/term/**`, and manual runs |
| Rerun workflow | [`.github/workflows/rerun.yml`](../.github/workflows/rerun.yml) |
| Rerun trigger | First attempt of a CI or Terminal core run that fails |
| Manual run | “Actions” → “CI” → “Run workflow” |
| Runners | GitHub-hosted |
| Checkout credentials | Not retained |

Add a path to `paths-ignore` only if the build and regular tests do not read it.

Each job runs `bash tools/ci/build.sh`.
The script configures a release build in `build/ci`.
It uses the default CPU target of the compiler.
It disables LTO to avoid whole-program links for each test binary.
On macOS, the script first builds the app with LTO in `build/ci-app`.
The script checks the include graph, builds the app, and runs regular tests.
The Linux run includes the Kitty parser tests.
CI does not run benchmarks, but the Linux job runs `bash tools/ci/matrix.sh` after `tools/ci/build.sh`.
The script compiles a `benchmarks=true` configuration in `build/ci-bench`.
The script also compiles the X11 configuration in `build/ci-x11` and the CPU-only configuration in `build/ci-cpu`, both with `-Denabled_renderers=cpu`.
Both scripts load the compiler selection and the shared `ci_build` function from `tools/ci/toolchain.sh`.
A compile error does not stop the remaining compile steps, so one run reports every compile error.
CI does not run display integration tests.
Each job uploads Meson logs and keeps them for seven days.
The macOS job also uploads crash reports.

`.github/workflows/term.yml` builds and tests the standalone terminal core in `subprojects/term` on Linux and macOS runners.
The workflow also runs a ten-minute `libFuzzer` run on Linux.

## Jobs without a runner

GitHub fails a run if it finds no runner for a job within 15 minutes.
The job then has no steps, and its annotation reads “The job was not acquired by Runner of type hosted”.
`.github/workflows/rerun.yml` runs `tools/ci/rerun-unassigned.sh`, which reruns such a job up to three times.
The script does not rerun a job that started, and it stops if a newer run exists for the branch.

## macOS runner

The macOS job runs on `macos-26` (Apple Silicon).
It installs these Homebrew packages:

```sh
brew install llvm meson ninja pkgconf harfbuzz libpng rust
```

The macOS job compiles the Meson `install-targets` target with LTO before the regular tests.
Both builds use Homebrew LLVM and its archive tools.
Metal tests use the Apple Silicon GPU on the runner.
The signing test uses temporary Keychains.
It checks that changed builds keep the same certificate-bound identity.
It also checks that a different signer cannot meet the identity requirement.
The test does not change certificate trust or the privacy database.

## Linux runner

The Linux job runs on `ubuntu-24.04`.
It installs GCC 14, Wayland libraries, HarfBuzz, FreeType, and fonts.
It also installs `libvulkan-dev` and `glslc` to build and test the Vulkan renderer.
The fonts are JetBrains Mono, DejaVu, Noto, Noto CJK, and Noto Color Emoji.
It uses the CMake and Ninja tools of the runner image.
It installs Meson with pip and the Vulkan headers from source.
It updates the stable Rust toolchain for the AccessKit source fallback.
Both jobs build the pinned AccessKit C library with Meson.
The runner keeps the default fontconfig settings of the image.
These settings select RGB subpixel antialiasing.
The font and render tests set their own rendering mode.
The regular tests do not need a display server.
