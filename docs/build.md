# Build and install

This guide covers building `wsap_term` from source and installing it on Linux or macOS.

## Prerequisites

The build requires these tools and libraries:

- A compiler with C23 support (GCC 14 or later, or Clang 18 or later)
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

For Vulkan GPU rendering, Linux builds also require:

- Vulkan headers 1.4.353 or later
- The Vulkan loader (`libvulkan-dev`)
- The `glslc` shader compiler

The headers of some distributions are older, such as those of Ubuntu 24.04. Install [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) from source there.
In `auto` mode, the build falls back to the CPU renderer when the headers or `glslc` are missing. At run time, the GPU renderer requires a Vulkan 1.3 driver.

### macOS prerequisites

macOS builds require macOS 14 or later and Homebrew packages:

```sh
brew install llvm meson ninja pkgconf harfbuzz libpng rust
```

## AccessKit

The build links AccessKit C statically for accessibility.
Meson first checks for the `accesskit-c-0.23` pkg-config package.
The build needs version 0.23.2 or a later 0.23 release.
The package must contain the static library. Otherwise, Meson prints a warning and links the shared library.
If the package is missing, Meson downloads the pinned 0.23.2 source archive.
The fallback build needs Cargo and Rust 1.87 or later.
The wrap file adds the dependency version to the upstream Meson metadata.
The first build downloads the Rust dependencies.
Later builds use the Cargo cache.
Set `PKG_CONFIG_PATH` if the system package uses a custom prefix.
Use `--wrap-mode=nofallback` to require the system package.
`meson install --skip-subprojects` installs the application files.

## Build targets

Configure and build with Meson from the repository root.

```sh
meson setup build --prefix="$HOME/.local" --buildtype=release -Doptimization=3 -Db_lto=true -Disa=native
meson compile -C build
meson test -C build --print-errorlogs
```

For a macOS LTO build, set the compiler and archive tools from the same Homebrew LLVM installation before running `meson setup`.

```sh
llvm_bin="$(brew --prefix llvm)/bin"
export CC="$llvm_bin/clang" CXX="$llvm_bin/clang++" OBJC="$llvm_bin/clang"
export AR="$llvm_bin/llvm-ar" NM="$llvm_bin/llvm-nm"
export MACOSX_DEPLOYMENT_TARGET=14.0
```

| Task | Command |
|---|---|
| Build the install targets | `meson compile -C build install-targets` |
| Install the built application | `meson install -C build --no-rebuild --skip-subprojects` |
| Run the test suite | `meson test -C build --print-errorlogs` |

### Release packages

`make dist` configures `$(BUILD_DIR)-dist`, builds the install targets, and runs `meson dist`. Without Make, run the same steps:

```sh
meson setup build-dist --prefix=/usr --buildtype=release -Doptimization=3 -Db_lto=true -Ddev_paths=false --force-fallback-for=accesskit-c -Dbenchmarks=false -Disa=x86-64-v2
meson compile -C build-dist install-targets
meson dist -C build-dist
```

Use `-Disa=` on other CPU architectures, and `--prefix=/usr/local` on macOS. `-Ddev_paths=false` prevents the application from searching the source and build trees of the build machine for themes, fonts, shell integration scripts, and terminfo. `--force-fallback-for=accesskit-c` builds the pinned AccessKit, so the package does not depend on a system library.

The macOS package contains the libraries of the build machine. Its minimum macOS version is the newest one that any of these libraries requires, and `make dist` prints it. Homebrew builds its libraries for the macOS version that it runs on, so a package for an older version needs libraries that are built for that version.

| Output | Location | Content |
|---|---|---|
| Binary package | `dist/` in the source tree | The install targets that you built, in the format that `-Dpackage_format` selects |
| Source archive | `build-dist/meson-dist/` | The checked-out commit, which `meson dist` also builds and tests |

`meson dist` creates the binary package first, so it fails if the install targets are not built. The `--allow-dirty --no-tests` flags allow a dirty working tree and skip the archive tests. The source archive still contains the checked-out commit.

### Make compatibility

`make`, `make release`, `make test`, `make install`, `make dist`, and `make dist-local` delegate to Meson. `make install` sets the build prefix to `PREFIX`, builds the application install targets without tests, and confirms the destination before installing without subproject libraries or headers. `make dist-local` uses `meson dist --allow-dirty --no-tests`.

| Make variable | Default |
|---|---|
| `BUILD_DIR` | `build` on Linux; `build-homebrew` on macOS |
| `PREFIX` | `~/.local` |
| `LLVM_BIN` | Homebrew LLVM `bin` directory on macOS |
| `TEST_BUILD_DIR` | `$(BUILD_DIR)-test` |
| `DIST_BUILD_DIR` | `$(BUILD_DIR)-dist` |
| `DIST_PREFIX` | `/usr` on Linux; `/usr/local` on macOS |
| `DIST_ISA` | `x86-64-v2` on x86-64; compiler default elsewhere |

The Make wrapper defaults to `-O3`, native CPU instructions, and LTO. `MESON_SETUP_FLAGS` replaces all default setup flags:

```sh
make BUILD_DIR=build-portable MESON_SETUP_FLAGS="--prefix=$HOME/.local --buildtype=release -Disa=x86-64-v3"
```

## Configuration

Pass Meson options to `meson setup` when creating a build directory, or update an existing build directory with `meson configure BUILD_DIR`.

`enabled_renderers` is an array option and the only renderer selector. `auto` must stand alone and uses Metal on macOS and optional Vulkan on Linux, always including the CPU renderer. An explicit GPU choice, such as `-Denabled_renderers=metal` or `-Denabled_renderers=metal,cpu`, also includes the CPU renderer; use `-Denabled_renderers=cpu` for a CPU-only build. `metal` is available only on macOS and `vulkan` only on Linux.

| Meson option | Effect |
|---|---|
| `-Disa=` | Use the compiler default CPU target |
| `-Disa=x86-64-v3` | Set an explicit CPU target |
| `-Db_lto=false` | Disable LTO |
| `-Dtests=false` | Exclude tests |
| `-Dbenchmarks=false` | Exclude benchmarks |
| `-Denabled_renderers=auto` | Default; use Metal on macOS, try Vulkan on Linux when the Vulkan headers and `glslc` are available, and always include the CPU renderer |
| `-Denabled_renderers=cpu` | Build the CPU renderer only |
| `-Denabled_renderers=metal` | Build Metal and the CPU fallback on macOS |
| `-Denabled_renderers=vulkan` | Build Vulkan and the CPU fallback on Linux; fail if the Vulkan build dependencies are missing |
| `-Denabled_renderers=metal,cpu` | Build a comma-separated list of renderer choices |
| `-Dmacos_app_dir=DIR` | Set the macOS application directory |
| `-Dpackage_format=FORMAT` | Set the binary package format of `meson dist`: `arch`, `deb`, `rpm`, `app`, or `tar`; `auto` selects `app` on macOS and `tar` on Linux |

The term core selects its SIMD level at run time at or above the CPU target.

## Installation

On Linux, start `wsap_term` from the shell or application menu.
On macOS, start `wsap_term.app` or the installed `wsap_term` launcher.

| macOS prefix | Default app directory |
| --- | --- |
| Under `$HOME` | `~/Applications`. |
| Other prefixes | `/Applications`. |

A per-user install places compiled terminfo entries under the install prefix, and `wsap_term` exports `TERMINFO` so child shells resolve `TERM=xterm-wsap-256color`. Commands that clear the environment, such as `sudo`, `su -`, and container runtimes, drop `TERMINFO` and cannot find a per-user entry. Install the terminfo entries system-wide on Linux so root and other users can resolve them:

```sh
sudo ~/.local/bin/install-terminfo.sh
```

Use your install prefix if it differs from `~/.local`. Without a system-wide installation, pass `TERMINFO` explicitly for a single command:

```sh
sudo TERMINFO="$TERMINFO" htop
```

Remove installed files with `meson compile -C BUILD_DIR uninstall`.

## macOS updates

Update a source installation with these commands:

```sh
git pull --ff-only
meson compile -C build install-targets
meson install -C build --no-rebuild --skip-subprojects
```

Restart the app after the install.
The install does not close open terminal sessions.

The first local install creates a code-signing certificate in your default user Keychain.
Later installs use the same certificate.
This keeps the application identity stable when the binary changes.
macOS can ask for folder access once when you switch from an ad-hoc signature.
Later updates keep those permissions.
Start the installed application, not the binary in the build directory.
Keep the same application directory and bundle identifier.

Do not delete the `wsap_term local development` identity from Keychain.
Keep a Keychain backup that includes its private key.
Removing a build directory does not remove this identity.
The certificate remains valid for ten years.
A new certificate can require new permissions.
The installer does not replace an identity that lacks its private key.
It does not change certificate trust or the macOS privacy database.
Run local installs without `sudo`.

To use an existing signing identity, set its name or fingerprint:

```sh
MACOS_SIGN_IDENTITY="Developer ID Application: Your Name (TEAMID)" meson install -C build --no-rebuild --skip-subprojects
```

Use the same value for every update.
To disable persistent signing, run `MACOS_SIGN_IDENTITY=- meson install -C build --no-rebuild --skip-subprojects`.
Ad-hoc signatures do not keep permissions across changed builds.
Staged installs with `DESTDIR` use ad-hoc signing by default.
They do not create a local Keychain identity.
Packages also use ad-hoc signing unless you set `MACOS_SIGN_IDENTITY`.

See [macOS release updates](macos-updates.md) for the secure updater requirements.
