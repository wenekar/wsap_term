#!/bin/bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
exec python3 "$ROOT_DIR/tools/dev/with_sway.py" \
    --runtime-base "${WSAP_HEADLESS_RUNTIME_BASE:-${WSAP_BUILD_DIR:-$ROOT_DIR/build}}" \
    -- "$ROOT_DIR/benchmarks/run-termbench.sh" "$@"
