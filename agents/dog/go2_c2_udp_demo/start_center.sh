#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd -- "$here/../../.." && pwd)
build="${C2_BUILD_DIR:-$repo/build/dog-demo}"
cmake -S "$repo" -B "$build" -DBUILD_TESTING=ON >&2
cmake --build "$build" --target c2_center --parallel 2 >&2
if [[ ${1:-} == --build-only ]]; then exit 0; fi
exec "$build/bin/c2_center" --run "$@"
