#!/usr/bin/env bash
# fetch.sh <new directory>: kernel.org release from kernel/kernel.conf, with kernel/patches applied
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
dir=$(realpath -m "${1:?directory}")
[ ! -e "$dir" ] || { echo "$dir exists" >&2; exit 1; }
. "$repo/kernel/kernel.conf"
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
curl -fsSL --retry 3 -o "$t/linux.tar.xz" "https://cdn.kernel.org/pub/linux/kernel/v${version%%.*}.x/linux-$version.tar.xz"
echo "$sha256  $t/linux.tar.xz" | sha256sum -c --quiet
mkdir -p "$dir"
tar -xJf "$t/linux.tar.xz" -C "$dir" --strip-components=1
n=0
for p in "$repo"/kernel/patches/*/*.patch; do
    patch -d "$dir" -p1 -s -F0 --no-backup-if-mismatch < "$p" || { echo "failed: $p" >&2; exit 1; }
    n=$((n + 1))
done
echo "linux $version with $n patches"
