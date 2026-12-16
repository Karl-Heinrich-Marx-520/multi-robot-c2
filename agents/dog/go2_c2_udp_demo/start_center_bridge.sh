#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
exec python3 -u "$here/../network/udp_bridge.py" center "${1:-$here/../network/network.json}"
