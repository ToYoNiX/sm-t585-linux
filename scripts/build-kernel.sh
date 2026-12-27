#!/usr/bin/env bash
# build-kernel.sh <patched kernel tree> <output dir>
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
src=$(realpath "${1:?kernel tree}")
out=$(realpath -m "${2:?output dir}")
jobs=${JOBS:-$(nproc)}
kernel_max=$((0x2a00000))

cc=clang
command -v ccache >/dev/null && cc="ccache clang"
mk() { make -C "$src" O="$out" ARCH=arm64 LLVM=1 CC="$cc" HOSTCC=gcc HOSTCXX=g++ HOSTLDFLAGS="${HOSTLDFLAGS:-}" LOCALVERSION= -j"$jobs" "$@"; }

mkdir -p "$out"
mk -s gtaxlwifi_defconfig
(cd "$src" && KCONFIG_CONFIG="$out/.config" scripts/kconfig/merge_config.sh -m -O "$out" "$out/.config" "$repo/configs/linux.config" >/dev/null)
mk -s olddefconfig

bad=0
while read -r line; do
    case $line in
        CONFIG_*=*) grep -qxF "$line" "$out/.config" || { echo "not set as asked: $line" >&2; bad=1; } ;;
        "# CONFIG_"*" is not set") o=${line#\# }; o=${o%% *}
            ! grep -q "^$o=" "$out/.config" || { echo "still on: $(grep "^$o=" "$out/.config")" >&2; bad=1; } ;;
    esac
done < "$repo/configs/linux.config"
[ "$bad" = 0 ] || exit 1
[ "${CONFIG_ONLY:-0}" = 0 ] || exit 0

mk Image modules exynos/exynos7870-gtaxllte.dtb
rm -rf "$out/modroot"
mk -s modules_install INSTALL_MOD_PATH="$out/modroot" INSTALL_MOD_STRIP=1

size=$(od -An -tu8 -j16 -N8 "$out/arch/arm64/boot/Image" | tr -d ' ')
[ "$size" -le "$kernel_max" ] || { echo "kernel needs $size bytes in RAM, the loader allows $kernel_max" >&2; exit 1; }
echo "kernel $(make -s -C "$src" O="$out" ARCH=arm64 LLVM=1 LOCALVERSION= kernelrelease): $size of $kernel_max bytes"
