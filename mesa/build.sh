#!/usr/bin/env bash
# build.sh <output dir>: Debian's Mesa with mesa/patches, as an apt repository. Needs an arm64 machine.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
out=$(realpath -m "${1:?output dir}")
ccache=${CCACHE_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/sm-t585-linux/ccache-mesa}
mkdir -p "$out" "$ccache"
docker build -q -t sm-t585-mesa --build-arg REGISTRY="${REGISTRY:-}" "$repo/mesa" >/dev/null
docker run --rm -v "$repo:/repo:ro" -v "$out:/out" -v "$ccache:/ccache" -e PATCH_ONLY="${PATCH_ONLY:-0}" -e OWNER="$(id -u):$(id -g)" \
    sm-t585-mesa bash /repo/mesa/build-in-container.sh
