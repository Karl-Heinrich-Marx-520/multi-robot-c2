#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
build="${C2_DOG_BUILD_DIR:-$here/../../../build/dog-agent}"
cmake -S "$here" -B "$build" >&2
cmake --build "$build" --target c2_dog_demo --parallel 2 >&2
if [[ ${1:-} == --network ]]; then
    config=$2
    shift 2
    python3 -u "$here/../network/udp_bridge.py" dog "$config" &
    bridge=$!
    trap 'kill "$bridge" 2>/dev/null || true; wait "$bridge" 2>/dev/null || true' EXIT
    sleep 0.3
    kill -0 "$bridge"
    "$build/bin/c2_dog_demo" "$@"
else
    exec "$build/bin/c2_dog_demo" "$@"
fi
