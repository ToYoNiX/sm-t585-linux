#!/bin/bash
# Runs in the container of libcamera/build.sh.
set -euo pipefail
. /repo/libcamera/libcamera.conf
export DEBFULLNAME=sm-t585-linux DEBEMAIL=noreply@localhost
export PATH=/usr/lib/ccache:$PATH CCACHE_DIR=/ccache CCACHE_MAXSIZE=2G
export DEB_BUILD_OPTIONS="nocheck noautodbgsym parallel=$(nproc)"

# source <package> <version> <sha256 of the .dsc>: unpacks it in /build/<package>
source_package() {
    local dir=pool/main/${1:0:1}/$1 dsc=$1_$2.dsc f
    [ "$1" != libcamera ] || dir=pool/main/libc/libcamera
    mkdir -p /build && cd /build
    get() {
        curl -fsSL --retry 3 -O "http://deb.debian.org/debian/$dir/$1" ||
            curl -fsSL --retry 3 -O "https://snapshot.debian.org/archive/debian/$snapshot/$dir/$1"
    }
    get "$dsc"
    echo "$3  $dsc" | sha256sum -c --quiet
    awk '/^Checksums-Sha256:/{f=1;next} /^[^ ]/{f=0} f{print $1"  "$3}' "$dsc" > sums
    while read -r _ f; do get "$f"; done < sums
    sha256sum -c --quiet sums
    dpkg-source --no-check -x "$dsc" "$1"
    cd "$1"
}
# build <-b or -B>: all packages, or only the arch-dependent ones
build() {
    apt-get -qq build-dep -y --arch-only ./
    dpkg-buildpackage "$1" -uc -us
}

source_package libcamera "$libcamera" "$libcamera_dsc"
# The autofocus series was written for a slightly newer libcamera: -F3 accepts the changed lines around it.
for p in /repo/libcamera/patches/*.patch; do
    patch -p1 -F3 --no-backup-if-mismatch < "$p"
done
dch -v "$libcamera+$rebuild" -D trixie "Autofocus, and support for the camera interface of the Exynos 7870."
source_package pipewire "$pipewire" "$pipewire_dsc"
for p in /repo/libcamera/pipewire-patches/*.patch; do
    patch -p1 -F0 --no-backup-if-mismatch < "$p"
done
dch -v "$pipewire+$rebuild" -D trixie "Rebuild for libcamera 0.8."
[ "${PATCH_ONLY:-0}" = 0 ] || exit 0

apt-get -qq update
cd /build/libcamera
build -B
cd /build
apt-get -qq install -y ./libcamera*.deb
cd /build/pipewire
build -b
cd /build
rm -f ./*-dev_*.deb ./*-dbgsym_*.deb ./*-tests_*.deb ./*-doc_*.deb
cp ./*.deb /out/
cd /out
apt-ftparchive packages . > Packages
ccache -s
chown -R "$OWNER" /out /ccache
ls -l /out
