#!/bin/bash
# Runs in the container of scripts/build-mesa.sh.
set -euo pipefail
. /repo/mesa/mesa.conf
export DEBFULLNAME=sm-t585-linux DEBEMAIL=noreply@localhost
mkdir /build && cd /build
get() {
    curl -fsSL --retry 3 -O "http://deb.debian.org/debian/pool/main/m/mesa/$1" ||
        curl -fsSL --retry 3 -O "https://snapshot.debian.org/archive/debian/$snapshot/pool/main/m/mesa/$1"
}
dsc="mesa_$version-$debian.dsc"
get "$dsc"
echo "$dsc_sha256  $dsc" | sha256sum -c --quiet
get "mesa_$version.orig.tar.xz"
get "mesa_$version.orig.tar.xz.asc"
get "mesa_$version-$debian.debian.tar.xz"
dpkg-source --no-check -x "$dsc" src
awk '/^Checksums-Sha256:/{f=1;next} /^[^ ]/{f=0} f{print $1"  "$3}' "$dsc" | sha256sum -c --quiet
cd src
# The patches are kept as their authors wrote them, for a newer Mesa that renamed push to fau.
for p in /repo/mesa/patches/*.patch; do
    sed 's/ctx->info->fau\.count/ctx->info->push.count/' "$p" | patch -p1 -F0 --no-backup-if-mismatch
done
dch -v "$version-$debian+$rebuild" -D trixie "Midgard compiler fixes and a limit for the buffer cache."
[ "${PATCH_ONLY:-0}" = 0 ] || exit 0
apt-get -qq update
apt-get -qq build-dep -y --no-install-recommends ./
DEB_BUILD_OPTIONS="nocheck noautodbgsym parallel=$(nproc)" dpkg-buildpackage -b -uc -us
cd ..
rm -f ./*-dev_*.deb ./*-dbgsym_*.deb ./mesa-opencl-icd_*.deb ./mesa-teflon-delegate_*.deb ./mesa-drm-shim_*.deb
cp ./*.deb /out/
cd /out
apt-ftparchive packages . > Packages
chown -R "$OWNER" /out
ls -l /out
