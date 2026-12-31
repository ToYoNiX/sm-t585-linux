#!/bin/bash
# Runs in the container of rootfs/build.sh.
set -euo pipefail

if [ "${1:-}" != inner ]; then
    # A user namespace has its own binfmt_misc: the host's is left alone.
    exec unshare --user --map-users=0:0:65536 --map-groups=0:0:65536 --mount --pid --fork --mount-proc \
        bash "$0" inner
fi

if [ "$(uname -m)" != aarch64 ]; then
    mount -t binfmt_misc binfmt_misc /proc/sys/fs/binfmt_misc
    printf '%s' ':qemu-aarch64:M::\x7fELF\x02\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\xb7\x00:\xff\xff\xff\xff\xff\xff\xff\x00\xff\xff\xff\xff\xff\xff\xff\xff\xfe\xff\xff\xff:/usr/bin/qemu-aarch64-static:OCF' \
        > /proc/sys/fs/binfmt_misc/register
fi

root=/tmp/root
lists=(/repo/rootfs/variants/console)
[ "$VARIANT" = console ] || lists+=(/repo/rootfs/desktop-packages "/repo/rootfs/variants/$VARIANT")
packages=$(cat "${lists[@]}" | tr -s ' \n' ',' | sed 's/,$//')
kind=desktop
patched=()
repos=()
if [ "$VARIANT" = console ]; then
    kind=console
else
    repos+=("deb $MIRROR trixie-backports main")
    repos+=("deb [signed-by=/repo/rootfs/overlay-desktop/etc/apt/keyrings/raspberrypi.asc] https://archive.raspberrypi.com/debian trixie main")
    for p in mesa libcamera; do
        [ -f "/debs/$p/Packages" ] || continue
        patched+=("$p")
        repos+=("deb [trusted=yes] copy:/debs/$p ./")
        [ "$p" != mesa ] || packages+=,$(sed -n 's/^Package: //p' /debs/mesa/Packages | sort -u | paste -sd,)
    done
fi
if [ -f /debs/modem/Packages ]; then
    packages+=,t585-modem,mobile-broadband-provider-info
    [ "$VARIANT" = console ] || packages+=,t585-callaudio
    patched+=(modem)
    repos+=("deb [trusted=yes] copy:/debs/modem ./")
fi
# A normal Debian install has all of Debian's "important" and "standard" packages, so take those.
# --variant=standard would take them from the Raspberry Pi repository too, and fail: our apt preferences
# block everything there but FFmpeg. ^Debian$ also leaves out "Debian Backports", whose SSH conflicts.
options=(--variant=minbase --include='?priority(important)?origin(^Debian$)' --include='?priority(standard)?origin(^Debian$)' --aptopt='APT::Install-Recommends "true"')
base=/cache/base-$VARIANT-$( (echo "$packages" "${repos[@]}" "${options[@]}"; cat /debs/*/Packages 2>/dev/null || true) | sha256sum | cut -c1-16).tar
mkdir -p "$root"
if [ "${FRESH:-0}" = 1 ] || [ ! -f "$base" ]; then
    mmdebstrap --mode=root --arch=arm64 "${options[@]}" \
        --components=main,contrib,non-free-firmware --include="$packages" \
        --skip=download/empty,essential/unlink,cleanup/apt/cache \
        --setup-hook='[ "$VARIANT" = console ] || { mkdir -p "$1/etc/apt/preferences.d"; cp /repo/rootfs/overlay-desktop/etc/apt/preferences.d/* "$1/etc/apt/preferences.d/"; }' \
        --setup-hook='mkdir -p "$1/var/cache/apt/archives"; find /cache -maxdepth 1 -name "*.deb" -exec cp -t "$1/var/cache/apt/archives" {} +' \
        --customize-hook='find "$1/var/cache/apt/archives" -maxdepth 1 -name "*.deb" -exec cp -n -t /cache {} +; rm -rf "$1"/var/cache/apt/* "$1"/var/lib/apt/lists/*' \
        --customize-hook='find "$1/etc/apt" -name "*.list" -exec sed -i "\|copy:/debs|d; \|archive.raspberrypi.com|d" {} +' \
        --format=tar trixie "$base.new" "deb $MIRROR trixie main contrib non-free-firmware" \
        "deb $MIRROR trixie-updates main contrib non-free-firmware" \
        "deb $SECURITY trixie-security main contrib non-free-firmware" "${repos[@]}"
    mv "$base.new" "$base"
fi
tar -C "$root" --xattrs --xattrs-include='*' --numeric-owner --exclude='./dev/*' -xpf "$base"

for o in overlay "overlay-$kind" "overlay-$VARIANT"; do
    [ -d "/repo/rootfs/$o" ] || continue
    tar -C "/repo/rootfs/$o" --owner=0 --group=0 --mode=u=rwX,go=rX -c . | tar -C "$root" -xp --no-overwrite-dir
done
for p in mesa libcamera; do
    [[ " ${patched[*]} " = *" $p "* ]] || rm -f "$root/etc/apt/preferences.d/$p-t585"
done
grep -v '^#' /repo/rootfs/files.conf | while read -r sum url path; do
    [ -f "/cache/$sum" ] || curl -fsSL --retry 3 -o "/cache/$sum" "$url"
    echo "$sum  /cache/$sum" | sha256sum -c --quiet
    install -D -m 644 "/cache/$sum" "$root$path"
done
for p in "${patched[@]}"; do
    grep '^Version:' "/debs/$p/Packages" | sort -u | while read -r v; do
        grep -qxF "$v" "$root/var/lib/dpkg/status" || { echo "$VARIANT: $p $v is not installed" >&2; exit 1; }
    done
done
chmod 600 "$root"/etc/NetworkManager/system-connections/*
mkdir -p "$root/usr/lib/modules"
cp -a --no-preserve=ownership /modroot/lib/modules/. "$root/usr/lib/modules/"
for m in "$root"/usr/lib/modules/*; do depmod -b "$root" "$(basename "$m")"; done
if [ -f /board.bin ]; then
    install -D -m 644 /board.bin "$root/usr/lib/firmware/ath10k/QCA9377/hw1.0/board.bin"
fi

chroot "$root" useradd -m -s /bin/bash -G sudo,audio,video,render,input,netdev,plugdev debian
echo debian:debian | chroot "$root" chpasswd
chroot "$root" systemctl enable NetworkManager systemd-resolved systemd-timesyncd ssh usb-network ssh-hostkeys tablet-sound
echo LANG=en_US.UTF-8 > "$root/etc/locale.conf"
ln -sf /run/systemd/resolve/stub-resolv.conf "$root/etc/resolv.conf"

if [ "$VARIANT" = gnome ]; then
    chroot "$root" /usr/lib/aarch64-linux-gnu/glib-2.0/glib-compile-schemas --strict /usr/share/glib-2.0/schemas
fi
if [ "$VARIANT" != console ] && [ ! -L "$root/etc/systemd/system/display-manager.service" ]; then
    echo "$VARIANT: no login screen enabled" >&2
    exit 1
fi

rm -f "$root"/etc/ssh/ssh_host_* "$root"/var/lib/dbus/machine-id
: > "$root/etc/machine-id"

size=$(du -sm --apparent-size "$root" | cut -f1)
rm -f "/out/$IMG"
mke2fs -q -t ext4 -L t585-root -m 1 -d "$root" "/out/$IMG" "$((size * 13 / 10 + 256))M"
e2fsck -fn "/out/$IMG" >/dev/null
chown "$OWNER" "/out/$IMG" 2>/dev/null || true
echo "$IMG: $(stat -c %s "/out/$IMG") bytes, content $size MiB"
