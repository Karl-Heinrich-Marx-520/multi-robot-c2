#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
build_root=$(git -C "$here" rev-parse --path-format=absolute --git-path c2-demo-build)
build="$build_root/dog"
cmake -S "$here" -B "$build" >&2
cmake --build "$build" --target c2_dog_demo --parallel 2 >&2
exec "$build/bin/c2_dog_demo" "$@"
