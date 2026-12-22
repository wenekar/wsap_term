#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/../.."

source tools/ci/toolchain.sh

if [[ "$(uname -s)" == Darwin ]]; then
    meson setup --wipe build-homebrew --buildtype=release -Doptimization=3 -Db_lto=true -Disa=native
    meson compile --ninja-args=-k0 -C build-homebrew install-targets
fi

# With LTO, each test binary gets a whole-program link. Test without LTO.
meson setup --wipe build/ci \
    --buildtype=release \
    -Disa= \
    -Db_lto=false \
    -Dtests=true \
    -Dbenchmarks=false \
    -Dintegration_tests=false
python3 tools/dev/dirgraph.py build
meson compile --ninja-args=-k0 -C build/ci
meson test -C build/ci --print-errorlogs
