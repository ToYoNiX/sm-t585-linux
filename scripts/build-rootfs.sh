#!/usr/bin/env bash
# build-rootfs.sh <variant> <kernel output dir> <rootfs.img>
# FRESH=1           reinstall Debian instead of using the cached installation
# MESA=<dir>        output of build-mesa.sh, for the desktops
# LIBCAMERA=<dir>   output of build-libcamera.sh, for the desktops
# MODEM=<dir>       output of build-modem.sh
# BOARD_BIN=<file>  Wi-Fi calibration of the tablet (bdwlan30.bin), not in this repository
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
variant=${1:?variant}
kout=$(realpath "${2:?kernel output dir}")
img=$(realpath -m "${3:?output image}")
[ -f "$repo/rootfs/variants/$variant" ] || { echo "no variant $variant" >&2; exit 1; }
[ -d "$kout/modroot/lib/modules" ] || { echo "no modules in $kout" >&2; exit 1; }
cache=${CACHE_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/sm-t585-linux/apt}
mkdir -p "$(dirname "$img")" "$cache"

args=(--rm --privileged
    -v "$repo:/repo:ro" -v "$kout/modroot:/modroot:ro" -v "$(dirname "$img"):/out" -v "$cache:/cache"
    -e VARIANT="$variant" -e FRESH="${FRESH:-0}" -e IMG="$(basename "$img")" -e OWNER="$(id -u):$(id -g)"
    -e MIRROR="${MIRROR:-http://deb.debian.org/debian}" -e SECURITY="${SECURITY:-http://security.debian.org/debian-security}")
[ -z "${MESA:-}" ] || args+=(-v "$(realpath "$MESA"):/debs/mesa:ro")
[ -z "${LIBCAMERA:-}" ] || args+=(-v "$(realpath "$LIBCAMERA"):/debs/libcamera:ro")
[ -z "${MODEM:-}" ] || args+=(-v "$(realpath "$MODEM"):/debs/modem:ro")
[ -z "${BOARD_BIN:-}" ] || args+=(-v "$(realpath "$BOARD_BIN"):/board.bin:ro")
docker build -q -t sm-t585-rootfs --build-arg REGISTRY="${REGISTRY:-}" "$repo/rootfs" >/dev/null
docker run "${args[@]}" sm-t585-rootfs bash /repo/rootfs/build-in-container.sh
