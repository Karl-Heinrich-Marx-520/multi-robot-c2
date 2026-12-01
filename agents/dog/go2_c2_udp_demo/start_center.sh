#!/usr/bin/env bash
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../../.." && pwd)
build_root=$(git -C "$repo" rev-parse --path-format=absolute --git-path c2-demo-build)
revision=$(git -C "$repo" rev-parse --verify 'origin/feat/scheduler^{commit}')
cache="$build_root/center/$revision"
if [[ ! -x "$cache/build/bin/c2_center" ]]; then
    mkdir -p "$cache"
    staging=$(mktemp -d "$cache/source.XXXXXX")
    trap 'rm -rf -- "$staging"' EXIT
    git -C "$repo" archive "$revision" | tar -xf - -C "$staging"
    cmake -S "$staging" -B "$staging/build" -DBUILD_TESTING=OFF >&2
    cmake --build "$staging/build" --target c2_center --parallel 2 >&2
    mkdir -p "$cache/build/bin"
    install "$staging/build/bin/c2_center" "$cache/build/bin/c2_center.new.$$"
    mv -f "$cache/build/bin/c2_center.new.$$" "$cache/build/bin/c2_center"
fi
if [[ ${1:-} == --build-only ]]; then
    exit 0
fi
exec "$cache/build/bin/c2_center" --run "$@"
