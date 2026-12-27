# sm-t585-linux

Debian on a mainline Linux kernel for the Samsung Galaxy Tab A 10.1 (2016) LTE:
SM-T585, `gtaxllte`, Exynos 7870. No Android.

This repository holds kernel patches, build scripts and a GitHub workflow. The kernel itself is
downloaded from kernel.org and patched during the build.

**Only for the SM-T585.** Installing erases the tablet, and you do it at your own risk.

## Images

| File | What it is |
|---|---|
| `boot.img` | loader, kernel 7.3.11 and initramfs; the same for every variant |
| `rootfs-console.img` | Debian 13 with SSH, no desktop |
| `rootfs-gnome.img` | the console image plus Debian's `task-gnome-desktop` |
| `rootfs-kde.img` | the console image plus Debian's `task-kde-desktop` |

The KDE image has not been tried on a tablet yet.

## What works

| Part | State |
|---|---|
| Boot, internal storage, USB network, SSH | works |
| Touchscreen, touch keys, Home and volume buttons | works |
| Screen, GPU, GNOME | works; Firefox needs the patched Mesa, see below |
| Wi-Fi, Bluetooth | works |
| Speakers | works |
| Headphones, microphones, headset calls, cameras | set up, not tested |
| Rear camera focus | does not respond |
| Hardware video decoding | the driver loads the open firmware, not tested in programs |
| LTE, GPS | kernel drivers only; the programs they need are not included yet |

There is no charging screen: the tablet starts Linux whenever it is powered on.

## Install

You need TWRP on the tablet and `adb` and `zstd` on the PC.

1. Back up the tablet first, above all the `EFS` partition. It holds the IMEI and cannot be recreated.
2. Start TWRP and connect USB. Check that the partitions are the expected ones:

   ```sh
   adb shell 'ls -l /dev/block/platform/13540000.dwmmc0/by-name' | grep -E 'BOOT|USERDATA'
   ```

   `BOOT` must be `mmcblk0p9` and `USERDATA` must be `mmcblk0p23`. Stop if they are not.
3. Copy the images to the tablet's memory:

   ```sh
   zstd -dc rootfs-console.img.zst | gzip -1 > rootfs.img.gz
   adb push boot.img rootfs.img.gz /tmp/
   ```

4. Write them. **This erases everything in `USERDATA`:**

   ```sh
   adb shell 'umount /sdcard; umount /data; grep mmcblk0p23 /proc/mounts'   # must print no mount
   adb shell 'gzip -dc /tmp/rootfs.img.gz | dd of=/dev/block/mmcblk0p23 bs=1048576'
   adb shell 'dd if=/tmp/boot.img of=/dev/block/mmcblk0p9 bs=1048576; sync'
   adb reboot
   ```

The root filesystem grows to the full size on the first boot.

## First login

Leave the USB cable connected. The PC gets an address from the tablet:

```sh
ssh debian@172.16.42.1    # password: debian
passwd
```

Change the password right away. SSH accepts passwords only over the USB cable; over Wi-Fi it needs
a key. Root cannot log in.

### Wi-Fi calibration

Wi-Fi works without it. The calibration file belongs to Samsung and is not in this repository or its
images. To use your own, take
`bdwlan30.bin` from the tablet's Android firmware and copy it to
`/usr/lib/firmware/ath10k/QCA9377/hw1.0/board.bin`. For local builds, pass it as `BOARD_BIN`.

### Mesa

The desktop images carry Debian's Mesa from backports, rebuilt with the fixes in `mesa/patches`.
`/etc/apt/preferences.d/mesa-t585` keeps apt from replacing it. Once Debian has the fixes, delete that
file and run `sudo apt update && sudo apt full-upgrade`.

## Build

With Nix and Docker:

```sh
nix develop
scripts/fetch-kernel.sh linux
scripts/build-kernel.sh linux out/kernel
scripts/build-boot.sh linux out/kernel out/boot.img
scripts/build-rootfs.sh console out/kernel out/rootfs-console.img
```

`FRESH=1` reinstalls Debian instead of using the cached installation. `REGISTRY` sets a Docker
registry cache, with a trailing slash.

`scripts/build-mesa.sh out/mesa` builds the patched Mesa and needs an arm64 machine. Pass the result as
`MESA=out/mesa` when building a desktop; without it the image gets Debian's own Mesa.

GitHub builds all images on every push to `main` and on pull requests. A `v*` tag publishes them as
a release.

## Layout

| Path | Contents |
|---|---|
| `patches/` | kernel patches, applied in order, with their original authors |
| `kernel.conf`, `configs/` | kernel version, checksum and configuration |
| `boot/` | boot image tool, command line and loader patch |
| `initramfs/` | finds the root filesystem, on microSD first, then internal storage |
| `rootfs/` | Debian package lists (`variants/`, `desktop-packages`), configuration (`overlay*/`) and extra files (`files.conf`) |
| `mesa/` | graphics library patches and build |
| `scripts/` | the build steps |

## Credits

- [Alessandro Fontana](https://github.com/alessandro-fontana/linux-exynos7870): the SM-T580 kernel
  work in `patches/01-gtaxlwifi-fontana`, the
  [loader](https://github.com/alessandro-fontana/android_external_gtaxl-loader) and the boot image tool.
- [Davide Palma (ElDavo)](https://github.com/ElDavoo/linux-exynos7870): the SM-T585, modem and GNSS
  work in `patches/02-gtaxllte-eldavoo`.
- Mesa patches: Alessandro Fontana, Davide Palma (ElDavo) and shai8tei, from
  [gtaxlwifi-lineageos](https://github.com/alessandro-fontana/gtaxlwifi-lineageos).
- [open-exynos-mfc](https://github.com/ElDavoo/open-exynos-mfc), the video codec firmware, by Davide Palma.
- The sound routing is from Alessandro Fontana's
  [device tree](https://github.com/alessandro-fontana/android_device_samsung_gtaxlwifi).
- Martin Štrobl, Shigeaki Asai, Isaac J. Manjarres, Matt Sullivan and Lee Jones: patches in those series.

Each patch names its author and its original commit.

## License

GPL-2.0-only, see [LICENSE](LICENSE), except where a file says otherwise:

- `boot/gtaxl_bootimg.py` is from the LineageOS Project, under
  [Apache-2.0](LICENSES/Apache-2.0.txt).
- `mesa/patches` changes Mesa and is under its MIT license. The video firmware is MIT too.
- `boot/stub.dts` and the values in `tablet-sound` are from
  [Alessandro Fontana's device tree](https://github.com/alessandro-fontana/android_device_samsung_gtaxlwifi),
  which states no license.
- Some files added by the kernel patches carry their own GPL-compatible license line.

The images also contain Debian packages under their own licenses, and Wi-Fi and Bluetooth firmware
from Debian's `non-free-firmware`, which is not open source.
