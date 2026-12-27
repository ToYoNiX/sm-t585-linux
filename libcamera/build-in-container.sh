#!/bin/bash
# Runs in the container of scripts/build-libcamera.sh.
set -euo pipefail
. /repo/libcamera/libcamera.conf
export DEBFULLNAME=sm-t585-linux DEBEMAIL=noreply@localhost
mkdir /build && cd /build
get() {
    curl -fsSL --retry 3 -O "http://deb.debian.org/debian/pool/main/libc/libcamera/$1" ||
        curl -fsSL --retry 3 -O "https://snapshot.debian.org/archive/debian/$snapshot/pool/main/libc/libcamera/$1"
}
dsc="libcamera_$version-$debian.dsc"
get "$dsc"
echo "$dsc_sha256  $dsc" | sha256sum -c --quiet
get "libcamera_$version.orig.tar.bz2"
get "libcamera_$version-$debian.debian.tar.xz"
awk '/^Checksums-Sha256:/{f=1;next} /^[^ ]/{f=0} f{print $1"  "$3}' "$dsc" | sha256sum -c --quiet
dpkg-source --no-check -x "$dsc" src
cd src
for p in /repo/libcamera/patches/*.patch; do
    patch -p1 -F0 --no-backup-if-mismatch < "$p"
done
dch -v "$version-$debian+$rebuild" -D trixie "Support the camera interface of the Exynos 7870."
[ "${PATCH_ONLY:-0}" = 0 ] || exit 0
apt-get -qq update
apt-get -qq build-dep -y --no-install-recommends --arch-only ./
DEB_BUILD_OPTIONS="nocheck noautodbgsym parallel=$(nproc)" dpkg-buildpackage -B -uc -us
cd ..
rm -f ./*-dev_*.deb ./*-dbgsym_*.deb
cp ./*.deb /out/
cd /out
apt-ftparchive packages . > Packages
chown -R "$OWNER" /out
ls -l /out
