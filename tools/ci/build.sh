#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/../.."

source tools/ci/toolchain.sh

if [[ "$(uname -s)" == Darwin ]]; then
    meson setup --wipe build/ci-app --buildtype=release -Doptimization=3 -Db_lto=true -Disa=native
    meson compile --ninja-args=-k0 -C build/ci-app install-targets
fi

python3 tools/dev/dirgraph.py
ci_build build/ci -Dtests=true -Dbenchmarks=false -Dintegration_tests=false
meson test -C build/ci --print-errorlogs
