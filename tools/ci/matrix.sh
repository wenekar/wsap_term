#!/usr/bin/env bash
# Builds the X11-only app, the CPU-only app, and the benchmarks.
set -euo pipefail

cd "$(dirname "$0")/../.."

source tools/ci/toolchain.sh

ci_build build/ci-x11 -Dwindow_system=x11 -Dvulkan_render=disabled -Dtests=false -Dbenchmarks=false
ci_build build/ci-cpu -Dvulkan_render=disabled -Dtests=false -Dbenchmarks=false
ci_build build/ci-bench -Dtests=false -Dbenchmarks=true
