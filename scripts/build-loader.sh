#!/usr/bin/env bash
# build-loader.sh <kernel tree, for libfdt> <output .bin>
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
fdt=$(realpath "${1:?kernel tree}")/scripts/dtc/libfdt
out=$(realpath -m "${2:?output file}")
url=https://github.com/alessandro-fontana/android_external_gtaxl-loader
commit=b6d03feb8e0036a9ed1d0bd5c982d522ee85213b
max=$((0x100000))

t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
git init -q "$t/src"
git -C "$t/src" fetch -q --depth 1 "$url" "$commit"
git -C "$t/src" checkout -q FETCH_HEAD
git -C "$t/src" apply "$repo"/boot/loader-patches/*.patch

flags=(--target=aarch64-none-elf -ffreestanding -fno-builtin -nostdinc
    -isystem "$(clang -print-resource-dir)/include"
    -I "$t/src/include" -I "$fdt" -I "$t/src"
    -O2 -Wall -mgeneral-regs-only -fno-pic -fno-pie -mcmodel=small
    -fno-stack-protector -fno-asynchronous-unwind-tables -ffunction-sections
    -DLOADER_VERSION='"gtaxl-loader-t585"')
objs=()
for s in "$t"/src/*.S "$t"/src/*.c "$fdt"/fdt.c "$fdt"/fdt_ro.c "$fdt"/fdt_rw.c "$fdt"/fdt_wip.c; do
    clang "${flags[@]}" -c "$s" -o "$t/$(basename "$s").o"
    objs+=("$t/$(basename "$s").o")
done
ld.lld -T "$t/src/linker.lds" --gc-sections -static -nostdlib -o "$t/loader.elf" "${objs[@]}"
mkdir -p "$(dirname "$out")"
llvm-objcopy -O binary "$t/loader.elf" "$out"
[ "$(stat -c %s "$out")" -le "$max" ] || { echo "loader over $max bytes" >&2; exit 1; }
