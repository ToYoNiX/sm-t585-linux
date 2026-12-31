#!/usr/bin/env bash
# build.sh <kernel tree> <kernel output dir> <boot.img>
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
src=$(realpath "${1:?kernel tree}")
kout=$(realpath "${2:?kernel output dir}")
img=$(realpath -m "${3:?output image}")
busybox=${BUSYBOX:?static aarch64 busybox, set by the nix shell}
lvm=${LVM:-$(nix build --no-link --print-out-paths "$repo#lvm")/bin/lvm}

t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/root/bin"
install -m 755 "$busybox" "$t/root/bin/busybox"
install -m 755 "$lvm" "$t/root/bin/lvm"
install -m 755 "$repo/initramfs/init" "$t/root/init"
(cd "$t/root" && find . -print0 | LC_ALL=C sort -z | cpio --null -o -H newc -R 0:0 --quiet | zstd -19 -q > "$t/ramdisk")

"$repo/boot/build-loader.sh" "$src" "$t/loader.bin"
dtc -q -I dts -O dtb -o "$t/stub.dtb" "$repo/boot/stub.dts"
python3 "$repo/boot/gtaxl_bootimg.py" dtbh --dtb "$t/stub.dtb" --output "$t/dt.img"
mkdir -p "$(dirname "$img")"
python3 "$repo/boot/gtaxl_bootimg.py" loader --loader "$t/loader.bin" \
    --kernel "$kout/arch/arm64/boot/Image" \
    --dtb "$kout/arch/arm64/boot/dts/exynos/exynos7870-gtaxllte.dtb" \
    --ramdisk "$t/ramdisk" --cmdline "$repo/boot/cmdline.txt" \
    --dt "$t/dt.img" --lz4 "$(command -v lz4)" --output "$img"
echo "$img: $(stat -c %s "$img") of 33554432 bytes, ramdisk $(stat -c %s "$t/ramdisk")"
