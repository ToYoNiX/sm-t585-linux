#!/usr/bin/env bash
# build-mesa.sh <output dir>: Debian's Mesa with mesa/patches, as an apt repository. Needs an arm64 machine.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
out=$(realpath -m "${1:?output dir}")
mkdir -p "$out"
docker build -q -t sm-t585-mesa --build-arg REGISTRY="${REGISTRY:-}" "$repo/mesa" >/dev/null
docker run --rm -v "$repo:/repo:ro" -v "$out:/out" -e PATCH_ONLY="${PATCH_ONLY:-0}" -e OWNER="$(id -u):$(id -g)" \
    sm-t585-mesa bash /repo/mesa/build-in-container.sh
