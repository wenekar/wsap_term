#!/bin/bash

set -eu
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
command -v python3 >/dev/null || { echo "SKIP: python3 is not installed"; exit 77; }
unset LD_PRELOAD
exec python3 "$ROOT/tools/dev/with_sway.py" \
	--config "$ROOT/tests/app/integration/tab_drag_sway.conf" \
	--runtime-base "${WSAP_HEADLESS_RUNTIME_BASE:-$ROOT/build}" \
	-- python3 "$ROOT/tests/app/integration/tab_drag.py"
