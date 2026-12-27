#!/bin/bash
# Runs in the container of scripts/build-modem.sh.
set -euo pipefail
. /repo/modem/modem.conf
arch=$(dpkg --print-architecture)
export SOURCE_DATE_EPOCH=1798329600
w=$(mktemp -d)
p=$w/package
cd "$w"

get() {
    git init -q "$1"
    git -C "$1" remote add origin "$2"
    [ $# = 3 ] || git -C "$1" sparse-checkout set --no-cone "${@:4}"
    git -C "$1" fetch -q --depth 1 --filter=blob:none origin "$3"
    git -C "$1" -c advice.detachedHead=false checkout -q FETCH_HEAD
}
get shannond "$shannond" "$shannond_commit"
get libsamsung-ipc "$libsamsung_ipc" "$libsamsung_ipc_commit"
get gnss "$gnss" "$gnss_commit"
get gnss-firmware "$gnss_firmware" "$gnss_firmware_commit"
get RTKLIB "$rtklib" "$rtklib_commit" '/src/*.c' '/src/*.h' /license.txt
git -C shannond apply --index /repo/modem/patches/*.patch
tar --sort=name --owner=0 --group=0 --mtime="@$SOURCE_DATE_EPOCH" --exclude=.git -cJf "/out/t585-modem_$version.sources.tar.xz" \
    shannond libsamsung-ipc gnss gnss-firmware RTKLIB -C /repo modem

cmake -S shannond -B b-shannond -G Ninja -DCMAKE_BUILD_TYPE=Release -DLIBSAMSUNG_IPC_DIR="$w/libsamsung-ipc" >/dev/null
ninja -C b-shannond shannond shannond_tests | tail -1
b-shannond/shannond_tests | tail -1

glib=$(pkg-config --cflags --libs gio-2.0 gio-unix-2.0)
cflags=(-std=gnu11 -O2 -Wall -Wextra)
xml=()
for i in '' .Modem .Modem.Modem3gpp .Modem.Simple .Modem.Signal .Modem.Voice .Modem.Messaging .Sim .Bearer .Call .Sms; do
    xml+=("/usr/share/dbus-1/interfaces/org.freedesktop.ModemManager1$i.xml")
done
gdbus-codegen --interface-info-header --output interfaces.h "${xml[@]}"
gdbus-codegen --interface-info-body --output interfaces.c "${xml[@]}"
src=/repo/modem/src
gcc "${cflags[@]}" -I. $src/t585-mm.c $src/sms.c interfaces.c -o t585-mm $glib
gcc "${cflags[@]}" $src/test-sms.c $src/sms.c -o test-sms $glib
./test-sms | grep -c '^ok'
gcc "${cflags[@]}" $src/t585-call-sound.c -o t585-call-sound $glib $(pkg-config --cflags --libs libpulse libpulse-mainloop-glib alsa)

g=(-DENAGLO -DENAGAL -DENACMP -DENAQZS -ffunction-sections -fdata-sections -Ignss/src -IRTKLIB/src)
mkdir b-gnss
for f in rtkcmn ephemeris pntpos rcvraw preceph sbas ionex rinex; do
    gcc -std=gnu11 -O2 -w "${g[@]}" -c "RTKLIB/src/$f.c" -o "b-gnss/rtklib-$f.o"
done
for f in betp nav predict engine list session supl raw; do
    gcc "${cflags[@]}" "${g[@]}" -c "gnss/src/$f.c" -o "b-gnss/$f.o"
done
gcc "${cflags[@]}" "${g[@]}" -O3 -ffast-math -c gnss/src/gal.c -o b-gnss/gal.o
gcc "${cflags[@]}" "${g[@]}" -Wl,--gc-sections $src/t585-gps.c b-gnss/*.o -o t585-gps -lm -lpthread -ldl
gcc -std=gnu11 -O2 -w "${g[@]}" -Wl,--gc-sections gnss/src/test.c b-gnss/*.o -o test-gnss -lm -lpthread -ldl
./test-gnss gnss/test/orbits.rnx '2026 12 24 18 45 0' | tail -1
DEFS=-fomit-frame-pointer bash gnss-firmware/build.sh

f=/repo/modem/files
install -D -m 755 b-shannond/shannond "$p/usr/sbin/shannond"
install -D -m 755 -t "$p/usr/libexec" t585-mm t585-gps $src/t585-modem-prepare
strip "$p/usr/sbin/shannond" "$p/usr/libexec/t585-mm" "$p/usr/libexec/t585-gps"
install -D -m 644 gnss-firmware/out/open-gnss-k140.bin "$p/usr/lib/firmware/open-gnss-k140.bin"
install -D -m 644 -t "$p/usr/lib/systemd/system" $f/shannond.service $f/t585-gps.service $f/t585-gps.socket
install -D -m 644 $f/ModemManager.conf "$p/usr/lib/systemd/system/ModemManager.service.d/t585.conf"
install -d "$p/usr/lib/systemd/system/sockets.target.wants"
ln -s ../t585-gps.socket "$p/usr/lib/systemd/system/sockets.target.wants/t585-gps.socket"
install -D -m 644 $f/63-modem.rules "$p/usr/lib/udev/rules.d/63-t585-modem.rules"
install -D -m 644 $f/t585.conf "$p/etc/geoclue/conf.d/t585.conf"
install -D -m 644 $f/t585-modem.conf "$p/usr/share/dbus-1/system.d/t585-modem.conf"
doc=$p/usr/share/doc/t585-modem
install -D -m 644 /repo/modem/copyright "$doc/copyright"
install -m 644 gnss/LICENSE "$doc/LICENSE.open-exynos-gnss"
install -m 644 gnss-firmware/LICENSE "$doc/LICENSE.open-exynos-gnss-firmware"
install -m 644 RTKLIB/license.txt "$doc/LICENSE.RTKLIB"

mkdir -p debian "$p/DEBIAN"
printf 'Source: t585-modem\n\nPackage: t585-modem\nArchitecture: any\n' > debian/control
depends=$(dpkg-shlibdeps -O "$p/usr/sbin/shannond" "$p/usr/libexec/t585-mm" "$p/usr/libexec/t585-gps" | sed 's/^shlibs:Depends=//')
echo /etc/geoclue/conf.d/t585.conf > "$p/DEBIAN/conffiles"
cat > "$p/DEBIAN/control" <<END
Package: t585-modem
Version: $version
Architecture: $arch
Section: net
Priority: optional
Maintainer: ToYoNiX
Installed-Size: $(du -sk --apparent-size "$p" | cut -f1)
Depends: $depends, modemmanager
Description: LTE modem and GPS of the Samsung Galaxy Tab A 10.1 LTE (SM-T585)
 shannond for the modem, t585-mm that shows it to the desktop as ModemManager
 does, and the open GPS receiver software and firmware.
END

# a package of its own: the console image needs no sound libraries
s=$w/call-sound
install -D -m 755 t585-call-sound "$s/usr/libexec/t585-call-sound"
strip "$s/usr/libexec/t585-call-sound"
install -D -m 644 $f/t585-call-sound.service "$s/usr/lib/systemd/user/t585-call-sound.service"
install -d "$s/usr/lib/systemd/user/default.target.wants" "$s/DEBIAN"
ln -s ../t585-call-sound.service "$s/usr/lib/systemd/user/default.target.wants/t585-call-sound.service"
install -D -m 644 /repo/modem/copyright "$s/usr/share/doc/t585-call-sound/copyright"
depends=$(dpkg-shlibdeps -O "$s/usr/libexec/t585-call-sound" | sed 's/^shlibs:Depends=//')
cat > "$s/DEBIAN/control" <<END
Package: t585-call-sound
Version: $version
Architecture: $arch
Section: sound
Priority: optional
Maintainer: ToYoNiX
Installed-Size: $(du -sk --apparent-size "$s" | cut -f1)
Depends: $depends, t585-modem (= $version), pipewire-pulse
Description: Sound of phone calls on the Samsung Galaxy Tab A 10.1 LTE (SM-T585)
 Connects the modem to the sound card during a call, on the output that is
 chosen in the desktop.
END
systemd-analyze verify --man=no "$p"/usr/lib/systemd/system/*.service 2>&1 | grep -v 'is not executable' || true
for d in "$p" "$s"; do
    find "$d" -exec touch -hd "@$SOURCE_DATE_EPOCH" {} +
    dpkg-deb --root-owner-group -Zxz --build "$d" /out >/dev/null
done
cd /out
apt-ftparchive packages . > Packages
chown -R "$OWNER" /out
ls -l /out
