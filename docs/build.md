# Build and install

`wsap_term` builds from source with Meson and Ninja on Linux and macOS.

## Prerequisites

All builds require these tools and libraries:

- A C23 compiler (GCC 14 or later, or Clang 18 or later)
- Meson 1.12 or later
- Ninja and pkg-config
- Python 3.10 or later
- HarfBuzz 7 or later
- libpng 1.6 or later
- zlib 1.2.9 or later

### Linux prerequisites

Linux builds require these additional packages:

- Wayland client development files and `wayland-scanner` (`libwayland-dev`, `libwayland-bin`)
- FreeType and Fontconfig
- libpng and zlib development files (`libpng-dev`, `zlib1g-dev`)
- xkbcommon development files (`libxkbcommon-dev`)

Vulkan GPU rendering on Linux also requires:

- Vulkan headers 1.4.353 or later
- The Vulkan loader (`libvulkan-dev`)
- The `glslc` shader compiler

Distributions such as Ubuntu 24.04 ship older Vulkan headers; install [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) from source on those distributions. In `auto` mode, the build falls back to the CPU renderer when Vulkan headers or `glslc` are missing. At run time, the Vulkan renderer requires a Vulkan 1.3 driver.

### macOS prerequisites

macOS builds require macOS 14 or later and these Homebrew packages:

```sh
brew install llvm meson ninja pkgconf harfbuzz libpng rust
```

## AccessKit

`wsap_term` links AccessKit C statically for accessibility. Meson checks for the `accesskit-c-0.23` pkg-config package at version 0.23.2 or a later 0.23 release. That package must provide the static library; otherwise Meson emits a warning and links the shared library. Set `PKG_CONFIG_PATH` when the system package resides in a custom prefix, and pass `--wrap-mode=nofallback` to require the system package.

When `accesskit-c-0.23` is missing, Meson downloads the pinned 0.23.2 source archive through the subproject wrap file, which adds the dependency version to upstream Meson metadata. That fallback build requires Cargo and Rust 1.87 or later: the first build downloads Rust dependencies, and later builds reuse the Cargo cache. Pass `--skip-subprojects` to `meson install` so Meson installs only application files.

## Build targets

Configure, compile, and test from the repository root:

```sh
meson setup build --prefix="$HOME/.local" --buildtype=release -Doptimization=3 -Db_lto=true -Disa=native
meson compile -C build
meson test -C build --print-errorlogs
```

For a macOS LTO build, export the compiler and archive tools from the same Homebrew LLVM installation before running `meson setup`:

```sh
llvm_bin="$(brew --prefix llvm)/bin"
export CC="$llvm_bin/clang" CXX="$llvm_bin/clang++" OBJC="$llvm_bin/clang"
export AR="$llvm_bin/llvm-ar" NM="$llvm_bin/llvm-nm"
export MACOSX_DEPLOYMENT_TARGET=14.0
```

| Task | Command |
|---|---|
| Build install targets | `meson compile -C build install-targets` |
| Install built application | `meson install -C build --no-rebuild --skip-subprojects` |
| Run test suite | `meson test -C build --print-errorlogs` |

### Release packages

`make dist` configures `$(BUILD_DIR)-dist`, compiles the install targets, and runs `meson dist`. Without Make, run these steps:

```sh
meson setup build-dist --prefix=/usr --buildtype=release -Doptimization=3 -Db_lto=true -Ddev_paths=false --force-fallback-for=accesskit-c -Dbenchmarks=false -Disa=x86-64-v2
meson compile -C build-dist install-targets
meson dist -C build-dist
```

Pass `-Disa=` on non-x86-64 architectures and `--prefix=/usr/local` on macOS. Setting `-Ddev_paths=false` prevents `wsap_term` from searching the build machine's source and build trees for themes, fonts, shell integration scripts, and terminfo. Setting `--force-fallback-for=accesskit-c` builds the pinned AccessKit archive so the binary package does not depend on a system AccessKit library.

The macOS package bundles dynamic libraries from the build machine. Its minimum macOS version equals the highest deployment target required by any bundled library, which `make dist` prints. Because Homebrew compiles libraries for the host macOS release, packaging for an older macOS release requires libraries built for that release.

| Output | Location | Content |
|---|---|---|
| Binary package | `dist/` in the source tree | Built install targets in the format selected by `-Dpackage_format` |
| Source archive | `build-dist/meson-dist/` | Checked-out commit, which `meson dist` also builds and tests |

`meson dist` creates the binary package first and fails if the install targets are not compiled. The `--allow-dirty --no-tests` flags permit a dirty working tree and skip source-archive tests; the source archive still packages the checked-out commit.

### Make compatibility

`make`, `make release`, `make test`, `make install`, `make dist`, and `make dist-local` delegate to Meson. `make install` sets the build prefix to `PREFIX`, compiles the install targets without tests, and confirms the destination before installing without subproject libraries or headers. `make dist-local` runs `meson dist --allow-dirty --no-tests`.

| Make variable | Default |
|---|---|
| `BUILD_DIR` | `build` on Linux; `build-homebrew` on macOS |
| `PREFIX` | `~/.local` |
| `LLVM_BIN` | Homebrew LLVM `bin` directory on macOS |
| `TEST_BUILD_DIR` | `$(BUILD_DIR)-test` |
| `DIST_BUILD_DIR` | `$(BUILD_DIR)-dist` |
| `DIST_PREFIX` | `/usr` on Linux; `/usr/local` on macOS |
| `DIST_ISA` | `x86-64-v2` on x86-64; compiler default elsewhere |

The Make wrapper defaults to `-O3`, native CPU instructions, and LTO. Setting `MESON_SETUP_FLAGS` replaces all default setup flags:

```sh
make BUILD_DIR=build-portable MESON_SETUP_FLAGS="--prefix=$HOME/.local --buildtype=release -Disa=x86-64-v3"
```

## Configuration

Pass Meson options to `meson setup` when creating a build directory, or update an existing build directory with `meson configure BUILD_DIR`.

The renderer selector `enabled_renderers` is an array option and the sole renderer switch. The `auto` value must stand alone: it selects Metal on macOS, tries Vulkan on Linux when Vulkan headers and `glslc` are installed, and always includes the CPU renderer. An explicit GPU selection such as `-Denabled_renderers=metal` or `-Denabled_renderers=metal,cpu` also includes the CPU renderer; pass `-Denabled_renderers=cpu` for a CPU-only build. `metal` is valid only on macOS and `vulkan` only on Linux.

| Meson option | Effect |
|---|---|
| `-Disa=` | Uses the compiler default CPU target |
| `-Disa=x86-64-v3` | Sets an explicit CPU target |
| `-Db_lto=false` | Disables LTO |
| `-Dtests=false` | Excludes tests |
| `-Dbenchmarks=false` | Excludes benchmarks |
| `-Denabled_renderers=auto` | Default: Metal on macOS, optional Vulkan on Linux, plus the CPU renderer |
| `-Denabled_renderers=cpu` | Builds the CPU renderer only |
| `-Denabled_renderers=metal` | Builds Metal and the CPU fallback on macOS |
| `-Denabled_renderers=vulkan` | Builds Vulkan and the CPU fallback on Linux; fails if Vulkan build dependencies are missing |
| `-Denabled_renderers=metal,cpu` | Builds a comma-separated list of renderers |
| `-Dmacos_app_dir=DIR` | Sets the macOS application directory |
| `-Dpackage_format=FORMAT` | Sets the `meson dist` binary format (`arch`, `deb`, `rpm`, `app`, or `tar`); `auto` selects `app` on macOS and `tar` on Linux |

`wsap_vtcore` selects its SIMD level at run time at or above the build-time CPU target.

## Installation

On Linux, launch `wsap_term` from a shell or desktop application menu. On macOS, launch `wsap_term.app` or the installed `wsap_term` binary.

| macOS prefix | Default app directory |
|---|---|
| Under `$HOME` | `~/Applications` |
| Other prefixes | `/Applications` |

A per-user install writes compiled terminfo entries under the install prefix, and `wsap_term` exports `TERMINFO` so child shells resolve `TERM=xterm-wsap-256color`. Commands that clear the environment, such as `sudo`, `su -`, and container runtimes, drop `TERMINFO` and cannot locate a per-user entry. Install the terminfo entries system-wide on Linux so root and other accounts resolve them:

```sh
sudo ~/.local/bin/install-terminfo.sh
```

Substitute the active install prefix when it differs from `~/.local`. Without a system-wide installation, forward `TERMINFO` explicitly for a single command:

```sh
sudo TERMINFO="$TERMINFO" htop
```

Remove installed files with `meson compile -C BUILD_DIR uninstall`.

## macOS updates

Update a local source installation with these commands:

```sh
git pull --ff-only
meson compile -C build install-targets
meson install -C build --no-rebuild --skip-subprojects
```

Restart `wsap_term` after installation; installing does not close open terminal sessions.

The first local install creates a code-signing certificate in the default user Keychain, and later installs reuse that certificate so the application identity stays stable across binary updates. Switching from an ad-hoc signature can trigger a single macOS folder-access prompt, after which subsequent updates preserve granted permissions. Launch the installed application bundle rather than the binary in the build directory, and keep the application directory and bundle identifier unchanged.

Do not delete the `wsap_term local development` identity from Keychain; keep a Keychain backup that includes its private key. Removing a build directory leaves this identity intact. The certificate stays valid for ten years, and creating a replacement certificate can require re-granting system permissions. The installer does not replace an identity whose private key is missing, does not alter certificate trust or the macOS privacy database, and must run without `sudo`.

Set `MACOS_SIGN_IDENTITY` to a certificate name or fingerprint to sign with an existing identity:

```sh
MACOS_SIGN_IDENTITY="Developer ID Application: Your Name (TEAMID)" meson install -C build --no-rebuild --skip-subprojects
```

Reuse the same `MACOS_SIGN_IDENTITY` value on every update. Pass `MACOS_SIGN_IDENTITY=-` to disable persistent signing (`MACOS_SIGN_IDENTITY=- meson install -C build --no-rebuild --skip-subprojects`). Ad-hoc signatures do not preserve permissions across binary changes. Staged installs using `DESTDIR` default to ad-hoc signing without creating a Keychain identity, and release packages use ad-hoc signing unless `MACOS_SIGN_IDENTITY` is set.

Public release signing, notarization, and Sparkle 2 updater requirements are documented in [macOS release updates](macos-updates.md).
