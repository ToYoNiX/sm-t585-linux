#!/usr/bin/env bash
# build-modem.sh <output dir>: modem and GPS programs as an apt repository, with their sources. Needs an arm64 machine.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
out=$(realpath -m "${1:?output dir}")
mkdir -p "$out"
docker build -q -t sm-t585-modem --build-arg REGISTRY="${REGISTRY:-}" "$repo/modem" >/dev/null
docker run --rm -v "$repo:/repo:ro" -v "$out:/out" -e OWNER="$(id -u):$(id -g)" \
    sm-t585-modem bash /repo/modem/build-in-container.sh
